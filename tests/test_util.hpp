// Tiny self-contained test harness shared by the C++ unit tests.
#pragma once

#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace testutil {

struct TestCase {
  std::string name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> tests;
  return tests;
}

inline int& failureCount() {
  static int failures = 0;
  return failures;
}

inline int& checkCount() {
  static int checks = 0;
  return checks;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

inline void reportFailure(const char* file, int line, const std::string& msg) {
  ++failureCount();
  std::cerr << "  FAIL " << file << ":" << line << ": " << msg << "\n";
}

inline int runAll(const std::string& filter) {
  int ran = 0, failedTests = 0;
  for (const auto& t : registry()) {
    if (!filter.empty() && t.name.find(filter) == std::string::npos) continue;
    ++ran;
    int before = failureCount();
    std::cout << "[ RUN  ] " << t.name << std::endl;
    try {
      t.fn();
    } catch (const std::exception& e) {
      reportFailure(__FILE__, __LINE__, std::string("uncaught exception: ") + e.what());
    } catch (...) {
      reportFailure(__FILE__, __LINE__, "uncaught unknown exception");
    }
    if (failureCount() != before) ++failedTests;
    std::cout << (failureCount() != before ? "[ FAIL ] " : "[  OK  ] ") << t.name << std::endl;
  }
  std::cout << "\n" << ran << " tests, " << checkCount() << " checks, " << failedTests
            << " failed tests, " << failureCount() << " failed checks\n";
  if (ran == 0) {
    std::cerr << "No tests matched filter '" << filter << "'\n";
    return 2;
  }
  return failureCount() == 0 ? 0 : 1;
}

}  // namespace testutil

#define TEST(name)                                                        \
  static void test_##name();                                              \
  static ::testutil::Registrar registrar_##name(#name, test_##name);      \
  static void test_##name()

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++::testutil::checkCount();                                           \
    if (!(cond)) ::testutil::reportFailure(__FILE__, __LINE__, #cond);    \
  } while (0)

#define CHECK_EQ(a, b)                                                                                  \
  do {                                                                                                  \
    ++::testutil::checkCount();                                                                         \
    auto _va = (a);                                                                                     \
    auto _vb = (b);                                                                                     \
    if (!(_va == _vb)) {                                                                                \
      std::ostringstream _oss;                                                                          \
      _oss << #a << " == " << #b << " (got " << _va << " vs " << _vb << ")";                            \
      ::testutil::reportFailure(__FILE__, __LINE__, _oss.str());                                        \
    }                                                                                                   \
  } while (0)

#define CHECK_NEAR(a, b, eps)                                                      \
  do {                                                                             \
    ++::testutil::checkCount();                                                    \
    double _va = (a), _vb = (b);                                                   \
    if (std::fabs(_va - _vb) > (eps)) {                                            \
      std::ostringstream _oss;                                                     \
      _oss << #a << " ~ " << #b << " (got " << _va << " vs " << _vb << ")";        \
      ::testutil::reportFailure(__FILE__, __LINE__, _oss.str());                   \
    }                                                                              \
  } while (0)
