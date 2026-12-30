#pragma once
// Lenses are picked in small steps: type, manufacturer, lens, focal length, aperture.
// Hosts cannot be relied on to change a menu's entries later, so every
// manufacturer has a lens menu of its own, every distinct list of focal lengths
// too, and only the right ones are shown. The marks on the aperture ring work
// the same way.
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "lensdb.h"

class LensMenus {
public:
    struct Set {
        const LensDb::Family* family;
        std::string focalMenu;                  // empty when there is nothing to choose
    };
    struct Maker {
        std::string name, menu;                 // no menu when it has only one lens
        std::vector<Set> sets;
    };
    struct Type { std::string menu; std::vector<Maker> makers; };
    struct Menu { std::string id, label; std::vector<std::string> options; int start; };
    struct Place { int type = 0, maker = 0, set = 0, focal = 0; };
    using Get = std::function<int(const std::string&)>;
    using Put = std::function<void(const std::string&, int)>;

    LensMenus(const LensDb& db, const std::string& firstLens);
    const std::vector<Menu>& menus() const { return menus_; }           // in panel order, the types first
    bool isFocal(const std::string& id) const { return id.rfind("mm_", 0) == 0; }
    bool isMenu(const std::string& id) const;
    // Aperture menus, one for every distinct ring of marks.
    bool isIris(const std::string& id) const { return id.rfind("iris_", 0) == 0; }
    static std::string irisMenu(const Lens& l);              // empty for a lens without an iris
    float closed(int lens, const Get& get) const;            // stops from wide open
    // After a change of lens: the mark on the new ring closest to the one in use.
    void keepIris(int from, int to, const Get& get, const Put& put) const;
    // The menus that belong on screen for a place.
    bool shown(const std::string& id, const Place& p, int lens) const;

    Place read(const Get& get) const;
    void write(const Place& p, const Put& put) const;
    const Set& set(const Place& p) const { return types_[size_t(p.type)].makers[size_t(p.maker)].sets[size_t(p.set)]; }
    int lens(const Place& p) const { return set(p).family->members[size_t(p.focal)]; }      // position in the library
    bool find(int lens, Place& p) const;
    // The lens before or after, carrying on into the next manufacturer and type.
    Place step(Place p, int by) const;
    Place withFocal(Place p, float mm) const;    // as close to this focal length as the lens allows
    size_t count() const;                        // lenses, not counting focal lengths
    // Changes whenever a lens comes, goes or moves. A project saved with another
    // edition has positions that mean nothing now, so only its lens id counts.
    unsigned edition() const { return edition_; }

private:
    const LensDb& db_;
    std::vector<Type> types_;
    std::vector<Menu> menus_;
    unsigned edition_ = 0;
};
