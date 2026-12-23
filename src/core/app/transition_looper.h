// [I] "Loop Load" transition looper (not in stock): the master mix is recorded
// into a ring while the sequencer plays; freeze() turns its end into a loop
// that can play while the next project loads. The ring is held out of the
// sample bank (App::applyStreamOption), so a bank clear leaves it alone.
//
// Audio context: tapBlock() (the engine's loop tap, after the mix),
// setRecording(), freeze(), read() and release(). Main loop: setBuffer(),
// only while the tap is detached.
#pragma once

#include <cstddef>
#include <cstdint>

#include "audio/engine.h"

namespace ot {

// Stereo int16 at the device rate: about 8.9 s, 1.5 MB.
constexpr uint32_t kLoopBufferFrames = 393216;
constexpr size_t kLoopBufferSamples = size_t(kLoopBufferFrames) * 2u;
constexpr uint32_t kLoopFadeFrames = 128;    // crossfade at the loop point
constexpr uint32_t kLoopGuardFrames = 256;   // kept before the loop for it

// Audio frames in one pattern step. The sequencer advances 128 / 44122.65 s
// per 128-frame block, so its seconds are counted at that rate. Swing
// averages out over an even number of steps.
float loopStepFrames(float bpm);

// Loop length in steps: the pattern, else it halved as long as that stays a
// whole number of steps. 0: nothing fits.
uint32_t loopSteps(uint32_t patternSteps, float bpm, uint32_t maxFrames);

class TransitionLooper final : public audio::ILoopDeck {
public:
    // buf: 2 * frames int16, interleaved L/R; nullptr: none. The same buffer
    // again keeps its contents (a project load re-applies the carve).
    void setBuffer(int16_t* buf, uint32_t frames);
    // Off -> on starts the ring over: what it held is not contiguous any more.
    // No effect while a loop is frozen.
    void setRecording(bool on);
    void tapBlock(const float* l, const float* r, uint32_t n) override;

    uint32_t recorded() const { return filled_; }
    // Longest loop freeze() accepts in this buffer.
    uint32_t maxLoopFrames() const { return cap_ > kLoopGuardFrames ? cap_ - kLoopGuardFrames : 0; }
    // The last `frames` recorded become the loop; recording stops. False when
    // less than that (plus the guard) has been recorded.
    bool freeze(uint32_t frames);
    bool frozen() const { return len_ != 0; }
    uint32_t loopFrames() const { return len_; }
    // The next n frames of the loop (silence when none is frozen).
    void read(float* l, float* r, uint32_t n);
    bool playBlock(float* l, float* r, uint32_t n) override {
        if (!len_) return false;
        read(l, r, n);
        return true;
    }
    uint32_t loopPosition() const { return pos_; }   // next frame of the loop
    void release();   // drop the loop and start the ring over
    // release(), keeping the loop's next block to fade out in mixTail().
    void releaseFading();
    bool tailPending() const override { return tail_; }
    void mixTail(float* l, float* r, uint32_t n) override;

private:
    int16_t* buf_ = nullptr;
    uint32_t cap_ = 0;
    uint32_t write_ = 0;
    volatile uint32_t filled_ = 0;
    uint32_t start_ = 0;
    volatile uint32_t len_ = 0;
    uint32_t pos_ = 0;
    bool recording_ = false;
    bool tail_ = false;
    int16_t tailBuf_[2u * audio::kBlock] = {};   // per-block audio state
};

}  // namespace ot
