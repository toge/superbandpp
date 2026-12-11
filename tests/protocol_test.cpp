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

  // 不正な短フレーム (FitPro 3〜7B / DC 3〜4B) の拒否と後続フレームの復旧
  {
    auto const valid_fitpro = std::vector<std::uint8_t>{
        0xCD, 0x00, 0x09, 0x20, 0x01, 0x01, 0x00, 0x04, 0x00, 0x00, 0x03, 0xE8};
    auto const valid_fitpro_min =
        std::vector<std::uint8_t>{0xCD, 0x00, 0x05, 0x20, 0x01, 0x02, 0x00, 0x00};
    auto const valid_dc_min = std::vector<std::uint8_t>{0xDC, 0x00, 0x02, 0x12, 0x01};
    auto const valid_dc_with_payload =
        std::vector<std::uint8_t>{0xDC, 0x00, 0x03, 0x12, 0x01, 0x0A};

    // FitPro 3〜7 バイト長は不正として破棄し、後続の有効フレームを復旧できる
    for (std::size_t total = 3; total <= 7; ++total) {
      Assembler assembler;
      auto const len_field = static_cast<std::uint16_t>(total - 3);
      std::vector<std::uint8_t> malformed{
          0xCD, static_cast<std::uint8_t>(len_field >> 8), static_cast<std::uint8_t>(len_field)};
      malformed.resize(total, 0xAA);

      auto const dropped = assembler.push(malformed);
      check(dropped.empty(), "reject short fitpro frame");

      auto const recovered = assembler.push(valid_fitpro);
      check(recovered.size() == 1, "recover fitpro after short fitpro frame");
      if (recovered.size() == 1) {
        check(!recovered[0].is_dc_short && recovered[0].module == 0x20 && recovered[0].cmd == 1,
              "recovered fitpro header after short fitpro");
        check(status_code(recovered[0].payload) == 1000,
              "recovered fitpro payload after short fitpro");
      }

      // 同一 push 内で不正短フレームのヘッダ直後に有効フレームが続く場合も復旧できる
      Assembler inline_assembler;
      std::vector<std::uint8_t> combined{
          0xCD, static_cast<std::uint8_t>(len_field >> 8), static_cast<std::uint8_t>(len_field)};
      combined.insert(combined.end(), valid_fitpro_min.begin(), valid_fitpro_min.end());
      auto const inline_recovered = inline_assembler.push(combined);
      check(inline_recovered.size() == 1, "recover inline fitpro after truncated short fitpro");
      if (inline_recovered.size() == 1) {
        check(!inline_recovered[0].is_dc_short && inline_recovered[0].module == 0x20 &&
                  inline_recovered[0].cmd == 2 && inline_recovered[0].payload.empty(),
              "recovered minimal fitpro frame");
      }
    }

    // DC 短フレーム 3〜4 バイト長は不正として破棄し、後続の有効フレームを復旧できる
    for (std::size_t total = 3; total <= 4; ++total) {
      Assembler assembler;
      auto const len_field = static_cast<std::uint16_t>(total - 3);
      std::vector<std::uint8_t> malformed{
          0xDC, static_cast<std::uint8_t>(len_field >> 8), static_cast<std::uint8_t>(len_field)};
      malformed.resize(total, 0x55);

      auto const dropped = assembler.push(malformed);
      check(dropped.empty(), "reject short dc frame");

      auto const recovered = assembler.push(valid_fitpro);
      check(recovered.size() == 1, "recover fitpro after short dc frame");
      if (recovered.size() == 1) {
        check(!recovered[0].is_dc_short && recovered[0].module == 0x20 && recovered[0].cmd == 1,
              "recovered fitpro header after short dc");
        check(status_code(recovered[0].payload) == 1000,
              "recovered fitpro payload after short dc");
      }
    }

    // 境界値: DC 最小長 5 バイトと 6 バイト、および断片化後の復旧
    {
      Assembler assembler;
      auto const dc5 = assembler.push(valid_dc_min);
      check(dc5.size() == 1, "accept 5-byte dc short frame");
      if (dc5.size() == 1) {
        check(dc5[0].is_dc_short && dc5[0].module == 0x12 && dc5[0].cmd == 0 &&
                  dc5[0].payload.empty(),
              "5-byte dc short frame fields");
      }

      auto const dc6 = assembler.push(valid_dc_with_payload);
      check(dc6.size() == 1, "accept 6-byte dc short frame");
      if (dc6.size() == 1) {
        check(dc6[0].is_dc_short && dc6[0].module == 0x12 && dc6[0].cmd == 0x0A &&
                  dc6[0].payload.size() == 1 && dc6[0].payload[0] == 0x0A,
              "6-byte dc short frame fields");
      }

      // 1 バイトずつの断片供給でも不正 DC 後に DC 最小長を復旧できる
      Assembler byte_assembler;
      std::vector<std::uint8_t> stream{0xDC, 0x00, 0x00};
      stream.insert(stream.end(), valid_dc_min.begin(), valid_dc_min.end());
      std::vector<Packet> collected;
      for (auto const b : stream) {
        auto const part = byte_assembler.push(std::span<const std::uint8_t>{&b, 1});
        collected.insert(collected.end(), part.begin(), part.end());
      }
      check(collected.size() == 1, "recover dc short frame byte-by-byte after malformed dc");
      if (collected.size() == 1) {
        check(collected[0].is_dc_short && collected[0].module == 0x12 &&
                  collected[0].payload.empty(),
              "byte-by-byte recovered dc short frame fields");
      }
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
