// bbport: GPU-side assertion failures stop the port with exit code 23.
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <execinfo.h>
#endif
#include "common/assert.h"
#include "common/logging/log.h"

// bbport: which call failed (e.g. a generic vk::Result Check), as module+offset frames;
// symbolize with llvm-symbolizer --obj=bb-probe.exe 0x140000000+offset.
static void print_backtrace() {
#ifdef _WIN32
    void* frames[32];
    const USHORT n = RtlCaptureStackBackTrace(1, 32, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        HMODULE module = nullptr;
        char name[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCSTR>(frames[i]), &module) &&
            module) {
            GetModuleFileNameA(module, name, sizeof(name));
        }
        const char* base = std::strrchr(name, '\\');
        std::fprintf(stderr, "  @%u %s+0x%llx\n", i, base ? base + 1 : name,
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(frames[i]) -
                                                     reinterpret_cast<uintptr_t>(module)));
    }
#else
    // Same frames on Linux (module+offset, symbolize with addr2line -e <module> offset).
    void* frames[32];
    const int n = backtrace(frames, 32);
    for (int i = 1; i < n; ++i) {
        Dl_info info{};
        const char* name = "?";
        uintptr_t base = 0;
        if (dladdr(frames[i], &info) && info.dli_fname) {
            name = info.dli_fname;
            base = reinterpret_cast<uintptr_t>(info.dli_fbase);
        }
        const char* file = std::strrchr(name, '/');
        std::fprintf(stderr, "  @%d %s+0x%llx%s%s\n", i - 1, file ? file + 1 : name,
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(frames[i]) - base),
                     info.dli_sname ? " " : "", info.dli_sname ? info.dli_sname : "");
    }
#endif
}

void assert_fail_impl() {
    std::fflush(stdout);
    std::fputs("STOP: GPU library assertion failed (see GPU log above)\n", stderr);
    print_backtrace();
    std::fflush(stderr);
    std::_Exit(23);
}

[[noreturn]] void unreachable_impl() {
    assert_fail_impl();
    throw std::runtime_error("Unreachable code");
}

void assert_fail_debug_msg(const char* msg) {
    LOG_CRITICAL(Debug, "Assertion Failed!\n{}", msg);
    assert_fail_impl();
}
