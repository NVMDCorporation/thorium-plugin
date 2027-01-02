#pragma once
// The window: a photo on the left, the controls on the right. Knows nothing about the
// system it runs on; main_*.cpp and main_mac.mm open the real window and pass things on.
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "color.h"

namespace photo {

struct System {
    std::filesystem::path memory;                                   // folder for looks and finished photos
    std::filesystem::path resources;                                // folder with the depth map file
    std::function<void()> wake;                                     // from another thread: draw again soon
    std::function<std::vector<std::filesystem::path>()> open;       // asks which photos to open
    std::function<std::filesystem::path(const std::filesystem::path&)> saveAs;     // asks where to save a copy; empty when cancelled
    std::string how, hint;                                          // how photos get here, on the page without any
};

class App {
public:
    explicit App(System s);
    ~App();
    static void style(float scale);                                 // fonts and colors, once per ImGui context

    void open(const std::vector<std::filesystem::path>& files);
    void screen(const Bytes& icc);                                  // the profile of the display the window is on
    void frame();                                                   // between ImGui's NewFrame and Render
    void askToClose();                                              // the close button of the window
    bool done() const;                                              // the window may go
    bool moving() const;                                            // needs more frames without any input
    std::string title() const;

private:
    struct Inside;
    std::unique_ptr<Inside> in_;
};

}  // namespace photo
