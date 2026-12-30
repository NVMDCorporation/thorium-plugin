// The depth map file opens but cannot run. A frame without depth beats no frame.
#include <stdexcept>

#include "check.h"
#include "depth.h"
#include "frame.h"
#include "scene.h"

namespace depth {
static int calls = 0;
void setFolder(const std::string&) {}
std::string problem() { return ""; }
void prepare() {}
std::string knownProblem() { return ""; }
void finish() {}
void inputSize(int, int, bool, int& w, int& h) { w = 28; h = 14; }
MapPtr estimate(const std::vector<float>&, int, int, bool, const void*, double) { calls++; throw std::runtime_error("The depth map cannot run (test)"); }
MapPtr again(const void*, double, int, int) { return nullptr; }
std::vector<float> stabilise(const MapPtr&, const std::vector<MapPtr>&, float) { return {}; }
}  // namespace depth

int main() {
    const int w = 160, h = 90;
    std::vector<float> in, unused, with(size_t(w) * h * 4), without(with.size());
    makeScene(in, unused, w, h, w);
    const auto cpu = makeCpuBackend();
    panel::Values v = panel::defaults();
    const auto draw = [&](std::vector<float>& out) {
        try {
            renderFrame(cpu, panel::look(v), w, h, {in.data(), w, false}, {out.data(), w, false},
                        [&](int, HostPicture& p) { p = {unused.data(), w, false}; return true; });
        } catch (const std::exception& e) {
            check(false, std::string("the frame is made: ") + e.what());
        }
    };
    draw(with);
    check(depth::calls > 0, "the depth map was asked for");
    v[size_t(panel::indexOf("depthSource"))].x = 1;
    draw(without);
    check(with == without && with != in, "the picture is the one without a depth map");
    return report();
}
