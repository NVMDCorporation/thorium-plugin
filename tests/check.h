#pragma once
#include <cstdio>
#include <string>
inline int& failures() { static int n = 0; return n; }
inline int& checks() { static int n = 0; return n; }
inline void check(bool ok, const std::string& what) {
    checks()++;
    if (!ok) { failures()++; std::printf("FAIL  %s\n", what.c_str()); }
}
inline int report() { std::printf("%d checks, %d failed\n", checks(), failures()); return failures() ? 1 : 0; }
