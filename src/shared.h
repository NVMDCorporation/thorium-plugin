// Data shared between the host code and every GPU kernel. Scalars and scalar
// arrays only, so the layout is identical in C++, OpenCL C, Metal and CUDA.
#ifndef LENS_SHARED_H
#define LENS_SHARED_H

#define MAX_TAPS 128
#define FEW_TAPS 32          // enough for small blurs
#define SPIRAL 768           // samples of the best quality, 6 times MAX_TAPS
#define MAX_GHOSTS 16
#define MAX_LIGHTS 8         // placed by hand
#define DISC_RINGS 16
#ifndef MAX_MIPS
#define MAX_MIPS 8           // the photo version is built with more, for its larger pictures
#endif

typedef struct {
    int w, h;                 // full frame size
    int transfer;             // see decodeTransfer
    int taps;                 // aperture samples in use
    int turns;                // up to this many times as many around lights, for a better quality
    float mergeFrom;          // blurs above this many pixels come from the half-size version
    int bicubic;              // 1 = sharp resampling, 0 = draft
    int view;                 // 0 result, 1 split, 2 depth, 3 skin mask, 4 flares only
    int hasDepth;             // 0 none, 1 single-channel-in-x map in in1
    int depthW, depthH, depthStride;
    int ghostCount, ghostTaps;
    int flaresOn;
    int splitOn;              // split diopter

    float cx, cy;             // optical centre, pixels
    float invR;               // 1 / half diagonal
    float splitPos;
    float renderScale;        // longest side / 1920, keeps looks size independent

    // highlight expansion (exactly undone before encoding)
    float hiT, hiK;

    // lens removal
    float rmK, rmVig, rmCA, rmScale;

    // depth to blur
    float focus, focusRange, focusX, focusY;
    int focusPick, depthInvert;
    float depthNear, depthFar, depthGamma, edgeClean, maxCoc, fieldCurve;

    // aperture
    float sqx, sqy;           // oval scale of the aperture in the image
    float swirl, turn, lean, grow, onion;
    float rimc;               // how much brighter the edges of the discs get towards the corners
    float arc;                // the same on the outer side only, and as much less on the side of the middle
    float bubble;             // brighter edges of small discs, times their radius
    float catX, catY, catR;   // the front of the barrel, seen from the scene: shift per picture radius, and size
    float cutX, cutY, cutR;   // its back, seen through the squeeze
    float clipFrom;           // from here outwards both clip no more, so that some light is left

    // edge aberrations
    float soft, coma, astig;

    // glow and veil, from the lens and any filters together
    float core;               // share of light that is not scattered
    float veil;
    float veilR, veilG, veilB;

    // flares
    float flareT;
    float lampGain;           // what the filters let through of a lamp to the lens
    float haloGain, haloRad, haloR, haloG, haloB;
    float rainbow;

    // geometry
    float k1, k2, ax, scale, ca;

    // colour and falloff
    float vig, vigP;
    float cR, cG, cB;         // centre cast
    float eR, eG, eB;         // edge cast
    float contrast, skin;

    // filters in front of the lens
    float fR, fG, fB, desat;
    float grR, grG, grB;      // light passed by the dark side of the grads
    float grX, grY, grPos, grSoft;
    float spX, spY, spPos, spSoft, spFocus;

    int mipW[MAX_MIPS], mipH[MAX_MIPS], mipOff[MAX_MIPS];   // level 0 = half size
    int flW[MAX_MIPS], flH[MAX_MIPS], flOff[MAX_MIPS];      // level 0 = quarter size
    float glowW[MAX_MIPS][3];     // scattered light per level and colour
    float ghost[MAX_GHOSTS][12];  // scale, radius, gain, r, g, b, and r, g, b for a lamp in the corner; the scale and radius upright (0 = the same, and as oval as the discs), and how hollow it is
    int lightCount;
    float light[MAX_LIGHTS][8];   // x, y, radius (below 0 = shines by itself, else it is the picture's light in there), r, g, b, and how strong its lines and its reflections are
    float tap[MAX_TAPS][3];       // places in the aperture, along a golden spiral, and its edge there
    float few[FEW_TAPS][2];       // the same places for small blurs
    float disc[2][DISC_RINGS][3]; // light in rings of equal area, behind and in front of the focus
} Params;

// Per-dispatch values.
typedef struct {
    int w, h;                 // output size
    int inW, inH, inOff, inStride;
    int outOff, outStride;
    int srcStride;            // stride of the host image bound to in3 (or in0 for prep)
    int step;                 // streak step, or mip level
    float a, b;
    float dx, dy;             // streak direction
    float r, g, bl;           // streak colour
} Pass;

#endif
