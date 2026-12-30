#pragma once
// GPU drivers are looked up at run time, so the plugin loads on machines that
// have only some of them.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
inline void* openLibrary(const char* n) { return reinterpret_cast<void*>(LoadLibraryA(n)); }
inline void* findSymbol(void* l, const char* n) { return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(l), n)); }
#else
#include <dlfcn.h>
inline void* openLibrary(const char* n) { return dlopen(n, RTLD_NOW | RTLD_LOCAL); }
inline void* findSymbol(void* l, const char* n) { return dlsym(l, n); }
#endif
