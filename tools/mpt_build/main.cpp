#include "tool_protocol.hpp"

#include "mpt/disc/game_identifier.hpp"
#include "mpt/disc/disc_image.hpp"
#include "mpt/disc/rvz_reader.hpp"
#include "mpt/disc/extracted_disc.hpp"
#include "mpt/disc/wii_fst.hpp"
#include "mpt/platform/platform.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#ifndef MPT_VERSION
#define MPT_VERSION "0.1.0"
#endif
#ifndef MPT_GAMELIB_ID
#define MPT_GAMELIB_ID "dev"
#endif
#ifndef MPT_GAMEBUILD_ID
#define MPT_GAMEBUILD_ID "dev"
#endif

namespace {

struct ModSpec {
  const char* id;
  const char* dol_fst_path;
  const char* dol_filename;
  const char* rso_dir;
};

constexpr ModSpec kModSpecs[] = {
    {"fe",  "/rs5fe_p.dol",  "rs5fe_p.dol",  "/fe/RSO/Production"},
    {"mp1", "/rs5mp1_p.dol", "rs5mp1_p.dol", "/MP1/RSO/Production"},
    {"mp2", "/rs5mp2_p.dol", "rs5mp2_p.dol", "/MP2/RSO/Production"},
    {"mp3", "/rs5mp3_p.dol", "rs5mp3_p.dol", "/MP3/RSO/Production"},
};

std::vector<const ModSpec*> resolve_targets(std::string_view target) {
  std::vector<const ModSpec*> out;
  if (target.empty() || target == "all") {
    for (const auto& m : kModSpecs) {
      out.push_back(&m);
    }
    return out;
  }
  for (const auto& m : kModSpecs) {
    if (target == m.id) {
      out.push_back(&m);
      return out;
    }
  }
  return out;
}

bool ends_with_ci(std::string_view s, std::string_view suffix) {
  if (s.size() < suffix.size()) return false;
  const std::size_t off = s.size() - suffix.size();
  for (std::size_t i = 0; i < suffix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(s[off + i])) !=
        std::tolower(static_cast<unsigned char>(suffix[i]))) {
      return false;
    }
  }
  return true;
}

std::string read_text_file(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in.is_open()) return {};
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

bool write_text_file(const std::filesystem::path& p, std::string_view text, std::string* err = nullptr) {
  return mpt::platform::atomic_write_file(
      p,
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()),
      err);
}

std::string file_stamp_string(const std::filesystem::path& p, std::string_view extra) {
  std::error_code ec;
  const auto sz = std::filesystem::file_size(p, ec);
  const auto mt = std::filesystem::last_write_time(p, ec);
  const auto ticks = mt.time_since_epoch().count();
  std::ostringstream ss;
  ss << p.lexically_normal().string() << "|" << sz << "|" << ticks << "|" << extra;
  return ss.str();
}

// Content fingerprints (FNV-1a, 64-bit) that let `code` skip work whose inputs did not change.
constexpr std::uint64_t kFnvSeed = 1469598103934665603ull;

std::uint64_t fnv1a(std::uint64_t h, const void* data, std::size_t n) {
  const auto* b = static_cast<const unsigned char*>(data);
  for (std::size_t i = 0; i < n; ++i) {
    h ^= b[i];
    h *= 1099511628211ull;
  }
  return h;
}

std::uint64_t fnv1a(std::uint64_t h, std::string_view s) {
  h = fnv1a(h, s.data(), s.size());
  const char sep = '\0';
  return fnv1a(h, &sep, 1);
}

// Mixes a file's bytes into `h`; false (and `h` marked) when it cannot be read.
bool fnv1a_file(std::uint64_t& h, const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) {
    h = fnv1a(h, "<missing>");
    return false;
  }
  std::vector<char> buf(1u << 20);
  while (in) {
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    h = fnv1a(h, buf.data(), static_cast<std::size_t>(in.gcount()));
  }
  return true;
}

std::string hex64(std::uint64_t v) {
  char out[17]{};
  std::snprintf(out, sizeof(out), "%016llx", static_cast<unsigned long long>(v));
  return out;
}

// Parallel compile jobs when --jobs is not given: every hardware thread, but no more than the
// memory allows (one large generated chunk at -O1 can take about 3 GB).
std::size_t default_jobs() {
  std::size_t n = std::thread::hardware_concurrency();
  if (n == 0u) {
    n = 4u;
  }
#if defined(_WIN32)
  MEMORYSTATUSEX ms{};
  ms.dwLength = sizeof(ms);
  if (GlobalMemoryStatusEx(&ms) != 0) {
    const auto by_memory = static_cast<std::size_t>(ms.ullTotalPhys / (3ull << 30));
    n = std::min(n, std::max<std::size_t>(by_memory, 1u));
  }
#endif
  return n;
}

std::string game_exe_filename() {
#if defined(_WIN32)
  return "Zebes.exe";
#else
  return "Zebes";
#endif
}

std::string game_dll_filename(std::string_view mod_id) {
#if defined(_WIN32)
  return "mpt_" + std::string(mod_id) + ".dll";
#elif defined(__APPLE__)
  return "libmpt_" + std::string(mod_id) + ".dylib";
#else
  return "libmpt_" + std::string(mod_id) + ".so";
#endif
}

std::filesystem::path find_mpt_recomp() {
  const auto exe_dir = mpt::platform::get_executable_dir();
#if defined(_WIN32)
  constexpr const char* name = "zebes-recomp.exe";
#else
  constexpr const char* name = "zebes-recomp";
#endif
  const std::filesystem::path candidates[] = {
      exe_dir / name,
      exe_dir / "tools" / name,
      exe_dir / ".." / "mpt_recomp" / name,
  };
  for (const auto& c : candidates) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(c, ec)) {
      return std::filesystem::weakly_canonical(c, ec);
    }
  }
  return {};
}

std::filesystem::path find_link_kit() {
  const auto exe_dir = mpt::platform::get_executable_dir();
  const std::filesystem::path candidates[] = {
      exe_dir / "tools" / "link-kit",
      exe_dir / "link-kit",
      exe_dir / ".." / ".." / "link-kit",
  };
  for (const auto& c : candidates) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(c / "link.args", ec)) {
      return std::filesystem::weakly_canonical(c, ec);
    }
  }
  return {};
}

// The game executable and modules load these at run time. A release ships them beside the tools;
// when the game is built into another folder (RecompLauncher's data folder), they go beside it too.
void copy_runtime_dlls(const std::filesystem::path& data_dir) {
#if defined(_WIN32)
  const auto exe_dir = mpt::platform::get_executable_dir();
  std::error_code ec;
  if (std::filesystem::equivalent(exe_dir, data_dir, ec)) {
    return;
  }
  // Every DLL beside the tools: a release ships only the runtime DLLs there (setup/pack_tools.ps1).
  for (const auto& entry : std::filesystem::directory_iterator(exe_dir, ec)) {
    const auto& src = entry.path();
    if (!entry.is_regular_file(ec) || src.extension() != ".dll") {
      continue;
    }
    const std::string name = src.filename().string();
    const auto dst = data_dir / src.filename();
    if (std::filesystem::is_regular_file(dst, ec) &&
        std::filesystem::file_size(dst, ec) == std::filesystem::file_size(src, ec) &&
        std::filesystem::last_write_time(dst, ec) == std::filesystem::last_write_time(src, ec)) {
      continue;
    }
    std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
      mpt::proto::emit_warn("Could not copy " + name + " beside the game: " + ec.message());
    }
  }
#else
  (void)data_dir;
#endif
}

std::vector<std::string> find_cxx_driver() {
  if (const char* env_cc = std::getenv("MPT_CXX")) {
    if (*env_cc != '\0') {
      return {env_cc};
    }
  }
  const auto exe_dir = mpt::platform::get_executable_dir();
#if defined(_WIN32)
  // The MSYS2 UCRT64 clang a release bundles (setup/deploy.ps1): players need no compiler of their own.
  const std::filesystem::path bundled = exe_dir / "tools" / "toolchain" / "ucrt64" / "bin" / "clang++.exe";
  if (std::filesystem::is_regular_file(bundled)) {
    return {bundled.string()};
  }
  const std::filesystem::path zig = exe_dir / "tools" / "zig" / "zig.exe";
  if (std::filesystem::is_regular_file(zig)) {
    return {zig.string(), "c++", "-target", "x86_64-windows-gnu"};
  }
  const std::filesystem::path msys_clang = "C:/msys64/ucrt64/bin/clang++.exe";
  if (std::filesystem::is_regular_file(msys_clang)) {
    return {msys_clang.string()};
  }
  return {"clang++.exe"};
#else
  const std::filesystem::path zig = exe_dir / "tools" / "zig" / "zig";
  if (std::filesystem::is_regular_file(zig)) {
    return {zig.string(), "c++"};
  }
  return {"clang++"};
#endif
}

// The game partition is extracted next to the game executable (`<data>/game/sys`, `<data>/game/files`);
// the runtime reads the disc from there instead of the original image.
std::filesystem::path disc_root(const std::filesystem::path& data_dir) {
  return data_dir / "game";
}

std::filesystem::path g_wii_key; // --wii-key: user's Wii common key file for ISO/WBFS/CISO

std::unique_ptr<mpt::disc::DiscImage> open_source_image(const std::filesystem::path& data_dir,
                                                        const std::filesystem::path& source_path,
                                                        std::string* err) {
  mpt::disc::DiscOpenOptions options;
  options.key_file = g_wii_key;
  options.key_search_dirs = {data_dir};
  return mpt::disc::open_disc_image(source_path, options, err);
}

std::string make_import_record(const std::filesystem::path& source_path, std::string_view target) {
  return file_stamp_string(source_path, target) + "|" + MPT_GAMELIB_ID;
}

int cmd_check(const std::filesystem::path& data_dir,
              const std::filesystem::path& source_path,
              std::string_view target) {
  mpt::proto::emit_protocol("zebes-build", MPT_VERSION);
  if (source_path.empty()) {
    mpt::proto::emit_check(false, "No game disc image selected.");
    mpt::proto::emit_extracted("none", "No source chosen.");
    mpt::proto::emit_done();
    return 1;
  }

  std::error_code ec;
  if (!std::filesystem::is_regular_file(source_path, ec)) {
    mpt::proto::emit_check(false, "Selected file does not exist: " + source_path.string());
    mpt::proto::emit_extracted("none", "Missing source file.");
    mpt::proto::emit_done();
    return 1;
  }

  const auto id = mpt::disc::identify_game_file(source_path);
  if (!id.supported || id.format == mpt::disc::ImageFormat::Dol || id.format == mpt::disc::ImageFormat::Unknown) {
    mpt::proto::emit_check(false, id.message.empty() ? "Unsupported image format." : id.message);
    mpt::proto::emit_extracted("none", "Source unsupported.");
    mpt::proto::emit_done();
    return 1;
  }

  std::string err;
  auto image = open_source_image(data_dir, source_path, &err);
  if (!image) {
    mpt::proto::emit_check(false, err);
    mpt::proto::emit_extracted("none", "Source unreadable.");
    mpt::proto::emit_done();
    return 1;
  }

  auto& reader = *image;
  const std::size_t part_idx = reader.game_partition_index();
  mpt::disc::WiiFst fst;
  if (!fst.load(reader, part_idx, &err)) {
    mpt::proto::emit_check(false, "Wii FST error: " + err);
    mpt::proto::emit_extracted("none", "Partition FST invalid.");
    mpt::proto::emit_done();
    return 1;
  }

  mpt::proto::emit_check(true, id.title + " (" + id.game_id + ") — " +
                                   std::to_string(fst.entries().size()) + " FST entries");

  // Check extracted state
  const auto extracted_dir = data_dir / "extracted";
  const auto import_txt = extracted_dir / "import.txt";
  const auto targets = resolve_targets(target);
  bool all_dols = !targets.empty();
  for (const auto* t : targets) {
    if (!std::filesystem::is_regular_file(extracted_dir / t->dol_filename, ec)) {
      all_dols = false;
      break;
    }
  }

  if (!std::filesystem::is_directory(extracted_dir, ec) || !all_dols) {
    mpt::proto::emit_extracted("none", "Game executables not extracted yet.");
  } else {
    const std::string recorded = read_text_file(import_txt);
    const std::string expected = make_import_record(source_path, target);
    if (recorded == expected && !mpt::disc::ExtractedDisc::is_extracted(disc_root(data_dir))) {
      mpt::proto::emit_extracted("incomplete", "Game disc files not extracted yet.");
    } else if (recorded == expected) {
      mpt::proto::emit_extracted("current", "Extracted game files match the selected source.");
    } else if (recorded.empty()) {
      mpt::proto::emit_extracted("incomplete", "Extraction metadata missing.");
    } else {
      mpt::proto::emit_extracted("stale", "Selected source or target changed since extraction.");
    }
  }

  mpt::proto::emit_done();
  return 0;
}

int cmd_files(const std::filesystem::path& data_dir,
              const std::filesystem::path& source_path,
              std::string_view target) {
  mpt::proto::emit_protocol("zebes-build", MPT_VERSION);
  mpt::proto::emit_stage("files", "Preparing game files");

  const auto targets = resolve_targets(target);
  if (targets.empty()) {
    mpt::proto::emit_error("Unknown --target '" + std::string(target) + "'.");
    return 2;
  }
  if (source_path.empty() || !std::filesystem::is_regular_file(source_path)) {
    mpt::proto::emit_error("Valid --source <disc image> is required.");
    return 1;
  }

  const auto extracted_dir = data_dir / "extracted";
  const auto import_txt = extracted_dir / "import.txt";
  const std::string expected_record = make_import_record(source_path, target);

  bool up_to_date = (read_text_file(import_txt) == expected_record);
  if (up_to_date) {
    for (const auto* t : targets) {
      if (!std::filesystem::is_regular_file(extracted_dir / t->dol_filename) ||
          !std::filesystem::is_regular_file(extracted_dir / "rso" / t->id / "selfile.sel")) {
        up_to_date = false; // older imports did not extract the static module's `selfile.sel`
        break;
      }
    }
    if (!mpt::disc::ExtractedDisc::is_extracted(disc_root(data_dir))) {
      up_to_date = false; // older imports did not extract the whole disc
    }
  }
  if (up_to_date) {
    mpt::proto::emit_progress(1.0, "Reusing extracted game executables");
    mpt::proto::emit_info("Extracted game files are already up to date.");
    mpt::proto::emit_done();
    return 0;
  }

  std::string err;
  auto image = open_source_image(data_dir, source_path, &err);
  if (!image) {
    mpt::proto::emit_error("Failed to open the disc image: " + err);
    return 1;
  }
  auto& reader = *image;
  const std::size_t part_idx = reader.game_partition_index();
  mpt::disc::WiiFst fst;
  if (!fst.load(reader, part_idx, &err)) {
    mpt::proto::emit_error("Failed to read Wii FST: " + err);
    return 1;
  }

  std::size_t total_items = targets.size();
  std::vector<std::pair<const ModSpec*, mpt::disc::WiiFstEntry>> rsos;
  for (const auto* t : targets) {
    for (const auto& e : fst.entries()) {
      if (!e.is_dir && (ends_with_ci(e.name, ".rso") || ends_with_ci(e.name, ".sel")) &&
          std::string_view(e.full_path).starts_with(t->rso_dir)) {
        rsos.push_back({t, e});
      }
    }
  }
  total_items += rsos.size();

  std::size_t done_items = 0;
  for (const auto* t : targets) {
    mpt::proto::emit_progress(
        static_cast<double>(done_items) / static_cast<double>(std::max<std::size_t>(1, total_items)),
        std::string("Extracting ") + t->dol_filename);
    const auto found = fst.find(t->dol_fst_path);
    if (!found || found->is_dir) {
      mpt::proto::emit_error(std::string("Missing DOL in FST: ") + t->dol_fst_path);
      return 1;
    }
    std::vector<std::uint8_t> bytes;
    if (!fst.extract_file(reader, part_idx, *found, bytes, &err)) {
      mpt::proto::emit_error("Extract failed for " + std::string(t->dol_filename) + ": " + err);
      return 1;
    }
    if (!mpt::platform::atomic_write_file(extracted_dir / t->dol_filename, bytes, &err)) {
      mpt::proto::emit_error("Write failed: " + err);
      return 1;
    }
    ++done_items;
  }

  for (const auto& [mod, entry] : rsos) {
    mpt::proto::emit_progress(
        static_cast<double>(done_items) / static_cast<double>(std::max<std::size_t>(1, total_items)),
        "Extracting " + entry.name);
    std::vector<std::uint8_t> bytes;
    if (!fst.extract_file(reader, part_idx, entry, bytes, &err)) {
      mpt::proto::emit_error("Extract RSO failed (" + entry.name + "): " + err);
      return 1;
    }
    const auto out_p = extracted_dir / "rso" / mod->id / entry.name;
    if (!mpt::platform::atomic_write_file(out_p, bytes, &err)) {
      mpt::proto::emit_error("Write RSO failed: " + err);
      return 1;
    }
    ++done_items;
  }

  // The whole game partition, for the runtime's disc reads (resumes an interrupted extraction).
  const double code_share = 0.05;
  mpt::disc::ExtractProgress last{};
  const bool disc_ok = mpt::disc::extract_disc_partition(
      reader, part_idx, disc_root(data_dir),
      [&](const mpt::disc::ExtractProgress& p) {
        last = p;
        const double frac = p.bytes_total != 0u ? static_cast<double>(p.bytes_done) / static_cast<double>(p.bytes_total)
                                                : 1.0;
        mpt::proto::emit_progress(code_share + (1.0 - code_share) * frac, "Extracting game/" + p.current);
      },
      &err);
  if (!disc_ok) {
    mpt::proto::emit_error("Disc extraction failed: " + err);
    return 1;
  }

  if (!write_text_file(import_txt, expected_record, &err)) {
    mpt::proto::emit_error("Failed to write import.txt: " + err);
    return 1;
  }

  mpt::proto::emit_progress(1.0, "Extraction complete");
  mpt::proto::emit_info("Extracted " + std::to_string(targets.size()) + " DOL(s), " +
                        std::to_string(rsos.size()) + " RSO module(s) and " + std::to_string(last.files_total) +
                        " disc files (" + std::to_string(last.bytes_total >> 20) + " MiB) into " +
                        disc_root(data_dir).string());
  mpt::proto::emit_done();
  return 0;
}

bool link_host_exe(const std::filesystem::path& data_dir,
                   const std::filesystem::path& stage_dir,
                   const std::filesystem::path& link_kit_dir,
                   const std::filesystem::path& implib_path,
                   const std::vector<std::string>& cxx_cmd,
                   const std::filesystem::path& log_path,
                   std::string* error_out) {
  std::error_code ec;
  std::filesystem::create_directories(stage_dir, ec);

  std::vector<std::string> args = cxx_cmd;
  const auto exe_final = data_dir / game_exe_filename();
  // Stage with the real executable filename inside a temp directory so --out-implib
  // records 'Zebes.exe' (never '.tmp') as the Windows import module name.
  const auto exe_tmp = stage_dir / game_exe_filename();
  args.push_back("-std=c++23");
  args.push_back("-o");
  args.push_back(exe_tmp.string());

  const std::string link_args_txt = read_text_file(link_kit_dir / "link.args");
  if (link_args_txt.empty()) {
    if (error_out) *error_out = "Missing or empty link.args in link-kit.";
    return false;
  }

  std::istringstream iss(link_args_txt);
  std::string tok;
  while (std::getline(iss, tok)) {
    while (!tok.empty() && (tok.back() == '\r' || tok.back() == ' ')) {
      tok.pop_back();
    }
    if (tok.empty()) continue;
    if (tok.rfind("lib/", 0) == 0) {
      args.push_back((link_kit_dir / tok).string());
    } else {
      args.push_back(tok);
    }
  }

#if defined(_WIN32)
  args.push_back("-Wl,--out-implib," + implib_path.string());
#else
  (void)implib_path;
#endif

  std::string cmd_preview;
  for (std::size_t i = 0; i < std::min<std::size_t>(4, args.size()); ++i) {
    if (i) cmd_preview += ' ';
    cmd_preview += args[i];
  }
  cmd_preview += " ...";
  mpt::proto::emit_tool_start("link-exe", cmd_preview);

  std::ofstream logf(log_path, std::ios::binary | std::ios::trunc);
  auto log_cb = [&](std::string_view line) {
    if (logf.is_open()) {
      logf << line << '\n';
    }
  };
  const auto pr = mpt::platform::run_process(args, link_kit_dir, log_cb, log_cb);
  logf.close();
  mpt::proto::emit_tool_end("link-exe", pr.exit_code, log_path.string());

  if (!pr.launched || pr.exit_code != 0) {
    std::filesystem::remove(exe_tmp, ec);
    if (error_out) {
      *error_out = "Linking host runtime executable failed (exit " + std::to_string(pr.exit_code) +
                   ", see " + log_path.string() + ")";
    }
    return false;
  }

  std::filesystem::rename(exe_tmp, exe_final, ec);
  if (ec) {
    std::filesystem::remove(exe_final, ec);
    ec.clear();
    std::filesystem::rename(exe_tmp, exe_final, ec);
  }
  if (ec) {
    if (error_out) *error_out = "Failed to install host executable: " + ec.message();
    return false;
  }

  write_text_file(data_dir / (game_exe_filename() + ".id"), MPT_GAMEBUILD_ID);
  copy_runtime_dlls(data_dir);
  return true;
}

int cmd_code(const std::filesystem::path& data_dir,
             std::string_view target,
             bool poc_subset,
             int jobs) {
  mpt::proto::emit_protocol("zebes-build", MPT_VERSION);

  const auto targets = resolve_targets(target);
  if (targets.empty()) {
    mpt::proto::emit_error("Unknown --target '" + std::string(target) + "'.");
    return 2;
  }

  const auto recomp_exe = find_mpt_recomp();
  const auto link_kit = find_link_kit();
  if (recomp_exe.empty()) {
    mpt::proto::emit_error("Could not locate zebes-recomp executable.");
    return 1;
  }
  if (link_kit.empty()) {
    mpt::proto::emit_error("Could not locate link-kit/link.args.");
    return 1;
  }

  const auto cxx_cmd = find_cxx_driver();
  const auto extracted_dir = data_dir / "extracted";
  const auto gamebuild_dir = extracted_dir / ".gamebuild";
  const auto logs_dir = data_dir / "logs";
  std::error_code ec;
  std::filesystem::create_directories(gamebuild_dir, ec);
  std::filesystem::create_directories(logs_dir, ec);

  // A module's translation is redone only when its inputs change: the recompiler (its bytes and
  // the game library ABI), the DOL, its RSO/SEL files and the subset flag. Skipping it keeps the
  // generated files' timestamps, so their objects are not recompiled either.
  std::uint64_t recomp_hash = fnv1a(kFnvSeed, MPT_GAMELIB_ID);
  fnv1a_file(recomp_hash, recomp_exe);

  // Stage 1: Translate DOLs to C++23 chunks
  mpt::proto::emit_stage("translate", "Translating game code for PC");
  for (std::size_t ti = 0; ti < targets.size(); ++ti) {
    const auto* mod = targets[ti];
    const auto dol_path = extracted_dir / mod->dol_filename;
    if (!std::filesystem::is_regular_file(dol_path, ec)) {
      mpt::proto::emit_error("Missing extracted DOL: " + dol_path.string());
      return 1;
    }

    const auto mod_gen_dir = gamebuild_dir / mod->id;
    std::filesystem::create_directories(mod_gen_dir, ec);

    std::uint64_t tr_hash = fnv1a(recomp_hash, poc_subset ? "subset" : "all");
    tr_hash = fnv1a(tr_hash, file_stamp_string(dol_path, ""));
    {
      std::vector<std::filesystem::path> inputs;
      for (const auto& ent : std::filesystem::directory_iterator(extracted_dir / "rso" / mod->id, ec)) {
        if (ent.is_regular_file()) {
          inputs.push_back(ent.path());
        }
      }
      std::sort(inputs.begin(), inputs.end());
      for (const auto& in : inputs) {
        tr_hash = fnv1a(tr_hash, file_stamp_string(in, ""));
      }
    }
    const std::string tr_fp = hex64(tr_hash);
    const auto tr_fp_path = mod_gen_dir / ".translate.fp";
    const auto rso_index_path = mod_gen_dir / (std::string("mpt_") + mod->id + "_rso_index.cpp");
    if (read_text_file(tr_fp_path) == tr_fp && std::filesystem::is_regular_file(rso_index_path, ec)) {
      mpt::proto::emit_info(std::string(mod->id) + ": game code unchanged, translation skipped");
      continue;
    }
    std::filesystem::remove(tr_fp_path, ec); // written again once this translation succeeds
    // Remove stale generated chunks so shrinking chunk counts never leave duplicate symbols behind.
    for (const auto& old_ent : std::filesystem::directory_iterator(mod_gen_dir, ec)) {
      if (old_ent.is_regular_file() &&
          (old_ent.path().extension() == ".cpp" || old_ent.path().extension() == ".hpp")) {
        std::filesystem::remove(old_ent.path(), ec);
      }
    }

    mpt::proto::emit_progress(
        static_cast<double>(ti) / static_cast<double>(targets.size()),
        std::string("Lifting ") + mod->dol_filename);

    std::vector<std::string> rargs = {
        recomp_exe.string(),
        dol_path.string(),
        "--out", mod_gen_dir.string(),
        "--prefix", std::string("mpt_") + mod->id,
        "--gamelib-id", MPT_GAMELIB_ID,
    };
    // Static module symbol table: seeds DOL functions that only RSO modules call.
    for (const auto& ent : std::filesystem::directory_iterator(extracted_dir / "rso" / mod->id, ec)) {
      if (ent.is_regular_file() && ends_with_ci(ent.path().filename().string(), ".sel")) {
        rargs.push_back("--sel");
        rargs.push_back(ent.path().string());
        break;
      }
    }
    if (poc_subset) {
      rargs.push_back("--limit");
      rargs.push_back("64");
    } else {
      rargs.push_back("--all");
    }

    std::string cmdline;
    for (std::size_t k = 0; k < rargs.size(); ++k) {
      if (k) cmdline += ' ';
      cmdline += rargs[k];
    }
    const auto log_p = logs_dir / (std::string(mod->id) + "_recomp.log");
    mpt::proto::emit_tool_start("zebes-recomp", cmdline);

    std::ofstream logf(log_p, std::ios::binary | std::ios::trunc);
    std::vector<std::string> out_lines;
    auto on_line = [&](std::string_view line) {
      if (logf.is_open()) logf << line << '\n';
      out_lines.emplace_back(line);
    };
    const auto pr = mpt::platform::run_process(rargs, {}, on_line, on_line);
    logf.close();
    mpt::proto::emit_tool_end("zebes-recomp", pr.exit_code, log_p.string());

    if (!pr.launched || pr.exit_code != 0) {
      mpt::proto::emit_error("mpt_recomp failed for " + std::string(mod->dol_filename));
      return 1;
    }
    if (!out_lines.empty()) {
      mpt::proto::emit_info(out_lines.back());
    }

    // Dynamically linked `.rso` modules: recompile each as position-independent code into the same
    // module DLL, and export them through `mpt_gamelib_rso_modules` (bound at runtime when the
    // guest RSO linker places them).
    std::vector<std::filesystem::path> rso_files;
    if (!poc_subset) {
      for (const auto& ent : std::filesystem::directory_iterator(extracted_dir / "rso" / mod->id, ec)) {
        if (ent.is_regular_file() && ends_with_ci(ent.path().filename().string(), ".rso")) {
          rso_files.push_back(ent.path());
        }
      }
      std::sort(rso_files.begin(), rso_files.end());
    }
    std::vector<std::string> rso_prefixes;
    for (std::size_t ri = 0; ri < rso_files.size(); ++ri) {
      std::string stem;
      for (const char c : rso_files[ri].stem().string()) {
        stem += std::isalnum(static_cast<unsigned char>(c)) ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '_';
      }
      const std::string prefix = std::string("mpt_") + mod->id + "_" + stem;
      // Distinct generated address range per module (4 MiB each) so function symbols never collide.
      char fake_base[16]{};
      std::snprintf(fake_base, sizeof(fake_base), "%08X", 0x40000000u + static_cast<unsigned>(ri) * 0x00400000u);
      const std::vector<std::string> rso_args = {
          recomp_exe.string(), rso_files[ri].string(), "--rso", fake_base, "--all",
          "--out", mod_gen_dir.string(), "--prefix", prefix, "--gamelib-id", MPT_GAMELIB_ID,
      };
      std::string rso_cmdline;
      for (const auto& a : rso_args) {
        rso_cmdline += (rso_cmdline.empty() ? "" : " ") + a;
      }
      const auto rso_log_p = logs_dir / (prefix + "_recomp.log");
      mpt::proto::emit_tool_start("zebes-recomp", rso_cmdline);
      std::ofstream rso_logf(rso_log_p, std::ios::binary | std::ios::trunc);
      std::string last_line;
      auto on_rso_line = [&](std::string_view line) {
        if (rso_logf.is_open()) rso_logf << line << '\n';
        last_line = std::string(line);
      };
      const auto rpr = mpt::platform::run_process(rso_args, {}, on_rso_line, on_rso_line);
      rso_logf.close();
      mpt::proto::emit_tool_end("zebes-recomp", rpr.exit_code, rso_log_p.string());
      if (!rpr.launched || rpr.exit_code != 0) {
        mpt::proto::emit_error("mpt_recomp failed for " + rso_files[ri].filename().string());
        return 1;
      }
      if (!last_line.empty()) {
        mpt::proto::emit_info(last_line);
      }
      rso_prefixes.push_back(prefix);
    }
    {
      std::ostringstream idx;
      idx << "// Generated by zebes-build: index of recompiled RSO modules.\n"
          << "#include \"mpt/runtime/gamelib_abi.hpp\"\n\n";
      for (const auto& p : rso_prefixes) {
        idx << "namespace mpt::generated::" << p << " { extern const mpt::rt::MptRsoModule kRsoModule; }\n";
      }
      idx << "\nnamespace {\n"
          << "const mpt::rt::MptRsoModule* const kRsoModules[] = {\n";
      for (const auto& p : rso_prefixes) {
        idx << "  &mpt::generated::" << p << "::kRsoModule,\n";
      }
      idx << "  nullptr,\n"
          << "};\n"
          << "} // namespace\n\n"
          << "extern \"C\" MPT_GAMELIB_EXPORT const mpt::rt::MptRsoModuleList* mpt_gamelib_rso_modules() {\n"
          << "  static const mpt::rt::MptRsoModuleList kList{mpt::rt::kGameLibAbiVersion, kRsoModules, "
          << rso_prefixes.size() << "u};\n"
          << "  return &kList;\n"
          << "}\n";
      const std::string s = idx.str();
      std::string werr;
      if (!mpt::platform::atomic_write_file(
              mod_gen_dir / (std::string("mpt_") + mod->id + "_rso_index.cpp"),
              std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()),
              &werr)) {
        mpt::proto::emit_error("Write RSO index failed: " + werr);
        return 1;
      }
    }
    write_text_file(tr_fp_path, tr_fp);
  }
  mpt::proto::emit_progress(1.0, "Translation complete");

  // Stage 2: Link host executable + compile & link game module DLL(s)
  mpt::proto::emit_stage("compile", "Compiling and linking the generated code");
  mpt::proto::emit_progress(0.05, "Linking " + game_exe_filename());

  const auto implib_path = gamebuild_dir / "mpt_host.dll.a";
  const auto stage_dir = gamebuild_dir / ".stage";
  std::string err;
  if (!link_host_exe(data_dir, stage_dir, link_kit, implib_path, cxx_cmd,
                     logs_dir / "link_host.log", &err)) {
    mpt::proto::emit_error(err);
    return 1;
  }

  const std::string inc_flag = "-I" + (link_kit / "gamelib-src" / "include").string();
  const std::size_t num_workers = jobs > 0 ? static_cast<std::size_t>(jobs) : default_jobs();
  mpt::proto::emit_info("Compiling with " + std::to_string(num_workers) + " parallel jobs");
  // What the game module DLLs link against: when the host's exports and a module's objects are
  // unchanged, its DLL is not relinked.
  std::uint64_t implib_hash = kFnvSeed;
  fnv1a_file(implib_hash, implib_path);

  for (std::size_t ti = 0; ti < targets.size(); ++ti) {
    const auto* mod = targets[ti];
    const auto mod_gen_dir = gamebuild_dir / mod->id;
    const auto mod_obj_dir = mod_gen_dir / "obj";
    std::filesystem::create_directories(mod_obj_dir, ec);

    std::vector<std::filesystem::path> cpps;
    for (const auto& entry : std::filesystem::directory_iterator(mod_gen_dir, ec)) {
      if (entry.is_regular_file() && entry.path().extension() == ".cpp") {
        cpps.push_back(entry.path());
      }
    }
    std::sort(cpps.begin(), cpps.end());
    if (cpps.empty()) {
      mpt::proto::emit_error("No generated C++ files for module " + std::string(mod->id));
      return 1;
    }

    std::vector<std::filesystem::path> objs(cpps.size());
    std::atomic<std::size_t> next_idx{0};
    std::atomic<std::size_t> completed{0};
    std::atomic<bool> failed{false};
    std::string first_error;
    std::mutex io_mtx;
    bool reported_first_cc = false;

    auto worker = [&]() {
      while (!failed.load(std::memory_order_relaxed)) {
        const std::size_t idx = next_idx.fetch_add(1, std::memory_order_relaxed);
        if (idx >= cpps.size()) break;

        const auto& src = cpps[idx];
        const auto obj = mod_obj_dir / (src.stem().string() + ".o");
        const auto stamp = mod_obj_dir / (src.stem().string() + ".stamp");
        objs[idx] = obj;

        const std::string cur_stamp = file_stamp_string(src, MPT_GAMELIB_ID);
        if (!std::filesystem::is_regular_file(obj, ec) ||
            read_text_file(stamp) != cur_stamp) {
          std::vector<std::string> cargs = cxx_cmd;
          cargs.push_back("-std=c++23");
          cargs.push_back("-O1");
          cargs.push_back("-Wall");
          cargs.push_back("-Wextra");
          cargs.push_back("-Wno-unused-label");
          cargs.push_back("-fno-strict-aliasing");
          cargs.push_back(inc_flag);
          cargs.push_back("-I" + mod_gen_dir.string());
#if !defined(_WIN32)
          cargs.push_back("-fPIC");
#endif
          cargs.push_back("-c");
          cargs.push_back(src.string());
          cargs.push_back("-o");
          cargs.push_back(obj.string());

          {
            std::lock_guard lk(io_mtx);
            if (!reported_first_cc) {
              reported_first_cc = true;
              std::string preview;
              for (const auto& a : cargs) {
                if (!preview.empty()) preview += ' ';
                preview += a;
              }
              mpt::proto::emit_tool_start("cc", preview);
            }
          }

          std::string diag_out;
          auto collect_err = [&](std::string_view l) {
            diag_out += l;
            diag_out.push_back('\n');
          };
          const auto pr = mpt::platform::run_process(cargs, {}, collect_err, collect_err);
          if (!pr.launched || pr.exit_code != 0) {
            std::lock_guard lk(io_mtx);
            if (!failed.exchange(true)) {
              first_error = "Compile failed for " + src.filename().string() + ":\n" + diag_out;
            }
            break;
          }
          write_text_file(stamp, cur_stamp);
        }

        const std::size_t done_n = completed.fetch_add(1, std::memory_order_relaxed) + 1;
        const double mod_frac = static_cast<double>(done_n) / static_cast<double>(cpps.size());
        const double total_frac = 0.1 + 0.8 * ((static_cast<double>(ti) + mod_frac) /
                                               static_cast<double>(targets.size()));
        if (done_n == cpps.size() || (done_n % 4 == 0)) {
          std::lock_guard lk(io_mtx);
          mpt::proto::emit_progress(total_frac,
                                    "Compiling " + std::string(mod->id) + " (" +
                                        std::to_string(done_n) + "/" + std::to_string(cpps.size()) + ")");
        }
      }
    };

    const std::size_t thread_count = std::min(num_workers, cpps.size());
    std::vector<std::thread> threads;
    threads.reserve(thread_count);
    for (std::size_t t = 0; t < thread_count; ++t) {
      threads.emplace_back(worker);
    }
    for (auto& th : threads) {
      th.join();
    }

    if (failed.load()) {
      mpt::proto::emit_error(first_error);
      return 1;
    }

    // Link shared game module DLL
    const std::string dll_name = game_dll_filename(mod->id);
    const auto dll_final = extracted_dir / dll_name;
    const auto dll_tmp = extracted_dir / (dll_name + ".tmp");
    std::uint64_t link_hash = fnv1a(implib_hash, MPT_GAMELIB_ID);
    for (const auto& a : cxx_cmd) {
      link_hash = fnv1a(link_hash, a);
    }
    for (const auto& obj : objs) {
      link_hash = fnv1a(link_hash, file_stamp_string(obj, ""));
    }
    const std::string link_fp = hex64(link_hash);
    const auto link_fp_path = mod_gen_dir / ".link.fp";
    if (read_text_file(link_fp_path) == link_fp && std::filesystem::is_regular_file(dll_final, ec)) {
      write_text_file(extracted_dir / (dll_name + ".id"), MPT_GAMELIB_ID);
      mpt::proto::emit_info(dll_name + " is up to date");
      continue;
    }
    std::filesystem::remove(link_fp_path, ec); // written again once this link succeeds
    std::vector<std::string> largs = cxx_cmd;
    largs.push_back("-shared");
    largs.push_back("-o");
    largs.push_back(dll_tmp.string());
    for (const auto& obj : objs) {
      largs.push_back(obj.string());
    }
#if defined(_WIN32)
    largs.push_back(implib_path.string());
#endif
    const auto dll_log = logs_dir / ("link_" + std::string(mod->id) + ".log");
    mpt::proto::emit_tool_start("link-dll", cxx_cmd.front() + " -shared ... -o " + dll_name);
    std::ofstream dll_logf(dll_log, std::ios::binary | std::ios::trunc);
    auto dll_cb = [&](std::string_view line) {
      if (dll_logf.is_open()) dll_logf << line << '\n';
    };
    const auto lpr = mpt::platform::run_process(largs, {}, dll_cb, dll_cb);
    dll_logf.close();
    mpt::proto::emit_tool_end("link-dll", lpr.exit_code, dll_log.string());
    if (!lpr.launched || lpr.exit_code != 0) {
      std::filesystem::remove(dll_tmp, ec);
      mpt::proto::emit_error("Linking " + dll_name + " failed (see " + dll_log.string() + ")");
      return 1;
    }

    std::filesystem::rename(dll_tmp, dll_final, ec);
    if (ec) {
      std::filesystem::remove(dll_final, ec);
      ec.clear();
      std::filesystem::rename(dll_tmp, dll_final, ec);
    }
    if (ec) {
      mpt::proto::emit_error("Failed to install " + dll_name + ": " + ec.message());
      return 1;
    }

    write_text_file(extracted_dir / (dll_name + ".id"), MPT_GAMELIB_ID);
    write_text_file(link_fp_path, link_fp);
    mpt::proto::emit_info("Built " + dll_name + " (" + std::to_string(objs.size()) + " object(s))");
  }

  // Record zebes-install.json
  char inst_json[512]{};
  std::snprintf(inst_json, sizeof(inst_json),
                "{\n  \"version\": \"%s\",\n  \"gamelib_id\": \"%s\",\n"
                "  \"gamebuild_id\": \"%s\",\n  \"target\": \"%.*s\",\n"
                "  \"poc_subset\": %s\n}\n",
                MPT_VERSION,
                MPT_GAMELIB_ID,
                MPT_GAMEBUILD_ID,
                static_cast<int>(target.size()), target.data(),
                poc_subset ? "true" : "false");
  write_text_file(data_dir / "zebes-install.json", inst_json);
  {
    // Files from before the project was named Zebes: the old executable no longer
    // matches the game modules (they import from Zebes.exe).
    std::error_code rm_ec;
    for (const char* old_name : {"mpt-install.json", "MetroidPrimeTrilogy.exe", "MetroidPrimeTrilogy.exe.id",
                                 "MetroidPrimeTrilogy"}) {
      std::filesystem::remove(data_dir / old_name, rm_ec);
    }
  }

  mpt::proto::emit_progress(1.0, "Build complete");
  mpt::proto::emit_done();
  return 0;
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr,
                 "Usage: zebes-build <check|files|code|--version> --data <dir> [--source <rvz|wia|iso|wbfs|ciso>] [--wii-key <file>] [--target <fe|mp1|mp2|mp3|all>] [--poc-subset] [--jobs N]\n");
    return 2;
  }

  const std::string subcmd = argv[1];
  if (subcmd == "--version") {
    std::printf("zebes-build %s gamelib=%s gamebuild=%s\n",
                MPT_VERSION, MPT_GAMELIB_ID, MPT_GAMEBUILD_ID);
    return 0;
  }

  std::filesystem::path data_dir = mpt::platform::get_user_data_dir();
  std::filesystem::path source_path;
  std::string target = "fe";
  bool poc_subset = false;
  int jobs = 0;

  for (int i = 2; i < argc; ++i) {
    if (std::strcmp(argv[i], "--data") == 0 && i + 1 < argc) {
      // Absolute: child tools (compiler, linker) resolve paths from their own working directory.
      std::error_code abs_ec;
      data_dir = std::filesystem::absolute(argv[++i], abs_ec);
      if (abs_ec) {
        data_dir = argv[i];
      }
    } else if (std::strcmp(argv[i], "--source") == 0 && i + 1 < argc) {
      source_path = argv[++i];
    } else if (std::strcmp(argv[i], "--wii-key") == 0 && i + 1 < argc) {
      g_wii_key = argv[++i];
    } else if (std::strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
      target = argv[++i];
    } else if (std::strcmp(argv[i], "--poc-subset") == 0) {
      poc_subset = true;
    } else if (std::strcmp(argv[i], "--jobs") == 0 && i + 1 < argc) {
      jobs = std::atoi(argv[++i]);
    } else {
      std::fprintf(stderr, "Unknown argument: %s\n", argv[i]);
      return 2;
    }
  }

  if (subcmd == "check") {
    return cmd_check(data_dir, source_path, target);
  }
  if (subcmd == "files") {
    return cmd_files(data_dir, source_path, target);
  }
  if (subcmd == "code") {
    return cmd_code(data_dir, target, poc_subset, jobs);
  }

  std::fprintf(stderr, "Unknown subcommand: %s\n", subcmd.c_str());
  return 2;
}
