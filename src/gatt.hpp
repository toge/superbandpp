#pragma once

// GATT サービス・特性の解決および接続対象デバイス配下のパス検証ロジック (BlueZ I/O は注入)。

#include <chrono>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "discovery.hpp"

namespace superband::detail {

inline auto constexpr kUartServiceUuid = std::string_view{"7e400001-b5a3-f393-e0a9-e50e24dcca9d"};
inline auto constexpr kUartWriteUuid = std::string_view{"7e400002-b5a3-f393-e0a9-e50e24dcca9d"};
inline auto constexpr kUartNotifyUuid = std::string_view{"7e400003-b5a3-f393-e0a9-e50e24dcca9d"};
inline auto constexpr kGattPollInterval = std::chrono::milliseconds{300};

struct RawGattService {
  std::string path;
  std::string uuid;
  std::optional<std::string> device;  // GattService1.Device (存在する場合に検証)
};

struct RawGattCharacteristic {
  std::string path;
  std::string uuid;
  std::string service;  // GattCharacteristic1.Service
};

struct GattSnapshot {
  std::vector<RawGattService> services;
  std::vector<RawGattCharacteristic> characteristics;
};

struct ResolvedGatt {
  std::string device_path;
  std::string write_path;
  std::string notify_path;
  std::map<std::string, std::string> char_by_uuid;  // lowercase uuid -> object path
};

// path が parent_path の厳密な D-Bus サブツリー (parent_path + "/" + ...) に属するか判定する。
constexpr auto is_object_path_in_subtree(std::string_view path, std::string_view parent_path)
    -> bool {
  if (parent_path.empty() || parent_path.front() != '/' || parent_path.back() == '/') {
    return false;
  }
  return path.size() > parent_path.size() + 1 && path.starts_with(parent_path) &&
         path[parent_path.size()] == '/';
}

// 16-bit GATT UUID を小文字正規化済みの 128-bit Base UUID へ展開する。
constexpr auto expand_uuid16(std::string_view uuid16) -> std::string {
  return std::string{"0000"} + normalize_address(uuid16) + "-0000-1000-8000-00805f9b34fb";
}

constexpr auto validate_device_object_path(ResolvedGatt const& resolved,
                                           std::string_view object_path) -> bool {
  return is_object_path_in_subtree(object_path, resolved.device_path);
}

// 処理概要: 接続した device_path のサブツリーに属し、かつ GattService1.Device /
// GattCharacteristic1.Service の親子関係が整合するサービス・特性だけを解決する。
inline auto resolve_device_gatt(std::string_view device_path, GattSnapshot const& snapshot)
    -> ResolvedGatt {
  auto resolved = ResolvedGatt{};
  if (device_path.empty() || device_path.front() != '/' || device_path.back() == '/') {
    return resolved;
  }
  resolved.device_path = std::string{device_path};

  auto device_services = std::set<std::string>{};
  auto uart_services = std::set<std::string>{};
  for (auto const& svc : snapshot.services) {
    if (!is_object_path_in_subtree(svc.path, device_path)) {
      continue;
    }
    if (svc.device && *svc.device != device_path) {
      continue;
    }
    device_services.insert(svc.path);
    if (normalize_address(svc.uuid) == kUartServiceUuid) {
      uart_services.insert(svc.path);
    }
  }

  for (auto const& ch : snapshot.characteristics) {
    if (!is_object_path_in_subtree(ch.path, device_path)) {
      continue;
    }
    if (!device_services.contains(ch.service)) {
      continue;
    }
    if (!is_object_path_in_subtree(ch.path, ch.service)) {
      continue;
    }
    auto const uuid = normalize_address(ch.uuid);
    if (uuid.empty()) {
      continue;
    }
    resolved.char_by_uuid[uuid] = ch.path;
    if (uart_services.contains(ch.service)) {
      if (uuid == kUartWriteUuid) {
        resolved.write_path = ch.path;
      } else if (uuid == kUartNotifyUuid) {
        resolved.notify_path = ch.path;
      }
    }
  }
  return resolved;
}

// 処理概要: device_path 配下に UART write/notify 特性のペアが現れるまでポーリングする。
template <typename Ops>
auto wait_device_gatt(std::string_view device_path,
                      std::chrono::steady_clock::duration timeout,
                      Ops&& ops,
                      std::chrono::steady_clock::duration poll_interval = kGattPollInterval)
    -> std::expected<ResolvedGatt, std::string> {
  auto const deadline = ops.now() + timeout;
  while (ops.now() < deadline) {
    auto snapshot = ops.read_gatt_snapshot();
    if (!snapshot) {
      return std::unexpected{snapshot.error()};
    }
    auto resolved = resolve_device_gatt(device_path, *snapshot);
    if (!resolved.write_path.empty() && !resolved.notify_path.empty()) {
      return resolved;
    }
    ops.sleep(poll_interval);
  }
  return std::unexpected{std::string{"UART characteristics not found"}};
}

inline auto find_characteristic_path(ResolvedGatt const& resolved, std::string_view uuid16)
    -> std::optional<std::string_view> {
  auto const it = resolved.char_by_uuid.find(expand_uuid16(uuid16));
  if (it == resolved.char_by_uuid.end()) {
    return std::nullopt;
  }
  if (!validate_device_object_path(resolved, it->second)) {
    return std::nullopt;
  }
  return std::string_view{it->second};
}

template <typename ReadOp>
auto read_characteristic_value(ResolvedGatt const& resolved,
                               std::string_view uuid16,
                               ReadOp&& read_op)
    -> std::expected<std::vector<std::uint8_t>, std::string> {
  auto const path = find_characteristic_path(resolved, uuid16);
  if (!path) {
    return std::unexpected{std::string{"characteristic not found: "} + std::string{uuid16}};
  }
  return read_op(*path);
}

template <typename WriteOp>
auto write_uart_characteristic(ResolvedGatt const& resolved,
                               std::span<std::uint8_t const> data,
                               WriteOp&& write_op) -> std::expected<void, std::string> {
  if (!validate_device_object_path(resolved, resolved.write_path)) {
    return std::unexpected{std::string{"not connected"}};
  }
  return write_op(std::string_view{resolved.write_path}, data);
}

template <typename NotifyOp>
auto start_uart_notify(ResolvedGatt const& resolved, NotifyOp&& notify_op)
    -> std::expected<void, std::string> {
  if (!validate_device_object_path(resolved, resolved.notify_path)) {
    return std::unexpected{std::string{"not connected"}};
  }
  return notify_op(std::string_view{resolved.notify_path});
}

template <typename ValueLookupOp>
auto read_uart_notify_value(ResolvedGatt const& resolved, ValueLookupOp&& lookup_op)
    -> std::optional<std::vector<std::uint8_t>> {
  if (!validate_device_object_path(resolved, resolved.notify_path)) {
    return std::nullopt;
  }
  return lookup_op(std::string_view{resolved.notify_path});
}

}  // namespace superband::detail
