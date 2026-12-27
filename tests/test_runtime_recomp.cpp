#include "test_harness.hpp"
#include "mpt/audio/audio_output.hpp"
#include "mpt/disc/dol_image.hpp"
#include "mpt/disc/extracted_disc.hpp"
#include "mpt/disc/rso_image.hpp"
#include "mpt/disc/static_module.hpp"
#include "mpt/gx/gx_fifo.hpp"
#include "mpt/gx/gx_smooth_motion.hpp"
#include "mpt/gx/gx_soft_raster.hpp"
#include "mpt/gx/gx_texture.hpp"
#include "mpt/memory/endian.hpp"
#include "mpt/memory/guest_memory.hpp"
#include "mpt/recomp/analyzer.hpp"
#include "mpt/recomp/emitter.hpp"
#include "mpt/recomp/ppc_decode.hpp"
#include "mpt/runtime/ax_hle.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/guest_clock.hpp"
#include "mpt/runtime/guest_threads.hpp"
#include "mpt/runtime/os_hle.hpp"
#include "mpt/runtime/prime_controls.hpp"
#include "mpt/runtime/ppc_context.hpp"
#include "mpt/runtime/ppc_helpers.hpp"
#include "mpt/gx/gx_async.hpp"
#include "mpt/runtime/rso_modules.hpp"
#include "mpt/runtime/sdk_hle.hpp"
#include "mpt/runtime/wii_mmio.hpp"
#include "mpt/runtime/wpad_hle.hpp"

#include <cmath>
#include <bit>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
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
  // The 32-bit read above consumed the mail: the DSP->CPU valid bit (31) is now clear.
  MPT_CHECK_EQ(mem.read_u32(0xCC005004u) & 0x80000000u, 0u);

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

MPT_TEST(code_patch_lists_cover_each_prime_with_its_own_groups) {
  namespace pg = mpt::rt::patch_group;
  const auto mp1 = mpt::recomp::code_patches_for("mpt_mp1");
  const auto mp2 = mpt::recomp::code_patches_for("mpt_mp2");
  MPT_CHECK_EQ(mp1.size(), 14u);
  MPT_CHECK_EQ(mp2.size(), 20u);
  MPT_CHECK(mpt::recomp::code_patches_for("mpt_mp1_some_rso").empty());
  MPT_CHECK(mpt::recomp::code_patches_for("mpt_mp3_some_rso").empty());
  for (const auto& p : mp1) {
    MPT_CHECK((p.group >= pg::kMp1Fps && p.group <= pg::kMp1BeamChange) || p.group == pg::kMp1Fov);
  }
  std::size_t hooks = 0;
  for (const auto& p : mp2) {
    MPT_CHECK(((p.group >= pg::kMp2Fps && p.group <= pg::kMp2BeamChange) || p.group == pg::kMp2Fov) &&
              p.group < pg::kCount);
    if (p.kind == mpt::recomp::CodePatch::Kind::Hook) {
      ++hooks;
      MPT_CHECK_EQ(p.hook, mpt::rt::patch_hook::kMp2BeamChange);
      MPT_CHECK_EQ(p.resume - p.addr, 0x6Cu);
    }
  }
  MPT_CHECK_EQ(hooks, 1u);
  const auto mp3 = mpt::recomp::code_patches_for("mpt_mp3");
  MPT_CHECK_EQ(mp3.size(), 41u);
  hooks = 0;
  for (const auto& p : mp3) {
    MPT_CHECK(((p.group >= pg::kMp3Fps && p.group <= pg::kMp3Rotary) || p.group == pg::kMp3Fov) &&
              p.group < pg::kCount);
    if (p.kind == mpt::recomp::CodePatch::Kind::Hook) {
      ++hooks;
      MPT_CHECK(p.hook >= mpt::rt::patch_hook::kMp3ControlState && p.hook < mpt::rt::patch_hook::kCount);
      MPT_CHECK(p.resume > p.addr);
    }
  }
  MPT_CHECK_EQ(hooks, 9u);
}

MPT_TEST(recomp_emits_code_patches_behind_runtime_groups) {
  const std::uint32_t code[] = {0x38630001u,  // addi r3, r3, 1   -> addi r3, r3, 2 (group 1)
                                0x38630004u,  // addi r3, r3, 4   -> b +8 (group 2)
                                0x38630010u,  // addi r3, r3, 16  (wrong original: rejected)
                                0x4E800020u}; // blr
  std::vector<std::uint8_t> dol_bytes(0x110, 0);
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x90, sizeof(code));
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);
  for (std::size_t i = 0; i < std::size(code); ++i) {
    mpt::mem::write_be32(dol_bytes.data() + 0x100 + i * 4u, code[i]);
  }
  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));
  const auto analysis = mpt::recomp::analyze_dol(dol, dol_bytes);
  const auto tmp_dir = std::filesystem::temp_directory_path() / "mpt_unit_recomp_patches";
  std::filesystem::remove_all(tmp_dir);
  mpt::recomp::EmitOptions opts;
  opts.module_prefix = "unit_patches";
  opts.output_dir = tmp_dir;
  using P = mpt::recomp::CodePatch;
  P a;
  a.addr = 0x80003100u;
  a.original = 0x38630001u;
  a.group = 1;
  a.replacement = 0x38630002u;
  P b;
  b.addr = 0x80003104u;
  b.original = 0x38630004u;
  b.group = 2;
  b.replacement = 0x48000008u;
  P c;
  c.addr = 0x80003108u;
  c.original = 0x12345678u;
  c.group = 3;
  c.replacement = 0x60000000u;
  opts.patches = {a, b, c};
  mpt::recomp::EmitStats stats;
  MPT_CHECK(mpt::recomp::emit_cpp_module(analysis, opts, stats, &err));
  MPT_CHECK_EQ(stats.patches_applied, 2u);
  MPT_CHECK_EQ(stats.patches_rejected, 1u);
  std::string generated;
  {
    std::ifstream f(tmp_dir / "unit_patches_000.cpp", std::ios::binary);
    generated.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  MPT_CHECK(generated.find("if (disp && disp->patch_on(1u)) {") != std::string::npos);
  MPT_CHECK(generated.find("} else {") != std::string::npos);
  MPT_CHECK(generated.find("if (disp && disp->patch_on(2u)) goto L_8000310C;") != std::string::npos);
  MPT_CHECK(generated.find("L_8000310C:") != std::string::npos);
  MPT_CHECK(generated.find("patch_on(3u)") == std::string::npos);
  std::filesystem::remove_all(tmp_dir);
}

MPT_TEST(prime_controls_turn_rates_and_rotation_match_primehack) {
  namespace pm = mpt::rt::prime_math;
  // Full deflection: 45 * 15 * kTurnrateRatio rad per 1/60 s frame, i.e. ~3.37 rad/s.
  MPT_CHECK(std::fabs(pm::yaw_rate(1.0f, 1.0f) - 3.3660f) < 1e-3f);
  MPT_CHECK(std::fabs(pm::pitch_rate(1.0f, 1.0f) - 2.6180f) < 1e-3f);
  MPT_CHECK(std::fabs(pm::yaw_rate(-0.5f, 2.0f) + 3.3660f) < 1e-3f);
  MPT_CHECK(std::fabs(pm::wrap_yaw(3.5f) - (3.5f - 6.2831853f)) < 1e-5f);
  // Mouse look at PrimeHack's default sensitivity 15: 15 * kTurnrateRatio / 60 rad per count.
  MPT_CHECK(std::fabs(pm::mouse_turn(1000.0f, 15.0f) - 1.24666f) < 1e-4f);
  MPT_CHECK(std::fabs(pm::mouse_turn(-200.0f, 30.0f) + 0.49867f) < 1e-4f);
  MPT_CHECK(std::fabs(pm::wrap_yaw(-3.5f) - (-3.5f + 6.2831853f)) < 1e-5f);
  float m[3][4] = {{9, 9, 9, 7}, {9, 9, 9, 8}, {9, 9, 9, 9}};
  pm::build_yaw_rotation(0.3f, m);
  // Forward (column 1) points along the yaw; the translation column is kept.
  MPT_CHECK(std::fabs(std::atan2(m[1][1], m[0][1]) - 0.3f) < 1e-5f);
  MPT_CHECK(m[2][1] == 0.0f && m[2][2] == 1.0f);
  MPT_CHECK(m[0][3] == 7.0f && m[1][3] == 8.0f && m[2][3] == 9.0f);
}

MPT_TEST(prime_controls_mp3_lasso_holds_then_pulls_on_release) {
  namespace pm = mpt::rt::prime_math;
  pm::LassoState s;
  // No lasso out: everything resets and the game sees state 0.
  MPT_CHECK_EQ(pm::lasso_step(s, false, true, 1.0f), 0u);
  // Lasso out and the button held: the hand stays at 0 (state 2, holding).
  for (int i = 0; i < 10; ++i) {
    MPT_CHECK_EQ(pm::lasso_step(s, true, true, 1.0f), 2u);
  }
  MPT_CHECK(s.hand == 0.0f);
  // Released: the hand climbs 0.045 a frame and completes the pull (state 4) within 23 frames.
  std::uint32_t r = 0;
  int frames = 0;
  while (r != 4u && frames < 40) {
    r = pm::lasso_step(s, true, false, 1.0f);
    ++frames;
  }
  MPT_CHECK_EQ(r, 4u);
  MPT_CHECK(frames == 23);
  MPT_CHECK_EQ(pm::lasso_step(s, false, false, 1.0f), 0u);
  MPT_CHECK(s.hand == 0.0f && s.force == 0.0f);
}

MPT_TEST(wpad_hle_relative_menu_pointer_moves_and_stays) {
  mpt::rt::WpadHle w;
  // Relative: full right for 0.5 s at 1.6 units/s moves 0.8; letting go keeps the pointer there.
  for (int i = 0; i < 30; ++i) {
    w.set_pointer_motion(true, 1.6f, 1.0f / 60.0f);
    w.update_from_gamepad(0.0f, 0.0f, 1.0f, 0.0f, 0u, true);
  }
  MPT_CHECK(std::fabs(w.state().ir_x - 0.8f) < 1e-3f);
  w.update_from_gamepad(0.0f, 0.0f, 0.0f, 0.0f, 0u, true);
  MPT_CHECK(std::fabs(w.state().ir_x - 0.8f) < 1e-3f);
  // Half tilt is a quarter of the speed (square response); the edge clamps at 1.
  w.update_from_gamepad(0.0f, 0.0f, 0.0f, 0.5f, 0u, true);
  MPT_CHECK(std::fabs(w.state().ir_y - 0.25f * 1.6f / 60.0f) < 1e-5f);
  for (int i = 0; i < 60; ++i) {
    w.update_from_gamepad(0.0f, 0.0f, 1.0f, 0.0f, 0u, true);
  }
  MPT_CHECK(w.state().ir_x == 1.0f);
  // Absolute again: the stick places the pointer and release re-centres it.
  w.set_pointer_motion(false, 1.6f, 1.0f / 60.0f);
  w.update_from_gamepad(0.0f, 0.0f, -0.5f, 0.0f, 0u, true);
  MPT_CHECK(w.state().ir_x == -0.5f);
  w.update_from_gamepad(0.0f, 0.0f, 0.0f, 0.0f, 0u, true);
  MPT_CHECK(w.state().ir_x == 0.0f);
}

MPT_TEST(wii_nand_has_default_wiiconnect24_config) {
  mpt::rt::WiiHardwareMmio mmio;
  mmio.reset();
  for (const char* path : {"/shared2/wc24/nwc24msg.cfg", "/shared2/wc24/nwc24msg.cbk"}) {
    const auto* cfg = mmio.nand_file(path);
    MPT_CHECK(cfg != nullptr);
    if (cfg == nullptr) {
      continue;
    }
    MPT_CHECK_EQ(cfg->size(), 0x400u);
    const auto be32 = [cfg](std::size_t at) {
      return (static_cast<std::uint32_t>((*cfg)[at]) << 24) | (static_cast<std::uint32_t>((*cfg)[at + 1u]) << 16) |
             (static_cast<std::uint32_t>((*cfg)[at + 2u]) << 8) | (*cfg)[at + 3u];
    };
    MPT_CHECK_EQ(be32(0x00u), 0x57634366u); // 'WcCf'
    MPT_CHECK_EQ(be32(0x04u), 8u);
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < 0x3FCu; i += 4u) {
      sum += be32(i);
    }
    MPT_CHECK_EQ(be32(0x3FCu), sum);
    MPT_CHECK_EQ(sum, 0xB5498815u); // same bytes as Dolphin's NWC24Config::ResetConfig
  }
  MPT_CHECK(mmio.nand_dir_exists("/shared2/wc24/mbox"));
  // The other WiiConnect24 files NWC24OpenLib opens and checks (Trilogy menu slot pick).
  struct Expect {
    const char* path;
    std::size_t size;
    std::uint32_t magic;
    std::uint32_t version;
  };
  for (const Expect& e : {Expect{"/shared2/wc24/mbox/wc24send.ctl", 16384u, 0x57635466u, 4u},
                          Expect{"/shared2/wc24/mbox/wc24recv.ctl", 16384u, 0x57635466u, 4u},
                          Expect{"/shared2/wc24/nwc24fl.bin", 32864u, 0x5763466Cu, 2u},
                          Expect{"/shared2/wc24/nwc24fls.bin", 0x800u, 0x57634673u, 2u},
                          Expect{"/shared2/wc24/nwc24dl.bin", 63488u, 0x5763446Cu, 1u},
                          Expect{"/shared2/wc24/mbox/wc24send.mbx", 0x10000u, 0x56464620u, 0xFEFF0100u},
                          Expect{"/shared2/wc24/mbox/wc24recv.mbx", 0x10000u, 0x56464620u, 0xFEFF0100u}}) {
    const auto* f = mmio.nand_file(e.path);
    MPT_CHECK(f != nullptr);
    if (f == nullptr) {
      continue;
    }
    MPT_CHECK_EQ(f->size(), e.size);
    const auto be32 = [f](std::size_t at) {
      return (static_cast<std::uint32_t>((*f)[at]) << 24) | (static_cast<std::uint32_t>((*f)[at + 1u]) << 16) |
             (static_cast<std::uint32_t>((*f)[at + 2u]) << 8) | (*f)[at + 3u];
    };
    MPT_CHECK_EQ(be32(0u), e.magic);
    MPT_CHECK_EQ(be32(4u), e.version);
  }
  // Download list: 1 <= reserved mail count <= max subentries.
  if (const auto* dl = mmio.nand_file("/shared2/wc24/nwc24dl.bin"); dl != nullptr) {
    const unsigned subentries = (static_cast<unsigned>((*dl)[0x10]) << 8) | (*dl)[0x11];
    const unsigned reserved = (static_cast<unsigned>((*dl)[0x12]) << 8) | (*dl)[0x13];
    MPT_CHECK(reserved >= 1u && reserved <= subentries);
  }
}

MPT_TEST(wpad_hle_prime_layout_maps_play_and_menu_buttons) {
  namespace pm = mpt::rt::pad_mask;
  namespace wb = mpt::rt::wpad_btn;
  mpt::rt::WpadHle w;
  // Play: RT fires (A), South jumps (B), LT locks on (Z), D-pad up = Scan visor (control 1).
  auto ctl = w.update_from_gamepad_prime(0.0f, 0.0f, 0.5f, 0.5f, pm::kRt | pm::kA | pm::kLt | pm::kDpadUp,
                                         false, true);
  MPT_CHECK_EQ(w.state().buttons, static_cast<std::uint16_t>(wb::kA | wb::kB | wb::kZ));
  MPT_CHECK(w.state().z_held);
  MPT_CHECK_EQ(ctl.visor_ctl, 0x2u);
  MPT_CHECK_EQ(ctl.beam_ctl, 0u);
  MPT_CHECK(w.state().ir_x == 0.0f && w.state().ir_y == 0.0f); // camera stick: pointer centred
  // LB + D-pad right = Wave beam (control 1); North fires a missile (D-pad down); R3 recentres.
  ctl = w.update_from_gamepad_prime(0.0f, 0.0f, 0.0f, 0.0f, pm::kLb | pm::kDpadRight | pm::kY | pm::kRs, false, true);
  MPT_CHECK_EQ(ctl.beam_ctl, 0x2u);
  MPT_CHECK_EQ(ctl.visor_ctl, 0u);
  MPT_CHECK_EQ(w.state().buttons, wb::kDown);
  MPT_CHECK(ctl.recentre_pitch);
  // Menu: South = A, East = B, the D-pad is the D-pad, the right stick moves the pointer.
  ctl = w.update_from_gamepad_prime(0.0f, 0.0f, 0.5f, 0.25f, pm::kA | pm::kDpadUp | pm::kStart, true, false);
  MPT_CHECK_EQ(w.state().buttons, static_cast<std::uint16_t>(wb::kA | wb::kUp | wb::kTwo));
  MPT_CHECK_EQ(ctl.visor_ctl, 0u);
  MPT_CHECK(std::fabs(w.state().ir_x - 0.5f) < 1e-6f);
  // Menu (the map): LB = -, RB = + (zoom); Y stays missile/Down.
  w.update_from_gamepad_prime(0.0f, 0.0f, 0.0f, 0.0f, pm::kLb, true, false);
  MPT_CHECK_EQ(w.state().buttons, wb::kMinus);
  w.update_from_gamepad_prime(0.0f, 0.0f, 0.0f, 0.0f, pm::kRb | pm::kY, true, false);
  MPT_CHECK_EQ(w.state().buttons, static_cast<std::uint16_t>(wb::kPlus | wb::kDown));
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
  // IOS answers later, never inside the submitting call: only the Y2 accept is visible at first.
  MPT_CHECK_EQ(mmio.ipc_replies_queued(), 1u);
  mmio.advance_ipc();
  MPT_CHECK_EQ(mmio.ipc_replies_queued(), 1u);
  mmio.advance_ipc();
  MPT_CHECK_EQ(mmio.ipc_replies_queued(), 0u);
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
  MPT_CHECK_EQ(mem.read_u32(buf_va + 0x3FFCu), 0x53436564u); // "SCed"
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

MPT_TEST(wii_mmio_di_ioctls_and_setting_txt) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mmio.attach(mem);
  std::uint64_t ipc_now_ns = 0;
  mmio.set_ipc_clock([&ipc_now_ns] { return ipc_now_ns; });

  std::array<std::uint8_t, 0x20> hdr{};
  hdr[0] = 'R'; hdr[1] = '3'; hdr[2] = 'M'; hdr[3] = 'E'; hdr[4] = '0'; hdr[5] = '1';
  hdr[0x18] = 0x5Du; hdr[0x19] = 0x1Cu; hdr[0x1A] = 0x9Eu; hdr[0x1B] = 0xA3u;
  std::vector<std::uint8_t> disc_payload(0x1000u, 0u);
  for (std::size_t i = 0; i < disc_payload.size(); ++i) {
    disc_payload[i] = static_cast<std::uint8_t>((i * 13u + 7u) & 0xFFu);
  }
  mmio.set_disc_backend(hdr, [&disc_payload](std::uint64_t off, std::uint8_t* dst, std::uint32_t sz) {
    if (off + sz > disc_payload.size()) {
      return false;
    }
    std::memcpy(dst, disc_payload.data() + off, sz);
    return true;
  });

  const std::uint32_t req_phys = 0x133E0000u;
  const std::uint32_t req_va = req_phys | 0x80000000u;
  const std::uint32_t path_phys = 0x133E0100u;
  const std::uint32_t path_va = path_phys | 0x80000000u;
  const std::uint32_t in_phys = 0x133E0200u;
  const std::uint32_t in_va = in_phys | 0x80000000u;
  const std::uint32_t out_phys = 0x133E0400u;
  const std::uint32_t out_va = out_phys | 0x80000000u;

  auto submit = [&](bool wait_for_reply = true) {
    mem.write_u32(0xCD000000u, req_phys);
    mem.write_u32(0xCD000004u, 0x01u);
    if (wait_for_reply) {
      mmio.advance_ipc();
      mmio.advance_ipc();
      mem.write_u32(0xCD000004u, 0x06u); // acknowledge Y1 and Y2
    }
    return static_cast<std::int32_t>(mem.read_u32(req_va + 4u));
  };

  // 1) Open /dev/di
  const char di_path[] = "/dev/di";
  mem.write_bytes(path_va, di_path, sizeof(di_path));
  mem.write_u32(req_va + 0u, 1u);
  mem.write_u32(req_va + 12u, path_phys);
  const std::int32_t di_fd = submit();
  MPT_CHECK(di_fd >= 1);

  auto submit_di_ioctl = [&](std::uint32_t ioctl_op, std::uint32_t out_len, bool wait_for_reply = true) {
    mem.write_u32(req_va + 0u, 6u);
    mem.write_u32(req_va + 8u, static_cast<std::uint32_t>(di_fd));
    mem.write_u32(req_va + 12u, ioctl_op);
    mem.write_u32(req_va + 16u, in_phys);
    mem.write_u32(req_va + 20u, 0x20u);
    mem.write_u32(req_va + 24u, out_phys);
    mem.write_u32(req_va + 28u, out_len);
    return submit(wait_for_reply);
  };

  // 2) DVDLowInquiry (0x12) -> result=1, dev code 0x0002
  MPT_CHECK_EQ(submit_di_ioctl(0x12u, 0x20u), 1);
  MPT_CHECK_EQ(mem.read_u32(out_va + 0u), 0x00000002u);

  // 3) DVDLowReadDiskID (0x70) -> "R3ME" at out_va + 0
  MPT_CHECK_EQ(submit_di_ioctl(0x70u, 0x20u), 1);
  MPT_CHECK_EQ(mem.read_u32(out_va + 0u), 0x52334D45u);
  MPT_CHECK_EQ(mem.read_u32(out_va + 0x18u), 0x5D1C9EA3u);

  // 4) DVDLowGetCoverStatus (0x88) -> 2 (closed with disc); DVDLowGetStatusRegister (0x95) and
  //    DVDLowGetCoverRegister (0x7A) report no pending status / cover closed.
  MPT_CHECK_EQ(submit_di_ioctl(0x88u, 4u), 1);
  MPT_CHECK_EQ(mem.read_u32(out_va + 0u), 2u);
  MPT_CHECK_EQ(submit_di_ioctl(0x95u, 4u), 1);
  MPT_CHECK_EQ(mem.read_u32(out_va + 0u), 0u);
  mem.write_u32(out_va + 0u, 0xFFFFFFFFu);
  MPT_CHECK_EQ(submit_di_ioctl(0x7Au, 4u), 1);
  MPT_CHECK_EQ(mem.read_u32(out_va + 0u), 0u);

  // 5) DVDLowRead stages the transfer. An early interrupt check or ack poll must not
  // deliver the callback while DVDReadAsync's caller is still preparing to sleep.
  mem.write_u32(in_va + 4u, 0x40u);
  mem.write_u32(in_va + 8u, 0x100u >> 2);
  submit_di_ioctl(0x71u, 0x40u, false);
  MPT_CHECK_EQ(mem.read_u32(0xCD000004u) & 0x06u, 0x02u); // Y2 only
  ipc_now_ns = 600'000u; // command received, transfer still in flight
  mmio.advance_ipc();
  mmio.advance_ipc();
  for (std::uint32_t i = 0; i < mmio.kIpcReplyPollReads; ++i) {
    MPT_CHECK_EQ(mem.read_u32(0xCD000004u) & 0x04u, 0u);
  }
  MPT_CHECK_EQ(mem.read_u32(req_va), 6u);
  MPT_CHECK_EQ(mem.read_u32(out_va), 0u);
  MPT_CHECK_EQ(mmio.stats().di_reads, 0u);
  ipc_now_ns = 602'000u;
  mmio.advance_ipc();
  MPT_CHECK_EQ(mem.read_u32(0xCD000004u) & 0x04u, 0x04u);
  MPT_CHECK_EQ(mem.read_u32(req_va), 8u);
  MPT_CHECK_EQ(mem.read_u32(req_va + 4u), 1u);
  MPT_CHECK_EQ(mem.read_u32(req_va + 8u), 6u);
  MPT_CHECK_EQ(mmio.stats().di_reads, 1u);
  MPT_CHECK_EQ(mmio.stats().di_bytes_read, 0x40u);
  for (std::uint32_t i = 0; i < 0x40u; ++i) {
    MPT_CHECK_EQ(mem.read_u8(out_va + i), disc_payload[0x100u + i]);
  }
  mem.write_u32(0xCD000004u, 0x06u);

  // 6) Open & decrypt /title/00000001/00000002/data/setting.txt
  const char setting_path[] = "/title/00000001/00000002/data/setting.txt";
  mem.write_bytes(path_va, setting_path, sizeof(setting_path));
  mem.write_u32(req_va + 0u, 1u);
  mem.write_u32(req_va + 12u, path_phys);
  const std::int32_t set_fd = submit();
  MPT_CHECK(set_fd >= 1);

  mem.write_u32(req_va + 0u, 3u);
  mem.write_u32(req_va + 8u, static_cast<std::uint32_t>(set_fd));
  mem.write_u32(req_va + 12u, out_phys);
  mem.write_u32(req_va + 16u, 0x100u);
  MPT_CHECK_EQ(submit(), 0x100);

  std::uint32_t key = 0x73B5DBFAu;
  std::string decoded;
  for (std::uint32_t i = 0; i < 0x100u; ++i) {
    const std::uint8_t ch = static_cast<std::uint8_t>(mem.read_u8(out_va + i) ^ (key & 0xFFu));
    key = (key << 1) | (key >> 31);
    if (ch == 0) {
      break;
    }
    decoded.push_back(static_cast<char>(ch));
  }
  MPT_CHECK(decoded.find("AREA=USA\r\n") != std::string::npos);
  MPT_CHECK(decoded.find("VIDEO=NTSC\r\n") != std::string::npos);

  // 7) Error #001 checks: out-of-range 0x8D and 0xA4 return 2 + sticky 0xE0 error codes
  mem.write_u32(in_va + 4u, 0x20u);
  mem.write_u32(in_va + 8u, 0x460A0000u);
  MPT_CHECK_EQ(submit_di_ioctl(0x8Du, 0x20u), 2);
  MPT_CHECK_EQ(submit_di_ioctl(0xE0u, 4u), 1);
  MPT_CHECK_EQ(mem.read_u32(out_va + 0u), 0x00052100u);
  MPT_CHECK_EQ(submit_di_ioctl(0xE0u, 4u), 1);
  MPT_CHECK_EQ(mem.read_u32(out_va + 0u), 0u);

  MPT_CHECK_EQ(submit_di_ioctl(0xA4u, 0x20u), 2);
  MPT_CHECK_EQ(submit_di_ioctl(0xE0u, 4u), 1);
  MPT_CHECK_EQ(mem.read_u32(out_va + 0u), 0x00052000u);
}

MPT_TEST(recomp_discovers_tail_call_leaf_after_blr) {
  std::vector<std::uint8_t> dol_bytes(0x11Cu, 0);
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x90, 0x1Cu);
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);

  // 0x80003100: bl 0x8000310C
  // 0x80003104: b 0x80003114   (tail-call across 0x8000310C function boundary!)
  // 0x80003108: blr
  // 0x8000310C: nop
  // 0x80003110: blr
  // 0x80003114: li r3, 0       (2-insn leaf immediately after blr)
  // 0x80003118: blr
  mpt::mem::write_be32(dol_bytes.data() + 0x100, 0x4800000Du);
  mpt::mem::write_be32(dol_bytes.data() + 0x104, 0x48000010u);
  mpt::mem::write_be32(dol_bytes.data() + 0x108, 0x4E800020u);
  mpt::mem::write_be32(dol_bytes.data() + 0x10C, 0x60000000u);
  mpt::mem::write_be32(dol_bytes.data() + 0x110, 0x4E800020u);
  mpt::mem::write_be32(dol_bytes.data() + 0x114, 0x38600000u);
  mpt::mem::write_be32(dol_bytes.data() + 0x118, 0x4E800020u);

  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));
  const auto analysis = mpt::recomp::analyze_dol(dol, dol_bytes);
  MPT_CHECK(analysis.find_function(0x8000310Cu) != nullptr);
  MPT_CHECK(analysis.find_function(0x80003114u) != nullptr);
}

MPT_TEST(recomp_discovers_ctor_after_mtctr_r12_bctr_and_watchdog) {
  // Verify `.data` function pointer immediately after `mtctr r12; bctr` is discovered as its own function.
  std::vector<std::uint8_t> dol_bytes(0x130u, 0);
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);        // text0 offset
  mpt::mem::write_be32(dol_bytes.data() + 0x1C, 0x120u);        // data0 offset
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);   // text0 VA
  mpt::mem::write_be32(dol_bytes.data() + 0x64, 0x80004000u);   // data0 VA (.ctors)
  mpt::mem::write_be32(dol_bytes.data() + 0x90, 0x20u);         // text0 size
  mpt::mem::write_be32(dol_bytes.data() + 0xAC, 0x10u);         // data0 size
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);   // entry

  // 0x80003100: lwz r12, 0(r3) (0x81830000)
  // 0x80003104: mtctr r12      (0x7D8903A6)
  // 0x80003108: bctr           (0x4E800420)
  // 0x8000310C: li r3, 1       (0x38600001) -> ctor target following mtctr r12; bctr
  // 0x80003110: blr            (0x4E800020)
  // 0x80003114: mtctr r0       (0x7C0903A6)
  // 0x80003118: bctr           (0x4E800420)
  // 0x8000311C: blr            (0x4E800020) -> NOT in data0 / preceded by mtctr r0
  mpt::mem::write_be32(dol_bytes.data() + 0x100, 0x81830000u);
  mpt::mem::write_be32(dol_bytes.data() + 0x104, 0x7D8903A6u);
  mpt::mem::write_be32(dol_bytes.data() + 0x108, 0x4E800420u);
  mpt::mem::write_be32(dol_bytes.data() + 0x10C, 0x38600001u);
  mpt::mem::write_be32(dol_bytes.data() + 0x110, 0x4E800020u);
  mpt::mem::write_be32(dol_bytes.data() + 0x114, 0x7C0903A6u);
  mpt::mem::write_be32(dol_bytes.data() + 0x118, 0x4E800420u);
  mpt::mem::write_be32(dol_bytes.data() + 0x11C, 0x4E800020u);
  mpt::mem::write_be32(dol_bytes.data() + 0x120, 0x8000310Cu);

  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));
  const auto analysis = mpt::recomp::analyze_dol(dol, dol_bytes);
  MPT_CHECK(analysis.find_function(0x8000310Cu) != nullptr);
  MPT_CHECK(analysis.find_function(0x8000311Cu) == nullptr);

  // Also test RuntimeDispatcher::request_halt + poll_watchdog unwinding cleanly.
  mpt::mem::GuestMemory mem;
  mpt::rt::RuntimeDispatcher disp;
  mpt::rt::PpcContext ctx{};
  static mpt::rt::RuntimeDispatcher* s_disp = nullptr;
  s_disp = &disp;
  disp.register_function(0x80005200u, [](mpt::rt::PpcContext&, mpt::mem::GuestMemory&) {
    s_disp->request_halt("Test watchdog stop");
    s_disp->poll_watchdog(0x80005214u);
  });
  disp.reset_run_state();
  disp.run(0x80005200u, ctx, mem);
  MPT_CHECK(disp.is_halted());
  MPT_CHECK_EQ(disp.halt_pc(), 0x80005214u);
  MPT_CHECK(disp.halt_reason().find("0x80005214") != std::string::npos);
}

MPT_TEST(runtime_dispatcher_watchdog_pumps_vi_irq_in_spin_loop) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mpt::rt::RuntimeDispatcher disp;
  mpt::rt::PpcContext ctx{};
  ctx.gpr[1] = 0x817FF000u;
  ctx.msr = 0x00008000u; // MSR.EE enabled

  mmio.attach(mem);
  disp.set_vi_tick_interval(8u);
  disp.set_vi_tick_callback([&mmio]() { mmio.trigger_vi_retrace_irq(); });
  disp.set_irq_check_callback(
      [&mmio](const mpt::rt::RuntimeDispatcher& d, mpt::rt::PpcContext& c, mpt::mem::GuestMemory& m) {
        mmio.dispatch_pending_irqs(d, c, m);
      });

  static mpt::rt::RuntimeDispatcher* s_disp = nullptr;
  s_disp = &disp;
  constexpr std::uint32_t kFlagVa = 0x80006000u;
  mem.write_u32(kFlagVa, 0u);

  disp.register_function(0x80005300u, [](mpt::rt::PpcContext&, mpt::mem::GuestMemory& m) {
    m.write_u16(0xCC002038u, static_cast<std::uint16_t>(m.read_u16(0xCC002038u) & 0x7FFFu));
    m.write_u32(kFlagVa, m.read_u32(kFlagVa) + 1u);
  });
  mem.write_u32(0x80003040u + 24u * 4u, 0x80005300u);

  disp.register_function(0x80005320u, [](mpt::rt::PpcContext&, mpt::mem::GuestMemory& m) {
    m.write_u16(0xCC002038u, 0x1000u); // Enable VI_DI2 IRQ
    std::uint32_t spins = 0;
    while (m.read_u32(kFlagVa) == 0u && spins < 1000u) {
      ++spins;
      s_disp->poll_watchdog(0x80005330u);
    }
  });

  disp.reset_run_state();
  disp.run(0x80005320u, ctx, mem);
  MPT_CHECK(!disp.is_halted());
  MPT_CHECK_EQ(mem.read_u32(kFlagVa), 1u);
  MPT_CHECK_EQ(mmio.stats().vi_retraces, 1u);
}

MPT_TEST(gx_fifo_pe_finish_and_token_irqs) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mpt::gx::GxFifoProcessor fifo;
  mpt::rt::RuntimeDispatcher disp;
  mpt::rt::PpcContext ctx{};
  ctx.gpr[1] = 0x817FF000u;
  ctx.msr = 0x00008000u;

  mmio.attach(mem);
  mmio.set_wgp_callback([&fifo](std::uint32_t size, std::uint32_t val) { fifo.push_write(size, val); });
  fifo.set_pe_finish_callback([&mmio]() { mmio.trigger_pe_finish_irq(); });
  fifo.set_pe_token_callback([&mmio](std::uint16_t tok, bool irq) { mmio.trigger_pe_token_irq(tok, irq); });
  disp.set_irq_check_callback(
      [&mmio](const mpt::rt::RuntimeDispatcher& d, mpt::rt::PpcContext& c, mpt::mem::GuestMemory& m) {
        mmio.dispatch_pending_irqs(d, c, m);
      });

  constexpr std::uint32_t kDoneSeenVa = 0x80006010u;
  constexpr std::uint32_t kTokSeenVa = 0x80006014u;
  mem.write_u32(kDoneSeenVa, 0u);
  mem.write_u32(kTokSeenVa, 0u);

  disp.register_function(0x80005400u, [](mpt::rt::PpcContext&, mpt::mem::GuestMemory& m) {
    m.write_u32(kDoneSeenVa, m.read_u16(0xCC00100Au));
    m.write_u16(0xCC00100Au, 0x000Au); // Clear FINISH (0x0008), keep FINISH enable (0x0002)
  });
  disp.register_function(0x80005420u, [](mpt::rt::PpcContext&, mpt::mem::GuestMemory& m) {
    m.write_u32(kTokSeenVa, m.read_u16(0xCC00100Eu));
    m.write_u16(0xCC00100Au, 0x0007u); // Clear TOKEN (0x0004), keep enables (0x0003)
  });
  mem.write_u32(0x80003040u + 19u * 4u, 0x80005400u);
  mem.write_u32(0x80003040u + 18u * 4u, 0x80005420u);

  // 1) Enable PE_SR FINISH (bit 1 = 0x0002) & TOKEN (bit 0 = 0x0001), submit BP 0x45 (PE_FINISH)
  mem.write_u16(0xCC00100Au, 0x0003u);
  mem.write_u8(0xCC008000u, 0x61u);
  mem.write_u32(0xCC008000u, 0x45000001u);
  disp.check_interrupts(ctx, mem);
  MPT_CHECK_EQ(fifo.stats().pe_finishes, 1u);
  MPT_CHECK_EQ(mem.read_u32(kDoneSeenVa), 0x000Bu);
  MPT_CHECK_EQ(mem.read_u16(0xCC00100Au), 0x0002u);

  // 2) Re-enable TOKEN (0x0001), submit BP 0x48 (PE_TOKEN_INT with 0x1234)
  mem.write_u16(0xCC00100Au, 0x0003u);
  mem.write_u8(0xCC008000u, 0x61u);
  mem.write_u32(0xCC008000u, 0x48001234u);
  disp.check_interrupts(ctx, mem);
  MPT_CHECK_EQ(fifo.stats().pe_tokens, 1u);
  MPT_CHECK_EQ(mem.read_u32(kTokSeenVa), 0x1234u);
  MPT_CHECK_EQ(mem.read_u16(0xCC00100Au), 0x0003u);
}

MPT_TEST(wpad_hle_gamepad_mapping_and_audio_be16_convert) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WpadHle wpad;
  wpad.update_from_gamepad(
      0.5f, -1.0f, 1.0f, 0.5f,
      mpt::rt::pad_mask::kA | mpt::rt::pad_mask::kLb | mpt::rt::pad_mask::kRt | mpt::rt::pad_mask::kStart,
      true);

  const std::uint32_t st0 = 0x80007000u;
  const std::uint32_t st1 = 0x80007100u;
  wpad.write_wpad_status(mem, st0, 0, true);
  wpad.write_wpad_status(mem, st1, 1, true);

  const std::uint16_t btns = mem.read_u16(st0 + 0x00u);
  MPT_CHECK((btns & mpt::rt::wpad_btn::kA) != 0u);
  MPT_CHECK((btns & mpt::rt::wpad_btn::kPlus) != 0u);
  MPT_CHECK((btns & mpt::rt::wpad_btn::kC) != 0u);
  MPT_CHECK((btns & mpt::rt::wpad_btn::kZ) != 0u);
  MPT_CHECK_EQ(mem.read_u8(st0 + 0x28u), 1u);   // WPAD_DEV_FREESTYLE
  MPT_CHECK_EQ(mem.read_u8(st0 + 0x29u), 0u);   // WPAD_ERR_NONE
  MPT_CHECK(static_cast<std::int8_t>(mem.read_u8(st0 + 0x30u)) > 60);
  MPT_CHECK_EQ(static_cast<std::int8_t>(mem.read_u8(st0 + 0x31u)), -127);
  // At rest: 1 g on Z for the remote and the Nunchuk, in the units written to WPAD's calibration
  MPT_CHECK_EQ(mem.read_u16(st0 + 0x06u), mpt::rt::WpadHle::kAccOneG);
  MPT_CHECK_EQ(mem.read_u16(st0 + 0x2Eu), mpt::rt::WpadHle::kNunchukAccOneG);

  // Channel 1 disconnected -> WPAD_DEV_NONE, err = -1
  MPT_CHECK_EQ(mem.read_u8(st1 + 0x28u), 0xFDu);
  MPT_CHECK_EQ(static_cast<std::int8_t>(mem.read_u8(st1 + 0x29u)), -1);

  // Big-endian S16 PCM byte swap
  const std::uint8_t be_samples[8] = {0x12, 0x34, 0x80, 0x01, 0xFF, 0xFE, 0x7F, 0xFF};
  std::int16_t le_samples[4]{};
  mpt::audio::AudioOutput::convert_be16_to_le16(be_samples, le_samples, 4u);
  MPT_CHECK_EQ(le_samples[0], static_cast<std::int16_t>(0x1234));
  MPT_CHECK_EQ(le_samples[1], static_cast<std::int16_t>(0x8001));
  MPT_CHECK_EQ(le_samples[2], static_cast<std::int16_t>(-2));
  MPT_CHECK_EQ(le_samples[3], static_cast<std::int16_t>(0x7FFF));

  // Verify /dev/usb/oh1/57e/305 returns IPC_ENOENT (-6) + AI DMA callback triggers cleanly
  mpt::rt::WiiHardwareMmio mmio;
  mmio.attach(mem);
  std::uint32_t cb_addr = 0;
  std::uint32_t cb_bytes = 0;
  mmio.set_ai_dma_callback([&](std::uint32_t a, std::uint32_t b) {
    cb_addr = a;
    cb_bytes = b;
  });

  const std::uint32_t req_phys = 0x133E0000u;
  const std::uint32_t req_va = req_phys | 0x80000000u;
  const std::uint32_t path_phys = 0x133E0100u;
  const char bt_path[] = "/dev/usb/oh1/57e/305";
  mem.write_bytes(path_phys | 0x80000000u, bt_path, sizeof(bt_path));
  mem.write_u32(req_va + 0u, 1u);
  mem.write_u32(req_va + 12u, path_phys);
  mem.write_u32(0xCD000000u, req_phys);
  mem.write_u32(0xCD000004u, 0x01u);
  MPT_CHECK_EQ(static_cast<std::int32_t>(mem.read_u32(req_va + 4u)), -6);

  mem.write_u32(0xCC005030u, 0x00123400u);
  mem.write_u16(0xCC005036u, 0x8010u); // enable + 16 * 32 = 512 bytes
  MPT_CHECK_EQ(cb_bytes, 0u);            // blocks start on the guest audio clock, not on enable
  mmio.advance_audio(1u, 60750000u);
  MPT_CHECK_EQ(cb_addr, 0x80123400u);
  MPT_CHECK_EQ(cb_bytes, 512u);
  MPT_CHECK_EQ(mem.read_u16(0xCC005036u) & 0x8000u, 0x8000u); // stays enabled until stopped
}

MPT_TEST(sdk_hle_discovers_wud_and_bte_init) {
  mpt::mem::GuestMemory mem;
  const char bta_str[] = "BTA_Init() is started\n";
  mem.write_bytes(0x80007000u, bta_str, sizeof(bta_str));

  // Dummy WUD_DEBUGPrint at 0x80006000
  mem.write_u32(0x80006000u, 0x4E800020u); // blr

  // WUDInit at 0x80006020: loads "BTA_Init() is started\n", bl WUD_DEBUGPrint (1st), bl BTE_Init (2nd)
  mem.write_u32(0x80006020u, 0x9421FFF0u); // stwu r1, -16(r1)
  mem.write_u32(0x80006024u, 0x3C608000u); // lis r3, 0x8000
  mem.write_u32(0x80006028u, 0x38637000u); // addi r3, r3, 0x7000
  mem.write_u32(0x8000602Cu, 0x4BFFFFD5u); // bl 0x80006000 (-0x2C)
  mem.write_u32(0x80006030u, 0x48000031u); // bl 0x80006060 (+0x30)
  mem.write_u32(0x80006034u, 0x38210010u); // addi r1, r1, 16
  mem.write_u32(0x80006038u, 0x4E800020u); // blr

  // Unpatched BTE_Init stub at 0x80006060
  mem.write_u32(0x80006060u, 0x38600001u); // li r3, 1
  mem.write_u32(0x80006064u, 0x4E800020u); // blr

  mpt::rt::RuntimeDispatcher disp;
  mpt::rt::WiiOsRuntime os;
  mpt::rt::SdkHleManager sdk;
  const auto summary = sdk.scan_and_install(mem, disp, os);

  auto wud_it = summary.symbols.find("WUDInit");
  MPT_CHECK(wud_it != summary.symbols.end());
  MPT_CHECK_EQ(wud_it->second, 0x80006020u);

  auto bte_it = summary.symbols.find("BTE_Init");
  MPT_CHECK(bte_it != summary.symbols.end());
  MPT_CHECK_EQ(bte_it->second, 0x80006060u);

  mpt::rt::PpcContext ctx{};
  ctx.gpr[3] = 99u;
  MPT_CHECK(disp.call(0x80006060u, ctx, mem));
  MPT_CHECK_EQ(ctx.gpr[3], 0u);
}

MPT_TEST(gx_fifo_decodes_vertices_clear_color_and_xfb_snapshot) {
  mpt::gx::GxFifoProcessor fifo;
  int callbacks = 0;
  mpt::gx::GxFrameSnapshot last_snap{};
  fifo.set_xfb_copy_callback([&](const mpt::gx::GxFrameSnapshot& snap) {
    ++callbacks;
    last_snap = snap;
  });

  // BP 0x4F PE_COPY_CLEAR_AR: A=0xFF, R=0x33; BP 0x50 PE_COPY_CLEAR_GB: G=0x66, B=0xCC
  fifo.push_write(1u, 0x61u);
  fifo.push_write(4u, 0x4F00FF33u);
  fifo.push_write(1u, 0x61u);
  fifo.push_write(4u, 0x500066CCu);

  // CP 0x50 VCD_LO (VAT 0): pos direct (1<<9) | col0 direct (1<<13)
  fifo.push_write(1u, 0x08u);
  fifo.push_write(1u, 0x50u);
  fifo.push_write(4u, (1u << 9) | (1u << 13));

  // CP 0x70 VAT_A (VAT 0): pos XYZ (1) | pos F32 (4<<1) | col0 RGBA8 (1<<13 | 5<<14)
  fifo.push_write(1u, 0x08u);
  fifo.push_write(1u, 0x70u);
  fifo.push_write(4u, 1u | (4u << 1) | (1u << 13) | (5u << 14));

  // GX_DRAW_TRIANGLES (0x90 | vat=0), count = 3
  fifo.push_write(1u, 0x90u);
  fifo.push_write(2u, 3u);

  auto push_vtx = [&](float x, float y, float z, std::uint32_t rgba) {
    fifo.push_write(4u, std::bit_cast<std::uint32_t>(x));
    fifo.push_write(4u, std::bit_cast<std::uint32_t>(y));
    fifo.push_write(4u, std::bit_cast<std::uint32_t>(z));
    fifo.push_write(4u, rgba);
  };
  push_vtx(-0.5f, -0.5f, 0.0f, 0xFF0000FFu);
  push_vtx(0.5f, -0.5f, 0.0f, 0x00FF00FFu);
  push_vtx(0.0f, 0.5f, 0.0f, 0x0000FFFFu);

  // BP 0x52 PE_COPY_EXECUTE triggers XfbCopyCallback snapshot
  fifo.push_write(1u, 0x61u);
  fifo.push_write(4u, 0x52004001u); // copy to XFB (bit 14)

  MPT_CHECK_EQ(callbacks, 1);
  MPT_CHECK_EQ(fifo.stats().draw_calls, 1u);
  MPT_CHECK_EQ(fifo.stats().vertices_submitted, 3u);
  MPT_CHECK_EQ(fifo.stats().xfb_copies, 1u);
  MPT_CHECK_EQ(last_snap.frame_index, 1u);
  MPT_CHECK_EQ(last_snap.batches.size(), 1u);
  MPT_CHECK_EQ(last_snap.batches[0].primitive, 0x90u);
  MPT_CHECK_EQ(last_snap.batches[0].first_vertex, 0u);
  MPT_CHECK_EQ(last_snap.batches[0].vertex_count, 3u);
  MPT_CHECK_EQ(last_snap.vertices.size(), 3u);
  MPT_CHECK_NEAR(last_snap.clear_color[0], 51.0f / 255.0f, 0.002f);
  MPT_CHECK_NEAR(last_snap.clear_color[1], 102.0f / 255.0f, 0.002f);
  MPT_CHECK_NEAR(last_snap.clear_color[2], 204.0f / 255.0f, 0.002f);
  MPT_CHECK_NEAR(last_snap.clear_color[3], 1.0f, 0.002f);
  MPT_CHECK_NEAR(last_snap.vertices[0].pos[0], -0.5f, 0.0001f);
  MPT_CHECK_NEAR(last_snap.vertices[2].pos[1], 0.5f, 0.0001f);
  MPT_CHECK_NEAR(last_snap.vertices[0].color[0], 1.0f, 0.002f);
  MPT_CHECK_NEAR(last_snap.vertices[1].color[1], 1.0f, 0.002f);
  MPT_CHECK_NEAR(last_snap.vertices[2].color[2], 1.0f, 0.002f);
}

MPT_TEST(gx_fifo_efb_copy_is_used_only_while_size_and_memory_match) {
  // Dolphin's texture cache rules: a copy stands in for a texture at its address only while the
  // texture has the copy's size and texel width and guest memory there is unchanged.
  mpt::gx::GxFifoProcessor fifo;
  fifo.set_decode_textures(true);
  fifo.set_gpu_efb_copies(true);
  std::vector<std::uint8_t> ram(0x00200000u, 0x11u);
  fifo.set_memory_reader([&](std::uint32_t addr, std::uint8_t* dst, std::uint32_t size) {
    if (addr + size > ram.size()) {
      return false;
    }
    std::memcpy(dst, &ram[addr], size);
    return true;
  });
  mpt::gx::GxFrameSnapshot snap{};
  fifo.set_xfb_copy_callback([&](const mpt::gx::GxFrameSnapshot& s) { snap = s; });
  auto bp = [&](std::uint32_t v) {
    fifo.push_write(1u, 0x61u);
    fifo.push_write(4u, v);
  };
  fifo.push_write(1u, 0x08u);
  fifo.push_write(1u, 0x50u);
  fifo.push_write(4u, (1u << 9) | (1u << 13));
  fifo.push_write(1u, 0x08u);
  fifo.push_write(1u, 0x70u);
  fifo.push_write(4u, 1u | (4u << 1) | (1u << 13) | (5u << 14));
  auto triangle = [&]() {
    fifo.push_write(1u, 0x90u);
    fifo.push_write(2u, 3u);
    for (int i = 0; i < 3; ++i) {
      fifo.push_write(4u, std::bit_cast<std::uint32_t>(static_cast<float>(i) * 0.25f));
      fifo.push_write(4u, std::bit_cast<std::uint32_t>(0.5f));
      fifo.push_write(4u, std::bit_cast<std::uint32_t>(0.0f));
      fifo.push_write(4u, 0xFFFFFFFFu);
    }
  };
  auto texture_format = [&](std::uint32_t w, std::uint32_t h) -> std::uint32_t {
    bp(0x28000040u);                                               // TEV stage 0 samples map 0
    bp(0x88000000u | (w - 1u) | ((h - 1u) << 10) | (6u << 20));   // map 0: RGBA8 w x h
    bp(0x94000000u | (0x00100000u >> 5));
    triangle();
    bp(0x52004001u); // to XFB
    return snap.textures.empty() ? 0xFFFFFFFFu : snap.textures.back().format;
  };
  // RGBA8 copy (format 6) of 64x64, halved to 32x32, at 0x00100000.
  bp(0x49000000u);
  bp(0x4A000000u | 63u | (63u << 10));
  bp(0x4B000000u | (0x00100000u >> 5));
  bp(0x52000000u | (1u << 9) | (6u << 4));
  MPT_CHECK_EQ(texture_format(32u, 32u), mpt::gx::kGxFormatGpuEfbCopy);
  MPT_CHECK_EQ(texture_format(64u, 64u), 6u); // another size: decoded from guest memory
  MPT_CHECK_EQ(fifo.stats().efb_copy_mismatches, 1u);
  MPT_CHECK_EQ(texture_format(32u, 32u), mpt::gx::kGxFormatGpuEfbCopy);
  ram[0x00100000u + 100u] = 0x22u; // the game loads something else there
  MPT_CHECK_EQ(texture_format(32u, 32u), 6u);
  MPT_CHECK_EQ(fifo.stats().efb_copies_invalidated, 1u);
  MPT_CHECK_EQ(texture_format(32u, 32u), 6u); // stays dropped
}

MPT_TEST(gx_fifo_decodes_mip_chain_and_captures_sampler_modes) {
  mpt::gx::GxFifoProcessor fifo;
  fifo.set_decode_textures(true);
  std::vector<std::uint8_t> ram(0x00200000u, 0x11u);
  fifo.set_memory_reader([&](std::uint32_t addr, std::uint8_t* dst, std::uint32_t size) {
    if (addr + size > ram.size()) {
      return false;
    }
    std::memcpy(dst, &ram[addr], size);
    return true;
  });
  mpt::gx::GxFrameSnapshot snap{};
  fifo.set_xfb_copy_callback([&](const mpt::gx::GxFrameSnapshot& s) { snap = s; });
  auto bp = [&](std::uint32_t v) {
    fifo.push_write(1u, 0x61u);
    fifo.push_write(4u, v);
  };
  fifo.push_write(1u, 0x08u);
  fifo.push_write(1u, 0x50u);
  fifo.push_write(4u, (1u << 9) | (1u << 13));
  fifo.push_write(1u, 0x08u);
  fifo.push_write(1u, 0x70u);
  fifo.push_write(4u, 1u | (4u << 1) | (1u << 13) | (5u << 14));
  bp(0x28000040u);                                        // TEV stage 0 samples map 0
  bp(0x88000000u | 7u | (7u << 10) | (6u << 20));         // map 0: RGBA8 8x8
  bp(0x94000000u | (0x00100000u >> 5));
  const std::uint32_t mode0 = 0x10u | (6u << 5) | (0xF0u << 9); // linear, mip linear, bias -0.5
  bp(0x80000000u | mode0);
  bp(0x84000000u | (0x30u << 8));                         // max LOD 3
  fifo.push_write(1u, 0x90u);
  fifo.push_write(2u, 3u);
  for (int i = 0; i < 3; ++i) {
    fifo.push_write(4u, std::bit_cast<std::uint32_t>(static_cast<float>(i) * 0.25f));
    fifo.push_write(4u, std::bit_cast<std::uint32_t>(0.5f));
    fifo.push_write(4u, std::bit_cast<std::uint32_t>(0.0f));
    fifo.push_write(4u, 0xFFFFFFFFu);
  }
  bp(0x52004001u); // to XFB
  MPT_CHECK(!snap.textures.empty());
  const auto& t = snap.textures.back();
  // (max LOD 48 + 15) / 16 + 1 = 4 levels, capped at log2(8) + 1 = 4: 8x8, 4x4, 2x2, 1x1.
  MPT_CHECK_EQ(t.levels, 4u);
  MPT_CHECK_EQ(t.rgba_size(), static_cast<std::size_t>((64u + 16u + 4u + 1u) * 4u));
  MPT_CHECK(!snap.tev_states.empty());
  MPT_CHECK_EQ(snap.tev_states.back().tex_mode0[0], mode0);
  MPT_CHECK_EQ(snap.tev_states.back().tex_mode1[0], 0x30u << 8);
}

MPT_TEST(gx_fifo_gpu_efb_copy_mode_keeps_batches_and_records_copies) {
  mpt::gx::GxFifoProcessor fifo;
  fifo.set_decode_textures(true);
  fifo.set_gpu_efb_copies(true);
  mpt::gx::GxFrameSnapshot snap{};
  int callbacks = 0;
  fifo.set_xfb_copy_callback([&](const mpt::gx::GxFrameSnapshot& s) {
    ++callbacks;
    snap = s;
  });
  auto bp = [&](std::uint32_t v) {
    fifo.push_write(1u, 0x61u);
    fifo.push_write(4u, v);
  };
  // VAT 0: direct F32 XYZ positions + RGBA8 color.
  fifo.push_write(1u, 0x08u);
  fifo.push_write(1u, 0x50u);
  fifo.push_write(4u, (1u << 9) | (1u << 13));
  fifo.push_write(1u, 0x08u);
  fifo.push_write(1u, 0x70u);
  fifo.push_write(4u, 1u | (4u << 1) | (1u << 13) | (5u << 14));
  auto triangle = [&]() {
    fifo.push_write(1u, 0x90u);
    fifo.push_write(2u, 3u);
    for (int i = 0; i < 3; ++i) {
      fifo.push_write(4u, std::bit_cast<std::uint32_t>(static_cast<float>(i) * 0.25f));
      fifo.push_write(4u, std::bit_cast<std::uint32_t>(0.5f));
      fifo.push_write(4u, std::bit_cast<std::uint32_t>(0.0f));
      fifo.push_write(4u, 0xFFFFFFFFu);
    }
  };
  triangle();
  bp(0x40000011u); // z enable + update
  bp(0x41000018u); // color + alpha update
  bp(0x4F0000FFu); // clear color R = 1
  // EFB -> texture copy of 64x64 at (0,0) to 0x00100000, half size, clearing.
  bp(0x49000000u);
  bp(0x4A000000u | 63u | (63u << 10));
  bp(0x4B000000u | (0x00100000u >> 5));
  bp(0x52000000u | (1u << 9) | (1u << 11));
  triangle();
  bp(0x52004001u); // to XFB
  MPT_CHECK_EQ(callbacks, 1);
  MPT_CHECK(snap.efb_space);
  // The clear only covers the copied 64x64 rectangle: a draw between the two triangles.
  MPT_CHECK_EQ(snap.batches.size(), 3u);
  MPT_CHECK_EQ(snap.present_first_batch, 0u);
  MPT_CHECK_EQ(snap.batches[1].vertex_count, 4u);
  MPT_CHECK(snap.batches[1].z_update);
  MPT_CHECK_NEAR(snap.vertices[snap.batches[1].first_vertex].color[0], 1.0f, 1e-6f);
  MPT_CHECK_NEAR(snap.vertices[snap.batches[1].first_vertex + 2u].pos[0], 2.0f * 64.0f / 640.0f - 1.0f, 1e-5f);
  MPT_CHECK_EQ(fifo.stats().efb_rect_clears, 1u);
  MPT_CHECK_EQ(snap.efb_copies.size(), 1u);
  MPT_CHECK_EQ(snap.efb_copies[0].batch_end, 1u);
  MPT_CHECK_EQ(snap.efb_copies[0].width, 64u);
  MPT_CHECK_EQ(snap.efb_copies[0].dest, 0x00100000u);
  MPT_CHECK(snap.efb_copies[0].half);
  MPT_CHECK(!snap.efb_copies[0].clear); // cleared by the rectangle draw
  MPT_CHECK_EQ(fifo.stats().efb_copies_rendered, 0u); // nothing rasterized on the CPU
  // The CPU rasterizer maps an EFB-space snapshot onto the XFB rectangle itself.
  const auto img = mpt::gx::rasterize_snapshot(snap, 64u, 48u);
  MPT_CHECK_EQ(img.width, 64u);
  MPT_CHECK_EQ(img.rgb.size(), 64u * 48u * 3u);
}

MPT_TEST(os_finds_dol_initial_stack_top_through_init_registers) {
  mpt::mem::GuestMemory mem;
  // __start: bl __init_registers; ... ; __init_registers: lis r1,0x8069; ori r1,r1,0x0EC0; blr
  mem.write_u32(0x80003100u, 0x48000101u);   // bl +0x100 -> 0x80003200
  mem.write_u32(0x80003104u, 0x4E800020u);   // blr (end of the scanned entry body)
  mem.write_u32(0x80003200u, 0x3C208069u);   // lis r1, 0x8069
  mem.write_u32(0x80003204u, 0x60210EC0u);   // ori r1, r1, 0x0EC0
  mem.write_u32(0x80003208u, 0x4E800020u);
  MPT_CHECK_EQ(mpt::rt::WiiOsRuntime::find_dol_stack_top(mem, 0x80003100u), 0x80690EC0u);
  // lis + addi (negative low half) directly in the entry function.
  mem.write_u32(0x80004000u, 0x3C20806Au);   // lis r1, 0x806A
  mem.write_u32(0x80004004u, 0x3821FFF0u);   // addi r1, r1, -16
  MPT_CHECK_EQ(mpt::rt::WiiOsRuntime::find_dol_stack_top(mem, 0x80004000u), 0x8069FFF0u);
  MPT_CHECK_EQ(mpt::rt::WiiOsRuntime::find_dol_stack_top(mem, 0x80005000u), 0u);
}

MPT_TEST(ppc_locked_cache_dma_moves_lines_both_ways) {
  mpt::mem::GuestMemory mem;
  mpt::rt::PpcContext ctx;
  for (std::uint32_t i = 0; i < 64u; ++i) {
    mem.write_u8(0x80100000u + i, static_cast<std::uint8_t>(i + 1u));
  }
  // Load two lines from physical 0x00100000 into the locked cache at 0xE0000040.
  ctx.dma_u = 0x00100000u | 0u;                       // length high bits 0
  mpt::rt::ppc_cache_dma(ctx, mem, 0xE0000040u | 0x10u | (2u << 2) | 2u);
  MPT_CHECK_EQ(mem.read_u8(0xE0000040u), 1u);
  MPT_CHECK_EQ(mem.read_u8(0xE000007Fu), 64u);
  MPT_CHECK_EQ(ctx.dma_l & 3u, 0u); // trigger reads back as done
  // Store one line back to MEM2 (physical 0x10200000).
  mem.write_u8(0xE0000040u, 0xAAu);
  ctx.dma_u = 0x10200000u;
  mpt::rt::ppc_cache_dma(ctx, mem, 0xE0000040u | (1u << 2) | 2u);
  MPT_CHECK_EQ(mem.read_u8(0x90200000u), 0xAAu);
  MPT_CHECK_EQ(mem.read_u8(0x9020001Fu), 32u);
  MPT_CHECK_EQ(mem.read_u8(0x90200020u), 0u); // only one line
  // Without the trigger bit nothing moves.
  mem.write_u8(0xE0000040u, 0x55u);
  mpt::rt::ppc_cache_dma(ctx, mem, 0xE0000040u | (1u << 2));
  MPT_CHECK_EQ(mem.read_u8(0x90200000u), 0xAAu);
}

MPT_TEST(gx_fog_amount_follows_bp_fog_registers) {
  mpt::gx::GxDrawBatch b{};
  MPT_CHECK_NEAR(mpt::gx::gx_fog_amount(b, 0.5f), 0.0f, 1e-6f); // fog off
  // Orthographic linear fog, A = 1.0 (exponent 127), C = 0: amount = screen z / 2^24.
  b.fog[0] = 127u << 11;
  b.fog[3] = (2u << 21) | (1u << 20);
  MPT_CHECK_NEAR(mpt::gx::gx_fog_amount(b, 0.5f), 0.5f, 0.005f);
  MPT_CHECK_NEAR(mpt::gx::gx_fog_amount(b, 0.0f), 0.0f, 0.005f);
  // C = 0.25 shifts the ramp; exp fog (fsel 4) is 1 - 2^(-8 x).
  b.fog[3] = (4u << 21) | (1u << 20) | (125u << 11);
  MPT_CHECK_NEAR(mpt::gx::gx_fog_amount(b, 0.5f), 1.0f - std::exp2(-2.0f), 0.005f);
  // Perspective: ze = A * 2^24 / (B_mag - (zs >> B_shift)); A = 0.5, B_mag = 2^23 + 2^22, shift 1, depth 1:
  // zs >> 1 = 2^23 - 1, so ze = 0.5 * 2^24 / (2^22 + 1) ~ 2 -> clamped to 1.
  b.fog[0] = 126u << 11;
  b.fog[1] = (1u << 23) + (1u << 22);
  b.fog[2] = 1u;
  b.fog[3] = 2u << 21;
  MPT_CHECK_NEAR(mpt::gx::gx_fog_amount(b, 1.0f), 1.0f, 0.005f);
  MPT_CHECK_NEAR(mpt::gx::gx_fog_amount(b, 0.0f), 0.5f * 16777216.0f / 12582912.0f, 0.005f);
}

MPT_TEST(gx_fifo_lights_channel0_with_normals) {
  mpt::gx::GxFifoProcessor fifo;
  mpt::gx::GxFrameSnapshot snap{};
  fifo.set_xfb_copy_callback([&](const mpt::gx::GxFrameSnapshot& s) { snap = s; });
  auto xf = [&](std::uint32_t addr, std::initializer_list<std::uint32_t> words) {
    fifo.push_write(1u, 0x10u);
    fifo.push_write(4u, ((static_cast<std::uint32_t>(words.size()) - 1u) << 16) | addr);
    for (const std::uint32_t w : words) {
      fifo.push_write(4u, w);
    }
  };
  auto f = [](float x) { return std::bit_cast<std::uint32_t>(x); };
  // Identity normal matrix 0, white light 0 at (0,0,10), white material, black ambient.
  xf(0x400u, {f(1), f(0), f(0), f(0), f(1), f(0), f(0), f(0), f(1)});
  xf(0x603u, {0xFFFFFFFFu});
  xf(0x60Au, {f(0), f(0), f(10)});
  xf(0x100Au, {0x00000000u});
  xf(0x100Cu, {0xFFFFFFFFu});
  // Color 0: material from register, lighting on, light 0, diffuse clamp, no attenuation.
  xf(0x100Eu, {0x2u | 0x4u | (2u << 7)});
  xf(0x1010u, {0x0u});
  // VAT 0: direct F32 XYZ positions + direct F32 normals.
  fifo.push_write(1u, 0x08u);
  fifo.push_write(1u, 0x50u);
  fifo.push_write(4u, (1u << 9) | (1u << 11));
  fifo.push_write(1u, 0x08u);
  fifo.push_write(1u, 0x70u);
  fifo.push_write(4u, 1u | (4u << 1) | (4u << 10));
  fifo.push_write(1u, 0x90u);
  fifo.push_write(2u, 3u);
  auto vtx = [&](float nx, float ny, float nz) {
    for (const float c : {0.0f, 0.0f, 0.0f, nx, ny, nz}) {
      fifo.push_write(4u, f(c));
    }
  };
  vtx(0.0f, 0.0f, 1.0f);  // facing the light
  vtx(0.0f, 0.0f, -1.0f); // facing away
  vtx(1.0f, 0.0f, 0.0f);  // perpendicular
  fifo.push_write(1u, 0x61u);
  fifo.push_write(4u, 0x52004001u);
  MPT_CHECK_EQ(snap.vertices.size(), 3u);
  MPT_CHECK_NEAR(snap.vertices[0].color[0], 1.0f, 0.01f);
  MPT_CHECK_NEAR(snap.vertices[1].color[1], 0.0f, 0.01f);
  MPT_CHECK_NEAR(snap.vertices[2].color[2], 0.0f, 0.01f);
  MPT_CHECK_NEAR(snap.vertices[0].color[3], 1.0f, 0.01f); // alpha: unlit material
}

MPT_TEST(gx_fifo_gpu_transform_records_match_cpu_transform) {
  // The same stream through the CPU transform and through GPU transform mode (raw vertices plus
  // records, expanded on the CPU as reports do) gives bit-identical vertices and texgens.
  auto run = [](bool gpu) {
    mpt::gx::GxFifoProcessor fifo;
    fifo.set_decode_textures(true);
    fifo.set_gpu_efb_copies(true);
    fifo.set_gpu_transform(gpu);
    mpt::gx::GxFrameSnapshot snap{};
    fifo.set_xfb_copy_callback([&](mpt::gx::GxFrameSnapshot& s) { snap = std::move(s); });
    auto xf = [&](std::uint32_t addr, std::initializer_list<std::uint32_t> words) {
      fifo.push_write(1u, 0x10u);
      fifo.push_write(4u, ((static_cast<std::uint32_t>(words.size()) - 1u) << 16) | addr);
      for (const std::uint32_t w : words) {
        fifo.push_write(4u, w);
      }
    };
    auto cp = [&](std::uint8_t reg, std::uint32_t v) {
      fifo.push_write(1u, 0x08u);
      fifo.push_write(1u, reg);
      fifo.push_write(4u, v);
    };
    auto f = [](float x) { return std::bit_cast<std::uint32_t>(x); };
    // Position matrix 3: x + 1; its normal matrix: identity. Texture matrix 30 (2 rows).
    xf(12u, {f(1), f(0), f(0), f(1), f(0), f(1), f(0), f(0), f(0), f(0), f(1), f(0)});
    xf(0x400u, {f(1), f(0), f(0), f(0), f(1), f(0), f(0), f(0), f(1)});
    xf(0x409u, {f(1), f(0), f(0), f(0), f(1), f(0), f(0), f(0), f(1)});
    xf(120u, {f(0.5f), f(0), f(0), f(0.1f), f(0), f(2), f(0), f(0.2f)});
    // Lights 0 (point, spot attenuation) and 1 (specular).
    xf(0x603u, {0xFF8040FFu, f(1), f(0), f(0), f(1), f(0.1f), f(0), f(0), f(0), f(10), f(0), f(0), f(-1)});
    xf(0x613u, {0x40FF80FFu, f(0), f(0), f(1), f(1), f(0), f(0), f(0.3f), f(0.4f), f(5), f(0), f(0.6f), f(0.8f)});
    xf(0x100Au, {0x10203040u, 0x00000000u});
    xf(0x100Cu, {0xFFFFFFFFu, 0x80808080u});
    // Color 0: lights 0-1, diffuse clamp, spot; alpha 0: light 1 specular; channel 1 unlit.
    xf(0x100Eu, {0x2u | 0xCu | (2u << 7) | (3u << 9), 0x1u});
    xf(0x1010u, {0x2u | 0x8u | (1u << 7) | (1u << 9), 0x0u});
    // One texgen from the position through texture matrix 30.
    xf(0x103Fu, {1u});
    xf(0x1040u, {0u});
    cp(0x30u, 30u << 6);
    // VCD: per-vertex position matrix index, direct position and normal; VAT 0: F32 XYZ, F32 normals.
    cp(0x50u, 1u | (1u << 9) | (1u << 11));
    cp(0x70u, 1u | (4u << 1) | (4u << 10));
    fifo.push_write(1u, 0x90u);
    fifo.push_write(2u, 3u);
    auto vtx = [&](std::uint8_t mtx, float x, float y, float z, float nx, float ny, float nz) {
      fifo.push_write(1u, static_cast<std::uint32_t>(mtx) * 3u);
      for (const float c : {x, y, z, nx, ny, nz}) {
        fifo.push_write(4u, f(c));
      }
    };
    vtx(0u, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
    vtx(1u, 1.0f, 2.0f, 3.0f, 0.6f, 0.0f, 0.8f);
    vtx(0u, -2.0f, 1.0f, 0.5f, 1.0f, 0.0f, 0.0f);
    fifo.push_write(1u, 0x61u);
    fifo.push_write(4u, 0x52004001u);
    if (gpu) {
      MPT_CHECK(snap.vertices.empty());
      MPT_CHECK_EQ(snap.raw_vertices.size(), 3u);
      mpt::gx::gx_expand_vertices(snap);
    }
    return snap;
  };
  const mpt::gx::GxFrameSnapshot cpu = run(false);
  const mpt::gx::GxFrameSnapshot gpu = run(true);
  MPT_CHECK_EQ(cpu.vertices.size(), 3u);
  MPT_CHECK_EQ(gpu.vertices.size(), 3u);
  MPT_CHECK_EQ(gpu.texcoords.size(), 3u);
  if (cpu.vertices.size() == 3u && gpu.vertices.size() == 3u && cpu.texcoords.size() == 3u &&
      gpu.texcoords.size() == 3u) {
    MPT_CHECK(std::memcmp(cpu.vertices.data(), gpu.vertices.data(), 3u * sizeof(mpt::gx::GxVertex)) == 0);
    MPT_CHECK(std::memcmp(cpu.texcoords.data(), gpu.texcoords.data(), 3u * sizeof(mpt::gx::GxTexCoords)) == 0);
    MPT_CHECK_NEAR(cpu.vertices[1].pos[0], 2.0f, 1e-6f);        // matrix 3 moved x by 1
    MPT_CHECK_NEAR(cpu.texcoords[0][1], 0.2f, 1e-6f);           // t = 2 y + 0.2
    MPT_CHECK(cpu.vertices[0].color != cpu.vertices[2].color); // lit differently
  }
}

MPT_TEST(wii_mmio_ai_scnt_and_dsp_mailbox_task_boot) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mmio.attach(mem);

  // AI (Hollywood mirror 0xCD006C00): AI_SCNT only advances while AI_CR.PSTAT is set.
  const std::uint32_t scnt0 = mem.read_u32(0xCD006C08u);
  MPT_CHECK_EQ(mem.read_u32(0xCD006C08u), scnt0);
  mem.write_u32(0xCD006C00u, 0x00000001u); // PSTAT
  const std::uint32_t a = mem.read_u32(0xCD006C08u);
  const std::uint32_t b = mem.read_u32(0xCC006C08u); // Flipper alias shares the register file
  MPT_CHECK(b != a);
  mem.write_u32(0xCD006C00u, 0x00000021u); // PSTAT | SCRESET
  MPT_CHECK_EQ(mem.read_u32(0xCC006C00u) & 0x20u, 0u); // SCRESET self-clears
  MPT_CHECK(mem.read_u32(0xCD006C08u) <= 1u);

  // DSP: releasing HALT (DSPInit) makes the IROM post 0x8071FEED in the DSP->CPU mailbox.
  MPT_CHECK((mem.read_u16(0xCC00500Au) & 0x0004u) != 0u);
  mem.write_u16(0xCC00500Au, static_cast<std::uint16_t>((mem.read_u16(0xCC00500Au) & ~0x00ACu) |
                                                        0x0100u)); // clear HALT, DSPINTMSK
  MPT_CHECK_EQ(mem.read_u16(0xCC005004u), 0x8071u);
  MPT_CHECK_EQ(mem.read_u16(0xCC005006u), 0xFEEDu); // low-half read consumes the mail
  MPT_CHECK_EQ(mem.read_u16(0xCC005004u) & 0x8000u, 0u);

  // __DSP_boot_task: 0x80F3D001 followed by the init vector boots the task -> DSP_INIT + DSPINT.
  auto send_mail = [&](std::uint32_t mail) {
    mem.write_u16(0xCC005000u, static_cast<std::uint16_t>(mail >> 16));
    mem.write_u16(0xCC005002u, static_cast<std::uint16_t>(mail & 0xFFFFu));
    MPT_CHECK_EQ(mem.read_u16(0xCC005000u) & 0x8000u, 0u); // HLE DSP consumes instantly
  };
  send_mail(0x80F3A001u);
  send_mail(0x00001234u);
  MPT_CHECK_EQ(mmio.dsp_tasks_booted(), 0u);
  send_mail(0x80F3D001u);
  send_mail(0x00000010u);
  MPT_CHECK_EQ(mmio.dsp_tasks_booted(), 1u);
  MPT_CHECK_EQ(mem.read_u16(0xCC005004u), 0xDCD1u);
  MPT_CHECK_EQ(mem.read_u16(0xCC005006u), 0x0000u);
  MPT_CHECK((mem.read_u16(0xCC00500Au) & 0x0080u) != 0u); // DSPINT pending
  mem.write_u16(0xCC00500Au, static_cast<std::uint16_t>(mem.read_u16(0xCC00500Au) | 0x0080u));
  MPT_CHECK_EQ(mem.read_u16(0xCC00500Au) & 0x0080u, 0u); // write-1-to-clear
}

MPT_TEST(sdk_hle_wud_get_status_and_os_panic_discovery) {
  mpt::mem::GuestMemory mem;
  // WUDInit anchor ("BTA_Init() is started\n" xref + 2 bl) as in the BTE_Init test.
  const char bta_str[] = "BTA_Init() is started\n";
  mem.write_bytes(0x80007000u, bta_str, sizeof(bta_str));
  mem.write_u32(0x80006000u, 0x4E800020u);
  mem.write_u32(0x80006020u, 0x9421FFF0u);
  mem.write_u32(0x80006024u, 0x3C608000u);
  mem.write_u32(0x80006028u, 0x38637000u);
  mem.write_u32(0x8000602Cu, 0x4BFFFFD5u);
  mem.write_u32(0x80006030u, 0x48000031u);
  mem.write_u32(0x80006034u, 0x38210010u);
  mem.write_u32(0x80006038u, 0x4E800020u);
  mem.write_u32(0x80006060u, 0x38600001u);
  mem.write_u32(0x80006064u, 0x4E800020u);

  // WUDGetStatus at 0x80006100 (OSDisableInterrupts/OSRestoreInterrupts stubs at 0x80006000).
  const std::uint32_t wud_get_status[] = {
      0x9421FFF0u, 0x7C0802A6u, 0x90010014u, 0x93E1000Cu, 0x4BFFFEF1u, 0x3C80805Eu,
      0x38846A80u, 0x8BE40708u, 0x4BFFFEE1u, 0x7FE30774u, 0x83E1000Cu, 0x80010014u,
      0x7C0803A6u, 0x38210010u, 0x4E800020u};
  for (std::size_t i = 0; i < std::size(wud_get_status); ++i) {
    mem.write_u32(0x80006100u + static_cast<std::uint32_t>(i) * 4u, wud_get_status[i]);
  }

  // PPCHalt at 0x80006200; OSPanic at 0x80006300 (variadic, loc-string xref, 2x OSReport, PPCHalt).
  const std::uint32_t ppc_halt[] = {0x7C0004ACu, 0x60000000u, 0x38600000u, 0x60000000u,
                                    0x4BFFFFF4u};
  for (std::size_t i = 0; i < std::size(ppc_halt); ++i) {
    mem.write_u32(0x80006200u + static_cast<std::uint32_t>(i) * 4u, ppc_halt[i]);
  }
  const char loc_str[] = " in \"%s\" on line %d.\n";
  mem.write_bytes(0x80007101u, loc_str, sizeof(loc_str)); // preceded by NUL at 0x80007100
  mem.write_u32(0x80006400u, 0x4E800020u);               // OSReport stub (blr)
  const std::uint32_t os_panic[] = {
      0x9421FF70u, // stwu r1,-144(r1)
      0x7C0802A6u, // mflr r0
      0x40860024u, // bne cr1, +0x24 (skip FPR spill)
      0x3C608000u, // lis r3, 0x8000
      0x38637101u, // addi r3, r3, 0x7101
      0x480000EDu, // bl 0x80006400 (OSReport) from 0x80006314
      0x480000E9u, // bl 0x80006400 from 0x80006318
      0x4BFFFEE5u, // bl 0x80006200 (PPCHalt) from 0x8000631C
      0x4E800020u};
  for (std::size_t i = 0; i < std::size(os_panic); ++i) {
    mem.write_u32(0x80006300u + static_cast<std::uint32_t>(i) * 4u, os_panic[i]);
  }

  mpt::rt::RuntimeDispatcher disp;
  mpt::rt::WiiOsRuntime os;
  mpt::rt::SdkHleManager sdk;
  const auto summary = sdk.scan_and_install(mem, disp, os);

  MPT_CHECK(summary.symbols.contains("WUDGetStatus"));
  MPT_CHECK_EQ(summary.symbols.at("WUDGetStatus"), 0x80006100u);
  mpt::rt::PpcContext ctx{};
  MPT_CHECK(disp.call(0x80006100u, ctx, mem));
  MPT_CHECK_EQ(ctx.gpr[3], mpt::rt::SdkHleManager::kWpadStateSetup);

  MPT_CHECK(summary.symbols.contains("PPCHalt"));
  MPT_CHECK_EQ(summary.symbols.at("PPCHalt"), 0x80006200u);
  MPT_CHECK(summary.symbols.contains("OSPanic"));
  MPT_CHECK_EQ(summary.symbols.at("OSPanic"), 0x80006300u);
  MPT_CHECK_EQ(summary.symbols.at("OSReport"), 0x80006400u);

  disp.reset_run_state();
  disp.run(0x80006200u, ctx, mem); // HLE PPCHalt halts the run instead of spinning
  MPT_CHECK(disp.is_halted());
  MPT_CHECK(disp.halt_reason().find("PPCHalt") != std::string::npos);
}

namespace {
std::uint32_t g_thread_test_arg = 0;
} // namespace

MPT_TEST(guest_thread_switcher_spawns_and_resumes_coroutines) {
  mpt::mem::GuestMemory mem;
  g_thread_test_arg = 0;
  constexpr std::uint32_t kMainCtx = 0x80100000u;
  constexpr std::uint32_t kThreadCtx = 0x80200000u;

  // Fresh OSThread context as OSCreateThread leaves it: srr0 = entry, lr = exit, r1 = stack, r3 = arg.
  mem.write_u32(kThreadCtx + mpt::rt::os_context::kSrr0, 0x80300000u);
  mem.write_u32(kThreadCtx + mpt::rt::os_context::kLr, 0x80300100u);
  mem.write_u32(kThreadCtx + mpt::rt::os_context::kGpr + 1u * 4u, 0x80280000u);
  mem.write_u32(kThreadCtx + mpt::rt::os_context::kGpr + 3u * 4u, 42u);
  mem.write_u32(kThreadCtx + mpt::rt::os_context::kSrr1, 0x00009032u);

  mpt::rt::RuntimeDispatcher disp;
  auto& sw = mpt::rt::GuestThreadSwitcher::instance();
  sw.attach(disp);

  // Guest thread entry: record its argument, save its own context, switch back to the main thread.
  disp.register_function(0x80300000u, [](mpt::rt::PpcContext& ctx, mpt::mem::GuestMemory& m) {
    g_thread_test_arg = ctx.gpr[3];
    auto& s = mpt::rt::GuestThreadSwitcher::instance();
    s.on_context_saved(ctx, 0x80200000u);
    s.on_load_context(ctx, m, 0x80100000u);
  });

  mpt::rt::PpcContext main_ctx{};
  main_ctx.gpr[31] = 0xCAFEF00Du;
  sw.on_context_saved(main_ctx, kMainCtx);
  sw.on_load_context(main_ctx, mem, kThreadCtx); // spawns the coroutine, parks main until resumed

  MPT_CHECK_EQ(g_thread_test_arg, 42u);
  MPT_CHECK_EQ(main_ctx.gpr[31], 0xCAFEF00Du); // main registers untouched by the other thread
  MPT_CHECK_EQ(sw.threads_started(), 1u);
  MPT_CHECK_EQ(sw.switches(), 2u);

  // Reloading the running thread's own context is a no-op (SelectThread self-resume).
  sw.on_load_context(main_ctx, mem, kMainCtx);
  MPT_CHECK_EQ(sw.switches(), 2u);
}

namespace {

// Synthetic RSO: text (section 1) at file 0x80, data (section 2) at 0x98, relocations + name after.
std::vector<std::uint8_t> make_test_rso() {
  std::vector<std::uint8_t> b(0xE0, 0);
  auto w32 = [&](std::size_t off, std::uint32_t v) { mpt::mem::write_be32(b.data() + off, v); };
  w32(0x08, 3u);    // section_count
  w32(0x0C, 0x58u); // section_info_offset
  w32(0x10, 0xD0u); // name_offset
  w32(0x14, 6u);    // name_size
  b[0x20] = 1;      // prolog section
  w32(0x24, 0u);    // prolog offset
  w32(0x30, 0xA0u); // internal relocations
  w32(0x34, 36u);
  w32(0x38, 0xC4u); // external relocations
  w32(0x3C, 12u);
  w32(0x58 + 8, 0x80u); // section 1 (text)
  w32(0x58 + 12, 0x18u);
  w32(0x58 + 16, 0x98u); // section 2 (data)
  w32(0x58 + 20, 0x04u);
  w32(0x80, 0x48000001u); // bl <sec1+0x10>     (internal REL24)
  w32(0x84, 0x48000001u); // bl <import 0>      (external REL24)
  w32(0x88, 0x3C600000u); // lis r3, sec2@ha    (ADDR16_HA)
  w32(0x8C, 0x4E800020u); // blr
  w32(0x90, 0x38630000u); // addi r3, r3, sec2@l (ADDR16_LO)
  w32(0x94, 0x4E800020u); // blr
  const std::uint32_t intrel[][3] = {{0x80u, (1u << 8) | 10u, 0x10u},
                                     {0x8Au, (2u << 8) | 6u, 0u},
                                     {0x92u, (2u << 8) | 4u, 0u}};
  for (std::size_t i = 0; i < 3; ++i) {
    for (std::size_t k = 0; k < 3; ++k) {
      w32(0xA0 + i * 12 + k * 4, intrel[i][k]);
    }
  }
  w32(0xC4, 0x84u);
  w32(0xC8, (0u << 8) | 10u);
  w32(0xCC, 0u);
  const char name[] = "t.plf";
  std::copy(std::begin(name), std::end(name), b.begin() + 0xD0);
  return b;
}

std::uint32_t g_test_rso_bias = 0;

void rso_fn_entry(mpt::rt::PpcContext& ctx, mpt::mem::GuestMemory&) {
  ctx.gpr[3] = 0x5150u;
}

} // namespace

MPT_TEST(recomp_analyze_and_emit_relocatable_rso) {
  const auto bytes = make_test_rso();
  mpt::disc::RsoImage rso;
  std::string err;
  MPT_CHECK(rso.parse(bytes, &err));
  MPT_CHECK_EQ(rso.internal_relocations().size(), 3u);
  MPT_CHECK_EQ(rso.external_relocations().size(), 1u);
  MPT_CHECK(rso.name() == "t.plf");

  const auto analysis = mpt::recomp::analyze_rso(rso, bytes, 0x40000000u);
  MPT_CHECK(analysis.reloc.enabled);
  MPT_CHECK(analysis.find_function(0x40000080u) != nullptr); // prolog
  MPT_CHECK(analysis.find_function(0x40000090u) != nullptr); // internal REL24 target
  // Internal REL24 resolved section-relative: bl +0x10.
  MPT_CHECK_EQ(*analysis.read_word(0x40000080u), 0x48000011u);
  using Kind = mpt::recomp::RelocSiteKind;
  MPT_CHECK(analysis.reloc.sites.at(0x40000084u) == Kind::ExtBranch);
  MPT_CHECK(analysis.reloc.sites.at(0x40000088u) == Kind::Imm16);
  MPT_CHECK(analysis.reloc.sites.at(0x40000090u) == Kind::Imm16);

  const auto tmp_dir = std::filesystem::temp_directory_path() / "mpt_unit_recomp_rso";
  std::filesystem::remove_all(tmp_dir);
  mpt::recomp::EmitOptions opts;
  opts.module_prefix = "unit_test_rso";
  opts.output_dir = tmp_dir;
  mpt::recomp::EmitStats stats;
  MPT_CHECK(mpt::recomp::emit_cpp_module(analysis, opts, stats, &err));
  MPT_CHECK_EQ(stats.fallback_insns, 0u);
  auto slurp = [](const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
  };
  const std::string chunk = slurp(tmp_dir / "unit_test_rso_000.cpp");
  const std::string table = slurp(tmp_dir / "unit_test_rso_table.cpp");
  MPT_CHECK(chunk.find("g_rso_bias + 0x40000090u") != std::string::npos);       // biased call
  MPT_CHECK(chunk.find("mem.read_u16((mpt::generated::unit_test_rso::g_rso_bias + 0x40000088u) + 2u)") !=
            std::string::npos);                                                  // runtime immediate
  MPT_CHECK(chunk.find("const std::uint32_t w = mem.read_u32(site);") != std::string::npos); // import
  MPT_CHECK(table.find("kRsoModule") != std::string::npos);
  MPT_CHECK(table.find("mpt_gamelib_tables") == std::string::npos);
  std::filesystem::remove_all(tmp_dir);
}

MPT_TEST(recomp_rso_function_after_imported_tail_branch) {
  // Text: [0x80] b <import> (external REL24, tail call); [0x84] li r3,0; [0x88] blr.
  // Data: [0x90] .long text+4 (internal ADDR32): the second function is reached only through it.
  std::vector<std::uint8_t> b(0xD0, 0);
  auto w32 = [&](std::size_t off, std::uint32_t v) { mpt::mem::write_be32(b.data() + off, v); };
  w32(0x08, 3u);
  w32(0x0C, 0x58u);
  w32(0x10, 0xC0u);
  w32(0x14, 6u);
  b[0x20] = 1;
  w32(0x24, 0u);
  w32(0x30, 0xA0u); // internal relocations
  w32(0x34, 12u);
  w32(0x38, 0xACu); // external relocations
  w32(0x3C, 12u);
  w32(0x58 + 8, 0x80u);
  w32(0x58 + 12, 0x0Cu);
  w32(0x58 + 16, 0x90u);
  w32(0x58 + 20, 0x04u);
  w32(0x80, 0x48000000u);
  w32(0x84, 0x38600000u);
  w32(0x88, 0x4E800020u);
  w32(0xA0, 0x90u);
  w32(0xA4, (1u << 8) | 1u); // ADDR32 -> section 1 + 4
  w32(0xA8, 0x04u);
  w32(0xAC, 0x80u);
  w32(0xB0, (0u << 8) | 10u); // REL24 -> import 0
  w32(0xB4, 0u);
  const char name[] = "u.plf";
  std::copy(std::begin(name), std::end(name), b.begin() + 0xC0);
  mpt::disc::RsoImage rso;
  std::string err;
  MPT_CHECK(rso.parse(b, &err));
  const auto analysis = mpt::recomp::analyze_rso(rso, b, 0x40000000u);
  MPT_CHECK(analysis.reloc.sites.at(0x40000080u) == mpt::recomp::RelocSiteKind::ExtBranch);
  MPT_CHECK(analysis.find_function(0x40000080u) != nullptr);
  MPT_CHECK(analysis.find_function(0x40000084u) != nullptr); // not merged into the tail call
}

MPT_TEST(rso_binder_binds_linked_module_and_resolves_veneers) {
  mpt::mem::GuestMemory mem;
  mpt::rt::RuntimeDispatcher disp;
  disp.register_function(0x80006000u, &dummy_fn_a);

  // Linked module header in MEM2 (+0x08 section count, +0x10 absolute name pointer).
  constexpr std::uint32_t kBase = 0x90100000u;
  mem.write_u32(kBase + 0x08u, 3u);
  mem.write_u32(kBase + 0x10u, kBase + 0xD0u);
  const char name[] = "t.plf";
  mem.write_bytes(kBase + 0xD0u, name, sizeof(name));

  static const mpt::rt::GuestFunctionEntry kEntries[] = {{0x40000080u, &rso_fn_entry}};
  static const mpt::rt::MptRsoModule kModule{"t.plf", "unit_rso", 0x40000000u, 0xE0u, 3u, 0xD0u,
                                             kEntries, 1u, &g_test_rso_bias, nullptr};
  const mpt::rt::MptRsoModule* const mods[] = {&kModule};
  auto& binder = mpt::rt::RsoModuleBinder::instance();
  binder.reset();
  binder.add_modules(mods);
  binder.install(disp);

  mpt::rt::PpcContext ctx{};
  MPT_CHECK(disp.call(kBase + 0x80u, ctx, mem));
  MPT_CHECK_EQ(ctx.gpr[3], 0x5150u);
  MPT_CHECK_EQ(g_test_rso_bias, kBase - 0x40000000u);
  MPT_CHECK_EQ(binder.bound_count(), 1u);
  MPT_CHECK(disp.resolve(kBase + 0x80u) == &rso_fn_entry);

  // Far-call veneer: stw r12,4(r1); lis r12,0x8000; addi r12,r12,0x6000; mtctr r12; lwz r12,4(r1); bctr
  const std::uint32_t veneer[] = {0x91810004u, 0x3D808000u, 0x398C6000u,
                                  0x7D8903A6u, 0x81810004u, 0x4E800420u};
  for (std::size_t i = 0; i < std::size(veneer); ++i) {
    mem.write_u32(0x90200000u + static_cast<std::uint32_t>(i) * 4u, veneer[i]);
  }
  ctx.gpr[3] = 0;
  MPT_CHECK(disp.call(0x90200000u, ctx, mem));
  MPT_CHECK_EQ(ctx.gpr[3], 0x1111u);
  MPT_CHECK_EQ(ctx.ctr, 0x80006000u);
  MPT_CHECK_EQ(binder.veneer_count(), 1u);

  // Unknown MEM2 code stays a missing target.
  MPT_CHECK(!disp.call(0x90300000u, ctx, mem));
  MPT_CHECK_EQ(disp.missing_target_count(), 1u);

  // Relinking the module elsewhere moves its functions.
  constexpr std::uint32_t kBase2 = 0x90400000u;
  mem.write_u32(kBase2 + 0x08u, 3u);
  mem.write_u32(kBase2 + 0x10u, kBase2 + 0xD0u);
  mem.write_bytes(kBase2 + 0xD0u, name, sizeof(name));
  MPT_CHECK(disp.call(kBase2 + 0x80u, ctx, mem));
  MPT_CHECK_EQ(g_test_rso_bias, kBase2 - 0x40000000u);
  MPT_CHECK(disp.resolve(kBase + 0x80u) == nullptr);
  binder.reset();
  disp.set_miss_resolver({});
}

MPT_TEST(static_module_symbols_and_wpad_probe_hle) {
  std::vector<std::uint8_t> dol_bytes(0x120, 0);
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x90, 0x18u);
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);
  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));

  // `.sel`: one text export (section 1 + 0x10) and one data export (section 5).
  std::vector<std::uint8_t> sel(0xA0, 0);
  mpt::mem::write_be32(sel.data() + 0x08, 6u);
  mpt::mem::write_be32(sel.data() + 0x0C, 0x58u);
  mpt::mem::write_be32(sel.data() + 0x40, 0x88u - 0x18u); // exports at 0x70
  mpt::mem::write_be32(sel.data() + 0x44, 32u);
  mpt::mem::write_be32(sel.data() + 0x48, 0x90u);
  mpt::mem::write_be32(sel.data() + 0x70, 0u);  // "Foo"
  mpt::mem::write_be32(sel.data() + 0x74, 0x10u);
  mpt::mem::write_be32(sel.data() + 0x78, 1u);
  mpt::mem::write_be32(sel.data() + 0x80, 4u);  // "Bar"
  mpt::mem::write_be32(sel.data() + 0x84, 0x10u);
  mpt::mem::write_be32(sel.data() + 0x88, 5u);
  const char names[] = "Foo\0Bar";
  std::copy(std::begin(names), std::end(names), sel.begin() + 0x90);
  mpt::disc::RsoImage sel_img;
  MPT_CHECK(sel_img.parse(sel, &err));
  const auto syms = mpt::disc::resolve_static_module_text_symbols(sel_img, dol);
  MPT_CHECK_EQ(syms.size(), 1u);
  MPT_CHECK_EQ(syms.at("Foo"), 0x80003110u);

  mpt::mem::GuestMemory mem;
  mpt::rt::RuntimeDispatcher disp;
  mpt::rt::WiiOsRuntime os;
  mpt::rt::SdkHleManager sdk;
  sdk.set_static_symbols({{"WPADProbe", 0x80006400u}});
  const auto summary = sdk.scan_and_install(mem, disp, os);
  MPT_CHECK_EQ(summary.symbols.at("WPADProbe"), 0x80006400u);
  mpt::rt::PpcContext ctx{};
  mem.write_u32(0x80007000u, 0xDEADBEEFu);
  ctx.gpr[3] = 0u;
  ctx.gpr[4] = 0x80007000u;
  MPT_CHECK(disp.call(0x80006400u, ctx, mem));
  MPT_CHECK_EQ(ctx.gpr[3], 0u);
  MPT_CHECK_EQ(mem.read_u32(0x80007000u), 1u); // WPAD_DEV_FREESTYLE (remote + Nunchuk)
  ctx.gpr[3] = 1u;
  MPT_CHECK(disp.call(0x80006400u, ctx, mem));
  MPT_CHECK_EQ(ctx.gpr[3], 0xFFFFFFFFu); // WPAD_ERR_NO_CONTROLLER
}

namespace {
struct WpadCbRecord {
  std::uint32_t calls = 0;
  std::uint32_t r3 = 0xFFu;
  std::uint32_t r4 = 0xFFu;
  std::uint32_t lr = 0;
  std::uint32_t msr = 0;
};
WpadCbRecord g_wpad_connect_rec;
WpadCbRecord g_wpad_sample_rec;
void wpad_test_nop(mpt::rt::PpcContext&, mpt::mem::GuestMemory&) {}
void wpad_test_connect_cb(mpt::rt::PpcContext& ctx, mpt::mem::GuestMemory&) {
  ++g_wpad_connect_rec.calls;
  g_wpad_connect_rec.r3 = ctx.gpr[3];
  g_wpad_connect_rec.r4 = ctx.gpr[4];
  g_wpad_connect_rec.lr = ctx.lr;
  g_wpad_connect_rec.msr = ctx.msr;
  ctx.gpr[31] = 0x12345678u; // clobber: the interrupted context must be restored
}
void wpad_test_sample_cb(mpt::rt::PpcContext& ctx, mpt::mem::GuestMemory&) {
  ++g_wpad_sample_rec.calls;
  g_wpad_sample_rec.r3 = ctx.gpr[3];
  g_wpad_sample_rec.lr = ctx.lr;
}
} // namespace

MPT_TEST(sdk_hle_wpad_connect_sampling_and_read_emulation) {
  mpt::rt::SdkHleManager::reset_wpad_emulation();
  g_wpad_connect_rec = {};
  g_wpad_sample_rec = {};
  mpt::mem::GuestMemory mem;
  mem.write_u32(0x800000F8u, 243000000u); // bus clock -> TB = 60.75 MHz

  // WPADSetSamplingCallback at 0x80006020 references its debug string.
  const char sampling_str[] = "WPADSetSamplingCallback()\n";
  mem.write_bytes(0x80007000u, sampling_str, sizeof(sampling_str));
  mem.write_u32(0x80006000u, 0x4E800020u);
  const std::uint32_t set_sampling[] = {0x9421FFF0u, 0x3C608000u, 0x38637000u, 0x38210010u,
                                        0x4E800020u};
  for (std::size_t i = 0; i < std::size(set_sampling); ++i) {
    mem.write_u32(0x80006020u + static_cast<std::uint32_t>(i) * 4u, set_sampling[i]);
  }
  // WPADRead at 0x80006100: report index, cntlzw, *96, +0xA0 receive buffers, err byte.
  const std::uint32_t wpad_read[] = {0x9421FFE0u, 0x880308C8u, 0x7C000034u, 0x1C000060u,
                                     0x388300A0u, 0x88A300C9u, 0x38210020u, 0x4E800020u};
  for (std::size_t i = 0; i < std::size(wpad_read); ++i) {
    mem.write_u32(0x80006100u + static_cast<std::uint32_t>(i) * 4u, wpad_read[i]);
  }
  // A near miss (no err byte check) must not make the match ambiguous.
  const std::uint32_t decoy[] = {0x9421FFE0u, 0x880308C8u, 0x7C000034u, 0x1C000060u,
                                 0x388300A0u, 0x38210020u, 0x4E800020u};
  for (std::size_t i = 0; i < std::size(decoy); ++i) {
    mem.write_u32(0x80006180u + static_cast<std::uint32_t>(i) * 4u, decoy[i]);
  }

  mpt::rt::RuntimeDispatcher disp;
  disp.register_function(0x80006020u, &wpad_test_nop); // WPADSetSamplingCallback
  disp.register_function(0x80006100u, &wpad_test_nop); // WPADRead
  disp.register_function(0x80006200u, &wpad_test_nop); // WPADSetConnectCallback
  disp.register_function(0x80006300u, &wpad_test_connect_cb);
  disp.register_function(0x80006400u, &wpad_test_sample_cb);
  mpt::rt::WiiOsRuntime os;
  mpt::rt::SdkHleManager sdk;
  sdk.set_static_symbols({{"WPADSetConnectCallback", 0x80006200u}});
  const auto summary = sdk.scan_and_install(mem, disp, os);
  MPT_CHECK_EQ(summary.symbols.at("WPADSetConnectCallback"), 0x80006200u);
  MPT_CHECK_EQ(summary.symbols.at("WPADSetSamplingCallback"), 0x80006020u);
  MPT_CHECK_EQ(summary.symbols.at("WPADRead"), 0x80006100u);

  mpt::rt::PpcContext ctx{};
  ctx.gpr[1] = 0x80100000u;
  ctx.msr = 0x8000u;
  ctx.lr = 0x80001234u;
  // Nothing registered yet: no deferred events.
  mpt::rt::SdkHleManager::deliver_deferred_events(disp, ctx, mem);
  MPT_CHECK_EQ(g_wpad_connect_rec.calls, 0u);

  // KPAD registers its connect callback -> next IRQ check delivers (chan 0, WPAD_ERR_NONE).
  ctx.gpr[3] = 0u;
  ctx.gpr[4] = 0x80006300u;
  MPT_CHECK(disp.call(0x80006200u, ctx, mem));
  ctx.gpr[31] = 0u;
  mpt::rt::SdkHleManager::deliver_deferred_events(disp, ctx, mem);
  MPT_CHECK_EQ(g_wpad_connect_rec.calls, 1u);
  MPT_CHECK_EQ(g_wpad_connect_rec.r3, 0u);
  MPT_CHECK_EQ(g_wpad_connect_rec.r4, 0u);
  MPT_CHECK_EQ(g_wpad_connect_rec.lr, 0x80003000u);
  MPT_CHECK_EQ(g_wpad_connect_rec.msr & 0x8000u, 0u); // EE masked inside the callback
  MPT_CHECK_EQ(ctx.gpr[31], 0u);                      // interrupted context restored
  MPT_CHECK_EQ(ctx.lr, 0x80001234u);
  MPT_CHECK_EQ(ctx.gpr[1], 0x80100000u);
  mpt::rt::SdkHleManager::deliver_deferred_events(disp, ctx, mem);
  MPT_CHECK_EQ(g_wpad_connect_rec.calls, 1u); // delivered once

  // Sampling callback: invoked at 100 Hz of guest timebase (607500 ticks at 60.75 MHz).
  ctx.gpr[3] = 0u;
  ctx.gpr[4] = 0x80006400u;
  MPT_CHECK(disp.call(0x80006020u, ctx, mem));
  ctx.tbl = 1000u;
  mpt::rt::SdkHleManager::deliver_deferred_events(disp, ctx, mem);
  MPT_CHECK_EQ(g_wpad_sample_rec.calls, 1u);
  MPT_CHECK_EQ(g_wpad_sample_rec.r3, 0u);
  MPT_CHECK_EQ(g_wpad_sample_rec.lr, 0x80003000u);
  ctx.tbl = 1000u + 607499u;
  mpt::rt::SdkHleManager::deliver_deferred_events(disp, ctx, mem);
  MPT_CHECK_EQ(g_wpad_sample_rec.calls, 1u);
  ctx.tbl = 1000u + 607500u;
  mpt::rt::SdkHleManager::deliver_deferred_events(disp, ctx, mem);
  MPT_CHECK_EQ(g_wpad_sample_rec.calls, 2u);

  // WPADRead -> WpadHle status (neutral source) with forced A button on channel 0.
  mpt::rt::SdkHleManager::set_wpad_forced_buttons(mpt::rt::wpad_btn::kA);
  mem.write_u16(0x80008000u, 0u);
  ctx.gpr[3] = 0u;
  ctx.gpr[4] = 0x80008000u;
  MPT_CHECK(disp.call(0x80006100u, ctx, mem));
  MPT_CHECK_EQ(mem.read_u16(0x80008000u), mpt::rt::wpad_btn::kA);

  const auto stats = mpt::rt::SdkHleManager::wpad_stats();
  MPT_CHECK_EQ(stats.connect_registrations, 1u);
  MPT_CHECK_EQ(stats.connect_deliveries, 1u);
  MPT_CHECK(stats.connected);
  MPT_CHECK_EQ(stats.samples_delivered, 2u);
  MPT_CHECK_EQ(stats.reads, 1u);

  mpt::rt::SdkHleManager::set_wpad_forced_buttons(0u);
  mpt::rt::SdkHleManager::reset_wpad_emulation();
}

MPT_TEST(dispatcher_profile_range_counts_calls) {
  mpt::mem::GuestMemory mem;
  mpt::rt::RuntimeDispatcher disp;
  disp.register_function(0x80006000u, &wpad_test_nop);
  disp.register_function(0x80009000u, &wpad_test_nop);
  disp.set_profile_range(0x80006000u, 0x80007000u);
  mpt::rt::PpcContext ctx{};
  MPT_CHECK(disp.call(0x80006000u, ctx, mem));
  MPT_CHECK(disp.call(0x80006000u, ctx, mem));
  MPT_CHECK(disp.call(0x80009000u, ctx, mem));
  MPT_CHECK_EQ(disp.profile_counts().size(), 1u);
  MPT_CHECK_EQ(disp.profile_counts().at(0x80006000u), 2u);
}

MPT_TEST(ax_hle_adpcm_nibble_decode) {
  std::int16_t yn1 = 0;
  std::int16_t yn2 = 0;
  MPT_CHECK_EQ(mpt::rt::ax_decode_adpcm_nibble(1, 0, 0, 0, yn1, yn2), 1);
  MPT_CHECK_EQ(yn1, 1);
  yn1 = 100;
  yn2 = 7;
  // coef1 = 1.0 in 5.11 fixed point: previous sample carried forward plus the scaled nibble.
  MPT_CHECK_EQ(mpt::rt::ax_decode_adpcm_nibble(1, 2, 2048, 0, yn1, yn2), 104);
  MPT_CHECK_EQ(yn2, 100);
  // Negative nibble (0xF = -1), saturating at the s16 range.
  yn1 = -32768;
  yn2 = 0;
  MPT_CHECK_EQ(mpt::rt::ax_decode_adpcm_nibble(0xF, 11, 2048, 0, yn1, yn2), -32768);
}

namespace {
void ax_write_test_pb(mpt::mem::GuestMemory& mem, std::uint32_t pb, std::uint32_t start, std::uint32_t end) {
  for (std::uint32_t i = 0; i < 0x140u; i += 4u) {
    mem.write_u32(pb + i, 0u);
  }
  mem.write_u16(pb + 0x08u, 2u);       // src_type: no rate conversion
  mem.write_u16(pb + 0x10u, 1u);       // running
  mem.write_u16(pb + 0x14u, 0x8000u);  // main left volume (1.0)
  mem.write_u16(pb + 0x18u, 0x4000u);  // main right volume (0.5)
  mem.write_u16(pb + 0x6Au, 0x8000u);  // new Wii PB envelope volume (1.0)
  mem.write_u16(pb + 0x70u, 0x000Au);  // PCM16
  mem.write_u32(pb + 0x76u, end);
  mem.write_u32(pb + 0x7Au, start);
}
} // namespace

MPT_TEST(ax_hle_command_list_mixes_pcm16_voice_and_replies) {
  mpt::mem::GuestMemory mem;
  // The upper word looks like PCM16 at the old PB's format offset. Only the command
  // dialect distinguishes the layouts when both offsets contain a valid format word.
  constexpr std::uint32_t kSamples = 0xA0000u;
  for (std::uint32_t i = 0; i < 256u; ++i) {
    mem.write_u16(0x80000000u + (kSamples + i) * 2u, 1000u);
  }
  ax_write_test_pb(mem, 0x80012000u, kSamples, kSamples + 199u);

  const std::uint16_t cmdlist[] = {
      0x0000, 0x0001, 0x1000,                         // SETUP
      0x0004, 0x0001, 0x2000,                         // PROCESS pb list
      0x000B, 0x8000, 0x0001, 0x3000, 0x0001, 0x4000, // OUTPUT vol, surround, lr
      0x000E};                                        // END
  for (std::size_t i = 0; i < std::size(cmdlist); ++i) {
    mem.write_u16(0x80010000u + static_cast<std::uint32_t>(i) * 2u, cmdlist[i]);
  }

  mpt::rt::AxDspHle ax;
  std::vector<std::uint32_t> replies;
  ax.handle_mail(0xBABE0020u, mem, replies);
  MPT_CHECK(replies.empty());
  ax.handle_mail(0x00010000u, mem, replies);
  MPT_CHECK_EQ(replies.size(), 2u);
  MPT_CHECK_EQ(replies[0], mpt::rt::AxDspHle::kDspSync);
  MPT_CHECK_EQ(replies[1], mpt::rt::AxDspHle::kDspYield);
  MPT_CHECK_EQ(ax.stats().format, static_cast<int>(mpt::rt::AxDspHle::kFormatNew));
  MPT_CHECK_EQ(ax.stats().voices_mixed, 1u);
  MPT_CHECK_EQ(ax.stats().frames_output, 1u);

  // Interleaved big-endian output in AI DMA order (right, left) for all 96 frames.
  MPT_CHECK_EQ(mem.read_u16(0x80014000u), 500u);
  MPT_CHECK_EQ(mem.read_u16(0x80014002u), 1000u);
  MPT_CHECK_EQ(mem.read_u16(0x80014002u + 95u * 4u), 1000u);
  MPT_CHECK_EQ(ax.stats().peak, 1000);
  // The DSP advanced the voice by one frame and kept it running.
  MPT_CHECK_EQ(mem.read_u32(0x8001207Au), kSamples + 96u);
  MPT_CHECK_EQ(mem.read_u16(0x80012010u), 1u);

  // A one-shot voice ending mid-frame stops, and the rest of the frame is silent.
  ax_write_test_pb(mem, 0x80012000u, kSamples, kSamples + 49u);
  replies.clear();
  ax.handle_mail(0xBABE0020u, mem, replies);
  ax.handle_mail(0x80010000u, mem, replies); // virtual addresses are accepted too
  MPT_CHECK_EQ(mem.read_u16(0x80012010u), 0u);
  MPT_CHECK_EQ(mem.read_u16(0x80014002u + 49u * 4u), 1000u);
  MPT_CHECK_EQ(mem.read_u16(0x80014002u + 50u * 4u), 0u);

  // Resume request -> DSP_RESUME; garbage command lists are counted but still answered.
  replies.clear();
  ax.handle_mail(mpt::rt::AxDspHle::kMailResume, mem, replies);
  MPT_CHECK_EQ(replies.size(), 1u);
  MPT_CHECK_EQ(replies[0], mpt::rt::AxDspHle::kDspResume);
  mem.write_u16(0x80018000u, 0x00FFu);
  replies.clear();
  ax.handle_mail(0xBABE0020u, mem, replies);
  ax.handle_mail(0x00018000u, mem, replies);
  MPT_CHECK_EQ(ax.stats().unknown_lists, 1u);
  MPT_CHECK_EQ(replies.size(), 2u);
}

MPT_TEST(ax_hle_gamecube_dialect_mixes_5ms_frames_with_updates) {
  mpt::mem::GuestMemory mem;
  constexpr std::uint32_t kSamples = 0x10000u; // sample address -> byte 0x20000
  for (std::uint32_t i = 0; i < 512u; ++i) {
    mem.write_u16(0x80020000u + i * 2u, 1000u);
  }
  // GameCube PB: running at +0x0E, mixer pairs from +0x12, updates at +0x44, envelope at +0x64,
  // sample addresses at +0x6E.
  constexpr std::uint32_t pb = 0x80012000u;
  constexpr std::uint32_t end = kSamples + 999u;
  mem.write_u16(pb + 0x08u, 2u);      // src_type: no rate conversion
  mem.write_u16(pb + 0x0Eu, 1u);      // running
  mem.write_u16(pb + 0x12u, 0x8000u); // main left volume (1.0)
  mem.write_u16(pb + 0x16u, 0x4000u); // main right volume (0.5)
  mem.write_u16(pb + 0x46u, 1u);      // one update in the second millisecond
  mem.write_u16(pb + 0x4Eu, 0x8001u);
  mem.write_u16(pb + 0x50u, 0x6000u);
  mem.write_u16(0x80016000u, 0x16u / 2u); // -> main right volume
  mem.write_u16(0x80016002u, 0x2000u);    //    0.25
  mem.write_u16(pb + 0x64u, 0x8000u); // envelope volume (1.0)
  mem.write_u16(pb + 0x70u, 0x000Au); // PCM16
  mem.write_u16(pb + 0x76u, static_cast<std::uint16_t>(end >> 16));
  mem.write_u16(pb + 0x78u, static_cast<std::uint16_t>(end));
  mem.write_u16(pb + 0x7Au, static_cast<std::uint16_t>(kSamples >> 16));
  mem.write_u16(pb + 0x7Cu, static_cast<std::uint16_t>(kSamples));

  const std::uint16_t list1[] = {
      0x0000, 0x8001, 0x7000, // SETUP (all-zero bus seeds)
      0x0002, 0x8001, 0x2000, // PB_ADDR
      0x0003,                 // PROCESS
      0x000D, 0x8001, 0x0100, 0x0005}; // MORE -> second list
  const std::uint16_t list2[] = {
      0x000E, 0x8001, 0x3000, 0x8001, 0x4000, // OUTPUT surround, lr
      0x000F};                                // END
  for (std::size_t i = 0; i < std::size(list1); ++i) {
    mem.write_u16(0x80010000u + static_cast<std::uint32_t>(i) * 2u, list1[i]);
  }
  for (std::size_t i = 0; i < std::size(list2); ++i) {
    mem.write_u16(0x80010100u + static_cast<std::uint32_t>(i) * 2u, list2[i]);
  }

  mpt::rt::AxDspHle ax;
  std::vector<std::uint32_t> replies;
  ax.handle_mail(0xBABE000Bu, mem, replies);
  ax.handle_mail(0x00010000u, mem, replies);
  MPT_CHECK_EQ(ax.stats().format, static_cast<int>(mpt::rt::AxDspHle::kFormatGc));
  MPT_CHECK_EQ(ax.stats().unknown_lists, 0u);
  MPT_CHECK_EQ(replies.size(), 1u); // the GameCube microcode only yields
  MPT_CHECK_EQ(replies[0], mpt::rt::AxDspHle::kDspYield);
  MPT_CHECK_EQ(ax.stats().voices_mixed, 1u);
  MPT_CHECK_EQ(ax.stats().frames_output, 1u);
  // Right first. First millisecond: R 0.5; from the second: R 0.25 (the update).
  MPT_CHECK_EQ(mem.read_u16(0x80014000u), 500u);
  MPT_CHECK_EQ(mem.read_u16(0x80014002u), 1000u);
  MPT_CHECK_EQ(mem.read_u16(0x80014000u + 31u * 4u), 500u);
  MPT_CHECK_EQ(mem.read_u16(0x80014000u + 32u * 4u), 250u);
  MPT_CHECK_EQ(mem.read_u16(0x80014002u + 159u * 4u), 1000u);
  MPT_CHECK_EQ(mem.read_u16(pb + 0x16u), 0x2000u); // the update stays in the PB
  // The voice advanced by 160 samples (5 ms) and keeps running.
  MPT_CHECK_EQ(mem.read_u16(pb + 0x7Cu), static_cast<std::uint16_t>(kSamples + 160u));
  MPT_CHECK_EQ(mem.read_u16(pb + 0x0Eu), 1u);
}

MPT_TEST(mmio_ai_dma_paces_blocks_and_raises_aidint) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mmio.attach(mem);
  std::vector<std::pair<std::uint32_t, std::uint32_t>> dmas;
  mmio.set_ai_dma_callback([&dmas](std::uint32_t addr, std::uint32_t bytes) { dmas.emplace_back(addr, bytes); });

  mem.write_u32(0xCC006C00u, 0x40u);      // AI_CR: 32 kHz DMA
  mem.write_u32(0xCC005030u, 0x00020000u); // DMA start address
  mem.write_u16(0xCC00500Au, static_cast<std::uint16_t>(mem.read_u16(0xCC00500Au) | 0x0010u)); // AIDINTMSK
  mem.write_u16(0xCC005036u, 0x8000u | 12u); // enable, 12 x 32 bytes = 96 stereo frames

  constexpr std::uint32_t kTbHz = 60750000u;
  constexpr std::uint64_t kPeriod = 96ull * kTbHz / 32000u;
  MPT_CHECK_EQ(mem.read_u16(0xCC005036u), 0x800Cu);
  MPT_CHECK_EQ(mem.read_u32(0xCC006C00u) & 0x40u, 0x40u);
  mmio.advance_audio(1000u, kTbHz);
  MPT_CHECK_EQ(dmas.size(), 1u);
  MPT_CHECK_EQ(dmas[0].first, 0x80020000u);
  MPT_CHECK_EQ(dmas[0].second, 384u);
  MPT_CHECK((mem.read_u16(0xCC00500Au) & 0x0008u) != 0u); // AIDINT
  mmio.advance_audio(1000u + kPeriod - 1u, kTbHz);
  MPT_CHECK_EQ(dmas.size(), 1u);
  mmio.advance_audio(1000u + kPeriod, kTbHz);
  MPT_CHECK_EQ(dmas.size(), 2u);
  MPT_CHECK_EQ(mmio.ai_dma_blocks(), 2u);

  mem.write_u16(0xCC005036u, 12u); // disable
  mmio.advance_audio(1000u + 4u * kPeriod, kTbHz);
  MPT_CHECK_EQ(dmas.size(), 2u);
}

MPT_TEST(guest_clock_realtime_paces_timebase_and_vi) {
  mpt::rt::PpcContext ctx{};
  ctx.tbl = 5000u;
  mpt::rt::GuestClock clock;
  // Deterministic: every tick is a retrace and mftb steps by 64.
  clock.set_deterministic(ctx);
  MPT_CHECK(clock.vi_due(0u));
  MPT_CHECK_EQ(mpt::rt::ppc_read_tbl(ctx), 5064u);

  constexpr std::uint64_t kStart = 1'000'000'000u;
  clock.start_realtime(ctx, kStart, 60750000u);
  MPT_CHECK(clock.mode() == mpt::rt::GuestClock::Mode::RealTime);
  MPT_CHECK_EQ(mpt::rt::ppc_read_tbl(ctx), 5065u); // one tick per read
  // 10 ms of host time = 607500 ticks past the TB value at start.
  clock.sync(ctx, kStart + 10'000'000u);
  MPT_CHECK_EQ(ctx.tbl, 5064u + 607500u);
  clock.sync(ctx, kStart + 5'000'000u); // never moves backwards
  MPT_CHECK_EQ(ctx.tbl, 5064u + 607500u);
  // Long sessions: 100 s does not overflow.
  clock.sync(ctx, kStart + 100'000'000'000ull);
  const std::uint64_t tb = (static_cast<std::uint64_t>(ctx.tbu) << 32) | ctx.tbl;
  MPT_CHECK_EQ(tb, 5064ull + 6'075'000'000ull);

  // VI: one retrace per 59.94 Hz field, no burst after a stall.
  const std::uint64_t before = clock.retraces();
  MPT_CHECK(!clock.vi_due(kStart + 1'000'000u));
  MPT_CHECK(clock.vi_due(kStart + mpt::rt::GuestClock::kNtscFieldNs));
  MPT_CHECK(!clock.vi_due(kStart + mpt::rt::GuestClock::kNtscFieldNs + 1u));
  MPT_CHECK(clock.vi_due(kStart + 2u * mpt::rt::GuestClock::kNtscFieldNs));
  const std::uint64_t stall = kStart + 100u * mpt::rt::GuestClock::kNtscFieldNs;
  MPT_CHECK(clock.vi_due(stall));
  MPT_CHECK(!clock.vi_due(stall + 1u));
  MPT_CHECK_EQ(clock.retraces() - before, 3u);
}

MPT_TEST(mmio_cp_fifo_breakpoint_raises_cp_interrupt) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mmio.attach(mem);
  mem.write_u32(0xCC00300Cu, 0x00400000u); // PI FIFO base
  mem.write_u32(0xCC003010u, 0x004000E0u); // end: the last burst (GXInitFifoBase: base + size - 4)
  mem.write_u32(0xCC003014u, 0x00400000u); // write pointer

  // GXEnableBreakPt: BP_LO/BP_HI = 0x00400040, CP_CR |= BP enable | BP interrupt | read enable.
  mem.write_u16(0xCC00003Cu, 0x0040u);
  mem.write_u16(0xCC00003Eu, 0x0040u);
  mem.write_u16(0xCC000002u, 0x0023u);
  MPT_CHECK_EQ(mmio.cp_breakpoints(), 0u);
  MPT_CHECK_EQ(mem.read_u16(0xCC000000u) & 0x10u, 0u);

  // 64 bytes through the gather pipe reach the breakpoint.
  for (int i = 0; i < 15; ++i) {
    mem.write_u32(0xCC008000u, 0u);
  }
  MPT_CHECK_EQ(mmio.cp_breakpoints(), 0u);
  MPT_CHECK_EQ(mem.read_u32(0xCC003014u), 0x00400020u);
  mem.write_u32(0xCC008000u, 0u);
  MPT_CHECK_EQ(mem.read_u32(0xCC003014u), 0x00400040u);
  MPT_CHECK_EQ(mmio.cp_breakpoints(), 1u);
  MPT_CHECK_EQ(mem.read_u16(0xCC000000u) & 0x10u, 0x10u);

  // Disabling the breakpoint clears its status; re-arming at the current pointer hits at once.
  mem.write_u16(0xCC000002u, 0x0001u);
  MPT_CHECK_EQ(mem.read_u16(0xCC000000u) & 0x10u, 0u);
  mem.write_u16(0xCC000002u, 0x0023u);
  MPT_CHECK_EQ(mmio.cp_breakpoints(), 2u);

  // The burst stored at the FIFO end returns the write pointer to the base and toggles WRAP (bit 29).
  mem.write_u16(0xCC000002u, 0x0001u);
  for (int i = 0; i < 40; ++i) {
    mem.write_u32(0xCC008000u, 0u);
  }
  MPT_CHECK_EQ(mem.read_u32(0xCC003014u), 0x004000E0u);
  for (int i = 0; i < 8; ++i) {
    mem.write_u32(0xCC008000u, 0u);
  }
  MPT_CHECK_EQ(mem.read_u32(0xCC003014u), 0x20400000u);

  // GXRedirectWriteGatherPipe: base 0, end 0x04000000, the write pointer at a RAM buffer. Bursts
  // are stored there, and moving the pointer drops a partial burst.
  mem.write_u32(0xCC00300Cu, 0u);
  mem.write_u32(0xCC003010u, 0x04000000u);
  mem.write_u32(0xCC008000u, 0xDEADBEEFu);
  mem.write_u32(0xCC003014u, 0x00500000u);
  for (std::uint32_t i = 0; i < 8; ++i) {
    mem.write_u32(0xCC008000u, 0x11110000u + i);
  }
  MPT_CHECK_EQ(mem.read_u32(0x80500000u), 0x11110000u);
  MPT_CHECK_EQ(mem.read_u32(0x8050001Cu), 0x11110007u);
  MPT_CHECK_EQ(mem.read_u32(0xCC003014u), 0x00500020u);
}

MPT_TEST(sdk_hle_wpad_pulsed_forced_buttons) {
  mpt::rt::SdkHleManager::reset_wpad_emulation();
  mpt::mem::GuestMemory mem;
  const char sampling_str[] = "WPADSetSamplingCallback()\n";
  mem.write_bytes(0x80007000u, sampling_str, sizeof(sampling_str));
  mem.write_u32(0x80006000u, 0x4E800020u);
  const std::uint32_t set_sampling[] = {0x9421FFF0u, 0x3C608000u, 0x38637000u, 0x38210010u,
                                        0x4E800020u};
  for (std::size_t i = 0; i < std::size(set_sampling); ++i) {
    mem.write_u32(0x80006020u + static_cast<std::uint32_t>(i) * 4u, set_sampling[i]);
  }
  const std::uint32_t wpad_read[] = {0x9421FFE0u, 0x880308C8u, 0x7C000034u, 0x1C000060u,
                                     0x388300A0u, 0x88A300C9u, 0x38210020u, 0x4E800020u};
  for (std::size_t i = 0; i < std::size(wpad_read); ++i) {
    mem.write_u32(0x80006100u + static_cast<std::uint32_t>(i) * 4u, wpad_read[i]);
  }
  mpt::rt::RuntimeDispatcher disp;
  disp.register_function(0x80006020u, &wpad_test_nop);
  disp.register_function(0x80006100u, &wpad_test_nop);
  mpt::rt::WiiOsRuntime os;
  mpt::rt::SdkHleManager sdk;
  sdk.scan_and_install(mem, disp, os);

  mpt::rt::SdkHleManager::set_wpad_forced_buttons(mpt::rt::wpad_btn::kA, true);
  int pressed = 0;
  for (int i = 0; i < 100; ++i) {
    mpt::rt::PpcContext ctx{};
    ctx.gpr[3] = 0u;
    ctx.gpr[4] = 0x80008000u;
    mem.write_u16(0x80008000u, 0u);
    MPT_CHECK(disp.call(0x80006100u, ctx, mem));
    pressed += (mem.read_u16(0x80008000u) & mpt::rt::wpad_btn::kA) != 0u ? 1 : 0;
  }
  MPT_CHECK_EQ(pressed, 20);
  mpt::rt::SdkHleManager::set_wpad_forced_buttons(0u);
  mpt::rt::SdkHleManager::reset_wpad_emulation();
}

MPT_TEST(gx_fifo_display_list_indexed_transform_and_raster) {
  mpt::mem::GuestMemory mem;
  mpt::gx::GxFifoProcessor fifo;
  fifo.set_memory_reader([&mem](std::uint32_t addr, std::uint8_t* dst, std::uint32_t size) {
    const std::uint8_t* p = mem.translate_ram(addr, size);
    if (p == nullptr) {
      return false;
    }
    std::memcpy(dst, p, size);
    return true;
  });
  mpt::gx::GxFrameSnapshot snap{};
  int frames = 0;
  fifo.set_xfb_copy_callback([&](const mpt::gx::GxFrameSnapshot& s) {
    snap = s;
    ++frames;
  });
  auto f32 = [](float f) { return std::bit_cast<std::uint32_t>(f); };
  auto cp = [&](std::uint8_t reg, std::uint32_t v) {
    fifo.push_write(1u, 0x08u);
    fifo.push_write(1u, reg);
    fifo.push_write(4u, v);
  };
  auto xf = [&](std::uint16_t addr, std::initializer_list<std::uint32_t> words) {
    fifo.push_write(1u, 0x10u);
    fifo.push_write(2u, static_cast<std::uint32_t>(words.size() - 1u));
    fifo.push_write(2u, addr);
    for (std::uint32_t w : words) {
      fifo.push_write(4u, w);
    }
  };
  auto bp = [&](std::uint32_t v) {
    fifo.push_write(1u, 0x61u);
    fifo.push_write(4u, v);
  };

  // Position matrix array (CP array 12): x += 0.25.
  const float mtx[12] = {1, 0, 0, 0.25f, 0, 1, 0, 0, 0, 0, 1, 0};
  for (std::uint32_t i = 0; i < 12u; ++i) {
    mem.write_u32(0x80100000u + i * 4u, f32(mtx[i]));
  }
  // Position array (CP array 0): three XYZ F32 positions.
  const float pos[9] = {-0.5f, -0.5f, 0.0f, 0.5f, -0.5f, 0.0f, 0.0f, 0.5f, 0.0f};
  for (std::uint32_t i = 0; i < 9u; ++i) {
    mem.write_u32(0x80100100u + i * 4u, f32(pos[i]));
  }
  // Display list: indexed triangle 0,1,2 padded with NOPs to 32 bytes.
  const std::uint8_t dl[6] = {0x90u, 0x00u, 0x03u, 0x00u, 0x01u, 0x02u};
  for (std::uint32_t i = 0; i < 32u; ++i) {
    mem.write_u8(0x80100200u + i, i < 6u ? dl[i] : 0u);
  }

  cp(0xACu, 0x00100000u); // matrix array base (physical)
  cp(0xBCu, 48u);
  cp(0xA0u, 0x00100100u); // position array base
  cp(0xB0u, 12u);
  cp(0x50u, 2u << 9);      // position: 8-bit index
  cp(0x70u, 1u | (4u << 1)); // XYZ, F32
  cp(0x30u, 0u);           // position matrix 0
  // LOAD_INDX_A: matrix array index 0 -> XF 0x000, 12 words.
  fifo.push_write(1u, 0x20u);
  fifo.push_write(2u, 0u);
  fifo.push_write(2u, (11u << 12) | 0u);
  // Material color red from the register.
  xf(0x100Cu, {0xFF0000FFu});
  xf(0x100Eu, {0u});
  xf(0x1010u, {0u});
  // Viewport covering the 640x528 EFB (GX y up), orthographic projection with z -> -0.5.
  xf(0x101Au, {f32(320.0f), f32(-264.0f), f32(16777215.0f), f32(342.0f + 320.0f), f32(342.0f + 264.0f),
               f32(16777215.0f)});
  xf(0x1020u, {f32(1.0f), 0u, f32(1.0f), 0u, f32(-1.0f), f32(-0.5f), 1u});
  bp(0x49000000u);                      // copy source top-left 0,0
  bp(0x4A000000u | 639u | (527u << 10)); // 640x528
  // CALL_DL
  fifo.push_write(1u, 0x40u);
  fifo.push_write(4u, 0x00100200u);
  fifo.push_write(4u, 32u);
  bp(0x52004800u); // copy to XFB + clear

  MPT_CHECK_EQ(frames, 1);
  MPT_CHECK_EQ(fifo.stats().display_lists, 1u);
  MPT_CHECK_EQ(fifo.stats().indexed_loads, 1u);
  MPT_CHECK_EQ(fifo.stats().array_read_failures, 0u);
  MPT_CHECK_EQ(fifo.stats().draw_calls, 1u);
  MPT_CHECK_EQ(snap.width, 640u);
  MPT_CHECK_EQ(snap.height, 528u);
  MPT_CHECK_EQ(snap.vertices.size(), 3u);
  MPT_CHECK_NEAR(snap.vertices[0].pos[0], -0.25f, 0.0001f);
  MPT_CHECK_NEAR(snap.vertices[1].pos[0], 0.75f, 0.0001f);
  MPT_CHECK_NEAR(snap.vertices[2].pos[1], 0.5f, 0.0001f);
  MPT_CHECK_NEAR(snap.vertices[0].color[0], 1.0f, 0.002f);
  MPT_CHECK_NEAR(snap.vertices[0].color[1], 0.0f, 0.002f);

  // An EFB->texture copy neither presents nor counts as an XFB copy.
  bp(0x52000800u);
  MPT_CHECK_EQ(frames, 1);
  MPT_CHECK_EQ(fifo.stats().efb_texture_copies, 1u);

  // Centroid (NDC 0.25, -1/6 with GX y up) lands at pixel (400, 308); corners keep the clear color.
  const auto img = mpt::gx::rasterize_snapshot(snap);
  MPT_CHECK_EQ(img.width, 640u);
  MPT_CHECK_EQ(img.height, 528u);
  const std::size_t c = (308u * 640u + 400u) * 3u;
  MPT_CHECK_EQ(img.rgb[c + 0u], 255u);
  MPT_CHECK_EQ(img.rgb[c + 1u], 0u);
  MPT_CHECK_EQ(img.rgb[c + 2u], 0u);
  const std::size_t corner = (5u * 640u + 5u) * 3u;
  MPT_CHECK(img.rgb[corner] != 255u);
}

MPT_TEST(wpad_hle_keyboard_mouse_fallback) {
  mpt::rt::WpadHle wpad;
  wpad.update_from_gamepad(0.0f, 0.0f, 0.0f, 0.0f, mpt::rt::pad_mask::kB, true);
  mpt::rt::WpadKeyboardMouse km{};
  km.a = true;
  km.home = true;
  km.up = true;
  km.stick_x = -1.0f;
  km.pointer_valid = true;
  km.pointer_x = 0.5f;
  km.pointer_y = -0.25f;
  wpad.apply_keyboard_mouse(km);
  const auto& st = wpad.state();
  // Keyboard buttons are ORed with the gamepad's.
  MPT_CHECK_EQ(st.buttons, static_cast<std::uint16_t>(mpt::rt::wpad_btn::kA | mpt::rt::wpad_btn::kB |
                                                      mpt::rt::wpad_btn::kHome | mpt::rt::wpad_btn::kUp));
  MPT_CHECK_EQ(st.stick_x, -127);
  MPT_CHECK_NEAR(st.ir_x, 0.5f, 0.0001f);
  MPT_CHECK_NEAR(st.ir_y, -0.25f, 0.0001f);

  // Without a pointer the IR cursor keeps its position; a disconnected remote ignores keys.
  wpad.update_from_gamepad(0.0f, 0.0f, 0.0f, 0.0f, 0u, true);
  wpad.apply_keyboard_mouse(mpt::rt::WpadKeyboardMouse{});
  MPT_CHECK_EQ(wpad.state().buttons, 0u);
  MPT_CHECK_NEAR(wpad.state().ir_x, 0.5f, 0.0001f);
  wpad.update_from_gamepad(0.0f, 0.0f, 0.0f, 0.0f, 0u, false);
  wpad.apply_keyboard_mouse(km);
  MPT_CHECK_EQ(wpad.state().buttons, 0u);
}

MPT_TEST(gx_async_feeder_processes_commands_and_queues_pe_events) {
  mpt::gx::GxFifoProcessor fifo;
  mpt::gx::GxAsyncFeeder feeder(fifo, 4096u);
  fifo.set_pe_token_callback([&feeder](std::uint16_t tok, bool irq) { feeder.queue_pe_token(tok, irq); });
  fifo.set_pe_finish_callback([&feeder]() { feeder.queue_pe_finish(); });
  feeder.start();
  // Enough LOAD_CP_REG commands to wrap the 8 KiB ring several times and hit the backlog bound.
  for (int i = 0; i < 6000; ++i) {
    feeder.push_write(1u, 0x08u);
    feeder.push_write(1u, 0x50u);
    feeder.push_write(4u, static_cast<std::uint32_t>(i));
  }
  feeder.push_write(1u, 0x61u);
  feeder.push_write(4u, 0x4800002Au); // PE_TOKEN_INT 0x2A
  feeder.push_write(1u, 0x61u);
  feeder.push_write(4u, 0x45000002u); // PE_DONE (finish)
  feeder.sync();
  MPT_CHECK_EQ(fifo.stats().cp_writes, 6000u);
  std::vector<int> order;
  std::uint16_t token = 0;
  feeder.drain_events([&]() { order.push_back(1); },
                      [&](std::uint16_t t, bool irq) {
                        token = t;
                        order.push_back(irq ? 2 : 3);
                      });
  MPT_CHECK_EQ(token, 0x2Au);
  MPT_CHECK(order == std::vector<int>({2, 1}));
  feeder.stop();
  // Stopped: writes go straight to the processor again.
  feeder.push_write(1u, 0x08u);
  feeder.push_write(1u, 0x50u);
  feeder.push_write(4u, 1u);
  MPT_CHECK_EQ(fifo.stats().cp_writes, 6001u);
}

MPT_TEST(gx_async_feeder_retrace_bounds_worker_lag) {
  mpt::gx::GxFifoProcessor fifo;
  mpt::gx::GxAsyncFeeder feeder(fifo, 1u << 20);
  feeder.set_max_lag_frames(1u);
  MPT_CHECK_EQ(feeder.max_lag_frames(), 1u);
  feeder.start();
  const auto push_cp = [&feeder](int n) {
    for (int i = 0; i < n; ++i) {
      feeder.push_write(1u, 0x08u);
      feeder.push_write(1u, 0x50u);
      feeder.push_write(4u, static_cast<std::uint32_t>(i));
    }
  };
  push_cp(3000);
  feeder.retrace(); // first retrace: marks the 3000 writes
  std::this_thread::sleep_for(std::chrono::milliseconds(12));
  push_cp(3000);
  feeder.retrace(); // returns only once the worker has processed everything before the first mark
  MPT_CHECK(fifo.stats().cp_writes >= 3000u);
  feeder.sync();
  MPT_CHECK_EQ(fifo.stats().cp_writes, 6000u);
  feeder.stop();
  // 0 turns the bound off (retrace() does nothing).
  feeder.set_max_lag_frames(0u);
  MPT_CHECK_EQ(feeder.max_lag_frames(), 0u);
}

MPT_TEST(gqr_scale_factor_matches_ldexp_for_every_scale) {
  for (std::uint32_t sc = 0; sc < 64u; ++sc) {
    const int exp = (sc & 0x20u) ? static_cast<int>(sc | ~0x3Fu) : static_cast<int>(sc & 0x1Fu);
    MPT_CHECK(mpt::rt::gqr_scale_factor(sc) == std::ldexp(1.0f, exp));
  }
}

MPT_TEST(wpad_hle_right_stick_places_and_recentres_pointer) {
  mpt::rt::WpadHle wpad;
  wpad.update_from_gamepad(0.0f, 0.0f, 0.75f, -0.5f, 0u, true);
  MPT_CHECK_NEAR(wpad.state().ir_x, 0.75f, 0.0001f);
  MPT_CHECK_NEAR(wpad.state().ir_y, -0.5f, 0.0001f);
  // Released: the cursor returns to the centre once, then stays where the mouse puts it.
  wpad.update_from_gamepad(0.0f, 0.0f, 0.0f, 0.0f, 0u, true);
  MPT_CHECK_NEAR(wpad.state().ir_x, 0.0f, 0.0001f);
  mpt::rt::WpadKeyboardMouse km{};
  km.pointer_valid = true;
  km.pointer_x = 0.3f;
  wpad.apply_keyboard_mouse(km);
  wpad.update_from_gamepad(0.0f, 0.0f, 0.0f, 0.0f, 0u, true);
  MPT_CHECK_NEAR(wpad.state().ir_x, 0.3f, 0.0001f);
}

MPT_TEST(gx_texture_decodes_rgb5a3_i8_and_cmpr) {
  // RGB5A3 4x4 block: opaque red (0xFC00) at (0,0), 3-bit alpha 0x7 + white 0x0FFF at (1,0).
  std::vector<std::uint8_t> blk(32, 0u);
  blk[0] = 0xFCu;
  blk[1] = 0x00u;
  blk[2] = 0x7Fu;
  blk[3] = 0xFFu;
  std::vector<std::uint8_t> rgba;
  MPT_CHECK(mpt::gx::gx_decode_texture(5u, 4u, 4u, blk.data(), nullptr, 0u, 0u, rgba));
  MPT_CHECK_EQ(rgba[0], 255u);
  MPT_CHECK_EQ(rgba[1], 0u);
  MPT_CHECK_EQ(rgba[3], 255u);
  MPT_CHECK_EQ(rgba[4], 255u);
  MPT_CHECK_EQ(rgba[7], 255u); // alpha 7 -> 255

  // I8 8x4 tiles: a 16x4 texture is two tiles side by side.
  std::vector<std::uint8_t> i8(64, 0u);
  i8[32] = 0x80u; // first texel of the second tile = (8, 0)
  MPT_CHECK_EQ(mpt::gx::gx_texture_size(1u, 16u, 4u), 64u);
  MPT_CHECK(mpt::gx::gx_decode_texture(1u, 16u, 4u, i8.data(), nullptr, 0u, 0u, rgba));
  MPT_CHECK_EQ(rgba[8u * 4u], 0x80u);
  MPT_CHECK_EQ(rgba[0], 0u);

  // CMPR: one 8x8 block of four sub-blocks; sub-block 0 uses color0 (white) everywhere.
  std::vector<std::uint8_t> cmpr(32, 0u);
  cmpr[0] = 0xFFu;
  cmpr[1] = 0xFFu; // c0 = white, c1 = black, indices 0
  MPT_CHECK_EQ(mpt::gx::gx_texture_size(14u, 8u, 8u), 32u);
  MPT_CHECK(mpt::gx::gx_decode_texture(14u, 8u, 8u, cmpr.data(), nullptr, 0u, 0u, rgba));
  MPT_CHECK_EQ(rgba[0], 255u);
  MPT_CHECK_EQ(rgba[(0u * 8u + 4u) * 4u], 0u); // sub-block 1 (black, c0 == c1 -> index 0 = black)

  // C8 with an RGB565 palette.
  std::vector<std::uint8_t> c8(32, 0u);
  c8[0] = 1u;
  const std::uint8_t tlut[4] = {0x00u, 0x00u, 0x07u, 0xE0u}; // entry 1 = pure green
  MPT_CHECK(mpt::gx::gx_decode_texture(9u, 8u, 4u, c8.data(), tlut, 2u, 1u, rgba));
  MPT_CHECK_EQ(rgba[0], 0u);
  MPT_CHECK_EQ(rgba[1], 255u);
}

MPT_TEST(gx_encode_efb_copy_round_trips_through_the_decoder) {
  // EFB copies to RAM (the 32x32 pick copies Metroid Prime 3's scan visor reads back): A8 / Z8
  // copies use the I8 layout, RGBA8 the AR/GB block halves, RGB565 the 16-bit layout.
  std::vector<std::uint8_t> texels(16u * 8u * 4u);
  for (std::size_t i = 0; i < texels.size(); ++i) {
    texels[i] = static_cast<std::uint8_t>(i * 7u + 3u);
  }
  std::vector<std::uint8_t> rows;
  std::uint32_t row_bytes = 0, block_rows = 0;
  std::vector<std::uint8_t> rgba;

  // A8 (copy format 7): one byte per texel, 8x4 tiles; decoded as I8 the red channel comes back.
  MPT_CHECK(mpt::gx::gx_encode_efb_copy(7u, 16u, 8u, texels.data(), rows, row_bytes, block_rows));
  MPT_CHECK_EQ(row_bytes, 64u);
  MPT_CHECK_EQ(block_rows, 2u);
  MPT_CHECK(mpt::gx::gx_decode_texture(1u, 16u, 8u, rows.data(), nullptr, 0u, 0u, rgba));
  for (std::size_t t = 0; t < 16u * 8u; ++t) {
    MPT_CHECK_EQ(rgba[t * 4u], texels[t * 4u]);
  }

  // RGBA8 (copy format 6).
  MPT_CHECK(mpt::gx::gx_encode_efb_copy(6u, 16u, 8u, texels.data(), rows, row_bytes, block_rows));
  MPT_CHECK_EQ(row_bytes, 4u * 64u);
  MPT_CHECK(mpt::gx::gx_decode_texture(6u, 16u, 8u, rows.data(), nullptr, 0u, 0u, rgba));
  MPT_CHECK(rgba == texels);

  // RGB565 (copy format 4): values already on the 5/6-bit grid survive.
  std::vector<std::uint8_t> c565(4u * 4u * 4u, 0u);
  c565[0] = 255u;
  c565[1] = 0u;
  c565[2] = 255u;
  c565[3] = 255u;
  MPT_CHECK(mpt::gx::gx_encode_efb_copy(4u, 4u, 4u, c565.data(), rows, row_bytes, block_rows));
  MPT_CHECK_EQ(rows[0], 0xF8u);
  MPT_CHECK_EQ(rows[1], 0x1Fu);
  MPT_CHECK(!mpt::gx::gx_encode_efb_copy(13u, 4u, 4u, c565.data(), rows, row_bytes, block_rows));

  // The renderer's readback reaches guest memory through the GX processor, which writes each row
  // of blocks at dest + row * stride before its next commands.
  std::vector<std::uint8_t> ram(0x400, 0xEEu);
  mpt::gx::GxFifoProcessor fifo;
  fifo.set_memory_writer([&ram](std::uint32_t addr, const std::uint8_t* src, std::uint32_t size) {
    if (addr + size > ram.size()) {
      return false;
    }
    std::memcpy(ram.data() + addr, src, size);
    return true;
  });
  const std::uint8_t two_rows[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  fifo.queue_copy_writeback(0x100u, 0x40u, 4u, 2u, two_rows);
  MPT_CHECK_EQ(ram[0x100], 0xEEu);
  fifo.push_write(1u, 0u); // GX NOP
  MPT_CHECK_EQ(fifo.copies_written_back(), 1u);
  MPT_CHECK_EQ(ram[0x100], 1u);
  MPT_CHECK_EQ(ram[0x103], 4u);
  MPT_CHECK_EQ(ram[0x104], 0xEEu);
  MPT_CHECK_EQ(ram[0x140], 5u);
  MPT_CHECK_EQ(ram[0x143], 8u);
}

MPT_TEST(extracted_disc_maps_partition_offsets_to_files) {
  namespace fs = std::filesystem;
  const fs::path root = fs::temp_directory_path() / "mpt_test_extracted_disc";
  std::error_code ec;
  fs::remove_all(root, ec);
  fs::create_directories(root / "sys", ec);
  fs::create_directories(root / "files" / "dir", ec);
  auto write = [](const fs::path& p, const std::vector<std::uint8_t>& b) {
    std::ofstream o(p, std::ios::binary);
    o.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
  };
  auto be32 = [](std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) {
    b[off] = static_cast<std::uint8_t>(v >> 24);
    b[off + 1] = static_cast<std::uint8_t>(v >> 16);
    b[off + 2] = static_cast<std::uint8_t>(v >> 8);
    b[off + 3] = static_cast<std::uint8_t>(v);
  };
  // boot.bin: game ID, Wii magic, DOL at 0x10000, FST at 0x20000 (offsets stored >> 2).
  std::vector<std::uint8_t> boot(0x440, 0u);
  std::memcpy(boot.data(), "R3ME01", 6);
  be32(boot, 0x18, 0x5D1C9EA3u);
  be32(boot, 0x420, 0x10000u >> 2);
  be32(boot, 0x424, 0x20000u >> 2);
  // FST: root dir + "dir" + "dir/a.bin" (16 bytes at 0x30000) + string table.
  std::vector<std::uint8_t> fst(3 * 12 + 10, 0u);
  fst[0] = 1u;
  be32(fst, 8, 3u);       // root: entry count
  fst[12] = 1u;           // "dir": directory, name at 0
  be32(fst, 12 + 4, 0u);  // parent
  be32(fst, 12 + 8, 3u);  // next index
  be32(fst, 24, 4u);      // "a.bin": file, name at 4
  be32(fst, 24 + 4, 0x30000u >> 2);
  be32(fst, 24 + 8, 16u);
  std::memcpy(&fst[36], "dir\0a.bin\0", 10);
  be32(boot, 0x428, static_cast<std::uint32_t>(fst.size() + 3u) >> 2);
  write(root / "sys" / "boot.bin", boot);
  write(root / "sys" / "fst.bin", fst);
  std::vector<std::uint8_t> file(16);
  for (std::size_t i = 0; i < file.size(); ++i) {
    file[i] = static_cast<std::uint8_t>(0xA0u + i);
  }
  write(root / "files" / "dir" / "a.bin", file);

  MPT_CHECK(!mpt::disc::ExtractedDisc::is_extracted(root)); // no completion marker yet
  std::ofstream(root / "extracted.ok") << "3 files\n";
  MPT_CHECK(mpt::disc::ExtractedDisc::is_extracted(root));

  mpt::disc::ExtractedDisc disc;
  std::string err;
  MPT_CHECK(disc.open(root, &err));
  MPT_CHECK_EQ(disc.file_count(), 3u);
  MPT_CHECK_EQ(disc.disc_header()[0], static_cast<std::uint8_t>('R'));
  std::uint8_t buf[32];
  // Straddles the end of a gap and the start of a.bin: gap bytes read as zero.
  MPT_CHECK(disc.read(0x30000u - 8u, buf, 16u));
  MPT_CHECK_EQ(buf[0], 0u);
  MPT_CHECK_EQ(buf[8], 0xA0u);
  MPT_CHECK_EQ(buf[15], 0xA7u);
  MPT_CHECK(disc.read(0x18u, buf, 4u));
  MPT_CHECK_EQ(buf[0], 0x5Du);
  MPT_CHECK(!disc.read(0x40000u, buf, 4u)); // past the end of the partition data

  MPT_CHECK(mpt::disc::extracted_file_path(root, "/../evil").empty());
  MPT_CHECK(mpt::disc::extracted_file_path(root, "/dir/a.bin") == root / "files" / "dir" / "a.bin");
  fs::remove_all(root, ec);
}

MPT_TEST(gx_soft_raster_evaluates_tev_stages_and_alpha_test) {
  // Two full-screen quads: the first runs two TEV stages (PREV = K0; PREV = PREV * C0), the second
  // would draw white but its alpha test never passes.
  mpt::gx::GxFrameSnapshot snap{};
  snap.width = 8u;
  snap.height = 8u;
  snap.clear_color = {0.0f, 0.0f, 1.0f, 1.0f};
  const float corners[4][2] = {{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}};
  for (int q = 0; q < 2; ++q) {
    for (const auto& c : corners) {
      mpt::gx::GxVertex v{};
      v.pos = {c[0], c[1], 0.5f};
      v.color = {1.0f, 1.0f, 1.0f, 1.0f};
      snap.vertices.push_back(v);
      snap.texcoords.push_back({});
    }
  }
  std::array<float, 16> identity{};
  identity[0] = identity[5] = identity[10] = identity[15] = 1.0f;
  constexpr std::uint32_t kClamp = 1u << 19;
  mpt::gx::GxTevState tev{};
  tev.num_stages = 2u;
  tev.color_env[0] = 14u | (15u << 4) | (15u << 8) | (15u << 12) | kClamp; // d = KONST
  tev.alpha_env[0] = (6u << 4) | (7u << 7) | (7u << 10) | (7u << 13) | kClamp;
  tev.color_env[1] = 15u | (2u << 4) | (0u << 8) | (15u << 12) | kClamp; // CPREV * C0
  tev.alpha_env[1] = (0u << 4) | (7u << 7) | (7u << 10) | (7u << 13) | kClamp;
  tev.ksel[0] = 4u | (0x0Cu << 4); // identity swap (R, G) + stage 0 konst color K0
  tev.ksel[1] = 14u;               // identity swap (B, A)
  tev.konst[0] = {1.0f, 0.5f, 0.0f, 1.0f};
  tev.regs[1] = {0.5f, 1.0f, 1.0f, 1.0f};
  tev.alpha_compare = (7u << 16) | (7u << 19); // ALWAYS && ALWAYS
  snap.tev_states.push_back(tev);
  mpt::gx::GxTevState reject{};
  reject.color_env[0] = 12u | (15u << 4) | (15u << 8) | (15u << 12) | kClamp; // ONE
  reject.ksel[0] = 4u;
  reject.ksel[1] = 14u;
  reject.alpha_compare = 0u; // NEVER
  snap.tev_states.push_back(reject);
  for (std::int32_t b = 0; b < 2; ++b) {
    mpt::gx::GxDrawBatch batch{};
    batch.primitive = 0x80u;
    batch.first_vertex = static_cast<std::uint32_t>(b) * 4u;
    batch.vertex_count = 4u;
    batch.mvp = identity;
    batch.tev = b;
    snap.batches.push_back(batch);
  }
  const auto img = mpt::gx::rasterize_snapshot(snap);
  const std::size_t c = (4u * 8u + 4u) * 3u;
  MPT_CHECK_EQ(img.rgb[c + 0u], 128u);
  MPT_CHECK_EQ(img.rgb[c + 1u], 128u);
  MPT_CHECK_EQ(img.rgb[c + 2u], 0u);
}

MPT_TEST(wii_mmio_nand_directories_and_es_title_dir) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mmio.attach(mem);
  std::array<std::uint8_t, 0x20> hdr{};
  hdr[0] = 'R'; hdr[1] = '3'; hdr[2] = 'M'; hdr[3] = 'E'; hdr[4] = '0'; hdr[5] = '1';
  mmio.set_disc_backend(hdr, [](std::uint64_t, std::uint8_t*, std::uint32_t) { return false; });
  MPT_CHECK(mmio.title_data_dir() == "/title/00010000/52334d45/data");
  MPT_CHECK(mmio.nand_dir_exists("/title/00010000/52334d45/data"));

  const std::uint32_t req_phys = 0x133E0000u, req_va = req_phys | 0x80000000u;
  const std::uint32_t path_phys = 0x133E0100u, path_va = path_phys | 0x80000000u;
  const std::uint32_t in_phys = 0x133E0200u, in_va = in_phys | 0x80000000u;
  const std::uint32_t out_phys = 0x133E0400u, out_va = out_phys | 0x80000000u;
  const std::uint32_t vec_phys = 0x133E0600u, vec_va = vec_phys | 0x80000000u;
  auto submit = [&]() {
    mem.write_u32(0xCD000000u, req_phys);
    mem.write_u32(0xCD000004u, 0x01u);
    return static_cast<std::int32_t>(mem.read_u32(req_va + 4u));
  };
  auto open = [&](const char* p) {
    mem.write_bytes(path_va, p, std::strlen(p) + 1u);
    mem.write_u32(req_va + 0u, 1u);
    mem.write_u32(req_va + 12u, path_phys);
    return submit();
  };
  const std::int32_t fs = open("/dev/fs");
  const std::int32_t es = open("/dev/es");
  MPT_CHECK(fs >= 1);
  MPT_CHECK(es >= 1);
  // Unknown NAND files do not exist until created.
  MPT_CHECK_EQ(open("/shared2/menu/FaceLib/RFL_DB.dat"), -106);

  // ES GetTitleDir (ioctlv 0x1D): in u64 title id, out char[30].
  mem.write_u32(in_va + 0u, 0x00010000u);
  mem.write_u32(in_va + 4u, 0x52334D45u);
  mem.write_u32(vec_va + 0u, in_phys);
  mem.write_u32(vec_va + 4u, 8u);
  mem.write_u32(vec_va + 8u, out_phys);
  mem.write_u32(vec_va + 12u, 30u);
  mem.write_u32(req_va + 0u, 7u);
  mem.write_u32(req_va + 8u, static_cast<std::uint32_t>(es));
  mem.write_u32(req_va + 12u, 0x1Du);
  mem.write_u32(req_va + 16u, 1u);
  mem.write_u32(req_va + 20u, 1u);
  mem.write_u32(req_va + 24u, vec_phys);
  MPT_CHECK_EQ(submit(), 0);
  char dir[30] = {};
  for (std::uint32_t i = 0; i < 29u; ++i) {
    dir[i] = static_cast<char>(mem.read_u8(out_va + i));
  }
  MPT_CHECK(std::string(dir) == "/title/00010000/52334d45/data");

  auto fs_ioctl = [&](std::uint32_t op, std::uint32_t out_len) {
    mem.write_u32(req_va + 0u, 6u);
    mem.write_u32(req_va + 8u, static_cast<std::uint32_t>(fs));
    mem.write_u32(req_va + 12u, op);
    mem.write_u32(req_va + 16u, in_phys);
    mem.write_u32(req_va + 20u, 0x4Cu);
    mem.write_u32(req_va + 24u, out_phys);
    mem.write_u32(req_va + 28u, out_len);
    return submit();
  };
  auto set_path = [&](std::uint32_t off, const char* p) { mem.write_bytes(in_va + off, p, std::strlen(p) + 1u); };
  // GetAttr: missing file -> ENOENT; CreateFile, then GetAttr succeeds and echoes the path.
  set_path(0u, "/title/00010000/52334d45/data/save.bin");
  MPT_CHECK_EQ(fs_ioctl(0x6u, 0x4Au), -106);
  set_path(6u, "/title/00010000/52334d45/data/save.bin");
  MPT_CHECK_EQ(fs_ioctl(0x9u, 0u), 0);
  set_path(0u, "/title/00010000/52334d45/data/save.bin");
  MPT_CHECK_EQ(fs_ioctl(0x6u, 0x4Au), 0);
  MPT_CHECK_EQ(mem.read_u8(out_va + 6u), static_cast<std::uint8_t>('/'));
  // CreateDir under a missing parent fails; under an existing one it succeeds.
  set_path(6u, "/nope/dir");
  MPT_CHECK_EQ(fs_ioctl(0x3u, 0u), -106);
  set_path(6u, "/title/00010000/52334d45/data/sub");
  MPT_CHECK_EQ(fs_ioctl(0x3u, 0u), 0);

  // ReadDir count (ioctlv 0x4, 1 in / 1 out): save.bin + sub.
  set_path(0u, "/title/00010000/52334d45/data");
  mem.write_u32(vec_va + 0u, in_phys);
  mem.write_u32(vec_va + 4u, 64u);
  mem.write_u32(vec_va + 8u, out_phys);
  mem.write_u32(vec_va + 12u, 4u);
  mem.write_u32(req_va + 0u, 7u);
  mem.write_u32(req_va + 8u, static_cast<std::uint32_t>(fs));
  mem.write_u32(req_va + 12u, 0x4u);
  mem.write_u32(req_va + 16u, 1u);
  mem.write_u32(req_va + 20u, 1u);
  mem.write_u32(req_va + 24u, vec_phys);
  MPT_CHECK_EQ(submit(), 0);
  MPT_CHECK_EQ(mem.read_u32(out_va), 2u);

  // Deleting the directory removes what is under it.
  set_path(0u, "/title/00010000/52334d45/data/sub");
  MPT_CHECK_EQ(fs_ioctl(0x7u, 0u), 0);
  MPT_CHECK(!mmio.nand_dir_exists("/title/00010000/52334d45/data/sub"));
}

MPT_TEST(wpad_hle_ir_dots_mirror_the_pointer_and_nunchuk_status) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WpadHle wpad;
  wpad.update_from_gamepad(0.5f, 0.0f, 0.0f, 0.0f, 0u, true);
  mpt::rt::WpadKeyboardMouse km{};
  km.pointer_valid = true;
  km.pointer_x = 0.5f;   // right of centre
  km.pointer_y = -0.25f; // below centre
  wpad.apply_keyboard_mouse(km);
  const std::uint32_t st = 0x80100000u;
  wpad.write_wpad_status(mem, st, 0, true);
  // The camera sees the sensor bar move opposite to the pointer: left of and above the centre.
  const int x0 = static_cast<std::int16_t>(mem.read_u16(st + 0x08u));
  const int x1 = static_cast<std::int16_t>(mem.read_u16(st + 0x10u));
  const int y0 = static_cast<std::int16_t>(mem.read_u16(st + 0x0Au));
  MPT_CHECK_EQ((x0 + x1) / 2, 386);
  MPT_CHECK_EQ(y0, 317);
  // WPADFSStatus: freestyle device with the Nunchuk stick.
  MPT_CHECK_EQ(mem.read_u8(st + 0x28u), 1u);
  MPT_CHECK_EQ(mem.read_u8(st + 0x29u), 0u);
  MPT_CHECK_EQ(static_cast<std::int8_t>(mem.read_u8(st + 0x30u)), 64);
}

MPT_TEST(wii_mmio_gather_pipe_stores_bursts_and_skips_gp_when_unlinked) {
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mmio.attach(mem);
  std::vector<std::uint8_t> gp;
  mmio.set_wgp_callback([&gp](std::uint32_t size, std::uint32_t value) {
    for (std::uint32_t k = 0; k < size; ++k) {
      gp.push_back(static_cast<std::uint8_t>(value >> (8u * (size - 1u - k))));
    }
  });
  mem.write_u32(0xCC00300Cu, 0x00200000u); // CPU FIFO base
  mem.write_u32(0xCC003010u, 0x00210000u); // end
  mem.write_u32(0xCC003014u, 0x00200000u); // write pointer
  mem.write_u16(0xCC000002u, 0x0010u);     // CP_CR: GP link enable
  for (std::uint32_t i = 0; i < 8u; ++i) {
    mem.write_u32(0xCC008000u, 0x61000000u + i);
  }
  MPT_CHECK_EQ(gp.size(), 32u);
  MPT_CHECK_EQ(mem.read_u32(0x80200000u), 0x61000000u); // burst stored at the write pointer
  MPT_CHECK_EQ(mem.read_u32(0x80200000u + 28u), 0x61000007u);

  // Display-list recording: the FIFO is unlinked, bytes only go to RAM.
  mem.write_u16(0xCC000002u, 0x0000u);
  for (std::uint32_t i = 0; i < 8u; ++i) {
    mem.write_u32(0xCC008000u, 0x98000000u + i);
  }
  MPT_CHECK_EQ(gp.size(), 32u);
  MPT_CHECK_EQ(mmio.wgp_unlinked_bytes(), 32u);
  MPT_CHECK_EQ(mem.read_u32(0x80200020u), 0x98000000u);
}

MPT_TEST(sdk_hle_exec_handoff_round_trip_and_params_layout) {
  mpt::rt::SdkHleManager::ExecRequest req;
  req.requested = true;
  req.dol_name = "rs5mp1_p.dol";
  req.argv = {"2938000", "x"};
  req.restart_code = 0x12345678u;
  req.save_start = 0x81173820u;
  req.save_end = 0x81173840u;
  req.save_region.assign(0x20u, 0u);
  req.save_region[0] = 0xABu;
  req.save_region[0x1F] = 0xCDu;
  const auto path = std::filesystem::temp_directory_path() / "mpt_test_exec_handoff.bin";
  std::string err;
  MPT_CHECK(mpt::rt::SdkHleManager::save_exec_request(req, path, &err));
  mpt::rt::SdkHleManager::ExecRequest back;
  MPT_CHECK(mpt::rt::SdkHleManager::load_exec_request(path, back, &err));
  std::filesystem::remove(path);
  MPT_CHECK(back.requested);
  MPT_CHECK(back.dol_name == "rs5mp1_p.dol");
  MPT_CHECK_EQ(back.argv.size(), 2u);
  MPT_CHECK(back.argv[0] == "2938000");
  MPT_CHECK_EQ(back.restart_code, 0x12345678u);
  MPT_CHECK_EQ(back.save_region.size(), 0x20u);
  MPT_CHECK(mpt::rt::SdkHleManager::module_for_dol(back.dol_name) == "mp1");
  MPT_CHECK(mpt::rt::SdkHleManager::module_for_dol("opening.bnr").empty());

  mpt::mem::GuestMemory mem;
  mem.write_u32(0x80000034u, 0x817E0000u); // arena hi
  const std::uint32_t params = mpt::rt::SdkHleManager::install_exec_params(mem, back);
  MPT_CHECK_EQ(mem.read_u32(0x800030F0u), params);
  MPT_CHECK_EQ(mem.read_u32(0x80000034u), params); // arena hi lowered below the hand-off
  MPT_CHECK(params < 0x817E0000u);
  MPT_CHECK_EQ(mem.read_u32(params + 0x00u), 1u);
  MPT_CHECK_EQ(mem.read_u32(params + 0x04u), 0x12345678u);
  MPT_CHECK_EQ(mem.read_u32(params + 0x0Cu), 0x81173820u);
  MPT_CHECK_EQ(mem.read_u32(params + 0x10u), 0x81173840u);
  MPT_CHECK_EQ(mem.read_u8(0x81173820u), 0xABu);
  MPT_CHECK_EQ(mem.read_u8(0x8117383Fu), 0xCDu);
  // Packed arguments: block+8 -> {argc, offsets..., 0}, offsets relative to the block.
  const std::uint32_t args = mem.read_u32(params + 0x18u);
  const std::uint32_t table = args + mem.read_u32(args + 8u);
  MPT_CHECK_EQ(mem.read_u32(table), 2u);
  MPT_CHECK(mpt::rt::WiiOsRuntime::read_guest_cstr(mem, args + mem.read_u32(table + 4u), 32) == "2938000");
  MPT_CHECK(mpt::rt::WiiOsRuntime::read_guest_cstr(mem, args + mem.read_u32(table + 8u), 32) == "x");
  MPT_CHECK_EQ(mem.read_u32(table + 12u), 0u);
  MPT_CHECK_EQ((table + 4u + 4u * 3u) % 8u, 0u); // the offsets end 8-byte aligned below the strings
}

MPT_TEST(wii_mmio_nand_persists_to_host_directory) {
  const auto root = std::filesystem::temp_directory_path() / "mpt_test_nand";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  MPT_CHECK(mpt::rt::WiiHardwareMmio::nand_host_path(root, "/title/0001/a:b") == root / "title" / "0001" / "a%3Ab");
  MPT_CHECK(mpt::rt::WiiHardwareMmio::nand_host_path(root, "/../x") == root / "x");
  {
    std::filesystem::create_directories(root / "title" / "00010000" / "52334d45" / "data", ec);
    std::ofstream f(root / "title" / "00010000" / "52334d45" / "data" / "save%3A1.bin", std::ios::binary);
    f << "SAVE";
    std::filesystem::create_directories(root / "tmp", ec);
    std::ofstream t(root / "tmp" / "scratch.bin", std::ios::binary);
    t << "TMP";
  }
  mpt::mem::GuestMemory mem;
  mpt::rt::WiiHardwareMmio mmio;
  mmio.attach(mem);
  MPT_CHECK_EQ(mmio.set_nand_root(root), 1u);
  const auto* loaded = mmio.nand_file("/title/00010000/52334d45/data/save:1.bin");
  MPT_CHECK(loaded != nullptr && loaded->size() == 4u);
  MPT_CHECK(mmio.nand_dir_exists("/title/00010000/52334d45/data"));
  MPT_CHECK(mmio.nand_file("/tmp/scratch.bin") == nullptr); // /tmp is emptied at boot
  MPT_CHECK(!std::filesystem::exists(root / "tmp" / "scratch.bin"));

  // Write through IPC: open, write, close -> on disk.
  const std::uint32_t req_va = 0x933E0020u, req_phys = 0x133E0020u;
  const std::uint32_t path_va = 0x933E0100u, path_phys = 0x133E0100u;
  const std::uint32_t buf_va = 0x933E1000u, buf_phys = 0x133E1000u;
  const char p[] = "/title/00010000/52334d45/data/save:1.bin";
  mem.write_bytes(path_va, p, sizeof(p));
  mem.write_u32(req_va + 0u, 1u); // IOS_OPEN
  mem.write_u32(req_va + 12u, path_phys);
  mem.write_u32(0xCD000000u, req_phys);
  mem.write_u32(0xCD000004u, 0x31u);
  const std::uint32_t fd = mem.read_u32(req_va + 4u);
  MPT_CHECK(fd >= 1u);
  mem.write_bytes(buf_va, "NEWDATA!", 8u);
  mem.write_u32(req_va + 0u, 4u); // IOS_WRITE
  mem.write_u32(req_va + 8u, fd);
  mem.write_u32(req_va + 12u, buf_phys);
  mem.write_u32(req_va + 16u, 8u);
  mem.write_u32(0xCD000004u, 0x37u);
  mem.write_u32(req_va + 0u, 2u); // IOS_CLOSE
  mem.write_u32(req_va + 8u, fd);
  mem.write_u32(0xCD000004u, 0x37u);
  {
    std::ifstream f(root / "title" / "00010000" / "52334d45" / "data" / "save%3A1.bin", std::ios::binary);
    const std::string on_disk((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    MPT_CHECK(on_disk == "NEWDATA!");
  }
  std::filesystem::remove_all(root, ec);
}

MPT_TEST(recomp_branch_into_another_function_body_becomes_entry) {
  // 0x80003100: bl 0x80003114 ; cmpwi r0, 2 ; beq 0x80003118 ; blr ; blr
  // 0x80003114: b 0x80003120                 (stub 1: a function, it is called)
  // 0x80003118: b 0x80003120                 (stub 2: inside stub 1's span, reached by the beq)
  // 0x8000311C: blr
  // 0x80003120: li r3, 1 ; blr
  const std::uint32_t words[] = {0x48000015u, 0x2C000002u, 0x41820010u, 0x4E800020u, 0x4E800020u, 0x4800000Cu,
                                 0x48000008u, 0x4E800020u, 0x38600001u, 0x4E800020u};
  std::vector<std::uint8_t> dol_bytes(0x100 + sizeof(words), 0);
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x90, static_cast<std::uint32_t>(sizeof(words)));
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);
  for (std::size_t i = 0; i < std::size(words); ++i) {
    mpt::mem::write_be32(dol_bytes.data() + 0x100 + i * 4u, words[i]);
  }
  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));
  const auto analysis = mpt::recomp::analyze_dol(dol, dol_bytes);
  MPT_CHECK(analysis.find_function(0x80003114u) != nullptr);
  MPT_CHECK(analysis.find_function(0x80003118u) != nullptr);
  MPT_CHECK(analysis.find_function(0x80003120u) != nullptr);
}

namespace {
// A frame's Xf records for Smooth Motion tests: the pass-through state, then one-slot matrix
// tables (a position matrix: rotation about z by `deg`, translated by t).
std::uint32_t smooth_table(std::vector<std::uint32_t>& xf, float deg, float tx, float ty, float tz,
                           std::uint32_t nslots = 1u) {
  if (xf.empty()) {
    xf.assign(mpt::gx::gx_xf::kStateWords, 0u);
    xf[0] = 1u;
  }
  const std::uint32_t at = static_cast<std::uint32_t>(xf.size());
  xf.resize(at + mpt::gx::gx_xf::kTableHeader + nslots * mpt::gx::gx_xf::kSlotWords, 0u);
  xf[at + 1u] = nslots;
  xf[at + 2u] = 1u;
  const float r = deg * 3.14159265f / 180.0f;
  const float m[12] = {std::cos(r), -std::sin(r), 0.0f, tx, std::sin(r), std::cos(r), 0.0f, ty, 0.0f, 0.0f, 1.0f, tz};
  std::memcpy(&xf[at + mpt::gx::gx_xf::kTableHeader], m, sizeof(m));
  return at;
}

std::array<float, 16> smooth_perspective(float scale) {
  std::array<float, 16> m{};
  m[0] = scale;
  m[5] = scale;
  m[10] = 1.0f;
  m[11] = -1.0f;
  return m;
}
} // namespace

MPT_TEST(smooth_motion_pairs_draws_by_key_and_occurrence) {
  namespace sm = mpt::gx::smooth;
  std::vector<std::uint32_t> pxf, cxf;
  const auto proj = smooth_perspective(1.5f);
  // Previous frame: two copies of model A, then model B. Current: B first, then the copies.
  std::vector<sm::DrawRef> prev = {{0xA, smooth_table(pxf, 0.0f, 0.0f, 0.0f, -50.0f), proj},
                                   {0xA, smooth_table(pxf, 0.0f, 10.0f, 0.0f, -50.0f), proj},
                                   {0xB, smooth_table(pxf, 5.0f, 0.0f, 3.0f, -80.0f), proj}};
  std::vector<sm::DrawRef> cur = {{0xB, smooth_table(cxf, 8.0f, 0.0f, 3.5f, -80.0f), proj},
                                  {0xA, smooth_table(cxf, 0.0f, 0.5f, 0.0f, -50.0f), proj},
                                  {0xA, smooth_table(cxf, 0.0f, 10.5f, 0.0f, -50.0f), proj},
                                  {0xC, smooth_table(cxf, 0.0f, 0.0f, 0.0f, -10.0f), proj}, // new this frame
                                  {0u, smooth_table(cxf, 0.0f, 0.0f, 0.0f, -10.0f), proj}}; // never matched
  const auto m = sm::match_frames(prev, pxf, cur, cxf);
  MPT_CHECK_EQ(m.prev_table[0], prev[2].table);
  MPT_CHECK_EQ(m.prev_table[1], prev[0].table);
  MPT_CHECK_EQ(m.prev_table[2], prev[1].table);
  MPT_CHECK_EQ(m.prev_table[3], 0u);
  MPT_CHECK_EQ(m.prev_table[4], 0u);
  MPT_CHECK_EQ(m.prev_index[0], 2);
  MPT_CHECK_EQ(m.matched, 3u);
  MPT_CHECK_EQ(m.rejected, 0u);
  MPT_CHECK(!m.cut);
}

MPT_TEST(smooth_motion_rejects_implausible_pairs_and_camera_cuts) {
  namespace sm = mpt::gx::smooth;
  const auto proj = smooth_perspective(1.5f);
  {
    // A copy turned 90 degrees in one frame (copies get the tight limit) and a slot layout change.
    std::vector<std::uint32_t> pxf, cxf;
    std::vector<sm::DrawRef> prev = {{0xA, smooth_table(pxf, 0.0f, 0.0f, 0.0f, -50.0f), proj},
                                     {0xA, smooth_table(pxf, 0.0f, 9.0f, 0.0f, -50.0f), proj},
                                     {0xB, smooth_table(pxf, 0.0f, 0.0f, 0.0f, -50.0f), proj}};
    std::vector<sm::DrawRef> cur = {{0xA, smooth_table(cxf, 90.0f, 0.0f, 0.0f, -50.0f), proj},
                                    {0xA, smooth_table(cxf, 0.0f, 9.0f, 0.0f, -50.0f), proj},
                                    {0xB, smooth_table(cxf, 0.0f, 0.0f, 0.0f, -50.0f, 2u), proj}};
    const auto m = sm::match_frames(prev, pxf, cur, cxf);
    MPT_CHECK_EQ(m.prev_table[0], 0u);
    MPT_CHECK_EQ(m.prev_table[1], prev[1].table);
    MPT_CHECK_EQ(m.prev_table[2], 0u);
    MPT_CHECK_EQ(m.rejected, 1u);
  }
  {
    // A draw of its own may turn far (a bone in a swing), but not jump across the level.
    std::vector<std::uint32_t> pxf, cxf;
    std::vector<sm::DrawRef> prev = {{0xA, smooth_table(pxf, 0.0f, 0.0f, 0.0f, -50.0f), proj},
                                     {0xB, smooth_table(pxf, 0.0f, 0.0f, 0.0f, -50.0f), proj}};
    std::vector<sm::DrawRef> cur = {{0xA, smooth_table(cxf, 90.0f, 0.0f, 0.0f, -50.0f), proj},
                                    {0xB, smooth_table(cxf, 0.0f, 500.0f, 0.0f, -50.0f), proj}};
    const auto m = sm::match_frames(prev, pxf, cur, cxf);
    MPT_CHECK_EQ(m.prev_table[0], prev[0].table);
    MPT_CHECK_EQ(m.prev_table[1], 0u);
  }
  {
    // Every draw moved far: a camera cut, nothing blended.
    std::vector<std::uint32_t> pxf, cxf;
    std::vector<sm::DrawRef> prev, cur;
    for (std::uint64_t k = 1; k <= 12u; ++k) {
      prev.push_back({k, smooth_table(pxf, 0.0f, 0.0f, 0.0f, -50.0f), proj});
      cur.push_back({k, smooth_table(cxf, 0.0f, k < 10u ? 400.0f : 0.0f, 0.0f, -50.0f), proj});
    }
    const auto m = sm::match_frames(prev, pxf, cur, cxf);
    MPT_CHECK(m.cut);
    MPT_CHECK_EQ(m.prev_table[11], 0u);
  }
}

MPT_TEST(smooth_motion_projection_weight_and_key) {
  namespace sm = mpt::gx::smooth;
  auto ortho = smooth_perspective(1.5f);
  ortho[11] = 0.0f;
  MPT_CHECK(sm::plausible_projection(smooth_perspective(1.5f), smooth_perspective(1.65f))); // a zoom
  MPT_CHECK(!sm::plausible_projection(smooth_perspective(1.5f), smooth_perspective(3.0f)));
  MPT_CHECK(!sm::plausible_projection(smooth_perspective(1.5f), ortho));
  // 144 Hz display, 60 Hz game: 0.42 and 0.83 of the way, then the frame itself.
  MPT_CHECK_NEAR(sm::blend_weight(0.0, 6'944'444.0, 16'666'667.0), 0.4167f, 1e-3f);
  MPT_CHECK_NEAR(sm::blend_weight(6'944'444.0, 6'944'444.0, 16'666'667.0), 0.8333f, 1e-3f);
  MPT_CHECK_EQ(sm::blend_weight(13'888'888.0, 6'944'444.0, 16'666'667.0), 1.0f);
  MPT_CHECK_EQ(sm::blend_weight(0.0, 16'666'667.0, 16'666'667.0), 1.0f); // 60 Hz display: no blending
  MPT_CHECK_EQ(sm::blend_weight(0.0, 6'944'444.0, 0.0), 1.0f);
  std::vector<mpt::gx::GxRawVertex> v(20);
  for (std::size_t i = 0; i < v.size(); ++i) {
    v[i].pos = {static_cast<float>(i), 1.0f, 2.0f};
  }
  const std::uint32_t table[4] = {1u, 1u, 1u, 0u};
  const std::uint64_t k = sm::draw_key(0x98u, v.data(), 20u, table);
  MPT_CHECK(k != 0u);
  MPT_CHECK_EQ(sm::draw_key(0x98u, v.data(), 20u, table), k);
  MPT_CHECK(sm::draw_key(0x98u, v.data(), 19u, table) != k);
  MPT_CHECK(sm::draw_key(0x90u, v.data(), 20u, table) != k);
  v[19].pos[0] = 99.0f;
  MPT_CHECK(sm::draw_key(0x98u, v.data(), 20u, table) != k);
}
