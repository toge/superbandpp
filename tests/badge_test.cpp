// moved-from 状態の Badge に対する全公開 API 契約を検証するテスト。

#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string_view>
#include <utility>
#include <vector>

#include "superband/badge.hpp"

namespace {

auto constexpr kExpectedMovedFromError = std::string_view{"moved-from Badge"};

auto failures = 0;

void check(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++failures;
  }
}

void assert_all_operations_reject_moved_from(superband::Badge& badge, std::string_view context) {
  auto const expect_moved_from = [&](auto const& result, std::string_view op) {
    auto const ok = !result.has_value() && result.error() == kExpectedMovedFromError;
    if (!ok) {
      std::cerr << "FAIL: " << context << " / " << op;
      if (result.has_value()) {
        std::cerr << " unexpectedly succeeded\n";
      } else {
        std::cerr << " returned unexpected error: '" << result.error() << "'\n";
      }
      ++failures;
    }
  };

  badge.disconnect();

  expect_moved_from(badge.connect("AA:BB:CC:DD:EE:FF"), "connect");
  expect_moved_from(badge.device_info(), "device_info");
  expect_moved_from(badge.find_device(), "find_device");
  expect_moved_from(badge.sync_time(std::chrono::system_clock::now()), "sync_time");
  expect_moved_from(badge.dial_info(), "dial_info");
  expect_moved_from(badge.remain_space(), "remain_space");

  auto constexpr dummy_jpeg = std::array<std::uint8_t, 4>{0xFF, 0xD8, 0xFF, 0xD9};
  expect_moved_from(badge.push_jpeg(dummy_jpeg), "push_jpeg");

  auto image = superband::RgbImage{};
  image.width = 8;
  image.height = 8;
  image.rgb888.assign(8 * 8 * 3, 0x00u);
  expect_moved_from(badge.push_image(image), "push_image");

  badge.disconnect();
}

void test_moved_from_by_move_constructor() {
  auto original = superband::Badge{};
  auto moved_to = std::move(original);

  assert_all_operations_reject_moved_from(original, "move-constructed source");

  auto const active_res = moved_to.find_device();
  check(!active_res.has_value() && active_res.error() == "not connected",
        "move-constructed destination remains valid and reports not connected");
}

void test_moved_from_by_move_assignment() {
  auto src = superband::Badge{};
  auto dst = superband::Badge{};
  dst = std::move(src);

  assert_all_operations_reject_moved_from(src, "move-assigned source");

  auto const active_res = dst.find_device();
  check(!active_res.has_value() && active_res.error() == "not connected",
        "move-assigned destination remains valid and reports not connected");
}

void test_chained_move_from_moved_from() {
  auto a = superband::Badge{};
  auto b = std::move(a);

  auto c = std::move(a);
  assert_all_operations_reject_moved_from(a, "re-moved source");
  assert_all_operations_reject_moved_from(c, "move-constructed from moved-from");

  auto d = superband::Badge{};
  d = std::move(c);
  assert_all_operations_reject_moved_from(c, "move-assigned-out moved-from");
  assert_all_operations_reject_moved_from(d, "move-assigned from moved-from");

  auto const active_res = b.find_device();
  check(!active_res.has_value() && active_res.error() == "not connected",
        "holder of original impl remains valid");
}

void test_reassign_restores_valid_state() {
  auto a = superband::Badge{};
  auto b = std::move(a);

  auto const before = a.find_device();
  check(!before.has_value() && before.error() == kExpectedMovedFromError,
        "moved-from badge reports moved-from error before reassignment");

  a = std::move(b);

  auto const after_find = a.find_device();
  check(!after_find.has_value() && after_find.error() == "not connected",
        "reassigned badge returns to valid unconnected state");

  auto const after_info = a.device_info();
  check(after_info.has_value(), "reassigned badge device_info succeeds in unconnected state");

  assert_all_operations_reject_moved_from(b, "source after reassignment");
}

void test_self_move_assignment() {
  auto active = superband::Badge{};
  auto& active_ref = active;
  active = std::move(active_ref);
  active.disconnect();
  auto const active_res = active.find_device();
  check(!active_res.has_value() && active_res.error() == "not connected",
        "self move-assigned active badge remains valid");

  auto moved_from = superband::Badge{};
  auto holder = std::move(moved_from);
  (void)holder;
  auto& moved_ref = moved_from;
  moved_from = std::move(moved_ref);
  assert_all_operations_reject_moved_from(moved_from, "self move-assigned moved-from badge");
}

}  // namespace

auto main() -> int {
  test_moved_from_by_move_constructor();
  test_moved_from_by_move_assignment();
  test_chained_move_from_moved_from();
  test_reassign_restores_valid_state();
  test_self_move_assignment();

  if (failures == 0) {
    std::cout << "all badge tests passed\n";
  }
  return failures == 0 ? 0 : 1;
}
