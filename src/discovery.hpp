#pragma once

// デバイス探索・アドレス正規化・接続対象解決ロジック (BlueZ I/O は呼び出し側から注入)。

#include <chrono>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace superband::detail {

inline auto constexpr kScanPollInterval = std::chrono::milliseconds{400};

struct RawDevice {
  std::string path;
  std::string address;
  std::string name;
  std::int16_t rssi = 0;
  std::vector<std::uint8_t> manufacturer_data;
  bool has_manufacturer_data = false;
};

// ASCII 大文字を小文字へ正規化する (MAC アドレス・UUID 比較用)。
constexpr auto normalize_address(std::string_view text) -> std::string {
  auto out = std::string{text};
  for (auto& ch : out) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  return out;
}

// 正規化済みアドレス同士を比較し、一致する最初のデバイスを返す。
constexpr auto find_device_by_address(std::span<RawDevice const> devices,
                                      std::string_view address) -> std::optional<RawDevice> {
  auto const target = normalize_address(address);
  if (target.empty()) {
    return std::nullopt;
  }
  for (auto const& dev : devices) {
    if (!dev.address.empty() && normalize_address(dev.address) == target) {
      return dev;
    }
  }
  return std::nullopt;
}

// 処理概要: LE スキャンしてデバイス一覧を集める。
// want_address を指定した場合は正規化済みアドレス一致で早期終了し、
// タイムアウトまでに一致しなければ空のベクタを返す。
template <typename Ops>
auto scan_devices(std::chrono::steady_clock::duration timeout,
                  std::optional<std::string_view> want_address,
                  Ops&& ops,
                  std::chrono::steady_clock::duration poll_interval = kScanPollInterval)
    -> std::expected<std::vector<RawDevice>, std::string> {
  auto const target = want_address
                          ? std::optional<std::string>{normalize_address(*want_address)}
                          : std::nullopt;
  if (target && target->empty()) {
    return std::vector<RawDevice>{};
  }

  ops.start_discovery();
  struct DiscoveryGuard {
    Ops& target_ops;
    ~DiscoveryGuard() {
      target_ops.stop_discovery();
    }
  };
  auto const guard = DiscoveryGuard{ops};

  auto const deadline = ops.now() + timeout;
  auto by_address = std::map<std::string, RawDevice>{};

  while (ops.now() < deadline) {
    if (auto devs = ops.list_devices(); devs) {
      if (target) {
        if (auto matched = find_device_by_address(*devs, *target); matched) {
          return std::vector<RawDevice>{std::move(*matched)};
        }
      } else {
        for (auto& dev : *devs) {
          auto const key = normalize_address(dev.address);
          if (!key.empty()) {
            by_address[key] = std::move(dev);
          }
        }
      }
    }
    ops.sleep(poll_interval);
  }

  if (target) {
    return std::vector<RawDevice>{};
  }

  auto out = std::vector<RawDevice>{};
  out.reserve(by_address.size());
  for (auto& [addr, dev] : by_address) {
    (void)addr;
    out.push_back(std::move(dev));
  }
  return out;
}

// 処理概要: キャッシュ検索 -> 見つからなければアドレス指定付きスキャン -> Trusted 化 -> Connect。
// 一致するデバイスが無い場合は Trusted 化・接続を行わずに device not found を返す。
template <typename Ops>
auto connect_target_device(std::string_view address,
                           std::chrono::steady_clock::duration scan_timeout,
                           Ops&& ops,
                           std::chrono::steady_clock::duration poll_interval = kScanPollInterval)
    -> std::expected<std::string, std::string> {
  auto const target = normalize_address(address);
  if (target.empty()) {
    return std::unexpected{std::string{"device not found: "} + std::string{address}};
  }

  auto path = std::string{};
  if (auto devs = ops.list_devices(); devs) {
    if (auto matched = find_device_by_address(*devs, target); matched) {
      path = std::move(matched->path);
    }
  }
  if (path.empty()) {
    if (auto found = scan_devices(scan_timeout, std::optional<std::string_view>{address}, ops,
                                  poll_interval);
        found) {
      if (auto matched = find_device_by_address(*found, target); matched) {
        path = std::move(matched->path);
      }
    }
  }
  if (path.empty()) {
    return std::unexpected{std::string{"device not found: "} + std::string{address}};
  }

  ops.set_trusted(path);
  if (auto connected = ops.connect(path); !connected) {
    return std::unexpected{connected.error()};
  }
  return path;
}

}  // namespace superband::detail
