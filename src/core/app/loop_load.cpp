// [I] "Loop Load" (not in stock): open a project while a loop of the current
// one keeps playing.
//
//   Armed     the pattern plays; when it next starts over with a whole pass
//             recorded, the looper freezes its end
//   Frozen    the loop replaces the mix; the main loop stops the sequencer
//             (no MIDI Stop, the clock runs on) and starts the Open job
//   Loading   the job runs (Loop Mix: on its own screen, without the popup)
//   Dropping  the new project starts where the loop next wraps (no MIDI
//             Start): its Song when the old one played its Song
//   Holding   the Open failed, or waits for an answer (changes made since it was
//             asked for): the loop plays until another Loop Load, Open, Play or
//             Stop
//
// "Loop Mix" waits for the player instead of Dropping:
//   Ready     the loop glides to the new project's tempo (pitch included) and
//             plays on. Where it wraps, the new project starts under it once
//             the crossfader has left the loop's end, or in its place after
//             dropLoop()
//   Mixing    both play, balanced by the crossfader. The loop ends where it
//             wraps, after dropLoop() or with the crossfader at the other end
//
// With Keep BPM the loop stays at its tempo in both, and the new project plays at
// that one (Sequencer::setTempoScale) until the loop has ended.
//
// Audio context: loopLoadDrop() and loopLoadBlock() from App::preBlock. Both
// sides write the state: the audio side to freeze, to drop and to cancel,
// the main loop to arm, to open and to cancel.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "app/app.h"
#include "model/project.h"
#include "sdram_bss.h"
#include "sequencer/seq_tables.h"
#include "ui/screens.h"

namespace ot {

namespace {
OT_SDRAM_BSS char g_loopFolder[mt::kFolderMax + 1];
OT_SDRAM_BSS char g_loopName[mt::kNameMax + 1];
OT_SDRAM_BSS char g_loopFrom[mt::kNameMax + 1];   // the project the loop comes from
constexpr float kMaxBlend = 1.12f;   // tempo ratio: about two semitones
constexpr float kGlideSteps = 16.0f;   // from one tempo to the other
constexpr uint32_t kTapeSteps = 8;   // until the tape has stopped
}  // namespace

const char* App::loopLoadRefusal() const {
    if (!loopBuffer_) return "Loop Load buffer is off (Config > General)";
    if (cfg.clockIn != 0) return "Loop Load needs the internal clock";
    if (rendering_ || sampleBankLent) return "Loop Load is not possible now";
    switch (loopState_) {
        case LoopLoad::Holding: return nullptr;
        case LoopLoad::Off:
        case LoopLoad::Armed:
        case LoopLoad::Frozen: break;
        default: return "Wait for the end of the loop";
    }
    if (!seq.isPlaying()) return "Loop Load needs a playing pattern";
    if (!loopSteps(uint32_t(seq.patternSteps()), seq.effectiveTempo(), looper.maxLoopFrames()))
        return "This pattern is too long to loop";
    return nullptr;
}

bool App::loopLoadAsked(const char* folder, const char* name, bool mix) const {
    const LoopLoad state = loopState_;
    return (state == LoopLoad::Armed || state == LoopLoad::Frozen) && mix == loopMix_ &&
           !std::strcmp(folder ? folder : "", g_loopFolder) && !std::strcmp(name, g_loopName);
}

bool App::startLoopLoad(const char* folder, const char* name, JobDoneFn done, void* ctx, bool mix) {
    if (loopLoadRefusal()) return false;
    if (!name || !name[0] || std::strlen(name) > mt::kNameMax) return false;
    if (folder && std::strlen(folder) > mt::kFolderMax) return false;
    // The memory check alone passes for a folder that is not there.
    if (!projectExists(folder && folder[0] ? folder : "Projects", name) || !projectFitsMemory(*this, folder, name))
        return false;
    std::snprintf(g_loopFolder, sizeof(g_loopFolder), "%s", folder ? folder : "");
    std::snprintf(g_loopName, sizeof(g_loopName), "%s", name);
    loopDone_ = done;
    loopCtx_ = ctx;
    loopMix_ = mix;
    loopDrop_ = false;
    loopBlend_ = true;   // until the new tempo is known
    loopUnsaved_ = unsaved_;
    // Armed or just frozen: only the main loop reads what was asked for.
    if (loopState_ == LoopLoad::Holding) {
        openBehindLoop();
    } else if (loopState_ == LoopLoad::Off) {
        loopBpm_ = seq.effectiveTempo();
        loopState_ = LoopLoad::Armed;
    }
    return true;
}

void App::cancelLoopLoad() {
    if (loopState_ == LoopLoad::Off) return;
    loopState_ = LoopLoad::Off;
    loopDrop_ = false;
    looper.fadeOut();
    seq.holdTransport(false);
    seq.holdClock(false);
    seq.lock(false);
}

void App::setLoopFader(float x) {
    if (loopMixing() && loopBlend_) looper.setFader(x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x);
}

void App::setLoopFilter(float x) {
    if (loopMixing()) looper.setFilter(x < -1.0f ? -1.0f : x > 1.0f ? 1.0f : float(std::lround(x * 100.0f)) * 0.01f);
}

// In 1/256 frame; doubled when too short to repeat, 0 when the loop is no longer.
uint32_t App::loopPiece(uint32_t twelfths) const {
    const uint64_t loop = uint64_t(looper.loopFrames()) << 8;
    const uint32_t steps = loopPulses_ / uint32_t(seq::kTicksPerStep / seq::kTicksPerExtClock);
    if (!twelfths || !steps || !loopMixing()) return 0;
    uint64_t len = loop * twelfths / (12u * steps);
    while (len && len < kStutterMin) len *= 2u;
    return len < loop ? uint32_t(len) : 0;
}

void App::setLoopStutter(uint32_t twelfths) { looper.setStutter(loopPiece(twelfths)); }

// A step of the loop in 1/256 frame; 0 without its screen.
uint32_t App::loopStep() const {
    const uint32_t steps = loopPulses_ / uint32_t(seq::kTicksPerStep / seq::kTicksPerExtClock);
    return steps && loopMixing() ? uint32_t((uint64_t(looper.loopFrames()) << 8) / steps) : 0;
}

void App::setLoopReverse(bool on) { looper.setReverse(on ? loopStep() : 0); }
void App::setLoopTape(bool on) { looper.setTape(on ? kTapeSteps * (loopStep() >> 8) : 0); }

const char* App::loopProjectName() const { return g_loopFrom; }
const char* App::loopNextName() const { return g_loopName; }

// Changes made while it was armed: the question any Open asks, over the loop. Its
// answer opens the project through startLoopLoad(); Cancel leaves the loop, and Play
// the old project.
void App::askBehindLoop() {
    std::snprintf(g_loopFrom, sizeof(g_loopFrom), "%s", project.name);
    seq.holdTransport(true);   // the MIDI slaves keep running
    seq.stop();
    seq.holdTransport(false);
    loopStops_ = seq.stopCount();
    loopState_ = LoopLoad::Holding;
    ui.switchTo(kModFile);
    static_cast<FileScreen*>(ui.screen(kModFile))->askThenLoopLoad(g_loopFolder, g_loopName, loopMix_);
}

void App::openBehindLoop() {
    if (loopState_ == LoopLoad::Frozen) std::snprintf(g_loopFrom, sizeof(g_loopFrom), "%s", project.name);
    loopState_ = LoopLoad::Loading;
    seq.holdTransport(true);   // the MIDI slaves keep running
    seq.stop();
    if (loopMix_) ui.switchTo(kModLoopMix);
    if (!startOpenProject(g_loopFolder, g_loopName, &App::loopLoadOpened, this)) loopLoadOpened(this, false);
    // The job stops the sequencer again on its way: held until it ends.
}

void App::loopLoadOpened(void* ctx, bool ok) {
    App& a = *static_cast<App*>(ctx);
    if (a.loopState_ == LoopLoad::Loading) {
        a.seq.holdTransport(false);
        // The Song's first pattern is opened here, so that playSong() has no
        // pattern to copy in the audio block. Not an edit: nothing to save.
        const uint8_t first = a.project.playlist[0];
        if (ok && a.loopSong_ && first && first != a.patternNumber()) {
            a.loadPattern(first, a.pattern(), true);
            a.project.setCurrentPattern(first);
            a.attachSequencer();
        }
        a.loopStops_ = a.seq.stopCount();
        if (!ok) {   // turned for the project that failed; out of reach while it holds
            a.looper.setFader(0.0f);
            a.looper.setFilter(0.0f);
        }
        if (ok && a.loopMix_) {
            a.loopRate_ = 0.0f;
            a.followTempo();
            a.seq.lock(true);   // a preview would end the loop
        }
        a.loopState_ = !ok ? LoopLoad::Holding : a.loopMix_ ? LoopLoad::Ready : LoopLoad::Dropping;
    }
    if (a.loopDone_) a.loopDone_(a.loopCtx_, ok);
}

void App::serviceLoopLoad() {
    switch (loopState_) {
        case LoopLoad::Frozen:
            // A Stop since the freeze wins over the Open.
            if (!seq.isPlaying() || seq.stopCount() != loopStops_) cancelLoopLoad();
            else if (unsaved_ && !loopUnsaved_) askBehindLoop();
            else openBehindLoop();
            break;
        case LoopLoad::Holding:
        case LoopLoad::Dropping:
            // Play or Stop from the user ends the loop. Not checked here in
            // Ready: the audio side may start the mix between the two reads.
            if (seq.isPlaying() || seq.stopCount() != loopStops_) cancelLoopLoad();
            break;
        case LoopLoad::Loading:
            if (seq.isPlaying()) cancelLoopLoad();
            break;
        default: break;
    }
}

void App::setLoopKeepsTempo(bool on) {
    if (loopState_ != LoopLoad::Mixing) loopKeep_ = on;
}

// Ready: the loop glides to the new project's tempo, also when it is edited, or
// with Keep BPM back to its own.
void App::followTempo() {
    const bool keep = loopKeep_ && seq.settings().clockIn == 0;   // an external clock may be at 0
    const float own = seq.unscaledTempo();
    seq.setTempoScale(keep ? loopBpm_ / own : 1.0f);
    const float rate = keep ? 1.0f : own / loopBpm_;
    if (rate == loopRate_) return;
    loopRate_ = rate;
    loopBlend_ = rate < kMaxBlend && rate * kMaxBlend > 1.0f;
    if (!loopBlend_) looper.setFader(0.0f);   // turned while it loaded: only a drop is left
    const bool there = keep && looper.rate() == 1.0f;
    looper.glideTo(loopBlend_ ? rate : 1.0f, there ? 1u : glideBlocks());
}

uint32_t App::glideBlocks() const { return uint32_t(kGlideSteps * loopStepFrames(loopBpm_)) / audio::kBlock; }

// After Keep BPM, every block: once the loop has ended the new project glides to
// its own tempo. Stopped, it is there at once.
void App::releaseTempo() {
    const float scale = seq.tempoScale();
    if (scale == 1.0f || loopState_ == LoopLoad::Ready || loopState_ == LoopLoad::Mixing) {
        tempoGlide_ = 0;
        return;
    }
    if (!tempoGlide_) tempoGlide_ = glideBlocks();
    const bool last = tempoGlide_ <= 1u || !seq.isPlaying();
    seq.setTempoScale(last ? 1.0f : scale + (1.0f - scale) / float(tempoGlide_));
    tempoGlide_ = last ? 0 : tempoGlide_ - 1u;
    engine.holdDelayTime();
}

void App::startBehindLoop() {
    seq.lock(false);
    seq.holdClock(false);
    seq.holdTransport(true);   // no MIDI Start: the slaves never stopped
    if (loopSong_ && project.playlist[0]) seq.playSong(0);
    else seq.play(0);
    seq.holdTransport(false);
}

void App::loopLoadDrop() {
    releaseTempo();
    const LoopLoad state = loopState_;
    if (state == LoopLoad::Off) return;
    if (sampleBankLent) {   // Games borrowed the memory the loop is in
        cancelLoopLoad();
        looper.release();
        return;
    }
    // Play or Stop from elsewhere: the main loop may be busy, so checked here.
    const bool stopped = seq.stopCount() != loopStops_;
    if (state == LoopLoad::Mixing) {
        if (!seq.isPlaying() || stopped) {
            cancelLoopLoad();
            return;
        }
        if (looper.atStart() && (loopDrop_ || looper.faderAtEnd())) {
            cancelLoopLoad();
            return;
        }
        // The loop follows the new project's tempo, also when a step sets it.
        const float rate = seq.effectiveTempo() / loopBpm_;
        looper.setRate(rate < 0.5f ? 0.5f : rate > 2.0f ? 2.0f : rate);
        return;
    }
    if (state != LoopLoad::Dropping && state != LoopLoad::Holding && state != LoopLoad::Ready) return;
    if (seq.isPlaying() || stopped) {
        cancelLoopLoad();
        return;
    }
    if (state == LoopLoad::Ready) followTempo();
    if (state == LoopLoad::Holding || !looper.atStart()) return;
    if (state == LoopLoad::Dropping || loopDrop_) {
        startBehindLoop();
        cancelLoopLoad();
    } else if (loopBlend_ && looper.fader() > 0.0f && !looper.gliding()) {
        startBehindLoop();
        loopStops_ = seq.stopCount();
        looper.startMix();
        loopState_ = LoopLoad::Mixing;
    }
}

// endedSteps, endedFrames: the pattern pass that ended before this block, else 0.
void App::loopLoadBlock(bool playing, uint32_t endedSteps, uint32_t endedFrames) {
    if (loopState_ == LoopLoad::Armed) {
        if (!playing) {
            loopState_ = LoopLoad::Off;
            return;
        }
        // The tempo the pattern ended on: its successor may set another.
        float bpm = loopBpm_;
        loopBpm_ = seq.effectiveTempo();
        if (!endedSteps || looper.recorded() <= kLoopGuardFrames) return;
        // The tempo gives the length to the frame, the blocks counted only to a
        // block at each end. Further apart, the tempo changed on the way: its average.
        if (std::fabs(float(endedSteps) * loopStepFrames(bpm) - float(endedFrames)) > 2.0f * float(audio::kBlock))
            bpm = float(endedSteps) * loopStepFrames(1.0f) / float(endedFrames);
        const uint32_t have = looper.recorded() - kLoopGuardFrames;
        const uint32_t max = have < looper.maxLoopFrames() ? have : looper.maxLoopFrames();
        const uint32_t steps = loopSteps(endedSteps, bpm, max);
        // Right after Play: wait for a whole pattern (or all the buffer can
        // hold of it) rather than loop a fragment.
        if (!steps || steps < loopSteps(endedSteps, bpm, looper.maxLoopFrames())) return;
        if (!looper.freeze(uint32_t(std::lround(float(steps) * loopStepFrames(bpm))))) return;
        loopBpm_ = bpm;
        loopSong_ = seq.isSongMode();
        loopStops_ = seq.stopCount();
        loopPulses_ = steps * uint32_t(seq::kTicksPerStep / seq::kTicksPerExtClock);
        loopPulse_ = 0;
        seq.holdClock(true);
        loopState_ = LoopLoad::Frozen;
    } else if (looper.frozen()) {
        // MIDI clock from the loop until the new project starts (holdClock): in
        // step with what is heard, at any speed. The new project's first clock
        // takes the place of the loop's.
        const uint32_t pulse = looper.loopPosition() * loopPulses_ / looper.loopFrames();
        if (pulse != loopPulse_ && loopState_ != LoopLoad::Mixing) seq.sendClock();
        loopPulse_ = pulse;
    }
}

}  // namespace ot
