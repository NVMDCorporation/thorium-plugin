#pragma once
// Runs a look on a photo, on the graphics card if there is one that can.
#include <atomic>
#include <memory>
#include <string>

#include "color.h"
#include "controls.h"

namespace photo {

struct Depths { int w = 0, h = 0; std::vector<float> rgba; };       // 1 = near

class Darkroom {
public:
    Darkroom();
    ~Darkroom();
    // The lens's own settings for a photo: always the best quality, or a quick one while a slider moves.
    static panel::Look lookOf(const panel::Values& v, bool quick = false);

    bool fast() const;                                   // there is a graphics card, and it works
    std::string device();                                // "Metal", "OpenCL" or "CPU"
    // The depth map of a photo, made from its smaller copy. Empty when it can't be made.
    std::shared_ptr<const Depths> depths(const Work& small);
    // Puts the result into `to`, which can be `from`. Returns false when `stop` came first.
    bool run(const panel::Look& look, const Work& from, const Depths* depth, Work& to,
             const std::atomic<bool>* stop = nullptr, Found* seen = nullptr);

private:
    struct Inside;
    std::unique_ptr<Inside> in_;
};

}  // namespace photo
