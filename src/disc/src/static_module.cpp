#include "mpt/disc/static_module.hpp"

#include <fstream>
#include <iterator>
#include <vector>

namespace mpt::disc {

std::unordered_map<std::string, std::uint32_t> resolve_static_module_text_symbols(const RsoImage& sel,
                                                                                const DolImage& dol) {
  std::vector<const DolSection*> text;
  for (const auto& sec : dol.sections()) {
    if (sec.is_text && sec.size > 0) {
      text.push_back(&sec);
    }
  }
  std::unordered_map<std::string, std::uint32_t> out;
  for (const auto& e : sel.exports()) {
    if (e.name.empty() || e.section_index < 1 || e.section_index > text.size()) {
      continue;
    }
    const DolSection* sec = text[e.section_index - 1];
    if (e.offset < sec->size) {
      out.emplace(e.name, sec->load_address + e.offset);
    }
  }
  return out;
}

std::unordered_map<std::string, std::uint32_t> load_static_module_text_symbols(
    const std::filesystem::path& sel_path,
    const DolImage& dol,
    std::string* error_out) {
  std::ifstream f(sel_path, std::ios::binary);
  if (!f.is_open()) {
    if (error_out) {
      *error_out = "Cannot open " + sel_path.string();
    }
    return {};
  }
  const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(f)), {});
  RsoImage sel;
  if (!sel.parse(bytes, error_out)) {
    return {};
  }
  return resolve_static_module_text_symbols(sel, dol);
}

} // namespace mpt::disc
