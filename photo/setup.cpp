#include "setup.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdlib>
#include <fstream>
#include <sstream>

#include "picture.h"
#include "product.h"

namespace photo {

namespace fs = std::filesystem;

static fs::path entry(const fs::path& adobe) { return adobe / "Lightroom" / "External Editor Presets" / PRODUCT_NAME ".lrtemplate"; }

// Lightroom keeps every external editor as a small file, which it writes itself when one
// is added under Preferences, External Editing. This is the same file. It reads them when it starts.
bool addToLightroom(const fs::path& adobe, const fs::path& program) {
    const fs::path lightroom = adobe / "Lightroom";
    std::error_code e;
    if (!fs::is_directory(lightroom, e)) return false;
    std::string path = program.generic_u8string();
#ifdef __APPLE__
    path = "/" + path;                                  // Lightroom writes the root of the disk this way
#endif
    std::string quoted;
    for (char c : path) { if (c == '"' || c == '\\') quoted += '\\'; quoted += c; }
    const std::string text =
        "s = {\n"
        "\tid = \"6E0D1C52-8A44-4E3B-9B57-2F6C1D7A90E4\",\n"
        "\tinternalName = \"" PRODUCT_NAME "\",\n"
        "\ttitle = \"" PRODUCT_NAME "\",\n"
        "\ttype = \"ExternalEditor\",\n"
        "\tvalue = {\n"
        "\t\texternalEditingFormat = \"TIFF_None_16_ProPhotoRGB\",\n"
        "\t\texternalEditingFormat_dpi = 300,\n"
        "\t\texternalEditorFullPath = \"" + quoted + "\",\n"
        "\t},\n"
        "\tversion = 0,\n"
        "}\n";
    const fs::path file = entry(adobe);
    std::ifstream old(file, std::ios::binary);
    if (old) {
        std::ostringstream s;
        s << old.rdbuf();
        if (s.str().find("\"" + quoted + "\"") != std::string::npos) return true;      // the user may have chosen another format
    }
    old.close();
    fs::create_directories(file.parent_path(), e);
    try { replaceFile(file, Bytes(text.begin(), text.end())); } catch (const std::exception&) { return false; }
    return true;
}

void removeFromLightroom(const fs::path& adobe) {
    std::error_code e;
    fs::remove(entry(adobe), e);
}

void keepUseToOurselves() {
#ifdef _WIN32
    SetEnvironmentVariableA("ORT_DISABLE_TELEMETRY", "1");
#else
    setenv("ORT_DISABLE_TELEMETRY", "1", 1);
#endif
}

}  // namespace photo
