/*
 * Copyright (c) The dispenso Authors.
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <dlfcn.h>
#endif // _WIN32

#include <cstdint>
#include <string>

#include <gtest/gtest.h>

// This executable links neither dispenso nor the module, so dlopen() loads both, as it loads a
// plugin or a Python extension. A shared object with an initial-exec TLS access needs its whole TLS
// block in static TLS, and too little is left for objects loaded with dlopen() to hold dispenso's
// or the module's.
namespace {
using RunFn = int64_t (*)(int64_t);

#if defined(_WIN32)
// LoadLibrary() runs the module's and dispenso.dll's static constructors under the loader lock,
// and at exit the dynamically loaded dispenso.dll is detached while its pool threads still run.
RunFn loadModule(std::string& error) {
  std::string path = DISPENSO_DLOPEN_MODULE;
  for (char& c : path) {
    if (c == '/') {
      c = '\\';
    }
  }
  HMODULE module = LoadLibraryA(path.c_str());
  if (module == nullptr) {
    error = "LoadLibrary failed: " + std::to_string(GetLastError());
    return nullptr;
  }
  auto run = reinterpret_cast<RunFn>(
      reinterpret_cast<void*>(GetProcAddress(module, "dispensoDlopenModuleRun")));
  if (run == nullptr) {
    error = "GetProcAddress failed: " + std::to_string(GetLastError());
  }
  return run;
}
#else
RunFn loadModule(std::string& error) {
  void* module = dlopen(DISPENSO_DLOPEN_MODULE, RTLD_NOW | RTLD_LOCAL);
  if (module == nullptr) {
    error = dlerror();
    return nullptr;
  }
  auto run = reinterpret_cast<RunFn>(dlsym(module, "dispensoDlopenModuleRun"));
  if (run == nullptr) {
    error = dlerror();
  }
  return run;
}
#endif // _WIN32
} // namespace

TEST(Dlopen, ModuleUsingDispenso) {
  std::string error;
  RunFn run = loadModule(error);
  ASSERT_NE(run, nullptr) << error;
  EXPECT_EQ(run(1000), int64_t{1000} * 999 / 2);
  // Not unloaded: the pool threads the module started keep running dispenso's code.
}
