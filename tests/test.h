// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Minimal test harness: TEST(name) { CHECK(...); CHECK_EQ(a, b); }
#pragma once

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace t {

struct Case {
    const char           *name;
    std::function<void()> fn;
};

inline std::vector<Case> &cases() {
    static std::vector<Case> c;
    return c;
}
inline int &failures() {
    static int f = 0;
    return f;
}

struct Reg {
    Reg(const char *n, std::function<void()> f) { cases().push_back({n, std::move(f)}); }
};

template <typename A, typename B> void check_eq(const A &a, const B &b, const char *ea, const char *eb, const char *file, int line) {
    if (!(a == b)) {
        std::ostringstream ss;
        ss << file << ":" << line << ": CHECK_EQ(" << ea << ", " << eb << ") failed: [" << a << "] != [" << b << "]";
        std::fprintf(stderr, "    %s\n", ss.str().c_str());
        ++failures();
    }
}

inline int run_all(int argc, char **argv) {
    int ran = 0;
    for (auto &c : cases()) {
        if (argc > 1 && std::string(c.name).find(argv[1]) == std::string::npos) continue;
        int before = failures();
        std::fprintf(stderr, "[ RUN  ] %s\n", c.name);
        c.fn();
        std::fprintf(stderr, "[ %s ] %s\n", failures() == before ? " OK " : "FAIL", c.name);
        ++ran;
    }
    std::fprintf(stderr, "%d tests, %d failed checks\n", ran, failures());
    return failures() ? 1 : 0;
}

} // namespace t

#define T_CAT2(a, b) a##b
#define T_CAT(a, b)  T_CAT2(a, b)
#define TEST(name)                                                    \
    static void   T_CAT(test_, name)();                               \
    static t::Reg T_CAT(reg_, name)(#name, &T_CAT(test_, name));      \
    static void   T_CAT(test_, name)()

#define CHECK(c)                                                                                  \
    do {                                                                                          \
        if (!(c)) {                                                                               \
            std::fprintf(stderr, "    %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c);         \
            ++t::failures();                                                                      \
        }                                                                                         \
    } while (0)

#define CHECK_EQ(a, b) t::check_eq((a), (b), #a, #b, __FILE__, __LINE__)
