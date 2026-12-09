#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace mpt::recomp {

// A recompile-time code patch. The emitter checks the original instruction word, then emits the
// site behind a runtime test of the patch's group (mpt/runtime/code_patches.hpp), so the original
// behaviour stays when the group is off.
//  - Replace: `replacement` runs instead of the original instruction. An unconditional relative
//    branch becomes a jump to its target, which must lie inside the same function.
//  - Hook: the runtime hook runs instead of the instructions from `addr` up to `resume`.
struct CodePatch {
  enum class Kind : std::uint8_t { Replace, Hook };
  std::uint32_t addr = 0;
  std::uint32_t original = 0;
  Kind kind = Kind::Replace;
  unsigned group = 0;
  std::uint32_t replacement = 0; // Replace
  unsigned hook = 0;             // Hook
  std::uint32_t resume = 0;      // Hook
};

// Patches for the module emitted with this prefix (e.g. "mpt_mp1"); empty for other modules.
std::vector<CodePatch> code_patches_for(std::string_view module_prefix);

} // namespace mpt::recomp
