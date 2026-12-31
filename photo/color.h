#pragma once
// From a photo's own colors to the ones the lenses work in, and back. In between
// nothing is cut off: colors outside of sRGB become values below 0 or above 1.
#include "picture.h"

namespace photo {

// Four floats a pixel, coded like sRGB, any size. The last one is not used. The bottom
// row comes first, as the engine wants it; row() counts from the top.
struct Work {
    int w = 0, h = 0;
    std::vector<float> rgba;
    const float* row(int y) const { return &rgba[size_t(h - 1 - y) * size_t(w) * 4]; }
    float* row(int y) { return &rgba[size_t(h - 1 - y) * size_t(w) * 4]; }
};

// Throws Problem when the photo's profile is not for RGB.
Work toWork(const Picture& p);
// A part of it.
Work toWork(const Picture& p, int x, int y, int w, int h);
// All of it, made smaller: at most `longest` pixels.
Work toSmall(const Picture& p, int longest);
// Puts the colors into `p`, which is a copy of the photo: transparency stays as it was.
void fromWork(const Work& from, Picture& p);

Work resized(const Work& from, int w, int h);           // each pixel the average of what it covers

// A screen's colors. An empty profile stands for sRGB.
class Screen {
public:
    explicit Screen(const Bytes& icc = {});
    ~Screen();
    Screen(const Screen&) = delete;
    Screen& operator=(const Screen&) = delete;
    // Part of a picture as 8 bits red, green, blue, 255. `to` holds w * h * 4 bytes.
    void show(const Work& from, int x, int y, int w, int h, uint8_t* to) const;
    static Bytes displayP3();                           // a profile to make one with

private:
    void* change_ = nullptr;
};

}  // namespace photo
