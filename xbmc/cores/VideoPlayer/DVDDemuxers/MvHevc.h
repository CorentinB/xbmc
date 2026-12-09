/*
 *  Copyright (C) 2026 LibreELEC Hades contributors
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace KODI::VIDEO::MVHEVC
{

constexpr size_t Be16(const uint8_t* data)
{
  return (static_cast<size_t>(data[0]) << 8) | data[1];
}

/*!
 * \name MV-HEVC: the second view is a second layer of the stream
 * @{
 */

namespace DETAIL
{
inline constexpr int HEVC_NAL_VPS = 32;
inline constexpr int HEVC_NAL_SPS = 33;
inline constexpr int HEVC_NAL_PPS = 34;
//! scalability_mask_flag[1], multiview, of the 16 flags as they are read (the first one highest)
inline constexpr uint32_t HEVC_SCALABILITY_MULTIVIEW = 1u << 14;

/*!
 * \brief The bits of a NAL unit as its syntax has them: without the bytes that the stream
 *        inserts so that no start code stands inside a unit (emulation_prevention_three_byte)
 *
 * Reading past the end gives zeros and is remembered: a field that was not all there makes the
 * whole reading worth nothing (Ok()).
 */
class Rbsp
{
public:
  //! \param skip bytes of the unit not read (its header)
  Rbsp(const uint8_t* nal, size_t size, size_t skip)
  {
    m_data.reserve(size);
    unsigned int zeros = 0;
    for (size_t i = skip; i < size; ++i)
    {
      if (zeros >= 2 && nal[i] == 3)
      {
        zeros = 0;
        continue;
      }
      m_data.push_back(nal[i]);
      zeros = nal[i] == 0 ? zeros + 1 : 0;
    }
  }

  uint32_t Bits(unsigned int count)
  {
    uint32_t value = 0;
    for (unsigned int i = 0; i < count; ++i)
    {
      uint32_t bit = 0;
      if (m_bit / 8 < m_data.size())
        bit = (m_data[m_bit / 8] >> (7 - m_bit % 8)) & 1;
      else
        m_overrun = true;
      ++m_bit;
      value = value << 1 | bit;
    }
    return value;
  }
  bool Bit() { return Bits(1) != 0; }
  void Skip(size_t count)
  {
    m_bit += count;
    if (m_bit > 8 * m_data.size())
      m_overrun = true;
  }
  //! An Exp-Golomb code (ue(v)) of up to 31 leading zeros; a longer one is no reading
  uint32_t Ue()
  {
    unsigned int zeros = 0;
    while (!Bit())
    {
      if (++zeros > 31 || m_overrun)
      {
        m_overrun = true;
        return 0;
      }
    }
    return static_cast<uint32_t>((uint64_t{1} << zeros) - 1 + Bits(zeros));
  }
  void Align() { m_bit = (m_bit + 7) / 8 * 8; }
  bool Ok() const { return !m_overrun; }

private:
  std::vector<uint8_t> m_data;
  size_t m_bit{0};
  bool m_overrun{false};
};

//! profile_tier_level() (ITU-T H.265 7.3.3), skipped
inline void SkipProfileTierLevel(Rbsp& bits, bool profilePresent, unsigned int maxSubLayersMinus1)
{
  // general_profile_space to general_inbld_flag: 88 bits whatever the profile says
  if (profilePresent)
    bits.Skip(88);
  bits.Skip(8); // general_level_idc
  bool profile[8] = {};
  bool level[8] = {};
  for (unsigned int i = 0; i < maxSubLayersMinus1; ++i)
  {
    profile[i] = bits.Bit();
    level[i] = bits.Bit();
  }
  if (maxSubLayersMinus1 > 0)
    bits.Skip(2 * (8 - maxSubLayersMinus1)); // reserved_zero_2bits
  for (unsigned int i = 0; i < maxSubLayersMinus1; ++i)
  {
    if (profile[i])
      bits.Skip(88);
    if (level[i])
      bits.Skip(8);
  }
}

//! sub_layer_hrd_parameters() (E.2.3), skipped
inline void SkipSubLayerHrd(Rbsp& bits, unsigned int cpbCount, bool subPicture)
{
  for (unsigned int i = 0; i < cpbCount; ++i)
  {
    bits.Ue(); // bit_rate_value_minus1
    bits.Ue(); // cpb_size_value_minus1
    if (subPicture)
    {
      bits.Ue(); // cpb_size_du_value_minus1
      bits.Ue(); // bit_rate_du_value_minus1
    }
    bits.Skip(1); // cbr_flag
  }
}

//! hrd_parameters() (E.2.2), skipped; false where a count is beyond what it may be
inline bool SkipHrd(Rbsp& bits, bool commonInfPresent, unsigned int maxSubLayersMinus1)
{
  bool nal = false;
  bool vcl = false;
  bool subPicture = false;
  if (commonInfPresent)
  {
    nal = bits.Bit();
    vcl = bits.Bit();
    if (nal || vcl)
    {
      subPicture = bits.Bit();
      if (subPicture)
        bits.Skip(8 + 5 + 1 + 5);
      bits.Skip(4 + 4); // bit_rate_scale, cpb_size_scale
      if (subPicture)
        bits.Skip(4); // cpb_size_du_scale
      bits.Skip(5 + 5 + 5);
    }
  }
  for (unsigned int i = 0; i <= maxSubLayersMinus1; ++i)
  {
    const bool fixedGeneral = bits.Bit();
    const bool fixedWithinCvs = fixedGeneral ? true : bits.Bit();
    bool lowDelay = false;
    if (fixedWithinCvs)
      bits.Ue(); // elemental_duration_in_tc_minus1
    else
      lowDelay = bits.Bit();
    unsigned int cpbCount = 1;
    if (!lowDelay)
    {
      const uint32_t minus1 = bits.Ue();
      if (minus1 > 31)
        return false;
      cpbCount = minus1 + 1;
    }
    if (nal)
      SkipSubLayerHrd(bits, cpbCount, subPicture);
    if (vcl)
      SkipSubLayerHrd(bits, cpbCount, subPicture);
  }
  return bits.Ok();
}

/*!
 * \brief The layer of the second view, where a video parameter set declares a stream of two
 *        views that FFmpeg's HEVC decoder decodes
 * \param nal the set, with its header of two bytes
 * \return the nuh_layer_id of the second view; nothing where the set declares anything else
 *
 * What that decoder takes (libavcodec/hevc/ps.c, decode_vps_ext()): a base layer in the stream
 * (vps_base_layer_internal_flag and vps_base_layer_available_flag), two layers and no more
 * (vps_max_layers_minus1 equal to 1), at most two layer sets, and an extension of the set whose
 * only scalability is multiview. A set that declares one layer is one of a 2D stream; one of
 * three views or more, of another scalability (spatial, SNR, depth) or of an auxiliary layer (an
 * alpha channel, which x265 also marks as multiview) is not a stereoscopic pair that the decoder
 * gives: that stream stays the 2D stream it always was. The fields are read as ITU-T H.265 7.3.2.1
 * and F.7.3.2.1.1 lay them out, up to the layer of the second view
 * (layer_id_in_nuh[1], or 1 where the set does not say it).
 */
inline std::optional<int> SecondViewLayerOfVps(const uint8_t* nal, size_t size)
{
  if (!nal || size < 6 || size > 0xffff)
    return std::nullopt;
  Rbsp bits(nal, size, 2);
  bits.Skip(4); // vps_video_parameter_set_id
  const bool baseInternal = bits.Bit();
  const bool baseAvailable = bits.Bit();
  const uint32_t maxLayersMinus1 = bits.Bits(6);
  const uint32_t maxSubLayersMinus1 = bits.Bits(3);
  bits.Skip(1); // vps_temporal_id_nesting_flag
  if (!baseInternal || !baseAvailable || maxLayersMinus1 != 1 || maxSubLayersMinus1 > 6 ||
      bits.Bits(16) != 0xffff)
    return std::nullopt;

  SkipProfileTierLevel(bits, true, maxSubLayersMinus1);
  const bool orderingPresent = bits.Bit();
  for (uint32_t i = orderingPresent ? 0 : maxSubLayersMinus1; i <= maxSubLayersMinus1; ++i)
  {
    bits.Ue(); // vps_max_dec_pic_buffering_minus1
    bits.Ue(); // vps_max_num_reorder_pics
    bits.Ue(); // vps_max_latency_increase_plus1
  }
  const uint32_t maxLayerId = bits.Bits(6);
  const uint32_t layerSetsMinus1 = bits.Ue();
  if (layerSetsMinus1 > 1)
    return std::nullopt;
  bits.Skip(static_cast<size_t>(layerSetsMinus1) * (maxLayerId + 1)); // layer_id_included_flag
  if (bits.Bit()) // vps_timing_info_present_flag
  {
    bits.Skip(32 + 32); // vps_num_units_in_tick, vps_time_scale
    if (bits.Bit()) // vps_poc_proportional_to_timing_flag
      bits.Ue();
    const uint32_t hrdCount = bits.Ue();
    if (hrdCount > layerSetsMinus1 + 1)
      return std::nullopt;
    for (uint32_t i = 0; i < hrdCount; ++i)
    {
      bits.Ue(); // hrd_layer_set_idx
      const bool common = i == 0 ? true : bits.Bit();
      if (!SkipHrd(bits, common, maxSubLayersMinus1))
        return std::nullopt;
    }
  }
  if (!bits.Bit()) // vps_extension_flag: a set of one layer
    return std::nullopt;
  bits.Align(); // vps_extension_alignment_bit_equal_to_one

  // vps_extension()
  SkipProfileTierLevel(bits, false, maxSubLayersMinus1);
  const bool splitting = bits.Bit();
  if (bits.Bits(16) != HEVC_SCALABILITY_MULTIVIEW)
    return std::nullopt;
  unsigned int dimensionLength = 5;
  if (!splitting)
    dimensionLength = bits.Bits(3) + 1; // dimension_id_len_minus1[0]
  int layer = 1;
  if (bits.Bit()) // vps_nuh_layer_id_present_flag
    layer = static_cast<int>(bits.Bits(6)); // layer_id_in_nuh[1]
  if (!splitting)
    bits.Skip(dimensionLength); // dimension_id[1][0]
  if (!bits.Ok() || layer <= 0 || layer > 62)
    return std::nullopt;
  return layer;
}

//! The type and the layer of a NAL unit of HEVC, from its header of two bytes
struct HevcNal
{
  int type{-1};
  int layer{-1};
};

inline HevcNal HevcNalHeader(const uint8_t* nal, size_t size)
{
  if (!nal || size < 2 || (nal[0] & 0x80))
    return {};
  return {(nal[0] >> 1) & 0x3f, ((nal[0] & 1) << 5) | (nal[1] >> 3)};
}

/*!
 * \brief Calls \p each with every NAL unit of the private data of an HEVC track: a record of
 *        the form of 'hvcC' (ISO/IEC 14496-15 8.3.3), with the arrays that FFmpeg appends to it
 *        from 'lhvC', or units behind start codes (MPEG-TS, an elementary stream)
 * \return false where the data ends before what it announces
 */
template<typename Each>
bool ForEachHevcNal(const uint8_t* data, size_t size, Each each)
{
  if (!data || size < 4)
    return false;
  if (data[0] == 1)
  {
    if (size < 23)
      return false;
    size_t pos = 23;
    for (unsigned int array = data[22]; array; --array)
    {
      if (size - pos < 3)
        return false;
      size_t count = Be16(data + pos + 1);
      pos += 3;
      for (; count; --count)
      {
        if (size - pos < 2)
          return false;
        const size_t length = Be16(data + pos);
        pos += 2;
        if (size - pos < length)
          return false;
        each(data + pos, length);
        pos += length;
      }
    }
    return pos == size;
  }
  // start codes of three bytes (one of four is one of three behind a zero)
  size_t start = 0;
  bool open = false;
  for (size_t i = 0; i + 3 <= size; ++i)
  {
    if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1)
      continue;
    if (open)
    {
      size_t end = i;
      while (end > start && data[end - 1] == 0)
        --end;
      each(data + start, end - start);
    }
    start = i + 3;
    open = true;
    i += 2;
  }
  if (!open)
    return false;
  each(data + start, size - start);
  return true;
}
} // namespace DETAIL

/*!
 * \brief The layer of the second view of an HEVC track, where its private data declares one that
 *        FFmpeg's HEVC decoder decodes and carries the parameter sets that decode it
 *
 * A stream of two views says so in its video parameter set (DETAIL::SecondViewLayerOfVps()). The
 * second view is decoded with a sequence and a picture parameter set of its own layer: an MP4 or
 * MOV file has them in its box 'lhvC', which FFmpeg appends to the record of the base view, and a
 * track of another container in its private data. If they only exist in the packets of a
 * Matroska track, LookInPacket() can restore them before the first dependent picture.
 */
inline std::optional<int> MvHevcSecondLayer(const uint8_t* data, size_t size)
{
  std::optional<int> layer;
  bool sps[64] = {};
  bool pps[64] = {};
  const bool whole = DETAIL::ForEachHevcNal(
      data, size,
      [&](const uint8_t* nal, size_t length)
      {
        const DETAIL::HevcNal header = DETAIL::HevcNalHeader(nal, length);
        if (header.type == DETAIL::HEVC_NAL_VPS && header.layer == 0 && !layer)
          layer = DETAIL::SecondViewLayerOfVps(nal, length);
        else if (header.type == DETAIL::HEVC_NAL_SPS && header.layer >= 0)
          sps[header.layer] = true;
        else if (header.type == DETAIL::HEVC_NAL_PPS && header.layer >= 0)
          pps[header.layer] = true;
      });
  if (!whole || !layer || !sps[*layer] || !pps[*layer])
    return std::nullopt;
  return layer;
}

//! The dependent layer declared by the VPS, with or without its SPS/PPS.
inline std::optional<int> MvHevcDeclaredLayer(const uint8_t* data, size_t size)
{
  std::optional<int> layer;
  const bool whole = DETAIL::ForEachHevcNal(data, size,
                         [&](const uint8_t* nal, size_t length)
                         {
                           const DETAIL::HevcNal header = DETAIL::HevcNalHeader(nal, length);
                           if (header.type == DETAIL::HEVC_NAL_VPS && header.layer == 0 && !layer)
                             layer = DETAIL::SecondViewLayerOfVps(nal, length);
                         });
  return whole ? layer : std::nullopt;
}

/*!
 * \name The parameter sets of the second view in the stream
 *
 * A Matroska track of MV-HEVC carries the parameter sets of its base layer in its private data,
 * and those of the second layer only where its muxer kept them there, which FFmpeg's and
 * mkvmerge's do not (MvHevcSecondLayer()). Where the stream it was made of had them in band
 * (an elementary stream, an MP4 file of the sample entry 'hev1'), they are in the packets too,
 * before the first picture of their layer: the demuxer looks for them in the first packets, and
 * where they are available for the first base random-access picture, the track is opened as
 * one of two views, with them
 * added to its private data as 'lhvC' would have added them (HvccWithSets()). That happens
 * before the first picture is shown, so the display switches to 3D once. Where the first
 * picture of the second layer comes without them, the track stays the 2D stream it was: its
 * second view would not be decoded there, and a later switch to 3D is what is avoided.
 * @{
 */

//! The packets of the track that are looked through before the search is given up
inline constexpr unsigned int IN_BAND_PACKETS = 120;
//! The parameter sets of the layer that are kept at most (ITU-T H.265: 16 sequence parameter
//! sets, 64 picture parameter sets)
inline constexpr size_t IN_BAND_SPS_MAX = 16;
inline constexpr size_t IN_BAND_PPS_MAX = 64;

//! What a search through the packets of a track has seen
struct InBandSearch
{
  int layer{1}; //!< the nuh_layer_id of the second view (MvHevcDeclaredLayer())
  unsigned int lengthSize{4}; //!< the bytes of the length of each NAL unit of a packet
  unsigned int packets{0};
  std::vector<std::vector<uint8_t>> sps; //!< the sequence parameter sets of the layer, each once
  std::vector<std::vector<uint8_t>> pps; //!< ... and its picture parameter sets
};

enum class InBand
{
  LOOKING, //!< nothing decided yet
  FOUND, //!< the sets were available for the first base random-access picture
  NOT_THERE, //!< they did not: the track stays 2D
};

/*!
 * \brief The bytes of the length of a NAL unit in the samples of a track whose private data is a
 *        record of the form of 'hvcC' (lengthSizeMinusOne + 1: 1, 2 or 4); nothing for any other
 */
inline std::optional<unsigned int> HvccLengthSize(const uint8_t* data, size_t size)
{
  if (!data || size < 23 || data[0] != 1)
    return std::nullopt;
  const unsigned int length = (data[21] & 3u) + 1;
  if (length == 3)
    return std::nullopt;
  return length;
}

/*!
 * \brief Looks through one packet of the track, its NAL units in their order
 *
 * A packet that does not hold together (a length beyond its end) ends the search: nothing that
 * follows in it can be read as the decoder reads it.
 */
inline InBand LookInPacket(InBandSearch& search, const uint8_t* data, size_t size)
{
  if (search.lengthSize < 1 || search.lengthSize > 4)
    return InBand::NOT_THERE;
  ++search.packets;
  const auto addOnce =
      [](std::vector<std::vector<uint8_t>>& sets, const uint8_t* nal, size_t length, size_t most)
  {
    for (const auto& set : sets)
      if (set.size() == length && std::equal(set.begin(), set.end(), nal))
        return;
    if (length <= 0xffff && sets.size() < most)
      sets.emplace_back(nal, nal + length);
  };
  size_t pos = 0;
  bool baseSlice = false;
  bool baseRandomAccess = false;
  while (data && size - pos >= search.lengthSize)
  {
    size_t length = 0;
    for (unsigned int i = 0; i < search.lengthSize; ++i)
      length = length << 8 | data[pos + i];
    pos += search.lengthSize;
    if (length < 2 || length > size - pos)
      return InBand::NOT_THERE;
    const DETAIL::HevcNal header = DETAIL::HevcNalHeader(data + pos, length);
    const bool slice = header.type >= 0 && header.type < 32;
    if (header.layer == 0 && slice && !baseSlice)
    {
      baseSlice = true;
      baseRandomAccess = header.type >= 16 && header.type <= 21;
    }
    else if (header.layer == search.layer)
    {
      if (header.type == DETAIL::HEVC_NAL_SPS)
        addOnce(search.sps, data + pos, length, IN_BAND_SPS_MAX);
      else if (header.type == DETAIL::HEVC_NAL_PPS)
        addOnce(search.pps, data + pos, length, IN_BAND_PPS_MAX);
      else if (slice && (!baseRandomAccess || search.sps.empty() || search.pps.empty()))
        return InBand::NOT_THERE;
    }
    pos += length;
  }
  if (pos != size)
    return InBand::NOT_THERE;
  // Reopen before handing the first base access unit to Kodi. A non-IRAP
  // packet cannot seed a decoder reopened to produce a second view.
  if (baseSlice)
    return baseRandomAccess && !search.sps.empty() && !search.pps.empty() ? InBand::FOUND
                                                                        : InBand::NOT_THERE;
  return search.packets >= IN_BAND_PACKETS ? InBand::NOT_THERE : InBand::LOOKING;
}

/*!
 * \brief A record of the form of 'hvcC' with the sets that a search found appended to it, as
 *        FFmpeg appends those of 'lhvC' (one array of each type, numOfArrays counting them)
 * \return nothing where it cannot be made: not such a record, or too many arrays
 */
inline std::vector<uint8_t> HvccWithSets(const uint8_t* record,
                                         size_t size,
                                         const InBandSearch& search)
{
  std::vector<uint8_t> out;
  if (!HvccLengthSize(record, size) || search.sps.empty() || search.pps.empty() || record[22] > 253)
    return out;
  out.assign(record, record + size);
  for (const auto* sets : {&search.sps, &search.pps})
  {
    const int type = sets == &search.sps ? DETAIL::HEVC_NAL_SPS : DETAIL::HEVC_NAL_PPS;
    out.push_back(static_cast<uint8_t>(type)); // array_completeness 0: they may come in band too
    out.push_back(static_cast<uint8_t>(sets->size() >> 8));
    out.push_back(static_cast<uint8_t>(sets->size() & 0xff));
    for (const auto& set : *sets)
    {
      if (set.size() > 0xffff)
        return {};
      out.push_back(static_cast<uint8_t>(set.size() >> 8));
      out.push_back(static_cast<uint8_t>(set.size() & 0xff));
      out.insert(out.end(), set.begin(), set.end());
    }
  }
  out[22] = static_cast<uint8_t>(out[22] + 2);
  return out;
}
} // namespace KODI::VIDEO::MVHEVC
