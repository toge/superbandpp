// JPEG エンコーダの longjmp エラー経路およびリソース解放検証テスト。

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string_view>
#include <vector>

#if defined(__GLIBC__)
#if defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 33)
#define SUPERBAND_HAS_MALLINFO2 1
#include <malloc.h>
#endif
#endif
#endif

#include "jpeg_internal.hpp"
#include "superband/jpeg.hpp"

namespace {

using superband::detail::JpegEncodeTestOptions;
using superband::detail::JpegFaultPoint;
using superband::detail::JpegResourceEvents;
using superband::detail::encode_jpeg444_with_options;

auto failures = 0;

void check(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++failures;
  }
}

auto make_pattern_rgb(int width, int height) -> std::vector<std::uint8_t> {
  auto rgb = std::vector<std::uint8_t>(
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3);
  auto state = std::uint32_t{0x12345678u};
  for (auto& byte : rgb) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    byte = static_cast<std::uint8_t>(state & 0xFFu);
  }
  return rgb;
}

void test_normal_encode_releases_once_in_order() {
  auto const rgb = make_pattern_rgb(240, 240);
  auto events = JpegResourceEvents{};
  auto const res =
      encode_jpeg444_with_options(rgb, 240, 240, 88, {JpegFaultPoint::None, &events});
  check(res.has_value(), "normal encode succeeds");
  if (res.has_value()) {
    check(res->size() >= 4, "normal encode produces jpeg bytes");
    if (res->size() >= 4) {
      check((*res)[0] == 0xFF && (*res)[1] == 0xD8, "normal encode starts with SOI");
      check((*res)[res->size() - 2] == 0xFF && (*res)[res->size() - 1] == 0xD9,
            "normal encode ends with EOI");
    }
  }
  check(events.destroy_count == 1, "normal encode destroys compress once");
  check(events.free_count == 1, "normal encode frees out_buffer once");
  check(!events.double_destroy, "normal encode has no double destroy");
  check(!events.double_free, "normal encode has no double free");
  check(events.destroy_order > 0 && events.free_order > events.destroy_order,
        "normal encode destroys compress before freeing out_buffer");
}

void test_prevalidation_failure_does_not_allocate() {
  auto const rgb = std::vector<std::uint8_t>(64 * 64 * 3, 0x20u);

  auto events_dim = JpegResourceEvents{};
  auto const bad_dim =
      encode_jpeg444_with_options(rgb, 65, 64, 88, {JpegFaultPoint::None, &events_dim});
  check(!bad_dim.has_value(), "non-multiple-of-8 dimension rejected");
  check(events_dim.destroy_count == 0 && events_dim.free_count == 0,
        "prevalidation dimension error allocates no jpeg resources");

  auto events_size = JpegResourceEvents{};
  auto const bad_size =
      encode_jpeg444_with_options(rgb, 32, 32, 88, {JpegFaultPoint::None, &events_size});
  check(!bad_size.has_value(), "mismatched rgb buffer size rejected");
  check(events_size.destroy_count == 0 && events_size.free_count == 0,
        "prevalidation size error allocates no jpeg resources");

  auto events_quality = JpegResourceEvents{};
  auto const bad_quality =
      encode_jpeg444_with_options(rgb, 64, 64, 0, {JpegFaultPoint::None, &events_quality});
  check(!bad_quality.has_value(), "out-of-range quality rejected");
  check(events_quality.destroy_count == 0 && events_quality.free_count == 0,
        "prevalidation quality error allocates no jpeg resources");
}

void test_longjmp_all_fault_points() {
  auto const rgb = make_pattern_rgb(64, 64);

  struct Case {
    JpegFaultPoint point;
    int expected_destroy;
    int expected_free;
    std::string_view name;
  };

  auto constexpr cases = std::array<Case, 6>{{
      {JpegFaultPoint::DuringCreate, 1, 0, "longjmp during jpeg_CreateCompress"},
      {JpegFaultPoint::AfterCreate, 1, 0, "longjmp after jpeg_create_compress"},
      {JpegFaultPoint::AfterMemDest, 1, 1, "longjmp after jpeg_mem_dest"},
      {JpegFaultPoint::AfterStartCompress, 1, 1, "longjmp after jpeg_start_compress"},
      {JpegFaultPoint::DuringScanlines, 1, 1, "longjmp during jpeg_write_scanlines"},
      {JpegFaultPoint::BeforeFinishCompress, 1, 1, "longjmp before jpeg_finish_compress"},
  }};

  for (auto const& c : cases) {
    auto events = JpegResourceEvents{};
    auto const res = encode_jpeg444_with_options(rgb, 64, 64, 88, {c.point, &events});
    check(!res.has_value(), c.name);
    if (!res.has_value()) {
      check(!res.error().empty(), "longjmp error carries formatted message");
    }
    check(events.destroy_count == c.expected_destroy, "longjmp destroy_count matches expected");
    check(events.free_count == c.expected_free, "longjmp free_count matches expected");
    check(!events.double_destroy, "longjmp causes no double destroy");
    check(!events.double_free, "longjmp causes no double free");
    if (c.expected_free > 0) {
      check(events.destroy_order > 0 && events.free_order > events.destroy_order,
            "longjmp destroys compress before freeing out_buffer");
    }
  }
}

void test_longjmp_after_output_buffer_growth() {
  // 高周波ノイズを quality=100 で符号化し、初期 64KiB を超えて再確保された
  // out_buffer が longjmp 時にも確実に解放されることを検証する。
  auto constexpr width = 512;
  auto constexpr height = 512;
  auto const rgb = make_pattern_rgb(width, height);

  auto const normal = superband::encode_jpeg444(rgb, width, height, 100);
  check(normal.has_value(), "large noisy image encodes normally");
  if (normal.has_value()) {
    check(normal->size() > 65536, "large noisy image exceeds initial 64KiB mem_dest buffer");
  }

  auto events = JpegResourceEvents{};
  auto const failed = encode_jpeg444_with_options(
      rgb, width, height, 100, {JpegFaultPoint::BeforeFinishCompress, &events});
  check(!failed.has_value(), "longjmp after mem_dest growth returns error");
  check(events.destroy_count == 1, "grown buffer longjmp destroys compress once");
  check(events.free_count == 1, "grown buffer longjmp frees reallocated out_buffer once");
  check(!events.double_destroy && !events.double_free,
        "grown buffer longjmp has no double free or destroy");
  check(events.destroy_order > 0 && events.free_order > events.destroy_order,
        "grown buffer longjmp destroys compress before freeing out_buffer");
}

void test_longjmp_input_too_big_no_leak() {
  // JPEG_MAX_DIMENSION (65500) を超える 8 の倍数寸法で libjpeg/jpegli 本体の
  // error_exit -> longjmp を確実に発生させる。
  auto constexpr width = 65536;
  auto constexpr height = 8;
  auto const rgb =
      std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 3, 0x7Fu);

  auto events = JpegResourceEvents{};
  auto const first =
      encode_jpeg444_with_options(rgb, width, height, 88, {JpegFaultPoint::None, &events});
  check(!first.has_value(), "oversized image returns error");
  if (!first.has_value()) {
    check(!first.error().empty(), "oversized image error message is non-empty");
  }
  check(events.destroy_count == 1, "oversized image destroys compress once");
  check(events.free_count == 1, "oversized image frees out_buffer once");
  check(!events.double_destroy && !events.double_free,
        "oversized image has no double destroy or free");
  check(events.destroy_order > 0 && events.free_order > events.destroy_order,
        "oversized image destroys compress before freeing out_buffer");

#if defined(SUPERBAND_HAS_MALLINFO2)
  auto const before_bytes = mallinfo2().uordblks;
  auto constexpr iterations = 64;
  for (auto i = 0; i < iterations; ++i) {
    auto const res = superband::encode_jpeg444(rgb, width, height, 88);
    check(!res.has_value(), "repeated oversized image returns error");
  }
  auto const after_bytes = mallinfo2().uordblks;
  auto const growth_bytes = after_bytes > before_bytes ? after_bytes - before_bytes : 0;
  // 1 回あたり約 69KB リークすると 64 回で約 4.4MB 増加する。
  // リークがなければヒープ増加はごくわずかな許容範囲内に収まる。
  auto constexpr max_allowed_growth = std::size_t{64 * 1024};
  if (growth_bytes > max_allowed_growth) {
    std::cerr << "FAIL: heap grew by " << growth_bytes
              << " bytes across repeated longjmp errors (before=" << before_bytes
              << ", after=" << after_bytes << ")\n";
    ++failures;
  }
#endif
}

}  // namespace

auto main() -> int {
  test_normal_encode_releases_once_in_order();
  test_prevalidation_failure_does_not_allocate();
  test_longjmp_all_fault_points();
  test_longjmp_after_output_buffer_growth();
  test_longjmp_input_too_big_no_leak();

  if (failures == 0) {
    std::cout << "all jpeg_encode tests passed\n";
  }
  return failures == 0 ? 0 : 1;
}
