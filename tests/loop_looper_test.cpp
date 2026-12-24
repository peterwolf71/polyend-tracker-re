// [I] Loop Load: the transition looper records the master into its ring, turns
// the end of it into a loop with a seamless wrap, and picks a loop length.
#include "test.h"
#include "ui_fakes.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "app/transition_looper.h"

using namespace ot;

namespace {
constexpr uint32_t kCap = 2048;
// Feed `frames` frames of a ramp: frame k holds k / 32768 (right: negated).
void feed(TransitionLooper& t, uint32_t& k, uint32_t frames) {
    float l[128], r[128];
    for (uint32_t done = 0; done < frames; done += 128) {
        for (int i = 0; i < 128; ++i, ++k) {
            l[i] = float(k) / 32767.0f;
            r[i] = -l[i];
        }
        t.tapBlock(l, r, 128);
    }
}
}  // namespace

TEST(freeze_needs_the_loop_and_its_guard) {
    std::vector<int16_t> buf(kCap * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), kCap);
    uint32_t k = 0;
    feed(t, k, 512);
    CHECK_EQ(t.recorded(), 0u);   // not recording yet
    t.setRecording(true);
    feed(t, k, 640);
    CHECK_EQ(t.recorded(), 640u);
    CHECK(!t.freeze(512));                // 512 + 256 guard > 640
    CHECK(!t.freeze(kCap));               // longer than the buffer allows
    CHECK(t.freeze(384));
    CHECK(t.frozen());
    feed(t, k, 4096);                     // ignored while frozen
    CHECK_EQ(t.recorded(), 640u);
    t.release();
    CHECK(!t.frozen());
    CHECK_EQ(t.recorded(), 0u);
}

TEST(loop_plays_the_last_frames_and_wraps_seamlessly) {
    std::vector<int16_t> buf(kCap * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), kCap);
    t.setRecording(true);
    uint32_t k = 0;
    feed(t, k, 3 * kCap + 256);   // the ring has wrapped several times
    CHECK_EQ(t.recorded(), kCap);
    constexpr uint32_t kLen = 1024;
    const uint32_t first = k - kLen;
    CHECK(t.freeze(kLen));
    std::vector<float> l(2 * kLen), r(2 * kLen);
    t.read(l.data(), r.data(), 2 * kLen);
    auto frame = [&](uint32_t i) { return int(l[i] * 32768.0f + 0.5f); };
    CHECK_EQ(frame(0), int(first));
    CHECK_EQ(frame(500), int(first + 500));
    CHECK_EQ(frame(kLen - kLoopFadeFrames - 1), int(first + kLen - kLoopFadeFrames - 1));
    // The last frame of the loop is the one that preceded its first.
    CHECK_EQ(frame(kLen - 1), int(first) - 1);
    CHECK_EQ(frame(kLen), int(first));   // second pass
}

namespace {
constexpr float kPi = 3.14159265f;
// A loop of `cycles` whole cycles of a sine in `len` frames, at `amp`.
void sineLoop(TransitionLooper& t, uint32_t len, float cycles, float amp) {
    float l[128];
    t.setRecording(true);
    for (uint32_t k = 0; k < len + 512; k += 128) {
        for (uint32_t i = 0; i < 128; ++i) l[i] = amp * std::sin(2.0f * kPi * cycles * float(k + i) / float(len));
        t.tapBlock(l, l, 128);
    }
    CHECK(t.freeze(len));
}
std::vector<float> play(TransitionLooper& t, int blocks, float mix = 0.0f) {
    std::vector<float> out;
    for (int b = 0; b < blocks; ++b) {
        float l[128], r[128];
        for (int i = 0; i < 128; ++i) l[i] = r[i] = mix;
        CHECK(t.loopBlock(l, r, 128));
        out.insert(out.end(), l, l + 128);
    }
    return out;
}
int crossings(const std::vector<float>& v) {
    int n = 0;
    for (size_t i = 1; i < v.size(); ++i) n += v[i - 1] < 0.0f && v[i] >= 0.0f;
    return n;
}
}  // namespace

TEST(dropping_fades_the_loop_out_over_one_block) {
    std::vector<int16_t> buf(kCap * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), kCap);
    t.setRecording(true);
    float one[128];
    for (float& v : one) v = 0.5f;
    for (int i = 0; i < 8; ++i) t.tapBlock(one, one, 128);
    CHECK(t.freeze(512));
    t.fadeOut();
    CHECK(!t.frozen());
    t.setRecording(true);
    float l[128], r[128];
    for (int i = 0; i < 128; ++i) l[i] = r[i] = 0.25f;   // the new project, at full level
    CHECK(t.loopBlock(l, r, 128));
    CHECK(l[0] > 0.74f && l[0] < 0.76f);
    CHECK(r[64] > 0.49f && r[64] < 0.51f);
    CHECK(l[127] > 0.25f && l[127] < 0.26f);
    t.setRecording(true);
    CHECK(!t.loopBlock(l, r, 128));
    CHECK_EQ(t.recorded(), 128u);   // the ring starts over
}

TEST(a_glide_changes_the_pitch_and_keeps_the_wrap_seamless) {
    std::vector<int16_t> buf(65536 * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), 65536);
    sineLoop(t, 44100, 100.0f, 0.5f);
    t.glideTo(132.0f / 124.0f, 100);
    CHECK(t.gliding());
    play(t, 101);
    CHECK(!t.gliding());
    const std::vector<float> v = play(t, 3000);   // about nine passes
    const float want = 384000.0f * 100.0f / 44100.0f * 132.0f / 124.0f;
    CHECK(std::fabs(float(crossings(v)) - want) <= 2.0f);
    // No step larger than the sine's own slope, wraps included.
    float jump = 0.0f;
    for (size_t i = 1; i < v.size(); ++i) jump = std::max(jump, std::fabs(v[i] - v[i - 1]));
    CHECK(jump < 0.5f * 2.0f * kPi * 100.0f / 44100.0f * 1.0645f * 1.05f);
}

// The sequencer starts on a block, so the loop point must fall on one too.
TEST(after_a_glide_each_pass_starts_on_a_block) {
    for (float rate : {1.0f, 132.0f / 124.0f, 0.93f}) {
        std::vector<int16_t> buf(65536 * 2);
        TransitionLooper t;
        t.setBuffer(buf.data(), 65536);
        sineLoop(t, 44000, 100.0f, 0.5f);
        play(t, 7);
        t.glideTo(rate, 20);
        int passes = 0, last = -1;
        for (int b = 0; b < 3000; ++b) {
            if (!t.gliding() && t.atStart()) {
                CHECK_EQ(t.loopPosition(), 0u);
                if (last >= 0) CHECK(std::fabs(float(b - last) - 44000.0f / rate / 128.0f) <= 0.51f);
                last = b;
                ++passes;
            }
            play(t, 1);
        }
        CHECK(passes >= 7);
    }
}

TEST(the_crossfader_has_equal_power_and_stays_under_full_scale) {
    for (float x : {0.0f, 0.25f, 0.5f, 1.0f}) {
        std::vector<int16_t> buf(65536 * 2);
        TransitionLooper t;
        t.setBuffer(buf.data(), 65536);
        sineLoop(t, 44000, 100.0f, 0.3f);
        t.setFader(x);
        t.startMix();
        play(t, 40);
        // Loop alone (a silent mix), then the mix's level as the average.
        const std::vector<float> v = play(t, 344);
        float peak = 0.0f;
        for (float f : v) peak = std::max(peak, std::fabs(f));
        const std::vector<float> w = play(t, 344, 0.3f);   // 0.3 + 0.3 stays below 1
        float sum = 0.0f;
        for (float f : w) sum += f;
        const float gLoop = peak / 0.3f, gMix = sum / float(w.size()) / 0.3f;
        CHECK(std::fabs(gLoop * gLoop + gMix * gMix - 1.0f) < 0.02f);
        CHECK(std::fabs(gMix - std::sin(x * kPi / 2.0f)) < 0.01f);
    }
    std::vector<int16_t> buf(65536 * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), 65536);
    sineLoop(t, 44000, 100.0f, 0.95f);
    t.setFader(0.5f);
    t.startMix();
    const std::vector<float> v = play(t, 700, 0.95f);   // up to 1.34 without the guard
    float top = 0.0f;
    for (size_t i = 128 * 40; i < v.size(); ++i) top = std::max(top, std::fabs(v[i]));
    CHECK(top > 0.9f && top < 1.02f);
}

// The first note of the new project is not faded in.
TEST(the_mix_starts_at_the_level_of_the_crossfader) {
    std::vector<int16_t> buf(65536 * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), 65536);
    sineLoop(t, 44000, 100.0f, 0.0f);
    const std::vector<float> before = play(t, 2, 0.5f);
    CHECK(std::fabs(before[128 + 64]) < 0.001f);   // the loop replaces the mix
    t.setFader(0.5f);
    t.startMix();
    const std::vector<float> v = play(t, 1, 0.5f);
    CHECK(std::fabs(v[0] - 0.3536f) < 0.002f);
}

// A tone that sounds on over the pattern's end, half a cycle away from the loop's start.
TEST(the_loop_fades_in_from_the_mix) {
    std::vector<int16_t> buf(65536 * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), 65536);
    t.setRecording(true);
    const auto tone = [](int k) { return 0.5f * std::sin(2.0f * kPi * float(k) / 400.0f); };
    int k = 0;
    float l[128], r[128], last = 0.0f, jump = 0.0f;
    const auto block = [&] {
        for (int i = 0; i < 128; ++i, ++k) l[i] = r[i] = tone(k);
        t.loopBlock(l, r, 128);
    };
    for (int b = 0; b < 100; ++b) block();
    last = l[127];
    CHECK(t.freeze(8200));   // 20.5 cycles
    for (int b = 0; b < 3; ++b) {
        block();
        for (float v : l) jump = std::max(jump, std::fabs(v - last)), last = v;
    }
    CHECK(jump < 0.03f);   // 0.0079 is the tone's own slope
}

namespace {
// Level of a 0.3 sine of `cycles` per 44000 frames after the filter at x, against the
// dry one, alone and in the mix.
float filterGain(float cycles, float x, bool mixing) {
    std::vector<int16_t> buf(65536 * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), 65536);
    sineLoop(t, 44000, cycles, 0.3f);
    if (mixing) {
        t.setFader(0.0f);
        t.startMix();
    }
    t.setFilter(x);
    play(t, 300);
    float peak = 0.0f;
    for (float f : play(t, 200)) peak = std::max(peak, std::fabs(f));
    return peak / 0.3f;
}
float maxStep(const std::vector<float>& v) {
    float d = 0.0f;
    for (size_t i = 2; i < v.size(); ++i) d = std::max(d, std::fabs(v[i] - 2.0f * v[i - 1] + v[i - 2]));
    return d;
}
}  // namespace

TEST(the_filter_is_a_low_pass_left_and_a_high_pass_right) {
    for (bool mixing : {false, true}) {
        CHECK(filterGain(100.0f, 0.0f, mixing) > 0.99f);
        CHECK(filterGain(100.0f, -0.5f, mixing) > 0.95f);    // cutoff 1.3 kHz
        CHECK(filterGain(8000.0f, -0.5f, mixing) < 0.05f);
        CHECK(filterGain(100.0f, 0.7f, mixing) < 0.03f);     // cutoff 1.3 kHz
        CHECK(filterGain(8000.0f, 0.7f, mixing) > 0.9f);
        CHECK(filterGain(1000.0f, -1.0f, mixing) < 0.02f);
    }
}

TEST(the_filter_leaves_the_loop_alone_at_its_centre) {
    std::vector<int16_t> bufA(65536 * 2), bufB(65536 * 2);
    TransitionLooper a, b;
    for (auto* p : {&a, &b}) p->setBuffer(p == &a ? bufA.data() : bufB.data(), 65536);
    sineLoop(a, 44000, 100.0f, 0.95f);
    sineLoop(b, 44000, 100.0f, 0.95f);
    b.setFilter(-0.4f);
    play(a, 200);
    play(b, 200);
    b.setFilter(0.0f);
    play(a, 200);
    play(b, 200);
    CHECK(play(a, 50) == play(b, 50));   // to the bit
}

// Sweeps in encoder steps from end to end, back, and through the centre in one turn.
TEST(a_filter_sweep_does_not_click) {
    std::vector<int16_t> buf(65536 * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), 65536);
    sineLoop(t, 44000, 300.0f, 0.5f);
    const float still = maxStep(play(t, 100));
    std::vector<float> v;
    const auto add = [&](int blocks) {
        const std::vector<float> w = play(t, blocks);
        v.insert(v.end(), w.begin(), w.end());
    };
    for (int k = 0; k <= 25; ++k) t.setFilter(-0.04f * float(k)), add(6);
    add(100);
    t.setFilter(1.0f);
    add(150);
    t.setFilter(0.0f);
    add(150);
    CHECK(maxStep(v) < 1.6f * still);
}

TEST(a_new_loop_starts_without_the_filter) {
    std::vector<int16_t> buf(65536 * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), 65536);
    sineLoop(t, 44000, 100.0f, 0.3f);
    t.setFilter(1.0f);
    play(t, 200);
    t.fadeOut();
    play(t, 1);
    t.setFilter(1.0f);   // a turn as the loop ends
    sineLoop(t, 44000, 100.0f, 0.3f);
    CHECK(t.filter() == 0.0f);
    float peak = 0.0f;
    for (float f : play(t, 100)) peak = std::max(peak, std::fabs(f));
    CHECK(peak > 0.29f);
}

namespace {
// A loop of 32000 frames whose frame p plays as p.
struct Ramp {
    std::vector<int16_t> buf = std::vector<int16_t>(65536 * 2);
    TransitionLooper t;
    Ramp() {
        t.setBuffer(buf.data(), 65536);
        t.setRecording(true);
        uint32_t k = 0;
        feed(t, k, 32768);
        CHECK(t.freeze(32000));
    }
    std::vector<int> play(int blocks) {
        std::vector<int> out;
        for (float f : ::play(t, blocks)) out.push_back(int(std::lround(f * 32767.0f)) - 768);
        return out;
    }
};
}  // namespace

// Pressed in the piece 4000..8000 of the grid: it plays to its end, then again. Released,
// the loop is where it would have been.
TEST(a_stutter_repeats_a_piece_on_the_grid_and_slips) {
    Ramp r;
    std::vector<int> out = r.play(40);
    r.t.setStutter(4000u << 8);
    const std::vector<int> held = r.play(140);
    out.insert(out.end(), held.begin(), held.end());
    CHECK_EQ(r.t.loopPosition(), 180u * 128u);   // runs on under it
    r.t.setStutter(0);
    const std::vector<int> after = r.play(40);
    out.insert(out.end(), after.begin(), after.end());
    int wrong = 0, repeats = 0;
    for (int f = 128; f < int(out.size()); ++f) {   // the first block fades in from the mix
        const bool on = f >= 40 * 128 && f < 180 * 128;
        const int since = on ? (f - 4000) % 4000 : f - 180 * 128;   // frames since the last jump
        if ((on && f >= 8000 && since < int(kStutterFade)) || (!on && since >= 0 && since < int(kStutterFade))) continue;
        const int want = on ? 4000 + (f - 4000) % 4000 : f;
        wrong += std::abs(out[size_t(f)] - want) > 1;
        repeats += on && want == 4100;
    }
    CHECK_EQ(wrong, 0);
    CHECK_EQ(repeats, 4);
}

// A roll: from 4000 to 1000 frames, the same start, still on the grid.
TEST(another_length_keeps_the_start_and_the_grid) {
    Ramp r;
    r.play(40);   // at 5120
    r.t.setStutter(4000u << 8);
    r.play(60);   // 12800: the repeat is at 800 of 4000
    r.t.setStutter(1000u << 8);
    const std::vector<int> out = r.play(60);
    int wrong = 0;
    for (int i = 128; i < int(out.size()); ++i) {
        const int at = (12800 + i - 4000) % 1000;
        if (at >= int(kStutterFade)) wrong += std::abs(out[size_t(i)] - (4000 + at)) > 1;
    }
    CHECK_EQ(wrong, 0);
}

// Pressed late in a longer piece: that one starts on its own grid, not where the short one did.
TEST(a_longer_piece_starts_on_its_own_grid) {
    for (uint32_t longer : {4000u, 4001u}) {   // rounded lengths: not quite a multiple
        for (int late : {0, 1}) {
            Ramp r;
            r.play(late ? 43 : 32);   // at 5504 / 4096: the piece 5000 / 4000
            r.t.setStutter(1000u << 8);
            r.play(20);
            r.t.setStutter(longer << 8);
            r.play(40);
            const int now = int(r.t.loopPosition());
            const std::vector<int> out = r.play(32);
            const int start = late && longer == 4001u ? 4001 : 4000;
            int wrong = 0, seen = 0;
            for (int i = 0; i < int(out.size()); ++i) {
                const int at = (now + i - start) % int(longer);
                if (at < int(kStutterFade) + 4) continue;
                wrong += std::abs(out[size_t(i)] - (start + at)) > 2;
                ++seen;
            }
            CHECK(seen > 3900);
            CHECK_EQ(wrong, 0);
        }
    }
}

// Pads at any moment, at any speed, over many passes of the loop.
TEST(a_stutter_never_clicks) {
    uint32_t seed = 1;
    const auto rnd = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
    for (float rate : {1.0f, 1.0645f, 0.9f, 2.0f}) {
        std::vector<int16_t> buf(65536 * 2);
        TransitionLooper t;
        t.setBuffer(buf.data(), 65536);
        sineLoop(t, 44000, 100.0f, 0.5f);
        if (rate != 1.0f) {
            t.startMix();
            t.setRate(rate);
        }
        std::vector<float> v;
        for (int i = 0; i < 1500; ++i) {
            const uint32_t k = rnd(8);
            t.setStutter(k > 5 ? 0 : k == 5 ? 44000u * 128u : k == 4 ? kStutterMin : (11000u << 8 >> k) + rnd(500));
            const std::vector<float> w = play(t, 1 + int(rnd(12)));
            v.insert(v.end(), w.begin(), w.end());
        }
        float jump = 0.0f;
        for (size_t i = 1; i < v.size(); ++i) jump = std::max(jump, std::fabs(v[i] - v[i - 1]));
        // The sine's slope, and a fade between two opposite points of it.
        CHECK(jump < 0.5f * 2.0f * kPi * 100.0f / 44000.0f * rate + 1.0f / float(kStutterFade));
    }
}

namespace {
// Frames of `out`, the first one heard with the loop at `pos`, that are not want(position of
// the loop). The first ones after a jump fade; so do the last of the loop.
template <typename F>
int misplaced(const std::vector<int>& out, uint32_t pos, F want) {
    int wrong = 0;
    for (size_t i = kStutterFade; i < out.size(); ++i) {
        const int w = want(int(pos + i) % 32000);
        if (w >= 0 && w < 32000 - int(kLoopFadeFrames) - 2) wrong += std::abs(out[i] - w) > 1;
    }
    return wrong;
}
}  // namespace

// Turned round at 5120: a beat (every 1000 frames) must be heard when the loop is on one,
// so the mirror is at 5000, not at 5120.
TEST(reversed_the_loop_plays_backwards_on_the_beat_and_slips) {
    Ramp r;
    r.play(40);
    r.t.setReverse(1000u << 8);
    CHECK_EQ(misplaced(r.play(30), 5120, [](int p) { return 10000 - p; }), 0);   // to 1040
    CHECK(r.t.reversed());
    // On through the start of the loop, and through its wrap.
    CHECK_EQ(misplaced(r.play(300), 70 * 128, [](int p) { return (42000 - p) % 32000; }), 0);
    CHECK_EQ(r.t.loopPosition(), 370u * 128u % 32000u);   // runs on under it
    r.t.setReverse(0);
    CHECK_EQ(misplaced(r.play(40), 370 * 128 % 32000, [](int p) { return p; }), 0);
    CHECK(!r.t.reversed());
}

// Whatever is pressed first, the piece starts over (from its end) when the loop is on its grid.
TEST(a_reversed_piece_stays_on_the_grid) {
    const auto forward = [](int p) { return 4000 + p % 1000; };
    const auto backward = [](int p) { return p % 1000 ? 5000 - p % 1000 : -1; };
    for (bool padFirst : {true, false}) {
        Ramp r;
        r.play(35);   // at 4480
        uint32_t pos = 4480;
        const auto wrong = [&](int blocks, auto want) {
            const std::vector<int> out = r.play(blocks);
            int n = 0;
            // The change may wait a block for the last jump to have faded.
            for (int i = 128 + int(kStutterFade); i < int(out.size()); ++i) {
                const int p = int(pos) + i;
                if (p % 1000 >int(kStutterFade)) n += want(p) >= 0 && std::abs(out[size_t(i)] - want(p)) > 1;
            }
            pos += uint32_t(blocks) * 128u;
            return n;
        };
        if (padFirst) {
            r.t.setStutter(1000u << 8);
            CHECK_EQ(wrong(20, forward), 0);
            r.t.setReverse(1000u << 8);
        } else {
            r.t.setReverse(1000u << 8);   // the mirror: 9000, heard from 4520
            CHECK_EQ(wrong(2, [](int p) { return 9000 - p; }), 0);
            r.t.setStutter(1000u << 8);
        }
        CHECK_EQ(wrong(40, backward), 0);
        if (padFirst) {   // Reverse goes first: the piece, forwards again
            r.t.setReverse(0);
            CHECK_EQ(wrong(20, forward), 0);
            r.t.setStutter(0);
        } else {   // the pad goes first: the loop backwards, where that would be
            r.t.setStutter(0);
            CHECK_EQ(wrong(20, [](int p) { return (41000 - p) % 32000; }), 0);
            r.t.setReverse(0);
        }
        CHECK_EQ(wrong(20, [](int p) { return p; }), 0);
    }
}

// Reversed for a while, the piece heard (from 5000) and the time it started (7000) are not at
// the same place of the longer piece: each goes to its own grid.
TEST(a_longer_reversed_piece_stays_on_the_grid) {
    Ramp r;
    r.play(50);   // at 6400: the mirror at 13000
    r.t.setReverse(1000u << 8);
    r.play(10);
    r.t.setStutter(1000u << 8);
    r.play(10);
    r.t.setStutter(4000u << 8);
    const std::vector<int> out = r.play(80);
    int wrong = 0;
    for (int i = 128 + int(kStutterFade); i < int(out.size()); ++i) {
        const int at = (70 * 128 + i) % 4000;
        if (at > int(kStutterFade)) wrong += std::abs(out[size_t(i)] - (8000 - at)) > 1;
    }
    CHECK_EQ(wrong, 0);
}

// Pieces as short as they get, at twice the speed: the end of one is never far.
TEST(a_tape_is_let_go_of_at_any_speed) {
    for (bool back : {false, true}) {
        Ramp r;
        r.t.startMix();
        r.t.setRate(2.0f);
        r.t.setStutter(kStutterMin);
        if (back) r.t.setReverse(1000u << 8);
        r.t.setTape(8000);
        r.play(20);
        CHECK(r.t.taped());
        r.t.setTape(0);
        r.play(8);
        CHECK(!r.t.taped());
    }
}

// Pads and Reverse at any moment, at any speed, over many passes of the loop.
TEST(reverse_and_stutter_never_click) {
    uint32_t seed = 7;
    const auto rnd = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
    for (float rate : {1.0f, 1.0645f, 0.9f, 2.0f}) {
        std::vector<int16_t> buf(65536 * 2);
        TransitionLooper t;
        t.setBuffer(buf.data(), 65536);
        sineLoop(t, 44000, 100.0f, 0.5f);
        if (rate != 1.0f) {
            t.startMix();
            t.setRate(rate);
        }
        std::vector<float> v;
        for (int i = 0; i < 1500; ++i) {
            const uint32_t k = rnd(8);
            t.setStutter(k > 4 ? 0 : k == 4 ? kStutterMin : (11000u << 8 >> k) + rnd(500));
            t.setReverse(rnd(2) * (2750u << 8));
            const std::vector<float> w = play(t, 1 + int(rnd(12)));
            v.insert(v.end(), w.begin(), w.end());
        }
        float jump = 0.0f;
        for (size_t i = 1; i < v.size(); ++i) jump = std::max(jump, std::fabs(v[i] - v[i - 1]));
        CHECK(jump < 0.5f * 2.0f * kPi * 100.0f / 44000.0f * rate + 1.0f / float(kStutterFade));
    }
}

// Over 8000 frames the speed goes from 1 to 0: 4000 frames of the loop are heard, then nothing.
TEST(the_tape_slows_to_a_stop_and_slips) {
    for (bool back : {false, true}) {
        for (int blocks : {20, 63, 100}) {   // let go on its way, just stopped, and after that
            Ramp r, ref;
            r.play(80);
            ref.play(80);
            int from = 80 * 128;
            if (back) {
                r.t.setReverse(1000u << 8);
                r.play(4);
                ref.play(4);
                from = 20000 - 84 * 128;
            }
            r.t.setTape(8000);
            const std::vector<int> out = r.play(blocks);
            ref.play(blocks);
            CHECK(r.t.taped());
            int wrong = 0, sound = 0;
            for (int i = 0; i < int(out.size()); ++i) {
                const float gone = float(i) - float(i) * float(i) / 16000.0f;
                if (i < 6300) wrong += std::fabs(float(out[size_t(i)] - from) - (back ? -gone : gone)) > 34.0f;
                else if (i >= 8064) sound += out[size_t(i)] != -768;   // Ramp: silence
            }
            CHECK_EQ(wrong, 0);
            CHECK_EQ(sound, 0);
            r.t.setTape(0);
            r.t.setReverse(0);
            const std::vector<int> after = r.play(40), want = ref.play(40);
            CHECK(!r.t.taped());
            CHECK(std::equal(after.begin() + kStutterFade, after.end(), want.begin() + kStutterFade,
                             [](int a, int b) { return std::abs(a - b) <= 1; }));
        }
    }
}

// The piece that repeats slows down in place. A pad under a stopped tape waits for its end.
TEST(the_tape_slows_a_piece_and_what_comes_under_it_waits) {
    Ramp r;
    r.play(35);   // at 4480
    r.t.setStutter(1000u << 8);
    r.play(20);
    r.t.setTape(8000);
    int outside = 0;
    for (int v : r.play(46)) outside += v < 3990 || v > 5010;   // still at full level
    CHECK_EQ(outside, 0);
    r.play(20);
    r.t.setStutter(2000u << 8);
    r.t.setReverse(1000u << 8);
    for (int v : r.play(10)) CHECK_EQ(v, -768);
    r.t.setTape(0);
    const std::vector<int> out = r.play(40);   // 131 * 128 = 16768: at 768 of 2000, backwards
    int wrong = 0;
    for (int i = 128; i < int(out.size()); ++i) {
        const int at = (16768 + i) % 2000;
        if (at > int(kStutterFade)) wrong += std::abs(out[size_t(i)] - (6000 - at)) > 1;
    }
    CHECK_EQ(wrong, 0);
}

// All of them at any moment, at any speed.
TEST(the_effects_together_never_click) {
    uint32_t seed = 11;
    const auto rnd = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
    for (float rate : {1.0f, 1.0645f, 0.9f, 2.0f}) {
        std::vector<int16_t> buf(65536 * 2);
        TransitionLooper t;
        t.setBuffer(buf.data(), 65536);
        sineLoop(t, 44000, 100.0f, 0.5f);
        if (rate != 1.0f) {
            t.startMix();
            t.setRate(rate);
        }
        std::vector<float> v;
        for (int i = 0; i < 2000; ++i) {
            const uint32_t k = rnd(8);
            t.setStutter(k > 4 ? 0 : k == 4 ? kStutterMin : (11000u << 8 >> k) + rnd(500));
            t.setReverse(rnd(2) * (2750u << 8));
            t.setTape(rnd(3) ? 0 : 2000 + rnd(8000));
            const std::vector<float> w = play(t, 1 + int(rnd(rnd(4) ? 12 : 60)));
            v.insert(v.end(), w.begin(), w.end());
        }
        float jump = 0.0f;
        for (size_t i = 1; i < v.size(); ++i) jump = std::max(jump, std::fabs(v[i] - v[i - 1]));
        // As above, and the tape's own fade.
        CHECK(jump < 0.5f * 2.0f * kPi * 100.0f / 44000.0f * rate + 1.0f / float(kStutterFade) + 0.0025f);
    }
}

TEST(a_new_loop_starts_forwards_at_full_speed) {
    Ramp r;
    r.t.setReverse(1000u << 8);
    r.t.setTape(8000);
    r.play(100);
    r.t.fadeOut();
    r.play(1);
    r.t.setReverse(1000u << 8);   // pressed as the loop ends
    r.t.setTape(8000);
    r.t.setRecording(true);
    uint32_t k = 0;
    feed(r.t, k, 32768);
    CHECK(r.t.freeze(32000));
    CHECK_EQ(r.play(100)[12000], 12000);
}

TEST(the_level_follows_the_loop_across_the_end_of_the_ring) {
    std::vector<int16_t> buf(kCap * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), kCap);
    CHECK(t.level(0, 128) == 0.0f);
    t.setRecording(true);
    // 0.5 in the first half of the loop, silence in the second; the loop straddles the ring's end.
    for (int b = 0; b < 20; ++b) {
        float l[128];
        for (float& v : l) v = b >= 12 && b < 16 ? (&v - l) & 1 ? -0.5f : 0.5f : 0.0f;
        t.tapBlock(l, l, 128);
    }
    CHECK(t.freeze(1024));
    CHECK(std::fabs(t.level(0, 512) - 0.5f) < 0.001f);
    CHECK(t.level(512, 512) == 0.0f);
    CHECK(std::fabs(t.level(256, 512) - 0.25f) < 0.001f);
}

TEST(a_new_loop_starts_without_a_stutter) {
    Ramp r;
    r.t.setStutter(4000u << 8);
    r.play(100);
    r.t.fadeOut();
    r.play(1);
    r.t.setStutter(4000u << 8);   // pressed as the loop ends
    r.t.setRecording(true);
    uint32_t k = 0;
    feed(r.t, k, 32768);
    CHECK(r.t.freeze(32000));
    const std::vector<int> out = r.play(100);
    CHECK_EQ(out[12000], 12000);
}

TEST(same_buffer_keeps_the_frozen_loop) {
    std::vector<int16_t> buf(kCap * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), kCap);
    t.setRecording(true);
    uint32_t k = 0;
    feed(t, k, 1024);
    CHECK(t.freeze(512));
    t.setBuffer(buf.data(), kCap);
    CHECK(t.frozen());
    t.setBuffer(nullptr, 0);
    CHECK(!t.frozen());
}

TEST(loop_length_in_steps) {
    // 120 BPM: a step is 1/8 s of sequencer time.
    CHECK(loopStepFrames(120.0f) > 5515.0f && loopStepFrames(120.0f) < 5516.0f);
    const uint32_t max = kLoopBufferFrames - kLoopGuardFrames;
    CHECK_EQ(loopSteps(16, 120.0f, max), 16u);    // the pattern, also a short one
    CHECK_EQ(loopSteps(64, 128.0f, max), 64u);    // the pattern
    CHECK_EQ(loopSteps(128, 120.0f, max), 64u);   // half
    CHECK_EQ(loopSteps(128, 40.0f, max), 16u);    // an eighth
    CHECK_EQ(loopSteps(14, 30.0f, max), 14u);
    CHECK_EQ(loopSteps(15, 15.0f, max), 0u);      // odd: cannot halve
    CHECK_EQ(loopSteps(16, 0.0f, max), 0u);
}

TEST(app_records_the_master_only_while_playing) {
    Harness h;
    App& a = *h.app;
    a.cfg.loopLoad = 1;
    a.applyStreamOption();
    h.audio.pump(20);
    CHECK_EQ(a.looper.recorded(), 0u);
    a.seq.play(0);
    h.audio.pump(20);
    CHECK(a.looper.recorded() >= 19u * 128u);
    a.seq.stop();
    h.audio.pump(4);
    a.seq.play(0);
    h.audio.pump(2);
    CHECK(a.looper.recorded() <= 2u * 128u);   // a new run starts over
}

TEST(app_records_nothing_with_the_option_off) {
    Harness h;
    h.app->seq.play(0);
    h.audio.pump(20);
    CHECK_EQ(h.app->looper.recorded(), 0u);
}
