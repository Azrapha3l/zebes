// PNG reading and writing for texture packs and texture dumps (libpng simplified API).

#include "mpt/texpack/texture_pack.hpp"

#include <png.h>

#include <cstdio>
#include <cstring>

namespace mpt::texpack {

namespace {

std::FILE* open_file(const std::filesystem::path& path, const wchar_t* wmode, const char* mode) {
#ifdef _WIN32
  (void)mode;
  return _wfopen(path.c_str(), wmode);
#else
  (void)wmode;
  return std::fopen(path.c_str(), mode);
#endif
}

} // namespace

bool load_png_rgba(const std::filesystem::path& path, std::uint32_t& width, std::uint32_t& height,
                   std::vector<std::uint8_t>& rgba) {
  std::FILE* f = open_file(path, L"rb", "rb");
  if (f == nullptr) {
    return false;
  }
  png_image image;
  std::memset(&image, 0, sizeof(image));
  image.version = PNG_IMAGE_VERSION;
  bool ok = png_image_begin_read_from_stdio(&image, f) != 0;
  if (ok) {
    image.format = PNG_FORMAT_RGBA;
    width = image.width;
    height = image.height;
    ok = width != 0u && height != 0u && width <= 16384u && height <= 16384u;
    if (ok) {
      rgba.resize(PNG_IMAGE_SIZE(image));
      ok = png_image_finish_read(&image, nullptr, rgba.data(), 0, nullptr) != 0;
    }
  }
  png_image_free(&image);
  std::fclose(f);
  return ok;
}

bool write_png_rgba(const std::filesystem::path& path, std::uint32_t width, std::uint32_t height,
                    const std::uint8_t* rgba) {
  std::FILE* f = open_file(path, L"wb", "wb");
  if (f == nullptr) {
    return false;
  }
  png_image image;
  std::memset(&image, 0, sizeof(image));
  image.version = PNG_IMAGE_VERSION;
  image.width = width;
  image.height = height;
  image.format = PNG_FORMAT_RGBA;
  const bool ok = png_image_write_to_stdio(&image, f, 0, rgba, 0, nullptr) != 0;
  png_image_free(&image);
  std::fclose(f);
  return ok;
}

} // namespace mpt::texpack
