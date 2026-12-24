// [I] Loop Mix screen (not in stock): the crossfader between the loop of the
// project that played and the one opened behind it (app/loop_load.cpp).
#include <cstdio>

#include "app/app.h"
#include "app/project_io.h"
#include "ui/screens.h"

namespace ot {

namespace {
constexpr int kFaderX = 100, kFaderW = 600, kFaderY = 236, kFaderH = 36;
constexpr int kFilterY = 296, kFilterH = 16;
constexpr int kWaveY = 146, kWaveH = 76;
constexpr int kLoadY = 132, kLoadH = 6;   // progress of the load
constexpr int kColumnsPerPass = 6;        // about 4,000 frames read: the load goes on
constexpr float kDetent = 0.04f, kFine = 0.01f;

// The block of pads (0..11) a pad is in, and what it repeats in 1/12 step.
int blockOf(int pad) { return pad % kPadCols / 2 + pad / (2 * kPadCols) * 6; }
constexpr uint8_t kPieces[12] = {96, 48, 24, 12, 6, 3, 64, 32, 16, 8, 4, 2};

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
    filter_ = false;
    pad_ = -1;
    reverse_ = tape_ = false;
    columns_ = 0;
    loudest_ = 0.0f;
    ui_.bar.clear();
    ui_.bar.set(2, "Reverse");
    ui_.bar.set(3, "Tape Stop");
    ui_.bar.set(6, "Stop Loop");
    ui_.bar.set(7, "Drop B");
}

void LoopMixScreen::stop() {
    repeat(-1);
    hold(false, false);
}

void LoopMixScreen::hold(bool reverse, bool tape) {
    if (reverse == reverse_ && tape == tape_) return;
    reverse_ = reverse;
    tape_ = tape;
    app_.setLoopReverse(reverse);
    app_.setLoopTape(tape);
    ui_.dirty();
}

void LoopMixScreen::repeat(int pad) {
    if (pad == pad_) return;
    pad_ = int8_t(pad);
    app_.setLoopStutter(pad < 0 ? 0 : kPieces[blockOf(pad)]);
    ui_.dirty();
}

bool LoopMixScreen::repeats(int pad) const { return app_.loopHasPiece(kPieces[blockOf(pad)]); }

// The last pad pressed counts; update() sees it released, also where the
// release does not reach the screen (a popup).
void LoopMixScreen::onPad(uint8_t pad, uint8_t state) {
    if (state == kPress && repeats(pad)) repeat(pad);
    else if (state == kRelease) app_.previewOff(pad);   // a note held since another screen
}

void LoopMixScreen::padLeds(uint8_t* levels) {
    const uint8_t dim = app_.cfg.padDim(), full = app_.cfg.padFull();
    for (int p = 0; p < kPadCount; ++p) {
        const int b = blockOf(p);
        if (!repeats(p)) continue;
        // Neighbours differ, so the blocks can be told apart.
        levels[p] = pad_ >= 0 && blockOf(pad_) == b ? full : (b + b / 6) & 1 ? uint8_t(dim / 2) : dim;
    }
}

void LoopMixScreen::onEncoder(int d) {
    const float by = float(d) * (ui_.shift() ? kFine : kDetent);
    if (filter_) app_.setLoopFilter(app_.looper.filter() + by);
    else app_.setLoopFader(app_.looper.fader() + by);
}

void LoopMixScreen::onButton(uint8_t id, uint8_t st) {
    if (st == kPress && id == btn::F8) {
        app_.dropLoop();
    } else if (st == kPress && id == btn::F7) {
        // Before the new project plays, nothing is left: a Stop for the slaves too.
        const bool alone = !app_.seq.isPlaying();
        if (!alone || app_.loopMixLoading()) app_.cancelLoopLoad();   // the job goes on, under its popup
        if (alone) app_.seq.stop();
    } else if (st == kPress && (id == btn::F1 || id == btn::F2)) {
        if (filter_ && id == btn::F2) app_.setLoopFilter(0.0f);
        filter_ = id == btn::F2;
    } else if (st == kPress && id == btn::F5) {
        app_.setLoopKeepsTempo(!app_.loopKeepsTempo());
    } else if (id == btn::F3 || id == btn::F4) {   // released: update()
        if (st == kPress) hold(reverse_ || id == btn::F3, tape_ || id == btn::F4);
    } else {
        Screen::onButton(id, st);
    }
    ui_.dirty();
}

// The loop's level, a few columns a pass. The average, not the peak: under a
// limiter the peaks are all alike, while the average shows the kicks.
void LoopMixScreen::measure() {
    const uint32_t len = app_.looper.loopFrames();
    if (columns_ >= kColumns || !len) return;
    for (int i = 0; i < kColumnsPerPass && columns_ < kColumns; ++i, ++columns_) {
        const uint32_t from = uint32_t(uint64_t(len) * columns_ / kColumns);
        const uint32_t to = uint32_t(uint64_t(len) * (columns_ + 1u) / kColumns);
        const float v = app_.looper.level(from, to - from);
        if (v > loudest_) {
            for (int k = 0; k < columns_; ++k) wave_[k] = uint8_t(float(wave_[k]) * loudest_ / v);
            loudest_ = v;
        }
        wave_[columns_] = loudest_ > 0.0f ? uint8_t(v / loudest_ * 255.0f) : 0;
    }
    ui_.dirty();
}

// Played, to come, and the piece a pad repeats: one colour each. A second line
// where the loop is heard under Reverse or Tape Stop.
void LoopMixScreen::drawWave(Gfx& g) const {
    const TransitionLooper& l = app_.looper;
    const Theme& th = ui_.th();
    const uint32_t len = l.loopFrames();
    if (!len) return;
    const auto column = [len](uint32_t frame) { return int(uint64_t(frame) * kColumns / len); };
    const int now = column(l.loopPosition());
    const bool piece = l.stuttering();
    const int from = piece ? column(l.pieceStart()) : 0, to = piece ? column(l.pieceStart() + l.pieceFrames()) : 0;
    const auto colour = [&](int k) { return piece && k >= from && (k < to || k == from) ? 2 : k < now ? 1 : 0; };
    const uint32_t colours[3] = {th.dim, th.text, th.good};
    constexpr int kPitch = kFaderW / kColumns;
    for (int c = 0; c < 3; ++c) {
        g.rectsBegin(colours[c]);
        for (int k = 0; k < columns_; ++k) {
            if (colour(k) != c) continue;
            const int h = 2 + wave_[k] * (kWaveH - 2) / 255;
            g.rectsAdd(kFaderX + k * kPitch, kWaveY + (kWaveH - h) / 2, kPitch - 1, h);
        }
        g.rectsEnd();
    }
    g.fill(kFaderX + now * kPitch, kWaveY - 4, 2, kWaveH + 8, th.text);
    if (l.reversed() || l.taped()) g.fill(kFaderX + column(l.heardPosition()) * kPitch, kWaveY - 4, 2, kWaveH + 8, th.good);
}

void LoopMixScreen::update(uint32_t now) {
    (void)now;
    App& a = app_;
    if (pad_ >= 0 && !ui_.padDown(pad_)) {
        int held = kPadCount - 1;   // another one still down?
        while (held >= 0 && !(ui_.padDown(held) && repeats(held))) --held;
        repeat(held);
    }
    hold(reverse_ && ui_.isDown(btn::F3), tape_ && ui_.isDown(btn::F4));
    if (!a.loopMixing()) {
        if (a.jobOp() != JobOp::Open) ui_.switchTo(kModPattern);   // else once it has loaded (openDone)
        return;
    }
    measure();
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
    const float f = a.looper.filter();
    if (f == 0.0f) {
        std::snprintf(t, sizeof(t), "Off");
    } else {
        const float hz = loopFilterHz(f);
        std::snprintf(t, sizeof(t), hz < 1000.0f ? "%s %.0f" : "%s %.1fk", f < 0.0f ? "Low" : "High",
                      double(hz < 1000.0f ? hz : hz * 0.001f));
    }
    ui_.bar.set(1, "Filter", t);
    const bool mixing = a.loopLoadState() == App::LoopLoad::Mixing;
    ui_.bar.set(4, "Keep BPM", a.loopKeepsTempo() ? "On" : "Off", !mixing);
    ui_.bar.highlightOnly(filter_ ? 1 : 0);
    ui_.bar.fill(2, reverse_);
    ui_.bar.fill(3, tape_);
    ui_.bar.fill(7, a.loopDropping());
    ui_.drawTitle(g, "Loop Mix");

    g.text(kFaderX, 48, kFontText, th.text, "A  loop", 0);
    g.text(kFaderX, 74, kFontText, th.dim, a.loopProjectName(), 0);
    std::snprintf(t, sizeof(t), "%.1f BPM", double(a.loopTempo()));
    g.text(kFaderX, 100, kFontText, th.dim, t, 0);
    g.text(kFaderX + kFaderW, 48, kFontText, th.text, "B", IDisplay::kOptRightX);
    g.text(kFaderX + kFaderW, 74, kFontText, th.dim, loading ? a.loopNextName() : a.project.name, IDisplay::kOptRightX);
    if (loading) std::snprintf(t, sizeof(t), "Loading %d %%", a.jobPercent());
    else std::snprintf(t, sizeof(t), "%.1f BPM", double(a.seq.effectiveTempo()));
    g.text(kFaderX + kFaderW, 100, kFontText, th.dim, t, IDisplay::kOptRightX);

    split(g, kFaderY, kFaderH, int(x * float(kFaderW)), th.good, th.dim);
    // The filter from its centre: low-pass to the left, high-pass to the right.
    const int mid = kFaderX + kFaderW / 2, to = mid + int(f * float(kFaderW / 2));
    split(g, kFilterY, kFilterH, 0, th.dim, th.dim);
    if (to != mid) g.fill(to < mid ? to : mid, kFilterY, to < mid ? mid - to : to - mid, kFilterH, th.good);
    g.fill(mid - 1, kFilterY - 4, 2, kFilterH + 8, th.text);
    const int y = filter_ ? kFilterY : kFaderY, h = filter_ ? kFilterH : kFaderH;
    wg::focusFrame(g, th, kFaderX - 8, y - 8, kFaderX + kFaderW + 7, y + h + 7);
    drawWave(g);

    const char* s = mixing ? "A and B play. The loop ends at 100 %, or with Drop B"
                           : "B waits: bring it in with the crossfader, or Drop B";
    if (loading) {
        split(g, kLoadY, kLoadH, a.jobPercent() * kFaderW / 100, th.good, th.dim);
        s = a.loopDropping() || x > 0.0f ? "B starts as soon as it is loaded" : "B loads. The loop plays on";
    } else if (a.loopDropping()) s = "B takes over when the loop starts again";
    else if (!mixing && !a.loopBlends()) s = "Tempos too far apart to mix: Drop B, or Keep BPM";
    else if (!mixing && a.looper.gliding() && a.looper.rate() != 1.0f)
        s = a.loopKeepsTempo() ? "The loop moves back to its tempo" : "The loop moves to the tempo of B";
    else if (!mixing && x > 0.0f) s = "B starts when the loop starts again";
    g.text(400, 344, kFontText, th.text, s, IDisplay::kOptCenter);
    if (pad_ >= 0) {
        const int b = blockOf(pad_);
        std::snprintf(t, sizeof(t), "Repeat 1/%d%s", 2 << (b % 6), b < 6 ? "" : " triplet");
        g.text(400, 384, kFontText, th.good, t, IDisplay::kOptCenter);
    } else {
        g.text(400, 384, kFontSmall, th.dim, "Hold a pad to repeat: 1/2 to 1/64, triplets below", IDisplay::kOptCenter);
    }
}

}  // namespace ot
