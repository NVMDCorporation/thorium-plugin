#pragma once
// The two halves of the stand-in for Premiere. They cannot share Adobe headers.
#include <string>
#include <vector>

#include "check.h"
#include "frame.h"
#include "gpuhost.h"

// One control as a host stores it. Points are fractions from the top left.
struct Saved { panel::Type type; double x = 0, y = 0; };

// Pictures are blue, green, red, alpha floats, top row first.
struct GpuRun {
    std::vector<Saved> saved;
    std::vector<std::vector<float>> frames;     // newest first
    int w = 0, h = 0;
    int menusFrom = 1;                          // what the host counts menu entries from
    bool half = false, dropGroups = false, dropArt = false, draft = false;
    int framework = 1;                          // 1 OpenCL, 2 Metal, 3 DirectX
    // results
    bool created = false;
    int asked = 0;                              // earlier frames asked for
    std::vector<float> out;
};
// Renders one frame through the plugin's graphics card entry point.
void runGpu(void* entry, GpuHost& device, GpuRun& run);
