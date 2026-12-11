// プロトコル層と jpegli エンコーダのオフライン検証 (ハードウェア不要)。
#include <cstdint>
#include <cstdio>
#include <vector>

#include "protocol.hpp"
#include "superband/jpeg.hpp"

namespace {

int failures = 0;

void check(bool condition, const char* label) {
  if (!condition) {
    std::printf("FAIL: %s\n", label);
    ++failures;
  }
}

auto hex_of(const std::vector<std::uint8_t>& data) -> std::string {
  std::string out;
  char buf[4];
  for (const auto b : data) {
    std::snprintf(buf, sizeof(buf), "%02x", b);
    out += buf;
  }
  return out;
}

}  // namespace

auto main() -> int {
  using namespace superband::detail;

  // フレーム生成 (JS 版 / Python 版と一致するベクタ)
  check(hex_of(fitpro_frame(0x20, 2)) == "cd00052001020000", "dial info request frame");
  check(hex_of(fitpro_frame(0x20, 1)) == "cd00052001010000", "status request frame");
  check(hex_of(fitpro_frame(0x1A, 10)) == "cd00051a010a0000", "legacy probe frame");
  check(hex_of(fitpro_frame(0x12, 11, std::array<std::uint8_t, 1>{0x01})) == "cd000612010b000101",
        "find frame");
  check(hex_of({kPairFrame.begin(), kPairFrame.end()}) == "cd000612010a000102", "pair frame");

  // byte-sum と DATA ペイロード
  check(byte_sum(std::span<const std::uint8_t>{}) == 0, "byte sum empty");
  const std::array<std::uint8_t, 3> abc{1, 2, 3};
  check(byte_sum(abc) == 6, "byte sum abc");
  const auto start_payload = build_dial_start_payload(8880, 2);
  check(start_payload[0] == 0 && start_payload[2] == 0x15 && start_payload[3] == 0xA2 &&
            start_payload[4] == 2 &&
            start_payload[5] == 0x08 && start_payload[9] == 0 && start_payload[12] == 0xB0,
        "dial start payload");

  // 時刻パッキング (dg01-ble の実績フレーム 6b14dc11 と一致)
  check(pack_sync_time(2026, 12, 10, 13, 48, 17) == 0x6B14DC11u, "sync time packing");

  // Notify の断片再組み立て
  {
    Assembler assembler;
    const std::vector<std::uint8_t> frame = {0xCD, 0x00, 0x09, 0x20, 0x01, 0x01,
                                             0x00, 0x04, 0x00, 0x00, 0x03, 0xE8};
    const auto first = assembler.push(std::span<const std::uint8_t>{frame}.first(5));
    const auto second = assembler.push(std::span<const std::uint8_t>{frame}.subspan(5));
    check(first.empty() && second.size() == 1, "assembler fragmentation");
    if (second.size() == 1) {
      check(second[0].module == 0x20 && second[0].cmd == 1, "assembler header");
      check(status_code(second[0].payload) == 1000, "status code 1000");
    }
  }

  // BG02 の dial info 実ペイロード
  {
    const auto payload = [] {
      const char* hex = "010000f000f0034b3636054c4a3733330704fffe01054a513030310000091388";
      std::vector<std::uint8_t> bytes;
      for (std::size_t i = 0; hex[i] != '\0' && hex[i + 1] != '\0'; i += 2) {
        const auto digit = [](char c) -> int {
          if (c >= '0' && c <= '9') {
            return c - '0';
          }
          if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
          }
          return c - 'A' + 10;
        };
        bytes.push_back(static_cast<std::uint8_t>(digit(hex[i]) * 16 + digit(hex[i + 1])));
      }
      return bytes;
    }();
    const auto info = parse_dial_info(payload);
    check(info.has_value(), "dial info parses");
    if (info) {
      check(info->width == 240 && info->height == 240, "dial info dimensions");
      check(info->algorithm == 4, "dial info algorithm=4");
      check(info->config == 7, "dial info config");
      check(info->short_pkg_length == 5000, "dial info shortPkg");
      check(info->mch_model == "K66" && info->main_model == "LJ733", "dial info models");
    }
  }

  // jpegli エンコーダ: 240x240 グラデーション -> baseline JFIF 4:4:4
  {
    std::vector<std::uint8_t> rgb(240 * 240 * 3);
    for (int y = 0; y < 240; ++y) {
      for (int x = 0; x < 240; ++x) {
        const auto i = (static_cast<std::size_t>(y) * 240 + static_cast<std::size_t>(x)) * 3;
        rgb[i] = static_cast<std::uint8_t>(x);
        rgb[i + 1] = 64;
        rgb[i + 2] = static_cast<std::uint8_t>(y);
      }
    }
    auto jpeg = superband::encode_jpeg444(rgb, 240, 240, 88);
    check(jpeg.has_value(), "jpegli encode succeeds");
    if (jpeg) {
      std::printf("encoded jpeg %zuB head=%s\n", jpeg->size(),
                  hex_of({jpeg->begin(), jpeg->begin() + 24}).c_str());
      const auto meta = describe_jpeg(*jpeg);
      check(meta.ok, "encoded jpeg satisfies device rules");
      check(meta.jfif && meta.is444 && !meta.progressive, "jfif/baseline/444");
      check(meta.width == 240 && meta.height == 240, "encoded dimensions");
      check(meta.sampling[0] == 0x11 && meta.sampling[1] == 0x11 && meta.sampling[2] == 0x11,
            "sampling factors 1x1");

      // パディングで blob 長がチャンク倍数になること
      auto padded = jpeg_pad_to_multiple(*jpeg, kChunkSize);
      check(padded.has_value(), "jpeg pad succeeds");
      if (padded) {
        check((padded->size() + 4) % kChunkSize == 0, "padded blob multiple of chunk");
        check(describe_jpeg(*padded).ok, "padded jpeg still valid");
      }
    }
    check(!superband::encode_jpeg444(rgb, 241, 240, 88).has_value(), "reject non-multiple-of-8");
    check(!superband::encode_jpeg444(rgb, 240, 240, 0).has_value(), "reject quality 0");
  }

  if (failures == 0) {
    std::printf("all protocol/jpeg tests passed\n");
  }
  return failures == 0 ? 0 : 1;
}
