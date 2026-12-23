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
    const std::vector<float> before = play(t, 1, 0.5f);
    CHECK(std::fabs(before[64]) < 0.001f);   // the loop replaces the mix
    t.setFader(0.5f);
    t.startMix();
    const std::vector<float> v = play(t, 1, 0.5f);
    CHECK(std::fabs(v[0] - 0.3536f) < 0.002f);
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
