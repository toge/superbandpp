#include "superband/jpeg.hpp"

#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <type_traits>
#include <utility>

#include <jpeglib.h>

#include "jpeg_internal.hpp"

namespace superband {
namespace {

// libjpeg 形式のエラー処理: error_exit から longjmp して expected に変換する。
// setjmp/longjmp で安全に扱えるよう、非自明デストラクタを持たない型とする。
struct ErrorHandler {
  jpeg_error_mgr pub{};
  std::jmp_buf env{};
  char message[JMSG_LENGTH_MAX]{};
};

static_assert(std::is_trivially_destructible_v<ErrorHandler>);

void error_exit(j_common_ptr cinfo) {
  auto* const err = reinterpret_cast<ErrorHandler*>(cinfo->err);
  char buffer[JMSG_LENGTH_MAX]{};
  (*cinfo->err->format_message)(cinfo, buffer);
  std::snprintf(err->message, sizeof(err->message), "%s", buffer);
  std::longjmp(err->env, 1);
}

void trigger_injected_error(j_compress_ptr cinfo, char const* label) {
  cinfo->err->msg_code = 0;
  std::snprintf(cinfo->err->msg_parm.s, sizeof(cinfo->err->msg_parm.s), "%s", label);
  (*cinfo->err->error_exit)(reinterpret_cast<j_common_ptr>(cinfo));
}

// libjpeg の圧縮器状態と jpeg_mem_dest 出力バッファを一意所有する RAII ガード。
// setjmp を呼び出す関数より外側のフレームで構築することで、longjmp が非自明
// デストラクタをバイパスする未定義動作とリソースリークを防ぐ。
class EncoderResources {
 public:
  jpeg_compress_struct cinfo{};
  bool compress_active = false;
  unsigned char* out_buffer = nullptr;
  unsigned long out_size = 0;

  explicit EncoderResources(detail::JpegResourceEvents* events) noexcept : events_{events} {}

  EncoderResources(EncoderResources const&) = delete;
  auto operator=(EncoderResources const&) -> EncoderResources& = delete;
  EncoderResources(EncoderResources&&) = delete;
  auto operator=(EncoderResources&&) -> EncoderResources& = delete;

  void release() noexcept {
    // 圧縮器が保持している出力先ポインタの参照を避けるため、
    // 必ず jpeg_destroy_compress の後に out_buffer を解放する。
    if (std::exchange(compress_active, false)) {
      jpeg_destroy_compress(&cinfo);
      if (events_ != nullptr) {
        if (events_->destroy_count > 0) {
          events_->double_destroy = true;
        }
        ++events_->destroy_count;
        events_->destroy_order = events_->next_order++;
      }
    }
    if (auto* const buf = std::exchange(out_buffer, nullptr); buf != nullptr) {
      out_size = 0;
      std::free(buf);
      if (events_ != nullptr) {
        if (events_->free_count > 0) {
          events_->double_free = true;
        }
        ++events_->free_count;
        events_->free_order = events_->next_order++;
      }
    }
  }

  ~EncoderResources() {
    release();
  }

 private:
  detail::JpegResourceEvents* events_ = nullptr;
};

// setjmp を直接呼び出す専用関数。
// C++ [csetjmp.syn] に従い、この関数内には非自明デストラクタを持つ自動変数を置かない。
// また、後続のリソース解放に必要な状態はすべて呼び出し元の resources に保持し、
// setjmp 後に変更されたローカル変数を longjmp 後に参照しない。
#if defined(__GNUC__) || defined(__clang__)
[[gnu::noinline]]
#endif
auto run_compress(EncoderResources& resources, ErrorHandler& handler,
                  std::span<std::uint8_t const> rgb888, int width, int height, int quality,
                  detail::JpegFaultPoint fault_at) noexcept -> bool {
  if (setjmp(handler.env) != 0) {
    return false;
  }

  auto& cinfo = resources.cinfo;
  cinfo.err = &handler.pub;
  resources.compress_active = true;
  if (fault_at == detail::JpegFaultPoint::DuringCreate) {
    jpeg_CreateCompress(&cinfo, JPEG_LIB_VERSION, 0);
  } else {
    jpeg_create_compress(&cinfo);
  }
  if (fault_at == detail::JpegFaultPoint::AfterCreate) {
    trigger_injected_error(&cinfo, "injected error after create");
  }

  jpeg_mem_dest(&cinfo, &resources.out_buffer, &resources.out_size);
  if (fault_at == detail::JpegFaultPoint::AfterMemDest) {
    trigger_injected_error(&cinfo, "injected error after mem_dest");
  }

  cinfo.image_width = static_cast<JDIMENSION>(width);
  cinfo.image_height = static_cast<JDIMENSION>(height);
  cinfo.input_components = 3;
  cinfo.in_color_space = JCS_RGB;

  jpeg_set_defaults(&cinfo);
  // 4:4:4 (全コンポーネント 1x1) を強制する
  for (auto i = 0; i < cinfo.num_components; ++i) {
    cinfo.comp_info[i].h_samp_factor = 1;
    cinfo.comp_info[i].v_samp_factor = 1;
  }
  jpeg_set_quality(&cinfo, quality, TRUE);
  cinfo.optimize_coding = FALSE;
  // jpegli 互換層は JFIF APP0 を出さない既定。本体は JFIF 必須のため明示的に付ける。
  cinfo.write_JFIF_header = TRUE;
  cinfo.write_Adobe_marker = FALSE;

  jpeg_start_compress(&cinfo, TRUE);
  if (fault_at == detail::JpegFaultPoint::AfterStartCompress) {
    trigger_injected_error(&cinfo, "injected error after start_compress");
  }

  while (cinfo.next_scanline < cinfo.image_height) {
    if (fault_at == detail::JpegFaultPoint::DuringScanlines && cinfo.next_scanline > 0) {
      trigger_injected_error(&cinfo, "injected error during scanlines");
    }
    auto const* const row = rgb888.data() + static_cast<std::size_t>(cinfo.next_scanline) *
                                                static_cast<std::size_t>(width) * 3;
    auto scanline = const_cast<JSAMPROW>(row);
    jpeg_write_scanlines(&cinfo, &scanline, 1);
  }

  if (fault_at == detail::JpegFaultPoint::BeforeFinishCompress) {
    trigger_injected_error(&cinfo, "injected error before finish_compress");
  }
  jpeg_finish_compress(&cinfo);
  return true;
}

}  // namespace

namespace detail {

auto encode_jpeg444_with_options(std::span<std::uint8_t const> rgb888, int width, int height,
                                 int quality, JpegEncodeTestOptions const& options)
    -> std::expected<std::vector<std::uint8_t>, std::string> {
  if (width <= 0 || height <= 0 || width % 8 != 0 || height % 8 != 0) {
    return std::unexpected{std::string{"dimensions must be positive multiples of 8"}};
  }
  auto const expected_size =
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3;
  if (rgb888.size() != expected_size) {
    return std::unexpected{std::string{"rgb888 size does not match dimensions"}};
  }
  if (quality < 1 || quality > 100) {
    return std::unexpected{std::string{"quality out of range"}};
  }

  auto handler = ErrorHandler{};
  handler.pub = *jpeg_std_error(&handler.pub);
  handler.pub.error_exit = &error_exit;

  auto resources = EncoderResources{options.events};
  if (!run_compress(resources, handler, rgb888, width, height, quality, options.fault_at)) {
    return std::unexpected{std::string{handler.message}};
  }

  if (resources.out_buffer == nullptr) {
    return std::unexpected{std::string{"jpeg encoder produced no output buffer"}};
  }

  auto result =
      std::vector<std::uint8_t>(resources.out_buffer, resources.out_buffer + resources.out_size);
  resources.release();
  return result;
}

}  // namespace detail

// エンコーダ実体は vcpkg port (toge/my-vcpkg-ports) の jpegli が提供する
// libjpeg-turbo 互換ライブラリ (libjpeg.so)。jpegli の内部エンジンで符号化される。
// 互換 API の既定は sequential (progressive_level=0) かつ YCbCr のため、
// jpeg_simple_progression() を呼ばないことで baseline を維持する。
auto encode_jpeg444(std::span<std::uint8_t const> rgb888, int width, int height, int quality)
    -> std::expected<std::vector<std::uint8_t>, std::string> {
  return detail::encode_jpeg444_with_options(rgb888, width, height, quality, {});
}

}  // namespace superband
