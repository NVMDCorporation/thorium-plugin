#pragma once
// What Thorium remembers: saved looks, and for finished photos their settings
// together with the untouched picture, so that they can be opened again and changed.
#include <filesystem>
#include <string>
#include <vector>

#include "controls.h"
#include "picture.h"

namespace photo {

// Settings as text, one control to a line. Lines nobody knows are skipped, so
// looks survive new versions in both directions.
std::string write(const panel::Values& v);
panel::Values read(const std::string& text);
// A look for another photo: all of it except where the focus is and what is being looked at.
panel::Values onto(const panel::Values& photo, const panel::Values& look);

class Memory {
public:
    explicit Memory(std::filesystem::path folder, uint64_t most = 5000000000ull) : folder_(std::move(folder)), most_(most) {}

    std::vector<std::string> looks() const;             // names, sorted
    bool save(const std::string& name, const panel::Values& v);
    bool load(const std::string& name, panel::Values& v) const;
    void remove(const std::string& name);

    // `made` is the finished picture as it is in its file now, `before` what it was made from.
    void keep(const Picture& made, const Picture& before, const panel::Values& v);
    // For a picture that Thorium made: puts the untouched one in its place and gives its settings.
    bool recall(Picture& p, panel::Values& v) const;

private:
    void tidy() const;                                  // the oldest go when there is too much
    std::filesystem::path file(const std::string& look) const;
    std::filesystem::path folder_;
    uint64_t most_;
};

}  // namespace photo
