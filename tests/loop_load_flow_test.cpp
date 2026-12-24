// [I] Loop Load end to end: freeze at the pattern end, load behind the loop, start the
// new project at the loop wrap, with no MIDI Stop / Start in between.
#include "test.h"
#include "ui_fakes.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>

#include "app/project_fields.h"
#include "formats/wav.h"
#include "ui/screens.h"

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
        CHECK_STR(a.ui.bar.label[4].top, on ? "Loop Mix" : "");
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

namespace {
// Loop Mix from a project at `from` BPM until "Target" (at `to` BPM) waits.
void mixTo(Harness& h, float from, float to) {
    App& a = *h.app;
    a.project.setTempo(to);
    CHECK(a.saveProjectAs("Target"));
    a.project.setTempo(from);
    CHECK(a.saveProjectAs("Current"));
    a.cfg.loopLoad = 1;
    a.cfg.clockOut = 1;
    a.cfg.transportOut = 1;
    a.applySequencerSettings();
    a.applyStreamOption();
    a.seq.play(0);
    h.audio.pump(200);
    h.midi.sent.clear();
    CHECK(a.startLoopLoad("Projects", "Target", nullptr, nullptr, true));
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Ready; }));
    CHECK_STR(a.project.name, "Target");
    CHECK_STR(a.loopProjectName(), "Current");
}
}  // namespace

TEST(loop_mix_waits_for_the_player) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 124.0f, 132.0f);
    CHECK(runUntil(h, 2000, [&] { return !a.looper.gliding(); }));
    CHECK(runUntil(h, 4000, [&] { return a.looper.atStart(); }));
    h.midi.sent.clear();
    for (int pass = 0; pass < 3; ++pass) {
        h.audio.pump(1);
        CHECK(runUntil(h, 4000, [&] { return a.looper.atStart(); }));
    }
    const int steps = int(float(a.looper.loopFrames()) / loopStepFrames(124.0f) + 0.5f);
    CHECK_EQ(count(h.midi.sent, 0xF8), 3 * 6 * steps);
    CHECK(a.loopLoadState() == App::LoopLoad::Ready);
    CHECK(!a.seq.isPlaying());
    CHECK(a.loopBlends());
    CHECK(std::fabs(a.loopTempo() - 132.0f) < 0.01f);
}

TEST(the_crossfader_starts_the_new_project_with_the_loop) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 124.0f, 132.0f);
    CHECK(runUntil(h, 2000, [&] { return !a.looper.gliding(); }));
    CHECK(runUntil(h, 2000, [&] { return a.looper.atStart(); }));
    CHECK(runUntil(h, 2000, [&] { return !a.looper.atStart(); }));
    a.setLoopFader(0.4f);
    CHECK(a.loopLoadState() == App::LoopLoad::Ready);   // not before the loop starts again
    int blocks = 0;
    for (; blocks < 4000 && a.loopLoadState() == App::LoopLoad::Ready; ++blocks) h.audio.pump(1);
    CHECK(a.loopLoadState() == App::LoopLoad::Mixing);
    CHECK(a.seq.isPlaying());
    CHECK(a.looper.frozen());
    // One block after its start, to the frame.
    CHECK_EQ(a.looper.loopPosition(), uint32_t(128.0f * 132.0f / 124.0f));
    CHECK_EQ(count(h.midi.sent, 0xFA), 0);
    CHECK_EQ(count(h.midi.sent, 0xFC), 0);
    // Both stay together: after ten passes the loop starts with the pattern.
    const float step = loopStepFrames(132.0f);
    const float loopSteps = float(a.looper.loopFrames()) / loopStepFrames(124.0f);
    const int tenPasses = int(10.0f * loopSteps * step / 128.0f);
    h.audio.pump(tenPasses - 8);
    CHECK(!a.looper.atStart());
    int at = 0;
    for (; at < 16 && !a.looper.atStart(); ++at) h.audio.pump(1);
    CHECK(at >= 5 && at <= 9);
}

TEST(the_loop_ends_at_its_end_with_the_crossfader_on_b) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 124.0f, 132.0f);
    a.setLoopFader(0.5f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    a.setLoopFader(1.0f);
    h.audio.pump(100);
    CHECK(a.loopLoadState() == App::LoopLoad::Mixing);   // still time to come back
    a.setLoopFader(0.9f);
    h.audio.pump(4000);
    CHECK(a.loopLoadState() == App::LoopLoad::Mixing);
    a.setLoopFader(1.0f);
    CHECK(runUntil(h, 4000, [&] { return a.loopLoadState() == App::LoopLoad::Off; }));
    CHECK(a.seq.isPlaying());
    CHECK(!a.looper.frozen());
    h.audio.pump(4);
    CHECK(a.looper.recorded() > 0u);   // ready for the next one
    CHECK_EQ(count(h.midi.sent, 0xFC), 0);
}

TEST(drop_b_replaces_the_loop_before_and_during_the_mix) {
    for (int mixing = 0; mixing < 2; ++mixing) {
        Harness h;
        App& a = *h.app;
        mixTo(h, 124.0f, 132.0f);
        if (mixing) {
            a.setLoopFader(0.3f);
            CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
            h.audio.pump(20);
            h.run(10);
        }
        a.dropLoop();
        h.audio.pump(1);
        CHECK(a.looper.frozen());   // it plays to its end
        CHECK(runUntil(h, 4000, [&] { return a.loopLoadState() == App::LoopLoad::Off; }));
        CHECK(a.seq.isPlaying());
        CHECK_EQ(count(h.midi.sent, 0xFA), 0);
        CHECK_EQ(count(h.midi.sent, 0xFC), 0);
    }
}

TEST(play_on_any_screen_drops_b_while_it_waits) {
    for (int module : {int(kModPattern), int(kModPerformance), int(kModSong), int(kModInstrument), int(kModLoopMix)}) {
        Harness h;
        App& a = *h.app;
        mixTo(h, 124.0f, 132.0f);
        CHECK(runUntil(h, 4000, [&] { return a.looper.loopPosition() > a.looper.loopFrames() / 4 &&
                                             a.looper.loopPosition() < a.looper.loopFrames() / 2; }));
        a.ui.switchTo(module);
        h.tap(btn::Play);
        h.audio.pump(1);
        CHECK(!a.seq.isPlaying());
        CHECK(a.looper.frozen());
        CHECK(runUntil(h, 4000, [&] { return a.seq.isPlaying(); }));
        CHECK(a.loopLoadState() == App::LoopLoad::Off);
        CHECK_EQ(count(h.midi.sent, 0xFA), 0);
        a.seq.stop();
        a.seq.play(0);
        CHECK(a.seq.isPlaying());   // unlocked again
    }
}

TEST(a_preview_does_not_end_the_loop_that_waits) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 124.0f, 132.0f);
    a.seq.playSelection(0, 0, 0, 0, false);
    a.seq.record();
    h.audio.pump(4);
    CHECK(a.loopLoadState() == App::LoopLoad::Ready);
    CHECK(a.looper.frozen());
    CHECK(!a.seq.isPlaying());
    CHECK_EQ(count(h.midi.sent, 0xFC), 0);
}

TEST(the_loop_follows_a_tempo_edited_while_b_waits) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 100.0f, 140.0f);
    CHECK(!a.loopBlends());
    a.project.setTempo(105.0f);
    h.audio.pump(1);
    CHECK(a.loopBlends());
    CHECK(a.looper.gliding());
    CHECK(runUntil(h, 4000, [&] { return !a.looper.gliding(); }));
    CHECK(std::fabs(a.loopTempo() - 105.0f) < 0.01f);
    a.project.setTempo(160.0f);
    h.audio.pump(1);
    CHECK(!a.loopBlends());
    CHECK(runUntil(h, 4000, [&] { return !a.looper.gliding(); }));
    CHECK(std::fabs(a.loopTempo() - 100.0f) < 0.01f);
}

// The loop as it was, the new project at its tempo and in step with it; then, once the loop
// has ended, a glide to its own over 16 steps. MIDI clocks all along, without a jump.
TEST(keep_bpm_holds_b_at_the_tempo_of_a_until_the_loop_ends) {
    Harness h;
    App& a = *h.app;
    a.setLoopKeepsTempo(true);
    mixTo(h, 124.0f, 132.0f);
    h.audio.pump(2);
    CHECK(!a.looper.gliding());   // nothing to wait for
    CHECK(std::fabs(a.loopTempo() - 124.0f) < 0.001f);
    CHECK(std::fabs(a.seq.effectiveTempo() - 124.0f) < 0.001f);
    a.setLoopFader(0.5f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    for (int pass = 0; pass < 3; ++pass) {
        h.audio.pump(1);
        CHECK(std::fabs(a.looper.rate() - 1.0f) < 1.0e-5f);
        CHECK(runUntil(h, 4000, [&] { return a.looper.atStart(); }));
        CHECK_EQ(a.seq.step(0), 0);
    }
    CHECK(a.loopKeepsTempo());
    a.setLoopKeepsTempo(false);   // settled by now
    CHECK(a.loopKeepsTempo());
    a.setLoopFader(1.0f);
    CHECK(runUntil(h, 4000, [&] { return a.loopLoadState() == App::LoopLoad::Off; }));
    CHECK(std::fabs(a.seq.effectiveTempo() - 124.0f) < 0.1f);
    float was = a.seq.effectiveTempo(), most = 0.0f;
    int blocks = 0, since = 0, shortest = 1000, longest = 0, clocks = 0;
    size_t seen = h.midi.sent.size();
    for (; blocks < 4000 && a.seq.effectiveTempo() != 132.0f; ++blocks) {
        h.audio.pump(1);
        most = std::max(most, std::fabs(a.seq.effectiveTempo() - was));
        CHECK(a.seq.effectiveTempo() >= was);
        was = a.seq.effectiveTempo();
        ++since;
        if (h.midi.sent.size() == seen) continue;
        CHECK_EQ(h.midi.sent.size() - seen, size_t(1));
        seen = h.midi.sent.size();
        if (clocks++) {
            shortest = std::min(shortest, since);
            longest = std::max(longest, since);
        }
        since = 0;
    }
    CHECK(std::fabs(float(blocks) * 128.0f - 16.0f * loopStepFrames(124.0f)) < 3.0f * 128.0f);
    CHECK(most < 0.02f);
    CHECK(shortest >= 6 && longest <= 8);
    CHECK_EQ(a.project.tempo(), 132.0f);
    CHECK(a.seq.isPlaying());
}

TEST(keep_bpm_drop_b_starts_at_the_tempo_of_a_too) {
    Harness h;
    App& a = *h.app;
    a.setLoopKeepsTempo(true);
    mixTo(h, 124.0f, 132.0f);
    a.dropLoop();
    CHECK(runUntil(h, 4000, [&] { return a.seq.isPlaying(); }));
    CHECK(std::fabs(a.seq.effectiveTempo() - 124.0f) < 0.1f);
    h.audio.pump(100);
    CHECK(a.seq.effectiveTempo() > 125.0f && a.seq.effectiveTempo() < 131.0f);
    h.audio.pump(900);
    CHECK_EQ(a.seq.effectiveTempo(), 132.0f);
}

// 150 BPM set by a step of a project at 132, held at 124: 140.9. The loop goes along.
TEST(keep_bpm_follows_a_tempo_fx_in_proportion) {
    Harness h;
    App& a = *h.app;
    a.setLoopKeepsTempo(true);
    mixTo(h, 124.0f, 132.0f);
    a.pattern().tracks[0].steps[4].fx[0].type = 15;
    a.pattern().tracks[0].steps[4].fx[0].value = 75;
    a.patternEdited();
    a.setLoopFader(0.5f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    CHECK(runUntil(h, 4000, [&] { return a.seq.tempoOverrideActive(); }));
    h.audio.pump(2);
    CHECK(std::fabs(a.seq.effectiveTempo() - 150.0f * 124.0f / 132.0f) < 0.01f);
    CHECK(std::fabs(a.loopTempo() - 150.0f * 124.0f / 132.0f) < 0.01f);
    a.cancelLoopLoad();
    h.audio.pump(1000);
    CHECK(runUntil(h, 4000, [&] { return a.seq.tempoOverrideActive(); }));
    CHECK_EQ(a.seq.effectiveTempo(), 150.0f);
}

TEST(stop_puts_b_back_at_its_own_tempo) {
    for (bool mixing : {true, false}) {   // stopped under the loop, and in the glide after it
        Harness h;
        App& a = *h.app;
        a.setLoopKeepsTempo(true);
        mixTo(h, 124.0f, 132.0f);
        a.setLoopFader(0.5f);
        CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
        if (!mixing) a.cancelLoopLoad();
        h.audio.pump(50);
        CHECK(a.seq.effectiveTempo() < 131.0f);
        a.togglePlay(false);
        h.audio.pump(3);
        CHECK(!a.seq.isPlaying());
        CHECK_EQ(a.seq.effectiveTempo(), 132.0f);
    }
}

// Each change of a delay's time is a jump in its echoes: one for the glide, not one a block.
TEST(a_synced_delay_moves_once_after_the_glide) {
    Harness h;
    App& a = *h.app;
    a.setLoopKeepsTempo(true);
    a.project.setU8(0x11E, 0x40 | 6);
    mixTo(h, 124.0f, 132.0f);
    a.setLoopFader(0.5f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    h.audio.pump(20);
    const uint32_t before = a.engine.delayTime();
    CHECK_EQ(before, audio::delayTimeSamples(audio::delaySyncMs(a.seq.effectiveTempo(), 6)));   // in time with the mix
    a.cancelLoopLoad();
    int moves = 0;
    uint32_t was = before;
    for (int i = 0; i < 1000; ++i) {
        h.audio.pump(1);
        moves += a.engine.delayTime() != was;
        was = a.engine.delayTime();
    }
    CHECK_EQ(moves, 1);
    CHECK_EQ(was, audio::delayTimeSamples(audio::delaySyncMs(132.0f, 6)));
    CHECK(was != before);
    a.project.setTempo(140.0f);   // a tempo set by hand moves it at once, as ever
    h.audio.pump(2);
    CHECK(a.engine.delayTime() != was);
}

// Clock in changed while B waits, with nothing on the cable: a tempo of 0 to scale from.
TEST(keep_bpm_leaves_an_external_clock_alone) {
    Harness h;
    App& a = *h.app;
    a.setLoopKeepsTempo(true);
    mixTo(h, 124.0f, 132.0f);
    a.cfg.clockIn = 1;
    a.applySequencerSettings();
    h.audio.pump(800);
    CHECK_EQ(a.seq.effectiveTempo(), 0.0f);
    CHECK_EQ(a.seq.tempoScale(), 1.0f);
    a.setLoopFader(0.5f);
    h.audio.pump(int(2 * a.looper.loopFrames() / 128));
    CHECK(a.loopLoadState() == App::LoopLoad::Ready);
    if (a.seq.tempoScale() != 1.0f) return;   // back on the internal clock it would not end
    a.cfg.clockIn = 0;
    a.applySequencerSettings();
    h.audio.pump(10);
    CHECK(std::fabs(a.seq.effectiveTempo() - 124.0f) < 0.001f);
    // A clock that comes in during the mix is followed as it is; a render has the project's tempo.
    a.setLoopFader(0.5f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    a.seq.setRendering(true);
    CHECK_EQ(a.seq.effectiveTempo(), 132.0f);
    a.seq.setRendering(false);
    CHECK(a.seq.effectiveTempo() < 125.0f);
    a.cfg.clockIn = 1;
    a.applySequencerSettings();
    CHECK_EQ(a.seq.effectiveTempo(), a.seq.externalTempo());
}

// While B waits, either way, with the loop going along. Any two tempos mix with it on.
TEST(keep_bpm_can_change_while_b_waits) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 100.0f, 140.0f);
    CHECK(!a.loopBlends());
    a.setLoopKeepsTempo(true);
    h.audio.pump(2);
    CHECK(a.loopBlends());
    CHECK(std::fabs(a.seq.effectiveTempo() - 100.0f) < 0.001f);
    a.setLoopFader(0.3f);
    a.setLoopKeepsTempo(false);
    h.audio.pump(1);
    CHECK(!a.loopBlends());
    CHECK(a.looper.fader() == 0.0f);
    CHECK_EQ(a.seq.effectiveTempo(), 140.0f);
    a.project.setTempo(108.0f);
    h.audio.pump(1);
    CHECK(runUntil(h, 4000, [&] { return !a.looper.gliding(); }));
    CHECK(std::fabs(a.loopTempo() - 108.0f) < 0.01f);
    a.setLoopKeepsTempo(true);
    h.audio.pump(1);
    CHECK(a.looper.gliding());   // back, not at once
    a.setLoopFader(0.5f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    CHECK(std::fabs(a.loopTempo() - 100.0f) < 0.001f);
}

// Asked for in the glide after the last one: a loop has one tempo, so it waits for a whole
// pattern at B's own.
TEST(the_next_loop_waits_for_the_end_of_the_glide) {
    Harness h;
    App& a = *h.app;
    a.setLoopKeepsTempo(true);
    mixTo(h, 124.0f, 132.0f);
    const uint32_t steps = uint32_t(a.pattern().tracks[0].lastStep) + 1u;
    a.dropLoop();
    CHECK(runUntil(h, 4000, [&] { return a.loopLoadState() == App::LoopLoad::Off; }));
    h.audio.pump(50);
    CHECK_EQ(a.looper.recorded(), 0u);
    CHECK(a.startLoopLoad("Projects", "Current", nullptr, nullptr, true));
    for (int i = 0; i < 12000 && !a.looper.frozen(); ++i) h.audio.pump(1);
    CHECK(a.looper.frozen());
    CHECK_EQ(a.seq.effectiveTempo(), 132.0f);
    CHECK_EQ(a.looper.loopFrames(), uint32_t(std::lround(float(steps) * loopStepFrames(132.0f))));
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Ready; }));
    h.audio.pump(2);
    CHECK(std::fabs(a.seq.effectiveTempo() - 132.0f) < 0.001f);   // Current is at 124
    CHECK_EQ(a.project.tempo(), 124.0f);
}

// The main loop may take a while to stop the old project behind the loop.
TEST(no_midi_clock_is_sent_twice_when_the_loop_takes_over) {
    for (int late = 0; late < 16; ++late) {
        Harness h;
        App& a = *h.app;
        setup(h);
        a.seq.play(0);
        h.audio.pump(200);
        CHECK(a.startLoopLoad("Projects", "Target"));
        for (int i = 0; i < 4000 && !a.looper.frozen(); ++i) h.audio.pump(1);
        size_t seen = h.midi.sent.size();
        const int period = int(loopStepFrames(a.loopTempo()) / 6.0f / 128.0f);
        int since = 0, clocks = 0;
        for (int b = 0; b < 120; ++b) {
            if (b == late) h.run(0);
            h.audio.pump(1);
            ++since;
            if (h.midi.sent.size() == seen) continue;
            CHECK_EQ(h.midi.sent.size() - seen, size_t(1));
            seen = h.midi.sent.size();
            if (clocks++) CHECK(since >= period && since <= period + 1);
            since = 0;
        }
        CHECK(clocks > 10);
    }
}

TEST(stop_ends_the_loop_and_the_new_project) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 124.0f, 132.0f);
    a.setLoopFader(0.5f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    h.audio.pump(20);
    a.togglePlay(false);
    CHECK_EQ(count(h.midi.sent, 0xFC), 1);
    h.audio.pump(2);
    CHECK(a.loopLoadState() == App::LoopLoad::Off);
    CHECK(!a.looper.frozen());
}

TEST(tempos_too_far_apart_only_drop) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 100.0f, 140.0f);
    CHECK(!a.loopBlends());
    a.setLoopFader(0.5f);
    h.audio.pump(int(2 * a.looper.loopFrames() / 128));
    CHECK(a.loopLoadState() == App::LoopLoad::Ready);
    CHECK(std::fabs(a.loopTempo() - 100.0f) < 0.01f);
    a.dropLoop();
    CHECK(runUntil(h, 4000, [&] { return a.loopLoadState() == App::LoopLoad::Off; }));
    CHECK(a.seq.isPlaying());
}

// 24 clocks a beat from the loop, through the glide and into the new project.
TEST(the_midi_clock_follows_the_loop_without_a_jump) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 124.0f, 132.0f);
    a.setLoopFader(0.5f);
    size_t seen = h.midi.sent.size();
    int since = 0, shortest = 1000, longest = 0, clocks = 0, mixed = 0;
    for (int b = 0; b < 12000 && mixed < 400; ++b) {
        h.audio.pump(1);
        ++since;
        mixed += a.loopLoadState() == App::LoopLoad::Mixing;
        if (h.midi.sent.size() == seen) continue;
        CHECK_EQ(h.midi.sent.size() - seen, size_t(1));
        seen = h.midi.sent.size();
        if (clocks++) {
            shortest = std::min(shortest, since);
            longest = std::max(longest, since);
        }
        since = 0;
    }
    CHECK_EQ(mixed, 400);
    // 60 / 124 / 24 s is 6.95 blocks, 60 / 132 / 24 s is 6.53.
    CHECK(shortest >= 6);
    CHECK(longest <= 8);
}

TEST(the_master_eq_changes_with_the_project_that_plays) {
    Harness h;
    App& a = *h.app;
    a.project.setF32(pf::kEqGain, 0.5f);
    mixTo(h, 124.0f, 132.0f);   // the same EQ in both
    a.project.setF32(pf::kEqGain, -0.5f);
    h.run(50);
    CHECK_EQ(h.audio.dspEq[0], 0.5f);
    a.setLoopFader(0.5f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    h.run(50);
    CHECK_EQ(h.audio.dspEq[0], -0.5f);
}

TEST(the_loop_mix_screen_opens_with_b_and_leaves_with_the_loop) {
    Harness h;
    App& a = *h.app;
    a.project.setTempo(132.0f);
    setup(h);
    a.seq.play(0);
    h.audio.pump(200);
    h.tap(btn::File);
    h.tap(btn::F2);
    FileScreen& f = *static_cast<FileScreen*>(a.ui.screen(kModFile));
    while (f.cursor < f.count && std::string(f.entries[f.cursor]) != "Target") ++f.cursor;
    h.tap(btn::F5);
    CHECK(a.loopLoadState() == App::LoopLoad::Armed);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Ready; }));
    h.run(20);
    CHECK(a.ui.active() == kModLoopMix);
    CHECK_STR(a.ui.bar.label[7].top, "Drop B");
    a.ui.screen(kModLoopMix)->onEncoder(5);
    CHECK(std::fabs(a.looper.fader() - 0.2f) < 0.001f);
    h.tap(btn::Pattern);
    CHECK(a.ui.active() == kModPattern);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    h.tap(btn::File);   // the way back while the loop plays
    CHECK(a.ui.active() == kModLoopMix);
    h.tap(btn::F7);     // Stop Loop: the new project goes on
    h.audio.pump(1);
    h.run(20);
    CHECK(a.loopLoadState() == App::LoopLoad::Off);
    CHECK(a.seq.isPlaying());
    CHECK(a.ui.active() == kModPattern);
    h.tap(btn::File);
    CHECK(a.ui.active() == kModFile);
}

namespace {
// Loop Mix asked for in the Open browser, up to the load, which then takes a while.
void browseAndMix(Harness& h, const char* name, uint8_t key = btn::F5) {
    App& a = *h.app;
    setup(h);
    CHECK(a.openProject("Projects", "Current"));   // the option cleared the samples: reloaded, as Config does
    const std::string pats = std::string("Projects/") + name + "/patterns/pattern_";
    const std::vector<uint8_t> first = h.fs.files.at(pats + "01.mtp");
    for (int i = 10; i < 90; ++i) h.fs.files[pats + std::to_string(i) + ".mtp"] = first;
    h.fs.readLatencyClockMs = &h.clock.ms;
    h.fs.readLatencyMs = 20;
    a.seq.play(0);
    h.audio.pump(200);
    h.tap(btn::File);
    h.tap(btn::F2);
    h.run(10);
    FileScreen& f = *static_cast<FileScreen*>(a.ui.screen(kModFile));
    while (f.cursor < f.count && std::string(f.entries[f.cursor]) != name) ++f.cursor;
    CHECK(f.cursor < f.count);
    h.tap(key);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Loading; }));
    CHECK(a.jobBusy());
}
bool shows(Harness& h, const char* s) {
    h.app->ui.render();
    for (auto& l : h.disp.last)
        if (l.find(s) != std::string::npos) return true;
    return false;
}
}  // namespace

TEST(the_loop_mix_screen_can_be_played_while_b_loads) {
    Harness h;
    App& a = *h.app;
    browseAndMix(h, "Target");
    CHECK(a.ui.active() == kModLoopMix);
    CHECK(!a.ui.progressOpen());
    CHECK(shows(h, "Loading "));
    CHECK(shows(h, "Target"));
    h.enc(5);
    h.run(0);
    CHECK(a.jobBusy());
    CHECK(std::fabs(a.looper.fader() - 0.2f) < 0.001f);
    // No other screen: the project is half there.
    for (uint8_t key : {btn::Pattern, btn::File, btn::Config, btn::Rec, btn::Delete}) h.tap(key);
    h.run(0);
    CHECK(a.jobBusy());
    CHECK(a.ui.active() == kModLoopMix);
    CHECK(!a.editMode);
    // B then comes in by itself, at the crossfader's place.
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    CHECK(a.ui.active() == kModLoopMix);
    CHECK_STR(a.project.name, "Target");
    CHECK(std::fabs(a.looper.fader() - 0.2f) < 0.001f);
    h.tap(btn::Pattern);
    h.run(0);
    CHECK(a.ui.active() == kModPattern);
}

TEST(f1_and_f2_choose_what_the_encoder_turns) {
    Harness h;
    App& a = *h.app;
    browseAndMix(h, "Target");
    h.tap(btn::F2);
    h.enc(-5);
    h.run(0);
    CHECK(a.jobBusy());   // already while it loads
    CHECK(std::fabs(a.looper.filter() + 0.2f) < 0.001f);
    CHECK(a.looper.fader() == 0.0f);
    CHECK(a.ui.bar.label[1].highlight);
    h.enc(5);
    h.run(0);
    CHECK(a.looper.filter() == 0.0f);   // the centre exactly
    h.enc(3);
    h.tap(btn::F2);   // again: off
    CHECK(a.looper.filter() == 0.0f);
    h.enc(3);
    h.tap(btn::F1);
    h.enc(5);
    h.run(0);
    CHECK(std::fabs(a.looper.filter() - 0.12f) < 0.001f);
    CHECK(std::fabs(a.looper.fader() - 0.2f) < 0.001f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    CHECK(std::fabs(a.looper.filter() - 0.12f) < 0.001f);   // it stays on
}

namespace {
// One block of audio: its first sample.
float heard(Harness& h) {
    int16_t out[256];
    h.audio.fn(out, 128, h.audio.ctx);
    return float(out[0]);
}
}  // namespace

TEST(pads_repeat_the_loop_and_let_it_go_where_it_would_be) {
    Harness h, ref;
    for (Harness* p : {&h, &ref}) {
        App& a = *p->app;
        browseAndMix(*p, "Target");
        CHECK(runUntil(*p, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Ready && !a.looper.gliding(); }));
    }
    App& a = *h.app;
    CHECK_EQ(a.looper.loopPosition(), ref.app->looper.loopPosition());
    // The lights: neighbours differ, the one held is full.
    CHECK(h.leds.level[0] > 0 && h.leds.level[0] == h.leds.level[13]);
    CHECK(h.leds.level[0] != h.leds.level[2] && h.leds.level[0] != h.leds.level[24]);
    const auto both = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
            h.audio.pump(1);
            ref.audio.pump(1);
        }
    };
    h.push(InputEvent::kPadDown, 18);   // 1/16
    h.run(0);
    both(3);
    CHECK(a.looper.stuttering());
    CHECK(h.leds.level[19] == h.leds.level[18] && h.leds.level[19] > h.leds.level[0]);
    h.push(InputEvent::kPadDown, 46);   // 1/64 triplet on top of it: the last one counts
    h.run(0);
    both(30);
    h.push(InputEvent::kPadUp, 46);     // back to the one still held
    h.run(0);
    both(30);
    CHECK(a.looper.stuttering());
    CHECK_EQ(a.looper.loopPosition(), ref.app->looper.loopPosition());
    h.push(InputEvent::kPadUp, 18);
    h.run(0);
    both(3);
    CHECK(!a.looper.stuttering());
    for (int i = 0; i < 200; ++i) CHECK_EQ(heard(h), heard(ref));
}

// Held through the start of the new project: it starts with the loop all the same.
TEST(a_stutter_does_not_move_the_start_of_b) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 124.0f, 132.0f);
    a.ui.switchTo(kModLoopMix);
    CHECK(runUntil(h, 2000, [&] { return !a.looper.gliding(); }));
    CHECK(runUntil(h, 4000, [&] { return a.looper.loopPosition() > a.looper.loopFrames() / 2; }));
    h.push(InputEvent::kPadDown, 4);
    a.setLoopFader(0.4f);
    h.run(0);
    int blocks = 0;
    for (; blocks < 4000 && a.loopLoadState() == App::LoopLoad::Ready; ++blocks) h.audio.pump(1);
    CHECK(a.loopLoadState() == App::LoopLoad::Mixing);
    CHECK_EQ(a.looper.loopPosition(), uint32_t(128.0f * 132.0f / 124.0f));
    CHECK(a.looper.stuttering());
    h.tap(btn::Pattern);   // the pad then plays on that screen: no repeat goes on unseen
    h.run(0);
    h.audio.pump(3);
    CHECK(!a.looper.stuttering());
}

// Next to one left alone: the loop runs on under the effect, and so do its MIDI clock and,
// where it starts over, the start of the new project.
TEST(reverse_and_tape_stop_are_held_and_move_nothing_else) {
    for (uint8_t key : {btn::F3, btn::F4}) for (int pad : {-1, 18}) {
        const int label = key - btn::F1;
        Harness h, ref;
        for (Harness* p : {&h, &ref}) {
            browseAndMix(*p, "Target");
            p->midi.sent.clear();
        }
        App& a = *h.app;
        const auto on = [&] { return key == btn::F3 ? a.looper.reversed() : a.looper.taped(); };
        const auto both = [&](int blocks) {
            for (int i = 0; i < blocks; ++i) {
                for (Harness* p : {&h, &ref}) {
                    p->audio.pump(1);
                    p->run(10);
                }
                CHECK_EQ(a.looper.loopPosition(), ref.app->looper.loopPosition());
                CHECK_EQ(h.midi.sent.size(), ref.midi.sent.size());
                CHECK(a.loopLoadState() == ref.app->loopLoadState());
            }
        };
        CHECK_STR(a.ui.bar.label[label].top, key == btn::F3 ? "Reverse" : "Tape Stop");
        h.down(key);
        if (pad >= 0) h.push(InputEvent::kPadDown, uint8_t(pad));
        ref.run(pad >= 0 ? 40 : 20);
        both(4);
        CHECK(a.jobBusy());   // already while it loads
        CHECK(on());
        CHECK(a.looper.stuttering() == (pad >= 0));
        CHECK(a.ui.bar.label[label].fill);
        h.enc(5);
        ref.enc(5);
        for (int i = 0; i < 8000 && a.loopLoadState() != App::LoopLoad::Mixing; ++i) both(1);
        CHECK(a.loopLoadState() == App::LoopLoad::Mixing);   // B came in, under it
        CHECK(on());
        both(200);
        h.up(key);
        if (pad >= 0) h.push(InputEvent::kPadUp, uint8_t(pad));
        ref.run(pad >= 0 ? 40 : 20);
        both(3);
        CHECK(!on());
        CHECK(!a.ui.bar.label[label].fill);
        for (int i = 0; i < 200; ++i) CHECK_EQ(heard(h), heard(ref));
    }
}

// What the screen asks for: the nearest step to turn on, half a bar to stop.
TEST(reverse_turns_on_a_step_and_the_tape_stops_in_eight) {
    Harness h;
    App& a = *h.app;
    const float steps = float(a.pattern().tracks[0].lastStep + 1);
    browseAndMix(h, "Target");
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Ready && !a.looper.gliding(); }));
    const float len = float(a.looper.loopFrames()), step = len / steps;
    for (int i = 0; i < 6; ++i) {   // here and there in the step
        h.audio.pump(10 * i + 7);
        const float at = float(a.looper.loopPosition());
        h.down(btn::F3);
        h.audio.pump(2);
        // The place it turned on, in half steps of the loop.
        const float turn = float(a.looper.heardPosition()) + float(a.looper.loopPosition());
        CHECK(std::fabs(std::remainder(turn, step)) < 4.0f);
        CHECK(std::fabs(std::remainder(turn - 2.0f * at, len)) < step / 2.0f + 4.0f);
        h.up(btn::F3);
        h.audio.pump(2);
    }
    h.down(btn::F4);
    h.audio.pump(1);
    int blocks = 1;
    for (uint32_t was = 0; blocks < 4000 && was != a.looper.heardPosition(); ++blocks) {
        was = a.looper.heardPosition();
        h.audio.pump(1);
    }
    CHECK(std::fabs(float(blocks) * 128.0f - 8.0f * step) < 0.03f * 8.0f * step);
}

TEST(held_together_one_is_let_go_and_the_loop_still_ends) {
    for (uint8_t end : {btn::F7, btn::F8}) {
        Harness h;
        App& a = *h.app;
        browseAndMix(h, "Target");
        h.enc(5);
        CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
        const auto lines = [&] {   // full height, over the loop's level
            a.ui.render();
            int n = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            for (size_t i = 0; i + 1 < h.disp.last.size(); ++i)
                n += std::sscanf(h.disp.last[i].c_str(), "VERTEX %d %d", &x0, &y0) == 2 &&
                     std::sscanf(h.disp.last[i + 1].c_str(), "VERTEX %d %d", &x1, &y1) == 2 && x1 - x0 <= 2 &&
                     y0 == 142 && y1 >= 225;
            return n;
        };
        CHECK_EQ(lines(), 1);
        h.down(btn::F3);
        h.down(btn::F4);
        h.audio.pump(100);
        h.run(10);
        CHECK(a.looper.reversed() && a.looper.taped());
        CHECK_EQ(lines(), 2);
        h.up(btn::F3);
        h.audio.pump(3);
        CHECK(!a.looper.reversed() && a.looper.taped());
        h.tap(end);
        CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Off; }));
        h.audio.pump(1);
        CHECK(!a.looper.frozen() && !a.looper.taped());
        CHECK(a.seq.isPlaying());
        CHECK_STR(a.project.name, "Target");
    }
}

TEST(f5_keeps_the_tempo_from_the_load_on) {
    Harness h;
    App& a = *h.app;
    browseAndMix(h, "Target");
    h.run(0);
    a.ui.render();
    CHECK_STR(a.ui.bar.label[4].top, "Keep BPM");
    CHECK_STR(a.ui.bar.label[4].bottom, "Off");
    h.tap(btn::F5);
    CHECK(a.jobBusy());
    CHECK(a.loopKeepsTempo());
    a.ui.render();
    CHECK_STR(a.ui.bar.label[4].bottom, "On");
    CHECK(a.ui.bar.label[4].enabled);
    h.tap(btn::F5);
    CHECK(!a.loopKeepsTempo());
    h.tap(btn::F5);
    h.enc(5);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    h.tap(btn::F5);
    CHECK(a.loopKeepsTempo());   // settled
    a.ui.render();
    CHECK(!a.ui.bar.label[4].enabled);
    h.tap(btn::F7);
    h.audio.pump(2);
    CHECK(a.loopLoadState() == App::LoopLoad::Off);
    CHECK(a.loopKeepsTempo());   // for the next one too
}

TEST(held_effects_end_with_the_screen_and_with_a_failed_load) {
    Harness h;
    App& a = *h.app;
    browseAndMix(h, "Target");
    h.down(btn::F3);
    h.down(btn::F4);
    h.audio.pump(3);
    CHECK(a.looper.reversed() && a.looper.taped());
    a.abortJob();
    h.run(10);
    h.audio.pump(3);
    CHECK(a.ui.active() == kModFile);
    CHECK(a.looper.frozen());
    CHECK(!a.looper.reversed() && !a.looper.taped());
    h.up(btn::F3);
    h.up(btn::F4);
    FileScreen& f = *static_cast<FileScreen*>(a.ui.screen(kModFile));
    for (f.cursor = 0; std::string(f.entries[f.cursor]) != "Target";) ++f.cursor;
    h.tap(btn::F5);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Ready; }));
    h.down(btn::F3);
    h.down(btn::F4);
    h.audio.pump(3);
    CHECK(a.looper.reversed() && a.looper.taped());
    h.tap(btn::Pattern);
    h.audio.pump(3);
    CHECK(a.ui.active() == kModPattern);
    CHECK(!a.looper.reversed() && !a.looper.taped());
}

// Bars of the loop's level on the screen: x -> height.
namespace {
std::map<int, int> bars(Harness& h) {
    h.app->ui.render();
    std::map<int, int> out;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    for (size_t i = 0; i + 1 < h.disp.last.size(); ++i)
        if (std::sscanf(h.disp.last[i].c_str(), "VERTEX %d %d", &x0, &y0) == 2 &&
            std::sscanf(h.disp.last[i + 1].c_str(), "VERTEX %d %d", &x1, &y1) == 2) {
            if (y0 >= 140 && y1 <= 224 && x1 - x0 >= 2 && x1 - x0 <= 4 && y0 + y1 >= 364 && y0 + y1 <= 370) out[x0] = y1 - y0;
            ++i;
        }
    return out;
}
}  // namespace

// A quiet note at the start, one four times louder in the middle.
TEST(the_screen_draws_the_level_of_the_loop) {
    Harness h;
    App& a = *h.app;
    const int half = (a.pattern().tracks[0].lastStep + 1) / 2;
    for (int n = 0; n < 2; ++n) {
        std::vector<int16_t> tone(6000);
        for (size_t i = 0; i < tone.size(); ++i) tone[i] = int16_t((i % 100 < 50 ? 1 : -1) * (n ? 12000 : 3000));
        std::vector<uint8_t> wav(tone.size() * 2 + 64);
        wav.resize(wavEncode(tone.data(), uint32_t(tone.size()), 1, wav.data(), wav.size()));
        h.fs.files["tone.wav"] = wav;
        CHECK(a.importSample("tone.wav", n));
        Step& s = a.pattern().tracks[0].steps[n * half];
        s.note = 60;
        s.instrument = uint8_t(n);
    }
    a.patternEdited();
    browseAndMix(h, "Target");
    h.run(300);
    CHECK(a.jobBusy());   // measured while it loads, without holding it up
    const std::map<int, int> b = bars(h);
    CHECK(b.size() >= 148 && b.size() <= 150);
    int loud = 0, quiet = 0;
    for (auto& [x, height] : b) {
        loud += height > 60;
        quiet += x < 200 && height > 12;
        CHECK(height <= (x < 396 ? 28 : x < 500 ? 80 : 12));
    }
    CHECK(loud >= 3);
    CHECK(quiet >= 3);
}

TEST(a_note_held_from_another_screen_ends_with_its_pad) {
    Harness h;
    App& a = *h.app;
    std::vector<int16_t> tone(20000, 9000);
    std::vector<uint8_t> wav(tone.size() * 2 + 64);
    wav.resize(wavEncode(tone.data(), uint32_t(tone.size()), 1, wav.data(), wav.size()));
    h.fs.files["tone.wav"] = wav;
    CHECK(a.importSample("tone.wav", 0));
    a.setCurrentInstrument(0);
    mixTo(h, 124.0f, 132.0f);
    a.setLoopFader(0.5f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Mixing; }));
    a.ui.switchTo(kModInstrument);
    h.push(InputEvent::kPadDown, 20);
    h.run(10);
    CHECK(a.auditionTrack(20) >= 0);
    h.tap(btn::File);
    CHECK(a.ui.active() == kModLoopMix);
    h.push(InputEvent::kPadUp, 20);
    h.run(10);
    CHECK_EQ(a.auditionTrack(20), -1);
}

TEST(drop_b_while_it_loads_starts_it_once_loaded) {
    for (uint8_t key : {btn::F8, btn::Play}) {
        Harness h;
        App& a = *h.app;
        browseAndMix(h, "Target");
        h.midi.sent.clear();
        h.tap(key);
        h.run(0);
        CHECK(a.jobBusy());
        CHECK(a.loopDropping());
        CHECK(a.looper.frozen());
        CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Off; }));
        CHECK(a.seq.isPlaying());
        CHECK_STR(a.project.name, "Target");
        CHECK_EQ(count(h.midi.sent, 0xFA), 0);
        CHECK_EQ(count(h.midi.sent, 0xFC), 0);
        h.run(20);
        CHECK(a.ui.active() == kModPattern);
    }
}

TEST(stop_loop_while_b_loads_leaves_the_load_under_its_popup) {
    Harness h;
    App& a = *h.app;
    browseAndMix(h, "Target");
    h.midi.sent.clear();
    h.tap(btn::F7);
    h.run(0);
    CHECK(a.loopLoadState() == App::LoopLoad::Off);
    CHECK(a.jobBusy());
    CHECK(a.ui.progressOpen());
    CHECK_EQ(count(h.midi.sent, 0xFC), 1);
    CHECK(runUntil(h, 8000, [&] { return !a.jobBusy(); }));
    CHECK(!a.looper.frozen());
    CHECK(!a.ui.progressOpen());
    CHECK(!a.seq.isPlaying());
    CHECK_STR(a.project.name, "Target");
    CHECK(a.ui.active() == kModPattern);
}

TEST(a_failed_loop_mix_goes_back_to_the_list) {
    Harness h;
    App& a = *h.app;
    badProject(a);
    a.cfg.loopLoad = 1;
    a.seq.stop();
    setup(h);
    a.seq.play(0);
    h.audio.pump(200);
    h.tap(btn::File);
    h.tap(btn::F2);
    h.run(10);
    FileScreen& f = *static_cast<FileScreen*>(a.ui.screen(kModFile));
    while (f.cursor < f.count && std::string(f.entries[f.cursor]) != "Bad") ++f.cursor;
    h.tap(btn::F5);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Holding; }));
    h.run(20);
    CHECK(a.ui.active() == kModFile);
    CHECK_EQ(f.state, 1);
    CHECK(a.looper.frozen());
    // Another one, behind the same loop.
    for (f.cursor = 0; std::string(f.entries[f.cursor]) != "Target";) ++f.cursor;
    h.tap(btn::F5);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Ready; }));
    CHECK(a.ui.active() == kModLoopMix);
    CHECK(a.looper.fader() == 0.0f);
}

// The load breaks off with the controls turned: the loop that holds has no screen, and the
// next project must not come in by itself.
TEST(a_load_that_breaks_off_resets_the_controls) {
    Harness h;
    App& a = *h.app;
    browseAndMix(h, "Target");
    h.enc(5);
    h.tap(btn::F2);
    h.enc(-20);
    h.push(InputEvent::kPadDown, 6);
    h.run(0);
    h.audio.pump(2);
    CHECK(a.looper.fader() > 0.0f && a.looper.filter() < 0.0f && a.looper.stuttering());
    CHECK(a.jobBusy());
    a.abortJob();
    CHECK(a.loopLoadState() == App::LoopLoad::Holding);
    h.run(10);
    h.audio.pump(3);
    CHECK(a.ui.active() == kModFile);
    CHECK(a.looper.frozen());
    CHECK(a.looper.fader() == 0.0f);
    CHECK(a.looper.filter() == 0.0f);
    CHECK(!a.looper.stuttering());
    h.push(InputEvent::kPadUp, 6);
    FileScreen& f = *static_cast<FileScreen*>(a.ui.screen(kModFile));
    for (f.cursor = 0; std::string(f.entries[f.cursor]) != "Target";) ++f.cursor;
    h.tap(btn::F5);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Ready; }));
    h.audio.pump(int(2 * a.looper.loopFrames() / 128));
    CHECK(a.loopLoadState() == App::LoopLoad::Ready);   // B waits
}

// Half a bar of an 8-step pattern is all of it: nothing to repeat, so no light and no text.
TEST(a_pad_with_nothing_to_repeat_does_nothing) {
    Harness h;
    App& a = *h.app;
    for (auto& t : a.pattern().tracks) t.lastStep = 7;
    a.patternEdited();
    browseAndMix(h, "Target");
    h.run(10);
    CHECK_EQ(h.leds.level[0], 0);
    CHECK(h.leds.level[2] > 0);
    h.push(InputEvent::kPadDown, 4);   // 1/8
    h.push(InputEvent::kPadDown, 0);   // 1/2 over it
    h.run(0);
    h.audio.pump(3);
    CHECK(a.looper.stuttering());
    CHECK(shows(h, "Repeat 1/8"));
    h.push(InputEvent::kPadUp, 4);
    h.run(0);
    h.audio.pump(3);
    CHECK(!a.looper.stuttering());
    CHECK(!shows(h, "Repeat 1/"));
}

TEST(loop_load_keeps_its_popup) {
    Harness h;
    App& a = *h.app;
    browseAndMix(h, "Target", btn::F6);
    h.run(0);
    CHECK(a.jobBusy());
    CHECK(a.ui.progressOpen());
    CHECK(a.ui.active() == kModFile);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Off; }));
    CHECK(a.seq.isPlaying());
    CHECK(a.ui.active() == kModPattern);
}

TEST(a_crossfader_turned_for_a_tempo_too_far_goes_back) {
    Harness h;
    App& a = *h.app;
    a.project.setTempo(140.0f);
    CHECK(a.saveProjectAs("Fast"));
    a.project.setTempo(100.0f);
    browseAndMix(h, "Fast");
    h.enc(5);
    h.run(0);
    CHECK(a.looper.fader() > 0.0f);
    CHECK(runUntil(h, 8000, [&] { return a.loopLoadState() == App::LoopLoad::Ready; }));
    h.audio.pump(1);
    CHECK(!a.loopBlends());
    CHECK(a.looper.fader() == 0.0f);
}

TEST(stop_loop_before_b_plays_stops_the_slaves_too) {
    Harness h;
    App& a = *h.app;
    mixTo(h, 124.0f, 132.0f);
    a.ui.switchTo(kModLoopMix);
    h.tap(btn::F7);
    h.audio.pump(2);
    CHECK(a.loopLoadState() == App::LoopLoad::Off);
    CHECK(!a.seq.isPlaying());
    CHECK_EQ(count(h.midi.sent, 0xFC), 1);
}
