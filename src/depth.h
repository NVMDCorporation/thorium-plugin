#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// The built-in depth map. The estimator and its runtime are loaded from the plugin
// bundle on first use, so the plugin works (without depth) when they are absent.
namespace depth {

struct Map {
    int w = 0, h = 0;
    std::vector<float> z;     // raw output, larger = nearer
    float lo = 0, hi = 1;     // robust range of z
};
using MapPtr = std::shared_ptr<const Map>;

// Folder holding depth.onnx and the runtime library.
void setFolder(const std::string& path);
// Empty when ready, otherwise why not, in words for the user. The first call
// opens the estimator, which can take seconds.
std::string problem();
// For threads that must not wait: starts opening the estimator in the background,
// and what is known so far (empty while it is still opening).
void prepare();
std::string knownProblem();
// Waits for the background work. Call before the plugin is unloaded.
void finish();
// Size of the small picture `estimate` wants for a frame, with the frame's shape.
void inputSize(int frameW, int frameH, bool draft, int& w, int& h);
// rgba: sRGB 0..1. Results are remembered by picture content.
// Its outlines are fitted to the picture.
// Throws std::runtime_error when the estimator cannot run. For drafts, `quick` takes
// the map of the last picture when that looks almost the same, a few times in a row,
// and while a shot plays, the newest map there is, as the estimator works beside it.
MapPtr estimate(const std::vector<float>& rgba, int w, int h, bool quick = false, const void* clip = nullptr, double frame = 0);
// While a clip plays as a draft, most frames can do without even looking at the
// picture, for which the graphics card would have to finish everything before it.
// Gives the newest map of this clip, or nothing when a picture is needed again.
MapPtr again(const void* clip, double frame, int w, int h);
bool alike(const std::vector<float>& a, const std::vector<float>& b);     // two pictures of one size
bool sameShot(const std::vector<float>& a, const std::vector<float>& b, int w, int h);  // moved perhaps, but no cut between them

// Which way things went from one small picture to another, in pixels, block by block.
struct Motion { int across = 0, down = 0, block = 1; std::vector<float> x, y; };
Motion motionBetween(const std::vector<float>& from, const std::vector<float>& to, int w, int h);
// The depths of one picture, moved to where things are in another. range: how far apart near and far are.
std::vector<float> follow(const std::vector<float>& z, const std::vector<float>& from, const std::vector<float>& to, int w, int h, const Motion& m, float range);
// The same without seeing the other picture: everything goes on the way it went.
std::vector<float> carryOn(const std::vector<float>& z, int w, int h, const Motion& m, float frames);

// Moves the outlines in a small map to where they are in the picture, at the picture's size.
// range: how far apart near and far are in the map.
std::vector<float> fitToPicture(const std::vector<float>& rgba, int w, int h, const std::vector<float>& z, int zw, int zh, float range);

// Blend with earlier frames where they agree, to calm flicker, and scale to
// 0..1. Returns RGBA rows ready for the engine.
std::vector<float> stabilise(const MapPtr& now, const std::vector<MapPtr>& before, float amount);

}  // namespace depth
