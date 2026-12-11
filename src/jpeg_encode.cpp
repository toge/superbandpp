#include "superband/jpeg.hpp"

#include <csetjmp>
#include <cstdio>
#include <cstdlib>

#include <jpeglib.h>

namespace superband {
namespace {

// libjpeg 形式のエラー処理: error_exit から longjmp して expected に変換する。
struct ErrorHandler {
  jpeg_error_mgr pub{};
  std::jmp_buf env{};
  char message[JMSG_LENGTH_MAX]{};
};

void error_exit(j_common_ptr cinfo) {
  auto* err = reinterpret_cast<ErrorHandler*>(cinfo->err);
  char buffer[JMSG_LENGTH_MAX];
  (*cinfo->err->format_message)(cinfo, buffer);
  std::snprintf(err->message, sizeof(err->message), "%s", buffer);
  std::longjmp(err->env, 1);
}

struct CompressGuard {
  jpeg_compress_struct cinfo{};
  bool created = false;
  ~CompressGuard() {
    if (created) {
      jpeg_destroy_compress(&cinfo);
    }
  }
};

}  // namespace

// エンコーダ実体は vcpkg port (toge/my-vcpkg-ports) の jpegli が提供する
// libjpeg-turbo 互換ライブラリ (libjpeg.so)。jpegli の内部エンジンで符号化される。
// 互換 API の既定は sequential (progressive_level=0) かつ YCbCr のため、
// jpeg_simple_progression() を呼ばないことで baseline を維持する。
auto encode_jpeg444(std::span<const std::uint8_t> rgb888, int width, int height, int quality)
    -> std::expected<std::vector<std::uint8_t>, std::string> {
  if (width <= 0 || height <= 0 || width % 8 != 0 || height % 8 != 0) {
    return std::unexpected{std::string{"dimensions must be positive multiples of 8"}};
  }
  const auto expected_size = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3;
  if (rgb888.size() != expected_size) {
    return std::unexpected{std::string{"rgb888 size does not match dimensions"}};
  }
  if (quality < 1 || quality > 100) {
    return std::unexpected{std::string{"quality out of range"}};
  }

  ErrorHandler handler{};
  handler.pub = *jpeg_std_error(&handler.pub);
  handler.pub.error_exit = &error_exit;
  if (setjmp(handler.env) != 0) {
    return std::unexpected{std::string{handler.message}};
  }

  CompressGuard guard;
  auto& cinfo = guard.cinfo;
  cinfo.err = &handler.pub;
  jpeg_create_compress(&cinfo);
  guard.created = true;

  unsigned char* out_buffer = nullptr;
  unsigned long out_size = 0;
  jpeg_mem_dest(&cinfo, &out_buffer, &out_size);

  cinfo.image_width = static_cast<JDIMENSION>(width);
  cinfo.image_height = static_cast<JDIMENSION>(height);
  cinfo.input_components = 3;
  cinfo.in_color_space = JCS_RGB;

  jpeg_set_defaults(&cinfo);
  // 4:4:4 (全コンポーネント 1x1) を強制する
  for (int i = 0; i < cinfo.num_components; ++i) {
    cinfo.comp_info[i].h_samp_factor = 1;
    cinfo.comp_info[i].v_samp_factor = 1;
  }
  jpeg_set_quality(&cinfo, quality, TRUE);
  cinfo.optimize_coding = FALSE;
  // jpegli 互換層は JFIF APP0 を出さない既定。本体は JFIF 必須のため明示的に付ける。
  cinfo.write_JFIF_header = TRUE;
  cinfo.write_Adobe_marker = FALSE;

  jpeg_start_compress(&cinfo, TRUE);
  while (cinfo.next_scanline < cinfo.image_height) {
    const auto row = rgb888.data() + static_cast<std::size_t>(cinfo.next_scanline) *
                                         static_cast<std::size_t>(width) * 3;
    JSAMPROW scanline = const_cast<std::uint8_t*>(row);
    jpeg_write_scanlines(&cinfo, &scanline, 1);
  }
  jpeg_finish_compress(&cinfo);

  std::vector<std::uint8_t> result(out_buffer, out_buffer + out_size);
  jpeg_destroy_compress(&cinfo);
  guard.created = false;
  std::free(out_buffer);
  return result;
}

}  // namespace superband
