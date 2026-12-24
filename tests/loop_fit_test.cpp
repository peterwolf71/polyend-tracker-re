// [I] The Open browser says before the load whether a project fits the sample memory, and
// which setting would make it fit.
#include "test.h"
#include "ui_fakes.h"

#include <algorithm>
#include <string>

#include "app/project_io.h"
#include "formats/instrument_pti.h"
#include "ui/screens.h"

using namespace ot;

namespace {
constexpr uint32_t kSecond = 44100u * 2u;
// `n` instruments of `bytes` of samples: only the sizes count here.
void addBig(Harness& h, const char* name, int n, uint32_t bytes) {
    CHECK(h.app->saveProjectAs(name));
    const std::string dir = std::string("Projects/") + name + "/instruments";
    h.fs.dirs.insert(dir);
    for (int i = 0; i < n; ++i)
        h.fs.files[dir + "/" + std::to_string(i + 1) + " s.pti"].resize(pti::kDataOff + bytes);
}
// The loop buffer on, in 8 MB of memory.
void settings(App& a, uint8_t stream, uint8_t threshold) {
    a.cfg.loopLoad = 1;
    a.cfg.streamMode = stream;
    a.cfg.streamThreshold = threshold;
    a.applyStreamOption();
}
void cursorTo(Harness& h, const char* name) {
    FileScreen& f = *static_cast<FileScreen*>(h.app->ui.screen(kModFile));
    for (f.cursor = 0; f.cursor < f.count && std::string(f.entries[f.cursor]) != name;) ++f.cursor;
    CHECK(f.cursor < f.count);
}
void openBrowser(Harness& h, const char* name) {
    h.tap(btn::File);
    h.tap(btn::F2);
    h.run(10);
    cursorTo(h, name);
}
bool shows(Harness& h, const char* s) {
    h.app->ui.render();
    for (auto& l : h.disp.last)
        if (l.find(s) != std::string::npos) return true;
    return false;
}
int projectLists(const Harness& h) {
    return int(std::count_if(h.fs.listed.begin(), h.fs.listed.end(),
                             [](const std::string& p) { return p.compare(0, 9, "Projects/") == 0; }));
}
}  // namespace

TEST(a_setting_is_offered_only_when_it_is_enough) {
    Harness h;
    App& a = *h.app;
    const auto fix = [&](const char* dir) { return int(projectFit(a, dir).fix); };
    addBig(h, "Fits", 2, 7 * kSecond);
    addBig(h, "Long", 14, 7 * kSecond);       // 8.2 MB, 3.5 MB with 5 s and up streamed
    addBig(h, "Short", 27, 5 * kSecond / 2);  // 5.7 MB, nothing to stream
    addBig(h, "Edge", 22, 7 * kSecond);       // 5.5 MB streamed
    addBig(h, "Huge", 48, 5 * kSecond / 2);   // 10 MB, nothing to stream
    settings(a, 1, 1);
    CHECK(projectFit(a, "Projects/Fits").fits);
    CHECK_EQ(fix("Projects/Fits"), 0);
    CHECK_EQ(fix("Projects/Long"), int(ProjectFit::kStream));
    CHECK_EQ(fix("Projects/Short"), int(ProjectFit::kLoopOff));
    CHECK_EQ(fix("Projects/Edge"), int(ProjectFit::kBoth));
    CHECK(!projectFit(a, "Projects/Huge").fits);
    CHECK_EQ(fix("Projects/Huge"), 0);
    // What the panel promises is what the check then says.
    settings(a, 1, 0);
    CHECK(projectFitsMemory(a, "Projects", "Long"));
    CHECK(projectFit(a, "Projects/Long").needed < projectFit(a, "Projects/Long").samples);
    CHECK(!projectFitsMemory(a, "Projects", "Edge"));
    a.cfg.loopLoad = 0;
    a.applyStreamOption();
    CHECK(projectFitsMemory(a, "Projects", "Edge"));
    CHECK(projectFitsMemory(a, "Projects", "Short"));
}

TEST(a_project_too_big_is_greyed_with_the_reason) {
    Harness h;
    App& a = *h.app;
    addBig(h, "Long", 14, 7 * kSecond);
    addBig(h, "Fits", 2, 7 * kSecond);
    settings(a, 1, 1);
    a.seq.play(0);
    openBrowser(h, "Long");
    CHECK(a.ui.bar.label[7].enabled);   // not read yet
    h.run(500);
    for (int i : {4, 5, 7}) CHECK(!a.ui.bar.label[i].enabled);
    CHECK(shows(h, "Too big to open"));
    CHECK(shows(h, "Stream threshold 5 s"));
    CHECK(!shows(h, "Loop Load buffer Off"));
    // Pressed all the same: the same reason, and the pattern is not stopped for it.
    for (uint8_t key : {btn::F5, btn::F6, btn::F8}) {
        a.ui.notify("");
        h.tap(key);
        h.run(10);
        CHECK_STR(a.ui.notice(), "Too big: set Stream from card Auto, Stream threshold 5 s");
        CHECK(!a.ui.askOpen());
        CHECK(a.seq.isPlaying());
        CHECK(a.loopLoadState() == App::LoopLoad::Off);
    }
    cursorTo(h, "Fits");
    h.run(500);
    for (int i : {4, 5, 7}) CHECK(a.ui.bar.label[i].enabled);
    CHECK(shows(h, "Available"));
    CHECK(!shows(h, "Too big to open"));
}

TEST(the_recent_list_shows_it_too) {
    Harness h;
    App& a = *h.app;
    addBig(h, "Long", 14, 7 * kSecond);
    CHECK(a.saveProjectAs("Now"));   // leaves Long: the first of the list
    settings(a, 1, 1);
    openBrowser(h, "Now");
    h.tap(btn::Right);
    h.run(500);
    CHECK(shows(h, "Too big to open"));
    CHECK(!a.ui.bar.label[7].enabled);
}

// The same project on both sides: going back to the card's list starts the cover again.
TEST(the_cover_comes_back_from_the_recent_list) {
    Harness h;
    App& a = *h.app;
    addBig(h, "Aa", 1, kSecond);
    CHECK(a.saveProjectAs("Bb"));   // Aa: first of the card and of Recent
    openBrowser(h, "Aa");
    h.run(500);
    h.tap(btn::Right);
    h.run(3000);
    const FileScreen& f = *static_cast<FileScreen*>(a.ui.screen(kModFile));
    CHECK_EQ(f.coverState, 0);   // Recent has no cover
    CHECK(shows(h, "Available"));
    h.tap(btn::Left);
    h.run(3000);
    CHECK_EQ(f.coverState, 3);   // looked for
}

TEST(nothing_is_read_for_the_figures_while_a_project_loads) {
    Harness h;
    App& a = *h.app;
    addBig(h, "One", 30, 2 * kSecond);
    addBig(h, "Two", 1, kSecond);
    openBrowser(h, "One");
    h.run(100);   // before the figures
    h.fs.readLatencyClockMs = &h.clock.ms;
    h.fs.readLatencyMs = 20;
    a.ui.screen(kModFile)->onButton(btn::F8, kPress);   // no pass of the main loop yet
    CHECK(a.ui.progressOpen());
    h.fs.listed.clear();
    h.run(600);
    CHECK(a.ui.progressOpen());
    CHECK_EQ(projectLists(h), 0);
}

// The card is read while a pattern plays: once per stop of the cursor.
TEST(the_figures_are_read_once_the_cursor_rests) {
    Harness h;
    App& a = *h.app;
    addBig(h, "One", 2, kSecond);
    addBig(h, "Two", 2, kSecond);
    settings(a, 1, 1);
    openBrowser(h, "One");
    h.fs.listed.clear();
    for (int i = 0; i < 10; ++i) {   // scrolling
        cursorTo(h, i & 1 ? "One" : "Two");
        h.run(100);
    }
    CHECK_EQ(projectLists(h), 0);
    h.run(3000);
    CHECK_EQ(projectLists(h), 2);   // instruments/ and samples/
    h.run(3000);
    CHECK_EQ(projectLists(h), 2);
}
