#include "picture.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <thread>

#include <zlib.h>

#include "stb_image.h"
#include "stb_image_write.h"

namespace photo {

struct Tag { uint16_t id = 0, type = 0; uint32_t count = 0; Bytes bytes; };       // in this machine's byte order
struct Folder { std::vector<Tag> tags; std::map<uint16_t, Folder> inside; };
struct Extras {
    Folder tiff;
    std::vector<Bytes> parts;           // JPEG segments, or PNG chunks with their names
    int packed = 1;                     // TIFF compression
};

int threads() { static const int n = int(std::max(1u, std::thread::hardware_concurrency())); return n; }

namespace {

const char* const kDamaged = "This file is damaged and can't be opened.";
constexpr uint64_t kMostPixels = 400000000;

size_t typeSize(int type) {
    static const int sizes[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4};
    return type > 0 && type < 14 ? size_t(sizes[type]) : 0;
}
size_t swapUnit(int type) { return type == 5 || type == 10 ? 4 : typeSize(type); }
void swapAll(uint8_t* p, size_t bytes, size_t unit) {
    if (unit < 2) return;
    for (size_t i = 0; i + unit <= bytes; i += unit) std::reverse(p + i, p + i + unit);
}

struct TiffReader {
    const Bytes& f;
    bool big = false;                   // the file's byte order is not this machine's

    uint16_t u16(size_t at) const {
        if (at + 2 > f.size()) throw Problem(kDamaged);
        return uint16_t(big ? f[at] << 8 | f[at + 1] : f[at + 1] << 8 | f[at]);
    }
    uint32_t u32(size_t at) const { const uint32_t a = u16(at), b = u16(at + 2); return big ? a << 16 | b : b << 16 | a; }

    Folder folder(size_t at, int depth) const {
        Folder d;
        const int n = u16(at);
        for (int i = 0; i < n; i++) {
            const size_t e = at + 2 + 12 * size_t(i);
            Tag t;
            t.id = u16(e); t.type = u16(e + 2); t.count = u32(e + 4);
            const size_t bytes = typeSize(t.type) * size_t(t.count);
            if (!bytes) continue;
            const size_t where = bytes <= 4 ? e + 8 : u32(e + 8);
            if (bytes > f.size() || where > f.size() - bytes) {
                if (depth) continue;                        // a broken note must not cost the photo
                throw Problem(kDamaged);
            }
            t.bytes.assign(f.begin() + ptrdiff_t(where), f.begin() + ptrdiff_t(where + bytes));
            if (big && t.id != 33723) swapAll(t.bytes.data(), bytes, swapUnit(t.type));     // that one is bytes, whatever it says
            if ((t.id == 34665 || t.id == 34853 || t.id == 40965) && depth < 3 && t.bytes.size() == 4) {
                uint32_t to;
                std::memcpy(&to, t.bytes.data(), 4);
                try { d.inside[t.id] = folder(to, depth + 1); } catch (const Problem&) {}
                continue;
            }
            d.tags.push_back(std::move(t));
        }
        return d;
    }
};

const Tag* find(const Folder& d, int id) {
    for (auto& t : d.tags) if (t.id == id) return &t;
    return nullptr;
}
uint32_t valueAt(const Tag& t, size_t i) {
    if (i >= t.count) throw Problem(kDamaged);
    if (t.type == 1) return t.bytes[i];
    if (t.type == 3) { uint16_t v; std::memcpy(&v, &t.bytes[2 * i], 2); return v; }
    if (t.type == 4 || t.type == 13) { uint32_t v; std::memcpy(&v, &t.bytes[4 * i], 4); return v; }
    throw Problem(kDamaged);
}
uint32_t value(const Folder& d, int id, uint32_t otherwise) {
    const Tag* t = find(d, id);
    return t ? valueAt(*t, 0) : otherwise;
}

void unLzw(const uint8_t* in, size_t n, uint8_t* out, size_t want) {
    struct Entry { int before; uint8_t last, first; int length; };
    std::vector<Entry> table(4097);
    for (int i = 0; i < 256; i++) table[size_t(i)] = {-1, uint8_t(i), uint8_t(i), 1};
    int next = 258, width = 9, old = -1;
    uint64_t bits = 0;
    int have = 0;
    size_t at = 0, done = 0;
    while (done < want) {
        while (have < width) {
            if (at >= n) return;                            // short: the rest stays black
            bits = bits << 8 | in[at++];
            have += 8;
        }
        const int code = int(bits >> (have - width)) & ((1 << width) - 1);
        have -= width;
        if (code == 257) return;
        if (code == 256) { next = 258; width = 9; old = -1; continue; }
        if (old < 0) {
            if (code > 255) throw Problem(kDamaged);
            out[done++] = uint8_t(code);
            old = code;
            continue;
        }
        if (code > next || next > 4096) throw Problem(kDamaged);
        const uint8_t first = table[size_t(code < next ? code : old)].first;
        table[size_t(next)] = {old, first, table[size_t(old)].first, table[size_t(old)].length + 1};
        const int length = table[size_t(code)].length;
        for (int c = code, i = length - 1; c >= 0 && i >= 0; c = table[size_t(c)].before, i--)
            if (done + size_t(i) < want) out[done + size_t(i)] = table[size_t(c)].last;
        done += size_t(length);
        old = code;
        if (next < 4096) next++;
        if (next >= 511 && width == 9) width = 10;
        else if (next >= 1023 && width == 10) width = 11;
        else if (next >= 2047 && width == 11) width = 12;
    }
}
void unPackBits(const uint8_t* in, size_t n, uint8_t* out, size_t want) {
    size_t at = 0, done = 0;
    while (at < n && done < want) {
        const int c = int8_t(in[at++]);
        if (c >= 0) for (int i = 0; i <= c && at < n && done < want; i++) out[done++] = in[at++];
        else if (c != -128 && at < n) { for (int i = 0; i <= -c && done < want; i++) out[done++] = in[at]; at++; }
    }
}
void unZip(const uint8_t* in, size_t n, uint8_t* out, size_t want) {
    z_stream z{};
    if (inflateInit(&z) != Z_OK) throw std::bad_alloc();
    z.next_in = const_cast<uint8_t*>(in); z.avail_in = uInt(n);
    z.next_out = out; z.avail_out = uInt(want);
    const int e = inflate(&z, Z_FINISH);
    inflateEnd(&z);
    if (e != Z_STREAM_END && z.avail_out) throw Problem(kDamaged);
}

// Undoes the differences between neighbors that make files smaller.
template <class T> void addUp(uint8_t* row, int n, int step) {
    T* p = reinterpret_cast<T*>(row);
    for (int i = step; i < n; i++) p[i] = T(p[i] + p[i - step]);
}

template <class F> void eachPixel(Picture& p, int w, int h, F from) {     // from(x, y) gives where it is in the old picture
    const size_t size = size_t(p.channels) * size_t(bytesOf(p.sample));
    Bytes out(size_t(w) * size_t(h) * size);
    inParts(h, [&](int a, int b) {
        for (int y = a; y < b; y++)
            for (int x = 0; x < w; x++) {
                int sx = x, sy = y;
                from(sx, sy);
                std::memcpy(&out[(size_t(y) * size_t(w) + size_t(x)) * size], &p.data[(size_t(sy) * size_t(p.w) + size_t(sx)) * size], size);
            }
    });
    p.data.swap(out);
    p.w = w; p.h = h;
}
void upright(Picture& p) {
    const int W = p.w - 1, H = p.h - 1;
    switch (p.turned) {
    case 2: eachPixel(p, p.w, p.h, [=](int& x, int&) { x = W - x; }); break;
    case 3: eachPixel(p, p.w, p.h, [=](int& x, int& y) { x = W - x; y = H - y; }); break;
    case 4: eachPixel(p, p.w, p.h, [=](int&, int& y) { y = H - y; }); break;
    case 5: eachPixel(p, p.h, p.w, [=](int& x, int& y) { std::swap(x, y); }); break;
    case 6: eachPixel(p, p.h, p.w, [=](int& x, int& y) { const int t = x; x = y; y = H - t; }); break;
    case 7: eachPixel(p, p.h, p.w, [=](int& x, int& y) { const int t = x; x = W - y; y = H - t; }); break;
    case 8: eachPixel(p, p.h, p.w, [=](int& x, int& y) { const int t = x; x = W - y; y = t; }); break;
    default: p.turned = 1;
    }
}
Picture asInFile(const Picture& p) {
    Picture q = p;
    static const int back[] = {1, 1, 2, 3, 4, 5, 8, 7, 6};
    q.turned = back[p.turned];
    upright(q);
    q.turned = p.turned;
    return q;
}

Picture readTiff(const Bytes& f) {
    TiffReader r{f};
    r.big = f[0] == 'M';
    if (r.u16(2) == 43) throw Problem("This TIFF is over 4 GB, which is too large. Export it smaller.");
    if (r.u16(2) != 42) throw Problem(kDamaged);
    auto extras = std::make_shared<Extras>();
    extras->tiff = r.folder(r.u32(4), 0);
    const Folder& d = extras->tiff;
    Picture p;
    p.kind = Kind::Tiff;
    if (const Tag* t = find(d, 37724))
        for (const char* name : {"8BIMLayr", "8BIMLr16", "8BIMLr32", "MIB8ryaL", "MIB861rL", "MIB823rL"})
            p.layered = p.layered || std::search(t->bytes.begin(), t->bytes.end(), name, name + 8) != t->bytes.end();
    try {
        const uint32_t second = r.u32(r.u32(4) + 2 + 12 * size_t(r.u16(r.u32(4))));
        if (second) p.layered = p.layered || !(value(r.folder(second, 1), 254, 0) & 1);     // small previews don't count
    } catch (const Problem&) {}
    const uint32_t w = value(d, 256, 0), h = value(d, 257, 0);
    if (!w || !h || uint64_t(w) * h > kMostPixels || w > 65535 || h > 65535) throw Problem(kDamaged);
    p.w = int(w); p.h = int(h);
    const uint32_t bits = value(d, 258, 1), look = value(d, 262, 2), format = value(d, 339, 1);
    p.channels = int(value(d, 277, 1));
    if (look != 2 && look > 1) throw Problem(look == 5 ? "This file is in CMYK. Export it as an RGB TIFF." : "This kind of TIFF isn't supported. Export it as an RGB TIFF.");
    p.colors = look == 2 ? 3 : 1;
    if (p.channels < p.colors || p.channels > 8) throw Problem(kDamaged);
    if (format == 1 && bits == 8) p.sample = Sample::U8;
    else if (format == 1 && bits == 16) p.sample = Sample::U16;
    else if (format == 3 && bits == 16) p.sample = Sample::F16;
    else if (format == 3 && bits == 32) p.sample = Sample::F32;
    else if (bits == 8 || bits == 16 || bits == 32) throw Problem("This kind of TIFF isn't supported. Export it as an RGB TIFF with 8 or 16 bits.");
    else throw Problem("This TIFF has " + std::to_string(bits) + " bits per color. Export it with 8 or 16.");
    if (const Tag* t = find(d, 258)) for (uint32_t i = 0; i < t->count; i++) if (valueAt(*t, i) != bits) throw Problem(kDamaged);
    extras->packed = int(value(d, 259, 1));
    const uint32_t packing = value(d, 259, 1), predictor = value(d, 317, 1);
    if (packing != 1 && packing != 5 && packing != 8 && packing != 32946 && packing != 32773)
        throw Problem("This TIFF is compressed in a way that isn't supported. Export it with no compression or ZIP.");
    if (value(d, 266, 1) != 1 || predictor > 3) throw Problem(kDamaged);
    const bool apart = value(d, 284, 1) == 2, tiled = find(d, 322) != nullptr;
    const uint32_t tw = tiled ? value(d, 322, 0) : w, th = tiled ? value(d, 323, 0) : std::min(value(d, 278, h), h);
    if (!tw || !th || tw > 65535 || th > 65535) throw Problem(kDamaged);
    const Tag *at = find(d, tiled ? 324 : 273), *len = find(d, tiled ? 325 : 279);
    if (!at) throw Problem(kDamaged);
    const uint32_t across = (w + tw - 1) / tw, down = (h + th - 1) / th, planes = apart ? uint32_t(p.channels) : 1;
    if (uint64_t(across) * down * planes > at->count) throw Problem(kDamaged);
    const size_t unit = size_t(bytesOf(p.sample)), per = apart ? 1 : size_t(p.channels), line = size_t(tw) * per * unit;
    p.data.assign(size_t(w) * h * size_t(p.channels) * unit, 0);
    inParts(int(across * down * planes), [&](int a, int b) {
        Bytes block;
        for (int i = a; i < b; i++) {
            const uint32_t plane = uint32_t(i) / (across * down), k = uint32_t(i) % (across * down), bx = k % across, by = k / across;
            const uint32_t rows = tiled ? th : std::min(th, h - by * th);
            const size_t want = line * rows, from = valueAt(*at, size_t(i));
            if (from >= f.size()) throw Problem(kDamaged);
            const size_t n = std::min(len ? size_t(valueAt(*len, size_t(i))) : want, f.size() - from);
            block.assign(want, 0);
            if (packing == 1) std::memcpy(block.data(), &f[from], std::min(n, want));
            else if (packing == 5) unLzw(&f[from], n, block.data(), want);
            else if (packing == 32773) unPackBits(&f[from], n, block.data(), want);
            else unZip(&f[from], n, block.data(), want);
            if (r.big && predictor != 3) swapAll(block.data(), want, unit);
            const uint32_t show = std::min(tw, w - bx * tw), last = std::min(rows, h - by * th);
            for (uint32_t y = 0; y < last; y++) {
                uint8_t* row = &block[y * line];
                const int count = int(size_t(tw) * per);
                if (predictor == 2) {
                    if (unit == 1) addUp<uint8_t>(row, count, int(per));
                    else if (unit == 2) addUp<uint16_t>(row, count, int(per));
                    else addUp<uint32_t>(row, count, int(per));
                } else if (predictor == 3) {                // floats, their bytes sorted by weight
                    for (size_t x = per; x < line; x++) row[x] = uint8_t(row[x] + row[x - per]);
                    const Bytes t(row, row + line);
                    for (size_t x = 0; x < size_t(count); x++)
                        for (size_t c = 0; c < unit; c++) row[x * unit + (unit - 1 - c)] = t[c * size_t(count) + x];
                }
                uint8_t* to = &p.data[((size_t(by) * th + y) * w + size_t(bx) * tw) * size_t(p.channels) * unit];
                if (!apart) std::memcpy(to, row, size_t(show) * per * unit);
                else for (uint32_t x = 0; x < show; x++) std::memcpy(to + (size_t(x) * size_t(p.channels) + plane) * unit, row + x * unit, unit);
            }
        }
    });
    if (look == 0) {                                        // 0 means white here
        if (p.sample != Sample::U8 && p.sample != Sample::U16) throw Problem("This kind of TIFF isn't supported. Export it as an RGB TIFF.");
        const size_t step = size_t(p.channels) * unit;
        for (size_t i = 0; i < p.data.size(); i += step) for (size_t c = 0; c < unit; c++) p.data[i + c] = uint8_t(~p.data[i + c]);
    }
    if (const Tag* t = find(d, 34675)) p.icc = t->bytes;
    p.turned = int(value(d, 274, 1));
    p.extras = extras;
    return p;
}

struct TiffWriter {
    std::ostream& f;
    uint64_t at = 0;
    void put(const void* p, size_t n) { f.write(static_cast<const char*>(p), std::streamsize(n)); at += n; }
    void even() { if (at & 1) put("", 1); }

    uint32_t folder(const Folder& d) {                      // gives its place
        std::vector<Tag> all = d.tags;
        for (auto& in : d.inside) {
            const uint32_t to = folder(in.second);
            Tag t;
            t.id = in.first; t.type = 4; t.count = 1; t.bytes.resize(4);
            std::memcpy(t.bytes.data(), &to, 4);
            all.push_back(t);
        }
        std::sort(all.begin(), all.end(), [](const Tag& a, const Tag& b) { return a.id < b.id; });
        std::vector<uint32_t> places;
        for (auto& t : all) {
            uint32_t v = 0;
            if (t.bytes.size() <= 4) std::memcpy(&v, t.bytes.data(), t.bytes.size());
            else { even(); v = uint32_t(at); put(t.bytes.data(), t.bytes.size()); }
            places.push_back(v);
        }
        even();
        const uint32_t start = uint32_t(at);
        const uint16_t n = uint16_t(all.size());
        put(&n, 2);
        for (size_t i = 0; i < all.size(); i++) { put(&all[i].id, 2); put(&all[i].type, 2); put(&all[i].count, 4); put(&places[i], 4); }
        const uint32_t none = 0;
        put(&none, 4);
        return start;
    }
};

Tag numbers(int id, int type, const std::vector<uint32_t>& v) {
    Tag t;
    t.id = uint16_t(id); t.type = uint16_t(type); t.count = uint32_t(v.size());
    for (uint32_t x : v) {
        const uint8_t* b = reinterpret_cast<const uint8_t*>(&x);
        t.bytes.insert(t.bytes.end(), b, b + typeSize(type));
    }
    return t;
}

void writeTiff(std::ostream& out, const Picture& p, bool pack) {
    static const std::set<int> ours = {254, 255, 256, 257, 258, 259, 262, 266, 273, 277, 278, 279, 284, 288, 289, 317, 320, 322, 323, 324, 325, 330, 338, 339,
                                       34675, 37724};       // the last one: Photoshop's layers, which would still be the old picture
    Folder d;
    if (p.extras) {
        d.inside = p.extras->tiff.inside;
        for (auto& t : p.extras->tiff.tags) if (!ours.count(t.id)) d.tags.push_back(t);
        pack = pack || p.extras->packed != 1;
    }
    TiffWriter f{out};
    const char head[8] = {'I', 'I', 42, 0, 0, 0, 0, 0};
    f.put(head, 8);
    const int strip = std::max(1, int((pack ? 1 << 20 : 8 << 20) / p.rowBytes())), count = (p.h + strip - 1) / strip;
    std::vector<uint32_t> places, sizes;
    if (uint64_t(p.rowBytes()) * uint64_t(p.h) > 4200000000ull) throw Problem("This photo is too large for a TIFF. Export it smaller, or with 16 bits.");
    for (int first = 0; first < count;) {
        const int some = pack ? std::min(count - first, 4 * threads()) : 1;
        std::vector<Bytes> packed(size_t(pack ? some : 0));
        if (pack) inParts(some, [&](int a, int b) {
            for (int i = a; i < b; i++) {
                const int y0 = (first + i) * strip, rows = std::min(strip, p.h - y0);
                Bytes raw(p.row(y0), p.row(y0) + p.rowBytes() * size_t(rows));
                const bool whole = p.sample == Sample::U8 || p.sample == Sample::U16;
                for (int y = 0; whole && y < rows; y++) {
                    uint8_t* row = &raw[size_t(y) * p.rowBytes()];
                    const int n = p.w * p.channels;
                    if (p.sample == Sample::U8) for (int x = n - 1; x >= p.channels; x--) row[x] = uint8_t(row[x] - row[x - p.channels]);
                    else { auto* q = reinterpret_cast<uint16_t*>(row); for (int x = n - 1; x >= p.channels; x--) q[x] = uint16_t(q[x] - q[x - p.channels]); }
                }
                uLongf size = compressBound(uLong(raw.size()));
                packed[size_t(i)].resize(size);
                if (compress2(packed[size_t(i)].data(), &size, raw.data(), uLong(raw.size()), 4) != Z_OK) throw std::bad_alloc();
                packed[size_t(i)].resize(size);
            }
        });
        for (int i = 0; i < some; i++) {
            const int y0 = (first + i) * strip, rows = std::min(strip, p.h - y0);
            f.even();
            places.push_back(uint32_t(f.at));
            if (pack) { sizes.push_back(uint32_t(packed[size_t(i)].size())); f.put(packed[size_t(i)].data(), packed[size_t(i)].size()); }
            else { sizes.push_back(uint32_t(p.rowBytes() * size_t(rows))); f.put(p.row(y0), p.rowBytes() * size_t(rows)); }
        }
        if (f.at > 4200000000ull) throw Problem("This photo is too large for a TIFF. Export it smaller, or with 16 bits.");
        first += some;
    }
    const uint32_t bits = uint32_t(8 * bytesOf(p.sample)), n = uint32_t(p.channels);
    const bool floats = p.sample == Sample::F16 || p.sample == Sample::F32;
    auto add = [&](int id, int type, std::vector<uint32_t> v) { d.tags.push_back(numbers(id, type, v)); };
    add(254, 4, {0});
    add(256, 4, {uint32_t(p.w)});
    add(257, 4, {uint32_t(p.h)});
    add(258, 3, std::vector<uint32_t>(n, bits));
    add(259, 3, {pack ? 8u : 1u});
    add(262, 3, {p.colors == 3 ? 2u : 1u});
    add(273, 4, places);
    add(277, 3, {n});
    add(278, 4, {uint32_t(strip)});
    add(279, 4, sizes);
    add(284, 3, {1});
    if (pack && !floats) add(317, 3, {2});
    add(339, 3, std::vector<uint32_t>(n, floats ? 3u : 1u));
    if (p.channels > p.colors) {
        const Tag* old = p.extras ? find(p.extras->tiff, 338) : nullptr;
        if (old && old->count == uint32_t(p.channels - p.colors)) d.tags.push_back(*old);
        else add(338, 3, std::vector<uint32_t>(size_t(p.channels - p.colors), p.kind == Kind::Tiff ? 0u : 2u));
    }
    if (p.turned != 1 && !(p.extras && find(p.extras->tiff, 274))) add(274, 3, {uint32_t(p.turned)});
    if (!p.icc.empty()) { Tag t; t.id = 34675; t.type = 7; t.count = uint32_t(p.icc.size()); t.bytes = p.icc; d.tags.push_back(t); }
    const uint32_t start = f.folder(d);
    out.seekp(4);
    out.write(reinterpret_cast<const char*>(&start), 4);
}

// ---------------------------------------------------------------- JPEG

Picture readJpeg(const Bytes& f) {
    auto extras = std::make_shared<Extras>();
    Picture p;
    p.kind = Kind::Jpeg;
    std::map<int, Bytes> icc;
    for (size_t at = 2; at + 4 <= f.size() && f[at] == 0xFF;) {
        const int m = f[at + 1];
        if (m == 0xFF) { at++; continue; }
        if (m == 0xDA || m == 0xD9) break;
        const size_t n = size_t(f[at + 2]) << 8 | f[at + 3];
        if (n < 2 || at + 2 + n > f.size()) throw Problem(kDamaged);
        const uint8_t* b = &f[at + 4];
        const size_t len = n - 2;
        auto starts = [&](const char* s, size_t k) { return len >= k && !std::memcmp(b, s, k); };
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC && len >= 6 && b[5] == 4) throw Problem("This file is in CMYK. Export it as an RGB TIFF.");
        if (m == 0xE2 && starts("ICC_PROFILE\0", 12) && len > 14) icc[b[12]] = Bytes(b + 14, b + len);
        else if (m == 0xE1 || m == 0xED || m == 0xFE) extras->parts.emplace_back(f.begin() + ptrdiff_t(at), f.begin() + ptrdiff_t(at + 2 + n));
        if (m == 0xE1 && starts("Exif\0\0", 6) && len > 14) try {
            const Bytes t(b + 6, b + len);
            TiffReader r{t};
            r.big = t[0] == 'M';
            p.turned = int(value(r.folder(r.u32(4), 1), 274, 1));
        } catch (const Problem&) {}
        at += 2 + n;
    }
    for (auto& part : icc) p.icc.insert(p.icc.end(), part.second.begin(), part.second.end());
    int n = 0;
    uint8_t* px = stbi_load_from_memory(f.data(), int(f.size()), &p.w, &p.h, &n, 0);
    if (!px) throw Problem(kDamaged);
    p.channels = p.colors = n == 1 ? 1 : 3;
    p.data.assign(px, px + size_t(p.w) * size_t(p.h) * size_t(n));
    stbi_image_free(px);
    if (n != 1 && n != 3) throw Problem("This kind of JPEG isn't supported. Export it as an RGB TIFF.");
    p.extras = extras;
    return p;
}

void collect(void* to, void* data, int n) {
    auto* b = static_cast<uint8_t*>(data);
    static_cast<Bytes*>(to)->insert(static_cast<Bytes*>(to)->end(), b, b + n);
}

Bytes writeJpeg(const Picture& p) {
    Bytes body, out;
    if (!stbi_write_jpg_to_func(collect, &body, p.w, p.h, p.channels, p.data.data(), 97)) throw Problem("The photo couldn't be written.");
    size_t after = 2;                                       // past the start mark and the JFIF part
    if (body[2] == 0xFF && body[3] == 0xE0) after = 4 + (size_t(body[4]) << 8 | body[5]);
    // the picture inside comes before nothing else, and Exif before JFIF is what cameras write
    out = {0xFF, 0xD8};
    if (p.extras) for (auto& part : p.extras->parts) out.insert(out.end(), part.begin(), part.end());
    // written with three channels, for which a profile for black and white is no use
    const bool gray = p.icc.size() > 20 && !std::memcmp(&p.icc[16], "GRAY", 4);
    const size_t each = 65519, count = gray ? 0 : (p.icc.size() + each - 1) / each;
    for (size_t i = 0; i < count; i++) {
        const size_t n = std::min(each, p.icc.size() - i * each), len = n + 16;
        const uint8_t head[] = {0xFF, 0xE2, uint8_t(len >> 8), uint8_t(len), 'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I', 'L', 'E', 0, uint8_t(i + 1), uint8_t(count)};
        out.insert(out.end(), head, head + sizeof head);
        out.insert(out.end(), p.icc.begin() + ptrdiff_t(i * each), p.icc.begin() + ptrdiff_t(i * each + n));
    }
    out.insert(out.end(), body.begin() + ptrdiff_t(after), body.end());
    return out;
}

// ---------------------------------------------------------------- PNG

uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
void putBe32(Bytes& b, uint32_t v) { for (int s = 24; s >= 0; s -= 8) b.push_back(uint8_t(v >> s)); }
void chunk(Bytes& out, const char* name, const uint8_t* data, size_t n) {
    putBe32(out, uint32_t(n));
    const size_t at = out.size();
    out.insert(out.end(), name, name + 4);
    out.insert(out.end(), data, data + n);
    putBe32(out, uint32_t(crc32(0, &out[at], uInt(n + 4))));
}

Picture readPng(const Bytes& f) {
    auto extras = std::make_shared<Extras>();
    Picture p;
    p.kind = Kind::Png;
    for (size_t at = 8; at + 12 <= f.size();) {
        const size_t n = be32(&f[at]);
        if (n > f.size() - at - 12) throw Problem(kDamaged);
        const std::string name(f.begin() + ptrdiff_t(at + 4), f.begin() + ptrdiff_t(at + 8));
        const uint8_t* b = &f[at + 8];
        static const std::set<std::string> keep = {"eXIf", "iTXt", "tEXt", "zTXt", "pHYs", "tIME", "sRGB", "gAMA", "cHRM"};
        if (keep.count(name)) extras->parts.emplace_back(f.begin() + ptrdiff_t(at + 4), f.begin() + ptrdiff_t(at + 8 + n));
        if (name == "iCCP") {
            const uint8_t* zero = static_cast<const uint8_t*>(std::memchr(b, 0, std::min<size_t>(n, 80)));
            if (zero && size_t(zero - b) + 2 < n) {
                const size_t skip = size_t(zero - b) + 2;
                for (uLongf size = 1 << 16; size <= (1u << 26); size *= 4) {
                    p.icc.resize(size);
                    uLongf got = size;
                    const int e = uncompress(p.icc.data(), &got, b + skip, uLong(n - skip));
                    p.icc.resize(e == Z_OK ? got : 0);
                    if (e != Z_BUF_ERROR) break;
                }
            }
        }
        if (name == "eXIf" && n > 8) try {
            const Bytes t(b, b + n);
            TiffReader r{t};
            r.big = t[0] == 'M';
            p.turned = int(value(r.folder(r.u32(4), 1), 274, 1));
        } catch (const Problem&) {}
        at += 12 + n;
    }
    int n = 0;
    const bool deep = stbi_is_16_bit_from_memory(f.data(), int(f.size()));
    void* px = deep ? static_cast<void*>(stbi_load_16_from_memory(f.data(), int(f.size()), &p.w, &p.h, &n, 0))
                    : static_cast<void*>(stbi_load_from_memory(f.data(), int(f.size()), &p.w, &p.h, &n, 0));
    if (!px) throw Problem(kDamaged);
    p.sample = deep ? Sample::U16 : Sample::U8;
    p.channels = n;
    p.colors = n < 3 ? 1 : 3;
    p.data.assign(static_cast<uint8_t*>(px), static_cast<uint8_t*>(px) + p.rowBytes() * size_t(p.h));
    stbi_image_free(px);
    p.extras = extras;
    return p;
}

Bytes writePng(const Picture& p) {
    Bytes out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'}, head;
    putBe32(head, uint32_t(p.w)); putBe32(head, uint32_t(p.h));
    const uint8_t type[] = {0, 0, 4, 2, 6};
    for (int v : {8 * bytesOf(p.sample), int(type[p.channels]), 0, 0, 0}) head.push_back(uint8_t(v));
    chunk(out, "IHDR", head.data(), head.size());
    if (!p.icc.empty()) {
        uLongf size = compressBound(uLong(p.icc.size()));
        Bytes b(9 + size);
        std::memcpy(b.data(), "Profile\0", 9);
        compress(&b[9], &size, p.icc.data(), uLong(p.icc.size()));
        chunk(out, "iCCP", b.data(), 9 + size);
    }
    if (p.extras) for (auto& part : p.extras->parts) {
        const std::string name(part.begin(), part.begin() + 4);
        if (name == "sRGB" && !p.icc.empty()) continue;     // only one of the two is allowed
        chunk(out, name.c_str(), part.data() + 4, part.size() - 4);
    }
    // each row as the difference to the one above, packed in parts that fit together
    const size_t line = p.rowBytes(), unit = size_t(bytesOf(p.sample));
    const int part = std::max(16, p.h / (4 * threads()) + 1), count = (p.h + part - 1) / part;
    std::vector<Bytes> packed(static_cast<size_t>(count));
    std::vector<uLong> sums(static_cast<size_t>(count));
    inParts(count, [&](int a, int b) {
        for (int i = a; i < b; i++) {
            const int y0 = i * part, y1 = std::min(p.h, y0 + part);
            Bytes raw, above(line), row(line);
            raw.reserve((line + 1) * size_t(y1 - y0));
            for (int y = y0 - 1; y < y1; y++) {
                if (y < 0) continue;
                std::memcpy(row.data(), p.row(y), line);
                swapAll(row.data(), line, unit);
                if (y >= y0) {
                    raw.push_back(2);
                    for (size_t x = 0; x < line; x++) raw.push_back(uint8_t(row[x] - above[x]));
                }
                above = row;
            }
            z_stream z{};
            if (deflateInit2(&z, 4, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) throw std::bad_alloc();
            Bytes& to = packed[size_t(i)];
            to.resize(deflateBound(&z, uLong(raw.size())) + 16);
            z.next_in = raw.data(); z.avail_in = uInt(raw.size());
            z.next_out = to.data(); z.avail_out = uInt(to.size());
            deflate(&z, i == count - 1 ? Z_FINISH : Z_SYNC_FLUSH);
            to.resize(to.size() - z.avail_out);
            deflateEnd(&z);
            sums[size_t(i)] = adler32(adler32(0, nullptr, 0), raw.data(), uInt(raw.size()));
        }
    });
    uLong sum = adler32(0, nullptr, 0);
    for (int i = 0; i < count; i++) sum = adler32_combine(sum, sums[size_t(i)], z_off_t((line + 1) * size_t(std::min(p.h, (i + 1) * part) - i * part)));
    packed[0].insert(packed[0].begin(), {0x78, 0x5E});
    putBe32(packed.back(), uint32_t(sum));
    for (auto& b : packed) chunk(out, "IDAT", b.data(), b.size());
    chunk(out, "IEND", nullptr, 0);
    return out;
}

// Runs `fill` on a new file next to `file` and then puts it in its place.
template <class F> void swapIn(const std::filesystem::path& given, F fill) {
    namespace fs = std::filesystem;
    std::error_code e;
    fs::path file = fs::exists(given, e) ? fs::canonical(given, e) : given;     // a link stays a link
    if (e) file = given;
    fs::path beside = file;
    beside += ".thorium-part";
    auto drop = [&] { std::error_code x; fs::remove(beside, x); };
    try {
        std::ofstream f(beside, std::ios::binary | std::ios::trunc);
        if (!f) throw Problem("The photo's folder can't be written to.");
        fill(f);
        f.close();
        if (!f) throw Problem("The photo couldn't be saved. The disk may be full.");
    } catch (...) { drop(); throw; }
    const auto how = fs::status(file, e);
    if (!e && fs::exists(how)) fs::permissions(beside, how.permissions(), e);
    // another app may be looking at it for a moment, a virus scanner for one
    for (int i = 0; i < 6; i++) {
        if (i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        fs::rename(beside, file, e);
        if (!e) return;
    }
    // it stays open there: write into it instead
    const auto size = fs::file_size(file, e);
    const auto time = fs::last_write_time(file, e);
    std::error_code c, x;
    fs::copy_file(beside, file, fs::copy_options::overwrite_existing, c);
    if (c && !e && (fs::file_size(file, x) != size || fs::last_write_time(file, x) != time)) {
        fs::path whole = file;                      // stopped half way: the finished photo must not be lost
        whole.replace_filename(file.stem());
        whole += " Thorium saved";
        whole += file.extension();
        fs::rename(beside, whole, x);
        throw Problem("The photo couldn't be replaced. The finished one is beside it, with \"Thorium saved\" in its name.");
    }
    drop();
    if (c) throw Problem("The photo couldn't be saved. It is locked, or open in another app.");
}

}  // namespace

Bytes readFile(const std::filesystem::path& file) {
    std::error_code e;
    std::ifstream f(file, std::ios::binary | std::ios::ate);
    if (!f || std::filesystem::is_directory(file, e)) throw Problem("This file can't be opened.");
    const auto n = f.tellg();
    Bytes b(size_t(n < 0 ? std::streamoff(0) : std::streamoff(n)));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(b.data()), std::streamsize(b.size()));
    if (!f) throw Problem("This file can't be read.");
    return b;
}
void replaceFile(const std::filesystem::path& file, const Bytes& content) {
    swapIn(file, [&](std::ostream& f) { f.write(reinterpret_cast<const char*>(content.data()), std::streamsize(content.size())); });
}

void keepLayers(const std::filesystem::path& file) {
    namespace fs = std::filesystem;
    std::error_code e;
    for (int i = 1; i < 1000; i++) {
        fs::path to = file;
        to.replace_filename(file.stem());
        to += i == 1 ? std::string(" Layers") : " Layers " + std::to_string(i);
        to += file.extension();
        if (fs::exists(to, e)) continue;
        if (fs::copy_file(file, to, e)) return;
        fs::remove(to, e);
        break;
    }
    throw Problem("The layers couldn't be put beside the photo, so it wasn't saved. The disk may be full.");
}

Picture readPicture(const std::filesystem::path& file) {
    const Bytes f = readFile(file);
    if (f.size() < 16) throw Problem(kDamaged);
    Picture p;
    if ((f[0] == 'I' && f[1] == 'I') || (f[0] == 'M' && f[1] == 'M')) p = readTiff(f);
    else if (f[0] == 0xFF && f[1] == 0xD8) p = readJpeg(f);
    else if (!std::memcmp(f.data(), "\x89PNG", 4)) p = readPng(f);
    else if (!std::memcmp(f.data(), "8BPS", 4)) throw Problem("Thorium can't open PSD files. Choose TIFF in the settings for external editing.");
    else throw Problem("Thorium opens TIFF, JPEG and PNG. Export the photo as a TIFF.");
    if (p.turned < 1 || p.turned > 8) p.turned = 1;
    if (p.w < 16 || p.h < 16) throw Problem("This picture is too small.");
    upright(p);
    return p;
}

void writePicture(const std::filesystem::path& file, const Picture& p, bool pack) {
    Picture turned;
    if (p.turned != 1) turned = asInFile(p);
    const Picture& q = p.turned != 1 ? turned : p;
    if (p.kind == Kind::Tiff) swapIn(file, [&](std::ostream& f) { writeTiff(f, q, pack); });
    else replaceFile(file, p.kind == Kind::Jpeg ? writeJpeg(q) : writePng(q));
}

std::string nameOf(const Picture& p) {
    const int parts = 64;
    std::vector<uint64_t> sums(parts * 2);
    inParts(parts, [&](int a, int b) {
        for (int i = a; i < b; i++) {
            const size_t from = p.data.size() / 8 * size_t(i) / parts, to = p.data.size() / 8 * size_t(i + 1) / parts;
            uint64_t x = 0x9E3779B97F4A7C15ull, y = 0xC2B2AE3D27D4EB4Full;
            for (size_t k = from; k < to; k++) {
                uint64_t v;
                std::memcpy(&v, &p.data[8 * k], 8);
                x = (x ^ v) * 0x9FB21C651E98DF25ull; x ^= x >> 32;
                y = (y + v) * 0xD6E8FEB86659FD93ull; y ^= y >> 29;
            }
            sums[size_t(2 * i)] = x; sums[size_t(2 * i + 1)] = y;
        }
    });
    uint64_t x = uint64_t(p.w) << 32 | uint32_t(p.h), y = uint64_t(p.channels) << 8 | uint64_t(p.sample);
    for (size_t i = 0; i < sums.size(); i += 2) { x = (x ^ sums[i]) * 0x9FB21C651E98DF25ull; x ^= x >> 32; y = (y ^ sums[i + 1]) * 0xD6E8FEB86659FD93ull; y ^= y >> 29; }
    char text[40];
    std::snprintf(text, sizeof text, "%016llx%016llx", static_cast<unsigned long long>(x), static_cast<unsigned long long>(y));
    return text;
}

}  // namespace photo
