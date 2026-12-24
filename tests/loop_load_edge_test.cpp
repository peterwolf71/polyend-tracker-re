// [I] Loop Load off the straight path: which pass is looped, changes made while it is
// armed, another choice, and what else can take the sequencer or the memory meanwhile.
#include "test.h"
#include "ui_fakes.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

#include "formats/wav.h"
#include "ui/screens.h"

using namespace ot;

namespace {
template <typename P>
bool runUntil(Harness& h, int blocks, P pred) {
    for (int i = 0; i < blocks; ++i) {
        if (pred()) return true;
        h.audio.pump(1);
        h.run(10);
    }
    return pred();
}
// "Target", "Other" and "Current" saved, "Current" open, the buffer on.
void setup(Harness& h) {
    App& a = *h.app;
    for (const char* n : {"Target", "Other", "Current"}) CHECK(a.saveProjectAs(n));
    a.cfg.loopLoad = 1;
    a.applyStreamOption();
    CHECK(a.openProject("Projects", "Current"));
}
bool state(Harness& h, App::LoopLoad s) { return h.app->loopLoadState() == s; }
// Audio only, so the main loop has not stopped the sequencer yet.
void untilFrozen(Harness& h) {
    for (int i = 0; i < 8000 && !h.app->looper.frozen(); ++i) h.audio.pump(1);
    CHECK(h.app->looper.frozen());
}
float loopLength(Harness& h, float bpm) { return float(h.app->looper.loopFrames()) / loopStepFrames(bpm); }
FileScreen& fileScreen(Harness& h) { return *static_cast<FileScreen*>(h.app->ui.screen(kModFile)); }
// The Open browser, F5 or F6 on `name`.
void press(Harness& h, const char* name, uint8_t key) {
    if (h.app->ui.active() != kModFile || fileScreen(h).state != 1) {
        h.tap(btn::File);
        h.tap(btn::F2);
        h.run(10);
    }
    FileScreen& f = fileScreen(h);
    f.cursor = 0;
    while (f.cursor < f.count && std::string(f.entries[f.cursor]) != name) ++f.cursor;
    CHECK(f.cursor < f.count);
    h.tap(key);
}
void sine(Harness& h, double hz) {
    std::vector<int16_t> tone(44100);
    for (size_t i = 0; i < tone.size(); ++i) tone[i] = int16_t(12000 * std::sin(6.2831853 * hz * double(i) / 44100.0));
    std::vector<uint8_t> wav(tone.size() * 2 + 64);
    wav.resize(wavEncode(tone.data(), uint32_t(tone.size()), 1, wav.data(), wav.size()));
    h.fs.files["tone.wav"] = wav;
    CHECK(h.app->importSample("tone.wav", 0));
    h.app->instruments[0].playMode = 1;
    h.app->instruments[0].loopPoint1 = 1;
    h.app->instruments[0].loopPoint2 = 65534;
}
void tempoFx(App& a, int step, int bpm) {
    a.pattern().tracks[0].steps[step].fx[0].type = 15;
    a.pattern().tracks[0].steps[step].fx[0].value = uint8_t(bpm / 2);
}
}  // namespace

// A bass that sounds on over the pattern's end: no larger step into the loop than it has itself.
TEST(a_held_note_does_not_click_into_the_loop) {
    Harness h;
    App& a = *h.app;
    setup(h);
    sine(h, 60.0);
    a.pattern().tracks[0].steps[0].note = 61;
    a.pattern().tracks[0].steps[0].instrument = 0;
    a.patternEdited();
    a.project.setTempo(127.0f);
    a.seq.play(0);
    int prev = 0;
    const auto block = [&] {
        int16_t b[256];
        int m = 0;
        h.audio.fn(b, 128, h.audio.ctx);
        for (int i = 0; i < 128; ++i) m = std::max(m, std::abs(int(b[2 * i]) - prev)), prev = b[2 * i];
        return m;
    };
    int own = 0, entry = 0;
    for (int i = 0; i < 3000; ++i) own = std::max(own, block());
    CHECK(own > 50);
    CHECK(a.startLoopLoad("Projects", "Target"));
    for (int i = 0; i < 8000 && !entry; ++i) {
        const int m = block();
        if (a.looper.frozen()) entry = m;
    }
    CHECK(entry > 0);
    CHECK(entry < own + own / 4);
}

TEST(track_1_on_a_pattern_of_its_own_does_not_cut_the_loop) {
    Harness h;
    App& a = *h.app;
    a.selectPattern(2);
    for (auto& t : a.pattern().tracks) t.lastStep = 11;
    a.patternEdited();
    a.selectPattern(1);
    for (auto& t : a.pattern().tracks) t.lastStep = 31;
    a.patternEdited();
    setup(h);
    std::unique_ptr<PerfPatternMemory> pm(new PerfPatternMemory());
    a.seq.setPerfPatternMemory(pm.get());
    a.seq.setPerformanceMode(true);
    a.seq.play(0);
    h.audio.pump(200);
    a.seq.setTrackPattern(0, 2, true);
    h.audio.pump(3000);
    CHECK(a.startLoopLoad("Projects", "Target"));
    untilFrozen(h);
    CHECK_EQ(a.seq.patternPosition(), 0);
    CHECK(std::fabs(loopLength(h, a.seq.effectiveTempo()) - 32.0f) < 0.01f);
    a.seq.stop();
    a.seq.setPerformanceMode(false);
    a.seq.setPerfPatternMemory(nullptr);
}

TEST(a_selection_that_loops_is_the_loop) {
    Harness h;
    App& a = *h.app;
    setup(h);
    a.seq.playSelection(4, 15, 0, 15, true);
    h.audio.pump(1500);
    CHECK(a.startLoopLoad("Projects", "Target"));
    untilFrozen(h);
    CHECK_EQ(a.seq.patternPosition(), 4);
    CHECK(std::fabs(loopLength(h, a.seq.effectiveTempo()) - 12.0f) < 0.01f);
}

// 16 steps at 120, 16 at 140: neither tempo gives the length of the pass.
TEST(a_tempo_that_changes_in_the_pattern_keeps_the_loop_whole) {
    Harness h;
    App& a = *h.app;
    setup(h);
    for (auto& t : a.pattern().tracks) t.lastStep = 31;
    tempoFx(a, 0, 120);
    tempoFx(a, 16, 140);
    a.patternEdited();
    a.seq.play(0);
    h.audio.pump(3000);
    CHECK(a.startLoopLoad("Projects", "Target"));
    untilFrozen(h);
    const float want = 16.0f * loopStepFrames(120.0f) + 16.0f * loopStepFrames(140.0f);
    CHECK(std::fabs(float(a.looper.loopFrames()) - want) < 300.0f);
}

// The next pattern of the Song starts at another tempo: not the one of the loop.
TEST(the_loop_has_the_tempo_of_its_own_pattern) {
    Harness h;
    App& a = *h.app;
    for (int num = 2; num >= 1; --num) {
        a.selectPattern(num);
        for (auto& t : a.pattern().tracks) t.lastStep = 31;
        tempoFx(a, 0, num == 1 ? 120 : 180);
        a.patternEdited();
    }
    a.project.playlist[0] = 1;
    a.project.playlist[1] = 2;
    setup(h);
    a.seq.playSong(0);
    h.audio.pump(3500);
    CHECK(runUntil(h, 4000, [&] { return a.seq.songPosition() == 0 && a.seq.step(0) == 9; }));
    CHECK(a.startLoopLoad("Projects", "Target"));
    untilFrozen(h);
    CHECK(std::fabs(loopLength(h, 120.0f) - 32.0f) < 0.01f);
}

namespace {
// F6 on Target, then a note recorded before the loop starts, up to the question.
void editWhileArmed(Harness& h) {
    App& a = *h.app;
    setup(h);
    a.seq.play(0);
    h.audio.pump(200);
    press(h, "Target", btn::F6);
    CHECK(state(h, App::LoopLoad::Armed));
    h.tap(btn::Pattern);
    h.tap(btn::Rec);
    h.pad(20);
    h.run(20);
    CHECK(a.unsavedChanges());
    CHECK(runUntil(h, 8000, [&] { return a.ui.askOpen(); }));
    CHECK_STR(a.project.name, "Current");
    CHECK(state(h, App::LoopLoad::Holding));
    CHECK(a.looper.frozen());
}
int notes(App& a) {
    int n = 0;
    for (auto& t : a.pattern().tracks)
        for (auto& s : t.steps) n += s.note >= 0;
    return n;
}
}  // namespace

TEST(changes_made_while_armed_are_asked_about_and_saved) {
    Harness h;
    App& a = *h.app;
    editWhileArmed(h);
    h.tap(btn::F8);   // Save
    CHECK(runUntil(h, 8000, [&] { return state(h, App::LoopLoad::Off); }));
    CHECK_STR(a.project.name, "Target");
    CHECK(a.seq.isPlaying());
    CHECK_EQ(notes(a), 0);
    a.seq.stop();
    CHECK(a.openProject("Projects", "Current"));
    CHECK(notes(a) > 0);
}

TEST(changes_made_while_armed_can_be_dropped) {
    Harness h;
    App& a = *h.app;
    editWhileArmed(h);
    h.tap(btn::F7);   // Don't Save
    CHECK(runUntil(h, 8000, [&] { return state(h, App::LoopLoad::Off); }));
    CHECK_STR(a.project.name, "Target");
    CHECK(a.seq.isPlaying());
}

TEST(cancel_at_the_question_leaves_the_loop_and_the_old_project) {
    Harness h;
    App& a = *h.app;
    editWhileArmed(h);
    h.tap(btn::F6);   // Cancel
    CHECK(!runUntil(h, 1500, [&] { return !state(h, App::LoopLoad::Holding); }));
    h.tap(btn::Play);
    h.audio.pump(2);
    h.run(10);
    CHECK(state(h, App::LoopLoad::Off));
    CHECK(a.seq.isPlaying());
    CHECK_STR(a.project.name, "Current");
    CHECK(notes(a) > 0);
}

// Asked before the choice already: not a second time.
TEST(changes_already_given_up_are_not_asked_about_again) {
    Harness h;
    App& a = *h.app;
    setup(h);
    a.markProjectDirty();
    a.seq.play(0);
    h.audio.pump(200);
    press(h, "Target", btn::F6);
    CHECK(a.ui.askOpen());
    h.tap(btn::F7);   // Don't Save
    CHECK(state(h, App::LoopLoad::Armed));
    a.markProjectDirty();
    CHECK(runUntil(h, 8000, [&] { return a.ui.askOpen() || state(h, App::LoopLoad::Off); }));
    CHECK(!a.ui.askOpen());
    CHECK_STR(a.project.name, "Target");
}

TEST(another_project_replaces_the_choice_and_the_same_cancels_it) {
    Harness h;
    App& a = *h.app;
    setup(h);
    a.seq.play(0);
    h.audio.pump(200);
    press(h, "Target", btn::F6);
    press(h, "Other", btn::F6);
    CHECK(state(h, App::LoopLoad::Armed));
    CHECK_STR(a.ui.notice(), "Loop Load armed");
    press(h, "Other", btn::F6);
    CHECK(state(h, App::LoopLoad::Off));
    CHECK(a.seq.isPlaying());
    CHECK(!runUntil(h, 4000, [&] { return a.looper.frozen(); }));
    press(h, "Target", btn::F6);
    press(h, "Other", btn::F5);   // as Loop Mix
    CHECK(runUntil(h, 8000, [&] { return state(h, App::LoopLoad::Ready); }));
    CHECK_STR(a.project.name, "Other");
}

TEST(a_refusal_says_why) {
    Harness h;
    App& a = *h.app;
    setup(h);
    press(h, "Target", btn::F6);
    CHECK_STR(a.ui.notice(), "Loop Load needs a playing pattern");
    a.seq.play(0);
    a.cfg.clockIn = 1;
    press(h, "Target", btn::F6);
    CHECK_STR(a.ui.notice(), "Loop Load needs the internal clock");
    a.cfg.clockIn = 0;
    for (auto& t : a.pattern().tracks) t.lastStep = 126;   // odd: it cannot be halved
    a.project.setTempo(60.0f);
    press(h, "Target", btn::F6);
    CHECK_STR(a.ui.notice(), "This pattern is too long to loop");
    CHECK(state(h, App::LoopLoad::Off));
}

TEST(stop_between_the_freeze_and_the_open_wins) {
    Harness h;
    App& a = *h.app;
    setup(h);
    a.seq.play(0);
    h.audio.pump(200);
    CHECK(a.startLoopLoad("Projects", "Target"));
    untilFrozen(h);
    a.seq.stop();
    a.seq.play(0);   // at once: playing alone does not tell
    h.run(10);
    CHECK(state(h, App::LoopLoad::Off));
    h.audio.pump(2);
    CHECK(!a.looper.frozen());
    CHECK(!runUntil(h, 500, [&] { return a.jobBusy() && a.jobOp() == JobOp::Open; }));
    CHECK_STR(a.project.name, "Current");
}

TEST(a_render_while_b_waits_is_not_silent) {
    Harness h;
    App& a = *h.app;
    setup(h);
    sine(h, 200.0);
    a.pattern().tracks[0].steps[0].note = 60;
    a.pattern().tracks[0].steps[0].instrument = 0;
    a.patternEdited();
    CHECK(a.saveProjectAs("Target"));
    a.seq.play(0);
    h.audio.pump(200);
    CHECK(a.startLoopLoad("Projects", "Target", nullptr, nullptr, true));
    CHECK(runUntil(h, 8000, [&] { return state(h, App::LoopLoad::Ready); }));
    h.run(20);
    h.tap(btn::Pattern);
    CHECK(static_cast<PatternScreen*>(a.ui.screen(kModPattern))->renderSelection("x", true));
    int peak = 0;
    for (int s = 1; s < kSampleInstrumentCount; ++s)
        for (uint32_t i = 0; i < a.bank.frames(s); ++i) peak = std::max(peak, std::abs(int(a.bank.left(s)[i])));
    CHECK(peak > 1000);
    CHECK(state(h, App::LoopLoad::Off));
}

// Games borrows the sample memory, the option goes off: the loop goes with its buffer.
TEST(the_loop_ends_with_its_memory) {
    for (bool games : {true, false}) {
        Harness h;
        App& a = *h.app;
        setup(h);
        a.seq.play(0);
        h.audio.pump(200);
        CHECK(a.startLoopLoad("Projects", "Target", nullptr, nullptr, true));
        CHECK(runUntil(h, 8000, [&] { return state(h, App::LoopLoad::Ready); }));
        if (games) {
            a.sampleBankLent = true;
        } else {
            a.cfg.loopLoad = 0;
            a.applyStreamOption();
        }
        h.audio.pump(1);
        CHECK(state(h, App::LoopLoad::Off));
        CHECK_EQ(a.looper.loopFrames(), 0u);
        a.seq.play(0);   // the lock is gone too
        CHECK(a.seq.isPlaying());
        h.audio.pump(200);
        CHECK(!a.startLoopLoad("Projects", "Target"));
        a.sampleBankLent = false;
    }
}
