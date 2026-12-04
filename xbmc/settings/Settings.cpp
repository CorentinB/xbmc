/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Settings.h"
#ifdef HAVE_DVBRIDGE
#include <algorithm>
#include <charconv>
#include <optional>
#endif
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/VideoRenderers/UpscalerSettings.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#include "cores/VideoPlayer/VideoRenderers/UpscalerPlaybackSelection.h"
#include "URL.h"
#include "dialogs/DVPlaybackModes.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "dialogs/GUIDialogSelect.h"
#include "filesystem/MultiPathDirectory.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/StackDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "storage/MediaManager.h"
#include "utils/URIUtils.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#endif

#include "Autorun.h"
#include "GUIPassword.h"
#include "LangInfo.h"
#include "addons/AddonSystemSettings.h"
#include "addons/Skin.h"
#include "application/AppParams.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "filesystem/File.h"
#include "guilib/GUIFontManager.h"
#include "guilib/StereoscopicsManager.h"
#include "input/keyboard/KeyboardLayoutManager.h"
#include "network/WakeOnAccess.h"
#include "network/upnp/UPnPSettings.h"

#include <mutex>
#if defined(TARGET_DARWIN_TVOS)
#include "platform/darwin/tvos/TVOSSettingsHandler.h"
#endif // defined(TARGET_DARWIN_TVOS)
#if defined(TARGET_DARWIN_EMBEDDED)
#include "SettingAddon.h"
#endif
#include "DiscSettings.h"
#include "SeekHandler.h"
#include "ServiceBroker.h"
#include "powermanagement/PowerTypes.h"
#include "profiles/ProfileManager.h"
#include "settings/DisplaySettings.h"
#include "settings/MediaSettings.h"
#include "settings/MediaSourceSettings.h"
#include "settings/PlayerSettings.h"
#include "settings/ServicesSettings.h"
#include "settings/SettingConditions.h"
#include "settings/SettingsComponent.h"
#include "settings/SkinSettings.h"
#include "settings/SubtitlesSettings.h"
#include "settings/lib/SettingsManager.h"
#include "utils/CharsetConverter.h"
#include "utils/RssManager.h"
#include "utils/StringUtils.h"
#include "utils/SystemInfo.h"
#include "utils/Variant.h"
#include "utils/XBMCTinyXML.h"
#include "utils/log.h"
#include "view/ViewStateSettings.h"

#define SETTINGS_XML_FOLDER "special://xbmc/system/settings/"

using namespace KODI;
using namespace XFILE;

bool CSettings::Initialize()
{
  std::unique_lock lock(m_critical);
  if (m_initialized)
    return false;

  // register custom setting types
  InitializeSettingTypes();
  // register custom setting controls
  InitializeControls();

  // option fillers and conditions need to be
  // initialized before the setting definitions
  InitializeOptionFillers();
  InitializeConditions();

  // load the settings definitions
  if (!InitializeDefinitions())
    return false;

  GetSettingsManager()->SetInitialized();

  InitializeISettingsHandlers();
  InitializeISubSettings();
  InitializeISettingCallbacks();

  m_initialized = true;

  return true;
}

void CSettings::RegisterSubSettings(ISubSettings* subSettings)
{
  if (!subSettings)
    return;

  std::unique_lock lock(m_critical);
  m_subSettings.insert(subSettings);
}

void CSettings::UnregisterSubSettings(ISubSettings* subSettings)
{
  if (!subSettings)
    return;

  std::unique_lock lock(m_critical);
  m_subSettings.erase(subSettings);
}

bool CSettings::Load()
{
  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  return Load(profileManager->GetSettingsFile());
}

bool CSettings::Load(const std::string &file)
{
  CXBMCTinyXML xmlDoc;
  bool updated = false;
  if (!XFILE::CFile::Exists(file) || !xmlDoc.LoadFile(file) ||
      !Load(xmlDoc.RootElement(), updated))
  {
    CLog::Log(LOGERROR, "CSettings: unable to load settings from {}, creating new default settings",
              file);
    if (!Reset())
      return false;

    if (!Load(file))
      return false;
  }
  // if the settings had to be updated, we need to save the changes
  else if (updated)
    return Save(file);

  return true;
}

bool CSettings::Load(const TiXmlElement* root)
{
  bool updated = false;
  return Load(root, updated);
}

bool CSettings::Save()
{
  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  return Save(profileManager->GetSettingsFile());
}

bool CSettings::Save(const std::string& file) const
{
  CXBMCTinyXML xmlDoc;
  if (!SaveValuesToXml(xmlDoc))
    return false;

  TiXmlElement* root = xmlDoc.RootElement();
  if (!root)
    return false;

  if (!Save(root))
    return false;

  return xmlDoc.SaveFile(file);
}

bool CSettings::Save(TiXmlNode* root) const
{
  std::unique_lock lock(m_critical);
  // save any ISubSettings implementations
  for (const auto& subSetting : m_subSettings)
  {
    if (!subSetting->Save(root))
      return false;
  }

  return true;
}

bool CSettings::LoadSetting(const TiXmlNode* node, const std::string& settingId) const
{
  return GetSettingsManager()->LoadSetting(node, settingId);
}

bool CSettings::GetBool(const std::string& id) const
{
  // Backward compatibility (skins use this setting)
  if (StringUtils::EqualsNoCase(id, "lookandfeel.enablemouse"))
    return CSettingsBase::GetBool(CSettings::SETTING_INPUT_ENABLEMOUSE);

  return CSettingsBase::GetBool(id);
}

void CSettings::Clear()
{
  std::unique_lock lock(m_critical);
  if (!m_initialized)
    return;

  GetSettingsManager()->Clear();

  for (auto& subSetting : m_subSettings)
    subSetting->Clear();

  m_initialized = false;
}

bool CSettings::Load(const TiXmlElement* root, bool& updated)
{
  if (!root)
    return false;

#ifdef HAVE_DVBRIDGE
  std::unique_ptr<TiXmlElement> migrated;
  bool hasHDR10PlusPreference = false;
  bool hasSDRPreference = false;
  bool hasProcessingPreference=false,legacyProcessing=false;
  for (const auto* setting = root->FirstChildElement("setting"); setting;
       setting = setting->NextSiblingElement("setting"))
  {
    const char* id = setting->Attribute("id");
    if (!id) continue;
    hasHDR10PlusPreference |= std::string_view(id) == "dvbridge.hdr10plussource";
    hasSDRPreference |= std::string_view(id) == "dvbridge.sdrpreset";
    hasProcessingPreference |= std::string_view(id)=="dvbridge.processingtweaks";
    legacyProcessing |= std::string_view(id).starts_with("dvbridge.") ||
        std::string_view(id)=="videoplayer.upscaler1080pandabove" ||
        std::string_view(id)=="videoplayer.upscalerbelow1080p";
  }
  for (const auto* setting = root->FirstChildElement("setting"); setting;
       setting = setting->NextSiblingElement("setting"))
  {
    const char* id = setting->Attribute("id");
    const char* value = setting->GetText();
    if (!id || !value) continue;
    const bool legacyHDR10Plus = std::string_view(id) == "dvbridge.hdr10source" &&
                               std::string_view(value) == "3";
    const bool retiredHDR10 = std::string_view(id) == "dvbridge.hdr10source" &&
                              std::string_view(value) == "7";
    const bool retiredSDRExpansion = std::string_view(id) == "dvbridge.sdrsource" &&
                                     std::string_view(value) == "1";
    const auto legacy = legacyHDR10Plus || retiredHDR10 ? std::optional<int>{0} :
        retiredSDRExpansion ? std::optional<int>{7} :
            std::string_view(id) == "dvbridge.outputmode" &&
            // The SDR preset first shipped alongside the reuse of value 6.
            (std::string_view(value) == "3" || (!hasSDRPreference && std::string_view(value) == "6")) ?
            std::optional<int>{5} : std::nullopt;
    if (!legacy) continue;
    if (!migrated) migrated.reset(root->Clone()->ToElement());
    if (legacyHDR10Plus && !hasHDR10PlusPreference)
    {
      auto* preference = new TiXmlElement("setting");
      preference->SetAttribute("id", "dvbridge.hdr10plussource");
      preference->LinkEndChild(new TiXmlText("3"));
      migrated->LinkEndChild(preference);
      hasHDR10PlusPreference = true;
    }
    for (auto* element = migrated->FirstChildElement("setting"); element;
         element = element->NextSiblingElement("setting"))
      if (element->Attribute("id") && std::string_view(element->Attribute("id")) == id)
      {
        element->Clear();
        element->LinkEndChild(new TiXmlText(std::to_string(*legacy).c_str()));
        element->RemoveAttribute("default");
        break;
      }
  }
  // Copy an explicitly stored legacy calibration once. Do not rename/delete
  // it: Adaptive and CM4 continue to own the original TV preferences.
  bool hasExpertPeak=false;
  bool hasExpertGamut=false;
  const TiXmlElement* legacyPeak=nullptr;
  const TiXmlElement* legacyGamut=nullptr;
  for(const auto* setting=root->FirstChildElement("setting");setting;
      setting=setting->NextSiblingElement("setting"))
  {
    const char* id=setting->Attribute("id");
    if(!id)continue;
    if(std::string_view(id)=="dvbridge.expertpeak")hasExpertPeak=true;
    if(std::string_view(id)=="dvbridge.expertgamut")hasExpertGamut=true;
    if(std::string_view(id)=="dvbridge.tvpeak")legacyPeak=setting;
    if(std::string_view(id)=="dvbridge.tvgamut")legacyGamut=setting;
  }
  if(!hasExpertPeak && legacyPeak && legacyPeak->GetText() &&
     (!legacyPeak->Attribute("default") || std::string_view(legacyPeak->Attribute("default"))!="true"))
  {
    if(!migrated)migrated.reset(root->Clone()->ToElement());
    for(const auto& entry : {std::pair{legacyPeak,"dvbridge.expertpeak"},
                            std::pair{legacyGamut,"dvbridge.expertgamut"}})
    {
      if(!entry.first || (entry.first==legacyGamut && hasExpertGamut))continue;
      auto* copy=entry.first->Clone()->ToElement();
      copy->SetAttribute("id",entry.second);copy->RemoveAttribute("default");
      migrated->LinkEndChild(copy);
    }
  }
  if (!hasProcessingPreference && legacyProcessing)
  {
    if (!migrated) migrated.reset(root->Clone()->ToElement());
    auto* setting=new TiXmlElement("setting");
    setting->SetAttribute("id","dvbridge.processingtweaks");
    setting->LinkEndChild(new TiXmlText("true"));
    migrated->LinkEndChild(setting);
  }
  if (migrated) root = migrated.get();
#endif

  if (!CSettingsBase::LoadValuesFromXml(root, updated))
    return false;
#ifdef HAVE_DVBRIDGE
  updated |= bool(migrated);
#endif

  return Load(static_cast<const TiXmlNode*>(root));
}

bool CSettings::Load(const TiXmlNode* settings)
{
  bool ok = true;
  std::unique_lock lock(m_critical);
  for (const auto& subSetting : m_subSettings)
    ok &= subSetting->Load(settings);

  return ok;
}

bool CSettings::Initialize(const std::string &file)
{
  CXBMCTinyXML xmlDoc;
  if (!xmlDoc.LoadFile(file.c_str()))
  {
    CLog::Log(LOGERROR, "CSettings: error loading settings definition from {}, Line {}\n{}", file,
              xmlDoc.ErrorRow(), xmlDoc.ErrorDesc());
    return false;
  }

  CLog::Log(LOGDEBUG, "CSettings: loaded settings definition from {}", file);

  return InitializeDefinitionsFromXml(xmlDoc);
}

bool CSettings::InitializeDefinitions()
{
  if (!Initialize(SETTINGS_XML_FOLDER "settings.xml"))
  {
    CLog::Log(LOGFATAL, "Unable to load settings definitions");
    return false;
  }
#if defined(TARGET_WINDOWS)
  if (CFile::Exists(SETTINGS_XML_FOLDER "windows.xml") && !Initialize(SETTINGS_XML_FOLDER "windows.xml"))
    CLog::Log(LOGFATAL, "Unable to load windows-specific settings definitions");
#if defined(TARGET_WINDOWS_DESKTOP)
  if (CFile::Exists(SETTINGS_XML_FOLDER "win32.xml") && !Initialize(SETTINGS_XML_FOLDER "win32.xml"))
    CLog::Log(LOGFATAL, "Unable to load win32-specific settings definitions");
#elif defined(TARGET_WINDOWS_STORE)
  if (CFile::Exists(SETTINGS_XML_FOLDER "win10.xml") && !Initialize(SETTINGS_XML_FOLDER "win10.xml"))
    CLog::Log(LOGFATAL, "Unable to load win10-specific settings definitions");
#endif
#elif defined(TARGET_ANDROID)
  if (CFile::Exists(SETTINGS_XML_FOLDER "android.xml") && !Initialize(SETTINGS_XML_FOLDER "android.xml"))
    CLog::Log(LOGFATAL, "Unable to load android-specific settings definitions");
#elif defined(TARGET_FREEBSD)
  if (CFile::Exists(SETTINGS_XML_FOLDER "freebsd.xml") && !Initialize(SETTINGS_XML_FOLDER "freebsd.xml"))
    CLog::Log(LOGFATAL, "Unable to load freebsd-specific settings definitions");
#elif defined(TARGET_WEBOS)
  if (CFile::Exists(SETTINGS_XML_FOLDER "webos.xml") &&
      !Initialize(SETTINGS_XML_FOLDER "webos.xml"))
    CLog::Log(LOGFATAL, "Unable to load webOS-specific settings definitions");
#elif defined(TARGET_LINUX)
  if (CFile::Exists(SETTINGS_XML_FOLDER "linux.xml") && !Initialize(SETTINGS_XML_FOLDER "linux.xml"))
    CLog::Log(LOGFATAL, "Unable to load linux-specific settings definitions");
#elif defined(TARGET_DARWIN)
  if (CFile::Exists(SETTINGS_XML_FOLDER "darwin.xml") && !Initialize(SETTINGS_XML_FOLDER "darwin.xml"))
    CLog::Log(LOGFATAL, "Unable to load darwin-specific settings definitions");
#if defined(TARGET_DARWIN_IOS)
  if (CFile::Exists(SETTINGS_XML_FOLDER "darwin_ios.xml") && !Initialize(SETTINGS_XML_FOLDER "darwin_ios.xml"))
    CLog::Log(LOGFATAL, "Unable to load ios-specific settings definitions");
#elif defined(TARGET_DARWIN_TVOS)
  if (CFile::Exists(SETTINGS_XML_FOLDER "darwin_tvos.xml") &&
      !Initialize(SETTINGS_XML_FOLDER "darwin_tvos.xml"))
    CLog::Log(LOGFATAL, "Unable to load tvos-specific settings definitions");
#endif
#endif

#if defined(PLATFORM_SETTINGS_FILE)
  if (CFile::Exists(SETTINGS_XML_FOLDER DEF_TO_STR_VALUE(PLATFORM_SETTINGS_FILE)) && !Initialize(SETTINGS_XML_FOLDER DEF_TO_STR_VALUE(PLATFORM_SETTINGS_FILE)))
    CLog::Log(LOGFATAL, "Unable to load platform-specific settings definitions ({})",
              DEF_TO_STR_VALUE(PLATFORM_SETTINGS_FILE));
#endif

  // load any custom visibility and default values before loading the special
  // appliance.xml so that appliances are able to overwrite even those values
  InitializeVisibility();
  InitializeDefaults();

  if (CFile::Exists(SETTINGS_XML_FOLDER "appliance.xml") && !Initialize(SETTINGS_XML_FOLDER "appliance.xml"))
    CLog::Log(LOGFATAL, "Unable to load appliance-specific settings definitions");

  return true;
}

void CSettings::InitializeSettingTypes()
{
  GetSettingsManager()->RegisterSettingType("addon", this);
  GetSettingsManager()->RegisterSettingType("date", this);
  GetSettingsManager()->RegisterSettingType("path", this);
  GetSettingsManager()->RegisterSettingType("time", this);
}

void CSettings::InitializeControls()
{
  GetSettingsManager()->RegisterSettingControl("toggle", this);
  GetSettingsManager()->RegisterSettingControl("spinner", this);
  GetSettingsManager()->RegisterSettingControl("edit", this);
  GetSettingsManager()->RegisterSettingControl("button", this);
  GetSettingsManager()->RegisterSettingControl("list", this);
  GetSettingsManager()->RegisterSettingControl("slider", this);
  GetSettingsManager()->RegisterSettingControl("range", this);
  GetSettingsManager()->RegisterSettingControl("title", this);
  GetSettingsManager()->RegisterSettingControl("colorbutton", this);
}

void CSettings::InitializeDefaults()
{
#ifdef HAVE_DVBRIDGE
  using namespace KODI::VIDEO::UPSCALER;
  if (!ExternalLabel(EXTERNAL_LAST).empty())
  {
    for (const auto* id : {AT_LEAST_1080P, BELOW_1080P})
      if (const auto setting = GetSettingsManager()->GetSetting(id))
        std::static_pointer_cast<CSettingInt>(setting)->SetDefault(EXTERNAL_LAST);
  }
#endif
  // set some default values if necessary
#if defined(TARGET_WINDOWS)
  // We prefer a fake fullscreen mode (window covering the screen rather than dedicated fullscreen)
  // as it works nicer with switching to other applications. However on some systems vsync is broken
  // when we do this (eg non-Aero on ATI in particular) and on others (AppleTV) we can't get XBMC to
  // the front
  if (g_sysinfo.IsAeroDisabled())
  {
    const SettingPtr setting =
        GetSettingsManager()->GetSetting(CSettings::SETTING_VIDEOSCREEN_FAKEFULLSCREEN);
    if (!setting)
      CLog::Log(LOGERROR, "Failed to load setting for: {}",
                CSettings::SETTING_VIDEOSCREEN_FAKEFULLSCREEN);
    else
      std::static_pointer_cast<CSettingBool>(setting)->SetDefault(false);
  }
#endif

  if (CServiceBroker::GetAppParams()->IsStandAlone())
  {
    const SettingPtr setting =
        GetSettingsManager()->GetSetting(CSettings::SETTING_POWERMANAGEMENT_SHUTDOWNSTATE);
    if (!setting)
      CLog::Log(LOGERROR, "Failed to load setting for: {}",
                CSettings::SETTING_POWERMANAGEMENT_SHUTDOWNSTATE);
    else
      std::static_pointer_cast<CSettingInt>(setting)->SetDefault(POWERSTATE_SHUTDOWN);
  }

  // Initialize deviceUUID if not already set, used in zeroconf advertisements.
  std::shared_ptr<CSettingString> deviceUUID = std::static_pointer_cast<CSettingString>(GetSettingsManager()->GetSetting(CSettings::SETTING_SERVICES_DEVICEUUID));
  if (deviceUUID->GetValue().empty())
  {
    const std::string& uuid = StringUtils::CreateUUID();
    const SettingPtr setting =
        GetSettingsManager()->GetSetting(CSettings::SETTING_SERVICES_DEVICEUUID);
    if (!setting)
      CLog::Log(LOGERROR, "Failed to load setting for: {}", CSettings::SETTING_SERVICES_DEVICEUUID);
    else
      std::static_pointer_cast<CSettingString>(setting)->SetValue(uuid);
  }
}

void CSettings::InitializeOptionFillers()
{
  // register setting option fillers
#ifdef HAVE_DVBRIDGE
  GetSettingsManager()->RegisterSettingOptionsFiller("cb1upscalers", KODI::VIDEO::UPSCALER::FillOptions);
#endif
#ifdef HAS_OPTICAL_DRIVE
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "audiocdactions", MEDIA_DETECT::CAutorun::SettingOptionAudioCdActionsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "videodiscactions", MEDIA_DETECT::CAutorun::SettingOptionVideoDiscActionsFiller);
#endif
  GetSettingsManager()->RegisterSettingOptionsFiller("charsets", CCharsetConverter::SettingOptionsCharsetsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("fonts", GUIFontManager::SettingOptionsFontsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "subtitlesfonts", SUBTITLES::CSubtitlesSettings::SettingOptionsSubtitleFontsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("languagenames", CLangInfo::SettingOptionsLanguageNamesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("refreshchangedelays", CDisplaySettings::SettingOptionsRefreshChangeDelaysFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("refreshrates", CDisplaySettings::SettingOptionsRefreshRatesFiller);

  GetSettingsManager()->RegisterSettingOptionsFiller(
      "regions", [](const std::shared_ptr<const CSetting>& setting, StringSettingOptions& list,
                    std::string& current)
      { CLangInfo::SettingOptionsRegionsFiller(setting, list, current, g_langInfo); });
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "shortdateformats", [](const std::shared_ptr<const CSetting>& setting,
                             StringSettingOptions& list, std::string& current)
      { CLangInfo::SettingOptionsShortDateFormatsFiller(setting, list, current, g_langInfo); });
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "longdateformats", [](const std::shared_ptr<const CSetting>& setting,
                            StringSettingOptions& list, std::string& current)
      { CLangInfo::SettingOptionsLongDateFormatsFiller(setting, list, current, g_langInfo); });
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "timeformats", [](const std::shared_ptr<const CSetting>& setting, StringSettingOptions& list,
                        std::string& current)
      { CLangInfo::SettingOptionsTimeFormatsFiller(setting, list, current, g_langInfo); });
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "24hourclockformats", [](const std::shared_ptr<const CSetting>& setting,
                               StringSettingOptions& list, std::string& current)
      { CLangInfo::SettingOptions24HourClockFormatsFiller(setting, list, current, g_langInfo); });
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "speedunits", [](const std::shared_ptr<const CSetting>& setting, StringSettingOptions& list,
                       std::string& current)
      { CLangInfo::SettingOptionsSpeedUnitsFiller(setting, list, current, g_langInfo); });
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "temperatureunits", [](const std::shared_ptr<const CSetting>& setting,
                             StringSettingOptions& list, std::string& current)
      { CLangInfo::SettingOptionsTemperatureUnitsFiller(setting, list, current, g_langInfo); });
  GetSettingsManager()->RegisterSettingOptionsFiller("rendermethods", CBaseRenderer::SettingOptionsRenderMethodsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("modes", CDisplaySettings::SettingOptionsModesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("resolutions", CDisplaySettings::SettingOptionsResolutionsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("screens", CDisplaySettings::SettingOptionsDispModeFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("stereoscopicmodes", CDisplaySettings::SettingOptionsStereoscopicModesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("preferedstereoscopicviewmodes", CDisplaySettings::SettingOptionsPreferredStereoscopicViewModesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("monitors", CDisplaySettings::SettingOptionsMonitorsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("cmsmodes", CDisplaySettings::SettingOptionsCmsModesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("cmswhitepoints", CDisplaySettings::SettingOptionsCmsWhitepointsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("cmsprimaries", CDisplaySettings::SettingOptionsCmsPrimariesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("cmsgammamodes", CDisplaySettings::SettingOptionsCmsGammaModesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("videoseeksteps", CSeekHandler::SettingOptionsSeekStepsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("startupwindows", ADDON::CSkinInfo::SettingOptionsStartupWindowsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("audiostreamlanguages", CLangInfo::SettingOptionsAudioStreamLanguagesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("subtitlestreamlanguages", CLangInfo::SettingOptionsSubtitleStreamLanguagesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("subtitledownloadlanguages", CLangInfo::SettingOptionsSubtitleDownloadlanguagesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("iso6391languages", CLangInfo::SettingOptionsISO6391LanguagesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("skincolors", ADDON::CSkinInfo::SettingOptionsSkinColorsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("skinfonts", ADDON::CSkinInfo::SettingOptionsSkinFontsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller("skinthemes", ADDON::CSkinInfo::SettingOptionsSkinThemesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "keyboardlayouts", KEYBOARD::CKeyboardLayoutManager::SettingOptionsKeyboardLayoutsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "smbversions", CServicesSettings::SettingOptionsSmbVersionsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "filechunksizes", CServicesSettings::SettingOptionsChunkSizesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "filecachebuffermodes", CServicesSettings::SettingOptionsBufferModesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "filecachememorysizes", CServicesSettings::SettingOptionsMemorySizesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "filecachereadfactors", CServicesSettings::SettingOptionsReadFactorsFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "filecachechunksizes", CServicesSettings::SettingOptionsCacheChunkSizesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "playerqueuetimesizes", CPlayerSettings::SettingOptionsQueueTimeSizesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "playerqueuedatasizes", CPlayerSettings::SettingOptionsQueueDataSizesFiller);
  GetSettingsManager()->RegisterSettingOptionsFiller(
      "playerfastforwardspeeds", CPlayerSettings::SettingOptionsFastForwardSpeeds);
}

void CSettings::UninitializeOptionFillers()
{
#ifdef HAVE_DVBRIDGE
  GetSettingsManager()->UnregisterSettingOptionsFiller("cb1upscalers");
#endif
  GetSettingsManager()->UnregisterSettingOptionsFiller("audiocdactions");
  GetSettingsManager()->UnregisterSettingOptionsFiller("videodiscactions");
  GetSettingsManager()->UnregisterSettingOptionsFiller("audiocdencoders");
  GetSettingsManager()->UnregisterSettingOptionsFiller("charsets");
  GetSettingsManager()->UnregisterSettingOptionsFiller("fontheights");
  GetSettingsManager()->UnregisterSettingOptionsFiller("fonts");
  GetSettingsManager()->UnregisterSettingOptionsFiller("subtitlesfonts");
  GetSettingsManager()->UnregisterSettingOptionsFiller("languagenames");
  GetSettingsManager()->UnregisterSettingOptionsFiller("refreshchangedelays");
  GetSettingsManager()->UnregisterSettingOptionsFiller("refreshrates");
  GetSettingsManager()->UnregisterSettingOptionsFiller("regions");
  GetSettingsManager()->UnregisterSettingOptionsFiller("shortdateformats");
  GetSettingsManager()->UnregisterSettingOptionsFiller("longdateformats");
  GetSettingsManager()->UnregisterSettingOptionsFiller("timeformats");
  GetSettingsManager()->UnregisterSettingOptionsFiller("24hourclockformats");
  GetSettingsManager()->UnregisterSettingOptionsFiller("speedunits");
  GetSettingsManager()->UnregisterSettingOptionsFiller("temperatureunits");
  GetSettingsManager()->UnregisterSettingOptionsFiller("rendermethods");
  GetSettingsManager()->UnregisterSettingOptionsFiller("resolutions");
  GetSettingsManager()->UnregisterSettingOptionsFiller("screens");
  GetSettingsManager()->UnregisterSettingOptionsFiller("stereoscopicmodes");
  GetSettingsManager()->UnregisterSettingOptionsFiller("preferedstereoscopicviewmodes");
  GetSettingsManager()->UnregisterSettingOptionsFiller("monitors");
  GetSettingsManager()->UnregisterSettingOptionsFiller("cmsmodes");
  GetSettingsManager()->UnregisterSettingOptionsFiller("cmswhitepoints");
  GetSettingsManager()->UnregisterSettingOptionsFiller("cmsprimaries");
  GetSettingsManager()->UnregisterSettingOptionsFiller("cmsgammamodes");
  GetSettingsManager()->UnregisterSettingOptionsFiller("videoseeksteps");
  GetSettingsManager()->UnregisterSettingOptionsFiller("shutdownstates");
  GetSettingsManager()->UnregisterSettingOptionsFiller("startupwindows");
  GetSettingsManager()->UnregisterSettingOptionsFiller("audiostreamlanguages");
  GetSettingsManager()->UnregisterSettingOptionsFiller("subtitlestreamlanguages");
  GetSettingsManager()->UnregisterSettingOptionsFiller("subtitledownloadlanguages");
  GetSettingsManager()->UnregisterSettingOptionsFiller("iso6391languages");
  GetSettingsManager()->UnregisterSettingOptionsFiller("skincolors");
  GetSettingsManager()->UnregisterSettingOptionsFiller("skinfonts");
  GetSettingsManager()->UnregisterSettingOptionsFiller("skinthemes");
#if defined(TARGET_LINUX)
  GetSettingsManager()->UnregisterSettingOptionsFiller("timezonecountries");
  GetSettingsManager()->UnregisterSettingOptionsFiller("timezones");
#endif // defined(TARGET_LINUX)
  GetSettingsManager()->UnregisterSettingOptionsFiller("verticalsyncs");
  GetSettingsManager()->UnregisterSettingOptionsFiller("keyboardlayouts");
  GetSettingsManager()->UnregisterSettingOptionsFiller("smbversions");
  GetSettingsManager()->UnregisterSettingOptionsFiller("filechunksizes");
  GetSettingsManager()->UnregisterSettingOptionsFiller("filecachebuffermodes");
  GetSettingsManager()->UnregisterSettingOptionsFiller("filecachememorysizes");
  GetSettingsManager()->UnregisterSettingOptionsFiller("filecachereadfactors");
  GetSettingsManager()->UnregisterSettingOptionsFiller("filecachechunksizes");
  GetSettingsManager()->UnregisterSettingOptionsFiller("playerqueuetimesizes");
  GetSettingsManager()->UnregisterSettingOptionsFiller("playerqueuedatasizes");
  GetSettingsManager()->UnregisterSettingOptionsFiller("playerfastforwardspeeds");
}

void CSettings::InitializeConditions()
{
  CSettingConditions::Initialize();

  // add basic conditions
  const CSettingConditions::SimpleConditions& simpleConditions =
      CSettingConditions::GetSimpleConditions();
  for (const auto& simpleCondition : simpleConditions)
    GetSettingsManager()->AddCondition(simpleCondition);

  // add more complex conditions
  const CSettingConditions::ComplexConditions& complexConditions =
      CSettingConditions::GetComplexConditions();
  for (const auto& [identifier, condition] : complexConditions)
    GetSettingsManager()->AddDynamicCondition(identifier, condition);
}

void CSettings::UninitializeConditions()
{
  CSettingConditions::Deinitialize();
}

#ifdef HAVE_DVBRIDGE
namespace
{
using namespace KODI::VIDEO::UPSCALER;

constexpr auto FOLDER_RULE = "videoplayer.upscalerfolderrule";

struct FolderRule
{
  std::string folder;
  int method{VS_SCALINGMETHOD_ANIME4K};
};

FolderRule ReadFolderRule(const CSettings& settings)
{
  const auto value = settings.GetString(FOLDER_RULE);
  const auto split = value.find(':');
  int method;
  if (split != std::string::npos && split + 1 < value.size())
  {
    const auto end = value.data() + split;
    const auto parsed = std::from_chars(value.data(), end, method);
    if (parsed.ec == std::errc{} && parsed.ptr == end)
      return {value.substr(split + 1), method};
  }
  return {};
}

std::string FolderComparablePath(const std::string& path)
{
  const auto translated = CSpecialProtocol::TranslatePath(path);
  if (!URIUtils::IsURL(translated))
    return URIUtils::GetRealPath(translated);

  CURL url{translated};
  url.SetOptions({});
  url.SetProtocolOptions({});
  return URIUtils::GetRealPath(url.GetWithoutUserDetails());
}

bool InUpscalerFolder(const std::string& file, const std::string& folder)
{
  if (file.empty() || folder.empty())
    return false;
  const auto path = FolderComparablePath(URIUtils::IsStack(file) ?
      XFILE::CStackDirectory::GetFirstStackedFile(file) : file);
  if (URIUtils::IsMultiPath(folder))
  {
    std::vector<std::string> paths;
    XFILE::CMultiPathDirectory::GetPaths(folder, paths);
    return std::ranges::any_of(paths, [&](const auto& member) {
      return URIUtils::PathHasParent(path, FolderComparablePath(member));
    });
  }
  return URIUtils::PathHasParent(path, FolderComparablePath(folder));
}

void EditFolderUpscaler(CSettings& settings)
{
  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager()
      .GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog)
    return;

  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto original = ReadFolderRule(settings);
  auto draft = original;
  int focus = 0;
  while (true)
  {
    const auto name = Name(draft.method);
    dialog->Reset();
    dialog->SetHeading(strings.Get(41312));
    dialog->Add(fmt::format("{}: {}", strings.Get(41317), draft.folder.empty() ?
        strings.Get(231) : CURL{draft.folder}.GetWithoutUserDetails()));
    dialog->Add(fmt::format("{}: {}", strings.Get(41316), name.empty() ? strings.Get(231) : name));
    if (!original.folder.empty())
      dialog->Add(strings.Get(41315));
    dialog->EnableButton(!draft.folder.empty() && !name.empty(), 190);
    dialog->SetSelected(focus);
    dialog->Open();
    if (dialog->IsButtonPressed())
    {
      if (settings.SetString(FOLDER_RULE, fmt::format("{}:{}", draft.method, draft.folder)))
        settings.Save();
      return;
    }
    focus = dialog->GetSelectedItem();
    if (!dialog->IsConfirmed())
      return;

    if (focus == 0)
    {
      std::vector<CMediaSource> shares;
      if (const auto* sources = CMediaSourceSettings::GetInstance().GetSources("video"))
        shares = *sources;
      auto& media = CServiceBroker::GetMediaManager();
      media.GetLocalDrives(shares);
      media.GetRemovableDrives(shares);
      media.GetNetworkLocations(shares);
      auto folder = draft.folder;
      if (CGUIDialogFileBrowser::ShowAndGetDirectory(shares, strings.Get(41317), folder))
      {
        if (URIUtils::IsMultiPath(folder))
        {
          std::vector<std::string> paths;
          XFILE::CMultiPathDirectory::GetPaths(folder, paths);
          for (auto& path : paths)
            path = FolderComparablePath(path);
          folder = XFILE::CMultiPathDirectory::ConstructMultiPath(paths);
        }
        else
          folder = FolderComparablePath(folder);
        draft.folder = std::move(folder);
      }
    }
    else if (focus == 1)
    {
      IntegerSettingOptions options;
      int current = draft.method;
      FillOptions({}, options, current);
      dialog->Reset();
      dialog->SetHeading(strings.Get(41316));
      int selected = 0;
      for (const auto& option : options)
      {
        const int row = dialog->Add(option.label);
        if (option.value == current)
          selected = row;
      }
      dialog->SetSelected(selected);
      dialog->Open();
      const int chosen = dialog->GetSelectedItem();
      if (dialog->IsConfirmed() && chosen >= 0 && static_cast<size_t>(chosen) < options.size())
        draft.method = options[chosen].value;
    }
    else if (focus == 2)
    {
      if (settings.SetString(FOLDER_RULE, {}))
        settings.Save();
      return;
    }
    else
      return;
  }
}

class UpscalerPreferences final : public ISettingsHandler, public ISettingCallback
{
public:
  void OnSettingsLoaded() override
  {
    using namespace KODI::VIDEO::UPSCALER;
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    Set(AT_LEAST_1080P, settings->GetInt(AT_LEAST_1080P));
    Set(BELOW_1080P, settings->GetInt(BELOW_1080P));
  }

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override
  {
    Set(setting->GetId(),
        std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
  }

  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override
  {
    if (setting->GetId() == BY_FOLDER)
      EditFolderUpscaler(*CServiceBroker::GetSettingsComponent()->GetSettings());
  }

  int Requested(bool atLeast1080p) const
  {
    const int preference = (atLeast1080p ? atLeast1080pMethod : below1080pMethod).load(std::memory_order_relaxed);
    return playback.Resolve(preference);
  }

  KODI::VIDEO::UPSCALER::PlaybackSelection playback;

private:
  void Set(const std::string& id, int method)
  {
    using namespace KODI::VIDEO::UPSCALER;
    auto& preference = id == AT_LEAST_1080P ? atLeast1080pMethod : below1080pMethod;
    preference.store(Label(method) || !ExternalLabel(method).empty() ? method : KODI_DEFAULT,
                     std::memory_order_relaxed);
  }

  std::atomic<int> below1080pMethod{KODI::VIDEO::UPSCALER::KODI_DEFAULT};
  std::atomic<int> atLeast1080pMethod{KODI::VIDEO::UPSCALER::KODI_DEFAULT};
};
UpscalerPreferences upscalerPreferences;
} // namespace

std::string KODI::VIDEO::UPSCALER::Name(int method)
{
  if (const int label = Label(method))
    return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(label);
  return ExternalLabel(method);
}

void KODI::VIDEO::UPSCALER::FillOptions(const std::shared_ptr<const CSetting>&,
                                      IntegerSettingOptions& options,
                                      int& current)
{
  constexpr int methods[] = {KODI_DEFAULT, EXTERNAL_FIRST, EXTERNAL_LAST,
                             VS_SCALINGMETHOD_AUTO, VS_SCALINGMETHOD_NEAREST,
                             VS_SCALINGMETHOD_LINEAR, VS_SCALINGMETHOD_CUBIC_B_SPLINE,
                             VS_SCALINGMETHOD_CUBIC_MITCHELL, VS_SCALINGMETHOD_CUBIC_CATMULL,
                             VS_SCALINGMETHOD_CUBIC_0_075, VS_SCALINGMETHOD_CUBIC_0_1,
                             VS_SCALINGMETHOD_LANCZOS2, VS_SCALINGMETHOD_LANCZOS3_FAST,
                             VS_SCALINGMETHOD_LANCZOS3, VS_SCALINGMETHOD_SPLINE36_FAST,
                             VS_SCALINGMETHOD_SPLINE36, VS_SCALINGMETHOD_FSR1,
                             VS_SCALINGMETHOD_FSR1_RCAS, VS_SCALINGMETHOD_FSRCNNX,
                             VS_SCALINGMETHOD_ANIME4K, VS_SCALINGMETHOD_ANIME4K_HQ};
  bool available = false;
  for (const int method : methods)
  {
    const auto name = Name(method);
    if (!name.empty())
    {
      options.emplace_back(name, method);
      available |= method == current;
    }
  }
  if (!available)
    current = KODI_DEFAULT;
}

int KODI::VIDEO::UPSCALER::Get(unsigned int sourceWidth, unsigned int sourceHeight, int kodi)
{
  return Select(upscalerPreferences.Requested(IsAtLeast1080p(sourceWidth, sourceHeight)), kodi);
}

int KODI::VIDEO::UPSCALER::Requested(unsigned int sourceWidth, unsigned int sourceHeight)
{
  return FolderMethod().value_or(
      upscalerPreferences.Requested(IsAtLeast1080p(sourceWidth, sourceHeight)));
}

uint64_t KODI::VIDEO::UPSCALER::BeginPlayback(const std::string& path)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto rule = ReadFolderRule(*settings);
  const bool active = InUpscalerFolder(path, rule.folder) && !Name(rule.method).empty();
  return upscalerPreferences.playback.Begin(active ? std::optional{rule.method} : std::nullopt);
}

std::optional<int> KODI::VIDEO::UPSCALER::FolderMethod()
{
  return upscalerPreferences.playback.FolderMethod();
}

std::string KODI::VIDEO::UPSCALER::FolderSettingLabel()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto rule = ReadFolderRule(*settings);
  const auto name = rule.folder.empty() ? std::string{} : Name(rule.method);
  return name.empty() ?
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13106) : name;
}
void KODI::VIDEO::UPSCALER::EndPlayback(uint64_t token) { upscalerPreferences.playback.End(token); }
uint64_t KODI::VIDEO::UPSCALER::PlaybackToken() { return upscalerPreferences.playback.Token(); }
bool KODI::VIDEO::UPSCALER::SetPlaybackMethod(uint64_t token, int method)
{
  return (Label(method) || !ExternalLabel(method).empty()) && upscalerPreferences.playback.Set(token, method);
}
#endif

void CSettings::InitializeISettingsHandlers()
{
#ifdef HAVE_DVBRIDGE
  GetSettingsManager()->RegisterSettingsHandler(&upscalerPreferences);
  GetSettingsManager()->RegisterSettingsHandler(&CDVPlaybackModes::GetInstance());
#endif
  // register ISettingsHandler implementations
  // The order of these matters! Handlers are processed in the order they were registered.
  GetSettingsManager()->RegisterSettingsHandler(&CMediaSourceSettings::GetInstance());
#ifdef HAS_UPNP
  GetSettingsManager()->RegisterSettingsHandler(&CUPnPSettings::GetInstance());
#endif
  GetSettingsManager()->RegisterSettingsHandler(&CWakeOnAccess::GetInstance());
  GetSettingsManager()->RegisterSettingsHandler(&CRssManager::GetInstance());
  GetSettingsManager()->RegisterSettingsHandler(&g_langInfo);
  GetSettingsManager()->RegisterSettingsHandler(&CMediaSettings::GetInstance());
}

void CSettings::UninitializeISettingsHandlers()
{
#ifdef HAVE_DVBRIDGE
  GetSettingsManager()->UnregisterSettingsHandler(&CDVPlaybackModes::GetInstance());
  GetSettingsManager()->UnregisterSettingsHandler(&upscalerPreferences);
#endif
  // unregister ISettingsHandler implementations
  GetSettingsManager()->UnregisterSettingsHandler(&CMediaSettings::GetInstance());
  GetSettingsManager()->UnregisterSettingsHandler(&g_langInfo);
  GetSettingsManager()->UnregisterSettingsHandler(&CRssManager::GetInstance());
  GetSettingsManager()->UnregisterSettingsHandler(&CWakeOnAccess::GetInstance());
#ifdef HAS_UPNP
  GetSettingsManager()->UnregisterSettingsHandler(&CUPnPSettings::GetInstance());
#endif
  GetSettingsManager()->UnregisterSettingsHandler(&CMediaSourceSettings::GetInstance());
}

void CSettings::InitializeISubSettings()
{
  // register ISubSettings implementations
  RegisterSubSettings(&CDisplaySettings::GetInstance());
  RegisterSubSettings(&CMediaSettings::GetInstance());
  RegisterSubSettings(&CSkinSettings::GetInstance());
  RegisterSubSettings(&g_sysinfo);
  RegisterSubSettings(&CViewStateSettings::GetInstance());
}

void CSettings::UninitializeISubSettings()
{
  // unregister ISubSettings implementations
  UnregisterSubSettings(&CDisplaySettings::GetInstance());
  UnregisterSubSettings(&CMediaSettings::GetInstance());
  UnregisterSubSettings(&CSkinSettings::GetInstance());
  UnregisterSubSettings(&g_sysinfo);
  UnregisterSubSettings(&CViewStateSettings::GetInstance());
}

void CSettings::InitializeISettingCallbacks()
{
#ifdef HAVE_DVBRIDGE
  GetSettingsManager()->RegisterCallback(&upscalerPreferences,
      {KODI::VIDEO::UPSCALER::AT_LEAST_1080P, KODI::VIDEO::UPSCALER::BELOW_1080P,
       KODI::VIDEO::UPSCALER::BY_FOLDER});
  GetSettingsManager()->RegisterCallback(&CDVPlaybackModes::GetInstance(),
      {"dvbridge.processingtweaks","dvbridge.configureprofile","dvbridge.expertblack","dvbridge.expertblackcustom",
       "dvbridge.legacycircuits", "dvbridge.outputmode", "dvbridge.hdr10source",
       "dvbridge.playback", "dvbridge.lldvformat", "dvbridge.sdrgamut",
       "dvbridge.circuitprofiles", "dvbridge.resetsettings"});
#endif
  // register any ISettingCallback implementations
  GetSettingsManager()->RegisterCallback(
      &CMediaSettings::GetInstance(),
      {CSettings::SETTING_MUSICLIBRARY_CLEANUP, CSettings::SETTING_MUSICLIBRARY_EXPORT,
       CSettings::SETTING_MUSICLIBRARY_IMPORT, CSettings::SETTING_MUSICFILES_TRACKFORMAT,
       CSettings::SETTING_VIDEOLIBRARY_FLATTENTVSHOWS,
       CSettings::SETTING_VIDEOLIBRARY_GROUPMOVIESETS, CSettings::SETTING_VIDEOLIBRARY_CLEANUP,
       CSettings::SETTING_VIDEOLIBRARY_IMPORT, CSettings::SETTING_VIDEOLIBRARY_EXPORT,
       CSettings::SETTING_VIDEOLIBRARY_SHOWUNWATCHEDPLOTS,
       CSettings::SETTING_MAINTENANCE_CLEANIMAGECACHE});

  GetSettingsManager()->RegisterCallback(
      &CDisplaySettings::GetInstance(),
      {CSettings::SETTING_VIDEOSCREEN_SCREEN, CSettings::SETTING_VIDEOSCREEN_RESOLUTION,
       CSettings::SETTING_VIDEOSCREEN_SCREENMODE, CSettings::SETTING_VIDEOSCREEN_MONITOR,
       CSettings::SETTING_VIDEOSCREEN_PREFEREDSTEREOSCOPICMODE,
       CSettings::SETTING_VIDEOSCREEN_3DLUT, CSettings::SETTING_VIDEOSCREEN_DISPLAYPROFILE,
       CSettings::SETTING_VIDEOSCREEN_BLANKDISPLAYS, CSettings::SETTING_VIDEOSCREEN_WHITELIST,
       CSettings::SETTING_VIDEOSCREEN_10BITSURFACES});

  GetSettingsManager()->RegisterCallback(&g_charsetConverter, {CSettings::SETTING_SUBTITLES_CHARSET,
                                                               CSettings::SETTING_LOCALE_CHARSET});

  GetSettingsManager()->RegisterCallback(
      &g_langInfo,
      {CSettings::SETTING_LOCALE_AUDIOLANGUAGE, CSettings::SETTING_LOCALE_SUBTITLELANGUAGE,
       CSettings::SETTING_LOCALE_LANGUAGE, CSettings::SETTING_LOCALE_COUNTRY,
       CSettings::SETTING_LOCALE_SHORTDATEFORMAT, CSettings::SETTING_LOCALE_LONGDATEFORMAT,
       CSettings::SETTING_LOCALE_TIMEFORMAT, CSettings::SETTING_LOCALE_USE24HOURCLOCK,
       CSettings::SETTING_LOCALE_TEMPERATUREUNIT, CSettings::SETTING_LOCALE_SPEEDUNIT});

  GetSettingsManager()->RegisterCallback(&g_passwordManager,
                                         {CSettings::SETTING_MASTERLOCK_LOCKCODE});

  GetSettingsManager()->RegisterCallback(&CRssManager::GetInstance(),
                                         {CSettings::SETTING_LOOKANDFEEL_RSSEDIT});

#if defined(TARGET_DARWIN_TVOS)
  GetSettingsManager()->RegisterCallback(&CTVOSInputSettings::GetInstance(),
                                         {CSettings::SETTING_INPUT_SIRIREMOTEIDLETIMERENABLED,
                                          CSettings::SETTING_INPUT_SIRIREMOTEIDLETIME,
                                          CSettings::SETTING_INPUT_SIRIREMOTEHORIZONTALSENSITIVITY,
                                          CSettings::SETTING_INPUT_SIRIREMOTEVERTICALSENSITIVITY});
#endif

  GetSettingsManager()->RegisterCallback(&ADDON::CAddonSystemSettings::GetInstance(),
                                         {CSettings::SETTING_ADDONS_SHOW_RUNNING,
                                          CSettings::SETTING_ADDONS_MANAGE_DEPENDENCIES,
                                          CSettings::SETTING_ADDONS_REMOVE_ORPHANED_DEPENDENCIES,
                                          CSettings::SETTING_ADDONS_ALLOW_UNKNOWN_SOURCES});

  GetSettingsManager()->RegisterCallback(&CWakeOnAccess::GetInstance(),
                                         {CSettings::SETTING_POWERMANAGEMENT_WAKEONACCESS});

#ifdef HAVE_LIBBLURAY
  GetSettingsManager()->RegisterCallback(&CDiscSettings::GetInstance(),
                                         {CSettings::SETTING_DISC_PLAYBACK});
#endif
}

void CSettings::UninitializeISettingCallbacks()
{
#ifdef HAVE_DVBRIDGE
  GetSettingsManager()->UnregisterCallback(&CDVPlaybackModes::GetInstance());
  GetSettingsManager()->UnregisterCallback(&upscalerPreferences);
#endif
  GetSettingsManager()->UnregisterCallback(&CMediaSettings::GetInstance());
  GetSettingsManager()->UnregisterCallback(&CDisplaySettings::GetInstance());
  GetSettingsManager()->UnregisterCallback(&g_charsetConverter);
  GetSettingsManager()->UnregisterCallback(&g_langInfo);
  GetSettingsManager()->UnregisterCallback(&g_passwordManager);
  GetSettingsManager()->UnregisterCallback(&CRssManager::GetInstance());
  GetSettingsManager()->UnregisterCallback(&CWakeOnAccess::GetInstance());
#ifdef HAVE_LIBBLURAY
  GetSettingsManager()->UnregisterCallback(&CDiscSettings::GetInstance());
#endif
}

bool CSettings::Reset()
{
  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  const std::string settingsFile = profileManager->GetSettingsFile();

  // try to delete the settings file
  if (XFILE::CFile::Exists(settingsFile, false) && !XFILE::CFile::Delete(settingsFile))
    CLog::Log(LOGWARNING, "Unable to delete old settings file at {}", settingsFile);

  // unload any loaded settings
  Unload();

  // try to save the default settings
  if (!Save())
  {
    CLog::Log(LOGWARNING, "Failed to save the default settings to {}", settingsFile);
    return false;
  }

  return true;
}
