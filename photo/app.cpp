#include "app.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <set>

#include "darkroom.h"
#include "depth.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "log.h"
#include "looks.h"
#include "product.h"
#include "setup.h"
#include "stb_image.h"

extern const char* const kFontRegular;
extern const char* const kFontBold;
extern const char* const kIcon;

namespace photo {

namespace fs = std::filesystem;
using panel::Values;

namespace {

// ---------------------------------------------------------------- looks of the window

constexpr ImU32 kBack = IM_COL32(15, 14, 18, 255), kPanel = IM_COL32(35, 34, 40, 255), kStrip = IM_COL32(26, 25, 30, 255), kLine = IM_COL32(53, 51, 60, 255),
                kText = IM_COL32(240, 238, 233, 255), kSoft = IM_COL32(180, 178, 186, 255), kField = IM_COL32(20, 19, 24, 255), kButton = IM_COL32(53, 52, 61, 255),
                kButtonOver = IM_COL32(68, 66, 77, 255), kAccent = IM_COL32(224, 106, 28, 255), kAccentDark = IM_COL32(184, 74, 12, 255), kAccentOver = IM_COL32(205, 88, 20, 255),
                kTrack = IM_COL32(74, 72, 82, 255), kRed = IM_COL32(255, 58, 48, 255), kRing = IM_COL32(245, 160, 90, 255);
float gScale = 1;
ImFont *gRegular = nullptr, *gBold = nullptr;
float u(float v) { return v * gScale; }

size_t idOf(const std::string& id) { return size_t(panel::indexOf(id)); }

struct Texture {
    ImTextureData* t = nullptr;
    int w = 0, h = 0;
    explicit operator bool() const { return t; }
};

struct Loaded {
    Picture original;
    Work small;
    std::shared_ptr<const Depths> depths;
    Bytes thumb;                        // red, green, blue, 255
    int tw = 0, th = 0;
    bool again = false;                 // made by Thorium before
    Values before;                      // with these settings
};
using LoadedPtr = std::shared_ptr<const Loaded>;

struct Photo {
    fs::path file;
    std::string name, problem;
    LoadedPtr loaded;
    Values v, settled;
    std::vector<Values> undo, redo;
    bool changed = false, seen = false, note = false;
    Texture thumb;
    int tw = 0, th = 0;
};

struct Pixels { int w = 0, h = 0; Bytes rgba; };

struct LensPick { int lens; std::string name; Values v; };

struct Wish {
    int photo = -1;
    fs::path file;
    LoadedPtr loaded;
    Values v;
    int serial = 0, w = 0, h = 0;
    bool quick = false, full = false;
};
struct SaveItem { int photo; fs::path from, to; LoadedPtr loaded; Values v; bool seen, changed; };

std::string utf8(const fs::path& p) { return p.u8string(); }

}  // namespace

struct App::Inside {
    System sys;
    Memory memory;
    std::unique_ptr<Darkroom> room;                 // the worker's
    std::atomic<bool> fast{false};                  // there is a graphics card

    // ---- shared with the worker, under `m`
    std::mutex m;
    std::condition_variable news;
    std::thread worker;
    bool quit = false;
    std::atomic<bool> stop{false};
    Wish wish;
    int opened = -1;                                // the last photo that was read, or could not be
    int doneSerial = -1, doneQuick = -1, fullSerial = -1;
    std::shared_ptr<const Screen> display = std::make_shared<Screen>();
    std::deque<int> thumbWork;                      // photos without a small picture
    std::deque<int> lensWork;                       // lenses to show on this photo
    int lensPhoto = -1;
    std::vector<SaveItem> saves;
    struct Note { int photo; LoadedPtr loaded; std::string problem; };
    std::vector<Note> loadedNotes;
    struct Shown { int photo = -1, serial = -1; bool quick = false; Pixels after, before; Found seen[kLights]; };
    std::unique_ptr<Shown> shown;
    struct Full { int photo = -1, serial = -1; std::shared_ptr<const Work> work; };
    Full full;
    struct Small { int photo, lens; Pixels px; };
    std::vector<Small> smalls;
    int saveDone = 0, saveAll = 0;
    bool saveOver = false;
    std::string saveProblem;
    double speed = 0;                               // seconds for a million pixels at the best quality
    int working = 0;                                // 0 nothing, 1 opening, 2 preview, 3 full size, 4 small pictures, 5 saving

    // ---- the window's own
    std::vector<std::unique_ptr<Photo>> photos;
    int current = -1;
    int serial = 0;
    Values sent;
    int sentW = 0, sentH = 0;
    bool sentFull = false, sentQuick = false;
    Texture after, before, cropAfter, cropBefore, icon;
    int afterPhoto = -1, afterSerial = -1;
    Found seen[kLights];
    std::array<int, 6> cropKey{}, cropBeforeKey{};
    std::shared_ptr<const Work> fullWork;
    int fullOf = -1, fullPhoto = -1;
    float split = 0;                                // share of the photo that shows the original
    bool peek = false;
    float zoom = 0;                                 // 0 = all of it, else screen pixels for one of the photo's
    ImVec2 middle{0.5f, 0.5f};
    int hold = -1;                                  // what the mouse has on the photo: 0 to 7 a light, 100 focus, 101 split, 102 the photo, 103 the lens center
    bool dragged = false;
    bool active = false;                            // a slider moves
    std::set<std::string> closed;
    std::vector<LensPick> lenses;
    std::map<int, Texture> lensTextures;
    std::set<int> lensAsked;
    int tab = 0;                                    // of the strip: lenses, looks, photos
    std::vector<std::string> looks;
    char lookName[80] = "";
    int typing = -1;                                // slider whose number is being typed
    char number[32] = "";
    bool typingNew = false;
    std::string toast;
    double toastUntil = 0;
    bool leaving = false, gone = false, saving = false, leaveAfter = false;
    std::vector<ImTextureData*> dying;
    float panelScrollTo = -1;

    explicit Inside(System s) : sys(std::move(s)), memory(sys.memory) {
        keepUseToOurselves();
        depth::setFolder(utf8(sys.resources));
        for (auto& c : panel::controls()) if (c.type == panel::GROUP && c.closed) closed.insert(c.id);
        listLenses();
        looks = memory.looks();
        worker = std::thread([this] { work(); });
    }
    ~Inside() {
        { std::lock_guard<std::mutex> g(m); quit = true; stop = true; }
        news.notify_all();
        worker.join();
        depth::finish();
    }

    static Values fresh() {
        Values v = panel::defaults();
        v[idOf("focusPick")].x = 1;
        return v;
    }
    Photo* photo() { return current >= 0 ? photos[size_t(current)].get() : nullptr; }

    // ---------------------------------------------------------------- the worker

    static int lensNumber(const Values& v) { return int(v[idOf("lensKey")].x); }

    void listLenses() {
        Values v = panel::defaults();
        const int first = lensNumber(v), next = int(idOf("next"));
        do {
            const Lens& l = *panel::look(v).lens;
            lenses.push_back({lensNumber(v), l.family.empty() ? l.name : l.family, v});
            panel::changed(v, next);
        } while (lensNumber(v) != first && lenses.size() < 1000);
    }
    // The menus of one lens put into other settings.
    static void choose(Values& v, const Values& lens) {
        for (size_t i = idOf("useLens") + 1; i < idOf("previous"); i++) v[i] = lens[i];
    }

    static Pixels shot(const Screen& d, const Work& w) {
        Pixels p;
        p.w = w.w; p.h = w.h;
        p.rgba.resize(size_t(w.w) * size_t(w.h) * 4);
        d.show(w, 0, 0, w.w, w.h, p.rgba.data());
        return p;
    }

    LoadedPtr load(const fs::path& file) {
        auto l = std::make_shared<Loaded>();
        l->original = readPicture(file);
        l->again = memory.recall(l->original, l->before);
        l->small = toSmall(l->original, 2560);
        l->depths = room->depths(l->small);
        return l;
    }

    void work() {
        room = std::make_unique<Darkroom>();
        fast = room->fast();
        Work sized;                                 // the photo at the size of the window
        const Loaded* sizedOf = nullptr;
        LoadedPtr hold, thumbHold;
        std::unique_lock<std::mutex> g(m);
        while (true) {
            working = 0;
            const Wish w = wish;
            const bool preview = w.loaded && w.w > 0 && doneSerial != w.serial && !(w.quick && doneQuick == w.serial);
            if (quit) return;
            stop = false;
            if (!saves.empty()) { working = 5; saveSome(g); continue; }
            if (w.photo >= 0 && !w.loaded && opened != w.photo) {
                working = 1;
                g.unlock();
                Note n{w.photo, nullptr, ""};
                try { n.loaded = load(w.file); } catch (const std::bad_alloc&) { n.problem = "There isn't enough memory for this photo."; } catch (const std::exception& e) { n.problem = e.what(); }
                g.lock();
                loadedNotes.push_back(n);
                opened = w.photo;
                sys.wake();
                continue;
            }
            if (preview) {
                working = 2;
                const auto d = display;
                g.unlock();
                hold = w.loaded;
                const bool other = sizedOf != hold.get() || sized.w != w.w || sized.h != w.h;
                if (other) { sized = resized(hold->small, w.w, w.h); sizedOf = hold.get(); }
                auto s = std::make_unique<Shown>();
                s->photo = w.photo; s->serial = w.serial;
                s->before = shot(*d, sized);
                const double million = double(w.w) * w.h / 1e6, wait = speed * million;
                // where the best quality is quick enough there is no need for less; where it is not, a draft comes first
                bool fine = true;
                auto run = [&](bool quick) {
                    Work out;
                    const double k = std::min(1.0, std::sqrt(0.5 / million));
                    const Work* in = &sized;
                    Work less;
                    if (quick && k < 0.9 && !fast) { less = resized(sized, std::max(16, int(w.w * k)), std::max(16, int(w.h * k))); in = &less; }
                    const auto t = std::chrono::steady_clock::now();
                    fine = room->run(Darkroom::lookOf(w.v, quick), *in, hold->depths.get(), out, &stop, s->seen);
                    if (fine && !quick) speed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count() / million;
                    if (fine) { s->after = shot(*d, out); s->quick = quick; }
                };
                const bool draft = wait > 0.09 || (speed == 0 && !fast);
                try {
                    if (draft && doneQuick != w.serial) run(true);
                    else run(false);
                } catch (const std::exception& e) { logLine(e.what()); s->after = s->before; s->quick = false; }
                g.lock();
                fast = room->fast();
                if (fine) {
                    if (s->quick) doneQuick = w.serial; else doneSerial = w.serial;
                    shown = std::move(s);
                    sys.wake();
                }
                continue;
            }
            if (!lensWork.empty() && w.loaded && lensPhoto == w.photo) {
                const int i = lensWork.front();
                lensWork.pop_front();
                working = 4;
                const auto d = display;
                g.unlock();
                Small s{w.photo, i, {}};
                const int th = int(u(76) * density()), tw = std::max(16, w.loaded->small.w * th / w.loaded->small.h);
                Values v = fresh();
                choose(v, lenses[size_t(i)].v);
                Work out;
                bool ok = false;
                try { ok = room->run(Darkroom::lookOf(v), resized(w.loaded->small, tw, th), w.loaded->depths.get(), out, &stop); } catch (const std::exception&) {}
                if (ok) s.px = shot(*d, out);
                g.lock();
                if (ok) { smalls.push_back(std::move(s)); sys.wake(); } else if (!quit) lensWork.push_front(i);
                continue;
            }
            if (!thumbWork.empty()) {
                const int i = thumbWork.front();
                thumbWork.pop_front();
                working = 4;
                const auto d = display;
                const fs::path file = thumbFiles[i];
                g.unlock();
                Small s{i, -1, {}};
                try { const Picture p = readPicture(file); s.px = shot(*d, toSmall(p, 320)); } catch (const std::exception&) {}
                g.lock();
                if (s.px.w) { smalls.push_back(std::move(s)); sys.wake(); }
                continue;
            }
            if (w.full && w.loaded && fullSerial != w.serial && !w.quick) {
                working = 3;
                full = {};
                g.unlock();
                hold = w.loaded;
                auto out = std::make_shared<Work>();
                bool ok = false;
                try { *out = toWork(hold->original); ok = room->run(Darkroom::lookOf(w.v), *out, hold->depths.get(), *out, &stop); } catch (const std::exception& e) { logLine(e.what()); out->rgba.clear(); ok = true; }
                g.lock();
                if (ok) { fullSerial = w.serial; if (!out->rgba.empty()) full = {w.photo, w.serial, out}; sys.wake(); }
                continue;
            }
            hold.reset();
            sys.wake();                             // the window may be waiting to hear that all is done
            news.wait(g, [&] {
                return quit || !saves.empty() || !thumbWork.empty() || wish.photo != w.photo || wish.serial != w.serial || wish.quick != w.quick || wish.full != w.full || wish.loaded != w.loaded || (!lensWork.empty() && wish.loaded && lensPhoto == wish.photo);
            });
        }
    }
    std::map<int, fs::path> thumbFiles;

    void saveSome(std::unique_lock<std::mutex>& g) {
        const std::vector<SaveItem> all = saves;
        g.unlock();
        std::string problem, first;
        int failed = 0;
        for (size_t i = 0; i < all.size() && !stop; i++) {
            const SaveItem& s = all[i];
            try {
                LoadedPtr l = s.loaded ? s.loaded : load(s.from);
                Values v = s.v;
                if (!s.seen) {
                    if (l->again && !s.changed) { g.lock(); saveDone = int(i) + 1; g.unlock(); continue; }      // finished before, and nobody asked for more
                    v[idOf("focusPoint")] = focusOf(*l);
                }
                panel::Look look = Darkroom::lookOf(v);
                look.settings.view = VIEW_RESULT;
                if (isUntouched(look.settings)) {
                    // back to how it was, without another round of JPEG
                    if (l->again || s.to != s.from) writePicture(s.to, l->original);
                } else {
                    Picture out;
                    {
                        Work w = toWork(l->original);
                        if (!room->run(look, w, l->depths.get(), w, &stop)) break;
                        out = l->original;
                        fromWork(w, out);
                    }
                    if (stop) break;
                    if (out.layered && !l->again && s.to == s.from) keepLayers(s.from);
                    writePicture(s.to, out);
                    if (out.kind == Kind::Jpeg) out = readPicture(s.to);        // its pixels are what comes back next time
                    memory.keep(out, l->original, v);
                }
            } catch (const std::bad_alloc&) { problem = "There isn't enough memory for this photo. Close other apps and try again."; } catch (const std::exception& e) { problem = e.what(); }
            if (!problem.empty()) {
                if (!failed++) first = (all.size() > 1 ? utf8(s.from.filename()) + ": " : "") + problem;
                problem.clear();                    // the others can still be saved
            }
            g.lock();
            saveDone = int(i) + 1;
            g.unlock();
            sys.wake();
        }
        g.lock();
        saves.clear();
        if (failed > 1) first = std::to_string(failed) + " photos couldn't be saved. " + first;
        if (failed && int(all.size()) > failed && !stop) first += all.size() - size_t(failed) > 1 ? " The other photos are saved." : " The other photo is saved.";
        saveProblem = stop && !failed ? "stopped" : first;
        saveOver = true;
        sys.wake();
    }

    // ---------------------------------------------------------------- textures

    static float density() { return ImGui::GetCurrentContext() ? std::max(1.0f, densityNow()) : 1; }
    static float& densityNow() { static float d = 1; return d; }

    void put(Texture& t, const Pixels& p) {
        drop(t);
        if (p.w <= 0 || p.h <= 0) return;
        t.t = IM_NEW(ImTextureData)();
        t.t->Create(ImTextureFormat_RGBA32, p.w, p.h);
        std::memcpy(t.t->GetPixels(), p.rgba.data(), p.rgba.size());
        t.t->UseColors = true;
        t.t->SetStatus(ImTextureStatus_WantCreate);
        ImGui::RegisterUserTexture(t.t);
        t.w = p.w; t.h = p.h;
    }
    void drop(Texture& t) {
        if (t.t) { t.t->WantDestroyNextFrame = true; dying.push_back(t.t); }
        t = {};
    }
    void bury() {
        for (size_t i = 0; i < dying.size();) {
            ImTextureData* t = dying[i];
            t->UnusedFrames++;
            if (t->Status == ImTextureStatus_Destroyed && t->UnusedFrames > 1) {
                ImGui::UnregisterUserTexture(t);
                IM_DELETE(t);
                dying.erase(dying.begin() + ptrdiff_t(i));
            } else i++;
        }
    }

    // ---------------------------------------------------------------- talking with the worker

    void take() {
        std::vector<Note> notes;
        std::unique_ptr<Shown> s;
        std::vector<Small> small;
        bool over = false;
        std::string problem;
        {
            std::lock_guard<std::mutex> g(m);
            notes.swap(loadedNotes);
            s.swap(shown);
            small.swap(smalls);
            if (full.work && full.serial != fullOf) { fullWork = full.work; fullOf = full.serial; fullPhoto = full.photo; full.work.reset(); }
            if (saveOver) { over = true; saveOver = false; problem = saveProblem; }
        }
        for (auto& n : notes) {
            Photo& p = *photos[size_t(n.photo)];
            p.problem = n.problem;
            p.loaded = n.loaded;
            if (n.loaded && !p.seen) {
                p.seen = true;
                if (n.loaded->original.layered && !n.loaded->again) say("This file has layers or pages. Save makes one flat photo and leaves the layered file beside it.", 12);
                if (n.loaded->again && !p.changed) {
                    p.v = p.settled = n.loaded->before;
                    v_toVisible(p.v);
                    p.settled = p.v;
                    p.note = true;
                } else {
                    const panel::Value at = focusOf(*n.loaded);
                    p.v[idOf("focusPoint")] = p.settled[idOf("focusPoint")] = at;
                    for (auto& u : p.undo) u[idOf("focusPoint")] = at;
                }
            }
            if (p.problem.empty() && !n.loaded) p.problem = "This photo can't be opened.";
        }
        if (s && s->photo == current) {
            put(after, s->after);
            put(before, s->before);
            afterPhoto = s->photo; afterSerial = s->serial;
            std::copy(s->seen, s->seen + kLights, seen);
        }
        for (auto& x : small) {
            if (x.lens < 0) { put(photos[size_t(x.photo)]->thumb, x.px); }
            else if (x.photo == current) put(lensTextures[x.lens], x.px);
        }
        if (over) {
            saving = false;
            if (problem == "stopped") leaveAfter = false;
            else if (!problem.empty()) { leaveAfter = false; say(problem, 12); }
            else if (leaveAfter) gone = true;
            else say("The copy is saved.");
        }
    }
    static panel::Value focusOf(const Loaded& l) { return l.again ? l.before[idOf("focusPoint")] : likelyFocus(l.depths.get()); }
    Values startOver() {
        Values v = fresh();
        if (photo()->loaded) v[idOf("focusPoint")] = likelyFocus(photo()->loaded->depths.get());
        return v;
    }
    // A first guess at what the photo is of: something close, and not far from the middle.
    static panel::Value likelyFocus(const Depths* d) {
        panel::Value best{0.5, 0.5};
        double most = 0;
        for (int y = 0; d && y < d->h; y += 4) for (int x = 0; x < d->w; x += 4) {
            const double px = (x + 0.5) / d->w, py = (y + 0.5) / d->h, dx = (px - 0.5) / 0.3, dy = (py - 0.5) / 0.22;
            const double score = double(d->rgba[(size_t(y) * size_t(d->w) + size_t(x)) * 4]) * std::exp(-(dx * dx + dy * dy) / 2);
            if (score > most) { most = score; best = {px, py}; }
        }
        return best;
    }
    static void v_toVisible(Values& v) { v[idOf("view")].x = VIEW_RESULT; v[idOf("showDepth")].x = 0; }

    void say(const std::string& s, double seconds = 5) { toast = s; toastUntil = ImGui::GetTime() + seconds; }

    void select(int i) {
        if (i == current || i < 0) return;
        current = i;
        zoom = 0; middle = {0.5f, 0.5f};
        drop(after); drop(before); drop(cropAfter); drop(cropBefore);
        for (auto& t : lensTextures) drop(t.second);
        lensTextures.clear(); lensAsked.clear();
        fullWork.reset(); fullOf = -1;
        afterPhoto = -1; typing = -1; hold = -1;
        sent.clear();
        // only the photo on screen and the ones next to it stay in memory
        for (int k = 0; k < int(photos.size()); k++) if (std::abs(k - i) > 1) photos[size_t(k)]->loaded.reset();
        std::lock_guard<std::mutex> g(m);
        lensWork.clear(); lensPhoto = i;
        full = {}; fullSerial = -1;
        opened = -1;
        shown.reset();
        stop = true;
    }

    void send(int w, int h, bool wantFull) {
        Photo* p = photo();
        if (!p || !p->problem.empty() || saving) return;
        const bool quick = active || hold >= 0;
        const bool same = p->v.size() == sent.size() && std::equal(sent.begin(), sent.end(), p->v.begin(), [](auto& a, auto& b) { return a.x == b.x && a.y == b.y; });
        std::lock_guard<std::mutex> g(m);
        if (!same || w != sentW || h != sentH) serial++;
        if (same && w == sentW && h == sentH && wantFull == sentFull && quick == sentQuick && wish.photo == current && wish.loaded == p->loaded) return;
        // a draft that is under way is worth finishing; what takes long is not
        if (wish.photo != current || (serial != wish.serial && (working == 3 || working == 4 || speed * sentW * sentH / 1e6 > 0.2)) || (!wantFull && working == 3)) stop = true;
        sent = p->v; sentW = w; sentH = h; sentFull = wantFull; sentQuick = quick;
        wish = {current, p->file, p->loaded, p->v, serial, w, h, quick, wantFull};
        news.notify_all();
    }

    // ---------------------------------------------------------------- changing settings

    void set(size_t i, double x) {
        Photo& p = *photo();
        p.v[i].x = x;
        panel::changed(p.v, int(i));
        p.changed = true;
    }
    void replace(const Values& v) {
        Photo& p = *photo();
        p.v = v;
        p.changed = true;
    }
    // One step to undo for everything between two rests of the mouse.
    void settle() {
        Photo* p = photo();
        if (!p || active || hold >= 0 || ImGui::IsAnyItemActive()) return;
        bool same = p->v.size() == p->settled.size();
        for (size_t i = 0; same && i < p->v.size(); i++) same = p->v[i].x == p->settled[i].x && p->v[i].y == p->settled[i].y;
        if (same) return;
        p->undo.push_back(p->settled);
        if (p->undo.size() > 200) p->undo.erase(p->undo.begin());
        p->redo.clear();
        p->settled = p->v;
    }
    void back(bool forward) {
        Photo* p = photo();
        if (!p) return;
        settle();
        auto& from = forward ? p->redo : p->undo;
        auto& to = forward ? p->undo : p->redo;
        if (from.empty()) return;
        to.push_back(p->v);
        p->v = p->settled = from.back();
        from.pop_back();
        typing = -1;
    }

    // ---------------------------------------------------------------- parts

    static bool button(const char* label, ImVec2 size, bool strong = false, bool on = true) {
        ImGui::PushStyleColor(ImGuiCol_Button, strong ? kAccentDark : kButton);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, strong ? kAccentOver : kButtonOver);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, strong ? kAccentDark : kButton);
        ImGui::BeginDisabled(!on);
        if (strong) ImGui::PushFont(gBold, 0);
        const bool hit = ImGui::Button(label, size);
        if (strong) ImGui::PopFont();
        ImGui::EndDisabled();
        ImGui::PopStyleColor(3);
        return hit;
    }
    static void label(const std::string& s, float width, ImU32 color = kSoft) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float h = ImGui::GetFrameHeight();
        ImGui::GetWindowDrawList()->AddText({at.x, at.y + (h - ImGui::GetFontSize()) / 2}, color, s.c_str());
        ImGui::Dummy({width, h});
        ImGui::SameLine(0, 0);
    }
    static std::string text(const panel::Control& c, double v) {
        char b[32];
        std::snprintf(b, sizeof b, c.hi - c.lo < 3 ? "%.2f" : "%.0f", v == 0 ? 0.0 : v);
        return b;
    }

    // `x` and what it is between lo and hi. True when it moved.
    bool slider(const char* id, double& x, double lo, double hi, double def, float width) {
        ImGui::InvisibleButton(id, {width, ImGui::GetFrameHeight()});
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const float knob = u(7), left = a.x + knob, wide = b.x - a.x - 2 * knob, y = (a.y + b.y) / 2;
        const double was = x;
        const bool over = ImGui::IsItemHovered(), mine = ImGui::IsItemActive();
        if (over && ImGui::IsMouseDoubleClicked(0)) { x = def; ImGui::ClearActiveID(); }
        else if (mine && (ImGui::IsMouseDragging(0, 1) || ImGui::IsItemActivated())) {
            const double step = hi - lo < 3 ? 0.01 : 1;
            x = lo + (hi - lo) * double(std::min(std::max((ImGui::GetIO().MousePos.x - left) / wide, 0.0f), 1.0f));
            x = std::round(x / step) * step;
            active = true;
        } else if (mine) active = true;
        auto place = [&](double v) { return left + wide * float((v - lo) / (hi - lo)); };
        ImDrawList* d = ImGui::GetWindowDrawList();
        const float at = place(x), from = lo < 0 ? place(0) : left;         // one that goes both ways fills from the middle
        d->AddRectFilled({left - u(2), y - u(2)}, {b.x - knob + u(2), y + u(2)}, kTrack, u(2));
        d->AddRectFilled({std::min(from, at), y - u(2)}, {std::max(from, at), y + u(2)}, kAccent, u(2));
        d->AddCircleFilled({at, y}, mine || over ? knob + u(1) : knob, mine || over ? kRing : kAccent);
        return x != was;
    }

    void sliderRow(size_t i, const std::string& name) {
        Photo& p = *photo();
        const panel::Control& c = panel::controls()[i];
        const float all = ImGui::GetContentRegionAvail().x, left = u(132), right = u(40);
        label(name, left);
        double x = p.v[i].x;
        if (slider("##s", x, c.lo, c.hi, c.def, all - left - right)) set(i, x);
        ImGui::SameLine(0, 0);
        if (typing == int(i)) {
            ImGui::SetNextItemWidth(right);
            if (typingNew) ImGui::SetKeyboardFocusHere();
            const bool enter = ImGui::InputText("##n", number, sizeof number, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_CharsDecimal);
            if (enter || (!typingNew && !ImGui::IsItemActive())) {
                char* end;
                const double n = std::strtod(number, &end);
                if (end != number && !ImGui::IsKeyPressed(ImGuiKey_Escape)) set(i, std::min(std::max(n, c.lo), c.hi));
                typing = -1;
            }
            typingNew = false;
        } else {
            const std::string t = text(c, x);
            if (ImGui::InvisibleButton("##t", {right, ImGui::GetFrameHeight()})) { typing = int(i); typingNew = true; std::snprintf(number, sizeof number, "%s", t.c_str()); }
            const ImVec2 b = ImGui::GetItemRectMax(), a = ImGui::GetItemRectMin();
            if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
            ImGui::GetWindowDrawList()->AddText({b.x - ImGui::CalcTextSize(t.c_str()).x, a.y + (b.y - a.y - ImGui::GetFontSize()) / 2}, kText, t.c_str());
        }
    }

    void menuRow(size_t i, const std::string& name) {
        Photo& p = *photo();
        const panel::Control& c = panel::controls()[i];
        const float left = u(132);
        label(name, left);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        const int at = std::min(std::max(int(std::lround(p.v[i].x)), 0), int(c.options.size()) - 1);
        auto part = [](const std::string& s) { const size_t k = s.find(": "); return k == std::string::npos ? std::string() : s.substr(0, k); };
        const bool filters = c.id.rfind("filter", 0) == 0 && c.options.size() > 6;
        auto shortName = [&](const std::string& s) { return filters && !part(s).empty() ? s.substr(part(s).size() + 2) : s; };
        ImGui::SetNextWindowSizeConstraints({0, 0}, {FLT_MAX, u(480)});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {u(16), u(8)});
        const bool open = ImGui::BeginCombo("##m", shortName(c.options[size_t(at)]).c_str(), ImGuiComboFlags_HeightLargest);
        ImGui::PopStyleVar();
        if (open) {
            std::string group;
            for (int k = 0; k < int(c.options.size()); k++) {
                if (c.id == "view" && k == VIEW_SPLIT) continue;            // the slider under the photo does this
                const std::string g = filters ? part(c.options[size_t(k)]) : "";
                if (g != group) { ImGui::PushStyleColor(ImGuiCol_Text, kAccent); ImGui::TextUnformatted(g.c_str()); ImGui::PopStyleColor(); group = g; }
                ImGui::PushID(k);
                if (ImGui::Selectable(shortName(c.options[size_t(k)]).c_str(), k == at)) set(i, k);
                if (k == at && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }

    void checkRow(size_t i, const std::string& name) {
        Photo& p = *photo();
        const float h = ImGui::GetFrameHeight(), box = u(17);
        if (ImGui::InvisibleButton("##c", {ImGui::GetContentRegionAvail().x, h})) set(i, p.v[i].x > 0.5 ? 0 : 1);
        const ImVec2 a = ImGui::GetItemRectMin();
        const bool on = p.v[i].x > 0.5, over = ImGui::IsItemHovered();
        ImDrawList* d = ImGui::GetWindowDrawList();
        const ImVec2 c{a.x, a.y + (h - box) / 2};
        d->AddRectFilled(c, {c.x + box, c.y + box}, on ? kAccent : kField, u(4));
        d->AddRect(c, {c.x + box, c.y + box}, over ? kRing : on ? kAccent : kTrack, u(4));
        if (on) {
            const ImVec2 tick[3] = {{c.x + u(4), c.y + u(9)}, {c.x + u(7.2f), c.y + u(12)}, {c.x + u(13), c.y + u(5)}};
            d->AddPolyline(tick, 3, IM_COL32_WHITE, u(2));
        }
        d->AddText({c.x + box + u(9), a.y + (h - ImGui::GetFontSize()) / 2}, kSoft, name.c_str());
    }

    void art() {
        const float wide = ImGui::GetContentRegionAvail().x;
        const float size = u(11);
        const Drawing d = drawFilters(panel::order(photo()->v), wide / gScale, 6.2f, 14);
        const float k = std::min(gScale, wide / d.w);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImDrawList* l = ImGui::GetWindowDrawList();
        for (auto& s : d.shapes) {
            std::vector<ImVec2> p;
            for (size_t i = 0; i < s.x.size(); i++) p.push_back({at.x + s.x[i] * k, at.y + s.y[i] * k});
            const ImU32 c = ImGui::ColorConvertFloat4ToU32({s.rgba[0], s.rgba[1], s.rgba[2], s.rgba[3]});
            if (s.kind == Shape::FILL) l->AddConvexPolyFilled(p.data(), int(p.size()), c);
            else if (s.kind == Shape::LINE) l->AddPolyline(p.data(), int(p.size()), c, s.width * k);
            else l->AddText(gRegular, size, {p[0].x - gRegular->CalcTextSizeA(size, FLT_MAX, 0, s.text.c_str()).x / 2, p[0].y - size * 0.8f}, c, s.text.c_str());
        }
        ImGui::Dummy({d.w * k, d.h * k});
    }

    static void hint(const char* s) {
        ImGui::PushStyleColor(ImGuiCol_Text, kSoft);
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(s);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }

    bool heading(const char* id, const char* name, bool canClose) {
        const bool open = !canClose || !closed.count(id);
        const float w = ImGui::GetContentRegionAvail().x + u(40), h = u(38);
        ImGui::SetCursorPosX(0);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        ImDrawList* d = ImGui::GetWindowDrawList();
        if (canClose) {
            d->AddLine(a, {a.x + w, a.y}, kLine);
            if (ImGui::InvisibleButton(id, {w, h})) { if (open) closed.insert(id); else closed.erase(id); }
            const bool over = ImGui::IsItemHovered();
            const ImVec2 c{a.x + w - u(26), a.y + h / 2};
            const float s = u(4);
            const ImVec2 v[3] = {open ? ImVec2(c.x - s, c.y - s / 2) : ImVec2(c.x - s / 2, c.y - s), open ? ImVec2(c.x, c.y + s / 2) : ImVec2(c.x + s / 2, c.y), open ? ImVec2(c.x + s, c.y - s / 2) : ImVec2(c.x - s / 2, c.y + s)};
            d->AddPolyline(v, 3, over ? kText : kSoft, u(1.5f));
        } else ImGui::Dummy({w, h});
        d->AddText(gBold, ImGui::GetFontSize(), {a.x + u(20), a.y + (h - ImGui::GetFontSize()) / 2}, kText, name);
        ImGui::SetCursorPosX(u(20));
        return open;
    }

    // What a control is called here. Empty: not for photos.
    static std::string nameOf(const panel::Control& c) {
        static const std::set<std::string> film = {"pictureQuality", "qualityNote", "footage", "depthSmooth", "mBreathe", "splitPos", "lensNote", "aboutGroup"};
        static const std::map<std::string, std::string> other = {{"focusPick", "Pick Focus in the Photo"}, {"filterArt", "Filter Order"}};
        if (film.count(c.id)) return "";
        const auto o = other.find(c.id);
        if (o != other.end()) return o->second;
        if (c.id.rfind("light", 0) == 0 && c.id.size() > 6 && std::isdigit(static_cast<unsigned char>(c.id[5]))) {
            const std::string s = c.label.substr(8);                        // "Light 1 Size": the heading says which
            return s == "Reach" ? "Snap to Light" : s;
        }
        return c.label;
    }

    void controls() {
        Photo& p = *photo();
        const auto& all = panel::controls();
        const std::vector<bool> show = panel::visible(p.v);
        bool open = true, any = false;
        ImGui::SetCursorPos({u(20), u(12)});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {u(8), u(4)});
        ImGui::BeginGroup();
        for (size_t i = 0; i < all.size(); i++) {
            const panel::Control& c = all[i];
            const std::string name = nameOf(c);
            if (c.type == panel::GROUP) {
                ImGui::EndGroup();
                if (any || c.id == "lensGroup") ImGui::Dummy({0, u(6)});
                // a group with nothing to show has no heading either
                bool some = false;
                for (size_t k = i + 1; k < all.size() && all[k].type != panel::GROUP_END; k++) some = some || (show[k] && !nameOf(all[k]).empty());
                open = !name.empty() && some && heading(c.id.c_str(), name.c_str(), true);
                any = open;
                ImGui::BeginGroup();
                if (open && c.id == "depthGroup") {
                    if (p.loaded && !p.loaded->depths) hint("The depth map can't be made here, so there is no background blur.");
                    else if (show[idOf("focusPoint")]) hint("Click the photo to choose what stays sharp.");
                }
                continue;
            }
            if (c.type == panel::GROUP_END) continue;
            if (!open || !show[i] || name.empty() || c.type == panel::HIDDEN || c.type == panel::PROBE) continue;
            ImGui::PushID(int(i));
            switch (c.type) {
            case panel::SLIDER: sliderRow(i, name); break;
            case panel::MENU: menuRow(i, name); break;
            case panel::CHECK: checkRow(i, name); break;
            case panel::ART: art(); break;
            case panel::BUTTON: {
                const bool pair = i + 1 < all.size() && all[i + 1].type == panel::BUTTON && show[i + 1];
                const float w = ImGui::GetContentRegionAvail().x;
                if (button(name.c_str(), {pair ? (w - u(8)) / 2 : w, u(30)})) set(i, p.v[i].x);
                if (pair) ImGui::SameLine();
                break;
            }
            case panel::POINT:
                if (c.id == "centre") {
                    label(name, u(132));
                    const bool moved = p.v[i].x != 0.5 || p.v[i].y != 0.5;
                    if (button(moved ? "Back to the Middle" : "Drag It on the Photo", {ImGui::GetContentRegionAvail().x, u(28)}, false, moved)) { p.v[i] = {0.5, 0.5}; p.changed = true; }
                } else if (c.id != "focusPoint") {
                    ImGui::Dummy({0, u(4)});
                    const ImVec2 a = ImGui::GetCursorScreenPos();
                    ImDrawList* d = ImGui::GetWindowDrawList();
                    d->AddCircle({a.x + u(8), a.y + u(9)}, u(5), kRed, 0, u(1.5f));
                    ImGui::Dummy({u(14), u(18)});
                    ImGui::SameLine();
                    ImGui::PushFont(gBold, 0);
                    ImGui::TextUnformatted(c.label.c_str());
                    ImGui::PopFont();
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Text, kSoft);
                    ImGui::TextUnformatted("Drag its crosshair onto a light");
                    ImGui::PopStyleColor();
                }
                break;
            default: break;
            }
            ImGui::PopID();
        }
        ImGui::EndGroup();
        ImGui::PopStyleVar();
        ImGui::Dummy({0, u(10)});
        ImGui::SetCursorPosX(0);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(a, {a.x + ImGui::GetWindowWidth(), a.y}, kLine);
        ImGui::Dummy({0, u(6)});
        ImGui::SetCursorPosX(u(20));
        ImGui::PushFont(nullptr, 0.86f * ImGui::GetStyle().FontSizeBase);
        ImGui::PushTextWrapPos(ImGui::GetWindowWidth() - u(20));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(140, 138, 147, 255));
        ImGui::TextUnformatted(LENS_NOTE);
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        ImGui::Dummy({0, u(8)});
    }

    // ---------------------------------------------------------------- the photo

    struct Frame { ImVec2 at, size; };
    Frame place(ImVec2 a, ImVec2 b) {               // where the whole photo is, in the window
        const Picture& o = photo()->loaded->original;
        const float d = density(), W = b.x - a.x, H = b.y - a.y;
        if (zoom <= 0) {
            const float k = std::min({W / float(o.w), H / float(o.h), 2 / d});
            const ImVec2 s{std::floor(float(o.w) * k), std::floor(float(o.h) * k)};
            return {{std::floor(a.x + (W - s.x) / 2), std::floor(a.y + (H - s.y) / 2)}, s};
        }
        const ImVec2 s{float(o.w) * zoom / d, float(o.h) * zoom / d};
        auto along = [&](float from, float room, float size, float& mid) {
            if (size <= room) { mid = 0.5f; return from + (room - size) / 2; }
            mid = std::min(std::max(mid, room / 2 / size), 1 - room / 2 / size);
            return from + room / 2 - mid * size;
        };
        ImVec2 at{along(a.x, W, s.x, middle.x), along(a.y, H, s.y, middle.y)};
        at.x = std::round(at.x * d) / d; at.y = std::round(at.y * d) / d;
        return {at, s};
    }
    void setZoom(float z, ImVec2 around = {0.5f, 0.5f}) { zoom = z; middle = around; }

    void lightMark(ImDrawList* d, ImVec2 p, float radius, int n, bool on) {
        for (int pass = 0; pass < 2; pass++) {
            const ImU32 c = pass ? IM_COL32(255, 58, 48, on ? 255 : 110) : IM_COL32(0, 0, 0, 150);
            const float w = pass ? u(1.5f) : u(3.5f);
            d->AddCircle(p, radius, c, 0, w);
            for (float e : {-1.0f, 1.0f}) {
                d->AddLine({p.x + e * u(4), p.y}, {p.x + e * (radius + u(12)), p.y}, c, w);
                d->AddLine({p.x, p.y + e * u(4)}, {p.x, p.y + e * (radius + u(12))}, c, w);
            }
        }
        char t[8];
        std::snprintf(t, sizeof t, "%d", n);
        const ImVec2 at{p.x + radius * 0.71f + u(8), p.y - radius * 0.71f - u(20)};
        d->AddText(gBold, ImGui::GetFontSize(), {at.x + 1, at.y + 1}, IM_COL32(0, 0, 0, 200), t);
        d->AddText(gBold, ImGui::GetFontSize(), at, kRed, t);
    }
    static void tag(ImDrawList* d, ImVec2 at, const char* s, bool right) {
        const ImVec2 t = gBold->CalcTextSizeA(u(13), FLT_MAX, 0, s);
        const float w = t.x + u(20), h = u(26), x = right ? at.x - w : at.x;
        d->AddRectFilled({x, at.y}, {x + w, at.y + h}, IM_COL32(15, 14, 18, 225), u(4));
        d->AddText(gBold, u(13), {x + u(10), at.y + (h - u(13)) / 2}, kText, s);
    }

    void view(ImVec2 a, ImVec2 b) {
        Photo& p = *photo();
        ImDrawList* d = ImGui::GetWindowDrawList();
        ImGuiIO& io = ImGui::GetIO();
        d->PushClipRect(a, b, true);
        if (!p.loaded) {
            const std::string s = p.problem.empty() ? "Opening " + p.name : p.problem;
            const ImVec2 t = ImGui::CalcTextSize(s.c_str(), nullptr, false, (b.x - a.x) * 0.7f);
            d->AddText(gRegular, ImGui::GetFontSize(), {(a.x + b.x - t.x) / 2, (a.y + b.y - t.y) / 2}, kSoft, s.c_str(), nullptr, (b.x - a.x) * 0.7f);
            if (p.problem.empty()) spinner(d, {(a.x + b.x) / 2, (a.y + b.y) / 2 - u(40)});
            d->PopClipRect();
            send(0, 0, false);
            return;
        }
        const Picture& o = p.loaded->original;
        const float dens = density();
        Frame f = place(a, b);

        // ---- the mouse
        ImGui::SetCursorScreenPos(a);
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("photo", {b.x - a.x, b.y - a.y});
        const bool over = ImGui::IsItemHovered();
        const std::vector<bool> show = panel::visible(p.v);
        const size_t focus = idOf("focusPoint"), centre = idOf("centre");
        const bool picks = show[focus];
        auto toWindow = [&](const panel::Value& v) { return ImVec2(f.at.x + float(v.x) * f.size.x, f.at.y + float(1 - v.y) * f.size.y); };
        auto toPhoto = [&](ImVec2 m) { return panel::Value{std::min(std::max(double((m.x - f.at.x) / f.size.x), 0.0), 1.0), std::min(std::max(1 - double((m.y - f.at.y) / f.size.y), 0.0), 1.0)}; };
        const float longest = std::max(f.size.x, f.size.y);
        auto lightAt = [&](int k) { return idOf("light" + std::to_string(k + 1)); };
        auto lightRadius = [&](int k) { return std::max(0.2f * longest * float(p.v[idOf("light" + std::to_string(k + 1) + "Size")].x) / 100, u(6)); };
        const bool centreShown = show[centre] && !closed.count("traits");
        // the slider goes across what can be seen of the photo
        auto edges = [&] { return ImVec2(std::max(a.x, f.at.x), std::min(b.x, f.at.x + f.size.x)); };
        const float line = edges().x + split * (edges().y - edges().x);
        auto near = [&](ImVec2 q, float r) { const float x = io.MousePos.x - q.x, y = io.MousePos.y - q.y; return x * x + y * y <= r * r; };
        int under = -1;
        if (over && hold < 0) {
            float least = 1e9f;
            for (int k = 0; k < kLights; k++) if (show[lightAt(k)]) {
                const ImVec2 q = toWindow(p.v[lightAt(k)]);
                const float r = std::hypot(io.MousePos.x - q.x, io.MousePos.y - q.y);
                if (r <= std::max(std::min(lightRadius(k), u(60)), u(16)) && r < least) { least = r; under = k; }
            }
            if (under < 0 && centreShown && near(toWindow(p.v[centre]), u(14))) under = 103;
            if (under < 0 && picks && near(toWindow(p.v[focus]), u(18))) under = 100;
            if (under < 0 && std::fabs(io.MousePos.x - line) < u(6)) under = 101;
        }
        if (over && ImGui::IsMouseClicked(0)) { hold = under >= 0 ? under : 102; dragged = false; }
        if (over && ImGui::IsMouseClicked(1)) { hold = 102; dragged = true; }
        if (hold >= 0) {
            dragged = dragged || ImGui::IsMouseDragging(0, u(4));
            if (hold == 101 && dragged) split = std::min(std::max((io.MousePos.x - edges().x) / (edges().y - edges().x), 0.0f), 1.0f);
            else if (hold == 102 && zoom > 0 && dragged) { middle.x -= io.MouseDelta.x / f.size.x; middle.y -= io.MouseDelta.y / f.size.y; f = place(a, b); }
            else if (dragged && hold != 102 && hold != 101) { p.v[hold < kLights ? lightAt(hold) : hold == 100 ? focus : centre] = toPhoto(io.MousePos); p.changed = true; }
            if (!ImGui::IsMouseDown(0) && !ImGui::IsMouseDown(1)) {
                const bool inside = io.MousePos.x >= f.at.x && io.MousePos.x < f.at.x + f.size.x && io.MousePos.y >= f.at.y && io.MousePos.y < f.at.y + f.size.y;
                if (hold == 102 && !dragged && picks && inside) { p.v[focus] = toPhoto(io.MousePos); p.changed = true; }
                hold = -1;
            }
        }
        if (over && io.MouseWheel != 0 && !io.KeyShift) {
            // fit, all pixels, twice as large
            static double last = 0;
            if (ImGui::GetTime() - last > 0.25) {
                const panel::Value at = toPhoto(io.MousePos);
                const float to = io.MouseWheel > 0 ? (zoom <= 0 ? 1.0f : 2.0f) : zoom > 1 ? 1.0f : 0.0f;
                if (to != zoom) { setZoom(to, {float(at.x), float(1 - at.y)}); last = ImGui::GetTime(); f = place(a, b); }
            }
        }
        const int cursor = hold >= 0 ? hold : under;
        if (over || hold >= 0) ImGui::SetMouseCursor(cursor == 101 ? ImGuiMouseCursor_ResizeEW : cursor >= 0 && cursor != 102 ? ImGuiMouseCursor_Hand : zoom > 0 && hold == 102 ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_Arrow);

        // ---- the picture
        const float cut = peek ? 1 : split;
        const float mid = std::round((edges().x + cut * (edges().y - edges().x)) * dens) / dens;
        const bool matches = afterPhoto == current;
        const ImVec2 end{f.at.x + f.size.x, f.at.y + f.size.y};
        auto two = [&](const Texture& left, const Texture& right, ImVec2 q, ImVec2 r) {
            if (left && mid > q.x) { d->PushClipRect({a.x, a.y}, {mid, b.y}, true); d->AddImage(left.t->GetTexRef(), q, r); d->PopClipRect(); }
            if (right && mid < r.x) { d->PushClipRect({mid, a.y}, {b.x, b.y}, true); d->AddImage(right.t->GetTexRef(), q, r); d->PopClipRect(); }
        };
        if (matches) two(before, after, f.at, end);
        else spinner(d, {(a.x + b.x) / 2, (a.y + b.y) / 2});
        const bool large = zoom > 0;
        if (large && matches) {
            // the part on screen, pixel for pixel
            const float k = zoom / dens;
            const int x0 = std::max(0, int((a.x - f.at.x) / k)), y0 = std::max(0, int((a.y - f.at.y) / k)), x1 = std::min(o.w, int((b.x - f.at.x) / k) + 1), y1 = std::min(o.h, int((b.y - f.at.y) / k) + 1);
            if (x1 > x0 && y1 > y0) {
                std::shared_ptr<const Screen> s;
                { std::lock_guard<std::mutex> g(m); s = display; }
                const std::array<int, 6> key{x0, y0, x1, y1, current, afterSerial};
                const bool have = fullWork && fullPhoto == current && fullOf == serial;
                if (have && cropKey != key) {
                    Pixels q;
                    q.w = x1 - x0; q.h = y1 - y0;
                    q.rgba.resize(size_t(q.w) * size_t(q.h) * 4);
                    s->show(*fullWork, x0, y0, q.w, q.h, q.rgba.data());
                    put(cropAfter, q);
                    cropKey = key;
                }
                const std::array<int, 6> old{x0, y0, x1, y1, current, 0};
                if (cut > 0 && cropBeforeKey != old) { put(cropBefore, shot(*s, toWork(o, x0, y0, x1 - x0, y1 - y0))); cropBeforeKey = old; }
                const Texture none;
                two(cropBeforeKey == old ? cropBefore : none, have && cropKey == key ? cropAfter : none, {f.at.x + float(x0) * k, f.at.y + float(y0) * k}, {f.at.x + float(x1) * k, f.at.y + float(y1) * k});
                if (!have && !active && hold < 0) tag(d, {(a.x + b.x) / 2 + u(90), b.y - u(42)}, "Working on the full size", true);
            }
        }

        // ---- what is drawn over it
        const bool clean = peek;
        if (!clean && matches) {
            if (cut > 0 || hold == 101 || under == 101) {
                d->AddLine({mid, std::max(a.y, f.at.y)}, {mid, std::min(b.y, end.y)}, IM_COL32_WHITE, u(2));
                if (cut > 0.12f) tag(d, {std::max(a.x, f.at.x) + u(14), std::max(a.y, f.at.y) + u(14)}, "Original", false);
            }
            for (int k = 0; k < kLights; k++) if (show[lightAt(k)]) {
                const bool picture = p.v[idOf("light" + std::to_string(k + 1) + "Kind")].x < 0.5;
                panel::Value at = p.v[lightAt(k)];
                bool on = true;
                if (picture && hold != k && afterSerial == serial) { on = seen[k].sure > 0; if (on) at = {double(seen[k].x), double(seen[k].y)}; }
                lightMark(d, toWindow(at), lightRadius(k), k + 1, on);
            }
            if (picks && !closed.count("depthGroup")) {
                const ImVec2 q = toWindow(p.v[focus]);
                for (int pass = 0; pass < 2; pass++) {
                    d->AddCircle(q, u(17), pass ? kRing : IM_COL32(0, 0, 0, 150), 0, pass ? u(1.8f) : u(4));
                    d->AddCircleFilled(q, pass ? u(2.5f) : u(4), pass ? kRing : IM_COL32(0, 0, 0, 150));
                }
            }
            if (centreShown) {
                const ImVec2 q = toWindow(p.v[centre]);
                for (int pass = 0; pass < 2; pass++) {
                    const ImU32 c = pass ? IM_COL32(120, 200, 215, 255) : IM_COL32(0, 0, 0, 150);
                    const float w = pass ? u(1.8f) : u(4), r = u(9);
                    d->AddLine({q.x - r, q.y}, {q.x + r, q.y}, c, w);
                    d->AddLine({q.x, q.y - r}, {q.x, q.y + r}, c, w);
                    d->AddRect({q.x - r, q.y - r}, {q.x + r, q.y + r}, c, u(3), w);
                }
            }
        }
        if (p.note) {
            const char* s = "You edited this photo with Thorium before. Your settings are back.";
            const float w = ImGui::CalcTextSize(s).x + u(120), x = (a.x + b.x - w) / 2, y = b.y - u(56);
            d->AddRectFilled({x, y}, {x + w, y + u(40)}, IM_COL32(15, 14, 18, 235), u(6));
            d->AddText({x + u(16), y + (u(40) - ImGui::GetFontSize()) / 2}, kText, s);
            ImGui::SetCursorScreenPos({x + w - u(94), y + u(6)});
            if (button("Start Over", {u(86), u(28)})) { replace(startOver()); p.note = false; }
            if (p.changed) p.note = false;
        }
        d->PopClipRect();

        // ---- what to make next: always the whole photo, as large as it is on screen
        Frame all = f;
        if (zoom > 0) { const float z = zoom; zoom = 0; const ImVec2 keep = middle; all = place(a, b); zoom = z; middle = keep; }
        const Work& small = p.loaded->small;
        const double most = fast ? 1e9 : 1.3e6;
        double k = std::min(1.0, double(all.size.x * dens) / small.w);
        k = std::min(k, std::sqrt(most / (double(small.w) * small.h)));
        send(std::max(16, int(small.w * k + 0.5)), std::max(16, int(small.h * k + 0.5)), zoom > 0);
    }

    static void spinner(ImDrawList* d, ImVec2 c) {
        const float t = float(ImGui::GetTime()) * 5;
        d->PathArcTo(c, u(13), t, t + 4.2f, 28);
        d->PathStroke(kAccent, u(3));
    }

    // ---------------------------------------------------------------- the strip

    // A small picture with words under it. True when clicked.
    bool card(int id, const Texture& t, const std::string& name, bool chosen, float wide) {
        const float h = u(66);
        ImGui::PushID(id);
        const bool hit = ImGui::InvisibleButton("card", {wide, h + u(20)});
        const ImVec2 a = ImGui::GetItemRectMin(), b{a.x + wide, a.y + h};
        ImDrawList* d = ImGui::GetWindowDrawList();
        d->AddRectFilled(a, b, kPanel, u(4));
        if (t) {
            const float k = std::max(wide / float(t.w), h / float(t.h)), cx = wide / k / float(t.w) / 2, cy = h / k / float(t.h) / 2;
            d->AddImageRounded(t.t->GetTexRef(), a, b, {0.5f - cx, 0.5f - cy}, {0.5f + cx, 0.5f + cy}, IM_COL32_WHITE, u(4));
        }
        if (chosen || ImGui::IsItemHovered()) d->AddRect({a.x - u(2), a.y - u(2)}, {b.x + u(2), b.y + u(2)}, chosen ? kRing : kSoft, u(5), u(2));
        d->PushClipRect({a.x, b.y}, {b.x + u(4), b.y + u(24)}, true);
        d->AddText(gRegular, u(12), {a.x + u(1), b.y + u(6)}, chosen ? kText : kSoft, name.c_str());
        d->PopClipRect();
        if (ImGui::IsItemHovered() && gRegular->CalcTextSizeA(u(12), FLT_MAX, 0, name.c_str()).x > wide) ImGui::SetTooltip("%s", name.c_str());
        ImGui::PopID();
        return hit;
    }

    void strip(ImVec2 a, ImVec2 b) {
        Photo& p = *photo();
        ImGui::SetCursorScreenPos({a.x + u(20), a.y + u(14)});
        ImGui::BeginGroup();
        label("Slide to compare", u(190));
        ImGui::NewLine();
        double x = double(split) * 100;
        if (slider("##split", x, 0, 100, 0, u(190))) split = float(x / 100);
        ImGui::EndGroup();
        active = active && !ImGui::IsItemActive();
        ImGui::SetCursorScreenPos({a.x + u(20), a.y + u(78)});
        button("Hold for Original", {u(190), u(30)});
        peek = ImGui::IsItemActive() || (!ImGui::GetIO().WantTextInput && ImGui::IsKeyDown(ImGuiKey_Backslash));

        const char* tabs[] = {"Lenses", "My Looks", "Photos"};
        const float left = a.x + u(232);
        ImGui::SetCursorScreenPos({left, a.y + u(8)});
        for (int i = 0; i < (photos.size() > 1 ? 3 : 2); i++) {
            const ImVec2 t = gBold->CalcTextSizeA(u(12.5f), FLT_MAX, 0, tabs[i]);
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("tab", {t.x + u(20), u(20)})) tab = i;
            const ImVec2 q = ImGui::GetItemRectMin();
            ImGui::GetWindowDrawList()->AddText(gBold, u(12.5f), {q.x, q.y + u(2)}, tab == i ? kAccent : ImGui::IsItemHovered() ? kText : kSoft, tabs[i]);
            ImGui::PopID();
            ImGui::SameLine(0, 0);
        }
        ImGui::SetCursorScreenPos({left - u(4), a.y + u(29)});
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
        ImGui::BeginChild("cards", {b.x - left - u(10), b.y - a.y - u(32)}, ImGuiChildFlags_None, tab == 1 ? ImGuiWindowFlags_None : ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::SetCursorPos({u(4), u(3)});
        if (ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel != 0) ImGui::SetScrollX(ImGui::GetScrollX() - ImGui::GetIO().MouseWheel * u(110));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {u(11), 0});
        if (tab == 0) {
            if (!p.loaded) { ImGui::Dummy({0, 0}); ImGui::PopStyleVar(); ImGui::EndChild(); ImGui::PopStyleColor(); return; }
            const float wide = std::min(std::max(u(66) * float(p.loaded->small.w) / float(p.loaded->small.h), u(84)), u(120));
            const std::string family = [&] { const Lens& l = *panel::look(p.v).lens; return l.family.empty() ? l.name : l.family; }();
            std::vector<int> want;
            static std::string scrolled;
            for (int i = 0; i < int(lenses.size()); i++) {
                const float x0 = ImGui::GetCursorPosX() - ImGui::GetScrollX();
                const bool chosen = lenses[size_t(i)].name == family && p.v[idOf("useLens")].x > 0.5;
                if (chosen && scrolled != family) { ImGui::SetScrollX(std::max(0.0f, ImGui::GetCursorPosX() - ImGui::GetWindowWidth() / 2 + wide / 2)); scrolled = family; }
                if (x0 + wide < -u(300) || x0 > ImGui::GetWindowWidth() + u(300)) { ImGui::Dummy({wide, u(86)}); ImGui::SameLine(); continue; }
                if (!lensTextures.count(i) && !lensAsked.count(i)) { want.push_back(i); lensAsked.insert(i); }
                const auto t = lensTextures.find(i);
                if (card(i, t == lensTextures.end() ? Texture() : t->second, lenses[size_t(i)].name, chosen, wide)) {
                    Values v = p.v;
                    choose(v, lenses[size_t(i)].v);
                    v[idOf("useLens")].x = 1;
                    replace(v);
                    scrolled = lenses[size_t(i)].name;
                }
                ImGui::SameLine();
            }
            if (!want.empty() && afterPhoto == current) {
                std::lock_guard<std::mutex> g(m);
                lensPhoto = current;
                lensWork.insert(lensWork.end(), want.begin(), want.end());
                news.notify_all();
            } else for (int i : want) lensAsked.erase(i);
        } else if (tab == 1) {
            ImGui::SetCursorPos({u(4), u(6)});
            if (button("Save This Look", {u(130), u(32)})) { lookName[0] = 0; ImGui::OpenPopup("name"); }
            nameBox();
            ImGui::SameLine();
            if (photos.size() > 1 && button("Use This Look on All Photos", {u(210), u(32)})) spread();
            float x1 = u(4), y1 = u(48);
            std::string gone_;
            for (auto& n : looks) {
                const float w = ImGui::CalcTextSize(n.c_str()).x + u(52);
                if (x1 + w > ImGui::GetWindowWidth() - u(10)) { x1 = u(4); y1 += u(36); }
                ImGui::SetCursorPos({x1, y1});
                ImGui::PushID(n.c_str());
                if (button(n.c_str(), {w - u(26), u(30)})) {
                    Values v;
                    if (memory.load(n, v)) replace(onto(p.v, v));
                }
                ImGui::SetCursorPos({x1 + w - u(25), y1});
                if (button("×", {u(22), u(30)})) gone_ = n;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Delete this look");
                ImGui::PopID();
                x1 += w + u(6);
            }
            if (!gone_.empty()) { memory.remove(gone_); looks = memory.looks(); say("Deleted the look " + gone_ + "."); }
            if (looks.empty()) { ImGui::SetCursorPos({u(4), u(52)}); hint("Save the settings of this photo to use them on others."); }
        } else {
            for (int i = 0; i < int(photos.size()); i++) {
                if (card(i, photos[size_t(i)]->thumb, photos[size_t(i)]->name, i == current, u(100))) select(i);
                ImGui::SameLine();
            }
        }
        ImGui::Dummy({0, 0});
        ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }
    void nameBox() {
        ImGui::SetNextWindowPos({ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y - u(8)}, ImGuiCond_Appearing, {0, 1});
        if (!ImGui::BeginPopup("name")) return;
        ImGui::TextUnformatted("Name of the look");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(u(230));
        const bool enter = ImGui::InputText("##look", lookName, sizeof lookName, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        std::string n = lookName;
        while (!n.empty() && n.back() == ' ') n.pop_back();
        while (!n.empty() && n.front() == ' ') n.erase(0, 1);
        if ((button("Save", {u(70), 0}, true, !n.empty()) || enter) && !n.empty()) {
            say(memory.save(n, photo()->v) ? "Saved the look " + n + "." : "The look couldn't be saved.");
            looks = memory.looks();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    void spread() {
        for (auto& q : photos) if (q.get() != photo()) {
            q->undo.push_back(q->v);
            q->v = q->settled = onto(q->v, photo()->v);
            q->changed = true;
        }
        say("All photos have this look now.");
    }

    // ---------------------------------------------------------------- saving and leaving

    bool anyChanged() const { return std::any_of(photos.begin(), photos.end(), [](auto& p) { return p->changed; }); }

    void save(const fs::path& copy = {}) {
        std::vector<SaveItem> items;
        for (int i = 0; i < int(photos.size()); i++) {
            Photo& p = *photos[size_t(i)];
            if (!p.problem.empty() || (!copy.empty() && i != current)) continue;
            items.push_back({i, p.file, copy.empty() ? p.file : copy, p.loaded, p.v, p.seen, p.changed});
        }
        if (items.empty()) return;
        fullWork.reset(); fullOf = -1;              // room for the work ahead
        cropKey = {};
        leaveAfter = copy.empty();
        saving = true;
        std::lock_guard<std::mutex> g(m);
        saves = items;
        saveDone = 0; saveAll = int(items.size());
        saveOver = false;
        full = {}; fullSerial = -1;
        wish.full = false; sentFull = false;
        lensWork.clear(); lensAsked.clear();
        stop = true;
        news.notify_all();
    }

    void boxes() {
        const ImVec2 c = ImGui::GetMainViewport()->GetCenter();
        const ImGuiWindowFlags plain = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize;
        if (saving && !ImGui::IsPopupOpen("saving")) ImGui::OpenPopup("saving");
        ImGui::SetNextWindowPos(c, ImGuiCond_Always, {0.5f, 0.5f});
        if (ImGui::BeginPopupModal("saving", nullptr, plain)) {
            int done, all;
            { std::lock_guard<std::mutex> g(m); done = saveDone; all = saveAll; }
            ImGui::Dummy({u(260), u(40)});
            spinner(ImGui::GetWindowDrawList(), {ImGui::GetWindowPos().x + ImGui::GetWindowWidth() / 2, ImGui::GetItemRectMin().y + u(20)});
            const std::string s = all > 1 ? "Saving photo " + std::to_string(std::min(done + 1, all)) + " of " + std::to_string(all) : "Saving at full size";
            ImGui::SetCursorPosX((ImGui::GetWindowWidth() - ImGui::CalcTextSize(s.c_str()).x) / 2);
            ImGui::TextUnformatted(s.c_str());
            ImGui::Dummy({0, u(4)});
            ImGui::SetCursorPosX((ImGui::GetWindowWidth() - u(100)) / 2);
            if (button("Stop", {u(100), u(32)})) { std::lock_guard<std::mutex> g(m); stop = true; }
            if (!saving) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (leaving && !ImGui::IsPopupOpen("leave")) ImGui::OpenPopup("leave");
        ImGui::SetNextWindowPos(c, ImGuiCond_Always, {0.5f, 0.5f});
        if (ImGui::BeginPopupModal("leave", nullptr, plain)) {
            ImGui::PushFont(gBold, 0);
            ImGui::TextUnformatted("Close without saving?");
            ImGui::PopFont();
            hint(photos.size() > 1 ? "The photos stay as they were." : "The photo stays as it was.");
            ImGui::Dummy({u(300), u(6)});
            if (button("Keep Editing", {u(146), u(36)})) { leaving = false; ImGui::CloseCurrentPopup(); }
            ImGui::SameLine();
            if (button("Close", {u(146), u(36)}, true)) gone = true;
            ImGui::EndPopup();
        }
    }
    void leave() {
        if (saving) return;
        settle();
        if (anyChanged()) leaving = true;
        else gone = true;
    }

    void welcome(ImVec2 size) {
        const float x = size.x / 2;
        auto line = [&](const char* s, ImFont* f, float px, ImU32 c, float y) {
            const float w = f->CalcTextSizeA(px, FLT_MAX, 0, s).x;
            ImGui::GetWindowDrawList()->AddText(f, px, {x - w / 2, y}, c, s);
        };
        const float y = size.y / 2 - u(150);
        if (icon) ImGui::GetWindowDrawList()->AddImage(icon.t->GetTexRef(), {x - u(44), y - u(30)}, {x + u(44), y + u(58)});
        line(PRODUCT_NAME, gBold, u(28), kText, y + u(76));
        line("In Lightroom Classic: right-click a photo, Edit In, Thorium.", gRegular, u(15), kSoft, y + u(126));
        line("In Capture One: right-click a photo, Edit With, Thorium.", gRegular, u(15), kSoft, y + u(152));
        if (!sys.inLightroom) line("Restart Lightroom Classic once if Thorium isn't in the menu yet.", gRegular, u(13), kSoft, y + u(182));
        ImGui::SetCursorPos({x - u(90), y + u(216)});
        if (sys.open && button("Open Photos", {u(180), u(42)}, true)) openMore(sys.open());
    }

    void openMore(const std::vector<fs::path>& files) {
        const int first = int(photos.size());
        for (auto& f : files) {
            const auto same = std::find_if(photos.begin(), photos.end(), [&](auto& p) { return p->file == f; });
            if (same != photos.end()) { select(int(same - photos.begin())); continue; }
            auto p = std::make_unique<Photo>();
            p->file = f;
            p->name = utf8(f.filename());
            p->v = p->settled = fresh();
            photos.push_back(std::move(p));
        }
        if (int(photos.size()) == first) return;
        if (photos.size() > 1) {
            tab = 2;
            std::lock_guard<std::mutex> g(m);
            for (int i = first ? first : 0; i < int(photos.size()); i++) { thumbFiles[i] = photos[size_t(i)]->file; thumbWork.push_back(i); }
            if (first == 1) { thumbFiles[0] = photos[0]->file; thumbWork.push_back(0); }
            news.notify_all();
        }
        select(first);
    }

    void draw() {
        ImGuiIO& io = ImGui::GetIO();
        densityNow() = io.DisplayFramebufferScale.x > 0 ? io.DisplayFramebufferScale.x : 1;
        bury();
        if (!icon) {
            Pixels p;
            int n;
            if (uint8_t* px = stbi_load_from_memory(reinterpret_cast<const uint8_t*>(kIcon), ICON_SIZE, &p.w, &p.h, &n, 4)) {
                p.rgba.assign(px, px + p.w * p.h * 4);
                stbi_image_free(px);
            }
            put(icon, p);
        }
        take();
        active = false;
        const ImVec2 size = io.DisplaySize;
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(size);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::Begin("Thorium", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImDrawList* d = ImGui::GetWindowDrawList();
        if (!photo()) { welcome(size); boxes(); ImGui::End(); return; }
        const float top = u(44), side = u(364), bottom = u(132), right = size.x - side;
        Photo& p = *photo();

        // the keys
        if (!io.WantTextInput && !saving && !leaving) {
            if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z) || ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Y)) back(true);
            else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z)) back(false);
            if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S) && p.loaded) save();
            if (ImGui::IsKeyPressed(ImGuiKey_Z, false) && !io.KeyCtrl && !io.KeySuper) setZoom(zoom > 0 ? 0.0f : 1.0f);
        }

        view({0, top}, {right, size.y - bottom});

        d->AddRectFilled({0, 0}, {size.x, top}, kPanel);
        d->AddLine({0, top}, {size.x, top}, kLine);
        if (icon) d->AddImage(icon.t->GetTexRef(), {u(18), u(9)}, {u(44), u(35)});
        d->AddText(gBold, u(15), {u(54), u(14)}, kText, PRODUCT_NAME);
        const float nameAt = u(54) + gBold->CalcTextSizeA(u(15), FLT_MAX, 0, PRODUCT_NAME).x + u(12);
        d->PushClipRect({nameAt, 0}, {right - u(330), top}, true);
        d->AddText(gRegular, u(14), {nameAt, u(14.5f)}, kSoft, p.name.c_str());
        d->PopClipRect();
        ImGui::SetCursorPos({right - u(320), u(8)});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {u(6), 0});
        const struct { const char* name; float z; } zooms[] = {{"Fit", 0}, {"100%", 1}, {"200%", 2}};
        for (auto& z : zooms) {
            if (zoom == z.z) ImGui::PushStyleColor(ImGuiCol_Text, kRing);
            const bool hit = button(z.name, {u(52), u(28)});
            if (zoom == z.z) ImGui::PopStyleColor();
            if (hit) {
                const panel::Value at = p.v[idOf("focusPoint")];
                setZoom(z.z, zoom > 0 ? middle : ImVec2(float(at.x), float(1 - at.y)));
            }
            ImGui::SameLine();
        }
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + u(10));
        if (button("Undo", {u(60), u(28)}, false, !p.undo.empty())) back(false);
        ImGui::SameLine();
        if (button("Redo", {u(60), u(28)}, false, !p.redo.empty())) back(true);
        ImGui::PopStyleVar();
        ImGui::SetCursorPos({size.x - u(20) - u(76), u(8)});
        if (button("Reset", {u(76), u(28)}) && p.loaded) replace(startOver());
        if (sys.open) {
            ImGui::SetCursorPos({right + u(20), u(8)});
            if (button("Open", {u(76), u(28)})) openMore(sys.open());
        }

        d->AddRectFilled({0, size.y - bottom}, {right, size.y}, kStrip);
        strip({0, size.y - bottom}, {right, size.y});

        d->AddRectFilled({right, top}, {size.x, size.y}, kPanel);
        d->AddLine({right, top}, {right, size.y}, kLine);
        const float foot = u(112);
        ImGui::SetCursorPos({right + 1, top + 1});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {u(20), 0});
        ImGui::PushStyleColor(ImGuiCol_ChildBg, kPanel);
        ImGui::BeginChild("panel", {side - 1, size.y - top - foot}, ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PopStyleVar();                 // the menus in the panel keep their own
        ImGui::BeginDisabled(!p.loaded);
        controls();
        ImGui::EndDisabled();
        ImGui::EndChild();
        ImGui::PopStyleColor();
        d->AddLine({right, size.y - foot}, {size.x, size.y - foot}, kLine);
        ImGui::SetCursorPos({right + u(20), size.y - foot + u(12)});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {u(12), u(8)});
        const bool ready = p.loaded != nullptr;
        if (button("Save a Copy", {side - u(40), u(30)}, false, ready && bool(sys.saveAs))) {
            const fs::path to = sys.saveAs(p.file.parent_path() / fs::u8path(utf8(p.file.stem()) + " Thorium" + utf8(p.file.extension())));
            if (!to.empty()) save(to);
        }
        ImGui::SetCursorPosX(right + u(20));
        if (button("Cancel", {u(108), u(42)})) leave();
        ImGui::SameLine();
        if (button(photos.size() > 1 ? "Save All" : "Save", {side - u(40) - u(120), u(42)}, true, ready || photos.size() > 1)) save();
        ImGui::PopStyleVar();

        if (ImGui::GetTime() < toastUntil) {
            const float w = std::min(ImGui::CalcTextSize(toast.c_str()).x, right - u(100)) + u(36);
            const ImVec2 t = ImGui::CalcTextSize(toast.c_str(), nullptr, false, w - u(36));
            const float x = (right - w) / 2, y = top + u(16);
            ImDrawList* f = ImGui::GetForegroundDrawList();
            f->AddRectFilled({x, y}, {x + w, y + t.y + u(22)}, IM_COL32(15, 14, 18, 240), u(6));
            f->AddRect({x, y}, {x + w, y + t.y + u(22)}, kAccent, u(6));
            f->AddText(gRegular, ImGui::GetFontSize(), {x + u(18), y + u(11)}, kText, toast.c_str(), nullptr, w - u(36));
        }
        boxes();
        ImGui::End();
        settle();
    }
};

App::App(System s) : in_(new Inside(std::move(s))) {}
App::~App() = default;
void App::open(const std::vector<fs::path>& files) { in_->openMore(files); }
void App::frame() { in_->draw(); }
void App::askToClose() { in_->leave(); }
bool App::done() const { return in_->gone; }
void App::screen(const Bytes& icc) {
    auto s = std::make_shared<Screen>(icc);
    std::lock_guard<std::mutex> g(in_->m);
    in_->display = s;
    in_->sent.clear();
    in_->cropKey = in_->cropBeforeKey = {};
}
bool App::moving() const {
    std::lock_guard<std::mutex> g(in_->m);
    return in_->working == 1 || in_->saving || !in_->dying.empty() || ImGui::GetTime() < in_->toastUntil + 0.1 || (in_->photo() && in_->afterPhoto != in_->current && in_->photo()->problem.empty());
}
std::string App::title() const {
    const Photo* p = in_->photo();
    return p ? p->name + " - " PRODUCT_NAME : PRODUCT_NAME;
}

void App::style(float scale) {
    gScale = scale;
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigErrorRecoveryEnableTooltip = io.ConfigErrorRecoveryEnableDebugLog = false;
    if (!gRegular) {
        ImFontConfig c;
        c.FontDataOwnedByAtlas = false;
        gRegular = io.Fonts->AddFontFromMemoryTTF(const_cast<char*>(kFontRegular), FONT_REGULAR_SIZE, 14, &c);
        gBold = io.Fonts->AddFontFromMemoryTTF(const_cast<char*>(kFontBold), FONT_BOLD_SIZE, 14, &c);
    }
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    s.FontSizeBase = u(14);
    s.FramePadding = {u(11), u(6)};
    s.ItemSpacing = {u(8), u(6)};
    s.ItemInnerSpacing = {u(6), u(6)};
    s.WindowPadding = {u(16), u(14)};
    s.FrameRounding = u(5); s.PopupRounding = u(6); s.WindowRounding = 0; s.ScrollbarRounding = u(4); s.GrabRounding = u(4);
    s.ScrollbarSize = u(9);
    s.FrameBorderSize = 1; s.PopupBorderSize = 1; s.WindowBorderSize = 0;
    s.DisabledAlpha = 0.45f;
    auto col = [&](ImGuiCol i, ImU32 c) { s.Colors[i] = ImGui::ColorConvertU32ToFloat4(c); };
    col(ImGuiCol_WindowBg, kBack); col(ImGuiCol_PopupBg, IM_COL32(28, 27, 33, 252)); col(ImGuiCol_Text, kText); col(ImGuiCol_Border, kLine);
    col(ImGuiCol_FrameBg, kField); col(ImGuiCol_FrameBgHovered, IM_COL32(28, 27, 33, 255)); col(ImGuiCol_FrameBgActive, kField);
    col(ImGuiCol_Button, kField); col(ImGuiCol_ButtonHovered, kField); col(ImGuiCol_ButtonActive, kField);
    col(ImGuiCol_Header, kAccentDark); col(ImGuiCol_HeaderHovered, kButtonOver); col(ImGuiCol_HeaderActive, kAccentDark);
    col(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0)); col(ImGuiCol_ScrollbarGrab, kTrack); col(ImGuiCol_ScrollbarGrabHovered, kSoft); col(ImGuiCol_ScrollbarGrabActive, kSoft);
    col(ImGuiCol_TextSelectedBg, kAccentDark); col(ImGuiCol_ModalWindowDimBg, IM_COL32(0, 0, 0, 150)); col(ImGuiCol_NavCursor, kRing);
}

}  // namespace photo
