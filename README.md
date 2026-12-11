# superbandpp

SuperBand 電子バッジ（BG02 / LJ733）を Android アプリなしで Linux / BlueZ から
制御するための C++ ライブラリ。FitPro WatchTheme3 方式の画像転送と本体情報取得を実装し、
JPEG 変換には [jpegli](https://github.com/toge/my-vcpkg-ports)（vcpkg ポート）を使用します。

## 機能

- BLE スキャン（ManufacturerData `0xAA01` / type=3 でバッジを特定、残量も広告から算出）
- 接続・切断（BlueZ D-Bus、sdbus-c++ 経由）
- 機器情報（Manufacturer / Firmware / Hardware / Battery、Device Information + Battery サービス）
- デバイス探索（find、点滅）
- 時刻同期
- dial 情報（画面サイズ、algorithm、shortPkg 等）
- 残容量照会
- 画像転送（RGB888 → jpegli で JPEG 4:4:4 に変換して WatchTheme3 dial31 で送信）

## ビルド

```bash
cmake -S . -B build \
  -DCMAKE_TOOLCHAIN_FILE=$HOME/vm/vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_TARGET_TRIPLET=x64-linux \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

依存は `vcpkg.json` + `vcpkg-configuration.json`（カスタムレジストリとして
[toge/my-vcpkg-ports](https://github.com/toge/my-vcpkg-ports) を参照）で入ります。

- jpegli ポートは libjpeg-turbo 互換の `libjpeg.so` を提供します（`find_package(JPEG)` で取得）。
- sdbus-cpp ポートは `SDBusCpp::sdbus-c++` ターゲットを提供します。

## 使い方

```cpp
#include "superband/badge.hpp"

auto badges = superband::Badge::scan();
if (!badges || badges->empty()) {
  return 1;
}

superband::Badge badge;
if (auto r = badge.connect((*badges)[0].address); !r) {
  return 1;
}

if (auto info = badge.dial_info(); info) {
  superband::RgbImage image;
  image.width = info->width;
  image.height = info->height;
  image.rgb888.resize(static_cast<std::size_t>(image.width) * image.height * 3);
  // ... RGB888 を埋める ...
  auto pushed = badge.push_image(image);
}
```

## 前提・注意

- Linux + BlueZ（bluetooth サービス）が必要です。
- バッジは1セントラルしか接続できないため、スマホ側 Bluetooth は切断しておきます。
- 充電中（ステータス4）・残量低下（ステータス3）はファームウェアが転送を拒否します。
- BG02 は最終 DATA チャンクが中途半端な長さだと ACK を返さないため、
  JPEG の APP0 直後に COM セグメントを挿入し blob 長をチャンク倍数に調整しています。

## 参考資料（逆解析）

- DynamicDevices/lcd-badge-ble: https://github.com/DynamicDevices/lcd-badge-ble
  （旧 FitPro dial31。BG02 では開始 ACK が得られない）
- T-REX-XP/superband-web-client-rnd: https://github.com/T-REX-XP/superband-web-client-rnd
  （WatchTheme3 方式と BG02 のプロファイル。本ライブラリはその転送手順の移植）

## ライセンス

MIT
