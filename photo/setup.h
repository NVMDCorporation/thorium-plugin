#pragma once
#include <filesystem>
#include <string>
namespace photo {
// Each photo program has its own version of this app. Only the one for Lightroom Classic
// touches Lightroom. These are what the window says when no photo is open.
struct Words { std::string how, hint; };
#ifdef FOR_LIGHTROOM
static constexpr bool kForLightroom = true;
#else
static constexpr bool kForLightroom = false;
#endif
static inline Words words(bool inMenu) {
    if (kForLightroom) return {"In Lightroom Classic: right-click a photo, Edit In, Thorium.", inMenu ? "" : "Start Lightroom Classic once, then this window, if Thorium isn't in the menu yet."};
    return {"In Capture One: right-click a photo, Edit With, Thorium.", ""};
}
// Puts Thorium into Lightroom Classic's Edit In menu, if Lightroom is there and it is
// not in it yet. `program` is what Lightroom should start. Gives true when it is in place.
bool addToLightroom(const std::filesystem::path& adobe, const std::filesystem::path& program);
// Takes it out again.
void removeFromLightroom(const std::filesystem::path& adobe);
// Newer versions of the library behind the depth map report their use to its maker unless
// told not to before they load. Ours is one that cannot, and this keeps it so. Call it first.
void keepUseToOurselves();
}
