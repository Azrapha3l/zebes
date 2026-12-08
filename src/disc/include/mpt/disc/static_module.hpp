#pragma once

#include "mpt/disc/dol_image.hpp"
#include "mpt/disc/rso_image.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace mpt::disc {

// Resolves the static module's (`selfile.sel`) exports to DOL addresses. The `.sel` is an RSO-format
// symbol table describing the main executable for the guest RSO linker: export offsets are
// section-relative, with RSO section k (1-based) naming the k-th DOL text section. Only exports that
// land inside a DOL text section are returned (data symbols are skipped).
std::unordered_map<std::string, std::uint32_t> resolve_static_module_text_symbols(const RsoImage& sel,
                                                                                const DolImage& dol);

// Convenience: parses `sel_path` and resolves it against `dol`. Returns an empty map on failure.
std::unordered_map<std::string, std::uint32_t> load_static_module_text_symbols(
    const std::filesystem::path& sel_path,
    const DolImage& dol,
    std::string* error_out = nullptr);

} // namespace mpt::disc
