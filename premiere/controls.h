#pragma once
// The control panel for hosts that number their controls, such as Premiere:
// what the controls are, what they mean, and how they react to each other.
// Knows nothing about Adobe's headers, so it can be tested on any machine.
#include <string>
#include <vector>

#include "engine.h"
#include "filterart.h"

namespace panel {

enum Type { SLIDER, CHECK, MENU, BUTTON, POINT, GROUP, GROUP_END, HIDDEN, PROBE, ART };       // ART is only a drawing

struct Control {
    std::string id;
    int number;                         // saved in projects: never change or reuse one
    Type type;
    std::string label;                  // the host allows 31 characters, more on a button
    double def = 0, lo = 0, hi = 0;     // menus count from 0
    std::vector<std::string> options;
    bool closed = false;                // groups
    bool reacts = false;                // changing it can alter or hide other controls
    bool animates = true;
};

// In panel order. Position in this list is how everything below names a control.
const std::vector<Control>& controls();
int indexOf(const std::string& id);     // -1 when there is none

struct Value { double x = 0, y = 0; };  // points: 0..1 from the bottom left
using Values = std::vector<Value>;      // one per control
Values defaults();

// The user changed control `index`. Updates whatever depends on it and returns
// the controls that got a new value.
std::vector<int> changed(Values& v, int index);
std::vector<bool> visible(const Values& v);

struct Look {
    const Lens* lens;
    Settings settings;
    float smoothing = 0;                // how much earlier frames steady the depth map
    bool depth = false;                 // the built-in depth map is needed
};
Look look(const Values& v);
std::vector<Placed> order(const Values& v);     // the filters in use, front one first

// Where lenses.txt and filters.txt are. Call before anything else.
void setFolder(const std::string& path);

}  // namespace panel
