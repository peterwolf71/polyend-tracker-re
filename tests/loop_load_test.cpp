// [I] Loop Load: the loop buffer is held out of the sample bank only when the
// option is on, survives a bank clear, and the setting is saved.
#include "test.h"
#include "ui_fakes.h"

using namespace ot;

TEST(loop_buffer_held_only_when_on) {
    Harness h;
    App& a = *h.app;
    const uint32_t full = a.bank.capacityBytes();
    CHECK(a.loopBuffer() == nullptr);
    a.cfg.loopLoad = 1;
    a.applyStreamOption();
    CHECK_EQ(a.bank.capacityBytes(), full - uint32_t(kLoopBufferSamples * 2u));
    CHECK(a.loopBuffer() == a.mem().sampleBank + a.bank.capacitySamples());
    a.bank.clear();
    CHECK_EQ(a.bank.capacityBytes(), full - uint32_t(kLoopBufferSamples * 2u));
    a.cfg.loopLoad = 0;
    a.applyStreamOption();
    CHECK_EQ(a.bank.capacityBytes(), full);
    CHECK(a.loopBuffer() == nullptr);
}

TEST(loop_buffer_sits_below_the_stream_rings) {
    Harness h;
    App& a = *h.app;
    a.cfg.loopLoad = 1;
    a.streamTestEnable = true;
    a.applyStreamOption();
    CHECK(a.streamingOn());
    CHECK(a.loopBuffer() + kLoopBufferSamples == a.streamRings()[0].bufL);
}

TEST(loop_buffer_not_held_in_a_small_pool) {
    Harness h(true, 256 * 1024);
    h.app->cfg.loopLoad = 1;
    h.app->applyStreamOption();
    CHECK(h.app->loopBuffer() == nullptr);
}

TEST(loop_load_setting_round_trip) {
    Config c;
    uint8_t ext[Config::kExtSize];
    c.loopLoad = 1;
    c.toExt(ext);
    Config r;
    CHECK(r.fromExt(ext, Config::kExtSize));
    CHECK_EQ(r.loopLoad, 1);
}
