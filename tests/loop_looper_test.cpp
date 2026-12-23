// [I] Loop Load: the transition looper records the master into its ring, turns
// the end of it into a loop with a seamless wrap, and picks a loop length.
#include "test.h"
#include "ui_fakes.h"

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

TEST(dropping_fades_the_loop_out_over_one_block) {
    std::vector<int16_t> buf(kCap * 2);
    TransitionLooper t;
    t.setBuffer(buf.data(), kCap);
    t.setRecording(true);
    float one[128], zero[128] = {};
    for (float& v : one) v = 0.5f;
    for (int i = 0; i < 8; ++i) t.tapBlock(one, one, 128);
    CHECK(t.freeze(512));
    CHECK(!t.tailPending());
    t.releaseFading();
    CHECK(!t.frozen());
    CHECK(t.tailPending());
    t.tapBlock(zero, zero, 128);
    float l[128] = {}, r[128] = {};
    t.mixTail(l, r, 128);
    CHECK(l[0] > 0.49f && l[0] < 0.51f);
    CHECK(r[64] > 0.24f && r[64] < 0.26f);
    CHECK(l[127] > 0.0f && l[127] < 0.01f);
    CHECK(!t.tailPending());
    CHECK(t.freeze(512) == false);   // the ring starts over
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
