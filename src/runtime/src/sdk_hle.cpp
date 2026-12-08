#include "mpt/runtime/sdk_hle.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/memory/endian.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace mpt::rt {
namespace {

std::uint32_t find_function_start_backwards(const std::uint8_t* mem1,
                                            std::uint32_t text_offset) noexcept {
  // Walk backwards at most 64 instructions looking for standard EABI prologue `stwu r1, -N(r1)`.
  const std::uint32_t limit = text_offset > 256u ? text_offset - 256u : 0x4000u;
  for (std::uint32_t off = text_offset; off >= limit; off -= 4u) {
    const std::uint32_t w = mpt::mem::read_be32(mem1 + off);
    if ((w & 0xFFFF0000u) == 0x94210000u) {
      return 0x80000000u + off;
    }
    if (w == 0x4E800020u && off < text_offset) {
      return 0x80000000u + off + 4u;
    }
    if (off < 4u) break;
  }
  return 0;
}

} // namespace

SdkDiscoverySummary SdkHleManager::scan_and_install(const mpt::mem::GuestMemory& mem,
                                                    RuntimeDispatcher& disp,
                                                    WiiOsRuntime& os) {
  (void)disp;
  (void)os;
  m_summary = SdkDiscoverySummary{};
  m_ios_fds.clear();
  m_next_fd = 1;

  // Scan MEM1 (24 MiB) for "<< RVL_SDK - <MOD>" version strings.
  const std::uint8_t* mem1 = mem.translate_ram(0x80000000u, mpt::mem::GuestMemory::kMem1Size);
  if (!mem1) {
    return m_summary;
  }
  const std::size_t mem1_sz = mpt::mem::GuestMemory::kMem1Size;
  constexpr char kNeedle[] = "<< RVL_SDK - ";
  constexpr std::size_t kNeedleLen = sizeof(kNeedle) - 1;

  struct SdkStringHit {
    std::string module_tag;
    std::uint32_t va = 0;
  };
  std::vector<SdkStringHit> sdk_hits;

  for (std::size_t off = 0x4000u; off + kNeedleLen < mem1_sz; ++off) {
    if (std::memcmp(mem1 + off, kNeedle, kNeedleLen) == 0) {
      std::string full;
      for (std::size_t k = 0; k < 128 && off + k < mem1_sz; ++k) {
        const char ch = static_cast<char>(mem1[off + k]);
        if (ch == '\0') break;
        full.push_back(ch);
      }
      m_summary.sdk_version_strings.push_back(full);
      std::string tag;
      for (std::size_t k = kNeedleLen; k < full.size(); ++k) {
        if (full[k] == ' ' || full[k] == '\t') break;
        tag.push_back(full[k]);
      }
      if (!tag.empty()) {
        sdk_hits.push_back({tag, static_cast<std::uint32_t>(0x80000000u + off)});
      }
    }
  }

  // Scan .text region for lis+addi/ori xrefs referencing the discovered RVL_SDK strings.
  std::uint32_t hi_vals[32]{};
  bool hi_valid[32]{};
  for (std::uint32_t off = 0x6000u; off + 4u <= 0x00600000u; off += 4u) {
    const std::uint32_t w = mpt::mem::read_be32(mem1 + off);
    const std::uint32_t op = w >> 26;
    const std::uint32_t rd = (w >> 21) & 31u;
    const std::uint32_t ra = (w >> 16) & 31u;
    if (op == 15u && ra == 0u) {
      const std::int32_t simm = static_cast<std::int16_t>(w & 0xFFFFu);
      hi_vals[rd] = static_cast<std::uint32_t>(simm) << 16;
      hi_valid[rd] = true;
    } else if ((op == 14u || op == 24u) && hi_valid[ra]) {
      const std::uint32_t ea = (op == 14u)
                                   ? (hi_vals[ra] + static_cast<std::uint32_t>(static_cast<std::int16_t>(w & 0xFFFFu)))
                                   : (hi_vals[ra] | (w & 0xFFFFu));
      for (const auto& hit : sdk_hits) {
        if (hit.va == ea) {
          const std::uint32_t fn_addr = find_function_start_backwards(mem1, off);
          if (fn_addr != 0u && !m_summary.symbols.contains(hit.module_tag + "Init")) {
            m_summary.symbols[hit.module_tag + "Init"] = fn_addr;
          }
        }
      }
    }
    if (w == 0x4E800020u) {
      std::memset(hi_valid, 0, sizeof(hi_valid));
    }
  }

  MPT_LOG_INFO(mpt::diag::LogCategory::OS,
               "RVL_SDK scan found {} module strings, {} init symbol candidate(s).",
               m_summary.sdk_version_strings.size(),
               m_summary.symbols.size());
  for (const auto& [name, addr] : m_summary.symbols) {
    MPT_LOG_INFO(mpt::diag::LogCategory::OS, "  SDK candidate: {} @ 0x{:08X}", name, addr);
  }

  if (auto it = m_summary.symbols.find("WPADInit"); it != m_summary.symbols.end()) {
    MPT_LOG_INFO(mpt::diag::LogCategory::Input,
                 "Discovered WPADInit candidate @ 0x{:08X}", it->second);
  }

  // Locate WUDInit and BTE_Init via RVL_SDK wud.a string "BTA_Init() is started\n".
  // WUDInit references that string, calls WUD_DEBUGPrint (1st bl), then calls BTE_Init (2nd bl).
  constexpr char kBtaStartNeedle[] = "BTA_Init() is started\n";
  std::uint32_t bta_str_va = 0;
  for (std::size_t off = 0x4000u; off + sizeof(kBtaStartNeedle) <= mem1_sz; ++off) {
    if (std::memcmp(mem1 + off, kBtaStartNeedle, sizeof(kBtaStartNeedle) - 1u) == 0) {
      bta_str_va = static_cast<std::uint32_t>(0x80000000u + off);
      break;
    }
  }
  if (bta_str_va != 0u) {
    std::memset(hi_valid, 0, sizeof(hi_valid));
    for (std::uint32_t off = 0x6000u; off + 4u <= 0x00600000u; off += 4u) {
      const std::uint32_t w = mpt::mem::read_be32(mem1 + off);
      const std::uint32_t op = w >> 26;
      const std::uint32_t rd = (w >> 21) & 31u;
      const std::uint32_t ra = (w >> 16) & 31u;
      if (op == 15u && ra == 0u) {
        const std::int32_t simm = static_cast<std::int16_t>(w & 0xFFFFu);
        hi_vals[rd] = static_cast<std::uint32_t>(simm) << 16;
        hi_valid[rd] = true;
      } else if ((op == 14u || op == 24u) && hi_valid[ra]) {
        const std::uint32_t ea =
            (op == 14u)
                ? (hi_vals[ra] + static_cast<std::uint32_t>(static_cast<std::int16_t>(w & 0xFFFFu)))
                : (hi_vals[ra] | (w & 0xFFFFu));
        if (ea == bta_str_va) {
          const std::uint32_t wud_init_fn = find_function_start_backwards(mem1, off);
          if (wud_init_fn != 0u) {
            m_summary.symbols["WUDInit"] = wud_init_fn;
          }
          int bl_count = 0;
          for (std::uint32_t scan = off + 4u; scan <= off + 32u && scan + 4u <= 0x00600000u;
               scan += 4u) {
            const std::uint32_t bw = mpt::mem::read_be32(mem1 + scan);
            if (bw == 0x4E800020u) {
              break;
            }
            if ((bw & 0xFC000003u) == 0x48000001u) {
              ++bl_count;
              if (bl_count == 2) {
                std::int32_t li = static_cast<std::int32_t>(bw & 0x03FFFFFCu);
                if (li & 0x02000000) {
                  li |= static_cast<std::int32_t>(0xFC000000u);
                }
                const std::uint32_t bte_init_fn =
                    (0x80000000u + scan) + static_cast<std::uint32_t>(li);
                m_summary.symbols["BTE_Init"] = bte_init_fn;
                disp.register_hle_override(
                    bte_init_fn, [](PpcContext& ctx, mpt::mem::GuestMemory&) {
                      MPT_LOG_INFO(mpt::diag::LogCategory::Input,
                                   "HLE BTE_Init() -> bypassed USB Bluetooth HCI for SDL3 WpadHle");
                      ctx.gpr[3] = 0u;
                    });
                MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                             "  SDK override: BTE_Init @ 0x{:08X} (via WUDInit @ 0x{:08X})",
                             bte_init_fn, wud_init_fn);
                break;
              }
            }
          }
          break;
        }
      }
      if (w == 0x4E800020u) {
        std::memset(hi_valid, 0, sizeof(hi_valid));
      }
    }
  }
  return m_summary;
}

std::int32_t SdkHleManager::ios_open(std::string_view path) {
  const std::int32_t fd = m_next_fd++;
  m_ios_fds[fd] = std::string(path);
  MPT_LOG_DEBUG(mpt::diag::LogCategory::OS, "IOS_Open('{}') -> fd={}", path, fd);
  return fd;
}

std::int32_t SdkHleManager::ios_close(std::int32_t fd) {
  if (m_ios_fds.erase(fd) == 0) {
    return -4; // IPC_EINVAL
  }
  return 0;
}

std::string_view SdkHleManager::ios_fd_path(std::int32_t fd) const noexcept {
  auto it = m_ios_fds.find(fd);
  return it != m_ios_fds.end() ? std::string_view(it->second) : std::string_view{};
}

std::string SdkHleManager::format_guest_printf(const PpcContext& ctx,
                                               const mpt::mem::GuestMemory& mem,
                                               std::uint32_t fmt_addr,
                                               std::uint32_t first_arg_gpr) {
  const std::string fmt = WiiOsRuntime::read_guest_cstr(mem, fmt_addr, 1024);
  std::string out;
  out.reserve(fmt.size() + 32);

  std::uint32_t next_gpr = first_arg_gpr;
  std::uint32_t next_fpr = 1u;
  std::uint32_t stack_off = 8u; // caller backchain(4) + lr(4) + overflow args

  auto next_u32_arg = [&]() -> std::uint32_t {
    if (next_gpr <= 10u) {
      return ctx.gpr[next_gpr++];
    }
    const std::uint32_t v = mem.read_u32(ctx.gpr[1] + stack_off);
    stack_off += 4u;
    return v;
  };

  for (std::size_t i = 0; i < fmt.size(); ++i) {
    if (fmt[i] != '%' || i + 1 >= fmt.size()) {
      out.push_back(fmt[i]);
      continue;
    }
    std::string spec = "%";
    ++i;
    while (i < fmt.size() &&
           (fmt[i] == '-' || fmt[i] == '+' || fmt[i] == ' ' || fmt[i] == '0' ||
            fmt[i] == '#' || (fmt[i] >= '1' && fmt[i] <= '9') || fmt[i] == '.')) {
      spec.push_back(fmt[i++]);
    }
    bool is_long = false;
    if (i < fmt.size() && fmt[i] == 'l') {
      is_long = true;
      ++i;
      if (i < fmt.size() && fmt[i] == 'l') ++i;
    }
    if (i >= fmt.size()) break;
    const char conv = fmt[i];
    spec.push_back(conv);

    char tmp[256]{};
    if (conv == '%') {
      out.push_back('%');
    } else if (conv == 's') {
      const std::uint32_t s_addr = next_u32_arg();
      out += (s_addr != 0u) ? WiiOsRuntime::read_guest_cstr(mem, s_addr, 512) : "(null)";
    } else if (conv == 'c') {
      out.push_back(static_cast<char>(next_u32_arg() & 0xFFu));
    } else if (conv == 'd' || conv == 'i') {
      std::snprintf(tmp, sizeof(tmp), spec.c_str(), static_cast<int>(next_u32_arg()));
      out += tmp;
    } else if (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') {
      std::snprintf(tmp, sizeof(tmp), spec.c_str(), next_u32_arg());
      out += tmp;
    } else if (conv == 'p') {
      std::snprintf(tmp, sizeof(tmp), "0x%08X", next_u32_arg());
      out += tmp;
    } else if (conv == 'f' || conv == 'g' || conv == 'e') {
      const double dv = (next_fpr <= 8u) ? ctx.fpr[next_fpr++].d() : 0.0;
      std::snprintf(tmp, sizeof(tmp), spec.c_str(), dv);
      out += tmp;
    } else {
      (void)is_long;
      out.push_back('%');
      out.push_back(conv);
    }
  }
  return out;
}

} // namespace mpt::rt
