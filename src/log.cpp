#include "log.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <set>

#include "product.h"

namespace {

std::string logFile() {
#ifdef _WIN32
    const char* base = std::getenv("LOCALAPPDATA");
    const char* folder = "\\";
#elif defined(__APPLE__)
    const char* base = std::getenv("HOME");
    const char* folder = "/Library/Logs/";
#else
    const char* base = std::getenv("HOME");
    const char* folder = "/.cache/";
#endif
    return base ? std::string(base) + folder + PRODUCT_NAME + ".log" : "";
}

}  // namespace

void logLine(const std::string& line) {
    static std::mutex m;
    static auto& seen = *new std::set<std::string>;
    std::lock_guard<std::mutex> g(m);
    if (seen.size() > 200 || !seen.insert(line).second) return;
    static const std::string path = logFile();
    if (path.empty()) return;
    bool fresh = false;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        fresh = std::ftell(f) > 200000;
        std::fclose(f);
    }
    std::FILE* f = std::fopen(path.c_str(), fresh ? "w" : "a");
    if (!f) return;
    char when[32] = "";
    const std::time_t now = std::time(nullptr);
    if (const std::tm* t = std::localtime(&now)) std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", t);
    std::fprintf(f, "%s  %s\n", when, line.c_str());
    std::fclose(f);
}

void logFrame(const char* device, int w, int h) {
    logLine("Rendered " + std::to_string(w) + "x" + std::to_string(h) + " on " + device);
}
