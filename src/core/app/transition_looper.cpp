// [I] "Loop Load" transition looper (transition_looper.h).
#include "app/transition_looper.h"

#include <cmath>
#include <cstdlib>

#include "audio/dsp.h"
#include "audio/ring_io.h"
#include "sequencer/seq_tables.h"

namespace ot {

namespace {
constexpr float kS16 = 1.0f / 32768.0f;
constexpr float kFaderSlew = 0.03f;       // per block: end to end in 0.1 s
constexpr float kGuardRelease = 0.005f;   // per block: 3 dB in 0.2 s, slower than a bass cycle
constexpr uint32_t kGuardAttack = 32;     // frames
constexpr uint32_t kMinAlignBlocks = 4;   // fewer left: too short to stretch
constexpr float kFilterLag = 0.08f;       // of the way per block: 35 ms, no steps from the encoder
constexpr float kFilterSlew = 0.03f;      // per block at most
constexpr float kFilterBlend = 0.06f;     // from dry to filtered around the centre
constexpr float kFilterReso = 0.3f;       // Q 1: 1.2 dB at the cutoff

uint64_t rateInc(float rate) { return uint64_t(rate * 4294967296.0f); }

// sin(x * pi / 2) for x in 0..1, within 0.02 %.
float quarterSine(float x) {
    const float x2 = x * x;
    return x * (1.5707963f + x2 * (-0.6459641f + x2 * (0.0796926f - x2 * 0.0046818f)));
}
}  // namespace

float loopStepFrames(float bpm) {
    const float tickUs = 312500.0f / bpm / 12.0f;   // Sequencer::tickPeriodUs, no swing
    return float(seq::kTicksPerStep) * tickUs * 1.0e-6f * seq::kRealtimeRate;
}

float loopFilterHz(float x) { return x < 0.0f ? 18000.0f * std::exp2(7.5f * x) : 20.0f * std::exp2(8.64f * x); }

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
        buf_[2u * w] = audio::toS16(l[i]);
        buf_[2u * w + 1u] = audio::toS16(r[i]);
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
    faderTo_ = filterTo_ = 0.0f;   // a turn may have come in as the last loop ended
    stutReq_ = 0;
    len_ = frames;
    return true;
}

float TransitionLooper::level(uint32_t from, uint32_t n) const {
    if (!cap_ || n < 4u) return 0.0f;
    uint32_t sum = 0;   // up to 65535 reads of 65536
    uint32_t at = (start_ + from) % cap_;
    for (uint32_t i = 0; i < n / 4u; ++i) {
        sum += uint32_t(std::abs(int32_t(buf_[2u * at])) + std::abs(int32_t(buf_[2u * at + 1u])));
        at += 4u;
        if (at >= cap_) at -= cap_;
    }
    return float(sum) / float(n / 4u) * (1.0f / 65536.0f);
}

void TransitionLooper::release() {
    len_ = 0;
    write_ = filled_ = 0;
    pos_ = 0;
    inc_ = 1ull << 32;
    rate_ = 1.0f;
    glideReq_ = 0.0f;
    glideLeft_ = 0;
    faderTo_ = fader_ = 0.0f;
    gainLoop_ = guard_ = 1.0f;
    gainMix_ = 0.0f;
    filterTo_ = filter_ = wet_ = 0.0f;
    stutReq_ = stutLen_ = ghostLeft_ = 0;
    recording_ = fade_ = mixing_ = onBlocks_ = align_ = false;
}

void TransitionLooper::glideTo(float rate, uint32_t blocks) {
    glideBlocks_ = blocks ? blocks : 1u;
    glideReq_ = rate;
}

void TransitionLooper::setRate(float rate) {
    if (rate == rate_) return;
    rate_ = rate;
    inc_ = rateInc(rate);
}

void TransitionLooper::startMix() {
    if (!len_) return;
    mixing_ = true;
    inc_ = rateInc(rate_);
    // The mix starts here: at its level from the first note on.
    fader_ = faderTo_;
    gainMix_ = quarterSine(fader_);
}

void TransitionLooper::stepRate() {
    if (glideReq_ > 0.0f) {
        rateTo_ = glideReq_;
        glideReq_ = 0.0f;
        glideLeft_ = glideBlocks_;
        rateStep_ = (rateTo_ - rate_) / float(glideLeft_);
        onBlocks_ = true;
    }
    if (glideLeft_) {
        rate_ = --glideLeft_ ? rate_ + rateStep_ : rateTo_;
        inc_ = rateInc(rate_);
        align_ = true;
    } else if (align_ && !mixing_) {
        align_ = false;
        const uint64_t left = (uint64_t(len_) << 32) - pos_;
        const uint32_t blocks = uint32_t(float(uint32_t(left >> 32)) / (rate_ * float(audio::kBlock)) + 0.5f);
        const uint32_t frames = blocks * audio::kBlock;
        inc_ = blocks >= kMinAlignBlocks ? (left + frames - 1u) / frames : rateInc(rate_);
    }
}

bool TransitionLooper::loopBlock(float* l, float* r, uint32_t n) {
    if (!len_) {
        tapBlock(l, r, n);
        return false;
    }
    stepRate();
    float bufL[audio::kBlock], bufR[audio::kBlock];
    const bool alone = !mixing_ && !fade_;   // the loop takes the place of the mix
    float* const a = alone ? l : bufL;
    float* const b = alone ? r : bufR;
    if (alone && !onBlocks_ && !stutReq_ && !stutLen_ && !ghostLeft_) read(a, b, n);
    else play(a, b, n);
    applyFilter(a, b, n);
    if (!alone) mix(l, r, a, b, n);
    return true;
}

// Frame p of the loop; its end fades into what led up to its start, so the
// wrap is seamless.
inline void TransitionLooper::frame(uint32_t p, float& a, float& b) const {
    uint32_t at = start_ + p;
    if (at >= cap_) at -= cap_;
    a = float(buf_[2u * at]) * kS16;
    b = float(buf_[2u * at + 1u]) * kS16;
    const uint32_t left = len_ - p;   // frames to the loop point, this one included
    if (left <= kLoopFadeFrames) {
        uint32_t pre = start_ + cap_ - left;
        if (pre >= cap_) pre -= cap_;
        const float g = float(kLoopFadeFrames - left + 1u) / float(kLoopFadeFrames);
        a += (float(buf_[2u * pre]) * kS16 - a) * g;
        b += (float(buf_[2u * pre + 1u]) * kS16 - b) * g;
    }
}

void TransitionLooper::read(float* l, float* r, uint32_t n) {
    const uint32_t len = len_;
    if (!len) {
        for (uint32_t i = 0; i < n; ++i) l[i] = r[i] = 0.0f;
        return;
    }
    OT_SDRAM_ACCESS(2u * n);
    uint32_t p = loopPosition();
    for (uint32_t i = 0; i < n; ++i) {
        frame(p, l[i], r[i]);
        if (++p == len) p = 0;
    }
    pos_ = uint64_t(p) << 32;
}

// A pad pressed, changed or released, at the start of a block. One block later
// while the last jump still fades, or when the piece starts over in this one:
// there is one fade at a time.
void TransitionLooper::changeStutter() {
    const uint32_t want = stutReq_;
    if (want == stutLen_ || ghostLeft_ || (want && want < kStutterMin)) return;
    const uint64_t len = uint64_t(want) << 24;
    if (!stutLen_) {
        rep_ = run_ = pos_ % len;   // the piece already plays: nothing jumps
        stutFrom_ = pos_ - rep_;
    } else if (!want) {
        const uint64_t from = wrapped(stutFrom_ + rep_);
        if (from != pos_) jumpFrom(from);
    } else {
        // A shorter piece keeps the start; a longer one takes the start of the
        // piece of its own grid around it (lengths are rounded: a few frames
        // off count as on it).
        uint64_t back = 0;
        if (want > stutLen_) {
            const uint64_t near = uint64_t(4) << 32, off = (stutFrom_ + near) % len;
            if (off > 2u * near) back = off - near;
        }
        const uint64_t rep = (run_ + back) % len;
        if (len - rep <= inc_ * audio::kBlock) return;
        const uint64_t from = wrapped(stutFrom_ + rep_), to = wrapped(stutFrom_ - back + rep);
        if (from != to) jumpFrom(from);
        stutFrom_ -= back;
        run_ += back;
        rep_ = rep;
    }
    stutLen_ = want;
}

// The same at any speed, or a piece of it over and over.
void TransitionLooper::play(float* l, float* r, uint32_t n) {
    changeStutter();
    uint32_t jump = 0;   // frame of this block the fade starts (or goes on) at
    if (!stutLen_) {
        render(l, r, n, pos_);
    } else {
        const uint64_t end = uint64_t(stutLen_) << 24;
        const uint32_t k = rep_ + inc_ * n < end ? n : uint32_t((end - rep_ + inc_ - 1u) / inc_);
        render(l, r, k, wrapped(stutFrom_ + rep_));
        rep_ += inc_ * k;
        if (rep_ >= end) {
            jumpFrom(wrapped(stutFrom_ + rep_));
            jump = k;
            rep_ -= end;
            render(l + k, r + k, n - k, wrapped(stutFrom_ + rep_));
            rep_ += inc_ * (n - k);
        }
        run_ += inc_ * n;
    }
    if (ghostLeft_ && jump < n) {
        float a[kStutterFade], b[kStutterFade];
        const uint32_t m = ghostLeft_ < n - jump ? ghostLeft_ : n - jump;
        render(a, b, m, ghost_);
        for (uint32_t i = 0; i < m; ++i) {
            const float g = float(ghostLeft_ - i) * (1.0f / float(kStutterFade));
            l[jump + i] += (a[i] - l[jump + i]) * g;
            r[jump + i] += (b[i] - r[jump + i]) * g;
        }
        ghost_ = wrapped(ghost_ + inc_ * m);
        ghostLeft_ -= m;
    }
    pos_ += inc_ * n;
    if (loopPosition() >= len_) {   // the loop starts over
        pos_ -= uint64_t(len_) << 32;
        align_ = onBlocks_;
    }
}

void TransitionLooper::render(float* l, float* r, uint32_t n, uint64_t pos) const {
    if (!n) return;
    // Catmull-Rom through the four frames around the position: one more is read
    // per frame passed, straight from the ring outside the loop's faded end.
    const uint32_t len = len_, plain = len - kLoopFadeFrames, was = uint32_t(pos >> 32);
    uint32_t next = was ? was - 1u : len - 1u, runEnd = 0;
    const int16_t* s = nullptr;
    const auto fetch = [&](float& a, float& b) {
        if (next < runEnd) {
            a = float(s[0]) * kS16;
            b = float(s[1]) * kS16;
            s += 2;
            ++next;
            return;
        }
        frame(next, a, b);
        if (++next == len) next = 0;
        const uint32_t split = cap_ - start_;   // the loop's frame at the ring's start
        runEnd = next >= plain ? 0u : next < split && split < plain ? split : plain;
        s = &buf_[2u * (next < split ? start_ + next : next - split)];
    };
    float l0, l1, l2, l3, r0, r1, r2, r3;
    fetch(l0, r0);
    fetch(l1, r1);
    fetch(l2, r2);
    fetch(l3, r3);
    OT_SDRAM_ACCESS(2u * n + 8u);
    uint32_t frac = uint32_t(pos);
    const uint32_t incFrac = uint32_t(inc_), incInt = uint32_t(inc_ >> 32);
    for (uint32_t i = 0; i < n; ++i) {
        const float f = float(frac) * (1.0f / 4294967296.0f), f2 = f * f, f3 = f2 * f;
        const float w0 = f2 - 0.5f * (f3 + f), w3 = 0.5f * (f3 - f2), w1 = 1.5f * f3 - 2.5f * f2 + 1.0f;
        const float w2 = 1.0f - w0 - w1 - w3;
        l[i] = l0 * w0 + l1 * w1 + l2 * w2 + l3 * w3;
        r[i] = r0 * w0 + r1 * w1 + r2 * w2 + r3 * w3;
        const uint32_t old = frac;
        frac += incFrac;
        for (uint32_t k = incInt + (frac < old ? 1u : 0u); k; --k) {
            l0 = l1, l1 = l2, l2 = l3;
            r0 = r1, r1 = r2, r2 = r3;
            fetch(l3, r3);
        }
    }
}

template <int kType>
void TransitionLooper::runFilter(float* l, float* r, uint32_t n, const audio::FiltCoef& t, float wetTo) {
    audio::FiltRamp c(svf_[0].c, t, n);
    float l1 = svf_[0].s1, l2 = svf_[0].s2, r1 = svf_[1].s1, r2 = svf_[1].s2, wet = wet_;
    const float dw = (wetTo - wet) / float(n);
    for (uint32_t i = 0; i < n; ++i) {
        c.step();
        wet += dw;
        l[i] += (audio::sampleFilterStep<kType>(l[i], l1, l2, c.a1, c.a2, c.a3, c.k) - l[i]) * wet;
        r[i] += (audio::sampleFilterStep<kType>(r[i], r1, r2, c.a1, c.a2, c.a3, c.k) - r[i]) * wet;
    }
    svf_[0].s1 = audio::sampleFilterBound(l1);
    svf_[0].s2 = audio::sampleFilterBound(l2);
    svf_[1].s1 = audio::sampleFilterBound(r1);
    svf_[1].s2 = audio::sampleFilterBound(r2);
    svf_[0].c = t;
    wet_ = wetTo;
}

void TransitionLooper::applyFilter(float* l, float* r, uint32_t n) {
    const float was = filter_, d = filterTo_ - was;
    if (was == 0.0f && d == 0.0f) return;
    float step = d * kFilterLag;
    step = step > kFilterSlew ? kFilterSlew : step < -kFilterSlew ? -kFilterSlew : step;
    float x = std::fabs(d) < 0.002f ? was + d : was + step;
    if (was * x < 0.0f) x = 0.0f;   // from one filter to the other through none
    const bool low = was < 0.0f || x < 0.0f;
    const float at = std::fabs(x) / kFilterBlend;
    audio::FiltCoef t = svf_[0].c;
    if (x != was) t = audio::sampleFilterCoef(x == 0.0f ? (low ? 18000.0f : 20.0f) : loopFilterHz(x), kFilterReso);
    if (was == 0.0f) {
        svf_[0].reset();
        svf_[1].reset();
        svf_[0].c = t;
    }
    if (low) runFilter<0>(l, r, n, t, at < 1.0f ? at : 1.0f);
    else runFilter<1>(l, r, n, t, at < 1.0f ? at : 1.0f);
    filter_ = x;
}

// The loop (a, b) at its gain, over the mix at its own.
void TransitionLooper::mix(float* l, float* r, const float* a, const float* b, uint32_t n) {
    const float inv = 1.0f / float(n);
    float ga = gainLoop_, gb = gainMix_, gaTo = 1.0f, gbTo = 0.0f;
    if (fade_) {
        gaTo = 0.0f;
        gbTo = 1.0f;
        if (!mixing_) gb = 1.0f;   // the mix starts in this block
    } else {
        const float d = faderTo_ - fader_;
        fader_ += d > kFaderSlew ? kFaderSlew : d < -kFaderSlew ? -kFaderSlew : d;
        gaTo = quarterSine(1.0f - fader_);
        gbTo = quarterSine(fader_);
    }
    const float da = (gaTo - ga) * inv, db = (gbTo - gb) * inv;
    gainLoop_ = gaTo;
    gainMix_ = gbTo;
    float peak = 0.0f;
    for (uint32_t i = 0; i < n; ++i) {
        l[i] = l[i] * gb + a[i] * ga;
        r[i] = r[i] * gb + b[i] * ga;
        ga += da;
        gb += db;
        const float m = std::fabs(l[i]), q = std::fabs(r[i]);
        if (m > peak) peak = m;
        if (q > peak) peak = q;
    }

    // Two full mixes add up to more than full scale around the middle.
    if (mixing_ && (peak * guard_ > 1.0f || guard_ < 1.0f)) {
        float to = guard_ + kGuardRelease;
        if (to > 1.0f) to = 1.0f;
        if (to * peak > 1.0f) to = 1.0f / peak;
        if (fade_) to = 1.0f;   // the mix goes on without it
        const uint32_t ramp = to < guard_ ? kGuardAttack : n;
        const float dg = (to - guard_) / float(ramp);
        float g = guard_;
        for (uint32_t i = 0; i < n; ++i) {
            if (i < ramp) g += dg;
            l[i] *= g;
            r[i] *= g;
        }
        guard_ = to;
    }
    if (fade_) release();
}

}  // namespace ot
