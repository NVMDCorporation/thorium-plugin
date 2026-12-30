#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

struct Rgb { float r, g, b; };

// What tracing light through the published design of a lens says that the plain
// numbers in Lens cannot. From data/optics.txt.
struct Optics {
    std::vector<Rgb> disc[2];        // light across a blurred disc, in rings of equal area: behind, in front
    // lamp / ghost position, radius / picture width, and the radius if only the iris limited it
    struct Ghost { float place, radius; Rgb light, corner; float iris; };     // corner: light from a lamp there
    std::vector<Ghost> ghosts;
};

// What one flare looked like on the real lens, measured in a photo of it. A lamp at
// another place moves all of it along, as the reflections in the lens do.
struct Flares {
    struct Line { float angle, thick, level; Rgb light; };                      // through the lamp, thick in pixels at 1920 wide
    struct Spot { float across, upright, rx, ry, level, hollow; Rgb light; };   // lamp / spot position, and radii as seen from the lamp's side / picture width
    std::vector<Line> lines;
    std::vector<Spot> spots;
};

struct Lens {
    std::string id, name, group;     // name is the full name, family and focal length
    std::string maker, set, focal;   // the menus; focal is empty when there is only one
    std::string family;              // maker and set together
    std::string words;               // for the menu, see describeLens
    std::shared_ptr<const Optics> optics;       // null when no design is known
    std::shared_ptr<const Flares> flares;       // null when there is no photo of its flares
    std::vector<Lens> closed;        // the same lens with the iris closed 1, 2, 3 and 4 stops
    std::string stops;               // as written in lenses.txt
    std::vector<float> marks;        // the numbers on the aperture ring, widest first; empty without an iris
    bool tstops = false;
    float opening = 1;               // width of the iris, 1 = wide open
    float mm = 0;                    // 0 when unknown
    bool drawn = false;              // the light across the discs was measured, so rim wins over the traced design
    bool waiting = false;            // no good data yet: not in the menus, but saved projects still find it
    int blades = 8, shape = 0;       // shape: 0 polygon, 1 star, 2 bean
    float round = 0.5f, squeeze = 1, size = 1, rim = 0, rimc = 0, arc = 0, bubble = 0, onion = 0, swirl = 0, turn = 0, lean = 0, grow = 0, loca = 0;
    float cat = 0, catr = 1, cut = 0, cutr = 1, flat = 0;       // what the barrel clips off the discs
    float disc[8] = {};              // measured light in eight rings of equal area, middle first, 1 = the average; 0 when unknown
    float fall[4] = {};              // measured share of vig left when closed 1, 2, 3 and 4 stops; 0 when unknown
    float hole = 0;                  // width of the small mirror in front of a mirror lens, 1 = the iris
    float field = 0, soft = 0, coma = 0, astig = 0, glow = 0, gsize = 0.4f, veil = 0;
    float ca = 0, k1 = 0, k2 = 0, bow = 0, vig = 0, vigp = 1.2f, contrast = 0, breathe = 0;
    float streak = 0, slen = 0.5f, ggain = 0, rainbow = 0, halo = 0, hrad = 0.15f;
    int ghosts = 0;
    float yellow = 0, green = 0, coats = 0;                     // colour of the glass and of its coatings
    Rgb edge{1, 1, 1}, vcol{1, 1, 1}, scol{1, 1, 1}, gcol{1, 1, 1}, hcol{1, 1, 1};
};

// The colour of white after the lens, in the centre or in the corner of the picture.
Rgb glassColour(const Lens& l, bool corner);

// The lens with its iris closed by some stops.
Lens closeIris(const Lens& l, float stops);

// A few plain words for the menu, such as "swirly, warm".
std::string describeLens(const Lens& l);

struct Filter {
    std::string id, name, group, kind;
    float amount = 0, size = 0.4f, spread = 1.3f, wash = 0, contrast = 0, desat = 0, gain = 0, length = 0.5f;
    int lines = 0;
    Rgb color{1, 1, 1}, scol{1, 1, 1}, tint{1, 1, 1}, grad{1, 1, 1};
};

class LensDb {
public:
    // Reads the text format documented in data/lenses.txt. Bad lines are
    // reported in `errors` and skipped, so one typo cannot take the plugin down.
    // Lenses with a known design get their traits from `optics`, the format of
    // data/optics.txt; null means the ones built in.
    bool parse(const std::string& text, std::vector<std::string>* errors = nullptr, const char* optics = nullptr);
    const std::vector<Lens>& lenses() const { return lenses_; }
    int indexOf(const std::string& id) const;

    // One menu entry, without the lenses that wait for data: a lens in one or more focal lengths, shortest first.
    struct Family {
        std::string name, group, maker, set;
        std::vector<int> members;            // positions in lenses()
    };
    const std::vector<Family>& families() const { return families_; }
    // The member closest to a focal length; the middle one when mm is 0.
    int nearest(const Family& f, float mm) const;

private:
    std::vector<Lens> lenses_;
    std::vector<Family> families_;
};

// data/filters.txt, same rules.
class FilterDb {
public:
    bool parse(const std::string& text, std::vector<std::string>* errors = nullptr);
    const std::vector<Filter>& filters() const { return filters_; }
    int indexOf(const std::string& id) const;

private:
    std::vector<Filter> filters_;
};
