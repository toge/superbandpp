#include <cstdint>
#include <iostream>
#include <vector>

#include "superband/badge.hpp"
#include "superband/jpeg.hpp"

#if !defined(__cpp_lib_expected) || __cpp_lib_expected < 202202L
#error "C++23 std::expected support was not propagated from superband::superbandpp"
#endif

auto main() -> int {
  auto const image = superband::RgbImage{
    .width = 8,
    .height = 8,
    .rgb888 = std::vector<std::uint8_t>(8 * 8 * 3, 0x80u),
  };
  auto const encoded = superband::encode_jpeg444(image.rgb888, image.width, image.height);
  if (!encoded) {
    std::cerr << "encode_jpeg444 failed: " << encoded.error() << '\n';
    return 1;
  }

  auto const& jpeg = *encoded;
  if (jpeg.size() < 4 || jpeg[0] != 0xFFu || jpeg[1] != 0xD8u ||
      jpeg[jpeg.size() - 2] != 0xFFu || jpeg[jpeg.size() - 1] != 0xD9u) {
    std::cerr << "encode_jpeg444 returned invalid JPEG markers\n";
    return 1;
  }

  return 0;
}
