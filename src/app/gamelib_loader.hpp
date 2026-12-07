#pragma once

#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/gamelib_abi.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace mpt::app {

class LoadedGameModule {
public:
  LoadedGameModule() = default;
  ~LoadedGameModule();

  LoadedGameModule(const LoadedGameModule&) = delete;
  LoadedGameModule& operator=(const LoadedGameModule&) = delete;

  bool load(const std::filesystem::path& module_path,
            mpt::rt::RuntimeDispatcher& dispatcher,
            std::string_view expected_gamelib_id,
            std::string* error_out = nullptr);

  void unload();

  bool is_loaded() const noexcept { return m_handle != nullptr && m_tables != nullptr; }
  const mpt::rt::MptGameLibTables* tables() const noexcept { return m_tables; }

private:
  void* m_handle = nullptr;
  const mpt::rt::MptGameLibTables* m_tables = nullptr;
};

} // namespace mpt::app
