#pragma once

#include <cmath>
#include <cstdio>
#include <exception>
#include <functional>
#include <string>
#include <vector>

namespace mpt::test {

struct TestCase {
  std::string name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> fn) {
    registry().push_back(TestCase{name, std::move(fn)});
  }
};

struct AssertionFailure : std::exception {
  std::string msg;
  explicit AssertionFailure(std::string m) : msg(std::move(m)) {}
  const char* what() const noexcept override { return msg.c_str(); }
};

inline void check(bool cond, const char* expr, const char* file, int line) {
  if (!cond) {
    throw AssertionFailure(std::string(file) + ":" + std::to_string(line) +
                           ": assertion failed: " + expr);
  }
}

template <typename A, typename B>
inline void check_eq(const A& a, const B& b, const char* expr, const char* file, int line) {
  if (!(a == b)) {
    throw AssertionFailure(std::string(file) + ":" + std::to_string(line) +
                           ": equality failed: " + expr);
  }
}

inline void check_near(float a, float b, float eps, const char* expr, const char* file, int line) {
  if (std::fabs(a - b) > eps) {
    throw AssertionFailure(std::string(file) + ":" + std::to_string(line) +
                           ": float near failed: " + expr);
  }
}

} // namespace mpt::test

#define MPT_TEST(name)                                                       \
  static void test_fn_##name();                                              \
  static ::mpt::test::Registrar test_reg_##name(#name, test_fn_##name);      \
  static void test_fn_##name()

#define MPT_CHECK(expr) ::mpt::test::check(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
#define MPT_CHECK_EQ(a, b) ::mpt::test::check_eq((a), (b), #a " == " #b, __FILE__, __LINE__)
#define MPT_CHECK_NEAR(a, b, eps) ::mpt::test::check_near((a), (b), (eps), #a " ~= " #b, __FILE__, __LINE__)
