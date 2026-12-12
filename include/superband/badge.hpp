#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace superband {

struct ScanResult {
  std::string address;
  std::string name;
  std::int16_t rssi = 0;
  std::vector<std::uint8_t> manufacturer_data;  // company 0xAA01 のペイロード
};

struct DeviceInfo {
  std::string manufacturer;
  std::string model;
  std::string firmware;
  std::string hardware;
  std::string software;
  int battery_percent = -1;
};

struct DialInfo {
  int screen_type = 0;
  int grade = 0;
  int width = 0;
  int height = 0;
  std::string mch_model;
  std::string main_model;
  int config = 0;
  int algorithm = 0;
  int picture_nums = 0;
  int short_pkg_length = 0;
};

struct RgbImage {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> rgb888;  // packed row-major, 3 bytes/pixel
};

// SuperBand 電子バッジ (BG02 / LJ733) の BlueZ 経由制御。
// 転送方式は FitPro WatchTheme3 (0x1F/0x20)、画像は JPEG 4:4:4 (algorithm=4)。
//
// ムーブ後のオブジェクト契約:
// - ムーブ元の Badge は使用不能 (moved-from) 状態となる。
// - moved-from 状態に対して安全に行える操作は、破棄、disconnect() (何もしない)、
//   別インスタンスへのムーブ (ムーブ先も moved-from 状態)、および有効な Badge の
//   ムーブ代入 (有効状態へ復帰) である。
// - その他の非 static 公開メソッドを moved-from 状態で呼び出した場合、未定義動作や
//   クラッシュを起こさず std::unexpected("moved-from Badge") を返す。
class Badge {
 public:
  Badge();
  ~Badge();
  Badge(const Badge&) = delete;
  auto operator=(const Badge&) -> Badge& = delete;
  Badge(Badge&&) noexcept;
  auto operator=(Badge&&) noexcept -> Badge&;

  // ManufacturerData company=0xAA01 / type=3 のバッジを LE スキャンで探す。
  static auto scan(std::chrono::seconds timeout = std::chrono::seconds{12})
      -> std::expected<std::vector<ScanResult>, std::string>;

  auto connect(std::string_view address) -> std::expected<void, std::string>;
  void disconnect();

  auto device_info() -> std::expected<DeviceInfo, std::string>;
  auto find_device() -> std::expected<void, std::string>;
  auto sync_time(std::chrono::system_clock::time_point now) -> std::expected<void, std::string>;
  auto dial_info() -> std::expected<DialInfo, std::string>;
  auto remain_space() -> std::expected<std::uint64_t, std::string>;

  // JPEG バイト列を検証してそのまま転送する (baseline JFIF 4:4:4 前提)。
  auto push_jpeg(std::span<const std::uint8_t> jpeg) -> std::expected<void, std::string>;
  // RGB888 を jpegli で JPEG 4:4:4 に変換して転送する。
  auto push_image(const RgbImage& image, int jpeg_quality = 88)
      -> std::expected<void, std::string>;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace superband
