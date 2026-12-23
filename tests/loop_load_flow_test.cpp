// [I] Loop Load end to end: freeze at the pattern end, load behind the loop, start the
// new project at the loop wrap, with no MIDI Stop / Start in between.
#include "test.h"
#include "ui_fakes.h"

#include <algorithm>
#include <cmath>

using namespace ot;

namespace {
int count(const std::vector<uint8_t>& v, uint8_t b) { return int(std::count(v.begin(), v.end(), b)); }
// Audio blocks with the main loop in between, until `pred` or `blocks` passed.
template <typename P>
bool runUntil(Harness& h, int blocks, P pred) {
    for (int i = 0; i < blocks; ++i) {
        if (pred()) return true;
        h.audio.pump(1);
        h.run(10);
    }
    return pred();
}
void setup(Harness& h) {
    App& a = *h.app;
    CHECK(a.saveProjectAs("Target"));
    CHECK(a.saveProjectAs("Current"));
    a.cfg.loopLoad = 1;
    a.cfg.clockOut = 1;
    a.cfg.transportOut = 1;
    a.applySequencerSettings();
    a.applyStreamOption();
}
}  // namespace

TEST(loop_load_needs_a_playing_pattern_and_the_option) {
    Harness h;
    App& a = *h.app;
    CHECK(a.saveProjectAs("Target"));
    a.seq.play(0);
    CHECK(!a.startLoopLoad("Projects", "Target"));   // option off
    a.seq.stop();
    a.cfg.loopLoad = 1;
    a.applyStreamOption();
    CHECK(!a.startLoopLoad("Projects", "Target"));   // stopped
    a.seq.play(0);
    CHECK(!a.startLoopLoad("Projects", "Missing"));
    CHECK(a.startLoopLoad("Projects", "Target"));
    CHECK(a.loopLoadState() == App::LoopLoad::Armed);
    a.seq.stop();
    h.audio.pump(1);
    CHECK(a.loopLoadState() == App::LoopLoad::Off);
}

TEST(loop_load_right_after_play_waits_for_a_whole_pattern) {
    Harness h;
    App& a = *h.app;
    setup(h);
    a.seq.play(0);
    h.audio.pump(4);
    CHECK(a.startLoopLoad("Projects", "Target"));
    const float pattern = float(a.pattern().tracks[0].lastStep + 1) * loopStepFrames(a.seq.effectiveTempo());
    CHECK(pattern < float(a.looper.maxLoopFrames()));
    CHECK(runUntil(h, 8000, [&] { return a.looper.frozen(); }));
    CHECK(float(a.looper.loopFrames()) >= pattern - 1.0f);
}

// The new project starts where the loop wraps, so the loop must end with the
// pattern's last step, whatever the bar length and the step of the request.
TEST(loop_load_freezes_at_the_pattern_end_not_at_a_bar) {
    for (int barNum : {0, 3}) {   // bars of 4 and 16 steps
        Harness h;
        App& a = *h.app;
        setup(h);
        a.cfg.tsNum = uint8_t(barNum);
        a.seq.play(0);
        h.audio.pump(1);
        CHECK(a.pattern().tracks[0].lastStep >= 31);
        const float pattern = float(a.pattern().tracks[0].lastStep + 1) * loopStepFrames(a.seq.effectiveTempo());
        h.audio.pump(int(2.5f * pattern / 128.0f));
        CHECK(runUntil(h, 4000, [&] { return a.seq.step(0) == 9; }));
        CHECK(a.startLoopLoad("Projects", "Target"));
        // Audio only: the main loop would stop the sequencer (back to step 0).
        for (int i = 0; i < 4000 && !a.looper.frozen(); ++i) h.audio.pump(1);
        CHECK(a.looper.frozen());
        CHECK(a.seq.isPlaying());
        CHECK(a.seq.step(0) == 0 || a.seq.step(0) == a.pattern().tracks[0].lastStep);
    }
}

TEST(loop_load_plays_the_loop_then_starts_the_new_project) {
    Harness h;
    App& a = *h.app;
    setup(h);
    h.midi.sent.clear();
    a.seq.play(0);
    h.audio.pump(200);
    CHECK(a.startLoopLoad("Projects", "Target"));
    CHECK(runUntil(h, 4000, [&] { return a.looper.frozen(); }));
    CHECK(runUntil(h, 4000, [&] { return a.loopLoadState() == App::LoopLoad::Off; }));
    CHECK(!a.looper.frozen());
    CHECK(a.seq.isPlaying());
    CHECK_STR(a.project.name, "Target");
    CHECK(!a.seq.isSongMode());
    CHECK_EQ(count(h.midi.sent, 0xFA), 1);   // only the first Play
    CHECK_EQ(count(h.midi.sent, 0xFC), 0);
    CHECK(count(h.midi.sent, 0xF8) > 48);
    a.seq.stop();
    CHECK_EQ(count(h.midi.sent, 0xFC), 1);   // the transport is released
}

TEST(stop_ends_a_loop_that_is_held) {
    Harness h;
    App& a = *h.app;
    setup(h);
    a.seq.play(0);
    h.audio.pump(200);
    CHECK(a.startLoopLoad("Projects", "Target"));
    CHECK(runUntil(h, 4000, [&] { return a.loopLoadState() == App::LoopLoad::Dropping; }));
    a.seq.stop();
    h.run(10);
    CHECK(a.loopLoadState() == App::LoopLoad::Off);
    CHECK(!a.looper.frozen());
}

namespace {
// A project that passes the checks and fails to load.
void badProject(App& a) {
    a.fs().mkdir("Projects/Bad");
    IStorage::Handle f = a.fs().open("Projects/Bad/project.mt", IStorage::kWrite);
    CHECK(f >= 0);
    CHECK_EQ(a.fs().write(f, "nope", 4), 4);
    a.fs().close(f);
}
}  // namespace

TEST(a_failed_open_holds_the_loop_and_play_sends_start) {
    Harness h;
    App& a = *h.app;
    setup(h);
    badProject(a);
    a.seq.play(0);
    h.audio.pump(200);
    CHECK(a.startLoopLoad("Projects", "Bad"));
    CHECK(runUntil(h, 4000, [&] { return a.loopLoadState() == App::LoopLoad::Holding; }));
    CHECK(a.looper.frozen());
    h.midi.sent.clear();
    a.seq.play(0);
    CHECK_EQ(count(h.midi.sent, 0xFA), 1);
    h.audio.pump(1);
    CHECK(a.loopLoadState() == App::LoopLoad::Off);
    CHECK(!a.looper.frozen());
}

TEST(new_project_while_a_loop_waits_does_not_start_playing) {
    Harness h;
    App& a = *h.app;
    setup(h);
    a.seq.play(0);
    h.audio.pump(200);
    CHECK(a.startLoopLoad("Projects", "Target"));
    CHECK(runUntil(h, 4000, [&] { return a.loopLoadState() == App::LoopLoad::Dropping; }));
    h.midi.sent.clear();
    CHECK(a.newProject());
    CHECK_EQ(count(h.midi.sent, 0xFC), 1);
    h.audio.pump(4000);
    CHECK(!a.seq.isPlaying());
    CHECK(a.loopLoadState() == App::LoopLoad::Off);
}

TEST(open_browser_labels_with_the_option_off_and_on) {
    for (int on = 0; on < 2; ++on) {
        Harness h;
        App& a = *h.app;
        CHECK(a.saveProjectAs("Target"));
        a.cfg.loopLoad = uint8_t(on);
        a.applyStreamOption();
        h.tap(btn::File);
        h.tap(btn::F2);
        CHECK_STR(a.ui.bar.label[7].top, "Open");
        CHECK_STR(a.ui.bar.label[5].top, on ? "Loop Load" : "");
    }
}

namespace {
// Loop Load from Song mode into a Target whose playlist starts with `first`.
void songTransition(Harness& h, uint8_t first) {
    App& a = *h.app;
    a.project.playlist[0] = first;
    a.project.playlist[1] = first ? 1 : 0;
    setup(h);   // saves Target, then Current: the same project under both names
    a.project.playlist[0] = 1;
    a.project.playlist[1] = 2;
    a.seq.playSong(0);
    h.audio.pump(200);
    CHECK(a.startLoopLoad("Projects", "Target"));
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Off; }));
    CHECK_STR(a.project.name, "Target");
    CHECK(a.seq.isPlaying());
}
}  // namespace

TEST(from_song_mode_the_new_song_starts_at_its_first_pattern) {
    Harness h;
    App& a = *h.app;
    songTransition(h, 3);
    CHECK(a.seq.isSongMode());
    CHECK_EQ(a.seq.songPosition(), 0);
    CHECK_EQ(a.patternNumber(), 3);
    CHECK(!a.unsavedChanges());   // no "Save the changes?" at the next one
    CHECK(runUntil(h, 4000, [&] { return a.seq.songPosition() == 1; }));
    CHECK_EQ(a.patternNumber(), 1);
}

TEST(from_song_mode_a_project_without_a_song_plays_its_pattern) {
    Harness h;
    songTransition(h, 0);
    CHECK(!h.app->seq.isSongMode());
}

// Patterns of 32 and 16 steps: the loop is the one that just ended, though the
// Song has moved on to the other when it freezes.
TEST(in_a_song_the_loop_is_the_pattern_that_just_played) {
    for (int pos = 0; pos < 2; ++pos) {
        Harness h;
        App& a = *h.app;
        for (int num = 2; num >= 1; --num) {
            a.selectPattern(num);
            for (auto& t : a.pattern().tracks) t.lastStep = num == 1 ? 31 : 15;
            a.patternEdited();
        }
        a.project.playlist[0] = 1;
        a.project.playlist[1] = 2;
        setup(h);
        a.seq.playSong(0);
        h.audio.pump(3000);   // more than one round
        CHECK(runUntil(h, 4000, [&] { return a.seq.songPosition() == pos && a.seq.step(0) == 9; }));
        CHECK(a.startLoopLoad("Projects", "Target"));
        for (int i = 0; i < 4000 && !a.looper.frozen(); ++i) h.audio.pump(1);
        const float want = float(pos == 0 ? 32 : 16) * loopStepFrames(a.seq.effectiveTempo());
        CHECK(a.looper.frozen());
        CHECK_EQ(a.seq.songPosition(), 1 - pos);
        CHECK(std::fabs(float(a.looper.loopFrames()) - want) <= 1.0f);
    }
}
