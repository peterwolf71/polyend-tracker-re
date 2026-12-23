// [I] Loop Mix screen (not in stock): the crossfader between the loop of the
// project that played and the one opened behind it (app/loop_load.cpp).
#include <cstdio>

#include "app/app.h"
#include "app/project_io.h"
#include "ui/screens.h"

namespace ot {

namespace {
constexpr int kFaderX = 100, kFaderW = 600, kFaderY = 240, kFaderH = 40;
constexpr int kLoopY = 300, kLoopH = 6;   // position in the loop
constexpr int kLoadY = 200;               // progress of the load
constexpr float kDetent = 0.04f, kFine = 0.01f;

void split(Gfx& g, int y, int h, int w, uint32_t left, uint32_t right) {
    if (w > 0) {
        g.rectsBegin(left);
        g.rectsAdd(kFaderX, y, w, h);
        g.rectsEnd();
    }
    if (w < kFaderW) {
        g.rectsBegin(right);
        g.rectsAdd(kFaderX + w, y, kFaderW - w, h);
        g.rectsEnd();
    }
}
}  // namespace

void LoopMixScreen::start(int opt) {
    (void)opt;
    shown_ = 0;
    ui_.bar.clear();
    ui_.bar.set(6, "Stop Loop");
    ui_.bar.set(7, "Drop B");
}

void LoopMixScreen::onEncoder(int d) {
    app_.setLoopFader(app_.looper.fader() + float(d) * (ui_.shift() ? kFine : kDetent));
}

void LoopMixScreen::onButton(uint8_t id, uint8_t st) {
    if (st == kPress && id == btn::F8) {
        app_.dropLoop();
    } else if (st == kPress && id == btn::F7) {
        // Before the new project plays, nothing is left: a Stop for the slaves too.
        const bool alone = !app_.seq.isPlaying();
        if (!alone || app_.loopMixLoading()) app_.cancelLoopLoad();   // the job goes on, under its popup
        if (alone) app_.seq.stop();
    } else {
        Screen::onButton(id, st);
    }
    ui_.dirty();
}

void LoopMixScreen::update(uint32_t now) {
    (void)now;
    App& a = app_;
    if (!a.loopMixing()) {
        if (a.jobOp() != JobOp::Open) ui_.switchTo(kModPattern);   // else once it has loaded (openDone)
        return;
    }
    const uint32_t len = a.looper.loopFrames();
    const uint32_t key = 1u + uint32_t(a.loopLoadState()) + 16u * uint32_t(a.loopDropping()) +
                         32u * (len ? a.looper.loopPosition() / (len / 64u + 1u) : 0u) +
                         2048u * uint32_t(a.loopMixLoading() ? a.jobPercent() : 0);
    if (key != shown_) {
        shown_ = key;
        ui_.dirty();
    }
}

void LoopMixScreen::draw(Gfx& g) {
    App& a = app_;
    const Theme& th = ui_.th();
    const float x = a.looper.fader();
    const bool loading = a.loopMixLoading();
    char t[48];
    std::snprintf(t, sizeof(t), "%d %%", int(x * 100.0f + 0.5f));
    ui_.bar.set(0, "Crossfader", t, a.loopBlends());
    ui_.bar.fill(7, a.loopDropping());
    ui_.drawTitle(g, "Loop Mix");

    g.text(kFaderX, 110, kFontText, th.text, "A  loop", 0);
    g.text(kFaderX, 140, kFontText, th.dim, a.loopProjectName(), 0);
    std::snprintf(t, sizeof(t), "%.1f BPM", double(a.loopTempo()));
    g.text(kFaderX, 170, kFontText, th.dim, t, 0);
    g.text(kFaderX + kFaderW, 110, kFontText, th.text, "B", IDisplay::kOptRightX);
    g.text(kFaderX + kFaderW, 140, kFontText, th.dim, loading ? a.loopNextName() : a.project.name, IDisplay::kOptRightX);
    if (loading) std::snprintf(t, sizeof(t), "Loading %d %%", a.jobPercent());
    else std::snprintf(t, sizeof(t), "%.1f BPM", double(a.seq.effectiveTempo()));
    g.text(kFaderX + kFaderW, 170, kFontText, th.dim, t, IDisplay::kOptRightX);

    split(g, kFaderY, kFaderH, int(x * float(kFaderW)), th.good, th.dim);
    const uint32_t len = a.looper.loopFrames();
    split(g, kLoopY, kLoopH, len ? int(float(a.looper.loopPosition()) / float(len) * float(kFaderW)) : 0, th.text, th.dim);

    const bool mixing = a.loopLoadState() == App::LoopLoad::Mixing;
    const char* s = mixing ? "A and B play. The loop ends at 100 %, or with Drop B"
                           : "B waits: turn the encoder to bring it in, or Drop B";
    if (loading) {
        split(g, kLoadY, kLoopH, a.jobPercent() * kFaderW / 100, th.good, th.dim);
        s = a.loopDropping() || x > 0.0f ? "B starts as soon as it is loaded" : "B loads. The loop plays on";
    } else if (a.loopDropping()) s = "B takes over when the loop starts again";
    else if (!mixing && !a.loopBlends()) s = "Tempos too far apart to mix: Drop B";
    else if (!mixing && a.looper.gliding()) s = "The loop moves to the tempo of B";
    else if (!mixing && x > 0.0f) s = "B starts when the loop starts again";
    g.text(400, 350, kFontText, th.text, s, IDisplay::kOptCenter);
}

}  // namespace ot
