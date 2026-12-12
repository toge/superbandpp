#include <cstdint>
#include <iostream>
#include <vector>

#include "superband/badge.hpp"
#include "superband/jpeg.hpp"

auto main() -> int {
  auto const rgb = std::vector<std::uint8_t>(8 * 8 * 3, 0x80u);
  auto const encoded = superband::encode_jpeg444(rgb, 8, 8);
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

  auto badge = superband::Badge{};
  auto const find_result = badge.find_device();
  if (find_result || find_result.error() != "not connected") {
    std::cerr << "unexpected Badge::find_device result\n";
    return 1;
  }

  return 0;
}
