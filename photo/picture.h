#pragma once
// Photo files: TIFF, JPEG and PNG, read and written back with everything else that
// is in them left as it was: dates, camera, place, keywords and the color profile.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace photo {

using Bytes = std::vector<uint8_t>;

// Said to the user as it is.
struct Problem : std::runtime_error { using std::runtime_error::runtime_error; };

enum class Kind { Tiff, Jpeg, Png };
enum class Sample { U8, U16, F16, F32 };
inline int bytesOf(Sample s) { return s == Sample::U8 ? 1 : s == Sample::F32 ? 4 : 2; }

struct Extras;                          // what else was in the file, see picture.cpp

struct Picture {
    int w = 0, h = 0;                   // the right way up
    int channels = 3;                   // in the file, transparency included
    int colors = 3;                     // 1 in black and white files
    Sample sample = Sample::U8;
    Bytes data;                         // rows from the top, channels side by side, in this machine's byte order
    Bytes icc;                          // empty when the file says nothing
    Kind kind = Kind::Tiff;
    bool layered = false;               // the file holds layers or pages that saving can't keep
    int turned = 1;                     // how it lies in the file, as in the orientation tag
    std::shared_ptr<const Extras> extras;

    size_t rowBytes() const { return size_t(w) * size_t(channels) * size_t(bytesOf(sample)); }
    uint8_t* row(int y) { return data.data() + size_t(y) * rowBytes(); }
    const uint8_t* row(int y) const { return data.data() + size_t(y) * rowBytes(); }
};

Picture readPicture(const std::filesystem::path& file);
// Writes beside the file first and then swaps, so a full disk cannot ruin a photo.
void writePicture(const std::filesystem::path& file, const Picture& p, bool pack = false);

// Puts a layered file beside itself, as "... Layers", before its place is taken.
void keepLayers(const std::filesystem::path& file);

Bytes readFile(const std::filesystem::path& file);
void replaceFile(const std::filesystem::path& file, const Bytes& content);

// The same pixels give the same name, whatever else changed in the file.
std::string nameOf(const Picture& p);

int threads();
// Calls f(first, last) for parts of 0 to n on every processor core.
template <class F> void inParts(int n, F f);

}  // namespace photo

#include <atomic>
#include <exception>
#include <mutex>
#include <thread>
template <class F> void photo::inParts(int n, F f) {
    const int step = std::max(1, n / (threads() * 4));
    std::atomic<int> next{0};
    std::exception_ptr wrong;
    std::mutex m;
    auto work = [&] {
        try {
            for (int a; (a = next.fetch_add(step)) < n;) f(a, std::min(a + step, n));
        } catch (...) {
            std::lock_guard<std::mutex> g(m);
            wrong = std::current_exception();
        }
    };
    std::vector<std::thread> pool;
    for (int i = 1; i < threads(); i++) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    if (wrong) std::rethrow_exception(wrong);
}
