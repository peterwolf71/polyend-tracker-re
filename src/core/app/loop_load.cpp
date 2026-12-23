// [I] "Loop Load" (not in stock): open a project while a loop of the current
// one keeps playing.
//
//   Armed     the pattern plays; when it next starts over with a whole pass
//             recorded, the looper freezes its end
//   Frozen    the loop replaces the mix; the main loop stops the sequencer
//             (no MIDI Stop, the clock runs on) and starts the Open job
//   Loading   the job runs
//   Dropping  the new project starts where the loop next wraps (no MIDI
//             Start): its Song when the old one played its Song
//   Holding   the Open failed: the loop plays until another Loop Load, Open,
//             Play or Stop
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

namespace ot {

namespace {
OT_SDRAM_BSS char g_loopFolder[mt::kFolderMax + 1];
OT_SDRAM_BSS char g_loopName[mt::kNameMax + 1];
}  // namespace

bool App::startLoopLoad(const char* folder, const char* name, JobDoneFn done, void* ctx) {
    if (!loopBuffer_ || cfg.clockIn != 0 || rendering_ || sampleBankLent) return false;
    if (!name || !name[0] || std::strlen(name) > mt::kNameMax) return false;
    if (folder && std::strlen(folder) > mt::kFolderMax) return false;
    const bool holding = loopState_ == LoopLoad::Holding;
    if (!holding && (loopState_ != LoopLoad::Off || !seq.isPlaying())) return false;
    // The memory check alone passes for a folder that is not there.
    if (!projectExists(folder && folder[0] ? folder : "Projects", name) || !projectFitsMemory(*this, folder, name))
        return false;
    if (!holding && !loopSteps(uint32_t(pattern().tracks[0].lastStep) + 1u, seq.effectiveTempo(), looper.maxLoopFrames()))
        return false;
    std::snprintf(g_loopFolder, sizeof(g_loopFolder), "%s", folder ? folder : "");
    std::snprintf(g_loopName, sizeof(g_loopName), "%s", name);
    loopDone_ = done;
    loopCtx_ = ctx;
    if (holding) {
        openBehindLoop();
    } else {
        loopBpm_ = seq.effectiveTempo();
        loopState_ = LoopLoad::Armed;
    }
    return true;
}

void App::cancelLoopLoad() {
    if (loopState_ == LoopLoad::Off) return;
    loopState_ = LoopLoad::Off;
    looper.release();
    seq.holdTransport(false);
}

void App::openBehindLoop() {
    loopState_ = LoopLoad::Loading;
    seq.holdTransport(true);   // the MIDI slaves keep running
    seq.stop();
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
        a.loopState_ = ok ? LoopLoad::Dropping : LoopLoad::Holding;
    }
    if (a.loopDone_) a.loopDone_(a.loopCtx_, ok);
}

void App::serviceLoopLoad() {
    switch (loopState_) {
        case LoopLoad::Frozen:
            // A Stop since the freeze wins over the Open.
            if (!seq.isPlaying() || seq.stopCount() != loopStops_) cancelLoopLoad();
            else openBehindLoop();
            break;
        case LoopLoad::Holding:
        case LoopLoad::Dropping:
            // Play or Stop from the user ends the loop.
            if (seq.isPlaying() || seq.stopCount() != loopStops_) cancelLoopLoad();
            break;
        case LoopLoad::Loading:
            if (seq.isPlaying()) cancelLoopLoad();
            break;
        default: break;
    }
}

void App::loopLoadDrop() {
    if (loopState_ == LoopLoad::Off) return;
    if (sampleBankLent) {   // Games borrowed the memory the loop is in
        cancelLoopLoad();
        return;
    }
    // Play or Stop from elsewhere: the main loop may be busy, so checked here.
    if ((loopState_ == LoopLoad::Dropping || loopState_ == LoopLoad::Holding) &&
        (seq.isPlaying() || seq.stopCount() != loopStops_)) {
        cancelLoopLoad();
        return;
    }
    if (loopState_ != LoopLoad::Dropping || looper.loopPosition() >= audio::kBlock) return;
    seq.holdTransport(true);   // no MIDI Start: the slaves never stopped
    if (loopSong_ && project.playlist[0]) seq.playSong(0);
    else seq.play(0);
    seq.holdTransport(false);
    looper.releaseFading();
    loopState_ = LoopLoad::Off;
}

// endedSteps: length of the pattern that ended before this block, else 0.
void App::loopLoadBlock(bool playing, uint32_t endedSteps, float seconds) {
    if (loopState_ == LoopLoad::Armed) {
        if (!playing) {
            loopState_ = LoopLoad::Off;
            return;
        }
        // The tempo the pattern ended on: its successor may set another.
        const float bpm = loopBpm_;
        loopBpm_ = seq.effectiveTempo();
        if (!endedSteps || looper.recorded() <= kLoopGuardFrames) return;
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
        loopState_ = LoopLoad::Frozen;
    } else if (loopState_ != LoopLoad::Off && !playing) {
        seq.freeClock(seconds, loopBpm_);
    }
}

}  // namespace ot
