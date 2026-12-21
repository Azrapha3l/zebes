#include "mpt/runtime/wii_mmio.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/os_hle.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

namespace mpt::rt {
namespace {

std::vector<std::uint8_t> synthesize_sysconf();
std::vector<std::uint8_t> synthesize_setting_txt();
std::vector<std::uint8_t> synthesize_nwc24_config();
std::vector<std::uint8_t> synthesize_wc24_send_list();
std::vector<std::uint8_t> synthesize_wc24_friend_list();
std::vector<std::uint8_t> synthesize_wc24_friend_status();
std::vector<std::uint8_t> synthesize_wc24_mailbox();
std::vector<std::uint8_t> synthesize_wc24_dl_list();

std::uint32_t extract_be_lane(std::uint32_t word, std::uint32_t addr, std::uint32_t size) noexcept {
  if (size == 4u) {
    return word;
  }
  if (size == 2u) {
    return (addr & 2u) == 0u ? ((word >> 16) & 0xFFFFu) : (word & 0xFFFFu);
  }
  const std::uint32_t shift = (3u - (addr & 3u)) * 8u;
  return (word >> shift) & 0xFFu;
}

std::uint32_t insert_be_lane(std::uint32_t old_word,
                             std::uint32_t addr,
                             std::uint32_t size,
                             std::uint32_t value) noexcept {
  if (size == 4u) {
    return value;
  }
  if (size == 2u) {
    const std::uint32_t v16 = value & 0xFFFFu;
    if ((addr & 2u) == 0u) {
      return (old_word & 0x0000FFFFu) | (v16 << 16);
    }
    return (old_word & 0xFFFF0000u) | v16;
  }
  const std::uint32_t shift = (3u - (addr & 3u)) * 8u;
  const std::uint32_t mask = 0xFFu << shift;
  return (old_word & ~mask) | ((value & 0xFFu) << shift);
}

// Hollywood mirrors the legacy Flipper AI block (0xCC006C00) at 0xCD006C00; keep one register file.
constexpr std::uint32_t canonical_ai_addr(std::uint32_t aligned) noexcept {
  return (aligned & 0xFFFFFFF0u) == 0xCD006C00u ? (0xCC006C00u | (aligned & 0xFu)) : aligned;
}

constexpr std::uint32_t kAiCr = 0xCC006C00u;
constexpr std::uint32_t kAiScnt = 0xCC006C08u;
constexpr std::uint32_t kAiIt = 0xCC006C0Cu;

constexpr std::uint32_t kDspMailToDsp = 0xCC005000u;   // CPU->DSP mailbox (hi @5000, lo @5002)
constexpr std::uint32_t kDspMailFromDsp = 0xCC005004u; // DSP->CPU mailbox (hi @5004, lo @5006)
constexpr std::uint32_t kDspCsr = 0xCC005008u;         // DSP_CSR lives in the low half (@500A)
constexpr std::uint32_t kDspCsrDspInt = 0x0080u;
constexpr std::uint32_t kDspCsrDspIntMask = 0x0100u;
constexpr std::uint32_t kDspCsrAidInt = 0x0008u;
constexpr std::uint32_t kDspCsrHalt = 0x0004u;
constexpr std::uint32_t kDspMailRomReady = 0x8071FEEDu;
constexpr std::uint32_t kDspBootInitVectorCmd = 0x80F3D001u; // __DSP_boot_task: next mail = init vector
constexpr std::uint32_t kDspMailTaskInit = 0xDCD10000u;      // DSP_INIT reply from a booted task
constexpr std::uint32_t kIrqDspDsp = 7u;                     // __OS_INTERRUPT_DSP_DSP
constexpr std::uint32_t kIrqDspAi = 5u;                      // __OS_INTERRUPT_DSP_AI (AI DMA)
constexpr std::uint32_t kDspCsrAidIntMask = 0x0010u;
// Dolphin DVDInterface's command latency and buffered transfer rate. The extracted disc
// backend models a buffered drive and does not currently simulate seeks or rotation.
constexpr std::uint64_t kDiReadCommandNs = 600'000u;
constexpr std::uint64_t kDiBufferedBytesPerSecond = 32u * 1024u * 1024u;
constexpr std::uint32_t kAiDmaControl = 0xCC005034u;         // AI_DMA_CONTROL_LEN in the low half
constexpr std::uint32_t kIrqAiAi = 8u;                       // __OS_INTERRUPT_AI_AI
constexpr std::uint32_t kIrqPiCp = 17u;                      // __OS_INTERRUPT_PI_CP
// Command processor (16-bit registers, two per word): SR in the high half of 0xCC000000, CR in
// the low half; the FIFO breakpoint is BP_LO (0x3C, high half) / BP_HI (0x3E, low half).
constexpr std::uint32_t kCpSrCr = 0xCC000000u;
constexpr std::uint32_t kCpBp = 0xCC00003Cu;
constexpr std::uint32_t kCpSrBreakpoint = 0x0010u;
constexpr std::uint32_t kCpCrBpIntEnable = 0x0002u;
constexpr std::uint32_t kCpCrBpEnable = 0x0020u;
constexpr std::uint32_t kCpCrGpLinkEnable = 0x0010u;
// Processor interface CPU FIFO (where the write-gather pipe stores GX commands).
constexpr std::uint32_t kPiFifoBase = 0xCC00300Cu;
constexpr std::uint32_t kPiFifoEnd = 0xCC003010u;
constexpr std::uint32_t kPiFifoWp = 0xCC003014u;
// Wii PI/CP FIFO pointers are physical addresses in MEM1 or MEM2 (Dolphin: GetPhysicalAddressMask);
// bit 29 of the PI write pointer is the wrap flag.
constexpr std::uint32_t kFifoAddrMask = 0x1FFFFFE0u;
constexpr std::uint32_t kPiFifoWrapBit = 0x20000000u;

} // namespace

void WiiHardwareMmio::reset() {
  m_regs.clear();
  m_ios_fds.clear();
  m_nand.clear();
  seed_nand_dirs();
  // System files every console has.
  m_nand["/shared2/sys/SYSCONF"] = synthesize_sysconf();
  m_nand["/title/00000001/00000002/data/setting.txt"] = synthesize_setting_txt();
  // WiiConnect24's configuration and its backup. Without them the front-end's NWC24OpenLib fails
  // and selecting a save slot shows "problem with the Wii system memory ... Error Code: 109020".
  m_nand["/shared2/wc24/nwc24msg.cfg"] = synthesize_nwc24_config();
  m_nand["/shared2/wc24/nwc24msg.cbk"] = synthesize_nwc24_config();
  // The rest of the files IOS creates with WiiConnect24's storage: without them NWC24OpenLib
  // fails with NWC24_ERR_FILE_NOEXISTS (-20) and picking a save slot shows "Error Code: 109020";
  // with a header it rejects, NWC24_ERR_BROKEN (-14, "109014").
  m_nand["/shared2/wc24/mbox/wc24send.ctl"] = synthesize_wc24_send_list();
  m_nand["/shared2/wc24/mbox/wc24recv.ctl"] = synthesize_wc24_send_list();
  m_nand["/shared2/wc24/mbox/wc24send.mbx"] = synthesize_wc24_mailbox();
  m_nand["/shared2/wc24/mbox/wc24recv.mbx"] = synthesize_wc24_mailbox();
  m_nand["/shared2/wc24/nwc24fl.bin"] = synthesize_wc24_friend_list();
  m_nand["/shared2/wc24/nwc24fls.bin"] = synthesize_wc24_friend_status();
  m_nand["/shared2/wc24/nwc24dl.bin"] = synthesize_wc24_dl_list();
  m_nand_writes = 0;
  m_next_ios_fd = 1;
  m_pending_irqs = 0;
  m_reads = 0;
  m_writes = 0;
  m_wgp_bytes = 0;
  m_wgp_burst = 0;
  m_wgp_buf = {};
  m_gp_link_seen = false;
  m_wgp_unlinked_bytes = 0;
  m_cp_breakpoints = 0;
  m_ipc_requests = 0;
  m_ipc_replies.clear();
  m_ipc_round = 0;
  m_ipc_poll_reads = 0;
  m_ipc_simulated_ns = 0;
  m_vi_retraces = 0;
  m_di_reads = 0;
  m_di_bytes_read = 0;
  m_vi_halfline = 0;
  m_vi_hcount = 0;
  m_vi_read_div = 0;
  m_di_last_error = 0;
  m_dsp_out_mail.clear();
  m_dsp_last_cpu_mail = 0;
  m_dsp_tasks_booted = 0;
  m_dsp_cpu_mails = 0;
  m_ax.reset();
  m_ai_dma_active = false;
  m_ai_next_tb = 0;
  m_ai_dma_blocks = 0;

  // Retail Wii Hollywood revision & defaults
  m_regs[0xCC00302Cu] = 0x246500B1u; // PI_CHIPID (RVL)
  m_regs[0xCC005008u] = 0x00000804u; // DSP_CSR (bit 11 boot-from-ROM, bit 2 HALT until DSPInit)
  m_regs[0xCC006C00u] = 0x00000000u; // AI_CR
  m_regs[0xCD000004u] = 0x00000000u; // IPC_PPCCTRL
  m_regs[0xCD800064u] = 0x00000021u; // HW_VERSION
}

void WiiHardwareMmio::attach(mpt::mem::GuestMemory& mem) {
  m_mem = &mem;
  reset();
  mem.clear_mmio_handlers();

  auto read_fn = [this](std::uint32_t addr, std::uint32_t size) -> std::uint32_t {
    return read_register(addr, size);
  };
  auto write_fn = [this](std::uint32_t addr, std::uint32_t size, std::uint32_t value) {
    write_register(addr, size, value);
  };

  // Classic Flipper/Hollywood hardware registers (CP, PE, VI, PI, MEM, DSP, DI, SI, EXI, AI, WGP)
  mem.register_mmio(mpt::mem::MmioHandler{
      0xCC000000u,
      0x00010000u,
      read_fn,
      write_fn,
  });

  // Wii IPC + Hollywood registers (0xCD000000..0xCD8FFFFF)
  mem.register_mmio(mpt::mem::MmioHandler{
      0xCD000000u,
      0x00900000u,
      read_fn,
      write_fn,
  });
}

std::uint64_t WiiHardwareMmio::title_id() const {
  std::uint32_t game = 0;
  for (std::size_t i = 0; i < 4u && i < m_disc_header.size(); ++i) {
    game = (game << 8) | m_disc_header[i];
  }
  return (std::uint64_t{0x00010000u} << 32) | game;
}

std::string WiiHardwareMmio::title_data_dir() const {
  const std::uint64_t tid = title_id();
  char buf[40];
  std::snprintf(buf, sizeof(buf), "/title/%08x/%08x/data", static_cast<std::uint32_t>(tid >> 32),
                static_cast<std::uint32_t>(tid));
  return buf;
}

// The directories a console's NAND has before the game runs: the system areas and the installed
// title's data directory (created by the system when the title is first launched).
std::filesystem::path WiiHardwareMmio::nand_host_path(const std::filesystem::path& root, const std::string& nand_path) {
  std::filesystem::path out = root;
  std::string comp;
  const auto flush = [&]() {
    if (!comp.empty() && comp != "." && comp != "..") {
      out /= comp;
    }
    comp.clear();
  };
  for (const char ch : nand_path) {
    const auto c = static_cast<unsigned char>(ch);
    if (ch == '/') {
      flush();
    } else if (c < 0x20u || c >= 0x7Fu || std::strchr("<>:\"\\|?*%", ch) != nullptr) {
      char esc[4];
      std::snprintf(esc, sizeof(esc), "%%%02X", c);
      comp += esc;
    } else {
      comp.push_back(ch);
    }
  }
  flush();
  return out;
}

bool WiiHardwareMmio::set_widescreen(bool widescreen) {
  const auto it = m_nand.find("/shared2/sys/SYSCONF");
  if (it == m_nand.end()) {
    return false;
  }
  auto& d = it->second;
  // Item: header byte (type 3 = byte << 5 | name length - 1), "IPL.AR", value byte.
  static constexpr char kName[] = "IPL.AR";
  for (std::size_t i = 1; i + 7u < d.size() && i < 0x3FFCu; ++i) {
    if (d[i - 1u] == ((3u << 5) | 5u) && std::memcmp(&d[i], kName, 6) == 0) {
      d[i + 6u] = widescreen ? 1u : 0u;
      return true;
    }
  }
  return false;
}

std::size_t WiiHardwareMmio::set_nand_root(const std::filesystem::path& root) {
  m_nand_root = root;
  std::error_code ec;
  std::filesystem::create_directories(root, ec);
  // IOS empties /tmp at every boot; it is scratch space, not saved data.
  std::filesystem::remove_all(root / "tmp", ec);
  std::erase_if(m_nand, [](const auto& kv) { return kv.first.rfind("/tmp/", 0) == 0; });
  std::size_t loaded = 0;
  for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
       !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
    // Back to the NAND path: components joined with '/', %XX escapes undone.
    std::string nand;
    for (const auto& part : std::filesystem::relative(it->path(), root, ec)) {
      const std::string raw = part.string();
      nand.push_back('/');
      for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%' && i + 2u < raw.size()) {
          nand.push_back(static_cast<char>(std::strtoul(raw.substr(i + 1u, 2u).c_str(), nullptr, 16)));
          i += 2u;
        } else {
          nand.push_back(raw[i]);
        }
      }
    }
    if (nand.empty() || nand.ends_with(".tmp")) {
      continue;
    }
    if (it->is_directory(ec)) {
      m_nand_dirs.insert(nand);
    } else if (it->is_regular_file(ec)) {
      std::ifstream f(it->path(), std::ios::binary);
      m_nand[nand] = std::vector<std::uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      ++loaded;
    }
  }
  MPT_LOG_INFO(mpt::diag::LogCategory::OS, "NAND: '{}' ({} files on disk)", root.string(), loaded);
  return loaded;
}

void WiiHardwareMmio::nand_sync_file(const std::string& path) {
  const auto it = m_nand.find(path);
  if (m_nand_root.empty() || it == m_nand.end()) {
    return;
  }
  const auto host = nand_host_path(m_nand_root, path);
  std::error_code ec;
  std::filesystem::create_directories(host.parent_path(), ec);
  auto tmp = host;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(it->second.data()), static_cast<std::streamsize>(it->second.size()));
    if (!f) {
      MPT_LOG_WARN(mpt::diag::LogCategory::OS, "NAND: cannot write '{}'", host.string());
      return;
    }
  }
  std::filesystem::rename(tmp, host, ec);
  if (ec) {
    std::filesystem::remove(host, ec);
    std::filesystem::rename(tmp, host, ec);
  }
}

void WiiHardwareMmio::nand_sync_dir(const std::string& path) {
  if (!m_nand_root.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(nand_host_path(m_nand_root, path), ec);
  }
}

void WiiHardwareMmio::nand_sync_remove(const std::string& path) {
  if (!m_nand_root.empty() && path != "/") {
    std::error_code ec;
    std::filesystem::remove_all(nand_host_path(m_nand_root, path), ec);
  }
}

void WiiHardwareMmio::seed_nand_dirs() {
  const std::string data = title_data_dir();
  for (const std::string& d : {std::string("/"), std::string("/tmp"), std::string("/shared2"), std::string("/shared2/sys"),
                              std::string("/shared2/menu"), std::string("/shared2/menu/FaceLib"),
                              std::string("/shared2/wc24"), std::string("/shared2/wc24/mbox"), std::string("/title"),
                              std::string("/title/00000001"), std::string("/title/00000001/00000002"),
                              std::string("/title/00000001/00000002/data"), data.substr(0, 15), data.substr(0, 24),
                              data}) {
    m_nand_dirs.insert(d);
  }
}

namespace {
// A console's system configuration (/shared2/sys/SYSCONF, 16 KiB): "SCv0", u16 item count,
// u16 offsets of each item plus the end of the list, the items, zero padding and "SCed" at 0x3FFC.
// Each item is a header byte (type << 5 | name length - 1), the name and a value (3 = byte,
// 4 = short, 5 = long). The values are a freshly set-up US console: English, 4:3, stereo,
// interlaced 60 Hz, sensor bar above the screen at sensitivity 3, rumble on.
std::vector<std::uint8_t> synthesize_sysconf() {
  struct Item {
    const char* name;
    std::uint8_t type;
    std::uint32_t value;
  };
  static constexpr Item kItems[] = {
      {"IPL.LNG", 3u, 1u}, {"IPL.AR", 3u, 0u},   {"IPL.SND", 3u, 1u},   {"IPL.PGS", 3u, 0u},
      {"IPL.E60", 3u, 1u}, {"BT.BAR", 3u, 1u},   {"BT.SENS", 5u, 3u},   {"BT.MOT", 3u, 1u},
      {"BT.SPKV", 3u, 0x58u}, {"IPL.SSV", 3u, 1u},
  };
  constexpr std::size_t kCount = sizeof(kItems) / sizeof(kItems[0]);
  std::vector<std::uint8_t> d(0x4000u, 0u);
  d[0] = 'S'; d[1] = 'C'; d[2] = 'v'; d[3] = '0';
  d[4] = 0u;
  d[5] = static_cast<std::uint8_t>(kCount);
  std::size_t pos = 6u + (kCount + 1u) * 2u;
  for (std::size_t i = 0; i < kCount; ++i) {
    d[6u + i * 2u] = static_cast<std::uint8_t>(pos >> 8);
    d[7u + i * 2u] = static_cast<std::uint8_t>(pos);
    const std::size_t len = std::strlen(kItems[i].name);
    d[pos++] = static_cast<std::uint8_t>((kItems[i].type << 5) | (len - 1u));
    std::memcpy(&d[pos], kItems[i].name, len);
    pos += len;
    const std::size_t bytes = kItems[i].type == 5u ? 4u : (kItems[i].type == 4u ? 2u : 1u);
    for (std::size_t k = 0; k < bytes; ++k) {
      d[pos++] = static_cast<std::uint8_t>(kItems[i].value >> (8u * (bytes - 1u - k)));
    }
  }
  d[6u + kCount * 2u] = static_cast<std::uint8_t>(pos >> 8);
  d[7u + kCount * 2u] = static_cast<std::uint8_t>(pos);
  d[0x3FFCu] = 'S'; d[0x3FFDu] = 'C'; d[0x3FFEu] = 'e'; d[0x3FFFu] = 'd';
  return d;
}

// setting.txt (/title/00000001/00000002/data): console region/model, obfuscated with the
// rotating-key XOR the system menu uses.
// /shared2/wc24/nwc24msg.cfg (1 KiB, big-endian), as IOS KD writes it on a console whose
// WiiConnect24 was never set up (Dolphin NWC24Config::ResetConfig, GPL-2.0-or-later): 'WcCf',
// version 8, no ID, creation stage 0, e-mail "@wii.com", the five service URLs at 0x7C (0x80 bytes
// each), booting disabled, and at 0x3FC the sum of the first 255 words.
std::vector<std::uint8_t> synthesize_nwc24_config() {
  std::vector<std::uint8_t> d(0x400u, 0u);
  const auto put32 = [&d](std::size_t at, std::uint32_t v) {
    d[at] = static_cast<std::uint8_t>(v >> 24);
    d[at + 1u] = static_cast<std::uint8_t>(v >> 16);
    d[at + 2u] = static_cast<std::uint8_t>(v >> 8);
    d[at + 3u] = static_cast<std::uint8_t>(v);
  };
  put32(0x00u, 0x57634366u); // 'WcCf'
  put32(0x04u, 8u);
  std::memcpy(&d[0x18u], "@wii.com", 8u);
  static constexpr const char* kUrls[5] = {
      "https://amw.wc24.wii.com/cgi-bin/account.cgi", "http://rcw.wc24.wii.com/cgi-bin/check.cgi",
      "http://mtw.wc24.wii.com/cgi-bin/receive.cgi", "http://mtw.wc24.wii.com/cgi-bin/delete.cgi",
      "http://mtw.wc24.wii.com/cgi-bin/send.cgi"};
  for (std::size_t i = 0; i < 5u; ++i) {
    std::memcpy(&d[0x7Cu + i * 0x80u], kUrls[i], std::strlen(kUrls[i]));
  }
  std::uint32_t sum = 0;
  for (std::size_t i = 0; i < 0x3FCu; i += 4u) {
    sum += (static_cast<std::uint32_t>(d[i]) << 24) | (static_cast<std::uint32_t>(d[i + 1u]) << 16) |
           (static_cast<std::uint32_t>(d[i + 2u]) << 8) | d[i + 3u];
  }
  put32(0x3FCu, sum);
  return d;
}

namespace {
void put_be32(std::vector<std::uint8_t>& d, std::size_t at, std::uint32_t v) {
  d[at] = static_cast<std::uint8_t>(v >> 24);
  d[at + 1u] = static_cast<std::uint8_t>(v >> 16);
  d[at + 2u] = static_cast<std::uint8_t>(v >> 8);
  d[at + 3u] = static_cast<std::uint8_t>(v);
}
void put_be16(std::vector<std::uint8_t>& d, std::size_t at, std::uint16_t v) {
  d[at] = static_cast<std::uint8_t>(v >> 8);
  d[at + 1u] = static_cast<std::uint8_t>(v);
}
} // namespace

// Empty WiiConnect24 storage files, layouts from Dolphin (GPL-2.0-or-later):
// The checks are those of the games' NWC24 library (Trilogy menu, NWC24OpenLib): the mail
// lists need 'WcTf', the friend list 'WcFl' version 2, the friend status file 'WcFs' version 2
// (0x800 bytes read), and the download list 1 <= reserved mail count <= max subentries.
// /shared2/wc24/mbox/wc24send.ctl and wc24recv.ctl (Mail/WC24Send.h, MailCommon.h): 16 KiB, a
// 128-byte header ('WcTf', version 4, no mail, 127 entries, file size, next entry id 1 at offset
// 128) and 127 empty 128-byte entries.
std::vector<std::uint8_t> synthesize_wc24_send_list() {
  std::vector<std::uint8_t> d(16384u, 0u);
  put_be32(d, 0x00u, 0x57635466u); // 'WcTf'
  put_be32(d, 0x04u, 4u);          // version
  put_be32(d, 0x08u, 0u);          // number of mail
  put_be32(d, 0x0Cu, 127u);        // total entries
  put_be32(d, 0x10u, 0u);          // total size of messages
  put_be32(d, 0x14u, 16384u);      // file size
  put_be32(d, 0x18u, 1u);          // next entry id
  put_be32(d, 0x1Cu, 128u);        // next entry offset
  return d;
}

// /shared2/wc24/nwc24fl.bin (Mail/WC24FriendList.h): 'WcFl', version, 100 entries, no friends;
// 64-byte header, 100 friend codes, 100 empty 320-byte entries (32864 bytes).
std::vector<std::uint8_t> synthesize_wc24_friend_list() {
  std::vector<std::uint8_t> d(32864u, 0u);
  put_be32(d, 0x00u, 0x5763466Cu); // 'WcFl'
  put_be32(d, 0x04u, 2u);          // version
  put_be32(d, 0x08u, 100u);        // max friend entries
  put_be32(d, 0x0Cu, 0u);          // number of friends
  return d;
}

// /shared2/wc24/mbox/wc24send.mbx and wc24recv.mbx: the mail containers, VFF images (a FAT
// volume behind a 32-byte header; Dolphin VFFUtil.h). NWC24OpenLib only checks they open; no mail
// is ever stored, so this is the header of an empty big-endian volume (64 KiB, 512-byte clusters)
// with zeroed sectors.
std::vector<std::uint8_t> synthesize_wc24_mailbox() {
  constexpr std::uint32_t kVolume = 0x10000u;
  std::vector<std::uint8_t> d(kVolume, 0u);
  d[0] = 'V'; d[1] = 'F'; d[2] = 'F'; d[3] = ' ';
  put_be16(d, 0x04u, 0xFEFFu);     // big-endian volume
  put_be16(d, 0x06u, 0x0100u);
  put_be32(d, 0x08u, kVolume);     // volume size
  put_be16(d, 0x0Cu, 512u / 16u);  // cluster size in 16-byte units
  return d;
}

// /shared2/wc24/nwc24fls.bin: 'WcFs', version 2, no friends' status (the 0x800 bytes the library
// reads).
std::vector<std::uint8_t> synthesize_wc24_friend_status() {
  std::vector<std::uint8_t> d(0x800u, 0u);
  put_be32(d, 0x00u, 0x57634673u); // 'WcFs'
  put_be32(d, 0x04u, 2u);          // version
  return d;
}

// /shared2/wc24/nwc24dl.bin (NWC24DL.h): 'WcDl', version 1, 32 subentries, 120 entries; a
// 128-byte header, 120 16-byte records and 120 512-byte entries, all unused (type 0xFF).
std::vector<std::uint8_t> synthesize_wc24_dl_list() {
  constexpr std::size_t kEntries = 120u;
  constexpr std::size_t kEntryBase = 128u + kEntries * 16u;
  std::vector<std::uint8_t> d(kEntryBase + kEntries * 512u, 0u);
  put_be32(d, 0x00u, 0x5763446Cu); // 'WcDl'
  put_be32(d, 0x04u, 1u);          // version
  put_be16(d, 0x10u, 32u);         // max subentries
  put_be16(d, 0x12u, 8u);          // reserved mail count (1..max subentries)
  put_be16(d, 0x14u, static_cast<std::uint16_t>(kEntries));
  for (std::size_t i = 0; i < kEntries; ++i) {
    const std::size_t e = kEntryBase + i * 512u;
    put_be16(d, e, static_cast<std::uint16_t>(i)); // index
    d[e + 2u] = 0xFFu;                              // type: unused
  }
  return d;
}

std::vector<std::uint8_t> synthesize_setting_txt() {
  static constexpr const char kSettingTxt[] =
      "AREA=USA\r\n"
      "MODEL=RVL-001(USA)\r\n"
      "DVD=0\r\n"
      "MPCH=0x7FFE\r\n"
      "CODE=LU\r\n"
      "SERNO=123456789\r\n"
      "VIDEO=NTSC\r\n"
      "GAME=US\r\n";
  std::vector<std::uint8_t> d(0x100u, 0u);
  std::uint32_t key = 0x73B5DBFAu;
  const std::size_t len = sizeof(kSettingTxt) - 1u;
  for (std::size_t i = 0; i < d.size(); ++i) {
    const std::uint8_t plain = (i < len) ? static_cast<std::uint8_t>(kSettingTxt[i]) : 0u;
    d[i] = static_cast<std::uint8_t>(plain ^ (key & 0xFFu));
    key = (key << 1) | (key >> 31);
  }
  return d;
}

std::string nand_parent(const std::string& p) {
  const auto slash = p.find_last_of('/');
  return slash == 0u || slash == std::string::npos ? std::string("/") : p.substr(0, slash);
}
bool nand_under(const std::string& p, const std::string& dir) {
  return p.size() > dir.size() && p.compare(0, dir.size(), dir) == 0 && (dir == "/" || p[dir.size()] == '/');
}
} // namespace

std::int32_t WiiHardwareMmio::handle_fs_ioctlv(std::uint32_t ioctl, std::uint32_t va, std::uint32_t num_in) {
  const std::uint32_t vec_phys = m_mem->read_u32(va + 24u);
  const std::uint32_t num_io = m_mem->read_u32(va + 20u);
  auto vec = [&](std::uint32_t i, std::uint32_t& len) -> std::uint32_t {
    if (vec_phys == 0u || i >= num_in + num_io) {
      len = 0u;
      return 0u;
    }
    const std::uint32_t p = m_mem->read_u32((vec_phys | 0x80000000u) + i * 8u);
    len = m_mem->read_u32((vec_phys | 0x80000000u) + i * 8u + 4u);
    return p != 0u ? (p | 0x80000000u) : 0u;
  };
  std::uint32_t len = 0;
  const std::uint32_t path_va = vec(0, len);
  const std::string path = path_va != 0u ? WiiOsRuntime::read_guest_cstr(*m_mem, path_va, 64) : std::string{};
  if (m_nand_dirs.count(path) == 0u) {
    return -106; // FS_ENOENT
  }
  // Direct children (files and directories) of `path`.
  std::vector<std::string> names;
  std::uint64_t bytes = 0;
  std::uint32_t inodes = 0;
  auto visit = [&](const std::string& p, std::uint64_t size) {
    if (!nand_under(p, path)) {
      return;
    }
    ++inodes;
    bytes += size;
    if (nand_parent(p) == path) {
      names.push_back(p.substr(p.find_last_of('/') + 1u));
    }
  };
  for (const auto& [p, data] : m_nand) {
    visit(p, data.size());
  }
  for (const auto& d : m_nand_dirs) {
    visit(d, 0u);
  }
  if (ioctl == 0x4u) { // ReadDir: count only (1 in, 1 out) or names (2 in: path, max; 2 out: names, count)
    if (num_in >= 2u) {
      std::uint32_t max_len = 0, names_len = 0, count_len = 0;
      const std::uint32_t max_va = vec(1, max_len);
      const std::uint32_t names_va = vec(num_in, names_len);
      const std::uint32_t count_va = vec(num_in + 1u, count_len);
      const std::uint32_t max = max_va != 0u ? m_mem->read_u32(max_va) : 0u;
      std::uint32_t n = 0, off = 0;
      for (const auto& name : names) {
        if (n >= max || off + name.size() + 1u > names_len) {
          break;
        }
        m_mem->write_bytes(names_va + off, reinterpret_cast<const std::uint8_t*>(name.c_str()), name.size() + 1u);
        off += static_cast<std::uint32_t>(name.size() + 1u);
        ++n;
      }
      if (count_va != 0u) {
        m_mem->write_u32(count_va, n);
      }
    } else {
      std::uint32_t count_len = 0;
      const std::uint32_t count_va = vec(num_in, count_len);
      if (count_va != 0u) {
        m_mem->write_u32(count_va, static_cast<std::uint32_t>(names.size()));
      }
    }
    MPT_LOG_INFO(mpt::diag::LogCategory::OS, "ISFS ReadDir '{}' -> {} entries", path, names.size());
    return 0;
  }
  if (ioctl == 0xCu) { // GetUsage: out u32 clusters (16 KiB), u32 inodes
    std::uint32_t l0 = 0, l1 = 0;
    const std::uint32_t clusters_va = vec(num_in, l0);
    const std::uint32_t inodes_va = vec(num_in + 1u, l1);
    if (clusters_va != 0u) {
      m_mem->write_u32(clusters_va, static_cast<std::uint32_t>((bytes + 0x3FFFu) / 0x4000u));
    }
    if (inodes_va != 0u) {
      m_mem->write_u32(inodes_va, inodes);
    }
    return 0;
  }
  return 0;
}

std::int32_t WiiHardwareMmio::handle_es_ioctlv(std::uint32_t ioctl, std::uint32_t va, std::uint32_t num_in) {
  const std::uint32_t vec_phys = m_mem->read_u32(va + 24u);
  const std::uint32_t num_io = m_mem->read_u32(va + 20u);
  auto vec = [&](std::uint32_t i, std::uint32_t& len) -> std::uint32_t {
    if (vec_phys == 0u || i >= num_in + num_io) {
      len = 0u;
      return 0u;
    }
    const std::uint32_t p = m_mem->read_u32((vec_phys | 0x80000000u) + i * 8u);
    len = m_mem->read_u32((vec_phys | 0x80000000u) + i * 8u + 4u);
    return p != 0u ? (p | 0x80000000u) : 0u;
  };
  std::uint32_t len = 0;
  if (ioctl == 0x20u) { // GetTitleID: out u64
    const std::uint32_t out = vec(num_in, len);
    if (out != 0u && len >= 8u) {
      m_mem->write_u32(out, static_cast<std::uint32_t>(title_id() >> 32));
      m_mem->write_u32(out + 4u, static_cast<std::uint32_t>(title_id()));
    }
    return 0;
  }
  if (ioctl == 0x1Du) { // GetTitleDir: in u64 title id, out char[30]
    const std::uint32_t in = vec(0, len);
    const std::uint32_t out = vec(num_in, len);
    std::uint64_t tid = title_id();
    if (in != 0u) {
      tid = (static_cast<std::uint64_t>(m_mem->read_u32(in)) << 32) | m_mem->read_u32(in + 4u);
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "/title/%08x/%08x/data", static_cast<std::uint32_t>(tid >> 32),
                  static_cast<std::uint32_t>(tid));
    if (out != 0u && len >= sizeof(buf) - 2u) {
      m_mem->write_bytes(out, reinterpret_cast<const std::uint8_t*>(buf), std::min<std::uint32_t>(len, 30u));
    }
    MPT_LOG_INFO(mpt::diag::LogCategory::OS, "ES GetTitleDir -> '{}'", buf);
    return 0;
  }
  return 0; // ticket views, consumption: zero-filled outputs (no limits)
}

void WiiHardwareMmio::set_disc_backend(std::span<const std::uint8_t> disc_header,
                                       DiscReadCallback read_cb) {
  m_disc_header.assign(disc_header.begin(), disc_header.end());
  seed_nand_dirs();
  m_disc_read_cb = std::move(read_cb);
}

MmioStats WiiHardwareMmio::stats() const noexcept {
  return MmioStats{m_reads,
                   m_writes,
                   m_wgp_bytes,
                   m_ipc_requests,
                   m_vi_retraces,
                   m_di_reads,
                   m_di_bytes_read,
                   m_regs.size()};
}

void WiiHardwareMmio::trigger_vi_retrace_irq() {
  constexpr std::uint32_t kViDiAddrs[4] = {0xCC002030u, 0xCC002034u, 0xCC002038u, 0xCC00203Cu};
  bool fired = false;
  for (std::uint32_t reg_addr : kViDiAddrs) {
    std::uint32_t& di = m_regs[reg_addr];
    if ((di & 0x10000000u) != 0u) {
      di |= 0x80000000u; // VI_DI active interrupt bit (15 in big-endian u16)
      fired = true;
    }
  }
  if (fired) {
    ++m_vi_retraces;
    m_pending_irqs |= (1u << 24);
  }
}

void WiiHardwareMmio::push_dsp_mail(std::uint32_t mail, bool raise_dspint) {
  mail |= 0x80000000u;
  if ((m_regs[kDspMailFromDsp] & 0x80000000u) != 0u) {
    // Mailbox still full: the mail (and its DSPINT) is delivered once the CPU reads the current one.
    m_dsp_out_mail.emplace_back(mail, raise_dspint);
    return;
  }
  m_regs[kDspMailFromDsp] = mail;
  raise_dsp_mail_int(raise_dspint);
}

void WiiHardwareMmio::raise_dsp_mail_int(bool raise_dspint) {
  if (raise_dspint) {
    std::uint32_t& csr = m_regs[kDspCsr];
    csr |= kDspCsrDspInt;
    if ((csr & kDspCsrDspIntMask) != 0u) {
      m_pending_irqs |= (1u << kIrqDspDsp);
    }
  }
}

void WiiHardwareMmio::trigger_pe_finish_irq() {
  std::uint32_t& sr_word = m_regs[0xCC001008u];
  sr_word |= 0x00000008u; // PE_SR FINISH status (bit 3)
  if ((sr_word & 0x00000002u) != 0u) { // PE_SR FINISH enable (bit 1)
    m_pending_irqs |= (1u << 19); // __OS_INTERRUPT_PI_PE_FINISH (0x13)
  }
}

void WiiHardwareMmio::trigger_pe_token_irq(std::uint16_t token, bool raise_irq) {
  m_regs[0xCC00100Cu] = (m_regs[0xCC00100Cu] & 0xFFFF0000u) | token;
  if (raise_irq) {
    std::uint32_t& sr_word = m_regs[0xCC001008u];
    sr_word |= 0x00000004u; // PE_SR TOKEN status (bit 2)
    if ((sr_word & 0x00000001u) != 0u) { // PE_SR TOKEN enable (bit 0)
      m_pending_irqs |= (1u << 18); // __OS_INTERRUPT_PI_PE_TOKEN (0x12)
    }
  }
}

void WiiHardwareMmio::advance_cpu_fifo(std::uint32_t bytes) {
  const std::uint32_t base = m_regs[kPiFifoBase] & kFifoAddrMask;
  const std::uint32_t end = m_regs[kPiFifoEnd] & kFifoAddrMask;
  // Based on Dolphin Source/Core/Core/HW/GPFifo.cpp UpdateGatherPipe (GPL-2.0-or-later): the burst
  // just written sat at the write pointer; at the end (the FIFO's last burst) it returns to the base.
  std::uint32_t wp = m_regs[kPiFifoWp] & kFifoAddrMask;
  std::uint32_t wrap = m_regs[kPiFifoWp] & kPiFifoWrapBit;
  if (wp == end && end > base) {
    wp = base;
    wrap ^= kPiFifoWrapBit; // WRAP toggles each time the pointer returns to the base
  } else {
    wp += bytes;
  }
  m_regs[kPiFifoWp] = wrap | wp;
  check_cp_breakpoint();
}

void WiiHardwareMmio::check_cp_breakpoint() {
  std::uint32_t& sr_cr = m_regs[kCpSrCr];
  const std::uint32_t cr = sr_cr & 0xFFFFu;
  if ((cr & kCpCrBpEnable) == 0u || ((sr_cr >> 16) & kCpSrBreakpoint) != 0u) {
    return;
  }
  const std::uint32_t bp_word = m_regs[kCpBp];
  const std::uint32_t bp = (((bp_word & 0xFFFFu) << 16) | (bp_word >> 16)) & kFifoAddrMask;
  if (bp != (m_regs[kPiFifoWp] & kFifoAddrMask)) {
    return;
  }
  // The GP read pointer (== write pointer) reached the breakpoint.
  ++m_cp_breakpoints;
  sr_cr |= static_cast<std::uint32_t>(kCpSrBreakpoint) << 16;
  if ((cr & kCpCrBpIntEnable) != 0u) {
    m_pending_irqs |= (1u << kIrqPiCp);
  }
}

void WiiHardwareMmio::advance_audio(std::uint64_t tb, std::uint32_t tb_hz) {
  if (!m_ai_dma_active || tb_hz == 0u) {
    return;
  }
  const std::uint32_t blocks = m_regs[kAiDmaControl] & 0x7FFFu;
  if (blocks == 0u) {
    return;
  }
  const std::uint32_t bytes = blocks * 32u;
  // AI_CR bit 6 (AIDFR) selects the DMA sample rate: set = 32 kHz, clear = 48 kHz.
  const std::uint64_t rate = (m_regs[kAiCr] & 0x40u) != 0u ? 32000u : 48000u;
  const std::uint64_t period = std::max<std::uint64_t>(1u, static_cast<std::uint64_t>(bytes / 4u) * tb_hz / rate);
  if (m_ai_next_tb != 0u && tb < m_ai_next_tb) {
    return;
  }
  // A long gap (guest stalled or TB jump) restarts pacing instead of replaying a burst of blocks.
  m_ai_next_tb = (m_ai_next_tb == 0u || tb - m_ai_next_tb > 8u * period) ? tb + period : m_ai_next_tb + period;
  ++m_ai_dma_blocks;
  const std::uint32_t dma_addr = (m_regs[0xCC005030u] & 0x1FFFFFE0u) | 0x80000000u;
  if (m_ai_dma_cb) {
    m_ai_dma_cb(dma_addr, bytes);
  }
  std::uint32_t& csr = m_regs[kDspCsr];
  csr |= kDspCsrAidInt;
  if ((csr & kDspCsrAidIntMask) != 0u) {
    m_pending_irqs |= (1u << kIrqDspAi);
  }
}

void WiiHardwareMmio::dispatch_pending_irqs(const RuntimeDispatcher& disp,
                                            PpcContext& ctx,
                                            mpt::mem::GuestMemory& mem) {
  for (int iter = 0; iter < 16 && m_pending_irqs != 0u && !disp.is_halted(); ++iter) {
    const std::uint32_t irq = static_cast<std::uint32_t>(std::countr_zero(m_pending_irqs));
    m_pending_irqs &= ~(1u << irq);

    const std::uint32_t handler_va = mem.read_u32(0x80003040u + irq * 4u);
    if (handler_va == 0u) {
      continue;
    }

    const PpcContext saved = ctx;
    ctx.msr &= ~0x8000u;
    ctx.gpr[1] = (ctx.gpr[1] - 64u) & ~15u;
    ctx.gpr[3] = irq;
    const std::uint32_t cur_ctx = mem.read_u32(0x800000D4u);
    ctx.gpr[4] = (cur_ctx != 0u) ? cur_ctx : 0x80002800u;
    ctx.lr = 0x80003000u;

    disp.call(handler_va, ctx, mem);
    ctx = saved;
  }
}

void WiiHardwareMmio::handle_ipc_submit(std::uint32_t& ctrl_reg) {
  if (!m_mem) {
    ctrl_reg |= 0x02u;
    return;
  }
  ++m_ipc_requests;
  const std::uint32_t phys = m_regs[0xCD000000u];
  const std::uint32_t va = phys | 0x80000000u;
  const std::uint32_t cmd = m_mem->read_u32(va + 0u);
  const std::int32_t fd = static_cast<std::int32_t>(m_mem->read_u32(va + 8u));
  const std::uint32_t arg0 = m_mem->read_u32(va + 12u);
  const std::uint32_t arg1 = m_mem->read_u32(va + 16u);

  std::int32_t result = 0;
  bool send_reply = true;
  DiscTransfer disc_transfer;

  switch (cmd) {
  case 1u: { // IOS_OPEN
    const std::uint32_t path_va = (arg0 != 0u) ? (arg0 | 0x80000000u) : 0u;
    const std::string path =
        (path_va != 0u) ? WiiOsRuntime::read_guest_cstr(*m_mem, path_va, 128) : std::string{};
    if (path == "/dev/usb/oh1/57e/305") {
      result = -6; // IPC_ENOENT
      MPT_LOG_INFO(mpt::diag::LogCategory::OS, "IPC OPEN '{}' -> IPC_ENOENT (-6)", path);
      break;
    }
    const bool is_device = path.rfind("/dev/", 0) == 0;
    const auto nand_it = is_device ? m_nand.end() : m_nand.find(path);
    if (!is_device && nand_it == m_nand.end()) {
      // NAND files exist once seeded (system files) or created by the guest.
      result = -106; // FS_ENOENT
      MPT_LOG_INFO(mpt::diag::LogCategory::OS, "IPC OPEN '{}' -> FS_ENOENT (-106)", path);
      break;
    }
    // IOS hands out the lowest free descriptor (the SDK opens and closes some devices, such as
    // /dev/net/kd/request, for every call).
    std::int32_t new_fd = 1;
    while (m_ios_fds.contains(new_fd)) {
      ++new_fd;
    }
    m_next_ios_fd = std::max(m_next_ios_fd, new_fd + 1);
    VirtualFile vf{};
    vf.path = path;
    if (nand_it != m_nand.end()) {
      vf.data = nand_it->second;
    }
    m_ios_fds.emplace(new_fd, std::move(vf));
    result = new_fd;
    // The SDK reopens some devices (/dev/net/kd/request) on every call, many times a second:
    // device opens go to the debug level, NAND file opens stay visible.
    if (is_device) {
      MPT_LOG_DEBUG(mpt::diag::LogCategory::OS, "IPC OPEN '{}' -> fd={}", path, new_fd);
    } else {
      MPT_LOG_INFO(mpt::diag::LogCategory::OS, "IPC OPEN '{}' -> fd={}", path, new_fd);
    }
    break;
  }
  case 2u: { // IOS_CLOSE
    if (const auto cit = m_ios_fds.find(fd); cit != m_ios_fds.end() && cit->second.dirty) {
      nand_sync_file(cit->second.path);
    }
    m_ios_fds.erase(fd);
    result = 0;
    MPT_LOG_DEBUG(mpt::diag::LogCategory::OS, "IPC CLOSE fd={} ({} open)", fd, m_ios_fds.size());
    break;
  }
  case 3u: { // IOS_READ: arg0=buf_phys, arg1=len
    auto it = m_ios_fds.find(fd);
    if (it == m_ios_fds.end() || it->second.data.empty() || arg0 == 0u) {
      result = 0;
      break;
    }
    auto& vf = it->second;
    const std::uint32_t avail =
        (vf.pos < vf.data.size()) ? static_cast<std::uint32_t>(vf.data.size() - vf.pos) : 0u;
    const std::uint32_t n = (arg1 < avail) ? arg1 : avail;
    if (n > 0u) {
      m_mem->write_bytes(arg0 | 0x80000000u, vf.data.data() + vf.pos, n);
      vf.pos += n;
    }
    result = static_cast<std::int32_t>(n);
    break;
  }
  case 4u: { // IOS_WRITE: arg0=buf_phys, arg1=len
    auto it = m_ios_fds.find(fd);
    if (it == m_ios_fds.end()) {
      result = -4;
      break;
    }
    auto& vf = it->second;
    if (arg0 != 0u && arg1 != 0u && vf.path.rfind("/dev/", 0) != 0) {
      if (vf.data.size() < static_cast<std::size_t>(vf.pos) + arg1) {
        vf.data.resize(static_cast<std::size_t>(vf.pos) + arg1, 0u);
      }
      m_mem->read_bytes(arg0 | 0x80000000u, vf.data.data() + vf.pos, arg1);
      vf.pos += arg1;
      m_nand[vf.path] = vf.data;
      vf.dirty = true;
      ++m_nand_writes;
    }
    result = static_cast<std::int32_t>(arg1);
    break;
  }
  case 5u: { // IOS_SEEK: arg0=offset, arg1=origin
    auto it = m_ios_fds.find(fd);
    if (it == m_ios_fds.end()) {
      result = -4;
      break;
    }
    auto& vf = it->second;
    const std::int64_t off = static_cast<std::int32_t>(arg0);
    std::int64_t next_pos = static_cast<std::int64_t>(vf.pos);
    if (arg1 == 0u) next_pos = off;
    else if (arg1 == 1u) next_pos += off;
    else if (arg1 == 2u) next_pos = static_cast<std::int64_t>(vf.data.size()) + off;
    if (next_pos < 0) next_pos = 0;
    if (next_pos > static_cast<std::int64_t>(vf.data.size())) {
      next_pos = static_cast<std::int64_t>(vf.data.size());
    }
    vf.pos = static_cast<std::uint32_t>(next_pos);
    result = static_cast<std::int32_t>(vf.pos);
    break;
  }
  case 6u:   // IOS_IOCTL
  case 7u: { // IOS_IOCTLV
    const auto it = m_ios_fds.find(fd);
    const std::string dev = (it != m_ios_fds.end()) ? it->second.path : std::string("<unknown>");
    // Debug level: games poll /dev/di and /dev/net/kd every frame, and each log line is an
    // unbuffered write on the guest thread.
    MPT_LOG_DEBUG(mpt::diag::LogCategory::OS,
                 "IPC {} fd={} ('{}') ioctl=0x{:X}",
                 (cmd == 6u ? "IOCTL" : "IOCTLV"), fd, dev, arg0);
    if (dev == "/dev/stm/eventhook" && arg0 == 0x1000u) {
      // Eventhook blocks until Power/Reset event; only acknowledge X1 submission (Y2), do not reply (Y1).
      send_reply = false;
    } else if (cmd == 6u && (dev == "/dev/net/kd/request" || dev == "/dev/net/kd/time")) {
      // KD (WiiConnect24) answers in the first word of the output buffer: the NWC24 library reads
      // its result there, not in the IPC return value. Write NWC24_OK (0) for every request, as
      // Dolphin's NetKDRequest does for the scheduler and mail requests (nothing is ever sent or
      // received), instead of relying on the buffer already holding 0; /dev/net/kd/time also
      // reports OK without changing the clock. (The games call the scheduler suspend/resume
      // pair, ioctls 2 and 3, around their disc reads: that traffic is normal.)
      const std::uint32_t out_phys = m_mem->read_u32(va + 24u);
      const std::uint32_t out_len = m_mem->read_u32(va + 28u);
      if (out_phys != 0u && out_len >= 4u) {
        m_mem->write_u32(out_phys | 0x80000000u, 0u);
      }
      result = 0;
    } else if (dev == "/dev/di") {
      std::uint32_t in_va = 0;
      std::uint32_t in_len = 0;
      std::uint32_t out_va = 0;
      std::uint32_t out_len = 0;
      if (cmd == 6u) {
        const std::uint32_t in_phys = arg1;
        in_len = m_mem->read_u32(va + 20u);
        const std::uint32_t out_phys = m_mem->read_u32(va + 24u);
        out_len = m_mem->read_u32(va + 28u);
        in_va = (in_phys != 0u) ? (in_phys | 0x80000000u) : 0u;
        out_va = (out_phys != 0u) ? (out_phys | 0x80000000u) : 0u;
      } else {
        const std::uint32_t num_in = arg1;
        const std::uint32_t num_io = m_mem->read_u32(va + 20u);
        const std::uint32_t vec_phys = m_mem->read_u32(va + 24u);
        if (vec_phys != 0u) {
          const std::uint32_t vec_va = vec_phys | 0x80000000u;
          if (num_in > 0u) {
            const std::uint32_t p = m_mem->read_u32(vec_va);
            in_len = m_mem->read_u32(vec_va + 4u);
            in_va = (p != 0u) ? (p | 0x80000000u) : 0u;
          }
          if (num_io > 0u) {
            const std::uint32_t io_base = vec_va + num_in * 8u;
            const std::uint32_t p = m_mem->read_u32(io_base);
            out_len = m_mem->read_u32(io_base + 4u);
            out_va = (p != 0u) ? (p | 0x80000000u) : 0u;
          }
        }
      }

      result = 1; // DI_RETURN_SUCCESS
      switch (arg0) {
      case 0x12u: { // DVDLowInquiry
        if (out_va != 0u && out_len > 0u) {
          std::vector<std::uint8_t> info(out_len, 0u);
          if (info.size() >= 8u) {
            info[0] = 0x00u; info[1] = 0x00u; // Revision
            info[2] = 0x00u; info[3] = 0x02u; // Device code
            info[4] = 0x20u; info[5] = 0x07u; info[6] = 0x02u; info[7] = 0x13u; // Release date
          }
          m_mem->write_bytes(out_va, info.data(), info.size());
        }
        break;
      }
      case 0x70u: { // DVDLowReadDiskID
        if (out_va != 0u && out_len > 0u) {
          std::vector<std::uint8_t> id(out_len, 0u);
          const std::size_t copy_n = std::min<std::size_t>(out_len, m_disc_header.size());
          if (copy_n > 0u) {
            std::copy_n(m_disc_header.begin(), copy_n, id.begin());
          }
          m_mem->write_bytes(out_va, id.data(), id.size());
        }
        break;
      }
      case 0x71u: // DVDLowRead
      case 0xA8u: // DVDLowRead (alt)
      case 0x8Du: { // DVDLowUnencryptedRead
        if (out_va != 0u && out_len > 0u && in_va != 0u && in_len >= 12u) {
          const std::uint32_t req_len = m_mem->read_u32(in_va + 4u);
          const std::uint64_t byte_off = static_cast<std::uint64_t>(m_mem->read_u32(in_va + 8u)) << 2;
          const std::uint32_t n = std::min(req_len, out_len);
          if (arg0 == 0x8Du && byte_off >= 0x50000ULL) {
            m_di_last_error = 0x00052100u; // LBA_OUT_OF_RANGE (Error #001 probe)
            result = 2;                    // DI_RETURN_ERROR
            MPT_LOG_DEBUG(mpt::diag::LogCategory::Disc,
                          "/dev/di unencrypted read out-of-range off=0x{:X} len=0x{:X} -> LBA_OUT_OF_RANGE",
                          byte_off, n);
            break;
          }
          disc_transfer = {byte_off, out_va, n, arg0};
        }
        break;
      }
      case 0xA4u: // DVDLowReportKey
        m_di_last_error = 0x00052000u; // INVALID_COMMAND
        result = 2;                    // DI_RETURN_ERROR
        break;
      case 0x7Au: // DVDLowGetCoverRegister (DICVR): bit 0 = cover open, bit 2 = cover IRQ
        if (out_va != 0u && out_len >= 4u) {
          m_mem->write_u32(out_va, 0u); // closed, no pending cover interrupt
        }
        break;
      case 0x88u: // DVDLowGetCoverStatus: 1 = no disc, 2 = disc inserted
        if (out_va != 0u && out_len >= 4u) {
          m_mem->write_u32(out_va, 2u);
        }
        break;
      case 0xE0u: // DVDLowRequestError
        if (out_va != 0u && out_len >= 4u) {
          m_mem->write_u32(out_va, m_di_last_error);
        }
        m_di_last_error = 0u;
        break;
      case 0x95u: // DVDLowGetStatusRegister (DISR): no error / transfer interrupts pending
        if (out_va != 0u && out_len >= 4u) {
          m_mem->write_u32(out_va, 0u);
        }
        break;
      case 0x86u: // DVDLowClearCoverInterrupt
        break;
      default:
        MPT_LOG_FIRST(mpt::diag::LogCategory::Disc, mpt::diag::LogLevel::Warn, "di_unknown_ioctl", arg0,
                      "/dev/di ioctl 0x{:X} not modelled (returns success, output untouched)", arg0);
        break;
      }
    } else if (dev == "/dev/fs" && cmd == 7u) {
      result = handle_fs_ioctlv(arg0, va, arg1);
    } else if (dev == "/dev/es" && cmd == 7u) {
      result = handle_es_ioctlv(arg0, va, arg1);
    } else if (dev == "/dev/fs" && cmd == 6u) {
      // ISFS management ioctls on the in-memory NAND.
      const std::uint32_t in_phys = arg1;
      const std::uint32_t in_va = in_phys != 0u ? (in_phys | 0x80000000u) : 0u;
      auto path_at = [&](std::uint32_t off) {
        return in_va != 0u ? WiiOsRuntime::read_guest_cstr(*m_mem, in_va + off, 64) : std::string{};
      };
      result = 0;
      const std::uint32_t out_phys = m_mem->read_u32(va + 24u);
      const std::uint32_t out_len = m_mem->read_u32(va + 28u);
      const std::uint32_t out_va = out_phys != 0u ? (out_phys | 0x80000000u) : 0u;
      if (arg0 == 0x9u || arg0 == 0x3u) { // CreateFile / CreateDir: {u32 owner, u16 group, char path[64], perms...}
        const std::string p = path_at(6u);
        if (m_nand.count(p) != 0u || m_nand_dirs.count(p) != 0u) {
          result = -105; // FS_EEXIST
        } else if (m_nand_dirs.count(nand_parent(p)) == 0u) {
          result = -106; // parent directory missing
        } else if (arg0 == 0x3u) {
          m_nand_dirs.insert(p);
          nand_sync_dir(p);
        } else {
          m_nand[p] = {};
          nand_sync_file(p);
        }
        MPT_LOG_INFO(mpt::diag::LogCategory::OS, "ISFS {} '{}' -> {}", arg0 == 0x3u ? "CreateDir" : "CreateFile", p,
                     result);
      } else if (arg0 == 0x6u) { // GetAttr: in char path[64]; out {u32 owner, u16 group, char path[64], u8 perms[3], u8 attr}
        const std::string p = path_at(0u);
        if (m_nand.count(p) == 0u && m_nand_dirs.count(p) == 0u) {
          result = -106;
        } else if (out_va != 0u && out_len >= 0x4Au) {
          std::vector<std::uint8_t> attr(0x4Au, 0u);
          attr[4] = m_disc_header.size() >= 6u ? m_disc_header[4] : 0u; // group: maker code
          attr[5] = m_disc_header.size() >= 6u ? m_disc_header[5] : 0u;
          std::copy_n(p.begin(), std::min<std::size_t>(p.size(), 63u), attr.begin() + 6);
          attr[0x46] = 3u; // owner: read/write
          attr[0x47] = 3u;
          attr[0x48] = 3u;
          m_mem->write_bytes(out_va, attr.data(), attr.size());
        }
        MPT_LOG_INFO(mpt::diag::LogCategory::OS, "ISFS GetAttr '{}' -> {}", p, result);
      } else if (arg0 == 0x2u) { // GetStats: out 7 u32 {block size, free, used, bad, reserved, free inodes, used inodes}
        if (out_va != 0u && out_len >= 0x1Cu) {
          const std::uint32_t stats[7] = {0x4000u, 0x8000u, 0x0400u, 0u, 0u, 0x4000u, 0x0100u};
          for (std::uint32_t k = 0; k < 7u; ++k) {
            m_mem->write_u32(out_va + k * 4u, stats[k]);
          }
        }
      } else if (arg0 == 0x7u) { // Delete: char path[64]
        const std::string p = path_at(0u);
        if (m_nand.erase(p) != 0u) {
          nand_sync_remove(p);
          result = 0;
        } else if (p != "/" && m_nand_dirs.erase(p) != 0u) {
          std::erase_if(m_nand, [&](const auto& kv) { return nand_under(kv.first, p); });
          std::erase_if(m_nand_dirs, [&](const std::string& d) { return nand_under(d, p); });
          nand_sync_remove(p);
          result = 0;
        } else {
          result = -106;
        }
        MPT_LOG_INFO(mpt::diag::LogCategory::OS, "ISFS Delete '{}' -> {}", p, result);
      } else if (arg0 == 0x8u) { // Rename: char from[64], char to[64]
        const std::string from = path_at(0u);
        const std::string to = path_at(64u);
        const auto src = m_nand.find(from);
        if (src == m_nand.end()) {
          result = -106;
        } else {
          std::vector<std::uint8_t> data = std::move(src->second);
          m_nand.erase(src);
          m_nand[to] = std::move(data);
          nand_sync_remove(from);
          nand_sync_file(to);
        }
        MPT_LOG_INFO(mpt::diag::LogCategory::OS, "ISFS Rename '{}' -> '{}' -> {}", from, to, result);
      }
    } else if (cmd == 6u && arg0 == 11u && it != m_ios_fds.end()) {
      // ISFS_IOCTL_GETFILESTATS: out_buf @ arg3 (min 8 bytes): {u32 size, u32 pos}
      const std::uint32_t out_phys = m_mem->read_u32(va + 24u);
      const std::uint32_t out_len = m_mem->read_u32(va + 28u);
      if (out_phys != 0u && out_len >= 8u) {
        const std::uint32_t out_va = out_phys | 0x80000000u;
        m_mem->write_u32(out_va + 0u, static_cast<std::uint32_t>(it->second.data.size()));
        m_mem->write_u32(out_va + 4u, it->second.pos);
      }
      result = 0;
    } else {
      result = 0;
    }
    break;
  }
  default:
    MPT_LOG_WARN(mpt::diag::LogCategory::OS, "IPC unknown cmd={} fd={}", cmd, fd);
    result = 0;
    break;
  }

  if (send_reply) {
    IpcReply reply{phys, m_ipc_round};
    if (disc_transfer.ioctl != 0u) {
      // DVDReadAsync callers may park their thread after submitting the command. The
      // drive completes the transfer later, allowing the callback to wake that thread.
      reply.ready_ns = ipc_now_ns() + kDiReadCommandNs +
                       1'000'000'000u * static_cast<std::uint64_t>(disc_transfer.length) / kDiBufferedBytesPerSecond;
      reply.command = cmd;
      reply.disc = disc_transfer;
    } else {
      m_mem->write_u32(va + 0u, 8u); // IPC_REPLY
      m_mem->write_u32(va + 4u, static_cast<std::uint32_t>(result));
      m_mem->write_u32(va + 8u, cmd); // orig_cmd expected by __IpcReplyHandler
    }
    m_ipc_replies.push_back(reply);
  }
  ctrl_reg |= 0x02u; // Y2: request accepted
  m_pending_irqs |= (1u << 27);
}

void WiiHardwareMmio::finish_disc_transfer(const DiscTransfer& transfer) {
  std::vector<std::uint8_t> buf(transfer.length, 0u);
  bool ok = false;
  if (transfer.ioctl == 0x8Du) {
    if (transfer.offset < m_disc_header.size()) {
      const std::size_t offset = static_cast<std::size_t>(transfer.offset);
      const std::size_t bytes = std::min(buf.size(), m_disc_header.size() - offset);
      std::copy_n(m_disc_header.data() + offset, bytes, buf.data());
    }
    ok = true;
  } else if (m_disc_read_cb) {
    ok = m_disc_read_cb(transfer.offset, buf.data(), transfer.length);
  }
  m_mem->write_bytes(transfer.address, buf.data(), buf.size());
  if (ok) {
    ++m_di_reads;
    m_di_bytes_read += transfer.length;
    m_di_last_error = 0u;
    MPT_LOG_DEBUG(mpt::diag::LogCategory::Disc, "/dev/di read complete ioctl=0x{:X} off=0x{:X} len=0x{:X}",
                  transfer.ioctl, transfer.offset, transfer.length);
  } else {
    MPT_LOG_WARN(mpt::diag::LogCategory::Disc, "/dev/di read ioctl=0x{:X} off=0x{:X} len=0x{:X} had no backing data",
                 transfer.ioctl, transfer.offset, transfer.length);
  }
}

void WiiHardwareMmio::deliver_ipc_reply() {
  std::uint32_t& ctrl = m_regs[0xCD000004u];
  if (m_ipc_replies.empty() || (ctrl & 0x04u) != 0u) {
    return; // nothing queued, or the previous reply has not been acknowledged yet
  }
  const IpcReply& reply = m_ipc_replies.front();
  if (reply.disc.ioctl != 0u) {
    if (ipc_now_ns() < reply.ready_ns) {
      return;
    }
    finish_disc_transfer(reply.disc);
    const std::uint32_t va = reply.phys | 0x80000000u;
    m_mem->write_u32(va, 8u); // IPC_REPLY
    m_mem->write_u32(va + 4u, 1u); // DI_RETURN_SUCCESS
    m_mem->write_u32(va + 8u, reply.command);
  }
  m_regs[0xCD000008u] = reply.phys; // IPC_ARMMSG
  m_ipc_replies.pop_front();
  m_ipc_poll_reads = 0;
  ctrl |= 0x04u; // Y1
  m_pending_irqs |= (1u << 27);
}

void WiiHardwareMmio::advance_ipc() {
  ++m_ipc_round;
  m_ipc_simulated_ns += 50'000u;
  if (!m_ipc_replies.empty() && m_ipc_replies.front().round + kIpcReplyRounds <= m_ipc_round) {
    deliver_ipc_reply();
  }
}

std::uint32_t WiiHardwareMmio::compute_word_read(std::uint32_t aligned_addr) {
  switch (aligned_addr) {
  case 0xCC00202Cu: { // VI_VCOUNT (upper 16) + VI_HCOUNT (lower 16)
    // Only advance every 16 reads so back-to-back __VIGetCurrentPosition reads agree cleanly.
    ++m_vi_read_div;
    if ((m_vi_read_div & 15u) == 0u) {
      m_vi_halfline = (m_vi_halfline + 1u) % 525u;
      m_vi_hcount = (m_vi_hcount + 47u) % 858u;
    }
    return (m_vi_halfline << 16) | m_vi_hcount;
  }
  case 0xCC00302Cu:
    return 0x246500B1u; // PI_CHIPID (Wii Hollywood)
  case 0xCC005000u:
    // Outbound DSP CPU->DSP mailbox: MSB bit 31 = busy -> always return 0 (ready)
    return m_regs[aligned_addr] & 0x7FFFFFFFu;
  case 0xCC005008u:
    // DSP_CSR (0xCC00500A): never stuck in reset/DMA busy (bits 0, 10 clear),
    // and ARINT/DSP-ready bit 5 (0x0020) set when DSP init checks it.
    return (m_regs[aligned_addr] & ~0x00000401u) | 0x00000020u;
  case 0xCC00680Cu:
  case 0xCC006820u:
  case 0xCC006834u:
  case 0xCD00680Cu:
  case 0xCD006820u:
  case 0xCD006834u:
    // EXI channel CR (Flipper 0xCC0068xx or Wii Hollywood 0xCD0068xx): TSTART (bit 0) always complete
    return m_regs[aligned_addr] & ~1u;
  case kAiScnt: {
    // AI_SCNT advances while AI_CR.PSTAT (bit 0) is playing, so __AI_SRC_INIT calibration
    // loops observe a moving sample counter. Raise AIINT when it crosses AI_IT if enabled.
    std::uint32_t& scnt = m_regs[kAiScnt];
    if ((m_regs[kAiCr] & 0x1u) != 0u) {
      scnt = (scnt + 1u) & 0x7FFFFFFFu;
      std::uint32_t& cr = m_regs[kAiCr];
      if (scnt == (m_regs[kAiIt] & 0x7FFFFFFFu) && (cr & 0x10u) != 0u) {
        cr |= 0x08u; // AIINT
        if ((cr & 0x04u) != 0u) {
          m_pending_irqs |= (1u << kIrqAiAi);
        }
      }
    }
    return scnt;
  }
  case 0xCD000004u:
    m_ipc_simulated_ns += 1'000u; // deterministic polling also advances the device clock
    if (!m_ipc_replies.empty() && ++m_ipc_poll_reads >= kIpcReplyPollReads) {
      deliver_ipc_reply();
    }
    return m_regs[aligned_addr];
  case 0xCD800064u:
    return 0x00000021u;
  default:
    return m_regs[aligned_addr];
  }
}

std::uint32_t WiiHardwareMmio::read_register(std::uint32_t addr, std::uint32_t size) {
  ++m_reads;
  const std::uint32_t aligned = canonical_ai_addr(addr & ~3u);
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Debug,
                "mmio_read", aligned,
                "First MMIO read at 0x{:08X} (size={})", addr, size);
  const std::uint32_t word = compute_word_read(aligned);
  if (aligned == kDspMailFromDsp && (size == 4u || (addr & 2u) != 0u) &&
      (word & 0x80000000u) != 0u) {
    // Reading the low half of the DSP->CPU mailbox consumes the mail; refill from the queue.
    if (!m_dsp_out_mail.empty()) {
      const auto [next_mail, raise] = m_dsp_out_mail.front();
      m_dsp_out_mail.pop_front();
      m_regs[kDspMailFromDsp] = next_mail;
      raise_dsp_mail_int(raise);
    } else {
      m_regs[kDspMailFromDsp] &= 0x7FFFFFFFu;
    }
  }
  return extract_be_lane(word, addr, size);
}

void WiiHardwareMmio::write_register(std::uint32_t addr, std::uint32_t size, std::uint32_t value) {
  ++m_writes;
  if (addr >= 0xCC008000u && addr <= 0xCC00800Fu) {
    m_wgp_bytes += size;
    MPT_LOG_FIRST(mpt::diag::LogCategory::GX, mpt::diag::LogLevel::Debug,
                  "wgp_write", 0, "First GX Write Gather Pipe write (size={})", size);
    // CP_CR bit 4 links the CPU FIFO to the GP. GXBeginDisplayList points the CPU FIFO at the
    // list buffer and unlinks it: the commands are only stored (and run later through CALL_DL,
    // usually with a vertex format set by the caller), so they must not reach the GP now.
    const bool linked = (m_regs[kCpSrCr] & kCpCrGpLinkEnable) != 0u;
    m_gp_link_seen = m_gp_link_seen || linked;
    if (linked || !m_gp_link_seen) {
      if (m_wgp_cb) {
        m_wgp_cb(size, value);
      }
    } else {
      m_wgp_unlinked_bytes += size;
    }
    // The gather pipe stores 32-byte bursts at the CPU FIFO write pointer; the HLE GP consumes
    // commands as they are written, so its read pointer always equals the write pointer.
    for (std::uint32_t k = 0; k < size && k < 4u; ++k) {
      m_wgp_buf[m_wgp_burst++] = static_cast<std::uint8_t>(value >> (8u * (size - 1u - k)));
      if (m_wgp_burst == 32u) {
        m_wgp_burst = 0u;
        // Every burst lands at the write pointer, wherever it points: GXRedirectWriteGatherPipe
        // points it (base 0, end 0x04000000) at a RAM buffer that the CPU then fills through the
        // pipe, e.g. skinned vertices.
        const std::uint32_t wp = m_regs[kPiFifoWp] & kFifoAddrMask;
        if (m_mem != nullptr && wp != 0u) {
          m_mem->write_bytes(wp | 0x80000000u, m_wgp_buf.data(), m_wgp_buf.size());
        }
        advance_cpu_fifo(32u);
      }
    }
    return;
  }

  const std::uint32_t aligned = canonical_ai_addr(addr & ~3u);
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Debug,
                "mmio_write", aligned,
                "First MMIO write at 0x{:08X} = 0x{:X} (size={})", addr, value, size);

  std::uint32_t updated = insert_be_lane(m_regs[aligned], addr, size, value);
  if (aligned == kPiFifoWp) {
    // The SDK moves the write pointer only right after resetting the gather pipe through WPAR
    // (SPR 921: GXRedirectWriteGatherPipe, GXRestoreWriteGatherPipe, GXSetCPUFifo), which drops a
    // partial burst; bursts then start at the new pointer.
    m_wgp_burst = 0u;
  }
  if (aligned == 0xCC005020u) {
    // Writing ARDMA length starts DSP boot microcode -> DSP replies in DSP->CPU mailbox (0xCC005004).
    m_regs[0xCC005004u] = 0x8071FEEDu;
  } else if (aligned == kDspMailToDsp && (size == 4u || (addr & 2u) != 0u)) {
    // Low-half write commits a CPU->DSP mail. Model the DSP ROM task loader: after the
    // 0x80F3D001 "start at init vector" command and its vector word, the booted task replies
    // DSP_INIT (0xDCD10000) with DSPINT so __DSPHandler runs the task's init callback.
    const std::uint32_t mail = updated;
    if (++m_dsp_cpu_mails <= 64u) {
      MPT_LOG_DEBUG(mpt::diag::LogCategory::Audio, "CPU->DSP mail #{} 0x{:08X}", m_dsp_cpu_mails, mail);
    }
    if (m_dsp_last_cpu_mail == kDspBootInitVectorCmd) {
      ++m_dsp_tasks_booted;
      MPT_LOG_INFO(mpt::diag::LogCategory::Audio,
                   "DSP task boot (init vector 0x{:04X}) -> DSP_INIT mail 0x{:08X}",
                   mail & 0xFFFFu, kDspMailTaskInit);
      push_dsp_mail(kDspMailTaskInit, true);
    }
    else if (m_dsp_tasks_booted != 0u && m_mem != nullptr && mail != kDspBootInitVectorCmd) {
      // Mail for the running task: the AX microcode HLE (command lists, resume requests).
      m_ax_replies.clear();
      m_ax.handle_mail(mail, *m_mem, m_ax_replies);
      for (const std::uint32_t reply : m_ax_replies) {
        push_dsp_mail(reply, true);
      }
    }
    m_dsp_last_cpu_mail = mail;
    updated &= 0x7FFFFFFFu; // the HLE DSP consumes mail instantly (never busy)
  } else if (aligned == kDspCsr && (size == 4u || (addr & 2u) != 0u)) {
    // DSP_CSR interrupt status bits (AIDINT, DSPINT) are write-1-to-clear.
    constexpr std::uint32_t kW1c = kDspCsrAidInt | kDspCsrDspInt;
    const std::uint32_t prev = m_regs[kDspCsr];
    updated = (updated & ~kW1c) | (prev & kW1c & ~(updated & kW1c));
    if ((prev & kDspCsrHalt) != 0u && (updated & kDspCsrHalt) == 0u) {
      // Releasing HALT starts the DSP IROM, which greets the CPU with 0x8071FEED.
      m_dsp_out_mail.clear();
      m_regs[kDspMailFromDsp] = kDspMailRomReady;
    }
  } else if (aligned == 0xCC005034u && (size == 4u || (addr & 3u) == 2u)) {
    // AI_DMA_CONTROL_LEN (0xCC005036): bit 15 = DMA enable, lower 15 bits = 32B block count.
    // While enabled the AI replays the programmed block, raising AIDINT as each block starts
    // (paced on guest time by advance_audio).
    const bool enable = (updated & 0x8000u) != 0u;
    if (enable && !m_ai_dma_active) {
      m_ai_next_tb = 0; // first block starts at the next audio tick
    }
    m_ai_dma_active = enable;
  }
  if (aligned == 0xCC001008u && (size == 4u || (addr & 3u) == 2u)) {
    const std::uint16_t old_sr = static_cast<std::uint16_t>(m_regs[0xCC001008u] & 0xFFFFu);
    const std::uint16_t v16 = static_cast<std::uint16_t>(updated & 0xFFFFu);
    const std::uint16_t new_sr =
        static_cast<std::uint16_t>((old_sr & ~(v16 & 0x000Cu) & 0x000Cu) | (v16 & 0x0003u));
    updated = (updated & 0xFFFF0000u) | new_sr;
  } else if (aligned == kCpSrCr && (size == 4u || (addr & 2u) != 0u)) {
    // CP_CR: disabling the breakpoint clears its status.
    if ((updated & kCpCrBpEnable) == 0u) {
      updated &= ~(static_cast<std::uint32_t>(kCpSrBreakpoint) << 16);
    }
    m_regs[aligned] = updated;
    check_cp_breakpoint();
    return;
  } else if (aligned == kCpBp) {
    m_regs[aligned] = updated;
    check_cp_breakpoint();
    return;
  } else if (aligned == kAiCr) {
    // AI_CR: AIINT (bit 3) is write-1-to-clear; SCRESET (bit 5) zeroes AI_SCNT and self-clears.
    const std::uint32_t prev = m_regs[kAiCr];
    std::uint32_t next = updated & ~0x28u;
    next |= prev & 0x08u & ~(updated & 0x08u);
    if ((updated & 0x20u) != 0u) {
      m_regs[kAiScnt] = 0u;
    }
    updated = next;
  } else if (aligned == 0xCC00680Cu || aligned == 0xCC006820u || aligned == 0xCC006834u ||
      aligned == 0xCD00680Cu || aligned == 0xCD006820u || aligned == 0xCD006834u) {
    updated &= ~1u; // EXI TSTART auto-completes immediately
  } else if (aligned == 0xCD000004u) {
    // IPC_PPCCTRL: IY1 (0x10) and IY2 (0x20) are R/W enable bits; Y2 (0x02) and Y1 (0x04) are W1C;
    // writing X1 (0x01) submits the IPC request staged in IPC_PPCMSG (0xCD000000).
    const std::uint32_t prev = m_regs[0xCD000004u];
    const std::uint32_t mask_bits = updated & 0x30u;
    const std::uint32_t remaining_y = prev & 0x06u & ~(updated & 0x06u);
    std::uint32_t next_ctrl = mask_bits | remaining_y;
    if ((updated & 0x01u) != 0u) {
      handle_ipc_submit(next_ctrl);
    }
    updated = next_ctrl;
  }
  m_regs[aligned] = updated;
}

} // namespace mpt::rt
