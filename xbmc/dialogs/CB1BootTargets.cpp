/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "CB1BootTargets.h"

#include "ServiceBroker.h"
#include "dialogs/DVPlaybackModes.h"
#include "dialogs/GUIDialogOK.h"
#include "dialogs/GUIDialogSelect.h"
#include "dialogs/GUIDialogYesNo.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "powermanagement/PowerManager.h"
#include "pvr/PVRManager.h"
#include "pvr/guilib/PVRGUIActionsPowerManagement.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace CB1::BootTargets
{
namespace
{
using Json = nlohmann::json;
constexpr char HELPER[] = "/usr/bin/cb1-boot-target";
constexpr char EFIVARS[] = "/sys/firmware/efi/efivars";

Json Error(const std::string& reason)
{
  return {{"version", 1}, {"ok", false}, {"reason", reason}};
}

// The helper accepts only a fixed operation and a bounded target token.
Json Invoke(const char* operation, const char* target = nullptr)
{
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + seconds(6);
  const auto expiry = std::to_string(duration_cast<milliseconds>(deadline.time_since_epoch()).count());
  int fd[2];
  if (pipe2(fd, O_CLOEXEC) != 0)
    return Error("boot-restart-failed");
  posix_spawn_file_actions_t actions;
  int status = posix_spawn_file_actions_init(&actions);
  const bool initialized = status == 0;
  if (initialized)
    status = posix_spawn_file_actions_adddup2(&actions, fd[1], STDOUT_FILENO);
  pid_t child{};
  if (!status)
  {
    char* argv[] = {const_cast<char*>(HELPER), const_cast<char*>(operation),
                    const_cast<char*>(target), const_cast<char*>(expiry.c_str()), nullptr};
    status = posix_spawn(&child, HELPER, &actions, nullptr, argv, environ);
  }
  if (initialized)
    posix_spawn_file_actions_destroy(&actions);
  close(fd[1]);
  if (status)
  {
    close(fd[0]);
    return Error("boot-firmware-unavailable");
  }
  std::string output;
  std::array<char, 4096> buffer;
  pollfd input{fd[0], POLLIN, 0};
  while (output.size() <= 256 * 1024)
  {
    const auto remaining = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
    if (remaining <= 0)
      break;
    const int ready = poll(&input, 1, static_cast<int>(remaining));
    if (ready < 0 && errno == EINTR)
      continue;
    if (ready <= 0)
      break;
    const ssize_t length = read(fd[0], buffer.data(), buffer.size());
    if (length < 0 && errno == EINTR)
      continue;
    if (length <= 0)
      break;
    output.append(buffer.data(), static_cast<size_t>(length));
  }
  close(fd[0]);
  int exitStatus{};
  pid_t waited = 0;
  while (steady_clock::now() < deadline)
  {
    waited = waitpid(child, &exitStatus, WNOHANG);
    if (waited > 0 || (waited < 0 && errno != EINTR))
      break;
    std::this_thread::sleep_for(milliseconds(10));
  }
  if (waited == 0 || (waited < 0 && errno == EINTR))
  {
    // Let the helper finish an EFI transaction even if its caller times out.
    std::thread([child] {
      while (waitpid(child, nullptr, 0) < 0 && errno == EINTR)
      {
      }
    }).detach();
    return Error("boot-result-unknown");
  }
  auto result = Json::parse(output, nullptr, false);
  if (waited != child || !WIFEXITED(exitStatus) || WEXITSTATUS(exitStatus) != 0 || !result.is_object())
    return Error("boot-result-unknown");
  result["version"] = 1;
  return result;
}

unsigned ReasonLabel(std::string_view reason)
{
  if (reason == "boot-target-changed")
    return 42804;
  if (reason == "boot-next-already-set")
    return 42805;
  if (reason == "system-legacy-update-pending" || reason == "system-job-busy")
    return 42806;
  if (reason == "system-playback-active" || reason == "live-edit-active")
    return 42807;
  if (reason == "boot-pvr-active")
    return 42808;
  if (reason == "boot-next-still-armed" || reason == "boot-result-unknown")
    return 42809;
  return 42810;
}

std::string Label(const Json& item)
{
  return item.at("label").get<std::string>() + " · " + item.at("partition").get<std::string>();
}
}

bool Available()
{
  return access(HELPER, X_OK) == 0 && access(EFIVARS, W_OK) == 0;
}

bool ValidTarget(std::string_view target)
{
  const auto digit = [](char c) { return c >= '0' && c <= '9'; };
  return target.size() == 69 && target[4] == '-' &&
      std::all_of(target.begin(), target.begin() + 4,
                  [&](char c) { return digit(c) || (c >= 'A' && c <= 'F'); }) &&
      std::all_of(target.begin() + 5, target.end(),
                  [&](char c) { return digit(c) || (c >= 'a' && c <= 'f'); });
}

Json List()
{
  if (!Available())
    return {{"version", 1}, {"ok", true}, {"available", false}, {"targets", Json::array()}};
  return Invoke("list");
}

Json Restart(std::string_view target)
{
  if (!ValidTarget(target))
    return Error("invalid-request");
  if (!Available() || !CServiceBroker::GetPowerManager().CanReboot())
    return Error("boot-firmware-unavailable");
  if (const auto reason = CDVPlaybackModes::StudioSystemBlocked(); !reason.empty())
    return Error(reason);
  if (!CServiceBroker::GetPVRManager().Get<PVR::GUI::PowerManagement>().CanSystemPowerdown(false))
    return Error("boot-pvr-active");

  // The helper arms BootNext and queues the reboot under the update lock.
  return Invoke("restart", std::string(target).c_str());
}

void OpenDialog()
{
  const auto result = List();
  if (!result.value("ok", false))
  {
    CGUIDialogOK::ShowAndGetInput(42800, ReasonLabel(result.value("reason", "")));
    return;
  }
  const auto& targets = result.at("targets");
  if (targets.empty())
  {
    CGUIDialogOK::ShowAndGetInput(42800, 42803);
    return;
  }
  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog)
    return;
  dialog->Reset();
  dialog->SetHeading(42800);
  for (const auto& target : targets)
    dialog->Add(Label(target));
  dialog->Open();
  const int selected = dialog->GetSelectedItem();
  if (selected < 0 || static_cast<size_t>(selected) >= targets.size())
    return;
  const auto& target = targets.at(selected);
  bool cancelled = false;
  if (!CGUIDialogYesNo::ShowAndGetInput(42800, Label(target), 42802, "", cancelled))
    return;
  const auto reply = Restart(target.at("target").get<std::string>());
  if (!reply.value("ok", false))
    CGUIDialogOK::ShowAndGetInput(42800, ReasonLabel(reply.value("reason", "")));
}
}
