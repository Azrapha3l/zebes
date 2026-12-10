#pragma once
// HD texture packs for the launcher: the known packs, finding their archives (e.g. in the user's
// Downloads folder after "Get" opened the host page) and installing them into
// <game folder>/texture-pack/<pack folder>, where the game loads them.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace mpt::launcher {

struct PackPart {
  const char* filename;   // as published
  std::uint64_t size;     // bytes, to recognise a complete download
  const char* page_url;   // host page with the download button
};

struct PackInfo {
  const char* game;       // "MP1" ...
  const char* title;
  const char* folder;     // folder name under texture-pack/
  std::vector<PackPart> parts; // several parts = one split .7z (.001, .002 ...)
};

// Venomalia's "Another Metroid Prime 1,2,3 or Trilogy HD Texture Pack [AI]" (CC0-1.0),
// https://forums.dolphin-emu.org/Thread-another-metroid-prime-1-2-3-or-trilogy-hd-texture-pack-ai
const std::vector<PackInfo>& known_packs();

// Whether <data_dir>/texture-pack/<folder> holds texture files.
bool pack_installed(const std::filesystem::path& data_dir, const PackInfo& pack);

// Paths of all parts, if each is found complete (right size) in one of the folders.
std::vector<std::filesystem::path> find_pack_archives(const PackInfo& pack,
                                                      const std::vector<std::filesystem::path>& folders);

// Extracts the archive(s) into <data_dir>/texture-pack/<folder> (replacing it). Split .7z parts are
// joined first. Uses 7-Zip when installed, else Windows' tar.exe. Messages go to log.
bool install_pack(const std::filesystem::path& data_dir, const PackInfo& pack,
                  const std::vector<std::filesystem::path>& archives,
                  const std::function<void(std::string_view)>& log);

// Installs one archive the user picked: the pack is recognised by file name, else the archive's
// own name becomes the folder.
bool install_pack_archive(const std::filesystem::path& data_dir, const std::filesystem::path& archive,
                          const std::function<void(std::string_view)>& log);

} // namespace mpt::launcher
