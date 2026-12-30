#pragma once
// A small drawing of the filters in front of the lens, in order, like a matte
// box seen from the side. Every host draws it with its own tools.
#include <string>
#include <vector>

#include "lensdb.h"

struct Shape {
    enum Kind { FILL, LINE, TEXT } kind;
    std::vector<float> x, y;            // a convex outline, a line, or the middle of a text's baseline
    float rgba[4];
    float width = 1;                    // of a line
    std::string text;
};
struct Drawing {
    float w = 0, h = 0;                 // y goes down
    std::vector<Shape> shapes;
};

struct Placed { int number; const Filter* filter; };        // front one first

// Fits `wide`; text is about `letter` wide per letter and `line` high. Names that
// would run into each other are left out, the numbers always stay.
Drawing drawFilters(const std::vector<Placed>& filters, float wide, float letter, float line);
// "Front > Sunset Grad > Star, 4 Points > Lens"
std::string filterOrder(const std::vector<Placed>& filters);
