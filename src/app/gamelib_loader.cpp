#include "gamelib_loader.hpp"

#include "mpt/diagnostics/log.hpp"
#include "mpt/platform/platform.hpp"
#include "mpt/runtime/rso_modules.hpp"

#include <string>

namespace mpt::app {

LoadedGameModule::~LoadedGameModule() {
  unload();
}

void LoadedGameModule::unload() {
  if (m_tables && m_tables->set_dispatcher) {
    m_tables->set_dispatcher(nullptr);
  }
  m_tables = nullptr;
  if (m_handle) {
    mpt::platform::close_dynamic_library(m_handle);
    m_handle = nullptr;
  }
}

bool LoadedGameModule::load(const std::filesystem::path& module_path,
                            mpt::rt::RuntimeDispatcher& dispatcher,
                            std::string_view expected_gamelib_id,
                            std::string* error_out) {
  unload();

  std::string dl_err;
  void* handle = mpt::platform::open_dynamic_library(module_path, &dl_err);
  if (!handle) {
    if (error_out) {
      *error_out = dl_err.empty() ? "Failed to open game module DLL." : dl_err;
    }
    return false;
  }

  auto fn = reinterpret_cast<mpt::rt::MptGameLibTablesFn>(
      mpt::platform::get_library_symbol(handle, mpt::rt::kGameLibTablesSymbol));
  if (!fn) {
    mpt::platform::close_dynamic_library(handle);
    if (error_out) {
      *error_out = "Missing export symbol '" + std::string(mpt::rt::kGameLibTablesSymbol) + "'.";
    }
    return false;
  }

  const mpt::rt::MptGameLibTables* tbl = fn();
  if (!tbl) {
    mpt::platform::close_dynamic_library(handle);
    if (error_out) {
      *error_out = "Game module returned null tables descriptor.";
    }
    return false;
  }

  if (tbl->abi_version != mpt::rt::kGameLibAbiVersion) {
    mpt::platform::close_dynamic_library(handle);
    if (error_out) {
      *error_out = "Game module ABI mismatch (got " + std::to_string(tbl->abi_version) +
                   ", expected " + std::to_string(mpt::rt::kGameLibAbiVersion) + ").";
    }
    return false;
  }

  // Copied: the string lives in the module, which is unloaded below on a mismatch.
  const std::string actual_id = tbl->gamelib_id ? tbl->gamelib_id : "";
  if (!expected_gamelib_id.empty() && expected_gamelib_id != "dev" &&
      actual_id != expected_gamelib_id) {
    mpt::platform::close_dynamic_library(handle);
    if (error_out) {
      *error_out = "Game module gamelib_id mismatch (got '" + std::string(actual_id) +
                   "', expected '" + std::string(expected_gamelib_id) + "').";
    }
    return false;
  }

  dispatcher.register_module_table({tbl->entries, tbl->entry_count});
  if (tbl->set_dispatcher) {
    tbl->set_dispatcher(&dispatcher);
  }

  // Optional: ahead-of-time recompiled `.rso` modules, bound lazily when the guest links them.
  auto& rso_binder = mpt::rt::RsoModuleBinder::instance();
  rso_binder.reset();
  if (auto rso_fn = reinterpret_cast<mpt::rt::MptGameLibRsoFn>(
          mpt::platform::get_library_symbol(handle, mpt::rt::kGameLibRsoSymbol))) {
    const mpt::rt::MptRsoModuleList* list = rso_fn();
    if (list != nullptr && list->abi_version == mpt::rt::kGameLibAbiVersion && list->modules != nullptr) {
      rso_binder.add_modules({list->modules, list->count});
      MPT_LOG_INFO(mpt::diag::LogCategory::Core, "RSO modules available: {}", list->count);
    }
  }
  rso_binder.install(dispatcher);

  m_handle = handle;
  m_tables = tbl;
  MPT_LOG_INFO(mpt::diag::LogCategory::Core,
               "LoadedGameModule={} Functions={} Entry=0x{:08X} GameLibId={}",
               tbl->module_name ? tbl->module_name : "<unknown>",
               tbl->entry_count,
               tbl->dol_entry_point,
               actual_id);
  return true;
}

} // namespace mpt::app
