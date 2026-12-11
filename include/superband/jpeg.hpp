#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace superband {

// RGB888 (packed, row-major) を baseline JFIF JPEG 4:4:4 に変換する。
// エンコーダには vcpkg port (toge/my-vcpkg-ports) の jpegli を使う。
// BG02 (algorithm=4) が要求する形式: SOF0 baseline / JFIF / 4:4:4 / 寸法は8の倍数。
auto encode_jpeg444(std::span<const std::uint8_t> rgb888, int width, int height,
                    int quality = 88) -> std::expected<std::vector<std::uint8_t>, std::string>;

}  // namespace superband
