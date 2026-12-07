#include "test_harness.hpp"
#include "mpt/disc/dol_image.hpp"
#include "mpt/gx/gx_fifo.hpp"
#include "mpt/memory/endian.hpp"
#include "mpt/memory/guest_memory.hpp"
#include "mpt/recomp/analyzer.hpp"
#include "mpt/recomp/emitter.hpp"
#include "mpt/recomp/ppc_decode.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/os_hle.hpp"
#include "mpt/runtime/ppc_context.hpp"
#include "mpt/runtime/ppc_helpers.hpp"
#include "mpt/runtime/sdk_hle.hpp"
#include "mpt/runtime/wii_mmio.hpp"

#include <bit>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <vector>

namespace {

std::uint32_t gqr_pack(std::uint32_t ld_type,
                       std::uint32_t ld_scale,
                       std::uint32_t st_type,
                       std::uint32_t st_scale) {
  return ((ld_scale & 0x3Fu) << 24) | ((ld_type & 0x7u) << 16) |
         ((st_scale & 0x3Fu) << 8) | (st_type & 0x7u);
}

void dummy_fn_a(mpt::rt::PpcContext& ctx, mpt::mem::GuestMemory&) {
  ctx.gpr[3] = 0x1111u;
}

void dummy_fn_b(mpt::rt::PpcContext& ctx, mpt::mem::GuestMemory&) {
  ctx.gpr[3] = 0x2222u;
}

void dummy_fn_hle(mpt::rt::PpcContext& ctx, mpt::mem::GuestMemory&) {
  ctx.gpr[3] = 0x9999u;
}

} // namespace

MPT_TEST(ppc_rotate_and_shift_helpers) {
  mpt::rt::PpcContext ctx;

  // rlwinm r3, r4, 4, 28, 31 -> extract top nibble rotated to low nibble bits 28..31
  MPT_CHECK_EQ(mpt::rt::rlwinm(0xA0000000u, 4u, 28u, 31u), 0x0000000Au);
  // rlwinm r3, r4, 8, 24, 27 -> extract top nibble rotated to bits 24..27
  MPT_CHECK_EQ(mpt::rt::rlwinm(0xA0000000u, 8u, 24u, 27u), 0x000000A0u);
  // wraparound mask (mb > me): bits 0..3 and 28..31 (0xF000000F)
  MPT_CHECK_EQ(mpt::rt::rlwinm(0x12345678u, 0u, 28u, 3u), 0x10000008u);
  // rlwimi
  MPT_CHECK_EQ(mpt::rt::rlwimi(0x00FF0000u, 0x0000ABCDu, 8u, 16u, 23u), 0x00FFCD00u);

  // sraw_u32 carry behavior
  const std::uint32_t neg_even = mpt::rt::sraw_u32(ctx, static_cast<std::uint32_t>(-8), 2u);
  MPT_CHECK_EQ(neg_even, static_cast<std::uint32_t>(-2));
  MPT_CHECK(!mpt::rt::xer_ca(ctx));

  const std::uint32_t neg_odd = mpt::rt::sraw_u32(ctx, static_cast<std::uint32_t>(-7), 2u);
  MPT_CHECK_EQ(neg_odd, static_cast<std::uint32_t>(-2));
  MPT_CHECK(mpt::rt::xer_ca(ctx));

  const std::uint32_t neg_big = mpt::rt::sraw_u32(ctx, 0x80000000u, 40u);
  MPT_CHECK_EQ(neg_big, 0xFFFFFFFFu);
  MPT_CHECK(mpt::rt::xer_ca(ctx));

  MPT_CHECK_EQ(mpt::rt::mulhw_u32(0x80000000u, 0x00000002u), 0xFFFFFFFFu);
  MPT_CHECK_EQ(mpt::rt::mulhwu_u32(0x80000000u, 0x00000002u), 0x00000001u);
  MPT_CHECK_EQ(mpt::rt::divw_u32(static_cast<std::uint32_t>(-20), 4u),
               static_cast<std::uint32_t>(-5));
  MPT_CHECK_EQ(mpt::rt::divw_u32(10u, 0u), 0u);
  MPT_CHECK_EQ(mpt::rt::divwu_u32(20u, 0u), 0u);
  MPT_CHECK_EQ(mpt::rt::cntlzw_u32(0u), 32u);
  MPT_CHECK_EQ(mpt::rt::cntlzw_u32(0x00100000u), 11u);
}

MPT_TEST(ppc_cr_helpers) {
  mpt::rt::PpcContext ctx;
  ctx.xer = 0x80000000u; // SO=1 sticky

  mpt::rt::cr_set_s32(ctx, 0u, -5, 10);
  MPT_CHECK_EQ(mpt::rt::cr_get_field(ctx, 0u), 0x9u); // LT + SO

  mpt::rt::cr_set_u32(ctx, 2u, 0xFFFFFFFFu, 1u);
  MPT_CHECK_EQ(mpt::rt::cr_get_field(ctx, 2u), 0x5u); // GT + SO

  mpt::rt::cr_set_f64(ctx, 1u, std::numeric_limits<double>::quiet_NaN(), 1.0);
  MPT_CHECK_EQ(mpt::rt::cr_get_field(ctx, 1u), 0x1u); // Unordered

  mpt::rt::cr_set_f64(ctx, 3u, -0.0, 0.0);
  MPT_CHECK_EQ(mpt::rt::cr_get_field(ctx, 3u), 0x2u); // EQ
}

MPT_TEST(ppc_psq_quantize_roundtrips) {
  mpt::rt::PpcContext ctx;
  mpt::mem::GuestMemory mem;
  const std::uint32_t addr = 0x80100000u;

  // Type 0: F32 unscaled, W=0 pair
  ctx.gqr[0] = gqr_pack(0u, 0u, 0u, 0u);
  ctx.fpr[1].set_ps(3.5, -7.25);
  mpt::rt::psq_store(ctx, mem, 1u, addr, false, 0u);
  ctx.fpr[2].set_ps(0.0, 0.0);
  mpt::rt::psq_load(ctx, mem, 2u, addr, false, 0u);
  MPT_CHECK_NEAR(static_cast<float>(ctx.fpr[2].ps0), 3.5f, 1e-6f);
  MPT_CHECK_NEAR(static_cast<float>(ctx.fpr[2].ps1), -7.25f, 1e-6f);

  // Type 4: U8 with scale=+8 (stores v*256, loads u8*2^-8) + W=1
  ctx.gqr[1] = gqr_pack(4u, 8u, 4u, 8u);
  ctx.fpr[3].set_ps(0.5, 99.0);
  mpt::rt::psq_store(ctx, mem, 3u, addr + 16u, true, 1u);
  MPT_CHECK_EQ(mem.read_u8(addr + 16u), 128u);
  mpt::rt::psq_load(ctx, mem, 4u, addr + 16u, true, 1u);
  MPT_CHECK_NEAR(static_cast<float>(ctx.fpr[4].ps0), 0.5f, 1e-6f);
  MPT_CHECK_NEAR(static_cast<float>(ctx.fpr[4].ps1), 1.0f, 1e-6f);

  // Type 6: S8 unscaled, pair
  ctx.gqr[2] = gqr_pack(6u, 0u, 6u, 0u);
  ctx.fpr[5].set_ps(-42.0, 127.0);
  mpt::rt::psq_store(ctx, mem, 5u, addr + 32u, false, 2u);
  mpt::rt::psq_load(ctx, mem, 6u, addr + 32u, false, 2u);
  MPT_CHECK_NEAR(static_cast<float>(ctx.fpr[6].ps0), -42.0f, 1e-5f);
  MPT_CHECK_NEAR(static_cast<float>(ctx.fpr[6].ps1), 127.0f, 1e-5f);

  // Type 5: U16 with negative scale=-2 (6-bit 0x3E -> store divides by 4, load multiplies by 4)
  ctx.gqr[3] = gqr_pack(5u, 0x3Eu, 5u, 0x3Eu);
  ctx.fpr[7].set_ps(400.0, 1024.0);
  mpt::rt::psq_store(ctx, mem, 7u, addr + 48u, false, 3u);
  MPT_CHECK_EQ(mem.read_u16(addr + 48u), 100u);
  MPT_CHECK_EQ(mem.read_u16(addr + 50u), 256u);
  mpt::rt::psq_load(ctx, mem, 8u, addr + 48u, false, 3u);
  MPT_CHECK_NEAR(static_cast<float>(ctx.fpr[8].ps0), 400.0f, 1e-4f);
  MPT_CHECK_NEAR(static_cast<float>(ctx.fpr[8].ps1), 1024.0f, 1e-4f);

  // Type 7: S16 with scale=+7
  ctx.gqr[4] = gqr_pack(7u, 7u, 7u, 7u);
  ctx.fpr[9].set_ps(-12.5, 3.25);
  mpt::rt::psq_store(ctx, mem, 9u, addr + 64u, false, 4u);
  mpt::rt::psq_load(ctx, mem, 10u, addr + 64u, false, 4u);
  MPT_CHECK_NEAR(static_cast<float>(ctx.fpr[10].ps0), -12.5f, 1e-3f);
  MPT_CHECK_NEAR(static_cast<float>(ctx.fpr[10].ps1), 3.25f, 1e-3f);
}

MPT_TEST(runtime_dispatcher_and_os_hle) {
  mpt::rt::RuntimeDispatcher disp;
  mpt::mem::GuestMemory mem;
  mpt::rt::PpcContext ctx;

  const std::array<mpt::rt::GuestFunctionEntry, 2> table = {{
      {0x80003100u, &dummy_fn_a},
      {0x90001000u, &dummy_fn_b},
  }};
  disp.register_module_table(table);
  MPT_CHECK_EQ(disp.registered_count(), 2u);

  MPT_CHECK(disp.call(0x80003100u, ctx, mem));
  MPT_CHECK_EQ(ctx.gpr[3], 0x1111u);
  MPT_CHECK(disp.call(0x90001000u, ctx, mem));
  MPT_CHECK_EQ(ctx.gpr[3], 0x2222u);
  MPT_CHECK(!disp.call(0x80004000u, ctx, mem));

  disp.register_hle_override(0x80003100u, &dummy_fn_hle);
  MPT_CHECK(disp.call(0x80003100u, ctx, mem));
  MPT_CHECK_EQ(ctx.gpr[3], 0x9999u);

  mpt::rt::WiiOsRuntime os;
  os.init_boot_memory(mem, "R3ME01", 0x80900000u, 0x90000800u);
  os.init_context_defaults(ctx, 0x800060A4u, 0x817FFF00u);
  MPT_CHECK_EQ(ctx.pc, 0x800060A4u);
  MPT_CHECK_EQ(ctx.gpr[1], 0x817FFF00u);
  MPT_CHECK_EQ(mem.read_u32(0x80000030u), 0x80900000u);
  MPT_CHECK_EQ(mem.read_u32(0x80003130u), 0x933E0000u);
  MPT_CHECK_EQ(mem.read_u32(0x80003134u), 0x93400000u);
  MPT_CHECK_EQ(mem.read_u32(0x80003140u), 0x0038161Eu);
  MPT_CHECK_EQ(mpt::rt::WiiOsRuntime::read_guest_cstr(mem, 0x80000000u, 8), "R3ME01");

  const std::uint32_t a1 = os.alloc_mem1_bump(17u, 32u);
  const std::uint32_t a2 = os.alloc_mem1_bump(64u, 32u);
  MPT_CHECK_EQ(a1, 0x80900000u);
  MPT_CHECK_EQ(a2, 0x80900020u);
}

MPT_TEST(ppc_decoder_representative_insns) {
  // addi r3, r4, -16 -> (14<<26)|(3<<21)|(4<<16)|0xFFF0
  const auto addi = mpt::recomp::decode_ppc(0x3864FFF0u);
  MPT_CHECK(addi.op == mpt::recomp::PpcOp::Addi);
  MPT_CHECK_EQ(addi.rd, 3u);
  MPT_CHECK_EQ(addi.ra, 4u);
  MPT_CHECK_EQ(addi.simm, -16);

  // blr -> 0x4E800020
  const auto blr = mpt::recomp::decode_ppc(0x4E800020u);
  MPT_CHECK(blr.op == mpt::recomp::PpcOp::Bclr);
  MPT_CHECK_EQ(blr.bo, 20u);
  MPT_CHECK(!blr.lk);

  // bl +0x10 -> 0x48000011
  const auto bl = mpt::recomp::decode_ppc(0x48000011u);
  MPT_CHECK(bl.op == mpt::recomp::PpcOp::B);
  MPT_CHECK(bl.lk);
  MPT_CHECK_EQ(bl.li, 0x10);

  // psq_l f2, 8(r4), w=1, i=0 -> 0xE0448008
  const auto psql = mpt::recomp::decode_ppc(0xE0448008u);
  MPT_CHECK(psql.op == mpt::recomp::PpcOp::PsqL);
  MPT_CHECK_EQ(psql.rd, 2u);
  MPT_CHECK_EQ(psql.ra, 4u);
  MPT_CHECK(psql.ps_w);
  MPT_CHECK_EQ(psql.ps_i, 0u);
  MPT_CHECK_EQ(psql.simm, 8);

  // ps_madd f0, f4, f3, f0 (0x100400FA from rs5fe_p 0x80390268: xo5=29)
  const auto psmadd = mpt::recomp::decode_ppc(0x100400FAu);
  MPT_CHECK(psmadd.op == mpt::recomp::PpcOp::PsMadd);

  // ps_madds1 (0x1024085E from rs5fe_p 0x80390288: xo5=15)
  const auto psmadds1 = mpt::recomp::decode_ppc(0x1024085Eu);
  MPT_CHECK(psmadds1.op == mpt::recomp::PpcOp::PsMadds1);

  // ps_mul (0x100400B2 from rs5fe_p 0x80390254: xo5=25)
  const auto psmul = mpt::recomp::decode_ppc(0x100400B2u);
  MPT_CHECK(psmul.op == mpt::recomp::PpcOp::PsMul);
}

MPT_TEST(recomp_analyze_and_emit_synthetic_dol) {
  std::vector<std::uint8_t> dol_bytes(0x120, 0);
  // text0: offset=0x100, addr=0x80003100, size=0x18 (6 words)
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x90, 0x18u);
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u); // entry

  // fn_80003100: mflr r0; stwu r1,-16(r1); bl +0x10 (to 0x80003110); addi r1,r1,16; mtlr r0; blr
  // Wait: that's 6 instructions at 0x3100..0x3114; let's do 4 words + 2 words:
  // 0x80003100: bl +0x10 (to 0x80003110) -> 0x48000011
  // 0x80003104: addi r3, r3, 1 -> 0x38630001
  // 0x80003108: blr -> 0x4E800020
  // 0x8000310C: 0x00000000 (padding)
  // 0x80003110: li r3, 41 -> 0x38600029
  // 0x80003114: blr -> 0x4E800020
  mpt::mem::write_be32(dol_bytes.data() + 0x100, 0x48000011u);
  mpt::mem::write_be32(dol_bytes.data() + 0x104, 0x38630001u);
  mpt::mem::write_be32(dol_bytes.data() + 0x108, 0x4E800020u);
  mpt::mem::write_be32(dol_bytes.data() + 0x10C, 0x00000000u);
  mpt::mem::write_be32(dol_bytes.data() + 0x110, 0x38600029u);
  mpt::mem::write_be32(dol_bytes.data() + 0x114, 0x4E800020u);

  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));

  const auto analysis = mpt::recomp::analyze_dol(dol, dol_bytes);
  MPT_CHECK_EQ(analysis.census.total_words, 6u);
  MPT_CHECK_EQ(analysis.census.unknown_words, 0u);
  MPT_CHECK(analysis.find_function(0x80003100u) != nullptr);
  MPT_CHECK(analysis.find_function(0x80003110u) != nullptr);

  const auto tmp_dir = std::filesystem::temp_directory_path() / "mpt_unit_recomp_emit";
  std::filesystem::remove_all(tmp_dir);

  mpt::recomp::EmitOptions opts;
  opts.module_prefix = "unit_test_mod";
  opts.output_dir = tmp_dir;
  opts.functions_per_chunk = 16;

  mpt::recomp::EmitStats stats;
  MPT_CHECK(mpt::recomp::emit_cpp_module(analysis, opts, stats, &err));
  MPT_CHECK_EQ(stats.emitted_functions, 2u);
  MPT_CHECK_EQ(stats.fallback_insns, 0u);
  MPT_CHECK(std::filesystem::exists(tmp_dir / "unit_test_mod_decls.hpp"));
  MPT_CHECK(std::filesystem::exists(tmp_dir / "unit_test_mod_000.cpp"));
  MPT_CHECK(std::filesystem::exists(tmp_dir / "unit_test_mod_table.cpp"));

  std::filesystem::remove_all(tmp_dir);
}

MPT_TEST(ppc_timebase_advances) {
  mpt::rt::PpcContext ctx{};
  MPT_CHECK_EQ(mpt::rt::ppc_read_tbl(ctx), 64u);
  MPT_CHECK_EQ(mpt::rt::ppc_read_tbl(ctx), 128u);

  ctx.tbl = 0xFFFFFFE0u;
  ctx.tbu = 1u;
  MPT_CHECK_EQ(mpt::rt::ppc_read_tbu(ctx), 2u);
  MPT_CHECK_EQ(ctx.tbl, 0x00000020u);
}

namespace {
mpt::rt::RuntimeDispatcher* g_budget_test_disp = nullptr;

void test_loop_guest_fn(mpt::rt::PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  g_budget_test_disp->call(0x80004000u, ctx, mem);
}

void test_halt_guest_fn(mpt::rt::PpcContext&, mpt::mem::GuestMemory&) {
  g_budget_test_disp->halt_now("custom_stop");
}
} // namespace

MPT_TEST(runtime_dispatcher_budget_halt_and_trace) {
  mpt::mem::GuestMemory mem;
  mpt::rt::RuntimeDispatcher disp;
  mpt::rt::PpcContext ctx{};
  g_budget_test_disp = &disp;

  disp.register_function(0x80004000u, &test_loop_guest_fn);
  disp.set_call_budget(5u);
  disp.set_trace_enabled(true);
  disp.reset_run_state();

  disp.run(0x80004000u, ctx, mem);
  MPT_CHECK(disp.is_halted());
  MPT_CHECK_EQ(disp.total_calls(), 6u);
  const auto trace = disp.recent_trace();
  MPT_CHECK(!trace.empty());
  MPT_CHECK_EQ(trace.front(), 0x80004000u);

  disp.set_call_budget(0u);
  disp.register_hle_override(0x80004010u, &test_halt_guest_fn);
  disp.reset_run_state();
  disp.run(0x80004010u, ctx, mem);
  MPT_CHECK(disp.is_halted());
  MPT_CHECK_EQ(disp.halt_reason(), std::string("custom_stop"));

  g_budget_test_disp = nullptr;
}

MPT_TEST(wii_hardware_mmio_registers_and_wgp) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> wgp_writes;
  mmio.set_wgp_callback([&](std::uint32_t size, std::uint32_t value) {
    wgp_writes.emplace_back(size, value);
  });
  mmio.attach(mem);

  MPT_CHECK_EQ(mem.read_u32(0xCC00302Cu), 0x246500B1u);
  MPT_CHECK_EQ(mem.read_u32(0xCD800064u), 0x21u);

  const std::uint32_t v0 = mem.read_u32(0xCC00202Cu) >> 16;
  const std::uint32_t v1 = mem.read_u32(0xCC00202Cu) >> 16;
  MPT_CHECK_EQ(v1, v0); // Back-to-back read remains stable for __VIGetCurrentPosition sync
  std::uint32_t v_later = v1;
  for (int i = 0; i < 16; ++i) {
    v_later = mem.read_u32(0xCC00202Cu) >> 16;
  }
  MPT_CHECK(v_later > v0);

  mem.write_u32(0xCD00680Cu, 0x00000031u);
  MPT_CHECK_EQ(mem.read_u32(0xCD00680Cu), 0x00000030u);

  mem.write_u32(0xCC005020u, 0x20u);
  MPT_CHECK_EQ(mem.read_u32(0xCC005004u), 0x8071FEEDu);
  mem.write_u16(0xCC005000u, 0u);
  MPT_CHECK_EQ(mem.read_u32(0xCC005004u), 0u);

  mem.write_u64(0xCC008000u, 0x1122334455667788ull);
  MPT_CHECK_EQ(wgp_writes.size(), 2u);
  MPT_CHECK_EQ(wgp_writes[0].first, 4u);
  MPT_CHECK_EQ(wgp_writes[0].second, 0x11223344u);
  MPT_CHECK_EQ(wgp_writes[1].first, 4u);
  MPT_CHECK_EQ(wgp_writes[1].second, 0x55667788u);
  MPT_CHECK_EQ(mmio.stats().wgp_bytes, 8u);
}

MPT_TEST(sdk_hle_printf_and_ios_fds) {
  mpt::rt::SdkHleManager sdk;
  const std::int32_t fd = sdk.ios_open("/dev/fs");
  MPT_CHECK_EQ(fd, 1);
  MPT_CHECK_EQ(sdk.ios_fd_path(fd), std::string_view("/dev/fs"));
  MPT_CHECK_EQ(sdk.ios_close(fd), 0);
  MPT_CHECK_EQ(sdk.ios_close(fd), -4);

  mpt::mem::GuestMemory mem;
  mpt::rt::PpcContext ctx{};
  const std::uint32_t fmt_addr = 0x80100000u;
  const std::uint32_t name_addr = 0x80100100u;
  const char fmt[] = "%s=%d (0x%04X)";
  const char name[] = "IOS";
  mem.write_bytes(fmt_addr, fmt, sizeof(fmt));
  mem.write_bytes(name_addr, name, sizeof(name));

  ctx.gpr[4] = name_addr;
  ctx.gpr[5] = static_cast<std::uint32_t>(-42);
  ctx.gpr[6] = 0x00ABu;

  const std::string formatted = mpt::rt::SdkHleManager::format_guest_printf(ctx, mem, fmt_addr, 4u);
  MPT_CHECK_EQ(formatted, std::string("IOS=-42 (0x00AB)"));
}

MPT_TEST(recomp_ctors_tailcall_and_bctr_switch_recovery) {
  // DOL with .text0 @ 0x80003100 (0x38 bytes) and .data0 @ 0x80010000 (0x0C bytes).
  std::vector<std::uint8_t> dol_bytes(0x144, 0);
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);       // text0 offset
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);  // text0 addr
  mpt::mem::write_be32(dol_bytes.data() + 0x90, 0x38u);        // text0 size
  mpt::mem::write_be32(dol_bytes.data() + 0x1C, 0x138u);       // data0 offset
  mpt::mem::write_be32(dol_bytes.data() + 0x64, 0x80010000u);  // data0 addr
  mpt::mem::write_be32(dol_bytes.data() + 0xAC, 0x0Cu);        // data0 size
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);  // entry

  // .text0:
  // 0x80003100: bl  0x8000310C (0x4800000D)
  // 0x80003104: bl  0x80003118 (0x48000015)
  // 0x80003108: bl  0x80003120 (0x48000019)
  // 0x8000310C: b   0x80003118 (0x4800000C) -> tail call to known fn 0x80003118
  // 0x80003110: li  r3, 99     (0x38600063) -> .data0 ctor entry preceded by tail-call `b`
  // 0x80003114: blr            (0x4E800020)
  // 0x80003118: li  r3, 7      (0x38600007) -> shared helper
  // 0x8000311C: blr            (0x4E800020)
  // 0x80003120: nop            (0x60000000) -> switch fn entry
  // 0x80003124: bctr           (0x4E800420)
  // 0x80003128: li  r3, 10     (0x3860000A) -> switch case 0
  // 0x8000312C: b   0x80003134 (0x48000008) -> local switch-break `b` (NOT function start)
  // 0x80003130: li  r3, 20     (0x38600014) -> switch case 1
  // 0x80003134: blr            (0x4E800020)
  mpt::mem::write_be32(dol_bytes.data() + 0x100, 0x4800000Du);
  mpt::mem::write_be32(dol_bytes.data() + 0x104, 0x48000015u);
  mpt::mem::write_be32(dol_bytes.data() + 0x108, 0x48000019u);
  mpt::mem::write_be32(dol_bytes.data() + 0x10C, 0x4800000Cu);
  mpt::mem::write_be32(dol_bytes.data() + 0x110, 0x38600063u);
  mpt::mem::write_be32(dol_bytes.data() + 0x114, 0x4E800020u);
  mpt::mem::write_be32(dol_bytes.data() + 0x118, 0x38600007u);
  mpt::mem::write_be32(dol_bytes.data() + 0x11C, 0x4E800020u);
  mpt::mem::write_be32(dol_bytes.data() + 0x120, 0x60000000u);
  mpt::mem::write_be32(dol_bytes.data() + 0x124, 0x4E800420u);
  mpt::mem::write_be32(dol_bytes.data() + 0x128, 0x3860000Au);
  mpt::mem::write_be32(dol_bytes.data() + 0x12C, 0x48000008u);
  mpt::mem::write_be32(dol_bytes.data() + 0x130, 0x38600014u);
  mpt::mem::write_be32(dol_bytes.data() + 0x134, 0x4E800020u);

  // .data0 pointers: ctor 0x80003110 + switch cases 0x80003128, 0x80003130
  mpt::mem::write_be32(dol_bytes.data() + 0x138, 0x80003110u);
  mpt::mem::write_be32(dol_bytes.data() + 0x13C, 0x80003128u);
  mpt::mem::write_be32(dol_bytes.data() + 0x140, 0x80003130u);

  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));

  const auto analysis = mpt::recomp::analyze_dol(dol, dol_bytes);
  // .ctors pointer preceded by tail-call `b` must be recovered as a separate function.
  MPT_CHECK(analysis.find_function(0x80003110u) != nullptr);
  // Switch cases must NOT split fn_80003120; they must populate switch_targets.
  MPT_CHECK(analysis.find_function(0x80003128u) == nullptr);
  MPT_CHECK(analysis.find_function(0x80003130u) == nullptr);
  const auto* sw_fn = analysis.find_function(0x80003120u);
  MPT_CHECK(sw_fn != nullptr);
  MPT_CHECK_EQ(sw_fn->switch_targets.size(), 2u);
  MPT_CHECK_EQ(sw_fn->switch_targets[0], 0x80003128u);
  MPT_CHECK_EQ(sw_fn->switch_targets[1], 0x80003130u);

  const auto tmp_dir = std::filesystem::temp_directory_path() / "mpt_unit_recomp_switch";
  std::filesystem::remove_all(tmp_dir);
  mpt::recomp::EmitOptions opts;
  opts.module_prefix = "unit_switch_mod";
  opts.output_dir = tmp_dir;
  opts.functions_per_chunk = 32;
  mpt::recomp::EmitStats stats;
  MPT_CHECK(mpt::recomp::emit_cpp_module(analysis, opts, stats, &err));

  std::string generated;
  {
    std::FILE* f = std::fopen((tmp_dir / "unit_switch_mod_000.cpp").string().c_str(), "rb");
    MPT_CHECK(f != nullptr);
    char buf[4096]{};
    const std::size_t n = std::fread(buf, 1, sizeof(buf), f);
    std::fclose(f);
    generated.assign(buf, n);
  }
  MPT_CHECK(generated.find("switch (ctx.ctr & ~3u)") != std::string::npos);
  MPT_CHECK(generated.find("case 0x80003128u: goto L_80003128;") != std::string::npos);
  MPT_CHECK(generated.find("case 0x80003130u: goto L_80003130;") != std::string::npos);
  std::filesystem::remove_all(tmp_dir);
}

MPT_TEST(recomp_emits_halt_for_infinite_self_loop) {
  std::vector<std::uint8_t> dol_bytes(0x104, 0);
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);       // text0 offset
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);  // text0 addr
  mpt::mem::write_be32(dol_bytes.data() + 0x90, 0x04u);        // text0 size
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);  // entry
  mpt::mem::write_be32(dol_bytes.data() + 0x100, 0x48000000u); // b .

  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));

  const auto analysis = mpt::recomp::analyze_dol(dol, dol_bytes);
  const auto tmp_dir = std::filesystem::temp_directory_path() / "mpt_unit_recomp_selfloop";
  std::filesystem::remove_all(tmp_dir);
  mpt::recomp::EmitOptions opts;
  opts.module_prefix = "unit_selfloop";
  opts.output_dir = tmp_dir;
  opts.functions_per_chunk = 8;
  mpt::recomp::EmitStats stats;
  MPT_CHECK(mpt::recomp::emit_cpp_module(analysis, opts, stats, &err));

  std::string generated;
  {
    std::FILE* f = std::fopen((tmp_dir / "unit_selfloop_000.cpp").string().c_str(), "rb");
    MPT_CHECK(f != nullptr);
    char buf[4096]{};
    const std::size_t n = std::fread(buf, 1, sizeof(buf), f);
    std::fclose(f);
    generated.assign(buf, n);
  }
  MPT_CHECK(generated.find("disp->halt_now(\"Guest infinite self-loop at 0x80003100\")") != std::string::npos);
  MPT_CHECK(generated.find("goto L_80003100;") == std::string::npos);
  std::filesystem::remove_all(tmp_dir);
}

namespace {
std::uint32_t g_irq_handler_called = 0;
std::uint32_t g_irq_handler_r3 = 0;

void test_irq27_handler(mpt::rt::PpcContext& ctx, mpt::mem::GuestMemory&) {
  ++g_irq_handler_called;
  g_irq_handler_r3 = ctx.gpr[3];
}
} // namespace

MPT_TEST(wii_mmio_ipc_open_and_irq27_delivery) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mpt::rt::RuntimeDispatcher disp;
  mpt::rt::PpcContext ctx{};
  ctx.gpr[1] = 0x817FF000u;
  ctx.gpr[9] = 0xCAFEBABEu;
  ctx.msr = 0x00008000u;

  mmio.attach(mem);
  disp.set_irq_check_callback(
      [&mmio](const mpt::rt::RuntimeDispatcher& d, mpt::rt::PpcContext& c, mpt::mem::GuestMemory& m) {
        mmio.dispatch_pending_irqs(d, c, m);
      });

  g_irq_handler_called = 0;
  g_irq_handler_r3 = 0;
  const std::uint32_t handler_va = 0x80005000u;
  disp.register_function(handler_va, &test_irq27_handler);
  mem.write_u32(0x80003040u + 27u * 4u, handler_va);

  // Stage IPC OPEN "/dev/stm/immediate" at VA 0x933E0020 (phys 0x133E0020)
  const std::uint32_t path_va = 0x933E0100u;
  const std::uint32_t path_phys = 0x133E0100u;
  const char dev_path[] = "/dev/stm/immediate";
  mem.write_bytes(path_va, dev_path, sizeof(dev_path));

  const std::uint32_t req_va = 0x933E0020u;
  const std::uint32_t req_phys = 0x133E0020u;
  mem.write_u32(req_va + 0u, 1u); // IOS_OPEN
  mem.write_u32(req_va + 4u, 0u);
  mem.write_u32(req_va + 8u, 0u);
  mem.write_u32(req_va + 12u, path_phys);

  mem.write_u32(0xCD000000u, req_phys);
  mem.write_u32(0xCD000004u, 0x31u); // IY2 | IY1 | X1

  MPT_CHECK_EQ(mem.read_u32(req_va + 0u), 8u);       // IPC_REPLY
  MPT_CHECK_EQ(mem.read_u32(req_va + 4u), 1u);       // fd = 1
  MPT_CHECK_EQ(mem.read_u32(req_va + 8u), 1u);       // orig_cmd = IOS_OPEN
  MPT_CHECK_EQ(mem.read_u32(0xCD000008u), req_phys); // IPC_ARMMSG
  MPT_CHECK_EQ(mem.read_u32(0xCD000004u), 0x36u);    // IY2 | IY1 | Y1 | Y2 (X1 cleared)
  MPT_CHECK_EQ(mmio.stats().ipc_requests, 1u);

  disp.check_interrupts(ctx, mem);
  MPT_CHECK_EQ(g_irq_handler_called, 1u);
  MPT_CHECK_EQ(g_irq_handler_r3, 27u);
  MPT_CHECK_EQ(ctx.gpr[9], 0xCAFEBABEu); // caller registers preserved across IRQ

  // Acknowledge Y1 then Y2 via W1C
  mem.write_u32(0xCD000004u, 0x34u);
  MPT_CHECK_EQ(mem.read_u32(0xCD000004u), 0x32u);
  mem.write_u32(0xCD000004u, 0x32u);
  MPT_CHECK_EQ(mem.read_u32(0xCD000004u), 0x30u);

  // Verify /dev/stm/eventhook ioctl 0x1000 only sets Y2 (0x02), never Y1 (0x04)
  const std::uint32_t eh_path_va = 0x933E0200u;
  const std::uint32_t eh_path_phys = 0x133E0200u;
  const char eh_path[] = "/dev/stm/eventhook";
  mem.write_bytes(eh_path_va, eh_path, sizeof(eh_path));
  mem.write_u32(req_va + 0u, 1u);
  mem.write_u32(req_va + 12u, eh_path_phys);
  mem.write_u32(0xCD000000u, req_phys);
  mem.write_u32(0xCD000004u, 0x31u);
  const std::uint32_t eh_fd = mem.read_u32(req_va + 4u);
  MPT_CHECK_EQ(eh_fd, 2u);
  mem.write_u32(0xCD000004u, 0x36u); // clear Y1 | Y2
  disp.check_interrupts(ctx, mem);

  mem.write_u32(req_va + 0u, 6u); // IOS_IOCTL
  mem.write_u32(req_va + 4u, 0u);
  mem.write_u32(req_va + 8u, eh_fd);
  mem.write_u32(req_va + 12u, 0x1000u);
  mem.write_u32(0xCD000000u, req_phys);
  mem.write_u32(0xCD000004u, 0x31u);
  MPT_CHECK_EQ(mem.read_u32(0xCD000004u), 0x32u); // Y2 only, no Y1!
}

MPT_TEST(recomp_trampoline_and_sysconf_read) {
  // 1) Verify blr; b <known_fn> trampoline discovery
  std::vector<std::uint8_t> dol_bytes(0x110, 0);
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x90, 0x10u);
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x100, 0x38600001u); // li r3, 1
  mpt::mem::write_be32(dol_bytes.data() + 0x104, 0x4E800020u); // blr
  mpt::mem::write_be32(dol_bytes.data() + 0x108, 0x4BFFFFF8u); // b 0x80003100 (callback trampoline!)
  mpt::mem::write_be32(dol_bytes.data() + 0x10C, 0x00000000u);

  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));
  const auto analysis = mpt::recomp::analyze_dol(dol, dol_bytes);
  MPT_CHECK(analysis.find_function(0x80003100u) != nullptr);
  MPT_CHECK(analysis.find_function(0x80003108u) != nullptr);

  // 2) Verify virtual /shared2/sys/SYSCONF open, seek, and read via IPC
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mmio.attach(mem);

  const std::uint32_t req_va = 0x933E0020u;
  const std::uint32_t req_phys = 0x133E0020u;
  const std::uint32_t path_va = 0x933E0100u;
  const std::uint32_t path_phys = 0x133E0100u;
  const std::uint32_t buf_va = 0x933E1000u;
  const std::uint32_t buf_phys = 0x133E1000u;
  const char sysconf_path[] = "/shared2/sys/SYSCONF";
  mem.write_bytes(path_va, sysconf_path, sizeof(sysconf_path));

  mem.write_u32(req_va + 0u, 1u); // IOS_OPEN
  mem.write_u32(req_va + 12u, path_phys);
  mem.write_u32(0xCD000000u, req_phys);
  mem.write_u32(0xCD000004u, 0x31u);
  const std::uint32_t fd = mem.read_u32(req_va + 4u);
  MPT_CHECK(fd >= 1u);

  mem.write_u32(req_va + 0u, 5u); // IOS_SEEK to end
  mem.write_u32(req_va + 8u, fd);
  mem.write_u32(req_va + 12u, 0u);
  mem.write_u32(req_va + 16u, 2u);
  mem.write_u32(0xCD000004u, 0x37u);
  MPT_CHECK_EQ(mem.read_u32(req_va + 4u), 0x4000u);

  mem.write_u32(req_va + 0u, 5u); // IOS_SEEK back to 0
  mem.write_u32(req_va + 8u, fd);
  mem.write_u32(req_va + 12u, 0u);
  mem.write_u32(req_va + 16u, 0u);
  mem.write_u32(0xCD000004u, 0x37u);
  MPT_CHECK_EQ(mem.read_u32(req_va + 4u), 0u);

  mem.write_u32(req_va + 0u, 3u); // IOS_READ 0x4000 bytes
  mem.write_u32(req_va + 8u, fd);
  mem.write_u32(req_va + 12u, buf_phys);
  mem.write_u32(req_va + 16u, 0x4000u);
  mem.write_u32(0xCD000004u, 0x37u);
  MPT_CHECK_EQ(mem.read_u32(req_va + 4u), 0x4000u);
  MPT_CHECK_EQ(mem.read_u32(buf_va + 0u), 0x53437630u);      // "SCv0"
  MPT_CHECK_EQ(mem.read_u32(buf_va + 0x3FFCu), 0x53437630u); // "SCv0"
}

MPT_TEST(recomp_discovers_lis_addi_callback_leaf) {
  std::vector<std::uint8_t> dol_bytes(0x118, 0);
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x90, 0x18u);
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);

  // 0x80003100: lis r3, 0x8000        (0x3C608000)
  // 0x80003104: addi r3, r3, 0x3110   (0x38633110) -> materializes leaf callback 0x80003110
  // 0x80003108: nop                   (0x60000000)
  // 0x8000310C: blr                   (0x4E800020)
  // 0x80003110: li r3, 77             (0x3860004D) -> leaf fn without stwu/mflr prologue!
  // 0x80003114: blr                   (0x4E800020)
  mpt::mem::write_be32(dol_bytes.data() + 0x100, 0x3C608000u);
  mpt::mem::write_be32(dol_bytes.data() + 0x104, 0x38633110u);
  mpt::mem::write_be32(dol_bytes.data() + 0x108, 0x60000000u);
  mpt::mem::write_be32(dol_bytes.data() + 0x10C, 0x4E800020u);
  mpt::mem::write_be32(dol_bytes.data() + 0x110, 0x3860004Du);
  mpt::mem::write_be32(dol_bytes.data() + 0x114, 0x4E800020u);

  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));
  const auto analysis = mpt::recomp::analyze_dol(dol, dol_bytes);
  MPT_CHECK(analysis.find_function(0x80003100u) != nullptr);
  MPT_CHECK(analysis.find_function(0x80003110u) != nullptr);
}

namespace {
std::uint32_t g_irq24_count = 0;
std::uint32_t g_irq24_vi_di2_seen = 0;

void test_irq24_vi_handler(mpt::rt::PpcContext&, mpt::mem::GuestMemory& mem) {
  ++g_irq24_count;
  g_irq24_vi_di2_seen = mem.read_u16(0xCC002038u);
  // Guest clears bit 15 (0x8000) while preserving enable bit 12 (0x1000)
  mem.write_u16(0xCC002038u, static_cast<std::uint16_t>(g_irq24_vi_di2_seen & 0x7FFFu));
}
} // namespace

MPT_TEST(wii_mmio_vi_di_retrace_irq24) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mpt::rt::RuntimeDispatcher disp;
  mpt::rt::PpcContext ctx{};
  ctx.gpr[1] = 0x817FF000u;
  ctx.msr = 0x00008000u;

  mmio.attach(mem);
  disp.set_irq_check_callback(
      [&mmio](const mpt::rt::RuntimeDispatcher& d, mpt::rt::PpcContext& c, mpt::mem::GuestMemory& m) {
        mmio.dispatch_pending_irqs(d, c, m);
      });

  g_irq24_count = 0;
  g_irq24_vi_di2_seen = 0;
  disp.register_function(0x80005100u, &test_irq24_vi_handler);
  mem.write_u32(0x80003040u + 24u * 4u, 0x80005100u);

  // Enable VI_DI2 (0xCC002038) bit 12 (0x1000)
  mem.write_u16(0xCC002038u, 0x1000u);
  mmio.trigger_vi_retrace_irq();
  MPT_CHECK_EQ(mmio.stats().vi_retraces, 1u);

  disp.check_interrupts(ctx, mem);
  MPT_CHECK_EQ(g_irq24_count, 1u);
  MPT_CHECK_EQ(g_irq24_vi_di2_seen, 0x9000u);
  MPT_CHECK_EQ(mem.read_u16(0xCC002038u), 0x1000u);
}

MPT_TEST(gx_fifo_decodes_cp_xf_bp_and_draw_commands) {
  mpt::gx::GxFifoProcessor fifo;

  auto push_u8 = [&](std::uint8_t b) { fifo.push_write(1u, b); };
  auto push_u16 = [&](std::uint16_t v) { fifo.push_write(2u, v); };
  auto push_u32 = [&](std::uint32_t v) { fifo.push_write(4u, v); };

  // 1) NOP
  push_u8(0x00u);

  // 2) LOAD_CP_REG VCD_LO (0x50): Position direct (bits 9..10 = 1 -> 0x200)
  push_u8(0x08u);
  push_u8(0x50u);
  push_u32(0x00000200u);

  // 3) LOAD_CP_REG VAT_A (0x70): POSCNT=1 (XYZ, bit0=1), POSFMT=4 (F32, bits1..3=4 -> 0x08 | 1 = 9)
  push_u8(0x08u);
  push_u8(0x70u);
  push_u32(0x00000009u);

  // 4) LOAD_XF_REG: 2 words starting at 0x1000
  push_u8(0x10u);
  push_u16(1u); // count - 1 = 1 -> 2 words
  push_u16(0x1000u);
  push_u32(0xDEADBEEFu);
  push_u32(0xCAFEBABEu);

  // 5) LOAD_BP_REG PE_COPY_EXECUTE (0x52)
  push_u8(0x61u);
  push_u32(0x52004801u);

  // 6) GX_DRAW_TRIANGLES (0x90, VAT 0), 3 vertices * 12 bytes (3x float) = 36 bytes
  push_u8(0x90u);
  push_u16(3u);
  for (int i = 0; i < 9; ++i) {
    push_u32(0x3F800000u);
  }

  const auto& s = fifo.stats();
  MPT_CHECK_EQ(s.nop_cmds, 1u);
  MPT_CHECK_EQ(s.cp_writes, 2u);
  MPT_CHECK_EQ(s.xf_writes, 1u);
  MPT_CHECK_EQ(s.bp_writes, 1u);
  MPT_CHECK_EQ(s.xfb_copies, 1u);
  MPT_CHECK_EQ(s.draw_calls, 1u);
  MPT_CHECK_EQ(s.vertices_submitted, 3u);
  MPT_CHECK_EQ(s.unknown_opcodes, 0u);
  MPT_CHECK_EQ(fifo.cp_reg(0x50u), 0x00000200u);
  MPT_CHECK_EQ(fifo.xf_reg(0x1000u), 0xDEADBEEFu);
  MPT_CHECK_EQ(fifo.xf_reg(0x1001u), 0xCAFEBABEu);
  MPT_CHECK_EQ(fifo.bp_reg(0x52u), 0x00004801u);
}
