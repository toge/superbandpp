#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace superband::detail {

// テスト時に故意に libjpeg エラー (error_exit -> longjmp) を発生させる位置。
enum class JpegFaultPoint {
  None,
  DuringCreate,
  AfterCreate,
  AfterMemDest,
  AfterStartCompress,
  DuringScanlines,
  BeforeFinishCompress,
};

// リソース解放の呼び出し回数・順序・二重解放の有無を記録する観測構造体。
struct JpegResourceEvents {
  int destroy_count = 0;
  int free_count = 0;
  int destroy_order = 0;
  int free_order = 0;
  bool double_destroy = false;
  bool double_free = false;
  int next_order = 1;
};

struct JpegEncodeTestOptions {
  JpegFaultPoint fault_at = JpegFaultPoint::None;
  JpegResourceEvents* events = nullptr;
};

auto encode_jpeg444_with_options(std::span<std::uint8_t const> rgb888, int width, int height,
                                 int quality, JpegEncodeTestOptions const& options)
    -> std::expected<std::vector<std::uint8_t>, std::string>;

}  // namespace superband::detail
