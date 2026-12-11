// GATT サービス・特性のサブツリー限定解決および操作対象検証のオフラインテスト (BlueZ 不要)。

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gatt.hpp"

namespace {

using namespace std::chrono_literals;
using superband::detail::GattSnapshot;
using superband::detail::RawGattCharacteristic;
using superband::detail::RawGattService;
using superband::detail::ResolvedGatt;
using superband::detail::expand_uuid16;
using superband::detail::find_characteristic_path;
using superband::detail::is_object_path_in_subtree;
using superband::detail::kUartNotifyUuid;
using superband::detail::kUartServiceUuid;
using superband::detail::kUartWriteUuid;
using superband::detail::read_characteristic_value;
using superband::detail::read_uart_notify_value;
using superband::detail::resolve_device_gatt;
using superband::detail::start_uart_notify;
using superband::detail::validate_device_object_path;
using superband::detail::wait_device_gatt;
using superband::detail::write_uart_characteristic;

static_assert(is_object_path_in_subtree("/org/bluez/hci0/dev_AA/service0010",
                                        "/org/bluez/hci0/dev_AA"));
static_assert(is_object_path_in_subtree("/org/bluez/hci0/dev_AA/service0010/char0011",
                                        "/org/bluez/hci0/dev_AA"));
static_assert(!is_object_path_in_subtree("/org/bluez/hci0/dev_AA_BB/service0010",
                                         "/org/bluez/hci0/dev_AA"));
static_assert(!is_object_path_in_subtree("/org/bluez/hci0/dev_AA", "/org/bluez/hci0/dev_AA"));
static_assert(!is_object_path_in_subtree("/org/bluez/hci0/dev_AA/service0010", "/"));
static_assert(!is_object_path_in_subtree("/org/bluez/hci0/dev_AA/service0010", ""));
static_assert(expand_uuid16("2a19") == "00002a19-0000-1000-8000-00805f9b34fb");
static_assert(expand_uuid16("2A29") == "00002a29-0000-1000-8000-00805f9b34fb");

auto failures = 0;

void check(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++failures;
  }
}

void append_full_device(GattSnapshot& snapshot,
                        std::string_view dev_path,
                        bool uppercase_uuids = false,
                        bool include_extra_char = false) {
  auto const svc_uart = std::string{dev_path} + "/service0010";
  auto const svc_info = std::string{dev_path} + "/service0020";
  auto const svc_batt = std::string{dev_path} + "/service0030";

  auto const uart_svc_uuid =
      uppercase_uuids ? std::string{"7E400001-B5A3-F393-E0A9-E50E24DCCA9D"}
                      : std::string{kUartServiceUuid};
  auto const uart_write_uuid =
      uppercase_uuids ? std::string{"7E400002-B5A3-F393-E0A9-E50E24DCCA9D"}
                      : std::string{kUartWriteUuid};
  auto const uart_notify_uuid =
      uppercase_uuids ? std::string{"7E400003-B5A3-F393-E0A9-E50E24DCCA9D"}
                      : std::string{kUartNotifyUuid};

  snapshot.services.push_back(RawGattService{svc_uart, uart_svc_uuid, std::string{dev_path}});
  snapshot.services.push_back(RawGattService{svc_info, expand_uuid16("180a"), std::string{dev_path}});
  snapshot.services.push_back(RawGattService{svc_batt, expand_uuid16("180f"), std::string{dev_path}});

  snapshot.characteristics.push_back(
      RawGattCharacteristic{svc_uart + "/char0011", uart_write_uuid, svc_uart});
  snapshot.characteristics.push_back(
      RawGattCharacteristic{svc_uart + "/char0012", uart_notify_uuid, svc_uart});

  snapshot.characteristics.push_back(RawGattCharacteristic{
      svc_info + "/char0021",
      uppercase_uuids ? "00002A29-0000-1000-8000-00805F9B34FB" : expand_uuid16("2a29"), svc_info});
  snapshot.characteristics.push_back(
      RawGattCharacteristic{svc_info + "/char0022", expand_uuid16("2a24"), svc_info});
  snapshot.characteristics.push_back(
      RawGattCharacteristic{svc_info + "/char0023", expand_uuid16("2a26"), svc_info});
  snapshot.characteristics.push_back(
      RawGattCharacteristic{svc_info + "/char0024", expand_uuid16("2a27"), svc_info});
  snapshot.characteristics.push_back(
      RawGattCharacteristic{svc_info + "/char0025", expand_uuid16("2a28"), svc_info});
  snapshot.characteristics.push_back(
      RawGattCharacteristic{svc_batt + "/char0031", expand_uuid16("2a19"), svc_batt});

  if (include_extra_char) {
    auto const svc_gap = std::string{dev_path} + "/service0001";
    snapshot.services.push_back(RawGattService{svc_gap, expand_uuid16("1800"), std::string{dev_path}});
    snapshot.characteristics.push_back(
        RawGattCharacteristic{svc_gap + "/char0002", expand_uuid16("2a00"), svc_gap});
  }
}

struct FakeGattOps {
  using SnapshotResult = std::expected<GattSnapshot, std::string>;

  std::vector<SnapshotResult> polls;
  std::size_t poll_index = 0;
  std::chrono::steady_clock::time_point current_time{};
  int sleep_count = 0;

  auto read_gatt_snapshot() -> SnapshotResult {
    if (polls.empty()) {
      return GattSnapshot{};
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
};

void test_subtree_path_matching() {
  auto constexpr dev = std::string_view{"/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF"};

  check(is_object_path_in_subtree("/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF/service0010", dev),
        "direct child service path is in subtree");
  check(is_object_path_in_subtree("/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF/service0010/char0011", dev),
        "descendant characteristic path is in subtree");
  check(!is_object_path_in_subtree("/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF", dev),
        "device path itself is not in its own subtree");
  check(!is_object_path_in_subtree("/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF/", dev),
        "trailing slash without child segment is not in subtree");
  check(!is_object_path_in_subtree("/org/bluez/hci0/dev_AA_BB/service0010", "/org/bluez/hci0/dev_AA"),
        "similar prefix sibling device is not in subtree");
  check(!is_object_path_in_subtree("/org/bluez/hci0/dev_11_22_33_44_55_66/service0010", dev),
        "other device path is not in subtree");
  check(!is_object_path_in_subtree("/org/bluez/hci0/dev_AA/service0010", ""),
        "empty parent path never matches");
  check(!is_object_path_in_subtree("/org/bluez/hci0/dev_AA/service0010", "/"),
        "root parent path is rejected");
  check(!is_object_path_in_subtree("/org/bluez/hci0/dev_AA/service0010", "/org/bluez/hci0/dev_AA/"),
        "parent path with trailing slash is rejected");
  check(!is_object_path_in_subtree("org/bluez/hci0/dev_AA/service0010", "org/bluez/hci0/dev_AA"),
        "non-absolute parent path is rejected");
}

void test_multi_device_isolation() {
  auto constexpr dev_a = std::string_view{"/org/bluez/hci0/dev_11_22_33_44_55_66"};
  auto constexpr dev_b = std::string_view{"/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF"};

  // 同一 UUID を持つ 2 台のデバイスが存在するスナップショット (dev_a が先、dev_b が後)
  auto snapshot = GattSnapshot{};
  append_full_device(snapshot, dev_a, true, false);
  append_full_device(snapshot, dev_b, false, true);

  // 先に出現する dev_a を対象にした場合: 後続の dev_b に上書きされないこと
  {
    auto const resolved = resolve_device_gatt(dev_a, snapshot);
    check(resolved.device_path == dev_a, "resolved keeps target device_path A");
    check(resolved.write_path == std::string{dev_a} + "/service0010/char0011",
          "write_path belongs to target device A");
    check(resolved.notify_path == std::string{dev_a} + "/service0010/char0012",
          "notify_path belongs to target device A");
    check(resolved.char_by_uuid.size() == 8, "char_by_uuid contains only device A characteristics");
    check(!resolved.char_by_uuid.contains(expand_uuid16("2a00")),
          "char_by_uuid excludes characteristic existing only on device B");
    for (auto const& [uuid, path] : resolved.char_by_uuid) {
      (void)uuid;
      check(is_object_path_in_subtree(path, dev_a),
            "every char_by_uuid entry for device A is under device A subtree");
    }
    auto const batt = find_characteristic_path(resolved, "2a19");
    check(batt.has_value() && *batt == std::string{dev_a} + "/service0030/char0031",
          "battery characteristic resolves to device A");
    auto const mfg = find_characteristic_path(resolved, "2a29");
    check(mfg.has_value() && *mfg == std::string{dev_a} + "/service0020/char0021",
          "uppercase manufacturer characteristic resolves to device A");
  }

  // 後に出現する dev_b を対象にした場合: dev_b 配下のみが解決されること
  {
    auto const resolved = resolve_device_gatt(dev_b, snapshot);
    check(resolved.write_path == std::string{dev_b} + "/service0010/char0011",
          "write_path belongs to target device B");
    check(resolved.notify_path == std::string{dev_b} + "/service0010/char0012",
          "notify_path belongs to target device B");
    check(resolved.char_by_uuid.size() == 9, "char_by_uuid contains only device B characteristics");
    check(resolved.char_by_uuid.contains(expand_uuid16("2a00")),
          "char_by_uuid includes device B own extra characteristic");
    for (auto const& [uuid, path] : resolved.char_by_uuid) {
      (void)uuid;
      check(is_object_path_in_subtree(path, dev_b),
            "every char_by_uuid entry for device B is under device B subtree");
    }
  }

  // 類似プレフィックス (/org/bluez/hci0/dev_AA vs /org/bluez/hci0/dev_AA_BB) の隔離
  {
    auto constexpr short_dev = std::string_view{"/org/bluez/hci0/dev_AA"};
    auto constexpr longer_dev = std::string_view{"/org/bluez/hci0/dev_AA_BB"};
    auto prefix_snapshot = GattSnapshot{};
    append_full_device(prefix_snapshot, longer_dev, false, true);

    auto const resolved = resolve_device_gatt(short_dev, prefix_snapshot);
    check(resolved.write_path.empty() && resolved.notify_path.empty(),
          "longer prefix device UART is not matched by shorter device_path");
    check(resolved.char_by_uuid.empty(),
          "longer prefix device characteristics do not enter shorter device char_by_uuid");
  }
}

void test_relationship_validation() {
  auto constexpr dev_a = std::string_view{"/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF"};
  auto constexpr dev_b = std::string_view{"/org/bluez/hci0/dev_11_22_33_44_55_66"};

  // 1. パスは dev_a 配下だが GattService1.Device が別デバイスを指す場合は拒否
  {
    auto snapshot = GattSnapshot{};
    auto const svc_bad_dev = std::string{dev_a} + "/service0010";
    snapshot.services.push_back(
        RawGattService{svc_bad_dev, std::string{kUartServiceUuid}, std::string{dev_b}});
    snapshot.characteristics.push_back(
        RawGattCharacteristic{svc_bad_dev + "/char0011", std::string{kUartWriteUuid}, svc_bad_dev});
    snapshot.characteristics.push_back(
        RawGattCharacteristic{svc_bad_dev + "/char0012", std::string{kUartNotifyUuid}, svc_bad_dev});

    auto const resolved = resolve_device_gatt(dev_a, snapshot);
    check(resolved.write_path.empty() && resolved.notify_path.empty(),
          "reject service whose GattService1.Device points to another device");
    check(resolved.char_by_uuid.empty(),
          "reject characteristics under service with mismatched Device property");
  }

  // 2. GattService1.Device が空文字や "/" の不正値なら拒否
  {
    auto snapshot = GattSnapshot{};
    auto const svc_empty = std::string{dev_a} + "/service0010";
    auto const svc_root = std::string{dev_a} + "/service0011";
    snapshot.services.push_back(
        RawGattService{svc_empty, std::string{kUartServiceUuid}, std::string{""}});
    snapshot.services.push_back(
        RawGattService{svc_root, expand_uuid16("180f"), std::string{"/"}});
    snapshot.characteristics.push_back(
        RawGattCharacteristic{svc_empty + "/char0011", std::string{kUartWriteUuid}, svc_empty});
    snapshot.characteristics.push_back(
        RawGattCharacteristic{svc_root + "/char0012", expand_uuid16("2a19"), svc_root});

    auto const resolved = resolve_device_gatt(dev_a, snapshot);
    check(resolved.write_path.empty() && resolved.char_by_uuid.empty(),
          "reject services with invalid empty or root Device property");
  }

  // 3. GattService1.Device が省略 (std::nullopt) でもサブツリー内なら解決可能
  {
    auto snapshot = GattSnapshot{};
    auto const svc = std::string{dev_a} + "/service0010";
    snapshot.services.push_back(RawGattService{svc, std::string{kUartServiceUuid}, std::nullopt});
    snapshot.characteristics.push_back(
        RawGattCharacteristic{svc + "/char0011", std::string{kUartWriteUuid}, svc});
    snapshot.characteristics.push_back(
        RawGattCharacteristic{svc + "/char0012", std::string{kUartNotifyUuid}, svc});

    auto const resolved = resolve_device_gatt(dev_a, snapshot);
    check(resolved.write_path == svc + "/char0011" && resolved.notify_path == svc + "/char0012",
          "allow service under device subtree when Device property is omitted");
  }

  // 4. GattCharacteristic1.Service が別デバイスのサービスまたは未登録サービスを指す場合は拒否
  {
    auto snapshot = GattSnapshot{};
    auto const svc_a = std::string{dev_a} + "/service0010";
    auto const svc_b = std::string{dev_b} + "/service0010";
    snapshot.services.push_back(
        RawGattService{svc_a, std::string{kUartServiceUuid}, std::string{dev_a}});
    snapshot.services.push_back(
        RawGattService{svc_b, std::string{kUartServiceUuid}, std::string{dev_b}});

    // dev_a 配下のパスだが Service が dev_b のサービスを指している
    snapshot.characteristics.push_back(
        RawGattCharacteristic{svc_a + "/char0011", std::string{kUartWriteUuid}, svc_b});
    // dev_a 配下のパスだが Service が存在しないサービスを指している
    snapshot.characteristics.push_back(RawGattCharacteristic{
        std::string{dev_a} + "/service9999/char0012", std::string{kUartNotifyUuid},
        std::string{dev_a} + "/service9999"});
    // dev_a 配下の別サービスパスにあるのに Service だけ svc_a を指している不整合
    snapshot.characteristics.push_back(RawGattCharacteristic{
        std::string{dev_a} + "/service0020/char0013", expand_uuid16("2a19"), svc_a});

    auto const resolved = resolve_device_gatt(dev_a, snapshot);
    check(resolved.write_path.empty() && resolved.notify_path.empty(),
          "reject characteristics with foreign, missing, or mismatched parent Service");
    check(resolved.char_by_uuid.empty(),
          "char_by_uuid rejects characteristics with broken Service relationship");
  }

  // 5. 同一デバイス内の非 UART サービスに UART 特性 UUID があっても write/notify に採用しない
  {
    auto snapshot = GattSnapshot{};
    auto const svc_other = std::string{dev_a} + "/service0099";
    snapshot.services.push_back(
        RawGattService{svc_other, expand_uuid16("180f"), std::string{dev_a}});
    snapshot.characteristics.push_back(
        RawGattCharacteristic{svc_other + "/char0001", std::string{kUartWriteUuid}, svc_other});
    snapshot.characteristics.push_back(
        RawGattCharacteristic{svc_other + "/char0002", std::string{kUartNotifyUuid}, svc_other});

    auto const resolved = resolve_device_gatt(dev_a, snapshot);
    check(resolved.write_path.empty() && resolved.notify_path.empty(),
          "UART write/notify require parent service to be UART service");
  }

  // 6. 空 UUID の特性や不正な device_path は安全に無視される
  {
    auto snapshot = GattSnapshot{};
    auto const svc = std::string{dev_a} + "/service0010";
    snapshot.services.push_back(
        RawGattService{svc, std::string{kUartServiceUuid}, std::string{dev_a}});
    snapshot.characteristics.push_back(RawGattCharacteristic{svc + "/char0011", "", svc});

    auto const resolved_empty_uuid = resolve_device_gatt(dev_a, snapshot);
    check(resolved_empty_uuid.char_by_uuid.empty(), "empty characteristic UUID is ignored");

    auto full = GattSnapshot{};
    append_full_device(full, dev_a);
    for (auto const bad_dev : {std::string_view{""}, std::string_view{"/"},
                               std::string_view{"/org/bluez/hci0/dev_AA/"}}) {
      auto const resolved_bad = resolve_device_gatt(bad_dev, full);
      check(resolved_bad.device_path.empty() && resolved_bad.write_path.empty() &&
                resolved_bad.notify_path.empty() && resolved_bad.char_by_uuid.empty(),
            "invalid device_path resolves to empty result");
    }
  }
}

void test_wait_device_gatt() {
  auto constexpr dev_a = std::string_view{"/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF"};
  auto constexpr dev_b = std::string_view{"/org/bluez/hci0/dev_11_22_33_44_55_66"};

  // 1回目は別デバイス dev_b のみ存在、2回目で対象デバイス dev_a が現れるケース
  {
    auto poll1 = GattSnapshot{};
    append_full_device(poll1, dev_b, false, true);

    auto poll2 = poll1;
    append_full_device(poll2, dev_a, false, false);

    auto ops = FakeGattOps{};
    ops.polls = {poll1, poll2};

    auto const resolved = wait_device_gatt(dev_a, 3000ms, ops, 300ms);
    check(resolved.has_value(), "wait_device_gatt succeeds once target device services appear");
    check(ops.sleep_count == 1, "wait_device_gatt does not finish early on other device UART");
    if (resolved) {
      check(resolved->write_path == std::string{dev_a} + "/service0010/char0011",
            "wait_device_gatt selects target device write_path");
      check(resolved->notify_path == std::string{dev_a} + "/service0010/char0012",
            "wait_device_gatt selects target device notify_path");
      check(!resolved->char_by_uuid.contains(expand_uuid16("2a00")),
            "wait_device_gatt excludes other device characteristics");
    }
  }

  // 別デバイスに UART が揃っていても、対象デバイスに現れなければタイムアウトする
  {
    auto poll = GattSnapshot{};
    append_full_device(poll, dev_b, false, true);

    auto ops = FakeGattOps{};
    ops.polls = {poll};

    auto const resolved = wait_device_gatt(dev_a, 900ms, ops, 300ms);
    check(!resolved.has_value() && resolved.error() == "UART characteristics not found",
          "wait_device_gatt times out when only another device has UART characteristics");
    check(ops.sleep_count == 3, "wait_device_gatt polls until deadline");
  }

  // スナップショット取得エラーは即座に返す
  {
    auto ops = FakeGattOps{};
    ops.polls = {std::unexpected{std::string{"org.freedesktop.DBus.Error: disconnected"}}};
    auto const resolved = wait_device_gatt(dev_a, 900ms, ops, 300ms);
    check(!resolved.has_value() &&
              resolved.error() == "org.freedesktop.DBus.Error: disconnected",
          "wait_device_gatt propagates snapshot error");
    check(ops.sleep_count == 0, "wait_device_gatt does not sleep after snapshot error");
  }
}

void test_operations_target_connected_device_only() {
  auto constexpr dev_a = std::string_view{"/org/bluez/hci0/dev_11_22_33_44_55_66"};
  auto constexpr dev_b = std::string_view{"/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF"};

  auto snapshot = GattSnapshot{};
  append_full_device(snapshot, dev_a, false, false);
  append_full_device(snapshot, dev_b, false, true);

  auto const resolved = resolve_device_gatt(dev_a, snapshot);

  // write 操作が接続対象オブジェクトだけを参照すること
  {
    auto written_paths = std::vector<std::string>{};
    auto const frame = std::array<std::uint8_t, 4>{0xCD, 0x00, 0x01, 0x12};
    auto const wr = write_uart_characteristic(
        resolved, frame,
        [&](std::string_view path, std::span<std::uint8_t const> bytes)
            -> std::expected<void, std::string> {
          written_paths.emplace_back(path);
          check(bytes.size() == frame.size(), "write passes frame bytes");
          return {};
        });
    check(wr.has_value(), "write succeeds on resolved target device");
    check(written_paths.size() == 1 &&
              written_paths[0] == std::string{dev_a} + "/service0010/char0011",
          "write targets only connected device write characteristic");
  }

  // notify 開始および notify 値読み取りが接続対象オブジェクトだけを参照すること
  {
    auto notified_paths = std::vector<std::string>{};
    auto const sn = start_uart_notify(
        resolved, [&](std::string_view path) -> std::expected<void, std::string> {
          notified_paths.emplace_back(path);
          return {};
        });
    check(sn.has_value(), "start_notify succeeds on resolved target device");
    check(notified_paths.size() == 1 &&
              notified_paths[0] == std::string{dev_a} + "/service0010/char0012",
          "start_notify targets only connected device notify characteristic");

    auto polled_paths = std::vector<std::string>{};
    auto const notify_values = std::map<std::string, std::vector<std::uint8_t>>{
        {std::string{dev_a} + "/service0010/char0012", {0x01, 0x02}},
        {std::string{dev_b} + "/service0010/char0012", {0xFE, 0xFF}},
    };
    auto const val = read_uart_notify_value(
        resolved, [&](std::string_view path) -> std::optional<std::vector<std::uint8_t>> {
          polled_paths.emplace_back(path);
          auto const it = notify_values.find(std::string{path});
          if (it == notify_values.end()) {
            return std::nullopt;
          }
          return it->second;
        });
    check(polled_paths.size() == 1 &&
              polled_paths[0] == std::string{dev_a} + "/service0010/char0012",
          "notify poll targets only connected device notify characteristic");
    check(val.has_value() && *val == std::vector<std::uint8_t>{0x01, 0x02},
          "notify poll returns connected device value, not foreign device value");
  }

  // 各 read 操作 (device_info で参照する全 UUID + 対象外デバイスのみの UUID)
  {
    auto const remote_values = std::map<std::string, std::vector<std::uint8_t>>{
        {std::string{dev_a} + "/service0020/char0021", {'M', 'f', 'g', 'A'}},
        {std::string{dev_a} + "/service0020/char0022", {'M', 'o', 'd', 'A'}},
        {std::string{dev_a} + "/service0020/char0023", {'F', 'w', 'A'}},
        {std::string{dev_a} + "/service0020/char0024", {'H', 'w', 'A'}},
        {std::string{dev_a} + "/service0020/char0025", {'S', 'w', 'A'}},
        {std::string{dev_a} + "/service0030/char0031", {85}},
        {std::string{dev_b} + "/service0020/char0021", {'M', 'f', 'g', 'B'}},
        {std::string{dev_b} + "/service0030/char0031", {12}},
        {std::string{dev_b} + "/service0001/char0002", {'B', 'a', 'd', 'g', 'e', 'B'}},
    };
    auto read_paths = std::vector<std::string>{};
    auto const do_read = [&](std::string_view uuid16) {
      return read_characteristic_value(
          resolved, uuid16,
          [&](std::string_view path) -> std::expected<std::vector<std::uint8_t>, std::string> {
            read_paths.emplace_back(path);
            auto const it = remote_values.find(std::string{path});
            if (it == remote_values.end()) {
              return std::unexpected{std::string{"unexpected path"}};
            }
            return it->second;
          });
    };

    for (auto const uuid16 : {std::string_view{"2a29"}, std::string_view{"2a24"},
                              std::string_view{"2a26"}, std::string_view{"2a27"},
                              std::string_view{"2a28"}, std::string_view{"2a19"}}) {
      auto const val = do_read(uuid16);
      check(val.has_value(), "read succeeds for connected device characteristic");
    }
    check(read_paths.size() == 6, "all 6 device_info reads invoked I/O");
    for (auto const& path : read_paths) {
      check(is_object_path_in_subtree(path, dev_a),
            "every read operation targets only connected device A");
    }
    auto const batt = do_read("2a19");
    check(batt.has_value() && batt->size() == 1 && (*batt)[0] == 85,
          "battery read gets device A level (85), not device B level (12)");

    auto const count_before_foreign = read_paths.size();
    auto const foreign = do_read("2a00");
    check(!foreign.has_value() && foreign.error() == "characteristic not found: 2a00",
          "reading UUID present only on foreign device fails without touching foreign device");
    check(read_paths.size() == count_before_foreign,
          "foreign-only UUID read does not issue any D-Bus read");
  }

  // 不正な別デバイスパスが混入した ResolvedGatt でもガードが機能すること (defense in depth)
  {
    auto tampered = ResolvedGatt{};
    tampered.device_path = std::string{dev_a};
    tampered.write_path = std::string{dev_b} + "/service0010/char0011";
    tampered.notify_path = std::string{dev_b} + "/service0010/char0012";
    tampered.char_by_uuid[expand_uuid16("2a19")] = std::string{dev_b} + "/service0030/char0031";

    auto io_called = false;
    auto const wr = write_uart_characteristic(
        tampered, std::array<std::uint8_t, 1>{0x00},
        [&](std::string_view, std::span<std::uint8_t const>) -> std::expected<void, std::string> {
          io_called = true;
          return {};
        });
    auto const sn = start_uart_notify(
        tampered, [&](std::string_view) -> std::expected<void, std::string> {
          io_called = true;
          return {};
        });
    auto const nv = read_uart_notify_value(
        tampered, [&](std::string_view) -> std::optional<std::vector<std::uint8_t>> {
          io_called = true;
          return std::vector<std::uint8_t>{0x01};
        });
    auto const rd = read_characteristic_value(
        tampered, "2a19",
        [&](std::string_view) -> std::expected<std::vector<std::uint8_t>, std::string> {
          io_called = true;
          return std::vector<std::uint8_t>{99};
        });

    check(!validate_device_object_path(tampered, tampered.write_path),
          "validate_device_object_path rejects foreign path");
    check(!wr.has_value() && !sn.has_value() && !nv.has_value() && !rd.has_value(),
          "operations reject paths outside connected device_path");
    check(!io_called, "operations do not perform I/O for foreign paths");
  }
}

}  // namespace

auto main() -> int {
  test_subtree_path_matching();
  test_multi_device_isolation();
  test_relationship_validation();
  test_wait_device_gatt();
  test_operations_target_connected_device_only();

  if (failures == 0) {
    std::cout << "all gatt tests passed\n";
  }
  return failures == 0 ? 0 : 1;
}
