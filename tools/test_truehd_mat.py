"""Replay a codec flush with the production TrueHD MAT packer and reset handler."""

from pathlib import Path
import subprocess
import tempfile
import unittest


XBMC = Path(__file__).resolve().parents[1] / 'xbmc'
UTILS = XBMC / 'cores/AudioEngine/Utils'
CODEC = XBMC / 'cores/VideoPlayer/DVDCodecs/Audio/DVDAudioCodecPassthrough.cpp'


class TrueHDSeek(unittest.TestCase):
    def test_seek_starts_with_a_clean_mat_burst(self):
        source = CODEC.read_text()
        start = source.index('void CDVDAudioCodecPassthrough::Reset()')
        reset = source[start:source.index('\n}', start) + 2]
        driver = r'''
#include "PackerMAT.h"
#include <array>
#include <cassert>
#include <deque>
#include <memory>

constexpr double DVD_NOPTS_VALUE = -1;
struct CDVDAudioCodecPassthrough
{
  std::unique_ptr<CPackerMAT> m_packerMAT;
  unsigned int m_trueHDoffset{}, m_eac3InputBytes{}, m_eac3FramesPerBurst{}, m_eac3Frames{};
  unsigned int m_dataSize{}, m_bufferSize{}, m_backlogSize{};
  double m_currentPts{}, m_nextPts{};
  std::deque<int> m_eac3Timestamps;
  struct { void Reset() {} } m_parser;
  void Reset();
};
@RESET@

bool Feed(CPackerMAT& packer, unsigned index, bool major, uint8_t marker)
{
  std::array<uint8_t, 160> unit{};
  const unsigned time = index * 40;
  unit[2] = time >> 8;
  unit[3] = time;
  if (major)
  {
    unit[4] = 0xf8;
    unit[5] = 0x72;
    unit[6] = 0x6f;
    unit[7] = 0xba;
  }
  unit[64] = marker;
  return packer.PackTrueHD(unit.data(), unit.size());
}

int main()
{
  CDVDAudioCodecPassthrough codec;
  codec.Reset();
  assert(!codec.m_packerMAT);
  for (unsigned before : {1u, 10u, 23u, 25u, 53u})
  {
    codec.m_packerMAT = std::make_unique<CPackerMAT>();
    for (unsigned i = 0; i < before; ++i)
      Feed(*codec.m_packerMAT, i, i == 0, 0x55);

    codec.Reset();
    auto& after = *codec.m_packerMAT;
    assert(after.GetOutputFrame().empty());
    assert(!Feed(after, before, false, 0x55));
    CPackerMAT fresh;
    int bursts = 0;
    for (unsigned i = 0; i < 50; ++i)
    {
      const bool ready = Feed(after, before + 1 + i, i == 0, 0x66);
      assert(ready == Feed(fresh, before + 1 + i, i == 0, 0x66));
      if (ready)
      {
        auto packet = after.GetOutputFrame();
        assert(packet.size() == 61440 && packet == fresh.GetOutputFrame());
        ++bursts;
      }
    }
    assert(bursts == 2);
  }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / 'utils').mkdir()
            (work / 'utils/log.h').write_text(
                'enum { LOGINFO, LOGDEBUG };\n'
                'struct CLog { template<class... T> static void Log(T&&...) {} };\n')
            test = work / 'seek.cpp'
            test.write_text(driver.replace('@RESET@', reset))
            subprocess.run(['g++', '-std=c++20', '-I', work, '-I', XBMC, '-I', UTILS,
                            test, UTILS / 'PackerMAT.cpp', XBMC / 'utils/BitstreamReader.cpp',
                            '-o', work / 'seek'], check=True)
            subprocess.run([work / 'seek'], cwd=work, check=True)


if __name__ == '__main__':
    unittest.main()
