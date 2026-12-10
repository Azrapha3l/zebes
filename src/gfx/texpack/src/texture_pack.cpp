// HD texture packs. Texture naming and the palette range hash follow Dolphin
// Source/Core/VideoCommon/TextureInfo.cpp (TextureInfo::CalculateTextureName) and the pack scan
// and wildcard lookup follow HiresTextures.cpp (GPL-2.0-or-later, https://github.com/dolphin-emu/dolphin).

#include "mpt/texpack/texture_pack.hpp"

#include "mpt/diagnostics/log.hpp"

#define XXH_INLINE_ALL
#include <xxhash.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <format>

namespace mpt::texpack {

namespace {

struct Block {
  std::uint32_t w, h, bits;
};

bool block_of(std::uint32_t format, Block& b) {
  switch (format) {
  case 0u: b = {8u, 8u, 4u}; return true;   // I4
  case 1u: b = {8u, 4u, 8u}; return true;   // I8
  case 2u: b = {8u, 4u, 8u}; return true;   // IA4
  case 3u: b = {4u, 4u, 16u}; return true;  // IA8
  case 4u: b = {4u, 4u, 16u}; return true;  // RGB565
  case 5u: b = {4u, 4u, 16u}; return true;  // RGB5A3
  case 6u: b = {4u, 4u, 32u}; return true;  // RGBA8
  case 8u: b = {8u, 8u, 4u}; return true;   // C4
  case 9u: b = {8u, 4u, 8u}; return true;   // C8
  case 10u: b = {4u, 4u, 16u}; return true; // C14X2
  case 14u: b = {8u, 8u, 4u}; return true;  // CMPR
  default: return false;
  }
}

std::string hex16(std::uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
  return buf;
}

} // namespace

bool compute_texture_name(std::uint32_t format, std::uint32_t width, std::uint32_t height, bool mipmaps,
                          const std::uint8_t* data, std::size_t data_size, const std::uint8_t* tmem_palette,
                          std::size_t palette_bytes, TextureName& out) {
  Block b{};
  if (!block_of(format, b) || data == nullptr || width == 0u || height == 0u) {
    return false;
  }
  const std::size_t ew = (width + b.w - 1u) / b.w * b.w;
  const std::size_t eh = (height + b.h - 1u) / b.h * b.h;
  const std::size_t tex_size = ew * eh * b.bits / 8u;
  std::size_t tlut_size = format == 8u ? 16u * 2u : (format == 9u ? 256u * 2u : (format == 10u ? 16384u * 2u : 0u));
  if (data_size < tex_size || (tlut_size != 0u && (tmem_palette == nullptr || palette_bytes < tlut_size))) {
    return false;
  }
  // Palette formats hash only the palette range the texels use.
  std::uint32_t lo = 0xFFFFu;
  std::uint32_t hi = 0u;
  if (tlut_size == 16u * 2u) {
    for (std::size_t i = 0; i < tex_size; ++i) {
      const std::uint32_t l = data[i] & 0xFu;
      const std::uint32_t h = data[i] >> 4;
      lo = std::min({lo, l, h});
      hi = std::max({hi, l, h});
    }
  } else if (tlut_size == 256u * 2u) {
    for (std::size_t i = 0; i < tex_size; ++i) {
      lo = std::min<std::uint32_t>(lo, data[i]);
      hi = std::max<std::uint32_t>(hi, data[i]);
    }
  } else if (tlut_size == 16384u * 2u) {
    for (std::size_t i = 0; i < tex_size; i += 2u) {
      // Dolphin byte-swaps the single byte data[i] (Common::swap16 of a u8), so this is
      // (data[i] << 8) & 0x3FFF; kept as is so names match existing packs.
      const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 8) & 0x3FFFu;
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
  }
  const std::uint8_t* tlut = tmem_palette;
  if (tlut_size != 0u) {
    tlut_size = 2u * (hi + 1u - lo);
    tlut += 2u * lo;
  }
  const std::uint64_t tex_hash = XXH64(data, tex_size, 0);
  const std::uint64_t tlut_hash = tlut_size != 0u ? XXH64(tlut, tlut_size, 0) : 0u;
  out.base = "tex1_" + std::to_string(width) + "x" + std::to_string(height) + (mipmaps ? "_m" : "");
  out.texture = hex16(tex_hash);
  out.tlut = tlut_size != 0u ? "_" + hex16(tlut_hash) : std::string();
  out.format = std::to_string(format);
  return true;
}

void build_mip_chain(ReplacementImage& img, std::uint32_t levels) {
  std::size_t src = 0;
  std::uint32_t w = img.width;
  std::uint32_t h = img.height;
  img.levels = 1u;
  while (img.levels < levels && (w > 1u || h > 1u)) {
    const std::uint32_t nw = std::max(w >> 1, 1u);
    const std::uint32_t nh = std::max(h >> 1, 1u);
    const std::size_t dst = img.rgba.size();
    img.rgba.resize(dst + static_cast<std::size_t>(nw) * nh * 4u);
    for (std::uint32_t y = 0; y < nh; ++y) {
      for (std::uint32_t x = 0; x < nw; ++x) {
        for (std::uint32_t c = 0; c < 4u; ++c) {
          std::uint32_t sum = 0;
          for (std::uint32_t dy = 0; dy < 2u; ++dy) {
            for (std::uint32_t dx = 0; dx < 2u; ++dx) {
              const std::uint32_t sx = std::min(x * 2u + dx, w - 1u);
              const std::uint32_t sy = std::min(y * 2u + dy, h - 1u);
              sum += img.rgba[src + (static_cast<std::size_t>(sy) * w + sx) * 4u + c];
            }
          }
          img.rgba[dst + (static_cast<std::size_t>(y) * nw + x) * 4u + c] = static_cast<std::uint8_t>((sum + 2u) / 4u);
        }
      }
    }
    src = dst;
    w = nw;
    h = nh;
    ++img.levels;
  }
}

TexturePackManager::~TexturePackManager() {
  {
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_stop = true;
  }
  m_cv.notify_all();
  if (m_thread.joinable()) {
    m_thread.join();
  }
}

std::size_t TexturePackManager::scan(const std::filesystem::path& root) {
  std::error_code ec;
  if (!std::filesystem::is_directory(root, ec)) {
    return 0;
  }
  std::size_t found = 0;
  std::size_t skipped_dds = 0;
  std::size_t duplicates = 0;
  for (auto it = std::filesystem::recursive_directory_iterator(
           root, std::filesystem::directory_options::skip_permission_denied, ec);
       !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file(ec)) {
      continue;
    }
    std::string ext = it->path().extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    std::string name = it->path().stem().string();
    if (name.rfind("tex1_", 0) != 0) {
      continue;
    }
    if (ext == ".dds" && !m_bc) {
      ++skipped_dds;
      continue;
    }
    if (ext != ".png" && ext != ".dds") {
      continue;
    }
    if (const std::size_t arb = name.rfind("_arb"); arb != std::string::npos) {
      name.erase(arb, 4);
    }
    File f;
    f.path = it->path();
    f.id = XXH64(name.data(), name.size(), 0x4D5054u);
    if (m_files.try_emplace(std::move(name), std::move(f)).second) {
      ++found;
    } else {
      ++duplicates;
    }
  }
  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "Texture packs: {} textures in '{}'{}{}", found, root.string(),
               duplicates != 0u ? std::format(", {} duplicate names ignored", duplicates) : std::string(),
               skipped_dds != 0u ? std::format(", {} DDS files skipped (the GPU lacks BC textures)", skipped_dds)
                                 : std::string());
  if (!m_files.empty() && !m_thread.joinable()) {
    m_thread = std::thread([this] { worker(); });
  }
  return found;
}

std::string TexturePackManager::find(const TextureName& name) const {
  for (const std::string& key : {name.full(), name.wildcard_tlut(), name.wildcard_texture()}) {
    if (m_files.count(key) != 0u) {
      return key;
    }
  }
  return {};
}

std::shared_ptr<const ReplacementImage> TexturePackManager::get(const std::string& key, std::uint32_t levels) {
  const std::lock_guard<std::mutex> lock(m_mutex);
  Entry& e = m_entries[key];
  e.last_use = ++m_use_counter;
  if (e.image) {
    return e.image;
  }
  if (!e.queued && !e.failed) {
    e.queued = true;
    m_queue.emplace_back(key, levels);
    m_cv.notify_one();
  }
  return nullptr;
}

void TexturePackManager::trim_locked() {
  while (m_bytes > m_budget) {
    auto victim = m_entries.end();
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
      if (it->second.image && (victim == m_entries.end() || it->second.last_use < victim->second.last_use)) {
        victim = it;
      }
    }
    if (victim == m_entries.end()) {
      return;
    }
    m_bytes -= victim->second.image->rgba.size();
    victim->second.image.reset();
    victim->second.queued = false;
  }
}

void TexturePackManager::worker() {
  for (;;) {
    std::pair<std::string, std::uint32_t> job;
    {
      std::unique_lock<std::mutex> lock(m_mutex);
      m_cv.wait(lock, [&] { return m_stop || !m_queue.empty(); });
      if (m_stop) {
        return;
      }
      job = std::move(m_queue.front());
      m_queue.pop_front();
    }
    const auto fit = m_files.find(job.first);
    auto img = std::make_shared<ReplacementImage>();
    bool ok = false;
    if (fit != m_files.end()) {
      std::string ext = fit->second.path.extension().string();
      std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
      if (ext == ".dds") {
        // DDS files carry their own mip levels (BCn blocks are uploaded as they are).
        ok = load_dds(fit->second.path, *img);
      } else {
        ok = load_png_rgba(fit->second.path, img->width, img->height, img->rgba);
        // Dolphin also accepts <name>_mip1.png ... for hand-made levels; the levels are built
        // here from the base image instead, which needs no extra files.
        if (ok) {
          build_mip_chain(*img, std::max(job.second, 1u));
        }
      }
    }
    if (ok) {
      img->id = fit->second.id;
    }
    const std::lock_guard<std::mutex> lock(m_mutex);
    Entry& e = m_entries[job.first];
    if (ok) {
      m_bytes += img->rgba.size();
      e.image = std::move(img);
      ++m_loaded;
      trim_locked();
    } else {
      e.failed = true;
      ++m_failed;
      MPT_LOG_WARN(mpt::diag::LogCategory::Vulkan, "Texture pack: could not load '{}'",
                   fit != m_files.end() ? fit->second.path.string() : job.first);
    }
  }
}

} // namespace mpt::texpack
