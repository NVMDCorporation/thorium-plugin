#pragma once
#include <functional>
#include <vector>

#include "engine.h"

// Follows one light from frame to frame by its place, size, brightness and color.
// While something covers it, it is expected to go on the way it went.
class LightTracker {
public:
    // x, y: where it is in the finished picture, 0 to 1 from the bottom left. reach: how far
    // around that to look at first, 1 = the longer side.
    LightTracker(float x, float y, float reach) : x_(x), y_(y), first_(reach) {}
    // The next frame, 32-bit RGBA in main memory. `sure` in the answer is 0 while the light is not seen.
    Found next(const Lens& lens, const Settings& s, int w, int h, const float* rgba, int stride);
    int lost() const { return lost_; }              // frames since it was last seen
    bool gone() const;                              // it left the picture, or was away too long

private:
    float x_, y_, first_;
    float vx_ = 0, vy_ = 0;
    Lamp like_;
    bool known_ = false;
    int lost_ = 0, seen_ = 0;
};

struct TrackPoint { double t; float x, y; bool seen; };
// The few points that tell the same path when joined by straight lines, from those where
// the light was seen. Points must be in order of time.
std::vector<TrackPoint> fewer(const std::vector<TrackPoint>& path, float off = 0.0008f);
