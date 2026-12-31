#include "darkroom.h"

#include <algorithm>

#include "depth.h"
#include "gpu.h"
#include "log.h"

namespace photo {

struct Darkroom::Inside {
    std::mutex m;
    std::shared_ptr<Backend> card, processor = makeCpuBackend();
    std::unique_ptr<Workspace> onCard, onProcessor;

    void lose(const std::string& why) {
        logLine(why);
        onCard.reset();
    }
};

Darkroom::Darkroom() : in_(new Inside) {
    try { in_->card = findGraphicsCard(); } catch (const std::exception& e) { logLine(e.what()); }
    if (in_->card) in_->card->band = 1 << 20;
    in_->processor->band = 1 << 20;
}
Darkroom::~Darkroom() = default;

bool Darkroom::fast() const { return in_->card != nullptr; }
std::string Darkroom::device() { return in_->card ? in_->card->name() : in_->processor->name(); }

panel::Look Darkroom::lookOf(const panel::Values& v, bool quick) {
    panel::Look l = panel::look(v);
    l.settings.transfer = 3;                             // what Work holds
    l.settings.draft = quick;
    l.settings.best = !quick;
    l.settings.mBreathe = 0;                             // the picture growing while the focus moves: only film shows that
    l.smoothing = 0;
    return l;
}

std::shared_ptr<const Depths> Darkroom::depths(const Work& small) {
    std::lock_guard<std::mutex> g(in_->m);
    const std::string why = depth::problem();
    if (!why.empty()) { logLine(why); return nullptr; }
    try {
        int w, h;
        depth::inputSize(small.w, small.h, false, w, h);
        if (!in_->onProcessor) in_->onProcessor = std::make_unique<Workspace>(in_->processor);
        Workspace& ws = *in_->onProcessor;               // so every computer sees the same depths
        in_->processor->stop = nullptr;
        Settings s;
        s.transfer = 3;
        std::vector<float> tiny;
        shrinkForDepth(ws, s, small.w, small.h, {const_cast<float*>(small.rgba.data()), small.w}, w, h, 1.0f, tiny);
        const depth::MapPtr map = depth::estimate(tiny, w, h);
        auto d = std::make_shared<Depths>();
        d->w = map->w; d->h = map->h;
        d->rgba = depth::stabilise(map, {}, 0);
        return d;
    } catch (const std::exception& e) {
        logLine(e.what());
        return nullptr;
    }
}

bool Darkroom::run(const panel::Look& look, const Work& from, const Depths* depth, Work& to, const std::atomic<bool>* stop, Found* seen) {
    std::lock_guard<std::mutex> g(in_->m);
    const int w = from.w, h = from.h;
    const size_t bytes = size_t(w) * size_t(h) * 16;
    if (isUntouched(look.settings)) {
        if (&to != &from) to = from;
        return true;
    }
    const bool large = size_t(w) * size_t(h) > (8 << 20);
    auto on = [&](std::unique_ptr<Workspace>& ws, const std::shared_ptr<Backend>& b) {
        if (!ws) ws = std::make_unique<Workspace>(b);
        b->stop = stop;
        const bool here = b == in_->processor;           // no copies needed
        DepthMap map;
        if (depth && look.depth) {
            map.w = map.stride = depth->w; map.h = depth->h;
            map.buf = ws->get(S_DEPTH, depth->rgba.size() * 4);
            b->upload(map.buf, depth->rgba.data(), depth->rgba.size() * 4);
        }
        Work apart;
        Image in{const_cast<float*>(from.rgba.data()), w}, out;
        if (here) {
            Work& o = &to == &from ? apart : to;
            o.w = w; o.h = h;
            o.rgba.resize(bytes / 4);
            out = {o.rgba.data(), w};
        } else {
            in = {ws->get(S_HOSTIN, bytes), w};
            out = {ws->get(S_HOSTOUT, bytes), w};
            b->upload(in.buf, from.rgba.data(), bytes);
        }
        renderLens(*ws, *look.lens, look.settings, w, h, in, out, map.buf ? &map : nullptr, seen);
        if (!here) {
            to.w = w; to.h = h;
            to.rgba.resize(bytes / 4);
            b->download(to.rgba.data(), out.buf, bytes);
        } else if (&to == &from) to = std::move(apart);
        b->stop = nullptr;
        if (large) ws.reset();                           // gigabytes that the other apps may want
    };
    if (in_->card) try {
        on(in_->onCard, in_->card);
        return !stop || !*stop;
    } catch (const std::exception& e) {
        in_->card->stop = nullptr;
        in_->lose(e.what());                             // out of memory, most likely: the processor has more
        if (!large) in_->card = nullptr;                 // it can't do even this one
    }
    on(in_->onProcessor, in_->processor);
    return !stop || !*stop;
}

}  // namespace photo
