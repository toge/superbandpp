#pragma once

// FitPro / WatchTheme3 プロトコル層 (純粋関数中心)。
// 仕様の出典: T-REX-XP/superband-web-client-rnd docs/protocol/ および
// DynamicDevices/lcd-badge-ble PROTOCOL.md。

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "superband/badge.hpp"

namespace superband::detail {

inline constexpr std::uint8_t kDialModule = 0x1F;
inline constexpr std::uint8_t kDialInfoModule = 0x20;
inline constexpr std::uint8_t kLegacyModule = 0x1A;
inline constexpr std::uint32_t kPictureDialId = 5538;
inline constexpr std::size_t kChunkSize = 120;
inline constexpr std::size_t kFragmentSize = 20;
inline auto constexpr kMinFrameHeaderSize = std::size_t{3};
inline auto constexpr kMinFitproFrameSize = std::size_t{8};
inline auto constexpr kMinDcShortFrameSize = std::size_t{5};

// FitPro フレーム: CD | u16BE(total-3) | module | 01 | cmd | u16BE(payloadLen) | payload
inline auto fitpro_frame(std::uint8_t module, std::uint8_t cmd,
                         std::span<const std::uint8_t> payload = {})
    -> std::vector<std::uint8_t> {
  const auto total = static_cast<std::uint16_t>(8 + payload.size());
  const auto len_field = static_cast<std::uint16_t>(total - 3);
  std::vector<std::uint8_t> frame;
  frame.reserve(total);
  frame.push_back(0xCD);
  frame.push_back(static_cast<std::uint8_t>(len_field >> 8));
  frame.push_back(static_cast<std::uint8_t>(len_field));
  frame.push_back(module);
  frame.push_back(0x01);
  frame.push_back(cmd);
  frame.push_back(static_cast<std::uint8_t>(payload.size() >> 8));
  frame.push_back(static_cast<std::uint8_t>(payload.size()));
  frame.insert(frame.end(), payload.begin(), payload.end());
  return frame;
}

// レガシー pair フレーム: CD 00 06 12 01 0A 00 01 02
inline constexpr std::array<std::uint8_t, 9> kPairFrame = {
    0xCD, 0x00, 0x06, 0x12, 0x01, 0x0A, 0x00, 0x01, 0x02};

// バイト総和 (FitPro のチェックサム)
constexpr auto byte_sum(std::span<const std::uint8_t> data) -> std::uint32_t {
  std::uint32_t sum = 0;
  for (const auto b : data) {
    sum += b;
  }
  return sum;
}

// 時刻同期ペイロード (SendData 形式): sec | (year-2000)<<26 | month<<22 | day<<17 | hour<<12 | min<<6
constexpr auto pack_sync_time(int year, int month, int day, int hour, int minute, int second)
    -> std::uint32_t {
  return static_cast<std::uint32_t>(second) |
         (static_cast<std::uint32_t>(year - 2000) << 26) |
         (static_cast<std::uint32_t>(month) << 22) |
         (static_cast<std::uint32_t>(day) << 17) |
         (static_cast<std::uint32_t>(hour) << 12) |
         (static_cast<std::uint32_t>(minute) << 6);
}

// dial start ペイロード (17B): dialId u32BE | type | flags | RGB | fileSize u32BE | style 4B
inline auto build_dial_start_payload(std::uint32_t file_size, std::uint8_t dial_type = 2)
    -> std::array<std::uint8_t, 17> {
  std::array<std::uint8_t, 17> p{};
  p[0] = static_cast<std::uint8_t>(kPictureDialId >> 24);
  p[1] = static_cast<std::uint8_t>(kPictureDialId >> 16);
  p[2] = static_cast<std::uint8_t>(kPictureDialId >> 8);
  p[3] = static_cast<std::uint8_t>(kPictureDialId);
  p[4] = dial_type;  // 0=packed RGB, 1=AVI, 2=JPEG
  p[5] = 0x08;       // custom background only
  // p[6..8] RGB = 0
  p[9] = static_cast<std::uint8_t>(file_size >> 24);
  p[10] = static_cast<std::uint8_t>(file_size >> 16);
  p[11] = static_cast<std::uint8_t>(file_size >> 8);
  p[12] = static_cast<std::uint8_t>(file_size);
  // p[13..16] style = 0
  return p;
}

// DATA ペイロード: seq u16BE | data | byteSum(seq||data) u32BE
inline auto build_data_payload(std::uint16_t seq, std::span<const std::uint8_t> data)
    -> std::vector<std::uint8_t> {
  std::vector<std::uint8_t> payload;
  payload.reserve(2 + data.size() + 4);
  payload.push_back(static_cast<std::uint8_t>(seq >> 8));
  payload.push_back(static_cast<std::uint8_t>(seq));
  payload.insert(payload.end(), data.begin(), data.end());
  const auto sum = byte_sum(payload);
  payload.push_back(static_cast<std::uint8_t>(sum >> 24));
  payload.push_back(static_cast<std::uint8_t>(sum >> 16));
  payload.push_back(static_cast<std::uint8_t>(sum >> 8));
  payload.push_back(static_cast<std::uint8_t>(sum));
  return payload;
}

struct Packet {
  std::uint8_t module = 0;
  std::uint8_t cmd = 0;
  std::vector<std::uint8_t> payload;
  bool is_dc_short = false;  // 0xDC 短フレーム (ACK 形式)
};

// Notify の断片を CD フレーム長で再組み立てする。
class Assembler {
 public:
  auto push(std::span<const std::uint8_t> data) -> std::vector<Packet> {
    buffer_.insert(buffer_.end(), data.begin(), data.end());
    std::vector<Packet> out;
    while (buffer_.size() >= kMinFrameHeaderSize) {
      if (buffer_[0] != 0xCD && buffer_[0] != 0xDC) {
        buffer_.erase(buffer_.begin());
        continue;
      }
      auto const is_dc_short = buffer_[0] == 0xDC;
      auto const len_field =
          (static_cast<std::size_t>(buffer_[1]) << 8) | static_cast<std::size_t>(buffer_[2]);
      auto const total = len_field + kMinFrameHeaderSize;
      auto const min_total = is_dc_short ? kMinDcShortFrameSize : kMinFitproFrameSize;
      if (total < kMinFrameHeaderSize || total < min_total) {
        buffer_.erase(buffer_.begin());
        continue;
      }
      if (buffer_.size() < total) {
        break;
      }
      Packet pkt;
      pkt.is_dc_short = is_dc_short;
      pkt.module = buffer_[3];
      if (!is_dc_short) {
        pkt.cmd = buffer_[5];
        auto const plen =
            (static_cast<std::size_t>(buffer_[6]) << 8) | static_cast<std::size_t>(buffer_[7]);
        auto const avail = total - kMinFitproFrameSize;
        auto const take = plen < avail ? plen : avail;
        pkt.payload.assign(buffer_.begin() + static_cast<std::ptrdiff_t>(kMinFitproFrameSize),
                           buffer_.begin() + static_cast<std::ptrdiff_t>(kMinFitproFrameSize + take));
      } else {
        if (total > kMinDcShortFrameSize) {
          pkt.cmd = buffer_[5];
        }
        pkt.payload.assign(buffer_.begin() + static_cast<std::ptrdiff_t>(kMinDcShortFrameSize),
                           buffer_.begin() + static_cast<std::ptrdiff_t>(total));
      }
      out.push_back(std::move(pkt));
      buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(total));
    }
    return out;
  }

 private:
  std::vector<std::uint8_t> buffer_;
};

// dial info ペイロードの解析 (SDK bluetooth/c.java C() 相当)
inline auto parse_dial_info(std::span<const std::uint8_t> p) -> std::optional<DialInfo> {
  if (p.size() < 10) {
    return std::nullopt;
  }
  DialInfo info;
  info.screen_type = p[0];
  info.grade = p[1];
  info.width = static_cast<int>(p[2]) * 256 + p[3];
  info.height = static_cast<int>(p[4]) * 256 + p[5];
  if (info.width == 0 || info.height == 0) {
    return std::nullopt;
  }
  std::size_t o = 6;
  const auto read_len_str = [&](std::string& dst) -> bool {
    if (o >= p.size()) {
      return false;
    }
    const auto len = static_cast<std::size_t>(p[o++]);
    if (o + len > p.size()) {
      return false;
    }
    dst.assign(reinterpret_cast<const char*>(p.data() + o), len);
    o += len;
    return true;
  };
  if (!read_len_str(info.mch_model) || !read_len_str(info.main_model)) {
    return std::nullopt;
  }
  if (o + 1 >= p.size()) {
    return std::nullopt;
  }
  info.config = p[o];
  info.algorithm = p[o + 1];
  const auto i12 = o + 5;
  const auto customer_len = i12 < p.size() ? static_cast<std::size_t>(p[i12]) : 0;
  const auto i13 = i12 + customer_len;
  if (p.size() > i13 + 1) {
    info.picture_nums = p[i13 + 1];
  }
  if (p.size() >= i13 + 6) {
    info.short_pkg_length = static_cast<int>(p[i13 + 4]) * 256 + p[i13 + 5];
  }
  return info;
}

// ステータスペイロード (u32BE) を読む
constexpr auto status_code(std::span<const std::uint8_t> payload) -> std::optional<std::uint32_t> {
  if (payload.size() < 4) {
    return std::nullopt;
  }
  return (static_cast<std::uint32_t>(payload[0]) << 24) |
         (static_cast<std::uint32_t>(payload[1]) << 16) |
         (static_cast<std::uint32_t>(payload[2]) << 8) |
         static_cast<std::uint32_t>(payload[3]);
}

struct JpegInfo {
  bool ok = false;
  bool jfif = false;
  bool progressive = false;
  bool is444 = false;
  int width = 0;
  int height = 0;
  std::array<int, 3> sampling{0, 0, 0};
};

// JPEG マーカーを走査して BG02 の受理条件 (JFIF / baseline / 4:4:4 / 8倍数) を満たすか判定する
inline auto describe_jpeg(std::span<const std::uint8_t> data) -> JpegInfo {
  JpegInfo info;
  if (data.size() < 4 || data[0] != 0xFF || data[1] != 0xD8) {
    return info;
  }
  if (data[data.size() - 2] != 0xFF || data[data.size() - 1] != 0xD9) {
    return info;
  }
  bool has_sof0 = false;
  bool has_scan = false;
  for (std::size_t i = 2; i + 3 < data.size();) {
    if (data[i] != 0xFF) {
      ++i;
      continue;
    }
    const auto marker = data[i + 1];
    if (marker == 0xD9 || marker == 0xDA) {
      has_scan = marker == 0xDA && i + 3 < data.size();
      break;
    }
    const auto seglen = static_cast<std::size_t>(data[i + 2]) * 256 + data[i + 3];
    if (seglen < 2 || i + 2 + seglen > data.size() - 2) {
      return info;
    }
    const auto seg = data.subspan(i + 4, seglen - 2);
    if (marker == 0xE0 && seg.size() >= 5 && seg[0] == 'J' && seg[1] == 'F' && seg[2] == 'I' &&
        seg[3] == 'F') {
      info.jfif = true;
    } else if (marker == 0xC2) {
      info.progressive = true;
    } else if (marker == 0xC0 && seg.size() >= 15) {
      has_sof0 = true;
      info.height = static_cast<int>(seg[1]) * 256 + seg[2];
      info.width = static_cast<int>(seg[3]) * 256 + seg[4];
      info.sampling = {seg[7], seg[10], seg[13]};
    }
    i += 2 + seglen;
  }
  info.is444 = has_sof0 && info.sampling[0] == 0x11 && info.sampling[1] == 0x11 &&
               info.sampling[2] == 0x11;
  const auto mcu_ok = info.is444 ? (info.width % 8 == 0 && info.height % 8 == 0)
                                 : (info.width % 16 == 0 && info.height % 16 == 0);
  info.ok = has_scan && info.jfif && !info.progressive && info.is444 && mcu_ok && info.width > 0;
  return info;
}

// APP0 の直後に COM セグメントを挿入し、(4B blob ヘッダ + jpeg) を chunk の倍数にする。
// BG02 は最終 DATA チャンクが中途半端な長さだと ACK を返さないため full-size に揃える。
inline auto jpeg_pad_to_multiple(std::span<const std::uint8_t> jpeg, std::size_t chunk)
    -> std::expected<std::vector<std::uint8_t>, std::string> {
  if (jpeg.size() < 6 || jpeg[2] != 0xFF || jpeg[3] != 0xE0) {
    return std::unexpected{std::string{"JPEG does not start with JFIF APP0"}};
  }
  const auto rem = (jpeg.size() + 4) % chunk;
  std::vector<std::uint8_t> out(jpeg.begin(), jpeg.end());
  if (rem == 0) {
    return out;
  }
  auto add = chunk - rem;
  if (add < 4) {
    add += chunk;
  }
  const auto payload_size = add - 4;
  const auto app0_len = static_cast<std::size_t>(jpeg[4]) * 256 + jpeg[5];
  const auto off = 2 + 2 + app0_len;
  if (off > out.size()) {
    return std::unexpected{std::string{"invalid APP0 length"}};
  }
  std::vector<std::uint8_t> seg;
  seg.reserve(add);
  seg.push_back(0xFF);
  seg.push_back(0xFE);
  seg.push_back(static_cast<std::uint8_t>((payload_size + 2) >> 8));
  seg.push_back(static_cast<std::uint8_t>(payload_size + 2));
  seg.insert(seg.end(), payload_size, static_cast<std::uint8_t>('P'));
  out.insert(out.begin() + static_cast<std::ptrdiff_t>(off), seg.begin(), seg.end());
  return out;
}

}  // namespace superband::detail
