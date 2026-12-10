#include "texture_packs.hpp"

#include "mpt/platform/platform.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>

namespace mpt::launcher {

namespace fs = std::filesystem;

const std::vector<PackInfo>& known_packs() {
  // MediaFire folder https://www.mediafire.com/folder/ish8h9jl5klel/Prime (uploaded 2024-02-23).
  // The MP1 pack also covers the Trilogy's MP1 textures (per its author).
  static const std::vector<PackInfo> packs = {
      {"MP1", "Metroid Prime HD (Venomalia, CC0)", "Venomalia MP1 HD",
       {{"Metroid Prime 1 HD.zip", 2214438324ull,
         "https://www.mediafire.com/file/74594409sgsxh2a/Metroid_Prime_1_HD.zip/file"}}},
      {"MP2", "Metroid Prime 2: Echoes HD (Venomalia, CC0)", "Venomalia MP2 HD",
       {{"Metroid Prime 2 HD.7z", 1177894022ull,
         "https://www.mediafire.com/file/3craaubk8on8kn3/Metroid_Prime_2_HD.7z/file"}}},
      {"MP3", "Metroid Prime 3: Corruption HD (Venomalia, CC0)", "Venomalia MP3 HD",
       {{"Metroid Prime 3 HD.7z.001", 4290772992ull,
         "https://www.mediafire.com/file/k6vyenwa1kaspfl/Metroid_Prime_3_HD.7z.001/file"},
        {"Metroid Prime 3 HD.7z.002", 1012317658ull,
         "https://www.mediafire.com/file/eomf637nbat54w2/Metroid_Prime_3_HD.7z.002/file"}}},
  };
  return packs;
}

namespace {

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

bool is_texture_file(const fs::path& p) {
  const std::string ext = lower(p.extension().string());
  return (ext == ".png" || ext == ".dds") && lower(p.filename().string()).starts_with("tex1_");
}

fs::path find_7zip() {
  std::vector<fs::path> candidates;
  for (const char* var : {"ProgramW6432", "ProgramFiles", "ProgramFiles(x86)"}) {
    if (const char* v = std::getenv(var); v && *v) {
      candidates.push_back(fs::path(v) / "7-Zip" / "7z.exe");
    }
  }
  std::error_code ec;
  for (const auto& c : candidates) {
    if (fs::is_regular_file(c, ec)) {
      return c;
    }
  }
  return {};
}

bool join_parts(const std::vector<fs::path>& parts, const fs::path& out,
                const std::function<void(std::string_view)>& log) {
  std::ofstream o(out, std::ios::binary | std::ios::trunc);
  if (!o) {
    log("Could not create " + out.string());
    return false;
  }
  std::vector<char> buf(8u << 20);
  for (const auto& p : parts) {
    std::ifstream in(p, std::ios::binary);
    if (!in) {
      log("Could not read " + p.string());
      return false;
    }
    while (in) {
      in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
      o.write(buf.data(), in.gcount());
    }
  }
  return static_cast<bool>(o);
}

bool extract(const fs::path& archive, const fs::path& dest, const std::function<void(std::string_view)>& log) {
  std::vector<std::string> args;
  if (const fs::path sz = find_7zip(); !sz.empty()) {
    args = {sz.string(), "x", "-y", "-bso0", "-bsp0", "-o" + dest.string(), archive.string()};
  } else {
    // Windows 10+ ships bsdtar, which reads .zip and (Windows 11) .7z.
    args = {"tar.exe", "-xf", archive.string(), "-C", dest.string()};
  }
  log("Extracting " + archive.filename().string() + " ...");
  const auto r = mpt::platform::run_process(args, {}, {}, [&](std::string_view l) { log(l); });
  if (!r.launched) {
    log("Could not start " + args[0] + " (install 7-Zip to extract .7z archives)");
    return false;
  }
  if (r.exit_code != 0) {
    log(args[0] + " failed with exit code " + std::to_string(r.exit_code));
    return false;
  }
  return true;
}

} // namespace

bool pack_installed(const fs::path& data_dir, const PackInfo& pack) {
  std::error_code ec;
  const fs::path dir = data_dir / "texture-pack" / pack.folder;
  if (!fs::is_directory(dir, ec)) {
    return false;
  }
  for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->is_regular_file(ec) && is_texture_file(it->path())) {
      return true;
    }
  }
  return false;
}

std::vector<fs::path> find_pack_archives(const PackInfo& pack, const std::vector<fs::path>& folders) {
  std::vector<fs::path> found;
  std::error_code ec;
  for (const PackPart& part : pack.parts) {
    fs::path hit;
    for (const auto& f : folders) {
      const fs::path p = f / part.filename;
      if (fs::is_regular_file(p, ec) && fs::file_size(p, ec) == part.size) {
        hit = p;
        break;
      }
    }
    if (hit.empty()) {
      return {};
    }
    found.push_back(hit);
  }
  return found;
}

bool install_pack(const fs::path& data_dir, const PackInfo& pack, const std::vector<fs::path>& archives,
                  const std::function<void(std::string_view)>& log) {
  if (archives.empty()) {
    return false;
  }
  std::error_code ec;
  const fs::path root = data_dir / "texture-pack";
  const fs::path dest = root / pack.folder;
  const fs::path tmp = root / (std::string(pack.folder) + ".installing");
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);
  if (ec) {
    log("Could not create " + tmp.string() + ": " + ec.message());
    return false;
  }
  fs::path archive = archives.front();
  fs::path joined;
  if (archives.size() > 1u) {
    // A split .7z is the archive cut in pieces: joined, it reads as one file.
    joined = root / (std::string(pack.folder) + ".7z");
    log("Joining " + std::to_string(archives.size()) + " parts ...");
    if (!join_parts(archives, joined, log)) {
      fs::remove(joined, ec);
      fs::remove_all(tmp, ec);
      return false;
    }
    archive = joined;
  }
  const bool ok = extract(archive, tmp, log);
  if (!joined.empty()) {
    fs::remove(joined, ec);
  }
  if (!ok) {
    fs::remove_all(tmp, ec);
    return false;
  }
  std::size_t textures = 0;
  for (fs::recursive_directory_iterator it(tmp, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->is_regular_file(ec) && is_texture_file(it->path())) {
      ++textures;
    }
  }
  if (textures == 0u) {
    log("The archive holds no tex1_* textures; nothing installed.");
    fs::remove_all(tmp, ec);
    return false;
  }
  fs::remove_all(dest, ec);
  fs::rename(tmp, dest, ec);
  if (ec) {
    log("Could not move the pack into place: " + ec.message());
    return false;
  }
  log("Installed " + std::string(pack.title) + ": " + std::to_string(textures) + " textures in " + dest.string());
  return true;
}

bool install_pack_archive(const fs::path& data_dir, const fs::path& archive,
                          const std::function<void(std::string_view)>& log) {
  const std::string name = archive.filename().string();
  for (const PackInfo& pack : known_packs()) {
    for (const PackPart& part : pack.parts) {
      if (lower(name) == lower(part.filename)) {
        std::vector<fs::path> parts;
        if (pack.parts.size() == 1u) {
          parts.push_back(archive);
        } else {
          parts = find_pack_archives(pack, {archive.parent_path()});
          if (parts.empty()) {
            log("All parts of " + std::string(pack.title) + " are needed in " + archive.parent_path().string());
            return false;
          }
        }
        return install_pack(data_dir, pack, parts, log);
      }
    }
  }
  // An unknown pack: its archive name becomes the folder.
  const std::string stem = archive.stem().string();
  const PackInfo custom{"", stem.c_str(), stem.c_str(), {}};
  return install_pack(data_dir, custom, {archive}, log);
}

} // namespace mpt::launcher
