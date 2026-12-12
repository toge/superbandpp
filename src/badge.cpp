#include "superband/badge.hpp"
#include "superband/jpeg.hpp"

#include <sdbus-c++/sdbus-c++.h>

#include <algorithm>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "discovery.hpp"
#include "gatt.hpp"
#include "protocol.hpp"

namespace superband {
namespace {

using namespace std::chrono_literals;
using detail::Assembler;
using detail::Packet;
using detail::RawDevice;
using Properties = std::map<std::string, sdbus::Variant>;
using Interfaces = std::map<std::string, Properties>;
using ManagedObjects = std::map<sdbus::ObjectPath, Interfaces>;

auto constexpr kBluezDest = std::string_view{"org.bluez"};
auto constexpr kAdapterPath = std::string_view{"/org/bluez/hci0"};
auto constexpr kMovedFromError = std::string_view{"moved-from Badge"};

auto moved_from_error() -> std::unexpected<std::string> {
  return std::unexpected{std::string{kMovedFromError}};
}

template <typename T>
auto prop_or(const Properties& props, const std::string& key, T fallback) -> T {
  const auto it = props.find(key);
  if (it == props.end()) {
    return fallback;
  }
  try {
    return it->second.get<T>();
  } catch (...) {
    return fallback;
  }
}

auto prop_opt_object_path(Properties const& props, std::string const& key)
    -> std::optional<std::string> {
  auto const it = props.find(key);
  if (it == props.end()) {
    return std::nullopt;
  }
  try {
    return std::string{it->second.get<sdbus::ObjectPath>()};
  } catch (...) {
    // キーが存在するのに型不正な場合は省略扱いにせず不一致として拒否させる
    return std::string{};
  }
}

auto strip_nul(std::string text) -> std::string {
  while (!text.empty() && text.back() == '\0') {
    text.pop_back();
  }
  return text;
}

auto is_badge(const RawDevice& dev) -> bool {
  // Company 0xAA01, payload[10]=type(3=badge), payload[11]=0xDD marker
  return dev.has_manufacturer_data && dev.manufacturer_data.size() >= 12 &&
         dev.manufacturer_data[10] == 3 && dev.manufacturer_data[11] == 0xDD;
}

auto status_error_text(std::uint32_t code) -> std::string {
  using namespace std::string_literals;
  switch (code) {
    case 1: return "verification failed"s;
    case 2: return "upgrade success"s;
    case 3: return "battery too low"s;
    case 4: return "charging - unplug and retry"s;
    case 5: return "insufficient storage"s;
    case 6: return "theme count limit exceeded"s;
    case 7: return "duplicate upgrade"s;
    case 8: return "theme id not found"s;
    case 9: return "upgrade too frequent - wait and retry"s;
    default: return "unknown status"s;
  }
}

}  // namespace

struct Badge::Impl {
  std::unique_ptr<sdbus::IConnection> conn_;
  std::unique_ptr<sdbus::IProxy> adapter_;
  std::unique_ptr<sdbus::IProxy> device_;
  std::unique_ptr<sdbus::IProxy> write_proxy_;
  std::unique_ptr<sdbus::IProxy> notify_proxy_;
  std::string device_path_;
  detail::ResolvedGatt gatt_;

  Assembler assembler_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Packet> queue_;
  bool notify_started_ = false;
  std::vector<std::uint8_t> last_notify_value_;
  bool has_last_notify_value_ = false;
  std::uint64_t write_generation_ = 0;
  std::uint64_t delivered_generation_ = 0;

  Impl() {
    conn_ = sdbus::createSystemBusConnection();
    conn_->enterEventLoopAsync();
    adapter_ = proxy_for(std::string{kAdapterPath});
  }

  auto proxy_for(const std::string& path) -> std::unique_ptr<sdbus::IProxy> {
    return sdbus::createProxy(*conn_, sdbus::ServiceName{std::string{kBluezDest}},
                              sdbus::ObjectPath{path});
  }

  ~Impl() {
    disconnect_device();
    conn_->leaveEventLoop();
  }

  auto managed_objects() -> std::expected<ManagedObjects, std::string> {
    try {
      auto proxy = proxy_for("/");
      ManagedObjects objects;
      proxy->callMethod("GetManagedObjects")
          .onInterface("org.freedesktop.DBus.ObjectManager")
          .storeResultsTo(objects);
      return objects;
    } catch (const sdbus::Error& e) {
      return std::unexpected{std::string{e.getName() + ": " + e.getMessage()}};
    }
  }

  // 処理概要: BlueZ の管理オブジェクトから Device1 一覧を取り出す
  auto devices() -> std::expected<std::vector<RawDevice>, std::string> {
    auto objects = managed_objects();
    if (!objects) {
      return std::unexpected{objects.error()};
    }
    std::vector<RawDevice> out;
    for (const auto& [path, ifaces] : *objects) {
      const auto it = ifaces.find("org.bluez.Device1");
      if (it == ifaces.end()) {
        continue;
      }
      RawDevice dev;
      dev.path = std::string{path};
      dev.address = prop_or<std::string>(it->second, "Address", "");
      dev.name = prop_or<std::string>(it->second, "Name", "");
      dev.rssi = prop_or<std::int16_t>(it->second, "RSSI", 0);
      const auto mit = it->second.find("ManufacturerData");
      if (mit != it->second.end()) {
        try {
          const auto mfg = mit->second.get<std::map<std::uint16_t, sdbus::Variant>>();
          if (const auto eit = mfg.find(0xAA01); eit != mfg.end()) {
            dev.manufacturer_data = eit->second.get<std::vector<std::uint8_t>>();
            dev.has_manufacturer_data = true;
          }
        } catch (...) {
        }
      }
      out.push_back(std::move(dev));
    }
    return out;
  }

  void call_best_effort(sdbus::IProxy& proxy, const char* iface, const char* method) {
    try {
      // MethodInvoker は一時オブジェクトのデストラクタで実行される
      proxy.callMethod(method).onInterface(iface);
    } catch (...) {
    }
  }

  struct DiscoveryOps {
    Impl& self;
    void start_discovery() {
      self.call_best_effort(*self.adapter_, "org.bluez.Adapter1", "StartDiscovery");
    }
    void stop_discovery() {
      self.call_best_effort(*self.adapter_, "org.bluez.Adapter1", "StopDiscovery");
    }
    auto list_devices() -> std::expected<std::vector<RawDevice>, std::string> {
      return self.devices();
    }
    auto now() const -> std::chrono::steady_clock::time_point {
      return std::chrono::steady_clock::now();
    }
    void sleep(std::chrono::steady_clock::duration d) const {
      std::this_thread::sleep_for(d);
    }
  };

  // 処理概要: LE スキャンしてデバイス一覧を集める。want_address 指定時は一致した1件のみ返す。
  auto scan_impl(std::chrono::seconds timeout,
                 std::optional<std::string_view> want_address = std::nullopt)
      -> std::expected<std::vector<RawDevice>, std::string> {
    return detail::scan_devices(timeout, want_address, DiscoveryOps{*this});
  }

  void set_device_trusted(const std::string& path) {
    try {
      auto proxy = proxy_for(path);
      proxy->callMethod("Set")
          .onInterface("org.freedesktop.DBus.Properties")
          .withArguments(std::string{"org.bluez.Device1"}, std::string{"Trusted"},
                         sdbus::Variant{true});
    } catch (...) {
    }
  }

  // 処理概要: BlueZ の管理オブジェクトから GattService1 / GattCharacteristic1 一覧を取り出す
  auto gatt_snapshot() -> std::expected<detail::GattSnapshot, std::string> {
    auto objects = managed_objects();
    if (!objects) {
      return std::unexpected{objects.error()};
    }
    auto snapshot = detail::GattSnapshot{};
    for (auto const& [opath, ifaces] : *objects) {
      auto const opath_str = std::string{opath};
      if (auto const sit = ifaces.find("org.bluez.GattService1"); sit != ifaces.end()) {
        snapshot.services.push_back(detail::RawGattService{
            opath_str,
            prop_or<std::string>(sit->second, "UUID", ""),
            prop_opt_object_path(sit->second, "Device"),
        });
      }
      if (auto const cit = ifaces.find("org.bluez.GattCharacteristic1"); cit != ifaces.end()) {
        snapshot.characteristics.push_back(detail::RawGattCharacteristic{
            opath_str,
            prop_or<std::string>(cit->second, "UUID", ""),
            std::string{prop_or<sdbus::ObjectPath>(cit->second, "Service", sdbus::ObjectPath{})},
        });
      }
    }
    return snapshot;
  }

  // 処理概要: デバイスへ接続し、UART キャラクタリスティックを解決して通知を開始する
  auto connect_impl(std::string_view address) -> std::expected<void, std::string> {
    disconnect_device();

    struct ConnectOps : DiscoveryOps {
      void set_trusted(std::string const& path) {
        self.set_device_trusted(path);
      }
      auto connect(std::string const& path) -> std::expected<void, std::string> {
        self.device_path_ = path;
        self.device_ = self.proxy_for(path);
        try {
          self.device_->callMethod("Connect").onInterface("org.bluez.Device1");
          return {};
        } catch (sdbus::Error const& e) {
          return std::unexpected{std::string{"connect failed: "} + e.getMessage()};
        }
      }
    };

    auto connected = detail::connect_target_device(address, 12s, ConnectOps{{*this}});
    if (!connected) {
      disconnect_device();
      return std::unexpected{connected.error()};
    }

    struct GattOps {
      Impl& self;
      auto read_gatt_snapshot() -> std::expected<detail::GattSnapshot, std::string> {
        return self.gatt_snapshot();
      }
      auto now() const -> std::chrono::steady_clock::time_point {
        return std::chrono::steady_clock::now();
      }
      void sleep(std::chrono::steady_clock::duration d) const {
        std::this_thread::sleep_for(d);
      }
    };

    // サービス解決を待つ (接続した device_path_ 配下の UART ペアが現れるまで)
    auto resolved = detail::wait_device_gatt(device_path_, 20s, GattOps{*this});
    if (!resolved) {
      disconnect_device();
      return std::unexpected{resolved.error()};
    }

    gatt_ = std::move(*resolved);
    write_proxy_ = proxy_for(gatt_.write_path);
    notify_proxy_ = proxy_for(gatt_.notify_path);

    // Notify は PropertiesChanged シグナルではなく、GattCharacteristic1.Value の
    // ポーリングで回収する (wait_packet 内 poll_notify_value 参照)。

    auto started = detail::start_uart_notify(
        gatt_, [&](std::string_view) -> std::expected<void, std::string> {
          try {
            notify_proxy_->callMethod("StartNotify").onInterface("org.bluez.GattCharacteristic1");
            return {};
          } catch (sdbus::Error const& e) {
            return std::unexpected{std::string{"StartNotify failed: "} + e.getMessage()};
          }
        });
    if (!started) {
      disconnect_device();
      return std::unexpected{started.error()};
    }
    notify_started_ = true;

    if (auto wr = write_frame(detail::kPairFrame); !wr) {
      disconnect_device();
      return std::unexpected{wr.error()};
    }
    std::this_thread::sleep_for(350ms);
    {
      const std::lock_guard lock{mutex_};
      queue_.clear();
    }
    has_last_notify_value_ = false;
    (void)poll_notify_value(true);
    return {};
  }

  void disconnect_device() {
    if (notify_proxy_ && notify_started_) {
      call_best_effort(*notify_proxy_, "org.bluez.GattCharacteristic1", "StopNotify");
      notify_started_ = false;
    }
    if (device_) {
      call_best_effort(*device_, "org.bluez.Device1", "Disconnect");
    }
    notify_proxy_.reset();
    write_proxy_.reset();
    device_.reset();
    device_path_.clear();
    gatt_ = {};
  }

  // 処理概要: フレームを 20B 断片 (write-without-response, 6ms間隔) で送る
  auto write_frame(std::span<const std::uint8_t> frame) -> std::expected<void, std::string> {
    if (!write_proxy_) {
      return std::unexpected{std::string{"not connected"}};
    }
    return detail::write_uart_characteristic(
        gatt_, frame,
        [&](std::string_view, std::span<std::uint8_t const> bytes)
            -> std::expected<void, std::string> {
          auto const options = std::map<std::string, sdbus::Variant>{
              {"type", sdbus::Variant{std::string{"command"}}}};
          try {
            for (std::size_t off = 0; off < bytes.size(); off += detail::kFragmentSize) {
              auto const len = std::min(detail::kFragmentSize, bytes.size() - off);
              auto const piece = std::vector<std::uint8_t>{
                  bytes.begin() + static_cast<std::ptrdiff_t>(off),
                  bytes.begin() + static_cast<std::ptrdiff_t>(off + len)};
              write_proxy_->callMethod("WriteValue")
                  .onInterface("org.bluez.GattCharacteristic1")
                  .withArguments(piece, options);
              std::this_thread::sleep_for(6ms);
            }
          } catch (sdbus::Error const& e) {
            return std::unexpected{std::string{"write failed: "} + e.getMessage()};
          }
          ++write_generation_;
          return {};
        });
  }

  auto read_characteristic(std::string_view uuid16)
      -> std::expected<std::vector<std::uint8_t>, std::string> {
    return detail::read_characteristic_value(
        gatt_, uuid16,
        [&](std::string_view path) -> std::expected<std::vector<std::uint8_t>, std::string> {
          try {
            auto proxy = proxy_for(std::string{path});
            auto value = std::vector<std::uint8_t>{};
            proxy->callMethod("ReadValue")
                .onInterface("org.bluez.GattCharacteristic1")
                .withArguments(std::map<std::string, sdbus::Variant>{})
                .storeResultsTo(value);
            return value;
          } catch (sdbus::Error const& e) {
            return std::unexpected{std::string{"read failed: "} + e.getMessage()};
          }
        });
  }

  auto read_string(std::string_view uuid16) -> std::string {
    if (auto bytes = read_characteristic(uuid16); bytes) {
      return strip_nul(std::string{reinterpret_cast<const char*>(bytes->data()), bytes->size()});
    }
    return {};
  }

  // 処理概要: Notify キャラクタリスティックの Value 変化をポーリングで拾い、キューへ入れる。
  // baseline_only のときは現在値を基準値として覚えるだけにする。
  void poll_notify_value(bool baseline_only) {
    auto const bytes_opt = detail::read_uart_notify_value(
        gatt_, [&](std::string_view path) -> std::optional<std::vector<std::uint8_t>> {
          auto objects = managed_objects();
          if (!objects) {
            return std::nullopt;
          }
          auto const oit = objects->find(sdbus::ObjectPath{std::string{path}});
          if (oit == objects->end()) {
            return std::nullopt;
          }
          auto const iit = oit->second.find("org.bluez.GattCharacteristic1");
          if (iit == oit->second.end()) {
            return std::nullopt;
          }
          auto const vit = iit->second.find("Value");
          if (vit == iit->second.end()) {
            return std::nullopt;
          }
          try {
            return vit->second.get<std::vector<std::uint8_t>>();
          } catch (...) {
            return std::nullopt;
          }
        });
    if (!bytes_opt) {
      return;
    }
    auto const& bytes = *bytes_opt;
    if (baseline_only || !has_last_notify_value_) {
      last_notify_value_ = bytes;
      has_last_notify_value_ = true;
      delivered_generation_ = write_generation_;
      return;
    }
    // 同一バイトの応答を繰り返し受け取るケース (dial-info 再取得等) があるため、
    // 値の変化に加えて「書き込み世代が進んだ」場合も再配信する。
    if (bytes == last_notify_value_ && write_generation_ == delivered_generation_) {
      return;
    }
    last_notify_value_ = bytes;
    delivered_generation_ = write_generation_;
    auto packets = assembler_.push(bytes);
    {
      const std::lock_guard lock{mutex_};
      for (auto& pkt : packets) {
        queue_.push_back(std::move(pkt));
      }
    }
    cv_.notify_all();
  }

  // 処理概要: 条件に一致する Packet を待つ。poll_status 時は 5 秒毎にステータス照会を送る。
  template <typename Pred>
  auto wait_packet(Pred pred, std::chrono::seconds timeout, bool poll_status)
      -> std::expected<Packet, std::string> {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    auto next_poll = std::chrono::steady_clock::now() + 5s;
    while (true) {
      {
        const std::lock_guard lock{mutex_};
        if (!queue_.empty()) {
          Packet pkt = std::move(queue_.front());
          queue_.pop_front();
          if (pred(pkt)) {
            return pkt;
          }
          continue;
        }
      }
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        return std::unexpected{std::string{"timeout waiting for packet"}};
      }
      poll_notify_value(false);
      if (poll_status && now >= next_poll) {
        (void)write_frame(detail::fitpro_frame(detail::kDialInfoModule, 1));
        next_poll = std::chrono::steady_clock::now() + 5s;
      }
      std::this_thread::sleep_for(30ms);
    }
  }

  // dial ステータス (0x20/1, u32BE) で期待コードを待つ
  auto wait_status(std::uint32_t expected, std::chrono::seconds timeout)
      -> std::expected<void, std::string> {
    auto pkt = wait_packet(
        [expected](const Packet& p) {
          if (p.module != detail::kDialInfoModule || p.cmd != 1) {
            return false;
          }
          const auto code = detail::status_code(p.payload);
          return code && (*code == expected || (*code >= 1 && *code <= 9) || *code >= 100000000);
        },
        timeout, true);
    if (!pkt) {
      return std::unexpected{std::string{"timeout waiting for dial status "} +
                             std::to_string(expected)};
    }
    const auto code = *detail::status_code(pkt->payload);
    if (code == expected) {
      return {};
    }
    if (code >= 100000000) {
      const auto text = std::to_string(code);
      const auto free_bytes = text.size() > 2 && text[1] == '0' ? text.substr(2) : std::string{"?"};
      return std::unexpected{std::string{"device refused dial (storage) status="} +
                             text + " free~" + free_bytes + "B"};
    }
    return std::unexpected{std::string{"device error status="} + std::to_string(code) + " (" +
                           status_error_text(code) + ")"};
  }

  auto handshake_probes() -> std::expected<void, std::string> {
    for (const auto cmd : {std::uint8_t{10}, std::uint8_t{12}, std::uint8_t{28}}) {
      if (auto wr = write_frame(detail::fitpro_frame(detail::kLegacyModule, cmd)); !wr) {
        return std::unexpected{wr.error()};
      }
      std::this_thread::sleep_for(120ms);
    }
    return {};
  }

  // 処理概要: WatchTheme3 で符号化済み JPEG を転送する (start→data×n→finish)
  auto push_encoded(std::span<const std::uint8_t> jpeg, const DialInfo& info)
      -> std::expected<void, std::string> {
    const auto meta = detail::describe_jpeg(jpeg);
    if (!meta.ok) {
      return std::unexpected{std::string{"JPEG does not satisfy device rules (JFIF/baseline/4:4:4)"}};
    }
    if (meta.width != info.width || meta.height != info.height) {
      return std::unexpected{std::string{"JPEG size does not match dial size"}};
    }
    auto padded = detail::jpeg_pad_to_multiple(jpeg, detail::kChunkSize);
    if (!padded) {
      return std::unexpected{padded.error()};
    }
    std::vector<std::uint8_t> blob;
    blob.reserve(4 + padded->size());
    const auto part_len = static_cast<std::uint32_t>(padded->size());
    blob.push_back(static_cast<std::uint8_t>(part_len >> 24));
    blob.push_back(static_cast<std::uint8_t>(part_len >> 16));
    blob.push_back(static_cast<std::uint8_t>(part_len >> 8));
    blob.push_back(static_cast<std::uint8_t>(part_len));
    blob.insert(blob.end(), padded->begin(), padded->end());

    if (auto hs = handshake_probes(); !hs) {
      return std::unexpected{hs.error()};
    }
    std::this_thread::sleep_for(200ms);

    const auto start_payload = detail::build_dial_start_payload(
        static_cast<std::uint32_t>(blob.size()), 2);
    if (auto wr = write_frame(detail::fitpro_frame(detail::kDialModule, 2, start_payload)); !wr) {
      return std::unexpected{wr.error()};
    }
    // start の ACK は write_dial_and_wait 相当: 書いたフレームのステータスを待つ
    if (auto st = wait_status(1000, 15s); !st) {
      return std::unexpected{st.error()};
    }

    const auto total_chunks = (blob.size() + detail::kChunkSize - 1) / detail::kChunkSize;
    for (std::size_t idx = 0; idx < total_chunks; ++idx) {
      const auto seq = static_cast<std::uint16_t>(idx + 1);
      const auto begin = idx * detail::kChunkSize;
      const auto len = std::min(detail::kChunkSize, blob.size() - begin);
      const std::span<const std::uint8_t> part{blob.data() + begin, len};
      const auto payload = detail::build_data_payload(seq, part);
      const auto frame = detail::fitpro_frame(detail::kDialModule, 1, payload);
      const bool is_last = idx + 1 == total_chunks;
      if (is_last) {
        // パディング済みなので通常は ACK が返る。短時間で打ち切って FINISH へ進む。
        if (auto wr = write_frame(frame); !wr) {
          return std::unexpected{wr.error()};
        }
        (void)wait_status(1000 + seq, 3s);
        break;
      }
      bool acked = false;
      for (int attempt = 0; attempt < 2 && !acked; ++attempt) {
        if (attempt > 0) {
          std::this_thread::sleep_for(500ms);
        }
        if (auto wr = write_frame(frame); !wr) {
          return std::unexpected{wr.error()};
        }
        if (auto st = wait_status(1000 + seq, 15s); st) {
          acked = true;
        } else if (attempt == 1) {
          return std::unexpected{st.error()};
        }
      }
    }

    const auto sum = detail::byte_sum(blob);
    const std::array<std::uint8_t, 4> finish_payload{
        static_cast<std::uint8_t>(sum >> 24), static_cast<std::uint8_t>(sum >> 16),
        static_cast<std::uint8_t>(sum >> 8), static_cast<std::uint8_t>(sum)};
    if (auto wr = write_frame(detail::fitpro_frame(detail::kDialModule, 3, finish_payload)); !wr) {
      return std::unexpected{wr.error()};
    }
    return wait_status(2, 30s);
  }
};

Badge::Badge() : impl_{std::make_unique<Impl>()} {}
Badge::~Badge() = default;
Badge::Badge(Badge&&) noexcept = default;
auto Badge::operator=(Badge&&) noexcept -> Badge& = default;

auto Badge::scan(std::chrono::seconds timeout)
    -> std::expected<std::vector<ScanResult>, std::string> {
  Badge badge;
  auto devs = badge.impl_->scan_impl(timeout, std::nullopt);
  if (!devs) {
    return std::unexpected{devs.error()};
  }
  std::vector<ScanResult> out;
  for (auto& dev : *devs) {
    if (!is_badge(dev)) {
      continue;
    }
    out.push_back(ScanResult{dev.address, dev.name, dev.rssi, dev.manufacturer_data});
  }
  return out;
}

auto Badge::connect(std::string_view address) -> std::expected<void, std::string> {
  if (!impl_) {
    return moved_from_error();
  }
  return impl_->connect_impl(address);
}

void Badge::disconnect() {
  if (!impl_) {
    return;
  }
  impl_->disconnect_device();
}

auto Badge::device_info() -> std::expected<DeviceInfo, std::string> {
  if (!impl_) {
    return moved_from_error();
  }
  DeviceInfo info;
  info.manufacturer = impl_->read_string("2a29");
  info.model = impl_->read_string("2a24");
  info.firmware = impl_->read_string("2a26");
  info.hardware = impl_->read_string("2a27");
  info.software = impl_->read_string("2a28");
  if (auto bytes = impl_->read_characteristic("2a19"); bytes && !bytes->empty()) {
    info.battery_percent = (*bytes)[0];
  }
  return info;
}

auto Badge::find_device() -> std::expected<void, std::string> {
  if (!impl_) {
    return moved_from_error();
  }
  const std::array<std::uint8_t, 1> payload{0x01};
  return impl_->write_frame(detail::fitpro_frame(0x12, 11, payload));
}

auto Badge::sync_time(std::chrono::system_clock::time_point now)
    -> std::expected<void, std::string> {
  if (!impl_) {
    return moved_from_error();
  }
  const auto t = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
  localtime_r(&t, &tm);
  const auto packed = detail::pack_sync_time(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                                             tm.tm_hour, tm.tm_min, tm.tm_sec);
  const std::array<std::uint8_t, 4> payload{
      static_cast<std::uint8_t>(packed >> 24), static_cast<std::uint8_t>(packed >> 16),
      static_cast<std::uint8_t>(packed >> 8), static_cast<std::uint8_t>(packed)};
  return impl_->write_frame(detail::fitpro_frame(0x12, 1, payload));
}

auto Badge::dial_info() -> std::expected<DialInfo, std::string> {
  if (!impl_) {
    return moved_from_error();
  }
  if (auto wr = impl_->write_frame(detail::fitpro_frame(detail::kDialInfoModule, 2)); !wr) {
    return std::unexpected{wr.error()};
  }
  auto pkt = impl_->wait_packet(
      [](const Packet& p) { return p.module == detail::kDialInfoModule && p.cmd == 2; }, 6s, false);
  if (!pkt) {
    return std::unexpected{pkt.error()};
  }
  if (auto info = detail::parse_dial_info(pkt->payload); info) {
    return *info;
  }
  return std::unexpected{std::string{"malformed dial info"}};
}

auto Badge::remain_space() -> std::expected<std::uint64_t, std::string> {
  if (!impl_) {
    return moved_from_error();
  }
  if (auto wr = impl_->write_frame(detail::fitpro_frame(detail::kDialInfoModule, 4)); !wr) {
    return std::unexpected{wr.error()};
  }
  auto pkt = impl_->wait_packet(
      [](const Packet& p) { return p.module == detail::kDialInfoModule && p.cmd == 4; }, 6s, false);
  if (!pkt) {
    return std::unexpected{pkt.error()};
  }
  std::uint64_t value = 0;
  for (const auto b : pkt->payload) {
    value = (value << 8) | b;
  }
  return value;
}

auto Badge::push_jpeg(std::span<const std::uint8_t> jpeg) -> std::expected<void, std::string> {
  if (!impl_) {
    return moved_from_error();
  }
  auto info = dial_info();
  if (!info) {
    return std::unexpected{info.error()};
  }
  return impl_->push_encoded(jpeg, *info);
}

auto Badge::push_image(const RgbImage& image, int jpeg_quality)
    -> std::expected<void, std::string> {
  if (!impl_) {
    return moved_from_error();
  }
  auto info = dial_info();
  if (!info) {
    return std::unexpected{info.error()};
  }
  if (image.width != info->width || image.height != info->height) {
    return std::unexpected{std::string{"image size must match dial size ("} +
                           std::to_string(info->width) + "x" + std::to_string(info->height) + ")"};
  }
  auto jpeg = encode_jpeg444(image.rgb888, image.width, image.height, jpeg_quality);
  if (!jpeg) {
    return std::unexpected{jpeg.error()};
  }
  return impl_->push_encoded(*jpeg, *info);
}

}  // namespace superband
