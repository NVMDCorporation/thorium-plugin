#pragma once
#include <filesystem>
namespace photo {
// Puts Thorium into Lightroom Classic's Edit In menu, if Lightroom is there and it is
// not in it yet. `program` is what Lightroom should start. Gives true when it is in place.
bool addToLightroom(const std::filesystem::path& adobe, const std::filesystem::path& program);
// Takes it out again.
void removeFromLightroom(const std::filesystem::path& adobe);
// Newer versions of the library behind the depth map report their use to its maker unless
// told not to before they load. Ours is one that cannot, and this keeps it so. Call it first.
void keepUseToOurselves();
}
