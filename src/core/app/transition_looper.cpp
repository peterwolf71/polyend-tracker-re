// [I] "Loop Load" transition looper (transition_looper.h).
#include "app/transition_looper.h"

#include "audio/dsp.h"
#include "audio/ring_io.h"
#include "sequencer/seq_tables.h"

namespace ot {

float loopStepFrames(float bpm) {
    const float tickUs = 312500.0f / bpm / 12.0f;   // Sequencer::tickPeriodUs, no swing
    return float(seq::kTicksPerStep) * tickUs * 1.0e-6f * seq::kRealtimeRate;
}

uint32_t loopSteps(uint32_t patternSteps, float bpm, uint32_t maxFrames) {
    if (!(bpm > 0.0f)) return 0;
    const float step = loopStepFrames(bpm);
    for (uint32_t n = patternSteps; n; n /= 2u) {
        if (float(n) * step <= float(maxFrames)) return n;
        if (n & 1u) break;
    }
    return 0;
}

void TransitionLooper::setBuffer(int16_t* buf, uint32_t frames) {
    if (!buf) frames = 0;
    if (buf == buf_ && frames == cap_) return;
    buf_ = buf;
    cap_ = frames;
    release();
}

void TransitionLooper::setRecording(bool on) {
    if (len_) return;
    if (on && !recording_) write_ = filled_ = 0;
    recording_ = on;
}

void TransitionLooper::tapBlock(const float* l, const float* r, uint32_t n) {
    if (!recording_ || len_ || !cap_) return;
    OT_SDRAM_ACCESS(2u * n);
    uint32_t w = write_;
    for (uint32_t i = 0; i < n; ++i) {
        buf_[2u * w] = l ? audio::toS16(l[i]) : int16_t(0);
        buf_[2u * w + 1u] = r ? audio::toS16(r[i]) : int16_t(0);
        if (++w == cap_) w = 0;
    }
    write_ = w;
    const uint32_t f = filled_ + n;
    filled_ = f < cap_ ? f : cap_;
}

bool TransitionLooper::freeze(uint32_t frames) {
    if (len_ || frames < kLoopFadeFrames || frames > maxLoopFrames() || filled_ < frames + kLoopGuardFrames)
        return false;
    start_ = (write_ + cap_ - frames) % cap_;
    pos_ = 0;
    len_ = frames;
    return true;
}

void TransitionLooper::release() {
    len_ = 0;
    write_ = filled_ = 0;
    recording_ = false;
    tail_ = false;
}

void TransitionLooper::releaseFading() {
    if (!len_) return;
    // Copied now: the ring starts recording over the loop in this block.
    float l[audio::kBlock], r[audio::kBlock];
    read(l, r, audio::kBlock);
    release();
    for (uint32_t i = 0; i < audio::kBlock; ++i) {
        tailBuf_[2u * i] = audio::toS16(l[i]);
        tailBuf_[2u * i + 1u] = audio::toS16(r[i]);
    }
    tail_ = true;
}

void TransitionLooper::mixTail(float* l, float* r, uint32_t n) {
    if (!tail_) return;
    tail_ = false;
    constexpr float kS = 1.0f / 32768.0f / float(audio::kBlock);
    for (uint32_t i = 0; i < n && i < audio::kBlock; ++i) {
        const float g = float(audio::kBlock - i) * kS;
        l[i] += float(tailBuf_[2u * i]) * g;
        r[i] += float(tailBuf_[2u * i + 1u]) * g;
    }
}

void TransitionLooper::read(float* l, float* r, uint32_t n) {
    const uint32_t len = len_;
    if (!len) {
        for (uint32_t i = 0; i < n; ++i) l[i] = r[i] = 0.0f;
        return;
    }
    OT_SDRAM_ACCESS(2u * n);
    constexpr float kS = 1.0f / 32768.0f;
    uint32_t p = pos_;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t at = start_ + p;
        if (at >= cap_) at -= cap_;
        float a = float(buf_[2u * at]) * kS, b = float(buf_[2u * at + 1u]) * kS;
        const uint32_t left = len - p;   // frames to the loop point, this one included
        if (left <= kLoopFadeFrames) {
            // Fade into what led up to the loop start, so the wrap is seamless.
            uint32_t pre = start_ + cap_ - left;
            if (pre >= cap_) pre -= cap_;
            const float g = float(kLoopFadeFrames - left + 1u) / float(kLoopFadeFrames);
            a += (float(buf_[2u * pre]) * kS - a) * g;
            b += (float(buf_[2u * pre + 1u]) * kS - b) * g;
        }
        l[i] = a;
        r[i] = b;
        if (++p == len) p = 0;
    }
    pos_ = p;
}

}  // namespace ot
