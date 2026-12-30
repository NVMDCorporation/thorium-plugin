#pragma once
// One frame, from the host's picture to the host's picture. Used by both the
// graphics card and the processor path.
#include <functional>

#include "controls.h"

// Blue, green, red, alpha, top row first.
struct HostPicture {
    Buf buf = nullptr;
    int stride = 0;                     // in pixels
    bool half = false;                  // 16-bit floats
};

// Fetches the picture `back` frames earlier; false when there is none of this size.
using Earlier = std::function<bool(int back, HostPicture&)>;
constexpr int kEarlierFrames = 2;

// Throws std::runtime_error when the frame cannot be made.
void renderFrame(const std::shared_ptr<Backend>& backend, const panel::Look& look, int w, int h,
                 HostPicture src, HostPicture dst, const Earlier& earlier, const void* clip = nullptr, double frame = 0);
