// デバイス探索・アドレス正規化・接続対象解決のオフライン検証 (BlueZ 不要)。

#include <chrono>
#include <expected>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "discovery.hpp"

namespace {

using namespace std::chrono_literals;
using superband::detail::RawDevice;
using superband::detail::connect_target_device;
using superband::detail::find_device_by_address;
using superband::detail::normalize_address;
using superband::detail::scan_devices;

static_assert(normalize_address("AA:BB:CC:DD:EE:FF") == "aa:bb:cc:dd:ee:ff");
static_assert(normalize_address("aA:bB:01:23:cC:Ff") == "aa:bb:01:23:cc:ff");
static_assert(normalize_address("") == "");

auto failures = 0;

void check(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++failures;
  }
}

auto make_device(std::string_view path, std::string_view address, std::string_view name = "",
                 std::int16_t rssi = -60) -> RawDevice {
  auto dev = RawDevice{};
  dev.path = std::string{path};
  dev.address = std::string{address};
  dev.name = std::string{name};
  dev.rssi = rssi;
  return dev;
}

struct FakeDiscoveryOps {
  using PollResult = std::expected<std::vector<RawDevice>, std::string>;

  std::vector<PollResult> polls;
  std::size_t poll_index = 0;
  std::chrono::steady_clock::time_point current_time{};
  int start_count = 0;
  int stop_count = 0;
  int sleep_count = 0;
  std::vector<std::string> trusted_paths;
  std::vector<std::string> connected_paths;
  std::optional<std::string> connect_error;

  void start_discovery() {
    ++start_count;
  }

  void stop_discovery() {
    ++stop_count;
  }

  auto list_devices() -> PollResult {
    if (polls.empty()) {
      return std::vector<RawDevice>{};
    }
    auto const idx = poll_index < polls.size() ? poll_index : polls.size() - 1;
    ++poll_index;
    return polls[idx];
  }

  auto now() const -> std::chrono::steady_clock::time_point {
    return current_time;
  }

  void sleep(std::chrono::steady_clock::duration d) {
    ++sleep_count;
    current_time += d;
  }

  void set_trusted(std::string const& path) {
    trusted_paths.push_back(path);
  }

  auto connect(std::string const& path) -> std::expected<void, std::string> {
    connected_paths.push_back(path);
    if (connect_error) {
      return std::unexpected{*connect_error};
    }
    return {};
  }
};

void test_untargeted_scan() {
  // 指定なしスキャン: タイムアウトまで全デバイスを収集し、正規化アドレスで重複排除する
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other", -70),
            make_device("/org/bluez/hci0/dev_empty", "", "NoAddr", -90),
        },
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other", -55),
            make_device("/org/bluez/hci0/dev_AA", "AA:BB:CC:DD:EE:FF", "Badge", -48),
        },
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_AA", "aa:bb:cc:dd:ee:ff", "Badge", -42),
        },
    };

    auto const result = scan_devices(1200ms, std::nullopt, ops, 400ms);
    check(result.has_value(), "untargeted scan succeeds");
    check(ops.start_count == 1 && ops.stop_count == 1, "untargeted scan start/stop once");
    check(ops.sleep_count == 3, "untargeted scan runs until timeout");
    if (result) {
      check(result->size() == 2, "untargeted scan returns deduplicated non-empty devices");
      auto const dev_other = find_device_by_address(*result, "11:22:33:44:55:66");
      auto const dev_badge = find_device_by_address(*result, "AA:BB:CC:DD:EE:FF");
      check(dev_other.has_value() && dev_other->rssi == -55, "untargeted keeps latest other RSSI");
      check(dev_badge.has_value() && dev_badge->rssi == -42, "untargeted deduplicates across case");
    }
  }

  // 指定なしスキャンで未発見時は空を返す
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {std::vector<RawDevice>{}};
    auto const result = scan_devices(800ms, std::nullopt, ops, 400ms);
    check(result.has_value() && result->empty(), "untargeted empty scan returns empty vector");
    check(ops.start_count == 1 && ops.stop_count == 1, "untargeted empty start/stop once");
  }
}

void test_targeted_scan() {
  // 大文字小文字差があっても一致して早期終了し、対象1件だけを返す
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other"),
        },
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other"),
            make_device("/org/bluez/hci0/dev_AA", "AA:BB:CC:DD:EE:FF", "Badge"),
            make_device("/org/bluez/hci0/dev_22", "22:33:44:55:66:77", "Other2"),
        },
    };

    auto const result = scan_devices(4000ms, std::string_view{"aa:bb:cc:dd:ee:ff"}, ops, 400ms);
    check(result.has_value(), "targeted scan succeeds");
    check(ops.start_count == 1 && ops.stop_count == 1, "targeted scan start/stop once");
    check(ops.sleep_count == 1, "targeted scan exits early on case-insensitive match");
    if (result) {
      check(result->size() == 1, "targeted scan returns only matched device");
      if (result->size() == 1) {
        check((*result)[0].path == "/org/bluez/hci0/dev_AA", "targeted scan matched right path");
        check((*result)[0].address == "AA:BB:CC:DD:EE:FF", "targeted scan keeps original address");
      }
    }
  }

  // タイムアウトまでに未発見の場合、別デバイスが見つかっていても空を返す
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other1"),
            make_device("/org/bluez/hci0/dev_22", "22:33:44:55:66:77", "Other2"),
        },
    };

    auto const result = scan_devices(1200ms, std::string_view{"aa:bb:cc:dd:ee:ff"}, ops, 400ms);
    check(result.has_value(), "targeted timeout returns expected value");
    check(ops.start_count == 1 && ops.stop_count == 1, "targeted timeout start/stop once");
    check(ops.sleep_count == 3, "targeted timeout polls until deadline");
    if (result) {
      check(result->empty(), "targeted timeout returns empty instead of unrelated devices");
    }
  }

  // 一時的な一覧取得エラー後に一致デバイスが現れても検出できる
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {
        std::unexpected{std::string{"transient dbus error"}},
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_AA", "aA:Bb:cC:Dd:eE:Ff", "Badge"),
        },
    };

    auto const result = scan_devices(2000ms, std::string_view{"AA:BB:CC:DD:EE:FF"}, ops, 400ms);
    check(result.has_value() && result->size() == 1, "targeted scan recovers from poll error");
    if (result && result->size() == 1) {
      check((*result)[0].path == "/org/bluez/hci0/dev_AA", "recovered scan matched right path");
    }
  }

  // 空アドレス指定時は空アドレスデバイスにも一致させず空を返す
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_empty", "", "NoAddr"),
        },
    };

    auto const result = scan_devices(1200ms, std::string_view{""}, ops, 400ms);
    check(result.has_value() && result->empty(), "empty target address returns empty");
    check(ops.start_count == 0 && ops.stop_count == 0, "empty target address skips discovery");
  }
}

void test_connect_target_device() {
  // キャッシュに別デバイスしかなく、フォールバックスキャンもタイムアウトした場合:
  // device not found を返し、別デバイスを Trusted 化・接続しない
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other1"),
        },
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other1"),
            make_device("/org/bluez/hci0/dev_22", "22:33:44:55:66:77", "Other2"),
        },
    };

    auto const result = connect_target_device("aa:bb:cc:dd:ee:ff", 1200ms, ops, 400ms);
    check(!result.has_value(), "connect fails when target device is absent");
    if (!result) {
      check(result.error() == "device not found: aa:bb:cc:dd:ee:ff",
            "connect returns device not found error");
    }
    check(ops.start_count == 1 && ops.stop_count == 1, "connect ran fallback scan once");
    check(ops.trusted_paths.empty(), "connect does not trust unrelated device");
    check(ops.connected_paths.empty(), "connect does not connect unrelated device");
  }

  // キャッシュに大文字小文字違いで存在する場合: スキャンせず一致デバイスを Trusted 化・接続
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other1"),
            make_device("/org/bluez/hci0/dev_AA", "AA:BB:CC:DD:EE:FF", "Badge"),
        },
    };

    auto const result = connect_target_device("aa:bb:cc:dd:ee:ff", 1200ms, ops, 400ms);
    check(result.has_value() && *result == "/org/bluez/hci0/dev_AA",
          "connect matches cached device case-insensitively");
    check(ops.start_count == 0 && ops.stop_count == 0, "cached connect skips scan");
    check(ops.trusted_paths.size() == 1 && ops.trusted_paths[0] == "/org/bluez/hci0/dev_AA",
          "cached connect trusts only matched device");
    check(ops.connected_paths.size() == 1 && ops.connected_paths[0] == "/org/bluez/hci0/dev_AA",
          "cached connect connects only matched device");
  }

  // キャッシュに無くフォールバックスキャンで大文字小文字違いのアドレスを発見した場合
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {
        // キャッシュ検索 (1回目)
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other1"),
        },
        // スキャン 1回目
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other1"),
        },
        // スキャン 2回目で対象発見
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_11", "11:22:33:44:55:66", "Other1"),
            make_device("/org/bluez/hci0/dev_AA", "AA:BB:CC:DD:EE:FF", "Badge"),
        },
    };

    auto const result = connect_target_device("aA:bB:cC:dD:eE:fF", 4000ms, ops, 400ms);
    check(result.has_value() && *result == "/org/bluez/hci0/dev_AA",
          "fallback scan matches mixed-case address");
    check(ops.start_count == 1 && ops.stop_count == 1, "fallback scan start/stop once");
    check(ops.sleep_count == 1, "fallback scan exits early once matched");
    check(ops.trusted_paths.size() == 1 && ops.trusted_paths[0] == "/org/bluez/hci0/dev_AA",
          "fallback connect trusts only matched device");
    check(ops.connected_paths.size() == 1 && ops.connected_paths[0] == "/org/bluez/hci0/dev_AA",
          "fallback connect connects only matched device");
  }

  // 空アドレスでの connect は空アドレスデバイスにも一致せず即失敗する
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_empty", "", "NoAddr"),
        },
    };

    auto const result = connect_target_device("", 1200ms, ops, 400ms);
    check(!result.has_value() && result.error() == "device not found: ",
          "empty address connect fails with device not found");
    check(ops.start_count == 0, "empty address connect does not scan");
    check(ops.trusted_paths.empty() && ops.connected_paths.empty(),
          "empty address connect does not trust or connect");
  }

  // 一致デバイスへの Connect 失敗時はエラーをそのまま返す
  {
    auto ops = FakeDiscoveryOps{};
    ops.polls = {
        std::vector<RawDevice>{
            make_device("/org/bluez/hci0/dev_AA", "AA:BB:CC:DD:EE:FF", "Badge"),
        },
    };
    ops.connect_error = "connect failed: timeout";

    auto const result = connect_target_device("aa:bb:cc:dd:ee:ff", 1200ms, ops, 400ms);
    check(!result.has_value() && result.error() == "connect failed: timeout",
          "connect error is propagated");
    check(ops.trusted_paths.size() == 1 && ops.trusted_paths[0] == "/org/bluez/hci0/dev_AA",
          "connect error case trusted matched device");
  }
}

}  // namespace

auto main() -> int {
  test_untargeted_scan();
  test_targeted_scan();
  test_connect_target_device();

  if (failures == 0) {
    std::cout << "all discovery tests passed\n";
  }
  return failures == 0 ? 0 : 1;
}
