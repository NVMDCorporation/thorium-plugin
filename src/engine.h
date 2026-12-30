#pragma once
#include <mutex>
#include <vector>

#include "backend.h"
#include "lensdb.h"

enum View { VIEW_RESULT, VIEW_SPLIT, VIEW_DEPTH, VIEW_SKIN, VIEW_FLARES, VIEW_MATTE };

constexpr int kFilterSlots = 10, kFirstSlots = 2;       // most, and how many a panel starts with

constexpr int kLights = 8;                              // most that can be placed by hand
enum FlareMode { FLARES_AUTO, FLARES_MANUAL, FLARES_BOTH };             // in menu order
enum LightKind { LIGHT_PICTURE, LIGHT_ALWAYS };         // in menu order

constexpr double kLightPlaces[kLights] = {0.5, 0.4, 0.6, 0.3, 0.7, 0.2, 0.8, 0.1};       // where they start

// A light that flares because the user says so.
struct Light {
    int kind = LIGHT_PICTURE;          // what shines inside the circle, or a lamp of its own
    float x = 0.5f, y = 0.5f, size = 0.2f;                 // place in the frame, from the bottom left; 1 = a fifth of its longer side
    float reach = 0;                   // how far it may move and still be followed, 1 = the longer side; 0 = it stays put
    float gain = 1, warm = 0, streak = 1, ghost = 1;       // warm: -1 blue to 1 orange
};

enum Quality { QUALITY_BEST, QUALITY_DRAFT };           // in menu order

// Everything the user can set, already evaluated for one frame.
struct Settings {
    float strength = 1;                // 0..2
    float closed = 0;                  // stops the iris is closed from wide open
    int transfer = 1;
    bool draft = false, best = false;  // quick previews, slow final renders
    int view = VIEW_RESULT;
    float splitPos = 0.5f;

    float blur = 0.3f;                 // background blur
    float focus = 0.7f, focusRange = 0.05f;
    bool focusPick = false;
    float focusX = 0.5f, focusY = 0.5f;
    bool depthInvert = false;
    float depthNear = 1, depthFar = 0, depthBalance = 0, edgeClean = 0.5f;

    float highlights = 0.5f, flareThreshold = 0.5f, skin = 0.35f;
    int flareMode = FLARES_AUTO;
    Light lights[kLights];
    int lightCount = 0;                // in use, unless the flares are automatic
    float streakLength = 1, flareHue = 0;                  // multiplier, degrees
    float centreX = 0, centreY = 0;    // lens whack, fraction of the frame

    // trait multipliers, 1 = as the lens does it
    float mSwirl = 1, mBokeh = 1, mGlow = 1, mVeil = 1, mStreak = 1, mGhost = 1;
    float mSoft = 1, mCa = 1, mDist = 1, mVig = 1, mColour = 1, mBreathe = 1, mSqueeze = 1;

    // filters in front of the lens; not affected by `strength`
    struct { const Filter* filter = nullptr; float strength = 0; } filters[kFilterSlots];
    float starAngle = 45, starLength = 1;                      // degrees, multiplier
    float gradPos = 0.6f, gradAngle = 0, gradSoft = 0.3f;      // from the bottom of the frame; 0 degrees = dark on top
    bool diopter = false;
    float diopterPos = 0.5f, diopterAngle = 0, diopterFocus = 0.1f;

    // glow of the film stock around lights; not affected by `strength`

    // removal of the lens that shot the footage
    float rmDist = 0, rmVig = 0, rmCa = 0;
};

// A depth map in main memory or on the device: x channel, 1 = near.
struct DepthMap {
    Buf buf = nullptr;
    int w = 0, h = 0, stride = 0;
};

struct Image {
    Buf buf = nullptr;
    int stride = 0;                    // in pixels
};

// A line drawn through every lamp: an anamorphic streak or two star points.
struct Ray {
    float angle, length, gain;
    Rgb colour, corner;                                    // corner: colour from a lamp there
    bool lens;
    Rgb before{1, 1, 1}, after{1, 1, 1};                   // grads in front of the filter that draws it, and behind
    float thick = 0;                                       // pixels at 1920 wide, 0 = as thin as the lamp
    bool even = false;                                     // as bright far out as near the lamp
};

// True when the settings leave the picture exactly as it is.
bool isUntouched(const Settings& s);
void buildParams(const Lens& lens, const Settings& s, int w, int h, bool hasDepth, Params& p, std::vector<Ray>* rays = nullptr);

// Which of the Fine Tune controls have anything to work on, with this lens at
// this aperture. The rest are hidden.
struct Traits { bool swirl, bokeh, oval, glow, veil, streak, ghost, soft, ca, dist, vig, colour, breathe; };
Traits traitsOf(const Lens& lens, float closed, bool blurs);

// Scratch buffers for one queue, reused between frames.
class Workspace {
public:
    explicit Workspace(std::shared_ptr<Backend> b) : backend(std::move(b)) {}
    ~Workspace();
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;
    Buf get(int slot, size_t bytes);

    std::shared_ptr<Backend> backend;
    std::mutex lock;

private:
    struct Slot { Buf buf = nullptr; size_t bytes = 0; };
    std::vector<Slot> slots_;
};

// Where a placed light turned out to be: 0 to 1 like Light, and how surely, 0 when it is out or covered.
struct Found { float x = 0, y = 0, sure = 0; };
struct Lamp { float radius = 0, bright = 0, warm = 0; };
// From how bright on something is a light: a code value in graded pictures, scene light otherwise.
float lightFrom(const Settings& s);
// Looks for the light in a square of n * n cells {brightest, average, how much of a light, how warm}
// with the place it is expected at in the middle. Cells are `cell` pixels wide. Gives the
// place in cells and what it looks like, its radius in cells. Up to `largest` cells it can be
// a lamp. With `like`, only one that looks much like that.
Found seekLight(const float* cells, int n, float largest, Lamp& lamp, const Lamp* like = nullptr);

// Renders one full frame. The caller holds ws.lock.
void renderLens(Workspace& ws, const Lens& lens, const Settings& s, int w, int h,
                Image src, Image dst, const DepthMap* depth, Found* seen = nullptr);   // seen: kLights of them

// Small sRGB copy of the frame for the depth map: outW*outH RGBA floats.
void shrinkForDepth(Workspace& ws, const Settings& s, int w, int h, Image src,
                    int outW, int outH, float gain, std::vector<float>& rgba);

enum Slots { S_A, S_B, S_M1, S_M2, S_G, S_F, S_S0, S_S1, S_FL, S_SP, S_DEPTH, S_SHRINK, S_HOSTIN, S_HOSTOUT, S_LIT, S_HALF, S_LOWIN, S_LOWIN2, S_LOWIN3, S_LOWIN4, S_LOWOUT, S_LOOK, S_DIM, S_STAR, S_SEEK, S_COUNT };
