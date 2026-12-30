#pragma once
// Shared by the two halves of the Premiere plugin: effect.cpp has the controls
// and renders on the processor, gpu.cpp renders on the graphics card.
#include <exception>
#include <string>

#include "log.h"

// Name saved in projects.
#define MATCH_NAME PRODUCT_ID

#ifdef _WIN32
#define PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// Finds the lens library and the depth map next to the plugin. Safe to call often.
void prepareFolders();

inline void report(const char* what) { logLine(what); }
