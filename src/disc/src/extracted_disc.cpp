#include "mpt/disc/extracted_disc.hpp"
#include "mpt/disc/wii_fst.hpp"
#include "mpt/memory/endian.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <system_error>

namespace mpt::disc {
namespace {

constexpr const char* kMarker = "extracted.ok";

bool read_whole(const std::filesystem::path& p, std::vector<std::uint8_t>& out) {
  std::ifstream in(p, std::ios::binary);
  if (!in) {
    return false;
  }
  in.seekg(0, std::ios::end);
  const auto size = static_cast<std::size_t>(in.tellg());
  in.seekg(0, std::ios::beg);
  out.resize(size);
  return size == 0 || static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()),
                                                 static_cast<std::streamsize>(size)));
}

void set_error(std::string* e, std::string msg) {
  if (e) {
    *e = std::move(msg);
  }
}

} // namespace

std::filesystem::path extracted_file_path(const std::filesystem::path& root, std::string_view full_path) {
  std::filesystem::path out = root / "files";
  std::size_t pos = 0;
  while (pos < full_path.size()) {
    std::size_t next = full_path.find('/', pos);
    if (next == std::string_view::npos) {
      next = full_path.size();
    }
    const std::string_view part = full_path.substr(pos, next - pos);
    if (!part.empty()) {
      if (part == "." || part == ".." || part.find_first_of("\\:") != std::string_view::npos) {
        return {};
      }
      out /= std::filesystem::path(std::string(part));
    }
    pos = next + 1;
  }
  return out;
}

bool ExtractedDisc::is_extracted(const std::filesystem::path& root) {
  std::error_code ec;
  return std::filesystem::is_regular_file(root / kMarker, ec) &&
         std::filesystem::is_regular_file(root / "sys" / "boot.bin", ec) &&
         std::filesystem::is_regular_file(root / "sys" / "fst.bin", ec);
}

bool ExtractedDisc::open(const std::filesystem::path& root, std::string* error_out) {
  m_root = root;
  m_regions.clear();
  m_end = 0;
  m_file.close();
  m_open_region = static_cast<std::size_t>(-1);

  std::vector<std::uint8_t> boot;
  if (!read_whole(root / "sys" / "boot.bin", boot) || boot.size() < 0x440u) {
    set_error(error_out, "Missing or short sys/boot.bin in " + root.string());
    return false;
  }
  m_header.assign(boot.begin(), boot.begin() + 0x80);
  const std::uint64_t dol_off = static_cast<std::uint64_t>(mpt::mem::read_be32(boot.data() + 0x420)) << 2;
  const std::uint64_t fst_off = static_cast<std::uint64_t>(mpt::mem::read_be32(boot.data() + 0x424)) << 2;

  std::vector<std::uint8_t> fst_bytes;
  if (!read_whole(root / "sys" / "fst.bin", fst_bytes)) {
    set_error(error_out, "Missing sys/fst.bin in " + root.string());
    return false;
  }
  WiiFst fst;
  if (!fst.parse(fst_bytes, dol_off, error_out)) {
    return false;
  }

  std::error_code ec;
  auto add = [&](std::uint64_t off, const std::filesystem::path& p) {
    const auto size = std::filesystem::file_size(p, ec);
    if (!ec && size > 0u) {
      m_regions.push_back({off, size, p});
    }
  };
  add(kBootOffset, root / "sys" / "boot.bin");
  add(kBi2Offset, root / "sys" / "bi2.bin");
  add(kApploaderOffset, root / "sys" / "apploader.img");
  add(dol_off, root / "sys" / "main.dol");
  add(fst_off, root / "sys" / "fst.bin");
  for (const auto& e : fst.entries()) {
    if (e.is_dir || e.size == 0u) {
      continue;
    }
    const auto p = extracted_file_path(root, e.full_path);
    if (p.empty()) {
      continue;
    }
    const auto size = std::filesystem::file_size(p, ec);
    if (ec || size != e.size) {
      set_error(error_out, "Extracted file missing or wrong size: " + p.string());
      return false;
    }
    m_regions.push_back({e.partition_offset, size, p});
  }
  std::sort(m_regions.begin(), m_regions.end(),
            [](const Region& a, const Region& b) { return a.offset < b.offset; });
  // Drop overlaps (a file listed twice, or the DOL also present as an FST file): keep the first.
  std::vector<Region> merged;
  for (auto& r : m_regions) {
    if (!merged.empty() && r.offset < merged.back().offset + merged.back().size) {
      continue;
    }
    merged.push_back(std::move(r));
  }
  m_regions = std::move(merged);
  for (const auto& r : m_regions) {
    m_end = std::max(m_end, r.offset + r.size);
  }
  return true;
}

bool ExtractedDisc::read(std::uint64_t offset, std::uint8_t* dst, std::uint32_t size) {
  std::lock_guard<std::mutex> lock(m_mutex);
  if (offset >= m_end) {
    return false;
  }
  std::memset(dst, 0, size);
  const std::uint64_t end = offset + size;
  // First region whose end lies past `offset`.
  auto it = std::upper_bound(m_regions.begin(), m_regions.end(), offset,
                             [](std::uint64_t o, const Region& r) { return o < r.offset; });
  if (it != m_regions.begin()) {
    --it;
  }
  for (; it != m_regions.end() && it->offset < end; ++it) {
    const std::uint64_t r_end = it->offset + it->size;
    if (r_end <= offset) {
      continue;
    }
    const std::uint64_t from = std::max(offset, it->offset);
    const std::uint64_t to = std::min(end, r_end);
    const auto idx = static_cast<std::size_t>(it - m_regions.begin());
    if (m_open_region != idx) {
      m_file.close();
      m_file.clear();
      m_file.open(it->path, std::ios::binary);
      if (!m_file) {
        m_open_region = static_cast<std::size_t>(-1);
        return false;
      }
      m_open_region = idx;
    }
    m_file.clear();
    m_file.seekg(static_cast<std::streamoff>(from - it->offset));
    if (!m_file.read(reinterpret_cast<char*>(dst + (from - offset)), static_cast<std::streamsize>(to - from))) {
      m_open_region = static_cast<std::size_t>(-1);
      m_file.close();
      return false;
    }
  }
  return true;
}

bool extract_disc_partition(RvzReader& rvz, std::size_t part, const std::filesystem::path& root,
                            const std::function<void(const ExtractProgress&)>& progress, std::string* error_out) {
  std::error_code ec;
  std::filesystem::remove(root / kMarker, ec);
  std::array<std::uint8_t, 0x440> boot{};
  if (!rvz.read_partition_data(part, 0, boot.data(), boot.size(), error_out)) {
    return false;
  }
  const std::uint64_t dol_off = static_cast<std::uint64_t>(mpt::mem::read_be32(boot.data() + 0x420)) << 2;
  const std::uint64_t fst_off = static_cast<std::uint64_t>(mpt::mem::read_be32(boot.data() + 0x424)) << 2;
  const std::uint64_t fst_size = static_cast<std::uint64_t>(mpt::mem::read_be32(boot.data() + 0x428)) << 2;

  std::array<std::uint8_t, 0x20> app_hdr{};
  if (!rvz.read_partition_data(part, ExtractedDisc::kApploaderOffset, app_hdr.data(), app_hdr.size(), error_out)) {
    return false;
  }
  const std::uint64_t app_size =
      0x20u + static_cast<std::uint64_t>(mpt::mem::read_be32(app_hdr.data() + 0x14)) +
      mpt::mem::read_be32(app_hdr.data() + 0x18);

  // The DOL size: the end of its furthest text/data section (header: 7 text + 11 data sections).
  std::array<std::uint8_t, 0x100> dol_hdr{};
  if (!rvz.read_partition_data(part, dol_off, dol_hdr.data(), dol_hdr.size(), error_out)) {
    return false;
  }
  std::uint64_t dol_size = 0x100u;
  for (int i = 0; i < 18; ++i) {
    const std::uint64_t off = mpt::mem::read_be32(dol_hdr.data() + i * 4);
    const std::uint64_t sz = mpt::mem::read_be32(dol_hdr.data() + 0x90 + i * 4);
    if (sz != 0u) {
      dol_size = std::max(dol_size, off + sz);
    }
  }

  WiiFst fst;
  if (!fst.load_from_rvz(rvz, part, error_out)) {
    return false;
  }

  struct Item {
    std::uint64_t offset;
    std::uint64_t size;
    std::filesystem::path path;
  };
  std::vector<Item> items = {
      {0x0u, 0x440u, root / "sys" / "boot.bin"},
      {ExtractedDisc::kBi2Offset, 0x2000u, root / "sys" / "bi2.bin"},
      {ExtractedDisc::kApploaderOffset, app_size, root / "sys" / "apploader.img"},
      {dol_off, dol_size, root / "sys" / "main.dol"},
      {fst_off, fst_size, root / "sys" / "fst.bin"},
  };
  for (const auto& e : fst.entries()) {
    if (e.is_dir) {
      continue;
    }
    const auto p = extracted_file_path(root, e.full_path);
    if (p.empty()) {
      set_error(error_out, "Unsafe FST path: " + e.full_path);
      return false;
    }
    items.push_back({e.partition_offset, e.size, p});
  }

  ExtractProgress prog{};
  prog.files_total = items.size();
  for (const auto& it : items) {
    prog.bytes_total += it.size;
  }
  std::vector<std::uint8_t> buf(4u << 20);
  for (const auto& it : items) {
    prog.current = it.path.lexically_relative(root).generic_string();
    std::filesystem::create_directories(it.path.parent_path(), ec);
    const auto existing = std::filesystem::file_size(it.path, ec);
    if (!ec && existing == it.size) {
      prog.bytes_done += it.size;
      ++prog.files_done;
      if (progress) progress(prog);
      continue;
    }
    auto tmp = it.path;
    tmp += ".part";
    {
      std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
      if (!out) {
        set_error(error_out, "Cannot write " + tmp.string());
        return false;
      }
      std::uint64_t done = 0;
      while (done < it.size) {
        const auto n = static_cast<std::uint32_t>(std::min<std::uint64_t>(buf.size(), it.size - done));
        if (!rvz.read_partition_data(part, it.offset + done, buf.data(), n, error_out)) {
          return false;
        }
        out.write(reinterpret_cast<const char*>(buf.data()), n);
        if (!out) {
          set_error(error_out, "Write failed: " + tmp.string());
          return false;
        }
        done += n;
        prog.bytes_done += n;
        if (progress && (done == it.size || (done & ((64u << 20) - 1u)) == 0u)) {
          progress(prog);
        }
      }
    }
    std::filesystem::rename(tmp, it.path, ec);
    if (ec) {
      set_error(error_out, "Rename failed: " + it.path.string() + ": " + ec.message());
      return false;
    }
    ++prog.files_done;
    if (progress) progress(prog);
  }
  std::ofstream(root / kMarker, std::ios::trunc) << prog.files_total << " files\n";
  return true;
}

} // namespace mpt::disc
