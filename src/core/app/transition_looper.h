// [I] "Loop Load" transition looper (not in stock): the master mix is recorded
// into a ring while the sequencer plays; freeze() turns its end into a loop
// that can play while the next project loads, then be mixed with it. The ring
// is held out of the sample bank (App::applyStreamOption), so a bank clear
// leaves it alone.
//
// Audio context: loopBlock() (the engine's loop deck, after the mix) and all
// of the rest that changes something, except setBuffer() (main loop, only while
// the deck is detached)
// and glideTo(), setFader(), setFilter(), setStutter(), setReverse(), setTape()
// and fadeOut(), which leave a request.
#pragma once

#include <cstddef>
#include <cstdint>

#include "audio/dsp.h"
#include "audio/engine.h"

namespace ot {

// Stereo int16 at the device rate: about 8.9 s, 1.5 MB.
constexpr uint32_t kLoopBufferFrames = 393216;
constexpr size_t kLoopBufferSamples = size_t(kLoopBufferFrames) * 2u;
constexpr uint32_t kLoopFadeFrames = 128;    // crossfade at the loop point
constexpr uint32_t kLoopGuardFrames = 256;   // kept before the loop for it
constexpr uint32_t kStutterFade = 64;        // crossfade at each jump of an effect
constexpr uint32_t kStutterMin = 512u << 8;  // shortest piece (1/256 frame): one jump a block

// Audio frames in one pattern step. The sequencer advances 128 / 44122.65 s
// per 128-frame block, so its seconds are counted at that rate. Swing
// averages out over an even number of steps.
float loopStepFrames(float bpm);

// Loop length in steps: the pattern, else it halved as long as that stays a
// whole number of steps. 0: nothing fits.
uint32_t loopSteps(uint32_t patternSteps, float bpm, uint32_t maxFrames);

// Cutoff of the DJ filter at x: a low-pass from 18 kHz at the centre to 100 Hz
// at -1, a high-pass from 20 Hz to 8 kHz at 1.
float loopFilterHz(float x);

class TransitionLooper final : public audio::ILoopDeck {
public:
    // buf: 2 * frames int16, interleaved L/R; nullptr: none. The same buffer
    // again keeps its contents (a project load re-applies the carve).
    void setBuffer(int16_t* buf, uint32_t frames);
    // Off -> on starts the ring over: what it held is not contiguous any more.
    // No effect while a loop is frozen.
    void setRecording(bool on);
    void tapBlock(const float* l, const float* r, uint32_t n);
    // Records the mix, replaces it with the loop, or mixes the two.
    bool loopBlock(float* l, float* r, uint32_t n) override;

    uint32_t recorded() const { return filled_; }
    // Longest loop freeze() accepts in this buffer.
    uint32_t maxLoopFrames() const { return cap_ > kLoopGuardFrames ? cap_ - kLoopGuardFrames : 0; }
    // The last `frames` recorded become the loop; recording stops. False when
    // less than that (plus the guard) has been recorded. The next block fades from
    // the mix, which goes on in it, into the loop.
    bool freeze(uint32_t frames);
    bool frozen() const { return len_ != 0 && !fade_; }
    uint32_t loopFrames() const { return len_; }
    uint32_t loopPosition() const { return uint32_t(pos_ >> 32); }   // next frame of the loop
    // The loop started over within the last block (or starts in this one).
    bool atStart() const { return len_ && pos_ < inc_ * audio::kBlock; }
    // The next n frames of the loop at its own speed (silence when none is frozen).
    void read(float* l, float* r, uint32_t n);
    void release();   // drop the loop and start the ring over
    // The loop fades out over the mix in the next block, then release().
    void fadeOut() {
        if (len_) fade_ = true;
    }

    // Playback speed (1 = as recorded; the pitch follows) reached over
    // `blocks` blocks. From then on the loop point falls on a block boundary,
    // where a sequencer can start with it: each pass is stretched by at most
    // half a block for that.
    void glideTo(float rate, uint32_t blocks);
    bool gliding() const { return glideReq_ > 0.0f || glideLeft_ != 0; }
    float rate() const { return rate_; }
    // Once mixing: the speed at once, exactly.
    void setRate(float rate);

    // The engine's mix joins the loop, balanced by the crossfader (0 the loop
    // alone .. 1 the mix alone, equal power). Before that the loop replaces it.
    void startMix();
    void setFader(float x) { faderTo_ = x; }
    float fader() const { return faderTo_; }
    bool faderAtEnd() const { return fader_ >= 1.0f; }
    // DJ filter on the loop, not on the mix: -1 low-pass .. 0 off .. 1 high-pass.
    void setFilter(float x) { filterTo_ = x; }
    float filter() const { return filterTo_; }
    // Effects held on the loop. It runs on under them (loopPosition()): that is
    // where it is heard again afterwards. heardPosition(): the frame heard next.
    // Stutter: the piece of the loop that is playing repeats, `len` long (1/256
    // frame, from kStutterMin; 0 = off), on a grid of such pieces from the loop's
    // start.
    void setStutter(uint32_t len) { stutReq_ = len; }
    bool stuttering() const { return head_.len != 0; }
    uint32_t pieceStart() const { return uint32_t(head_.from >> 32); }   // frames, while stuttering()
    uint32_t pieceFrames() const { return uint32_t(head_.len >> 32); }
    // Reverse: the loop, or the piece that repeats, plays backwards. `beat` (1/256
    // frame, 0 = off): a beat on that grid is still heard on it, so up to half of
    // one is skipped to turn round. A piece still starts over when it did.
    void setReverse(uint32_t beat) { revReq_ = beat; }
    bool reversed() const { return head_.back; }
    // Tape stop: what is heard slows down to a stop, pitch included, over the time
    // `frames` of the loop take (0 = off). A pad or Reverse that changes under it is
    // heard once it is let go.
    void setTape(uint32_t frames) { tapeReq_ = frames; }
    bool taped() const { return taped_; }
    uint32_t heardPosition() const { return uint32_t(place(taped_ ? tape_ : head_) >> 32); }

    // Average level (0..1, both channels) of the loop's frames from .. from + n,
    // one in four read. Main loop: the audio side only reads a frozen loop.
    float level(uint32_t from, uint32_t n) const;

private:
    // What is heard: the whole loop or a piece of it, forwards or backwards. 32.32 frames.
    struct Head {
        uint64_t from = 0;   // start of the piece in the loop
        uint64_t len = 0;    // of the piece; 0: the whole loop
        uint64_t at = 0;     // place in it
        bool back = false;
    };
    static uint64_t within(uint64_t at, uint64_t end) {   // at most one turn below 0 or past the end
        return int64_t(at) < 0 ? at + end : at >= end ? at - end : at;
    }
    uint64_t loopEnd() const { return uint64_t(len_) << 32; }
    uint64_t place(const Head& h) const { return within(h.from + h.at, loopEnd()); }
    void frame(uint32_t p, float& a, float& b) const;
    void stepRate();
    void play(float* l, float* r, uint32_t n);
    void hear(Head& h, float* l, float* r, uint32_t n, uint64_t inc);
    void render(float* l, float* r, uint32_t n, uint64_t pos, int64_t step) const;
    void playTape(float* l, float* r, uint32_t n);
    void changeEffects();
    void setPiece(Head& h, uint64_t& run, uint64_t len, uint64_t base) const;
    void jumpFrom(uint64_t pos, int64_t step, float gain = 1.0f) {
        ghost_ = pos;
        ghostStep_ = step;
        ghostGain_ = gain;
        ghostLeft_ = kStutterFade;
    }
    void applyFilter(float* l, float* r, uint32_t n);
    template <int kType>
    void runFilter(float* l, float* r, uint32_t n, const audio::FiltCoef& t, float wetTo);
    void mix(float* l, float* r, const float* a, const float* b, uint32_t n);

    int16_t* buf_ = nullptr;
    uint32_t cap_ = 0;
    uint32_t write_ = 0;
    volatile uint32_t filled_ = 0;
    uint32_t start_ = 0;
    volatile uint32_t len_ = 0;
    uint32_t glideLeft_ = 0;     // blocks
    uint64_t pos_ = 0;           // 32.32 frames
    uint64_t inc_ = 1ull << 32;  // per output frame
    float rate_ = 1.0f, rateTo_ = 1.0f, rateStep_ = 0.0f;
    volatile float glideReq_ = 0.0f;
    uint32_t glideBlocks_ = 0;
    volatile float faderTo_ = 0.0f;
    float fader_ = 0.0f;
    float gainLoop_ = 1.0f, gainMix_ = 0.0f;   // at the end of the last block
    float guard_ = 1.0f;                       // keeps the sum under full scale
    volatile float filterTo_ = 0.0f;
    float filter_ = 0.0f, wet_ = 0.0f;   // at the end of the last block
    audio::SampleFilter svf_[2];         // left, right; the coefficients in the first
    volatile uint32_t stutReq_ = 0, revReq_ = 0;   // 1/256 frame
    volatile uint32_t tapeReq_ = 0;                // frames
    Head head_;
    Head tape_;              // heard instead of it while taped_
    uint32_t tapeLen_ = 0;
    float speed_ = 0.0f, tapeGain_ = 0.0f;   // of tape_, at the end of the last block
    uint64_t run_ = 0;       // 32.32 frames the piece has played: when it starts over
    uint64_t mirror_ = 0;    // reversed: heard at mirror_ - pos_
    uint64_t ghost_ = 0;     // what a jump left, fading out
    int64_t ghostStep_ = 0;
    float ghostGain_ = 1.0f;
    uint32_t ghostLeft_ = 0;   // frames
    bool taped_ = false;
    bool recording_ = false;
    volatile bool fade_ = false;
    bool mixing_ = false;
    bool enter_ = false;      // the loop's first block
    bool onBlocks_ = false;   // glideTo(): loop point on a block boundary
    bool align_ = false;      // ... to work out for the rest of this pass
};

}  // namespace ot
