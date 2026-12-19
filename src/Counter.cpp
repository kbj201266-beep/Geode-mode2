// Window frame counter + replay files.
//
// Modes (like a bot menu):  Disabled / Record / Playback
//  - Record:   choose it and resume - the level restarts by itself and every click is stored. Practice mode is
//              fine: when you respawn at a checkpoint, the replay is cut back to that frame and continues.
//              Finish the level to end the recording.
//  - Playback: the replay is played back by the mod, on exactly the frames it was recorded on.
//              "Ignore Inputs" blocks your own clicks meanwhile.
//  - Count:    1) one normal run of the replay from the level start. It records the player's path, where every
//                 click and release happened, and saves a checkpoint a few frames before every click.
//                 If the replay dies somewhere, the clicks before that point are still counted.
//              2) for every click: respawn at the checkpoint before it and
//                   - first replay it UNCHANGED (control run). If that does not survive, the checkpoint is not
//                     exact: the frame offset is re-calibrated (0, +1, -1), and if it still fails this click is
//                     counted with full level restarts instead. This is what guarantees correct windows - before,
//                     a broken checkpoint made every shift die, so every click showed "1".
//                   - shift the click (with its release) earlier / later by 1,2,3... frames  -> click window
//                   - shift only the release earlier / later                                 -> release window
//                 A shift "works" if the player survives until the NEXT INPUT THAT MATTERS (like NaN's counter):
//                 a ship / wave / robot press until its own release, a release or any other press until the
//                 next press. window = early + late + 1 (with decimals: measured between frames).
//                 The respawn goes through the game's own practice respawn (resetLevel with our checkpoint),
//                 so every object, orb, trigger and moving block is reset exactly like a real respawn.
//              3) when done, the level restarts from the beginning and the bot plays the replay (Playback).
//   The first run follows the recording (its recorded path, or the frame fixes of older replays), so a replay
//   recorded in practice mode is counted to the end; a trial follows it only until just before the input
//   it tests. A click that a checkpoint / restart cannot reproduce is tried following the recording right up to
//   the click, and if even that fails it is counted against the unchanged run's end ("~") - never skipped.
//   Speed: while counting, the game is stepped as many times per rendered frame as fit into ~14 ms (only one
//   picture is drawn per frame), so counting runs as fast as the device allows.
//  - Play:     while you (or the bot) play, every click / release shows its window one by one as you reach it.
// Replays are text files in <save dir>/replays/<name>.ktr:
//   1 inputs "frame:down:p1;"            2 click results "frame:early:late:counted;"
//   3 click positions "x,y;"             4 path "x,y;"
//   5 release results "early:late:counted;"   6 release positions "x,y;"
#include "Common.hpp"
#include "PlayerState.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <sstream>
#include <type_traits>

using namespace geode::prelude;

namespace kt::counter {

namespace {
    // search up to 24 frames each way, but stop as soon as the window reaches 25 (25+ is not shown): every
    // window of 24 frames or less is measured exactly. Before, at most 12 each way: windows above 12 were cut.
    constexpr int kMaxSide = kMaxShownWindow;
    // TPS has no upper limit any more (before: 2000). This only keeps the numbers inside an int.
    constexpr int kMaxTps = 1000000000;
    constexpr float kNoPos = -1e9f;
    constexpr size_t kMaxLines = 16;     // trial lines kept on screen for the current click
    constexpr int kCalib[3] = {0, 1, -1};   // frame offsets tried when the control run from a checkpoint fails

    enum class Phase { Idle, Baseline, Trial };
    // sides of one click: 0 click earlier, 1 click later, 2 release earlier, 3 release later, 4 control (unchanged)
    // 5..8: the same four edges measured with decimals (see "Decimal windows" below)
    enum Side { DownEarly = 0, DownLate = 1, RelEarly = 2, RelLate = 3, Control = 4,
                RefDownEarly = 5, RefDownLate = 6, RefRelEarly = 7, RefRelLate = 8 };
    bool isRefine(int side) { return side >= RefDownEarly; }

    // Decimal windows: after the whole-frame edge of a side is found (frame N works, N+1 dies), the edge is
    // searched between them with the input placed BETWEEN two frames, exactly like Click Between Frames: the
    // tick of the input runs as one normal game step, only the players' movement is split - up to the exact
    // moment, the input, the rest (a buffering player, e.g. a cube in the air, gets the input at the start of the
    // tick, like in CBF). Binary search, kRefineSteps runs per edge -> 1/4096 frame (about 0.001 ms at 240 TPS),
    // so all 3 decimals shown are real (like NaN's "(3.451) w/ CBF").
    // How the decimal window relates to the whole-frame one: whole = N frames that work (N = early + late + 1);
    // CBF = the length of the time span that works (early + late + both decimal parts), always within N - 1 and
    // N + 1. A click that CBF buffers has whole steps only, so there CBF = whole.
    // (Before, the decimal runs asked the game for 8 small steps per frame, but GD rounds every update to whole
    // 1/240 s ticks - nothing was really split and the decimals came out in coarse 1/8 steps like .38 / .50.)
    // 12 halvings: each edge to 1/4096 frame, so the window (two edges) is right to about 0.0003 frame and a 3rd
    // decimal shown is real (before: 10 halvings, 1/1024 frame - the 3rd decimal could be off by 1)
    constexpr int kRefineSteps = 12;
    constexpr double kEdgeEps = 1.0 / 4096.0;  // "just past the edge" / "just before the next frame"
    // v2.0.1: up to 10 decimals. With 0-3 frame / ms decimals everything stays exactly as before (12 halvings,
    // 1/4096 frame). More decimals: more halvings, so every decimal shown is measured - 4 decimals 16 runs per edge
    // ... 10 decimals 36 runs (2^-36 frame). GD's physics are floats (about 7 digits): from the 8th decimal on the
    // edge is where the game's own rounding flips - still the same every time, but finer than any real input.
    int refineSteps() {
        auto& c = Cfg::get();
        int d = std::max(c.decFrames, c.decMs);
        if (d <= 3) return kRefineSteps;
        return std::min(36, static_cast<int>(std::ceil(d * 3.3219280948873622)) + 2);
    }
    constexpr int kConverge = 4;         // a shifted run that matches the unshifted one this many ticks: survived

    constexpr int kSurvive = 120;        // the first (unchanged) run plays this many ticks past the last input

    struct Click {
        int down = 0;        // index into macro
        int rel = -1;        // index of the matching release (-1 = held to the end)
        // A moved input "works" if the player survives until the NEXT INPUT THAT MATTERS (like NaN's counter):
        // each later input has its own window, so a crash that a later input could avoid is not this one's.
        //   checkFrame: for the press - its own release where the release matters (ship, wave, robot),
        //               otherwise the next press
        //   relCheck:   for the release - the next press
        // Before, every moved input also had to survive 120 ticks with all later inputs unchanged; in a wave the
        // later corners then crashed and the windows came out about half of NaN's.
        int checkFrame = 0;
        int relCheck = 0;
        int nextPress = 0;   // frame of the next press (inputs may not be moved past it)
    };

    // full player state saved with every checkpoint: see PlayerState.hpp

    struct S {
        Mode mode = Mode::Disabled;
        std::vector<Input> macro;
        std::vector<Click> clicks;
        std::vector<Result> results;
        std::vector<Cue> cues;               // finished windows in frame order (live display)
        int multiGapUsed = -1;               // the multi-press gap the cues were marked with
        int cueKeyUsed = -1;                 // CBF Count / Count every click the cues were built with
        int approx = 0;                      // clicks counted against the unchanged run's own end (see finish)
        int unit = 1;                        // ticks per counted frame (replay TPS / 240), see Result::unit
        size_t cueCursor = 0;                // cues already reached in this attempt
        int lastCue = -1;
        std::vector<int> downToClick;        // macro index -> click index (-1 = not a click press)
        std::vector<int> relToClick;         // macro index -> click index (-1 = not a click release)
        std::vector<CCPoint> clickPos;       // where each press happened (from the counting run)
        std::vector<CCPoint> relPos;         // where each release happened
        std::vector<CCPoint> path;           // player path from the counting run
        int lastPathFrame = -1;
        int version = 0;                     // bumps whenever the overlay must redraw
        int trialSerial = 0;                 // bumps whenever the finished trial lines change

        std::vector<CheckpointObject*> cps;  // retained checkpoint a few frames before each click
        std::vector<int> cpFrame;            // planned frame of each checkpoint
        std::vector<int> cpAt;               // frame it was really taken on
        std::vector<PState> cpP1, cpP2;      // full player state at that moment (see PState)
        int pendingIdx = -1;                 // which checkpoint is being loaded
        std::vector<char> relMatters;        // per click: the release changes the path (ship, wave, robot)
        // per click: -1 not tested, 1 checkpoint replays exactly, 0 checkpoint broken -> testing a full restart,
        //            2 full restart verified, 5 full restart that follows the recording up to the click itself
        //            (tried when 2 fails), 4 counted against the unchanged run's own end (when 5 fails too).
        //            3 ("not reproducible, skipped") is not used any more: every click is counted.
        std::vector<signed char> cpOk;
        int broken = 0;                      // clicks that could not be reproduced
        std::vector<std::string> notes;      // per click: how it was counted (Copy Info)
        int lastDeathFrame = -1, lastDeathId = -1;
        std::string lastTrial;               // shown under the counting text
        size_t nextCp = 0;
        int frameShift = 0;                  // added to the game's frame counter after a checkpoint respawn
        int pendingCp = -1;                  // frame of the checkpoint that is being loaded right now
        int calibIdx = 0;                    // which kCalib value the control run uses
        int bestShift = 0;                   // the calibration that worked last (tried first for the next click)
        int fallbacks = 0;                   // clicks that had to be counted with full restarts
        bool reached = false;                // the current run survived until its check frame
        std::vector<CCPoint> trialPath;      // path of the running trial
        std::vector<TrialLine> lines;        // finished trials of the current click

        std::vector<std::string> names;      // replay files on disk
        int sel = 0;

        bool armed = false, recording = false;
        Phase phase = Phase::Idle;
        bool needReset = false, trialDead = false, completed = false, injecting = false;
        bool restartAfter = false;           // put the player back at the level start on the next frame
        bool quietRestart = false;           // that restart ends a count: it is not one of your attempts
        bool cardHold = false;               // the title card after a count is on screen: the level waits
        bool musicAfterCard = false;         // the music was stopped for the card: start it with the level
        bool ownReset = false;               // a reset done by the counter itself is running right now
        int stepFrame = 0;                   // frame number of the physics step being processed right now
        bool inStep = false;                 // inside a physics step right now (between beforeStep and afterStep)
        // clicks that came in between two physics steps: they belong to the NEXT step and get its frame there.
        // Before, they got the frame of the step before, so the bot pressed one tick too early.
        std::vector<std::pair<bool, bool>> pendingRec;    // {down, p1}

        // practice fix while recording: the full player state of every practice checkpoint, put back when you
        // respawn there - like a continuous run, so the recorded bot replays it the same way from the start
        std::map<CheckpointObject*, std::pair<PState, PState>> practice;
        CheckpointObject* practiceCp = nullptr;   // checkpoint loaded by the respawn being processed right now
        std::string levelName;               // name of the level being played (new recordings are named after it)
        // Recording keeps the attempt that got FURTHEST. Before, a death in normal mode started the recording
        // over and only the last attempt was saved - usually a short one with a single click.
        std::vector<Input> best;
        int bestFrame = -1;

        // TPS the replay was recorded at: frames only mean the same thing at the same TPS, so counting and
        // playback switch the game to it
        int replayTps = 240;

        // bot frame fix: the players' state at the start of the current step (taken once per frame)
        struct Snap { float x = 0.f, y = 0.f, rot = 0.f; double yv = 0.0; bool ok = false; };
        Snap snap[2];
        int snapFrame = -1;
        // The whole recorded path, one entry per tick (index = frame): playback puts the player exactly there
        // every tick, so the bot follows the recording exactly - nothing can drift between two clicks.
        struct TrackPt { Snap p[2]; };
        std::vector<TrackPt> track;
        std::vector<TrackPt> bestTrack;      // the path of the furthest attempt (see best)

        std::vector<Input> trial;           // what is injected (macro for playback, shifted macro for counting)
        size_t cursor = 0;
        int checkFrame = 0;
        // Counting follows the recording (recorded path / frame fixes) on every frame before this one. The first
        // run (baseline) follows it all the way, a trial only until just before the input it tests. Before, the
        // counter replayed the inputs with raw physics: a replay recorded in practice mode drifts a little at every
        // respawn, died somewhere in the middle, and nothing after that point was ever counted.
        int fixUntil = 0;
        int lastInputFrame = 0;              // frame of the replay's last input
        bool canFix = false;                 // the replay has a recorded path or frame fixes
        int glitches = 0;                    // deaths the baseline passed because the recording passed there
        int k = 0, dir = 0, off = 0;
        // decimal windows: the running trial puts its moved input(s) between two frames (see kRefineSteps)
        bool refining = false;
        double refLo = 0.0, refHi = 1.0, refMid = 0.5;   // binary search, in frames past the whole-frame edge
        int refPhase = 2;                    // 0 far end, 1 near end, 2 binary search (see refineResult)
        int refIter = 0;
        int refSteps = kRefineSteps;         // halvings of this edge (see refineSteps)
        double refEps = kEdgeEps;            // "just past the edge" of this edge: 2^-refSteps frame
        struct Split { int tick; double tau; bool down; bool p1; };   // input at time tick + tau
        std::vector<Split> splits;
        size_t splitIdx = 0;
        bool splitBroken = false;            // the game did not split the tick as asked: result unknown
        bool splitMoving = true;             // the moved input's player moved in parts (not buffering), see Hooks.cpp
        int refineFails = 0;                 // broken splits in this count (v2.0.4: only an edge stays whole)
        int refineGood = 0;                  // decimal runs that worked in this count
        int refRetry = 0;                    // reruns of the current decimal run after a broken split
        bool refineOff = false;
        float lastX = 0.f, tickDx = 0.f;     // player x before this tick, and how far it moved in one tick
        int lastXFrame = -1;
        bool sideDied = false;               // the whole-frame search of this side ended with a death

        // Faster counting: the unshifted run of a click (control run) is remembered tick by tick. A shifted run
        // whose player is back in exactly the same state for kConverge ticks will do exactly the same from then
        // on - it survived, no need to play it to the end.
        struct Sig { float x, y; double yv; unsigned flags; };
        std::vector<Sig> ctrl;
        int ctrlBase = 0;
        bool ctrlOk = false;
        int convergeFrom = INT_MAX, convergeRun = 0;
        int convergedRuns = 0;               // statistics for the log
        int limit = 0;                       // clicks that can be counted (all, or those before the replay dies)
        int deathFrame = 0;
        std::chrono::steady_clock::time_point t0;
        std::string msg = "Idle";
    } s;

    bool active() { return s.phase != Phase::Idle; }
    bool playing() { return s.mode == Mode::Playback && !s.macro.empty() && !active(); }
    // GD's progress counter (m_currentProgress) goes up by 2 for every physics tick: every recording shows the
    // player moving only on every second value. Before, the counter used it as "frames", so every shift was
    // half a tick - a shift of 1 did nothing, every window came out about twice as big (often 25+, hidden).
    // Now everything works in real ticks: progress / step. The step is measured while playing (2 at 240 TPS).
    double g_progStep = 2.0;
    int g_lastProg = -1;
    int g_stepHist[16] = {2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2};
    int g_stepIdx = 0;
    int g_learnSkip = 0;                  // steps right after a reset / respawn that are not measured
    int rawFrame(GJBaseGameLayer* l) {
        return static_cast<int>(std::floor(static_cast<double>(l->m_gameState.m_currentProgress) / g_progStep + 0.5));
    }
    // The tick size from the last 16 steps. Before, it was their plain average: ONE odd step (a respawn in
    // practice mode, a half step) made it 1/16 smaller for the next 16 steps, and since frame = progress / step
    // every frame number jumped by progress / 32 - about 63 frames at frame 2000, 290 at frame 9000. Inputs you
    // made right after a practice respawn got those wrong frames, the recording came out of order, and the
    // counter then refused every shift ("would cross another input": every window 1 frame). Now, when nearly
    // every step moved the same whole amount (2 at 240 TPS), exactly that amount is the step.
    double stableStep() {
        int sum = 0;
        int cnt[9] = {};
        for (int v : g_stepHist) {
            sum += v;
            if (v >= 1 && v <= 8) ++cnt[v];
        }
        double mean = sum / 16.0;
        int mode = 1;
        for (int v = 2; v <= 8; ++v) if (cnt[v] > cnt[mode]) mode = v;
        if (cnt[mode] >= 12 && std::fabs(mean - mode) <= 0.25) return static_cast<double>(mode);
        return mean;                      // a TPS whose steps really differ (e.g. 1, 1, 2): the average
    }
    // once per physics step: how much the progress counter moves per tick (not measured while the player is
    // dead or in the first steps after a respawn - those are no normal ticks)
    void learnStep(GJBaseGameLayer* l) {
        int p = static_cast<int>(l->m_gameState.m_currentProgress);
        bool dead = l->m_player1 && l->m_player1->m_isDead;
        bool measure = !dead && g_learnSkip <= 0;
        if (g_learnSkip > 0) --g_learnSkip;
        if (measure && g_lastProg >= 0 && p != g_lastProg) {
            int d = p - g_lastProg;
            if (d >= 1 && d <= 8) {           // not a reset / checkpoint jump
                g_stepHist[g_stepIdx++ % 16] = d;
                g_progStep = stableStep();
            }
        }
        g_lastProg = p;
    }
    int frameOf(GJBaseGameLayer* l) { return rawFrame(l) + (s.phase != Phase::Idle ? s.frameShift : 0); }

    // the player's state in one number set, to see whether a shifted run is back on the unshifted one
    S::Sig sigOf(PlayerObject* p) {
        unsigned f = 0;
        int bit = 0;
        for (bool b : {p->m_isShip, p->m_isBird, p->m_isBall, p->m_isDart, p->m_isRobot, p->m_isSpider, p->m_isSwing,
                       p->m_isUpsideDown, p->m_isOnGround, p->m_isDashing, p->m_isSideways, p->m_isGoingLeft})
            f |= (b ? 1u : 0u) << bit++;
        auto pos = p->getPosition();
        return {pos.x, pos.y, p->m_yVelocity, f ^ (static_cast<unsigned>(p->m_vehicleSize * 1000.f) << 16)};
    }
    bool sameSig(S::Sig const& a, S::Sig const& b) {
        return a.flags == b.flags && std::fabs(a.x - b.x) < 0.001f && std::fabs(a.y - b.y) < 0.001f &&
               std::fabs(a.yv - b.yv) < 1e-4;
    }
    bool hasPos(CCPoint const& p) { return p.x > kNoPos / 2; }

    // frame offset used for the current control run: the one that worked last first, then 0 / +1 / -1
    int calibShift() { return s.calibIdx == 0 ? s.bestShift : kCalib[s.calibIdx]; }

    // ---------- bot frame fix ----------
    void takeSnap(PlayerObject* p, S::Snap& o) {
        o.ok = p != nullptr;
        if (!p) return;
        auto pos = p->getPosition();
        o.x = pos.x;
        o.y = pos.y;
        o.rot = p->getRotation();
        o.yv = p->m_yVelocity;
    }
    // a recorded input, with where its player was at the start of that step
    Input recordedInput(int frame, bool down, bool p1) {
        Input in{frame, down, p1};
        auto& sn = s.snap[p1 ? 0 : 1];
        if (sn.ok) {
            in.fix = true;
            in.x = sn.x;
            in.y = sn.y;
            in.rot = sn.rot;
            in.yv = sn.yv;
        }
        return in;
    }
    // playback: the player is put exactly where it was in the recording, then the button is pressed
    void applyFix(PlayerObject* p, Input const& in) {
        if (!p || !in.fix) return;
        CCPoint pos(in.x, in.y);
        p->m_position = pos;
        p->setPosition(pos);
        p->setRotation(in.rot);
        p->m_yVelocity = in.yv;
    }
    // put the players where the recording had them at tick f (replays recorded with v1.5 or newer)
    void placeFromTrack(GJBaseGameLayer* l, int f) {
        if (f < 0 || static_cast<size_t>(f) >= s.track.size()) return;
        auto& t = s.track[f];
        auto put = [](PlayerObject* p, S::Snap const& sn) {
            if (!p || !sn.ok) return;
            CCPoint pos(sn.x, sn.y);
            p->m_position = pos;
            p->setPosition(pos);
            p->setRotation(sn.rot);
            p->m_yVelocity = sn.yv;
        };
        put(l->m_player1, t.p[0]);
        if (l->m_gameState.m_isDualMode) put(l->m_player2, t.p[1]);
    }
    // counting: this frame still follows the recording (see fixUntil)
    bool fixedNow(int f) { return active() && f < s.fixUntil; }

    void syncTrial() { s.trial = s.macro; }
    void syncCursor(int frame) {
        s.cursor = std::lower_bound(s.trial.begin(), s.trial.end(), frame,
                                    [](Input const& i, int f) { return i.frame < f; }) - s.trial.begin();
    }
    void syncCues(int frame) {
        s.cueCursor = std::lower_bound(s.cues.begin(), s.cues.end(), frame,
                                       [](Cue const& c, int f) { return c.frame < f; }) - s.cues.begin();
        s.lastCue = static_cast<int>(s.cueCursor) - 1;
    }

    void releaseCps() {
        for (auto cp : s.cps) if (cp) cp->release();
        s.cps.clear();
        s.cpFrame.clear();
        s.cpAt.clear();
        s.cpP1.clear();
        s.cpP2.clear();
        s.cpOk.clear();
        s.nextCp = 0;
        s.pendingIdx = -1;
        s.frameShift = 0;
        s.pendingCp = -1;
    }

    // ---------- (de)serialization ----------
    // calls f(a, b, c, d) for every "a:b:c[:d];" entry (d = -1 when missing)
    template <class F>
    void parse(std::string const& str, F&& f) {
        size_t pos = 0;
        while (pos < str.size()) {
            auto end = str.find(';', pos);
            if (end == std::string::npos) break;
            int a, b, c, d = -1;
            if (std::sscanf(str.substr(pos, end - pos).c_str(), "%d:%d:%d:%d", &a, &b, &c, &d) >= 3) f(a, b, c, d);
            pos = end + 1;
        }
    }

    template <class F>
    void parsePts(std::string const& str, F&& f) {
        size_t pos = 0;
        while (pos < str.size()) {
            auto end = str.find(';', pos);
            if (end == std::string::npos) break;
            float x, y;
            if (std::sscanf(str.substr(pos, end - pos).c_str(), "%f,%f", &x, &y) == 2) f(x, y);
            pos = end + 1;
        }
    }

    // Multi-press ("dongta"): presses on the same frame - or at most "Same-press gap" frames apart - form one
    // group (two players pressing together, ...). Every press of a group of 2..10 gets the group's size, so the
    // overlay can show the label set for it ("2x", "3x" ...). All presses of the replay count, also the ones whose
    // window is not shown.
    void markMulti(std::vector<Cue>& v) {
        // the gap is in 240 TPS frames: in ticks at the replay's TPS
        int unit = std::max(1, static_cast<int>(std::lround(std::clamp(s.replayTps, 240, kMaxTps) / 240.0)));
        int gap = std::clamp(Cfg::get().multiGap, 0, 24) * unit;
        std::vector<int> fr;
        for (auto& in : s.macro) if (in.down) fr.push_back(in.frame);
        std::sort(fr.begin(), fr.end());
        std::map<int, int> groupSize;
        for (size_t i = 0; i < fr.size();) {
            size_t j = i;
            while (j + 1 < fr.size() && fr[j + 1] - fr[i] <= gap) ++j;
            int n = static_cast<int>(j - i + 1);
            for (size_t k = i; k <= j; ++k) groupSize[fr[k]] = n;
            i = j + 1;
        }
        for (auto& c : v) {
            c.multi = 0;
            if (c.release) continue;
            auto it = groupSize.find(c.frame);
            if (it != groupSize.end() && it->second >= 2) c.multi = it->second;
        }
    }

    // every counted press and release, in counting order (press of click 0, its release, press of click 1 ...)
    std::vector<Cue> collectCues() {
        std::vector<Cue> out;
        for (size_t i = 0; i < s.results.size(); ++i) {
            auto& r = s.results[i];
            // 25+ frame windows (free inputs): shown as "25+" with "Count every click" (showFree), else left out.
            // CBF Count off: no decimals (whole frames), also for windows that were counted with decimals.
            // early / late edges with decimals: whole frames + the measured part of the next frame
            bool dec = Cfg::get().preciseCount;
            auto edge = [dec](int whole, double frac) { return dec && frac >= 0.0 ? static_cast<double>(whole) + frac : -1.0; };
            auto make = [&](int frame, int w, bool shown, bool rel, CCPoint pos, double exact, double e, double l) {
                Cue c{frame, w, rel, pos, cbf(exact), e, l};
                if (!shown) {                   // free input: no decimals, no edges
                    c.isFree = true;
                    c.exact = c.earlyEdge = c.lateEdge = -1.0;
                }
                out.push_back(c);
            };
            if (r.counted && listed(r.shown()))
                make(r.frame, r.window(), r.shown(), false,
                     i < s.clickPos.size() ? s.clickPos[i] : CCPoint(kNoPos, kNoPos),
                     r.exactWindow(), edge(r.early, r.earlyFrac), edge(r.late, r.lateFrac));
            if (r.relCounted && r.relFrame >= 0 && listed(r.relShown()))
                make(r.relFrame, r.relWindow(), r.relShown(), true,
                     i < s.relPos.size() ? s.relPos[i] : CCPoint(kNoPos, kNoPos),
                     r.exactRelWindow(), edge(r.relEarly, r.relEarlyFrac), edge(r.relLate, r.relLateFrac));
        }
        markMulti(out);
        return out;
    }

    // which display settings the cues were built with (CBF Count, Count every click)
    int cueKey() { return (Cfg::get().preciseCount ? 1 : 0) | (Cfg::get().showFree ? 2 : 0); }

    void buildCues() {
        // the windows are in the replay's ticks: they are shown as frames at ITS TPS (see Cfg::windowTps)
        Cfg::get().countTps = static_cast<float>(std::clamp(s.replayTps, 240, kMaxTps));
        s.cues = collectCues();
        s.cueKeyUsed = cueKey();
        s.multiGapUsed = std::clamp(Cfg::get().multiGap, 0, 24);
        std::stable_sort(s.cues.begin(), s.cues.end(), [](Cue const& a, Cue const& b) { return a.frame < b.frame; });
        s.cueCursor = 0;
        s.lastCue = -1;
    }

    void buildClicks() {
        s.clicks.clear();
        int last = s.macro.empty() ? 0 : s.macro.back().frame;
        for (int i = 0; i < static_cast<int>(s.macro.size()); ++i) {
            auto& in = s.macro[i];
            if (!in.down) continue;
            Click c;
            c.down = i;
            c.nextPress = last + 90;
            for (int j = i + 1; j < static_cast<int>(s.macro.size()); ++j) {
                if (c.rel < 0 && !s.macro[j].down && s.macro[j].p1 == in.p1) c.rel = j;
                if (s.macro[j].down) { c.nextPress = s.macro[j].frame; break; }
            }
            // a shift only works if the run survives until the next click AND a while after the input
            // (the recorded inputs keep playing meanwhile)
            // until the next press for now; after the first run (when it is known whether the release
            // matters) the press of a ship / wave / robot click only has to reach its own release
            c.checkFrame = c.nextPress;
            c.relCheck = c.nextPress;
            s.clicks.push_back(c);
        }
        s.results.assign(s.clicks.size(), Result{});
        s.downToClick.assign(s.macro.size(), -1);
        s.relToClick.assign(s.macro.size(), -1);
        for (size_t i = 0; i < s.clicks.size(); ++i) {
            auto& c = s.clicks[i];
            s.results[i].frame = s.macro[c.down].frame;
            s.results[i].relFrame = c.rel >= 0 ? s.macro[c.rel].frame : -1;
            s.downToClick[c.down] = static_cast<int>(i);
            if (c.rel >= 0) s.relToClick[c.rel] = static_cast<int>(i);
        }
        s.clickPos.assign(s.clicks.size(), CCPoint(kNoPos, kNoPos));
        s.relPos.assign(s.clicks.size(), CCPoint(kNoPos, kNoPos));
    }

    // ---------- repairing a recording ----------
    // Recordings made in practice mode before v1.10.19 could get inputs on wrong frames: right after a respawn
    // the tick size was measured wrong for 16 steps (see stableStep), so a click made then got a frame number
    // 60-300 too big, and leftovers of attempts that died stayed in. The inputs were out of order, and the
    // counter refused to move ANY click ("would cross another input": every window 1 frame, and the first run
    // died where those inputs were). Every input knows where its player was (its fix), and the recording has the
    // whole path, one point per tick:
    //  - an input that is exactly on the path at its frame is right;
    //  - otherwise it goes to the tick where the path passes its spot (between two ticks: the nearer one; in a
    //    hole of the path - the ticks right after a respawn that got the wrong numbers - in between);
    //  - an input whose spot is nowhere on the path is a leftover of an attempt that died: dropped.
    // Then the inputs are sorted by frame. Of several presses of one player in a row (a real run cannot press
    // twice without releasing) only the surest one stays; extra releases stay (they change nothing), except
    // ones put between two ticks next to a surer release. Checked against your replay "rare true layout 2 (1)":
    // 11 inputs back on their frame, 3 leftover presses removed, nothing out of order any more.
    struct Repair { int moved = 0, dropped = 0; bool sorted = false; };
    Repair g_repair;
    bool g_repaired = false;
    // what the last load repaired, for the messages ("" = nothing)
    std::string repairNote() {
        if (!g_repaired) return "";
        return " - repaired: " + std::to_string(g_repair.moved) + " inputs put back on their frame, " +
               std::to_string(g_repair.dropped) + " leftovers removed";
    }

    bool trackAt(int f, int pl, float& x, float& y) {
        if (f < 0 || static_cast<size_t>(f) >= s.track.size()) return false;
        auto const& sn = s.track[static_cast<size_t>(f)].p[pl];
        if (!sn.ok) return false;
        x = sn.x;
        y = sn.y;
        return true;
    }

    Repair repairMacro() {
        Repair rep;
        auto& m = s.macro;
        if (m.empty()) return rep;
        int n = static_cast<int>(s.track.size());
        constexpr float kExact = 0.05f;
        // how sure we are about each input's frame: 3 exactly on the path at its own frame (or nothing to check
        // it with), 2 put into a hole of the path (the ticks the respawned run numbered wrong - its own inputs),
        // 1 put on another tick where the path is exactly at its spot, 0 put between two ticks of the path
        std::vector<signed char> conf(m.size(), 3);
        std::vector<char> keep(m.size(), 1);
        for (size_t i = 0; i < m.size() && n > 0; ++i) {
            auto& in = m[i];
            if (!in.fix || in.frame < 0 || in.frame >= n) continue;     // nothing to check it with: kept as it is
            int pl = in.p1 ? 0 : 1;
            float tx, ty;
            if (trackAt(in.frame, pl, tx, ty) && std::fabs(tx - in.x) <= kExact && std::fabs(ty - in.y) <= kExact)
                continue;
            // where does the path pass this spot? (the wrong numbers were too big: mostly behind the frame)
            int lo = std::max(0, in.frame - std::max(4000, in.frame / 4));
            int hi = std::min(n - 1, in.frame + 60);
            int best = -1, bestDist = INT_MAX;
            bool bestExact = false, bestHole = false;
            int a = -1;                      // the last tick before f with a path point
            float ax = 0.f, ay = 0.f;
            for (int f = lo; f <= hi; ++f) {
                float bx, by;
                if (!trackAt(f, pl, bx, by)) continue;
                if (std::fabs(bx - in.x) <= kExact && std::fabs(by - in.y) <= kExact) {
                    int d = std::abs(f - in.frame);
                    if (!bestExact || d < bestDist) { best = f; bestDist = d; bestExact = true; }
                } else if (!bestExact && a >= 0 && f - a <= 64) {
                    float lx = std::min(ax, bx), hx = std::max(ax, bx);
                    if (hx - lx > 1e-4f && in.x >= lx && in.x <= hx) {
                        float t = (in.x - ax) / (bx - ax);
                        float yi = ay + t * (by - ay);
                        bool hole = f - a > 1;
                        float tolY = hole ? 2.f * (hx - lx) + 5.f : 0.75f;
                        if (std::fabs(yi - in.y) <= tolY) {
                            int g = a + static_cast<int>(std::lround(t * static_cast<float>(f - a)));
                            if (hole) g = std::clamp(g, a + 1, f - 1);     // inside the hole
                            int d = std::abs(g - in.frame);
                            if (d < bestDist) { best = g; bestDist = d; bestHole = hole; }
                        }
                    }
                }
                a = f;
                ax = bx;
                ay = by;
            }
            if (best < 0) {
                keep[i] = 0;
                ++rep.dropped;
                continue;
            }
            if (best != in.frame) {
                in.frame = best;
                ++rep.moved;
            }
            conf[i] = bestExact ? 1 : (bestHole ? 2 : 0);
        }
        std::vector<size_t> order;
        for (size_t i = 0; i < m.size(); ++i) if (keep[i]) order.push_back(i);
        for (size_t j = 1; j < order.size(); ++j)
            if (m[order[j]].frame < m[order[j - 1]].frame) rep.sorted = true;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return m[a].frame < m[b].frame; });
        // rows of presses / releases of one player with a moved input in them:
        //  - presses: a real run never presses twice without releasing - the surest one stays (the first of equals)
        //  - releases: an extra release changes nothing, so they stay - except ones put between two ticks when a
        //    surer one is in the same row (such a leftover inside a hold would cut the hold short)
        for (int pl = 0; pl < 2; ++pl) {
            std::vector<size_t> mine;
            for (size_t k : order) if ((m[k].p1 ? 0 : 1) == pl) mine.push_back(k);
            for (size_t a = 0; a < mine.size();) {
                size_t b = a;
                bool anyMoved = false;
                int top = -1;
                while (b < mine.size() && m[mine[b]].down == m[mine[a]].down) {
                    if (conf[mine[b]] < 3) anyMoved = true;
                    top = std::max(top, static_cast<int>(conf[mine[b]]));
                    ++b;
                }
                if (b - a > 1 && anyMoved) {
                    bool press = m[mine[a]].down;
                    bool kept = false;
                    for (size_t q = a; q < b; ++q) {
                        size_t k = mine[q];
                        bool stays;
                        if (press) {
                            stays = !kept && conf[k] == top;
                            if (stays) kept = true;
                        } else {
                            stays = conf[k] > 0 || top == 0;
                        }
                        if (!stays) { keep[k] = 0; ++rep.dropped; }
                    }
                }
                a = b;
            }
        }
        if (rep.moved == 0 && rep.dropped == 0 && !rep.sorted) return rep;
        std::vector<Input> out;
        out.reserve(order.size());
        for (size_t k : order) if (keep[k]) out.push_back(m[k]);
        m = std::move(out);
        return rep;
    }

    std::string encode() {
        std::ostringstream o;
        char b[64];
        for (auto& i : s.macro) o << i.frame << ':' << i.down << ':' << i.p1 << ';';
        o << '\n';
        for (auto& x : s.results) o << x.frame << ':' << x.early << ':' << x.late << ':' << (x.counted ? 1 : 0) << ';';
        o << '\n';
        for (auto& p : s.clickPos) { std::snprintf(b, sizeof b, "%.1f,%.1f;", p.x, p.y); o << b; }
        o << '\n';
        for (auto& p : s.path) { std::snprintf(b, sizeof b, "%.1f,%.1f;", p.x, p.y); o << b; }
        o << '\n';
        for (auto& x : s.results) o << x.relEarly << ':' << x.relLate << ':' << (x.relCounted ? 1 : 0) << ';';
        o << '\n';
        for (auto& p : s.relPos) { std::snprintf(b, sizeof b, "%.1f,%.1f;", p.x, p.y); o << b; }
        o << '\n';
        // 7: bot frame fix, one entry per input: "x,y,yVelocity,rotation;" or "-;"
        char fb[128];
        for (auto& i : s.macro) {
            if (i.fix) {
                std::snprintf(fb, sizeof fb, "%.9g,%.9g,%.17g,%.9g;", i.x, i.y, i.yv, i.rot);
                o << fb;
            } else {
                o << "-;";
            }
        }
        o << '\n';
        // 8: TPS the replay was recorded at
        o << s.replayTps << '\n';
        // 9: the recorded path, one entry per tick: "x,y,yv,rot" (player 1) [ "|x,y,yv,rot" (player 2) ] ";"
        for (auto& t : s.track) {
            if (!t.p[0].ok) { o << "-;"; continue; }
            std::snprintf(fb, sizeof fb, "%.9g,%.9g,%.17g,%.9g", t.p[0].x, t.p[0].y, t.p[0].yv, t.p[0].rot);
            o << fb;
            if (t.p[1].ok) {
                std::snprintf(fb, sizeof fb, "|%.9g,%.9g,%.17g,%.9g", t.p[1].x, t.p[1].y, t.p[1].yv, t.p[1].rot);
                o << fb;
            }
            o << ';';
        }
        o << '\n';
        // 10: frames in this file are real physics ticks (files without this line used GD's progress counter,
        //     2 per tick, and are converted when loaded)
        o << "ticks\n";
        // 11: decimal edges per click "earlyFrac,lateFrac,relEarlyFrac,relLateFrac;" (-1 = not measured). v2.0.1:
        //     12 digits (before 4) - enough for 10 decimals; older versions read them the same way
        for (auto& x : s.results) {
            std::snprintf(fb, sizeof fb, "%.12g,%.12g,%.12g,%.12g;", x.earlyFrac, x.lateFrac, x.relEarlyFrac,
                          x.relLateFrac);
            o << fb;
        }
        o << '\n';
        // 12: ticks per counted frame the results were counted with (files without it: 1)
        o << (s.results.empty() ? 1 : s.results[0].unit) << '\n';
        return o.str();
    }

    int currentTpsInt() {
        double t = Cfg::get().currentTps();
        if (!std::isfinite(t)) return 240;
        return static_cast<int>(std::lround(std::clamp(t, 240.0, static_cast<double>(kMaxTps))));
    }

    // Your own Physical TPS settings from before a count / the bot switched to the replay's TPS. They come back
    // when you stop the count, switch the bot off or leave the level. Before, the replay's TPS simply stayed, so
    // Physical TPS seemed to switch itself off (or to another value) after every count.
    struct UserTps { bool saved = false; bool bypass = false; float tps = 240.f; };
    UserTps g_userTps;
    void restoreUserTps() {
        if (!g_userTps.saved) return;
        g_userTps.saved = false;
        auto& c = Cfg::get();
        if (c.tpsBypass == g_userTps.bypass && c.tps == g_userTps.tps) return;
        c.tpsBypass = g_userTps.bypass;
        c.tps = g_userTps.tps;
        c.save();
        log::info("[counter] TPS back to your own setting ({}, {})", g_userTps.bypass ? "Physical TPS on" : "off",
                  g_userTps.tps);
    }

    // counting / playback run at the TPS the replay was recorded at (a window of 3 ticks at 360 TPS is not the
    // same as 3 ticks at 240 TPS). Returns a short note when the TPS was switched.
    std::string applyReplayTps() {
        int want = std::clamp(s.replayTps, 240, kMaxTps);
        if (want == currentTpsInt()) return "";
        auto& c = Cfg::get();
        if (!g_userTps.saved) g_userTps = {true, c.tpsBypass, c.tps};     // given back later (restoreUserTps)
        c.tpsBypass = want != 240;
        c.tps = static_cast<float>(want);
        c.save();
        log::info("[counter] TPS switched to {} (the replay was recorded at that TPS)", want);
        return " (TPS set to " + std::to_string(want) + ", like the recording)";
    }

    void decode(std::string const& text) {
        std::vector<std::string> lines;
        std::string cur;
        for (char ch : text) {
            if (ch == '\n') { lines.push_back(cur); cur.clear(); }
            else if (ch != '\r') cur += ch;
        }
        if (!cur.empty()) lines.push_back(cur);
        while (lines.size() < 12) lines.emplace_back();
        // older files count frames with GD's progress counter (2 per tick): halve them. Their window results
        // were measured in half ticks and are wrong, so they are dropped - count the replay again.
        bool oldUnits = lines[9] != "ticks";
        // recorded path (replays from before v1.5 have none: they play with the per-click fix only)
        s.track.clear();
        {
            auto& str = lines[8];
            size_t pos = 0;
            while (pos < str.size()) {
                auto end = str.find(';', pos);
                if (end == std::string::npos) break;
                S::TrackPt t;
                auto part = str.substr(pos, end - pos);
                auto bar = part.find('|');
                auto one = [](std::string const& txt, S::Snap& sn) {
                    float x, y, rot;
                    double yv;
                    if (std::sscanf(txt.c_str(), "%f,%f,%lf,%f", &x, &y, &yv, &rot) == 4) {
                        sn.x = x; sn.y = y; sn.yv = yv; sn.rot = rot; sn.ok = true;
                    }
                };
                one(part.substr(0, bar), t.p[0]);
                if (bar != std::string::npos) one(part.substr(bar + 1), t.p[1]);
                s.track.push_back(t);
                pos = end + 1;
            }
            if (oldUnits && !s.track.empty()) {
                // one entry per progress value (every second one empty) -> one entry per tick
                std::vector<S::TrackPt> ticks((s.track.size() + 1) / 2);
                for (size_t j = 0; j < ticks.size(); ++j) {
                    ticks[j] = s.track[2 * j];
                    if (!ticks[j].p[0].ok && 2 * j + 1 < s.track.size()) ticks[j] = s.track[2 * j + 1];
                }
                s.track = std::move(ticks);
            }
        }
        s.replayTps = 240;
        if (!lines[7].empty()) {
            int t = 0;
            if (std::sscanf(lines[7].c_str(), "%d", &t) == 1 && t >= 240 && t <= kMaxTps) s.replayTps = t;
        }

        s.macro.clear();
        parse(lines[0], [&](int f, int d, int p, int) { s.macro.push_back({oldUnits ? (f + 1) / 2 : f, d != 0, p != 0}); });
        buildClicks();
        size_t i = 0;
        if (!oldUnits) parse(lines[1], [&](int f, int e, int l, int counted) {
            if (i < s.results.size() && s.results[i].frame == f) {
                s.results[i].early = e;
                s.results[i].late = l;
                s.results[i].counted = counted < 0 ? (e + l > 0) : counted != 0;
            }
            ++i;
        });
        size_t j = 0;
        parsePts(lines[2], [&](float x, float y) {
            if (j < s.clickPos.size()) s.clickPos[j] = CCPoint(x, y);
            ++j;
        });
        s.path.clear();
        parsePts(lines[3], [](float x, float y) { s.path.push_back(CCPoint(x, y)); });
        size_t r = 0;
        if (!oldUnits) parse(lines[4], [&](int e, int l, int counted, int) {
            if (r < s.results.size()) {
                s.results[r].relEarly = e;
                s.results[r].relLate = l;
                s.results[r].relCounted = counted != 0 && s.results[r].relFrame >= 0;
            }
            ++r;
        });
        size_t q = 0;
        parsePts(lines[5], [&](float x, float y) {
            if (q < s.relPos.size()) s.relPos[q] = CCPoint(x, y);
            ++q;
        });
        // bot frame fix (older replays do not have it: they play without it)
        {
            size_t idx = 0, pos = 0;
            auto& str = lines[6];
            while (pos < str.size() && idx < s.macro.size()) {
                auto end = str.find(';', pos);
                if (end == std::string::npos) break;
                float x, y, rot;
                double yv;
                auto& in = s.macro[idx];
                if (std::sscanf(str.substr(pos, end - pos).c_str(), "%f,%f,%lf,%f", &x, &y, &yv, &rot) == 4) {
                    in.fix = true;
                    in.x = x;
                    in.y = y;
                    in.yv = yv;
                    in.rot = rot;
                }
                ++idx;
                pos = end + 1;
            }
        }
        // inputs on wrong frames (practice recordings before v1.10.19) are put back on their ticks, see repairMacro.
        // The window results saved with such a replay belong to the broken clicks: they are dropped (count again).
        g_repair = repairMacro();
        g_repaired = g_repair.moved > 0 || g_repair.dropped > 0 || g_repair.sorted;
        if (g_repaired) {
            log::warn("[counter] replay repaired: {} inputs put back on their tick, {} leftovers dropped{} - {} inputs "
                      "now, its old window results are dropped (count it again)", g_repair.moved, g_repair.dropped,
                      g_repair.sorted ? ", order fixed" : "", s.macro.size());
            buildClicks();
        }
        // decimal edges (line 11)
        if (!oldUnits && !g_repaired) {
            size_t idx = 0, pos = 0;
            auto& str = lines[10];
            while (pos < str.size() && idx < s.results.size()) {
                auto end = str.find(';', pos);
                if (end == std::string::npos) break;
                double a, b, c, d;
                if (std::sscanf(str.substr(pos, end - pos).c_str(), "%lf,%lf,%lf,%lf", &a, &b, &c, &d) == 4) {
                    auto& r = s.results[idx];
                    r.earlyFrac = a; r.lateFrac = b; r.relEarlyFrac = c; r.relLateFrac = d;
                }
                ++idx;
                pos = end + 1;
            }
        }
        // ticks per counted frame (line 12; older files counted in single ticks)
        {
            int u = 1;
            if (!lines[11].empty() && std::sscanf(lines[11].c_str(), "%d", &u) != 1) u = 1;
            u = std::clamp(u, 1, kMaxTps / 240);
            for (auto& res : s.results) res.unit = u;
        }
        buildCues();
        syncTrial();
        s.cursor = 0;
        ++s.version;
    }

    // ---------- files ----------
    asp::fs::Path replaysDir() {
        auto d = Mod::get()->getSaveDir();
        d /= "replays";
        (void)utils::file::createDirectoryAll(d);
        return d;
    }
    asp::fs::Path replayPath(std::string const& name) {
        auto p = replaysDir();
        p /= (name + ".ktr");
        return p;
    }

    void refreshList() {
        std::string keep = (s.sel >= 0 && s.sel < static_cast<int>(s.names.size())) ? s.names[s.sel] : "";
        if (keep.empty()) keep = Mod::get()->getSavedValue<std::string>("replayName", "");
        s.names.clear();
        auto r = utils::file::readDirectory(replaysDir());
        if (r.isOk()) {
            for (auto& p : r.unwrap()) {
                auto ext = p.extension();
                auto stem = p.stem();
                if (ext && stem && *ext == "ktr") s.names.push_back(std::string(*stem));
            }
        }
        std::sort(s.names.begin(), s.names.end());
        s.sel = 0;
        for (int i = 0; i < static_cast<int>(s.names.size()); ++i) if (s.names[i] == keep) s.sel = i;
    }

    bool hasSelection() { return s.sel >= 0 && s.sel < static_cast<int>(s.names.size()); }

    void autosave() {
        if (!hasSelection()) return;
        (void)utils::file::writeString(replayPath(s.names[s.sel]), encode());
    }

    // A free replay name made from the level's name: "Level", then "Level (1)", "Level (2)" ...
    // (suffix: Pathfinder v2 names its replays "Level bot", "Level bot (1)" ...)
    std::string uniqueLevelName(char const* suffix = "") {
        // the level name is remembered on entering (the level may already be going away here)
        std::string base = s.levelName.empty() ? std::string("replay") : s.levelName;
        std::string name;
        for (char ch : base) {
            if (std::isalnum(static_cast<unsigned char>(ch)) || ch == ' ' || ch == '_' || ch == '-') name += ch;
        }
        while (!name.empty() && name.back() == ' ') name.pop_back();
        if (name.empty()) name = "replay";
        size_t room = 24 - std::min<size_t>(std::strlen(suffix), 12);
        if (name.size() > room) name.resize(room);
        while (!name.empty() && name.back() == ' ') name.pop_back();
        name += suffix;
        refreshList();
        std::string unique = name;
        for (int i = 1; std::find(s.names.begin(), s.names.end(), unique) != s.names.end(); ++i)
            unique = name + " (" + std::to_string(i) + ")";
        return unique;
    }

    // Every recording is saved as a NEW replay named after the level (an existing one is never overwritten),
    // and that replay gets selected, so the window counter counts what you just recorded.
    void selectLevelReplay(char const* suffix = "") {
        std::string name = uniqueLevelName(suffix);
        (void)utils::file::writeString(replayPath(name), "");
        Mod::get()->setSavedValue<std::string>("replayName", name);
        refreshList();
        for (int i = 0; i < static_cast<int>(s.names.size()); ++i) if (s.names[i] == name) s.sel = i;
    }

    // Ends a recording and ALWAYS saves it - when the level is completed, but also when you quit the level,
    // switch the mode, press Count Macro, or never finished (practice runs usually never reach 100%).
    // Not completed: the attempt that got furthest is saved. ONE recording per Record press: after it is saved
    // Record mode switches off. (Before, Record stayed on and the level's restart began a new recording at once;
    // pressing Count then saved that new, unfinished recording as "Level (1)" and counted it instead of yours.)
    bool g_forceArm = false;     // the restart done by Record mode itself starts the recording, whatever frame
    void finishRecording(bool completed = false) {
        if (!s.recording) { s.armed = false; return; }
        s.recording = false;
        s.armed = false;
        if (!completed && s.bestFrame > s.stepFrame && !s.best.empty()) {
            s.macro = s.best;
            s.track = s.bestTrack;
        }
        s.best.clear();
        s.bestTrack.clear();
        s.bestFrame = -1;
        if (s.macro.empty()) {
            s.msg = "Nothing recorded";
            log::info("[counter] recording ended: nothing recorded");
            return;
        }
        {
            // the same check as on loading (see repairMacro): a new recording should never need it any more
            auto rep = repairMacro();
            if (rep.moved > 0 || rep.dropped > 0 || rep.sorted)
                log::warn("[counter] recording repaired before saving: {} inputs put back on their tick, {} dropped{}",
                          rep.moved, rep.dropped, rep.sorted ? ", order fixed" : "");
        }
        buildClicks();
        buildCues();
        s.path.clear();
        s.replayTps = currentTpsInt();       // recorded at this TPS
        selectLevelReplay();
        autosave();
        syncTrial();
        if (s.mode == Mode::Record) s.mode = Mode::Disabled;     // one recording per Record press
        ++s.version;
        s.msg = "Recorded " + std::to_string(s.clicks.size()) + " clicks - saved as \"" +
                (hasSelection() ? s.names[s.sel] : std::string("?")) + "\"";
        log::info("[counter] recording saved: {} inputs, {} clicks, completed={}, file \"{}\"", s.macro.size(),
                  s.clicks.size(), completed, hasSelection() ? s.names[s.sel] : std::string("?"));
    }

    // reads the selected replay file into memory; false if there is none / it cannot be read
    bool loadSelected() {
        refreshList();
        if (!hasSelection()) return false;
        auto r = utils::file::readString(replayPath(s.names[s.sel]));
        if (!r.isOk()) return false;
        std::string text = r.unwrap();
        decode(text);
        if (g_repaired) {
            // the file itself is only rewritten when it is counted (its results are saved); the original is kept
            // once as "<name>.ktr.bak" (not in the replay list)
            auto bak = replaysDir();
            bak /= (s.names[s.sel] + ".ktr.bak");
            if (!utils::file::readString(bak).isOk()) (void)utils::file::writeString(bak, text);
        }
        return true;
    }

    // ---------- trial construction ----------
    bool makeRefineTrial(int click, int side);

    // the click's runs follow the recorded path right up to the input being tested (cpOk 5 and 4, see finish)
    bool followsToInput(int click) {
        return click >= 0 && click < static_cast<int>(s.cpOk.size()) && (s.cpOk[click] == 5 || s.cpOk[click] == 4);
    }

    // the press is moved on its own when its release matters (ship, wave, robot: the hold length changes the path)
    bool pressAlone(int click) { return click < static_cast<int>(s.relMatters.size()) && s.relMatters[click]; }

    // click = -1 builds the untouched macro (baseline). Returns false if the shift is impossible
    // (it would reorder inputs, or the release would come before its press / after the next click).
    bool makeTrial(int click, int off, int side) {
        s.refining = false;
        s.splits.clear();
        s.convergeFrom = INT_MAX;
        s.convergeRun = 0;
        if (click >= 0 && isRefine(side)) return makeRefineTrial(click, side);
        s.trial = s.macro;
        if (click < 0) {
            s.checkFrame = (s.macro.empty() ? 0 : s.macro.back().frame) + kSurvive + 10;
            s.fixUntil = INT_MAX;            // the baseline follows the recording the whole way
            return true;
        }
        auto& c = s.clicks[click];
        // a trial follows the recording only until its checkpoint frame / the earliest press it tries; from
        // there on the physics run free, so the shifted input really decides whether the player survives.
        // (A trial that starts at a checkpoint never follows it at all, see update().) Clicks where that did not
        // repeat the recording (cpOk 5 / 4) follow it right up to the input being tested.
        s.fixUntil = s.macro[c.down].frame;
        if (click < static_cast<int>(s.cpFrame.size()) && !followsToInput(click))
            s.fixUntil = std::min(s.fixUntil, s.cpFrame[click]);
        if (side == Control) {               // unchanged inputs from this click's checkpoint
            // long enough for both of the click's checks (press and release)
            s.checkFrame = std::max(c.checkFrame, c.relCheck);
            return true;
        }
        bool releaseOnly = side >= RelEarly;
        if (releaseOnly) {
            if (c.rel < 0) return false;
            s.trial[c.rel].frame += off;
            if (s.trial[c.rel].frame <= s.trial[c.down].frame) return false;
            if (s.trial[c.rel].frame >= c.nextPress) return false;
        } else {
            // The window of an input is measured by moving THAT input only, everything else stays where it was
            // (the standard way). Where the release matters (ship, wave, robot) the press moves alone - before,
            // its release was moved along, which changed the hold and gave other windows. Where the release
            // does not matter (cube, ball, UFO...) it moves along, so a short tap is not blocked by its own release.
            bool pressOnly = c.rel >= 0 && pressAlone(click);
            s.trial[c.down].frame += off;
            if (c.rel >= 0 && !pressOnly) s.trial[c.rel].frame += off;
            if (s.trial[c.down].frame < 1) return false;
            if (s.trial[c.down].frame >= c.nextPress) return false;
            if (pressOnly && s.trial[c.down].frame >= s.trial[c.rel].frame) return false;   // not past its release
            // the respawn point is before the earliest press we try; never move a press in front of it
            if (s.cpOk[click] == 1 && s.trial[c.down].frame < s.cpFrame[click]) return false;
        }
        // Only the moved inputs are checked. Before, EVERY input had to be at frame 1 or later - but every
        // recording starts with a release at frame 0, so every shifted run was refused without being tried and
        // every click came out as "1 frame".
        for (size_t i = 1; i < s.trial.size(); ++i) {
            if (s.trial[i].frame < s.trial[i - 1].frame) return false;
        }
        s.fixUntil = std::min(s.fixUntil, s.trial[c.down].frame);
        // survive until the next input that matters (at least one tick after the moved input itself)
        s.checkFrame = releaseOnly ? std::max(c.relCheck, s.trial[c.rel].frame + 1)
                                   : std::max(c.checkFrame, s.trial[c.down].frame + 1);
        // the shifted run can be compared with the unshifted one once both versions of the moved input(s)
        // have happened
        int last = std::max(s.trial[c.down].frame, s.macro[c.down].frame);
        if (c.rel >= 0) last = std::max({last, s.trial[c.rel].frame, s.macro[c.rel].frame});
        s.convergeFrom = last + 1;
        return true;
    }

    // Decimal trial: the moved input(s) happen at time (frame + shift) with a fractional shift - between two
    // frames. They are taken out of the normal input list and put in at the exact moment by the counting burst
    // (planStep / splitInject). Every other input stays on its frame.
    bool makeRefineTrial(int click, int side) {
        auto& c = s.clicks[click];
        auto& r = s.results[click];
        s.trial = s.macro;
        s.splits.clear();
        s.splitIdx = 0;
        s.splitBroken = false;
        bool relOnly = side == RefRelEarly || side == RefRelLate;
        bool early = side == RefDownEarly || side == RefRelEarly;
        int edge = side == RefDownEarly ? r.early : side == RefDownLate ? r.late
                 : side == RefRelEarly ? r.relEarly : r.relLate;
        // the edge lies between the last step that worked and the next one (one unit of ticks further)
        double sign = early ? -1.0 : 1.0;
        double part = sign * s.refMid * s.unit;           // the part of a frame (kept apart: full precision)
        double shift = sign * edge + part;
        std::vector<int> moved;
        bool pressOnly = !relOnly && c.rel >= 0 && pressAlone(click);
        if (relOnly) {
            if (c.rel < 0) return false;
            moved.push_back(c.rel);
        } else {
            moved.push_back(c.down);
            if (c.rel >= 0 && !pressOnly) moved.push_back(c.rel);    // same rule as the whole-frame search
        }
        int lastTick = 0;
        // (the smallest part of a tick a split may have: 1e-4 as before, smaller only for more than 3 decimals)
        double minTau = std::min(1e-4, s.refEps * 0.5);
        for (int idx : moved) {
            auto const& in = s.macro[idx];
            // whole ticks and the part of a tick apart: frame + shift as one double would lose the last decimals
            int whole = in.frame + static_cast<int>(sign) * edge;
            double fl = std::floor(part);
            int k = whole + static_cast<int>(fl);
            double tau = part - fl;
            tau = std::clamp(tau, minTau, 1.0 - minTau);
            s.splits.push_back({k, tau, in.down, in.p1});
            lastTick = std::max({lastTick, in.frame, k + 1});
        }
        // keep away from the neighbours: the split tick belongs to the moved input alone
        double tDown = s.macro[c.down].frame + (relOnly ? 0.0 : shift);
        if (relOnly) {
            double tRel = s.macro[c.rel].frame + shift;
            if (tRel <= s.macro[c.down].frame + 1 || tRel >= c.nextPress - 1) return false;
        } else {
            if (tDown >= c.nextPress - 1) return false;
            if (pressOnly && tDown >= s.macro[c.rel].frame - 1) return false;     // not past its own release
            int start = s.cpOk[click] == 1 ? s.cpFrame[click] : 1;
            if (tDown < start + 1) return false;                         // before the respawn point
        }
        for (size_t i = 1; i < s.splits.size(); ++i) {                   // two splits may not share a tick
            if (s.splits[i].tick < s.splits[i - 1].tick + 1) return false;
        }
        // the moved inputs leave the normal list (highest index first, so the others keep their place)
        std::sort(moved.rbegin(), moved.rend());
        for (int idx : moved) s.trial.erase(s.trial.begin() + idx);
        // same check as the whole-frame search: until the next input that matters
        s.checkFrame = relOnly ? std::max(c.relCheck, lastTick + 1) : std::max(c.checkFrame, lastTick + 1);
        // from a checkpoint the physics run free; a full restart follows the recording until just before
        int beforeInput = static_cast<int>(std::floor(tDown)) - 1;
        s.fixUntil = s.cpOk[click] == 1 ? 0
                   : followsToInput(click) ? beforeInput : std::min(s.cpFrame[click], beforeInput);
        s.convergeFrom = lastTick + 1;
        s.refining = true;
        return true;
    }

    double& fracOf(Result& r, int side) {
        return side == RefDownEarly ? r.earlyFrac : side == RefDownLate ? r.lateFrac
             : side == RefRelEarly ? r.relEarlyFrac : r.relLateFrac;
    }
    // decimals in the log: as many as shown (at least 3)
    int logDecimals() { return std::clamp(std::max(Cfg::get().decFrames, 3), 3, Cfg::kMaxDecimals); }
    std::string decText(double v) { return fmt::format("{:.{}f}", v, logDecimals()); }

    void advanceClick() {
        ++s.k;
        s.dir = Control;
        s.off = 0;
        s.calibIdx = 0;
        s.sideDied = false;
        s.ctrl.clear();
        s.ctrlOk = false;
        s.lines.clear();
        ++s.trialSerial;
    }

    void finishPress() {
        auto& r = s.results[s.k];
        r.counted = true;          // the click window is final: it appears on screen now
        ++s.version;
        double ex = r.exactWindow();
        log::info("[counter] click {} (frame {}): window {}f (-{} / +{}){}", s.k + 1, r.frame, r.window(),
                  r.early, r.late, ex >= 0 ? "  decimal " + decText(ex) : std::string());
        auto const& c = s.clicks[s.k];
        // counted to the end of the unchanged run (cpOk 4): a release at / past that end cannot be measured
        bool relPastEnd = c.rel >= 0 && s.k < static_cast<int>(s.cpOk.size()) && s.cpOk[s.k] == 4 &&
                          s.macro[c.rel].frame >= c.nextPress - 1;
        if (c.rel >= 0 && !relPastEnd && s.k < static_cast<int>(s.relMatters.size()) && s.relMatters[s.k]) {
            s.dir = RelEarly;
            s.off = -s.unit;
            s.sideDied = false;
        } else {
            advanceClick();
        }
    }

    void finishRelease() {
        auto& r = s.results[s.k];
        r.relCounted = true;       // the release window is final
        ++s.version;
        double ex = r.exactRelWindow();
        log::info("[counter] click {} release: window {}f (-{} / +{}){}", s.k + 1, r.relWindow(), r.relEarly,
                  r.relLate, ex >= 0 ? "  decimal " + decText(ex) : std::string());
        advanceClick();
    }

    // The whole-frame search of a side just ended: measure its edge with decimals if it is a real edge (the
    // next frame died) and the click is counted from an exact checkpoint. Returns false if not measured.
    bool startRefine(int refSide) {
        auto& r = s.results[s.k];
        // checkpoint (1), verified full restart (2) or one that follows the recording up to the click (5): they
        // all reproduce the recording
        bool exact = s.k < static_cast<int>(s.cpOk.size()) &&
                     (s.cpOk[s.k] == 1 || s.cpOk[s.k] == 2 || s.cpOk[s.k] == 5);
        if (!Cfg::get().preciseCount || s.refineOff || !exact) return false;
        if (!s.sideDied) {
            fracOf(r, refSide) = 0.0;      // edge set by another input / the search limit: no decimals past it
            return false;
        }
        s.dir = refSide;
        s.refSteps = refineSteps();        // (more decimals shown: measured finer, see refineSteps)
        s.refEps = std::ldexp(1.0, -s.refSteps);
        s.refLo = 0.0;
        s.refHi = 1.0;
        s.refPhase = 0;                    // first the far end of the frame (see refineResult)
        s.refMid = 1.0 - s.refEps;
        s.refIter = 0;
        s.refRetry = 0;
        s.sideDied = false;
        return true;
    }

    // move on to the next side of the current click, or to the next click
    void nextSide() {
        switch (s.dir) {
            case DownEarly:
                if (startRefine(RefDownEarly)) break;
                [[fallthrough]];
            case RefDownEarly: s.dir = DownLate; s.off = s.unit; s.sideDied = false; break;
            case DownLate:
                if (startRefine(RefDownLate)) break;
                [[fallthrough]];
            case RefDownLate: finishPress(); break;
            case RelEarly:
                if (startRefine(RefRelEarly)) break;
                [[fallthrough]];
            case RefRelEarly: s.dir = RelLate; s.off = s.unit; s.sideDied = false; break;
            case RelLate:
                if (startRefine(RefRelLate)) break;
                [[fallthrough]];
            default: finishRelease(); break;
        }
    }

    // the edge of this side is found: frac (part of a frame past the whole-frame edge), stored in ticks
    void finishEdge(double frac) {
        fracOf(s.results[s.k], s.dir) = frac * static_cast<double>(s.unit);
        nextSide();
    }

    // One decimal trial finished (or was impossible = counts as died). Faster than before: the two ends of the
    // frame are tried first -
    //   1. the far end (just before the next whole frame): works -> the whole frame works, done in 1 run
    //   2. the near end (just past the whole-frame edge): dies -> nothing past the edge works, done in 2 runs
    //   3. otherwise the edge lies inside the frame: binary search to 1/4096 frame (kRefineSteps runs)
    // Many edges are whole frames (a click the game keeps for later - a cube in the air - acts at the start of
    // the tick, like in CBF): those took 12 runs each before, now 1 or 2.
    // (v2.0.0: exactly as in v1.10.15 again - the extra check of v1.10.18 is gone. v2.0.1: the same steps in
    // double, and as many halvings as the decimals shown need - 12 for up to 3 decimals, like before.)
    void refineResult(bool ok) {
        double eps = s.refEps;
        s.refRetry = 0;
        ++s.refineGood;
        if (s.refPhase == 0) {
            if (ok) { finishEdge(1.0 - eps * 0.5); return; }
            s.refHi = 1.0 - eps;
            s.refPhase = 1;
            s.refMid = eps;
            return;
        }
        if (s.refPhase == 1) {
            if (!ok) { finishEdge(eps * 0.5); return; }
            s.refLo = eps;
            s.refPhase = 2;
            s.refIter = 0;
            s.refMid = (s.refLo + s.refHi) * 0.5;
            return;
        }
        if (ok) s.refLo = s.refMid;
        else s.refHi = s.refMid;
        if (++s.refIter < s.refSteps) {
            s.refMid = (s.refLo + s.refHi) * 0.5;
            return;
        }
        // the edge lies between refLo and refHi (2^-refSteps frame apart): take the middle
        finishEdge((s.refLo + s.refHi) * 0.5);
    }

    // the game did not split the tick as asked (time warp, another mod...): this edge stays whole frames
    // v2.0.4: the same decimal run is first run again (up to 3 times: a broken split is nearly always one odd
    // respawn). Before, 5 broken splits switched decimals off for the WHOLE count - every decimal was then
    // missing ("all decimals 0"). Now only an edge that never splits stays whole frames, and decimals are only
    // switched off when not one decimal run of the count worked after 12 broken ones.
    void refineAbort() {
        if (s.refRetry < 3) {
            ++s.refRetry;                    // nothing changes: the next trial is this run again
            return;
        }
        s.refRetry = 0;
        fracOf(s.results[s.k], s.dir) = -1.0;
        if (++s.refineFails >= 12 && s.refineGood == 0 && !s.refineOff) {
            s.refineOff = true;
            log::warn("[counter] decimal windows: the game did not split ticks as expected 12 times - whole frames "
                      "only for the rest of this count");
        }
        nextSide();
    }

    void stop(std::string const& why) {
        // every end of a count is written to the Geode log and shown on screen, so it never ends silently
        log::info("[counter] stopped: {}", why);
        Notification::create(why.c_str(), NotificationIcon::Info, 3.f)->show();
        s.phase = Phase::Idle;       // the counting speed ends with the phase (see speedFactor)
        s.needReset = false;
        s.fixUntil = 0;
        s.refining = false;
        g_lastProg = -1;
        // The last trial left the player somewhere in the level (often past the end, where GD never
        // completes again because the counter swallowed it). Restart so the level can be played normally.
        s.restartAfter = true;
        s.quietRestart = true;       // ... without adding an attempt
        s.msg = why;
        s.reached = false;
        s.lines.clear();
        ++s.trialSerial;
        s.trialPath.clear();
        releaseCps();
        syncTrial();
        buildCues();
        ++s.version;
    }

    void complete() {
        buildCues();
        autosave();          // results are always saved with the replay
        float secs = std::chrono::duration<float>(std::chrono::steady_clock::now() - s.t0).count();
        log::info("[counter] counted in {:.1f}s: {} runs ended early (back on the unshifted run), decimals {}",
                  secs, s.convergedRuns, s.refineOff ? "switched off (game did not split ticks)" : "on");
        int fb = s.fallbacks, br = s.broken;
        std::string extra;
        if (fb) extra += ", " + std::to_string(fb) + " via restart";
        if (s.approx) extra += " (" + std::to_string(s.approx) + " to the run's end)";
        if (br) extra += ", " + std::to_string(br) + " skipped";
        stop("Done - " + std::to_string(s.limit - br) + " clicks counted" + extra + " - bot plays it now");
        // the bot plays the counted replay right away: the level restarts from the start (stop() asked for it)
        // and Playback shows every window one by one, with its sound
        s.mode = Mode::Playback;
        s.cursor = 0;
        s.msg = "Done - Playback on";
        log::info("[counter] counting done: Playback switched on");
        FMODAudioEngine::sharedEngine()->playEffect(std::string("ding_9.wav"_spr), 1.f, 1.f, 1.f);
        // the title card (level name, creator + colored legend) comes first; the level only starts when it is
        // over. No song under the card: the music stops now and starts with the level after the card.
        s.cardHold = true;
        if (!view::showTitleCard(PlayLayer::get())) {
            s.cardHold = false;
        } else {
            FMODAudioEngine::sharedEngine()->stopAllMusic(true);
            s.musicAfterCard = true;
        }
    }

    void scheduleNext() {
        while (s.k < s.limit) {
            if (makeTrial(s.k, s.off, s.dir)) { s.needReset = true; return; }
            // a decimal step that would cross another input: the edge is before it
            if (isRefine(s.dir)) { refineResult(false); continue; }
            // impossible shift (would cross another input) counts as the end of that side
            if (s.dir != Control && s.k < static_cast<int>(s.notes.size())) {
                s.notes[s.k] += std::string(s.notes[s.k].empty() ? "" : ", ") + (s.dir <= DownLate ? "" : "rel") +
                                (s.off > 0 ? "+" : "") + std::to_string(s.off) + " blocked";
                log::info("[counter] click {} {}{}{}: not possible (would cross another input)", s.k + 1,
                          s.dir <= DownLate ? "press " : "release ", s.off > 0 ? "+" : "", s.off);
            }
            nextSide();
        }
        complete();
    }

    void finish(bool ok) {
        if (s.phase == Phase::Baseline) {
            // now it is known which releases matter: the press of a ship / wave / robot click only has to
            // survive until its own release, its release until the next press (like NaN's counter)
            for (size_t i = 0; i < s.clicks.size(); ++i) {
                auto& c = s.clicks[i];
                c.checkFrame = c.nextPress;
                c.relCheck = c.nextPress;
                if (c.rel >= 0 && pressAlone(static_cast<int>(i))) c.checkFrame = s.macro[c.rel].frame;
            }
            if (!ok) {
                // The unchanged replay itself dies at deathFrame (a macro that does not finish the level, e.g. one
                // recorded only up to some point). Nothing after that point can be survived, so:
                //  - every click before the death is counted,
                //  - no click may demand surviving past that frame. Before, the last clicks asked for "survive
                //    until the next click / 120 ticks", which lay behind the end of the replay - every shift
                //    "died" there and those clicks always showed 1.
                int d = s.deathFrame;
                int usable = 0;
                while (usable < static_cast<int>(s.clicks.size()) && s.macro[s.clicks[usable].down].frame < d - 1)
                    ++usable;
                log::info("[counter] baseline: the replay dies at frame {} (obj {}), {} of {} clicks before it",
                          d, s.lastDeathId, usable, s.clicks.size());
                if (usable == 0) { stop("The replay dies before its first click - record a longer run"); return; }
                s.limit = usable;
                for (auto& c : s.clicks) {
                    c.checkFrame = std::min(c.checkFrame, d);
                    c.relCheck = std::min(c.relCheck, d);
                }
            } else {
                log::info("[counter] baseline: the replay survives, {} clicks to count", s.clicks.size());
            }
            int made = 0;
            for (auto cp : s.cps) if (cp) ++made;
            log::info("[counter] baseline: {} of {} checkpoints made, followed the recording ({}), {} hits passed",
                      made, s.cps.size(), s.canFix ? "path / frame fixes" : "no fixes in this replay", s.glitches);
            s.phase = Phase::Trial;
            s.k = 0; s.dir = Control; s.off = 0; s.calibIdx = 0;
        } else if (s.dir == Control) {
            // control run: the UNCHANGED replay must survive until the next click, otherwise nothing measured
            // for this click could be trusted
            int kk = s.k;
            auto& st = s.cpOk[s.k];
            std::string died = " (died f" + std::to_string(s.lastDeathFrame) + " obj " + std::to_string(s.lastDeathId) + ")";
            s.ctrlOk = ok;               // its tick-by-tick states are the reference for the shifted runs
            if (ok) {
                if (st == -1) {
                    st = 1;
                    s.bestShift = calibShift();
                    s.notes[s.k] = "checkpoint";
                } else if (st == 0) {
                    st = 2;
                    s.notes[s.k] = "restart";
                } else {
                    // (st 5) the run follows the recording up to the click: from there it is exact
                    s.notes[s.k] = "restart, following the recording up to the click";
                }
                s.dir = DownEarly;
                s.off = -s.unit;
                s.sideDied = false;
            } else if (st == -1 && s.calibIdx + 1 < 3) {
                ++s.calibIdx;                // try the checkpoint again with another frame offset
            } else if (st == -1) {
                // the checkpoint cannot reproduce the run: verify a full restart instead (slow but exact)
                st = 0;
                ++s.fallbacks;
                s.notes[s.k] = "checkpoint failed" + died;
            } else if (st == 0) {
                // A full restart that runs free from the checkpoint frame does not repeat the recording either
                // (a replay recorded in practice mode, a tiny drift...). Once more, following the recording tick by
                // tick right up to the click - like the replay bot plays it. Only the click itself runs free.
                st = 5;
                s.notes[s.k] += ", restart failed" + died;
            } else {
                // Not even that repeats the recording. Before, the click was skipped ("NOT REPRODUCIBLE") - now
                // it is ALWAYS counted: the unchanged run lives until frame d, so a moved input "works" if its run
                // lives at least as long (shown with "~").
                auto& c = s.clicks[s.k];
                int press = s.macro[c.down].frame;
                int d = std::max(s.lastDeathFrame, press + 1);
                st = 4;
                ++s.approx;
                c.nextPress = std::min(c.nextPress, std::max(d, press + 1));    // no input is moved past that point
                c.checkFrame = std::min(c.checkFrame, d);
                c.relCheck = std::min(c.relCheck, d);
                // (a release at or past the end of the unchanged run cannot be measured: see finishPress)
                s.notes[s.k] += ", counted until the unchanged run ends" + died;
                s.dir = DownEarly;
                s.off = -s.unit;
                s.sideDied = false;
            }
            s.lastTrial = "check " + std::string(ok ? "ok" : "FAILED" + died);
            log::info("[counter] click {} control run ({}): {}", kk + 1,
                      st == 1 ? "checkpoint" : st == 2 ? "restart" : st == 0 ? "checkpoint failed -> restart"
                      : st == 5 ? "restart failed -> following the recording up to the click"
                      : st == 4 ? "counted until the unchanged run ends" : "checkpoint, next offset", s.lastTrial);
        } else if (isRefine(s.dir)) {
            // decimal step: the input refMid frames past the whole-frame edge (between two frames)
            bool early = s.dir == RefDownEarly || s.dir == RefRelEarly;
            s.lastTrial = std::string(s.dir <= RefDownLate ? "click " : "release ") + "edge " + (early ? "-" : "+") +
                          decText(s.refMid) + (s.splitBroken ? " ?" : ok ? " ok" : " died");
            if (!s.trialPath.empty() && !ok) {
                s.lines.push_back({s.trialPath, ok});
                if (s.lines.size() > kMaxLines) s.lines.erase(s.lines.begin());
                ++s.trialSerial;
            }
            if (s.splitBroken) refineAbort();
            else refineResult(ok);
        } else {
            s.lastTrial = std::string(s.dir <= DownLate ? "click " : "release ") + (s.off > 0 ? "+" : "") +
                          std::to_string(s.off) + (ok ? " ok" : " died f" + std::to_string(s.lastDeathFrame) +
                          " obj " + std::to_string(s.lastDeathId));
            // Copy Info: where each side of the window ended (relative to the press), to check the counter
            if (!ok) {
                int press = s.macro[s.clicks[s.k].down].frame;
                s.notes[s.k] += std::string(s.notes[s.k].empty() ? "" : ", ") + (s.dir <= DownLate ? "" : "rel") +
                                (s.off > 0 ? "+" : "") + std::to_string(s.off) + " died +" +
                                std::to_string(s.lastDeathFrame - press) + " obj " + std::to_string(s.lastDeathId) +
                                " (need +" + std::to_string(s.checkFrame - press) + ")";
                log::info("[counter] click {} {}{}{}: died at +{} (obj {}), needed +{}", s.k + 1,
                          s.dir <= DownLate ? "press " : "release ", s.off > 0 ? "+" : "", s.off,
                          s.lastDeathFrame - press, s.lastDeathId, s.checkFrame - press);
            }
            if (!s.trialPath.empty()) {
                s.lines.push_back({s.trialPath, ok});
                if (s.lines.size() > kMaxLines) s.lines.erase(s.lines.begin());
                ++s.trialSerial;
            }
            auto& r = s.results[s.k];
            if (ok) {
                switch (s.dir) {
                    case DownEarly: r.early += s.unit; break;
                    case DownLate: r.late += s.unit; break;
                    case RelEarly: r.relEarly += s.unit; break;
                    default: r.relLate += s.unit; break;
                }
                bool over = s.dir <= DownLate ? !r.shown() : !r.relShown();
                if (over) {
                    // 25 frames or more: a free input, its exact size does not matter (it is not shown).
                    // Skip the rest of this window (the other side too) - saves a lot of counting time.
                    if (s.dir == DownEarly) s.dir = DownLate;
                    else if (s.dir == RelEarly) s.dir = RelLate;
                    nextSide();
                } else {
                    s.off += (s.dir % 2 == 0) ? -s.unit : s.unit;
                    if (std::abs(s.off) > kMaxSide * s.unit) nextSide();
                }
            } else {
                s.sideDied = true;           // a real edge: it can be measured with decimals
                nextSide();
            }
        }
        s.trialPath.clear();
        scheduleNext();
    }

    std::string eta(float sec) {
        int t = static_cast<int>(sec + 0.5f);
        if (t >= 60) return "~" + std::to_string(t / 60) + "m " + std::to_string(t % 60) + "s";
        return "~" + std::to_string(t) + "s";
    }
}

// ================= hook-facing API =================

void onLevelEnter(PlayLayer* pl) {
    if (active()) stop("Stopped");
    s.levelName = (pl && pl->m_level) ? std::string(pl->m_level->m_levelName) : std::string();
    s.restartAfter = false;      // a fresh level is already at the start
    s.quietRestart = s.ownReset = false;
    s.cardHold = false;
    s.musicAfterCard = false;
    g_lastProg = -1;
    s.armed = s.recording = false;
    if (s.mode == Mode::Record) {  // Record chosen before entering: start recording from this level's start
        s.armed = true;
        s.restartAfter = true;
    }
    // bot still on from before: it plays at the replay's TPS again (your own TPS came back when you left)
    if (s.mode == Mode::Playback && !s.macro.empty()) applyReplayTps();
    releaseCps();
    s.practice.clear();
    s.practiceCp = nullptr;
    s.pendingRec.clear();
    s.lines.clear();
    s.trialPath.clear();
    refreshList();
    s.cursor = 0;
    s.cueCursor = 0;
    s.lastCue = -1;
    ++s.version;
}

// The level is being left: the saved checkpoints belong to it, so they are freed while it still exists.
void onLevelExit() {
    if (active()) stop("Stopped");
    restoreUserTps();            // your own TPS again outside of this level's count / bot
    s.restartAfter = false;
    s.cardHold = false;
    s.musicAfterCard = false;
    finishRecording();           // quitting the level saves what was recorded so far
    s.armed = s.recording = false;
    releaseCps();
    s.practice.clear();
    s.practiceCp = nullptr;
    s.pendingRec.clear();
    s.inStep = false;
    s.lines.clear();
    s.trialPath.clear();
}

bool filterInput(bool, int, bool) {
    if (active()) return s.injecting;
    if (playing() && Cfg::get().ignoreInputs) return s.injecting;
    return true;
}

// Recording and playback use the SAME frame number: the one taken at the start of the physics step
// (beforeStep). Playback presses at that same point of the same step, so the bot repeats the run exactly.
// A click that arrives between two steps (that is how a real mouse / key press usually comes in) only acts on
// the next step, so it is stamped with that step's frame when the step starts.
void onInput(GJBaseGameLayer*, bool down, int button, bool p1) {
    if (!s.recording || s.injecting || button != 1) return;
    if (s.inStep) s.macro.push_back(recordedInput(s.stepFrame, down, p1));
    else s.pendingRec.push_back({down, p1});
}

void afterStep() { s.inStep = false; }

void onStoreCheckpoint(PlayLayer* pl, CheckpointObject* cp) {
    if (!cp || active()) return;
    auto& st = s.practice[cp];
    savePlayer(pl->m_player1, st.first);
    savePlayer(pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr, st.second);
}

void onLoadCheckpoint(PlayLayer*, CheckpointObject* cp) { s.practiceCp = active() ? nullptr : cp; }

void beforeStep(GJBaseGameLayer* l) {
    if (!s.refining) learnStep(l);   // decimal trials take smaller steps: they must not change the tick size
    int f = frameOf(l);
    s.stepFrame = f;
    s.inStep = true;
    // where the players are at the start of this step (once per frame), stored with every recorded input
    if (s.recording && f != s.snapFrame) {
        s.snapFrame = f;
        takeSnap(l->m_player1, s.snap[0]);
        takeSnap(l->m_gameState.m_isDualMode ? l->m_player2 : nullptr, s.snap[1]);
        // the recorded path: where the players are at the start of every tick
        if (f >= 0 && f < 2000000) {
            if (static_cast<size_t>(f) >= s.track.size()) s.track.resize(static_cast<size_t>(f) + 1);
            s.track[f].p[0] = s.snap[0];
            s.track[f].p[1] = s.snap[1];
        }
    }
    // bot playback, and counting up to fixUntil: the player is put exactly where the recording had it at this tick
    if (playing() || (fixedNow(f) && !s.needReset)) placeFromTrack(l, f);
    if (!s.pendingRec.empty()) {
        if (s.recording) for (auto& [down, p1] : s.pendingRec) s.macro.push_back(recordedInput(f, down, p1));
        s.pendingRec.clear();
    }
    if (active() && s.needReset) return;      // the old run is still going until the reset happens
    bool baseline = s.phase == Phase::Baseline;

    if (baseline) {
        if (f != s.lastPathFrame && f % 2 == 0 && l->m_player1) {     // path of the normal run
            s.lastPathFrame = f;
            s.path.push_back(l->m_player1->getPosition());
        }
        // a checkpoint a few frames before every click, so trials never restart the level
        auto pl = PlayLayer::get();
        while (pl && s.nextCp < s.cpFrame.size() && s.cpFrame[s.nextCp] <= f) {
            if (!s.cps[s.nextCp]) {
                if (auto cp = pl->createCheckpoint()) {
                    cp->retain();
                    s.cps[s.nextCp] = cp;
                    s.cpAt[s.nextCp] = f;
                    savePlayer(pl->m_player1, s.cpP1[s.nextCp]);
                    savePlayer(pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr, s.cpP2[s.nextCp]);
                }
            }
            ++s.nextCp;
        }
    } else if (s.phase == Phase::Trial && f % 2 == 0 && l->m_player1) {
        s.trialPath.push_back(l->m_player1->getPosition());
    }
    if (s.phase == Phase::Trial && l->m_player1) {
        auto p = l->m_player1;
        // how far the player moves in one tick (to check that a split tick really was split)
        float x = p->getPositionX();
        if (s.lastXFrame >= 0 && f == s.lastXFrame + 1) s.tickDx = x - s.lastX;
        if (f != s.lastXFrame) { s.lastX = x; s.lastXFrame = f; }
        // unshifted run: remember every tick. Shifted run: back on it for kConverge ticks = survived
        if (!l->m_gameState.m_isDualMode) {
            int i = f - s.ctrlBase;
            if (s.dir == Control) {
                if (i >= 0 && i < 100000) {
                    if (static_cast<size_t>(i) >= s.ctrl.size()) s.ctrl.resize(static_cast<size_t>(i) + 1, S::Sig{});
                    s.ctrl[i] = sigOf(p);
                }
            } else if (s.ctrlOk && f >= s.convergeFrom && i >= 0 && static_cast<size_t>(i) < s.ctrl.size() &&
                       !s.trialDead && !s.reached) {
                if (sameSig(sigOf(p), s.ctrl[i])) {
                    if (++s.convergeRun >= kConverge) {
                        s.reached = true;
                        ++s.convergedRuns;
                    }
                } else {
                    s.convergeRun = 0;
                }
            }
        }
    }
    // survived until the check frame: success, whatever happens later in the same burst of steps
    if (active() && s.checkFrame > 0 && f >= s.checkFrame && !s.trialDead) s.reached = true;

    if (active() || playing()) {
        s.injecting = true;
        while (s.cursor < s.trial.size() && s.trial[s.cursor].frame <= f) {
            size_t index = s.cursor++;
            auto& in = s.trial[index];
            if (baseline) {
                auto p = in.p1 ? l->m_player1 : l->m_player2;
                if (p && in.down && index < s.downToClick.size() && s.downToClick[index] >= 0)
                    s.clickPos[s.downToClick[index]] = p->getPosition();
                if (p && !in.down && index < s.relToClick.size() && s.relToClick[index] >= 0) {
                    int ci = s.relToClick[index];
                    s.relPos[ci] = p->getPosition();
                    // a release only changes the path in modes where holding matters (like Antic's Counter):
                    // ship, wave, robot. Cube / ball / UFO / spider / swing releases are not counted.
                    s.relMatters[ci] = p->m_isShip || p->m_isDart || p->m_isRobot;
                }
            }
            // bot playback, and counting before fixUntil (never at or after the input being tested - that one
            // must keep its own physics): put the player exactly where the recording had it, so the run can
            // never drift away from the recording
            if (in.fix && (!active() || fixedNow(f))) applyFix(in.p1 ? l->m_player1 : l->m_player2, in);
            l->handleButton(in.down, 1, in.p1);
        }
        s.injecting = false;
    }

    // live display: every press / release whose frame is reached now shows its window
    if (!active() && !s.recording) {
        while (s.cueCursor < s.cues.size() && s.cues[s.cueCursor].frame <= f) {
            auto& c = s.cues[s.cueCursor];
            s.lastCue = static_cast<int>(s.cueCursor);
            ++s.cueCursor;
            // a frame number can be passed over (the tick counter is rounded, a step can count as two): before,
            // that cue was skipped without its sound. Now only cues far behind (a jump) stay silent.
            if (f - c.frame > 3) continue;
            // the window number is shown bottom right (with the Hz you need, see View.cpp), not in the middle
            if (Cfg::get().counterSfx) playCue(c.window, static_cast<float>(c.exact));
        }
    }
}

bool onDeath(PlayLayer* pl, GameObject* obj) {
    if (!active()) return false;
    if (s.reached || s.needReset) return true;     // already decided: deaths after the check frame do not count
    // The baseline follows the recording. A hit before the replay's last input happens where the recording
    // itself went on (a practice-mode respawn seam or a tiny drift): keep going, so the count reaches the end
    // of the level. A hit after the last input is a real end of the replay and is handled as before.
    if (s.phase == Phase::Baseline && s.canFix && s.stepFrame <= s.lastInputFrame) {
        if (s.glitches++ < 5)
            log::info("[counter] baseline: touched obj {} at frame {} - the recording passed here, continuing",
                      obj ? obj->m_objectID : -1, s.stepFrame);
        return true;
    }
    // A trial is still being put on the recorded path tick by tick (before the input it tests): a hit there is
    // where the recording itself went (a practice respawn seam), not something the moved input did - keep going.
    // Before, such runs died there, so every moved input "died" (window 1) or the click was skipped.
    if (s.phase == Phase::Trial && fixedNow(s.stepFrame)) return true;
    if (!s.trialDead) {
        // The death belongs to the physics step that was just processed (stepFrame). The game's frame counter
        // has already moved on by then: before, the death was stamped one frame too late, so "survive until the
        // frame where the replay dies" could never be reached - the unchanged replay itself "failed", every click
        // became NOT REPRODUCIBLE (all 0) or every shift died (window 1).
        s.deathFrame = s.stepFrame;
        (void)pl;
        s.lastDeathFrame = s.deathFrame;
        s.lastDeathId = obj ? obj->m_objectID : -1;
    }
    s.trialDead = true;
    return true;
}

// The end of the level reached while counting (GD's end animation, the "complete" text / effect, the end
// screen): it only means "survived". Before, only levelComplete was blocked - the end animation still ran
// and queued an end screen every time a trial reached the end, so a pile of clear screens came up.
bool onEndAnimation() {
    if (!active()) return false;
    s.completed = true;
    return true;
}

// Counting, the restart after it and the bot do not add attempts: your attempt count stays as it was
bool holdAttempts() { return active() || s.ownReset || playing(); }
bool restartPending() { return s.restartAfter; }

// the title card after a count: the game stands still under it, and the level starts when it is over
bool holdForCard() { return s.cardHold; }
void releaseCardHold() { s.cardHold = false; }

// Decimal trials: what the counting burst runs next. Normal ticks up to the tick of a moved input, then that ONE
// tick with the input at tau, exactly like Click Between Frames: one normal game step in which only the players'
// movement is split around the input (armCbfSplit / takeCbfSplit, Hooks.cpp KtPlayer). Before v1.10.9 the tick
// was run as two whole game steps, so blocks, triggers and collisions ran twice and the decimals did not match
// CBF (or the whole-frame count).
StepPlan planStep(GJBaseGameLayer* l) {
    StepPlan p;
    if (!active() || !s.refining || s.needReset || s.splitBroken) return p;
    int f = frameOf(l);
    if (s.splitIdx >= s.splits.size()) {
        p.kind = StepPlan::Ticks;
        p.ticks = 4;
        return p;
    }
    auto const& sp = s.splits[s.splitIdx];
    int start = sp.tick;
    if (f < start) {
        p.kind = StepPlan::Ticks;
        p.ticks = std::min(4, start - f);
    } else if (f == start) {
        p.kind = StepPlan::Split;
        p.a = sp.tau;
        p.b = 1.0 - sp.tau;
        p.frame = f;
        p.tickDx = s.tickDx;
    } else {
        // the run went past the split (should not happen): its result cannot be trusted - the run is done again
        // (refineAbort). Logged, so it never happens silently any more.
        static int s_logged = 0;
        if (s_logged++ < 5)
            log::warn("[counter] decimal run went past its split tick (tick {} wanted, now {}) - run again", start, f);
        s.splitBroken = true;
    }
    return p;
}

// ---- CBF split (decimal windows, "CBF Count") ----
// The moved input happens at a fraction tau of ONE physics tick, exactly the way Click Between Frames (v1.5,
// open source, MIT) does it: the tick runs as one normal game step, and only the players' movement is split
// around the input (Hooks.cpp, PlayerObject::update). Before, the tick was run as two whole game steps (a and
// b ticks long): blocks, triggers and collisions then ran twice, the decimals did not line up with the whole
// frames and came out different from counters that follow CBF.
namespace {
    bool g_cbfArmed = false, g_cbfTaken = false;
    CbfSplit g_cbf;
}
void armCbfSplit() {
    g_cbfArmed = g_cbfTaken = false;
    if (s.splitIdx >= s.splits.size()) return;
    auto const& sp = s.splits[s.splitIdx];
    double minTau = std::min(1e-4, s.refEps * 0.5);     // (1e-4 as before; smaller only for more decimals)
    g_cbf.tau = std::clamp(sp.tau, minTau, 1.0 - minTau);
    g_cbf.down = sp.down;
    g_cbf.p1 = sp.p1;
    g_cbfArmed = true;
}
bool takeCbfSplit(CbfSplit& out) {
    if (!g_cbfArmed || g_cbfTaken || !active()) return false;
    g_cbfTaken = true;
    out = g_cbf;
    return true;
}
// after the split tick: the players' update really took the split (else the result is unknown)
void cbfSplitDone() {
    bool ok = g_cbfArmed && g_cbfTaken;
    g_cbfArmed = g_cbfTaken = false;
    if (!ok) {
        static int s_logged = 0;
        if (s_logged++ < 5) log::warn("[counter] decimal step: the player did not move this tick - this edge stays whole frames");
        s.splitBroken = true;
        return;
    }
    ++s.splitIdx;
    s.lastXFrame = -1;
}

// the split tick of the run's first moved input: did its player move in parts (true) or buffer the input (false)?
// (see refineResult: what the two ends of an edge must give)
void noteSplitMoving(bool moving) {
    if (s.splitIdx == 0) s.splitMoving = moving;
}

// in the middle of the split tick: the moved input happens now
void splitInject(GJBaseGameLayer* l) {
    if (s.splitIdx >= s.splits.size()) return;
    auto const& sp = s.splits[s.splitIdx];
    s.injecting = true;
    l->handleButton(sp.down, 1, sp.p1);
    s.injecting = false;
}

// After a split tick: check that the game really ran one step of each length (the player moved about a / b
// ticks' worth), and keep the frame numbers lined up with real ticks.
void splitDone(GJBaseGameLayer* l, StepPlan const& p, int stepsA, int stepsB, float xA0, float xA1) {
    bool ok = stepsA >= 1 && stepsB >= 1;
    if (ok && std::fabs(p.tickDx) > 0.2f) {
        float moved = xA1 - xA0;
        float want = static_cast<float>(p.a) * p.tickDx;
        if (std::fabs(moved - want) > 0.25f * std::fabs(p.tickDx) + 0.05f) ok = false;
    }
    if (!ok) {
        static int s_logged = 0;
        if (s_logged++ < 5)
            log::warn("[counter] decimal step not split as asked (steps {} / {}): this edge stays whole frames",
                      stepsA, stepsB);
        s.splitBroken = true;
        return;
    }
    static bool s_okLogged = false;
    if (!s_okLogged) {
        s_okLogged = true;
        log::info("[counter] decimal step works: split {:.3f} + {:.3f} ticks, steps {} / {}, moved {:.3f} (one tick {:.3f})",
                  p.a, p.b, stepsA, stepsB, xA1 - xA0, p.tickDx);
    }
    // the split covered exactly 1 tick of time in 2 steps: shift the frame numbers back so they stay real ticks
    int ran = rawFrame(l) + s.frameShift - p.frame;
    s.frameShift += 1 - ran;
    ++s.splitIdx;
    // the half steps are no measure of one tick's movement: keep the value from before the split
    s.tickDx = p.tickDx;
    s.lastXFrame = -1;
}

double tickSeconds() { return 1.0 / Cfg::get().currentTps(); }

// The game ran no step when asked for an exact time: decimals are switched off for this count (whole frames
// still counted normally) and the running decimal run is dropped.
void refineUnsupported(double scale) {
    if (!s.refineOff)
        log::warn("[counter] decimal windows: the game ran no step for an exact time (time scale {:.3f}) - whole "
                  "frames only for this count", scale);
    s.refineOff = true;
    if (s.refining) s.splitBroken = true;
}

// the current physics tick (GD's progress counter / its step), for other tools that count in ticks
int tickOf(GJBaseGameLayer* l) { return l ? rawFrame(l) : 0; }

// how much GD's progress counter goes up per tick, as measured while playing (2 at 240 TPS) - Pathfinder v2
// takes it once when its search starts and keeps it, so its tick numbers never move during a search
double progStep() { return g_progStep; }

// Pathfinder v2 searches instead of beforeStep running: the tick size is still learned every step
void learn(GJBaseGameLayer* l) {
    if (l) learnStep(l);
}

// Pathfinder v2 found a way: it becomes a new replay "<level> bot" - its clicks and its whole path (one entry per
// tick, the same as a recording) - and the replay bot plays it at once, after a restart that is not one of
// your attempts.
std::string adoptBotReplay(std::vector<Input> const& inputs, std::vector<BotTick> const& track, int tps) {
    if (active()) return "not saved - the counter is counting";
    finishRecording();
    s.macro = inputs;
    s.track.clear();
    s.track.resize(track.size());
    for (size_t i = 0; i < track.size(); ++i) {
        for (int j = 0; j < 2; ++j) {
            auto& d = s.track[i].p[j];
            d.ok = track[i].ok[j];
            d.x = track[i].x[j];
            d.y = track[i].y[j];
            d.rot = track[i].rot[j];
            d.yv = track[i].yv[j];
        }
    }
    // every input also knows where its player was (like a recording: counting can use it)
    for (auto& in : s.macro) {
        if (in.frame < 0 || static_cast<size_t>(in.frame) >= s.track.size()) continue;
        auto const& sn = s.track[static_cast<size_t>(in.frame)].p[in.p1 ? 0 : 1];
        if (!sn.ok) continue;
        in.fix = true;
        in.x = sn.x;
        in.y = sn.y;
        in.rot = sn.rot;
        in.yv = sn.yv;
    }
    s.replayTps = std::clamp(tps, 240, kMaxTps);
    buildClicks();
    s.path.clear();
    buildCues();
    selectLevelReplay(" bot");
    autosave();
    syncTrial();
    s.mode = Mode::Playback;
    s.recording = s.armed = false;
    s.cursor = 0;
    applyReplayTps();
    s.restartAfter = PlayLayer::get() != nullptr;      // the level restarts and the bot plays the way
    s.quietRestart = true;                             // ... without adding an attempt
    std::string name = hasSelection() ? s.names[s.sel] : std::string("?");
    s.msg = "Pathfinder v2: \"" + name + "\" - " + std::to_string(s.clicks.size()) + " clicks, playing";
    ++s.version;
    log::info("[counter] Pathfinder v2 way saved as \"{}\": {} inputs, {} ticks at {} TPS", name, s.macro.size(),
              s.track.size(), s.replayTps);
    return "saved as \"" + name + "\", the bot plays it now";
}

bool onComplete(PlayLayer*) {
    if (s.recording) {
        finishRecording(true);
        return false;       // let the real completion happen
    }
    if (active()) { s.completed = true; return true; }
    return false;
}

// Called after every level reset AND every checkpoint load.
void onReset(PlayLayer* pl) {
    g_lastProg = -1;             // the progress counter jumped: the next step starts measuring again
    g_learnSkip = 3;             // ... and the first steps of a respawn are no normal ticks (see stableStep)
    if (active()) {
        // after a checkpoint respawn the game's frame counter may not continue where the checkpoint was
        // taken: line our frames up with the checkpoint (plus the calibration offset of the control run)
        s.frameShift = s.pendingCp >= 0 ? s.pendingCp - rawFrame(pl) + calibShift() : 0;
        // a new run of the trial: its splits start over, the unshifted run is recorded from here
        s.splitIdx = 0;
        s.splitBroken = false;
        s.splitMoving = true;
        s.lastXFrame = -1;
        s.convergeRun = 0;
        if (s.phase == Phase::Trial && s.dir == Control) {
            s.ctrl.clear();
            s.ctrlOk = false;
            s.ctrlBase = frameOf(pl);
        }
        s.reached = false;
        // put back everything the game's checkpoint forgot
        int i = s.pendingIdx;
        if (s.pendingCp >= 0 && i >= 0 && i < static_cast<int>(s.cpP1.size())) {
            loadPlayer(pl->m_player1, s.cpP1[i]);
            loadPlayer(pl->m_player2, s.cpP2[i]);
        }
    } else if (s.recording && s.practiceCp) {
        // practice respawn while recording: the player continues exactly as it was when the checkpoint was placed
        auto it = s.practice.find(s.practiceCp);
        if (it != s.practice.end()) {
            loadPlayer(pl->m_player1, it->second.first);
            loadPlayer(pl->m_player2, it->second.second);
        }
    }
    s.pendingRec.clear();        // clicks of the old attempt never leak into the new one
    s.snapFrame = -1;            // the first step of the new attempt takes a fresh snapshot
    int f = frameOf(pl);
    // the restart Record mode does itself always starts the recording (a start position or practice mode can
    // make the first frame bigger than 1, and then the recording never started before). A saved recording
    // never starts a new one by itself any more (see finishRecording).
    if (s.armed && (f <= 1 || g_forceArm)) {
        s.armed = false;
        s.recording = true;
        s.macro.clear();
        s.track.clear();
        s.best.clear();
        s.bestTrack.clear();
        s.bestFrame = -1;
        s.msg = "Recording...";
        log::info("[counter] recording started at frame {}", f);
    } else if (s.recording) {
        // the attempt that just ended is remembered if it got further than every attempt before
        if (s.stepFrame > s.bestFrame && !s.macro.empty()) {
            s.best = s.macro;
            s.bestTrack = s.track;
            s.bestFrame = s.stepFrame;
        }
        // respawn (checkpoint or restart): forget everything after this frame, keep the rest
        s.macro.erase(std::remove_if(s.macro.begin(), s.macro.end(), [&](Input const& i) { return i.frame >= f; }),
                      s.macro.end());
        if (f >= 0 && static_cast<size_t>(f) < s.track.size()) s.track.resize(static_cast<size_t>(f));
    }
    syncCursor(f);
    syncCues(f);
    s.trialDead = false;
    s.completed = false;
    s.lastPathFrame = -1;
    if (active()) s.trialPath.clear();
}

void update(PlayLayer* pl) {
    if (s.restartAfter && !active() && !s.cardHold) {      // (after a count: only once the title card is gone)
        s.restartAfter = false;
        g_forceArm = s.armed;
        s.ownReset = s.quietRestart;
        s.quietRestart = false;
        pl->resetLevelFromStart();
        s.ownReset = false;
        g_forceArm = false;
        // the song was stopped while the title card was up: it starts with the level now
        if (s.musicAfterCard) {
            s.musicAfterCard = false;
            pl->startMusic();
        }
        return;
    }
    if (!active()) return;
    if (s.needReset) {
        s.needReset = false;
        bool useCp = s.phase == Phase::Trial && s.k < static_cast<int>(s.cps.size()) && s.cps[s.k] &&
                     (s.cpOk[s.k] == -1 || s.cpOk[s.k] == 1);
        if (useCp) {
            // the checkpoint was taken on the recorded path already: from here the physics run free
            s.fixUntil = 0;
            // a real practice respawn at OUR checkpoint: resetLevel resets the whole level (orbs, triggers,
            // moving objects...) and then loads the last checkpoint - exactly what happens when you die
            s.pendingCp = s.cpAt[s.k];
            s.pendingIdx = s.k;
            auto arr = CCArray::create();
            arr->addObject(s.cps[s.k]);
            auto oldArr = pl->m_checkpointArray;
            bool oldPractice = pl->m_isPracticeMode;
            pl->m_checkpointArray = arr;
            pl->m_isPracticeMode = true;
            pl->resetLevel();
            pl->m_checkpointArray = oldArr;
            pl->m_isPracticeMode = oldPractice;
        } else {
            s.pendingCp = -1;
            s.pendingIdx = -1;
            pl->resetLevelFromStart();
        }
        return;
    }
    if (s.splitBroken) finish(false);     // decimal run that could not be split: result unknown (refineAbort)
    else if (s.completed || s.reached) finish(true);
    else if (s.trialDead) finish(false);
}

bool pendingReset() { return active() && s.needReset; }

// ================= UI-facing API =================

Mode mode() { return s.mode; }

void setMode(Mode m) {
    if (active()) return;
    finishRecording();           // switching away from Record keeps what was recorded
    s.mode = m;
    s.recording = s.armed = false;
    if (m == Mode::Record) {
        // The level restarts from the beginning by itself as soon as you resume; recording starts there.
        s.armed = true;
        s.restartAfter = PlayLayer::get() != nullptr;
        s.msg = "Resume the game - the level restarts and recording begins";
    } else if (m == Mode::Playback) {
        if (s.macro.empty()) loadSelected();     // after a restart of the game nothing is in memory yet
        applyReplayTps();                        // play at the TPS it was recorded at
        syncTrial();
        auto pl = PlayLayer::get();
        syncCursor(pl ? frameOf(pl) : 0);
        s.msg = s.macro.empty() ? "Nothing to play - load or record a replay" : "Playback on";
    } else {
        s.msg = "Idle";
    }
    // Disabled / Record: your own TPS again (Record records at the TPS you play at)
    if (m != Mode::Playback) restoreUserTps();
}

// name for a new replay of this level ("Level", "Level (1)", ...)
std::string suggestedReplayName() { return uniqueLevelName(); }

// Count Macro. Before, it silently did nothing when the replay was not in memory (after restarting the game,
// or when Record mode had started a new, still empty recording) - while the menu said "counting runs
// automatically". Now: a running recording is saved first, then the selected replay is read from its file,
// and the returned message says exactly what happens.
std::string startCounting() {
    if (active()) return "Already counting";
    if (bot::searching()) return "Pathfinder v2 is searching - stop it first";
    finishRecording();                   // Record mode: save what was recorded (the furthest attempt)
    if (s.mode != Mode::Disabled) s.mode = Mode::Disabled;    // no Record / Playback while counting
    g_repaired = false;
    if (!loadSelected() && s.macro.empty()) {
        s.msg = "No replay - Replay tab: Record, play, then Count";
        log::info("[counter] count: no replay");
        return s.msg;
    }
    std::string fixNote = repairNote();
    buildClicks();
    if (s.clicks.empty()) {
        s.msg = "\"" + currentName() + "\" has no clicks - record a longer run";
        log::info("[counter] count: replay \"{}\" has {} inputs but no clicks", currentName(), s.macro.size());
        return s.msg;
    }
    // inputs are moved in steps of one 240 TPS frame (2 ticks at 480 TPS ...): the same number of runs and
    // the same frame numbers as at 240 TPS; CBF Count then finds the edge between two steps to the decimal
    s.unit = std::max(1, static_cast<int>(std::lround(std::clamp(s.replayTps, 240, kMaxTps) / 240.0)));
    for (auto& r : s.results) r.unit = s.unit;
    s.armed = s.recording = false;
    s.cues.clear();
    s.cueCursor = 0;
    s.lastCue = -1;
    releaseCps();
    size_t nc = s.clicks.size();
    s.cps.assign(nc, nullptr);
    s.cpFrame.assign(nc, 0);
    s.cpAt.assign(nc, 0);
    s.cpP1.assign(nc, PState{});
    s.cpP2.assign(nc, PState{});
    s.cpOk.assign(nc, -1);
    s.relMatters.assign(nc, 0);
    for (size_t i = 0; i < nc; ++i) {
        int down = s.clicks[i].down;
        int cpf = std::max(0, s.macro[down].frame - kMaxSide * s.unit - 2);
        // never respawn while the button is still held from the previous click (a respawn forgets the hold):
        // move the checkpoint after that click's release
        for (int j = down - 1; j >= 0; --j) {
            if (s.macro[j].p1 != s.macro[down].p1) continue;
            if (!s.macro[j].down) cpf = std::max(cpf, std::min(s.macro[j].frame + 1, s.macro[down].frame));
            break;
        }
        s.cpFrame[i] = cpf;
    }
    s.fallbacks = 0;
    s.broken = 0;
    s.approx = 0;
    s.notes.assign(nc, "");
    s.lastTrial.clear();
    s.bestShift = 0;
    s.calibIdx = 0;
    s.reached = false;
    s.path.clear();
    s.lines.clear();
    ++s.trialSerial;
    s.trialPath.clear();
    s.lastPathFrame = -1;
    s.limit = static_cast<int>(s.clicks.size());
    s.deathFrame = 0;
    s.restartAfter = false;
    s.lastInputFrame = s.macro.back().frame;
    s.canFix = !s.track.empty();
    for (auto& in : s.macro) if (in.fix) s.canFix = true;
    s.glitches = 0;
    s.refineFails = 0;
    s.refineGood = 0;
    s.refRetry = 0;
    s.refineOff = false;
    s.convergedRuns = 0;
    s.ctrl.clear();
    s.ctrlOk = false;
    s.phase = Phase::Baseline;
    makeTrial(-1, 0, DownEarly);
    s.needReset = true;
    s.t0 = std::chrono::steady_clock::now();
    s.msg = "Counting";
    ++s.version;
    std::string tpsNote = applyReplayTps();     // count at the TPS the replay was recorded at
    log::info("[counter] count started: \"{}\", {} inputs, {} clicks, {} TPS", currentName(), s.macro.size(), nc,
              currentTpsInt());
    return "Counting " + std::to_string(nc) + " clicks of \"" + currentName() + "\"" + tpsNote + fixNote +
           " - close the menu and resume";
}

// counting no longer speeds up time (that only made each frame take bigger steps); Hooks.cpp instead runs
// many game steps per frame while counting
float speedFactor() { return 1.f; }

// a count that is stopped (not finished) gives your own TPS back right away; a finished count keeps the
// replay's TPS for the bot playback that follows it
void cancelCounting() {
    if (!active()) return;
    stop("Stopped");
    restoreUserTps();
}
void abortCounting(std::string const& why) {
    if (!active()) return;
    stop(why);
    restoreUserTps();
}

bool isRecording() { return s.recording || s.armed; }
bool botPlaying() { return s.mode == Mode::Playback && !s.macro.empty(); }
bool isCounting() { return active(); }
bool injecting() { return s.injecting; }
bool baselineRunning() { return s.phase == Phase::Baseline; }

std::string countingText() {
    if (!active()) return "";
    int n = s.phase == Phase::Baseline ? static_cast<int>(s.clicks.size()) : s.limit;
    if (s.phase == Phase::Baseline) return "Preparing.. 0/" + std::to_string(n) + "\nETA ~?";
    float el = std::chrono::duration<float>(std::chrono::steady_clock::now() - s.t0).count();
    std::string e = s.k > 0 ? eta(el / s.k * (n - s.k)) : std::string("~?");
    std::string how;
    if (s.k < static_cast<int>(s.cpOk.size())) {
        int st = s.cpOk[s.k];
        how = st == 1 ? "checkpoint" : st == -1 ? "checking" : st == 4 ? "restart, to run end"
            : st == 5 ? "restart, on the recording" : "restart";
        if (s.refining) how += ", decimals";
    }
    return "Counting.. " + std::to_string(s.k) + "/" + std::to_string(n) + "  (" + how + ")\nETA " + e +
           "\n" + s.lastTrial;
}

std::string statusText() {
    if (s.armed) return "Record ready - resume, the level restarts and recording begins";
    if (s.recording) return "Recording... " + std::to_string(s.macro.size()) + " inputs";
    if (active()) {
        auto t = countingText();
        std::replace(t.begin(), t.end(), '\n', ' ');
        return t;
    }
    return s.msg;
}

std::string macroInfo() {
    std::string state = s.recording ? "Recording" : s.mode == Mode::Playback ? "Playing"
                      : active() ? "Counting" : "Loaded";
    return state + "  -  " + std::to_string(s.macro.size()) + " inputs, recorded at " +
           std::to_string(s.replayTps) + " TPS";
}

std::string summaryText() {
    std::vector<size_t> idx;
    float sum = 0.f;
    for (size_t i = 0; i < s.results.size(); ++i) {
        if (!s.results[i].counted || !s.results[i].shown()) continue;
        idx.push_back(i);
        sum += s.results[i].window();
    }
    if (idx.empty()) return "No counted windows yet";
    std::sort(idx.begin(), idx.end(), [](size_t a, size_t b) { return s.results[a].window() < s.results[b].window(); });
    std::ostringstream o;
    char buf[96];
    std::snprintf(buf, sizeof buf, "%d clicks   average window %.1f f\nTightest clicks:\n",
                  static_cast<int>(idx.size()), sum / idx.size());
    o << buf;
    for (size_t n = 0; n < std::min<size_t>(2, idx.size()); ++n) {
        auto& r = s.results[idx[n]];
        std::snprintf(buf, sizeof buf, "#%d  frame %d   %df  (-%d / +%d)\n", static_cast<int>(idx[n]) + 1, r.frame,
                      r.window(), r.early, r.late);
        o << buf;
    }
    return o.str();
}

std::string infoText() {
    std::ostringstream o;
    o << "Replay: " << currentName() << "\n" << s.msg << "\n" << summaryText() << "\nAll clicks:\n";
    for (size_t i = 0; i < s.results.size(); ++i) {
        auto& r = s.results[i];
        std::string note = i < s.notes.size() ? s.notes[i] : "";
        if (!r.counted && note.empty()) continue;
        o << "#" << (i + 1) << "  frame " << r.frame;
        // decimal window, and the exact click rate needed for it (TPS / window)
        double tpsNow = Cfg::get().windowTps();    // the replay's TPS (its windows are in its ticks)
        // window with its decimals (as many as shown, at least 3), how far early / late, its length in ms and the
        // Hz that always hits it
        int nd = logDecimals();
        auto dec = [tpsNow, nd](double v, int early, double ef, int late, double lf) {
            if (v <= 0.001) return std::string();
            std::string edges = ef >= 0.0 && lf >= 0.0
                                    ? fmt::format(" [-{:.{}f} / +{:.{}f}]", early + ef, nd, late + lf, nd)
                                    : std::string();
            return fmt::format(" = {:.{}f}f{}, {:.{}f} ms, {:.1f} Hz", v, nd, edges, v * 1000.0 / tpsNow, nd,
                               tpsNow / v);
        };
        if (r.counted) {
            if (r.shown())
                o << "  click " << r.window() << "f (-" << r.early << " / +" << r.late << ")"
                  << dec(cbf(r.exactWindow()), r.early, r.earlyFrac, r.late, r.lateFrac);
            else o << "  click 25f+ (free)";
        }
        if (r.relCounted) {
            if (r.relShown())
                o << "  release " << r.relWindow() << "f (-" << r.relEarly << " / +" << r.relLate << ")"
                  << dec(cbf(r.exactRelWindow()), r.relEarly, r.relEarlyFrac, r.relLate, r.relLateFrac);
            else o << "  release 25f+ (free)";
        }
        if (!note.empty()) o << "  [" << note << "]";
        o << "\n";
    }
    return o.str();
}

std::vector<Result> const& results() { return s.results; }
std::vector<Cue> const& cues() {
    // CBF Count / Count every click was switched: the cues are made again (decimals or whole frames, with or
    // without the 25+ windows); the ones already reached in this attempt stay reached
    if (!active() && s.cueKeyUsed != cueKey()) {
        buildCues();
        syncCues(s.stepFrame + 1);
        ++s.version;
    }
    // the multi-press gap was changed in the settings: the groups are marked again
    int gap = std::clamp(Cfg::get().multiGap, 0, 24);
    if (gap != s.multiGapUsed) {
        s.multiGapUsed = gap;
        markMulti(s.cues);
        ++s.version;
    }
    return s.cues;
}
std::vector<Cue> countedCues() { return collectCues(); }
size_t cueCursor() { return s.cueCursor; }
int lastCue() { return s.lastCue; }
std::vector<CCPoint> const& pathPoints() { return s.path; }
std::vector<TrialLine> const& trialLines() { return s.lines; }
std::vector<CCPoint> const& currentTrialPath() { return s.trialPath; }
int version() { return s.version; }
int trialSerial() { return s.trialSerial; }

// ---------- replay files ----------

std::string currentName() {
    if (s.names.empty()) refreshList();
    return hasSelection() ? s.names[s.sel] : std::string("(none)");
}

void selectReplay(int delta) {
    refreshList();
    if (s.names.empty()) return;
    int n = static_cast<int>(s.names.size());
    s.sel = ((s.sel + delta) % n + n) % n;
    Mod::get()->setSavedValue<std::string>("replayName", s.names[s.sel]);
}

std::string newReplay(std::string const& rawName) {
    std::string name = rawName;
    while (!name.empty() && name.back() == ' ') name.pop_back();
    while (!name.empty() && name.front() == ' ') name.erase(name.begin());
    if (name.empty()) return "Enter a name first";
    refreshList();
    if (std::find(s.names.begin(), s.names.end(), name) != s.names.end()) return "A replay with that name exists";
    s.macro.clear(); s.clicks.clear(); s.results.clear(); s.cues.clear(); s.track.clear();
    s.clickPos.clear(); s.relPos.clear(); s.path.clear(); s.downToClick.clear(); s.relToClick.clear();
    s.cueCursor = 0;
    s.lastCue = -1;
    s.replayTps = currentTpsInt();
    syncTrial();
    s.cursor = 0;
    ++s.version;
    (void)utils::file::writeString(replayPath(name), encode());
    Mod::get()->setSavedValue<std::string>("replayName", name);
    refreshList();
    // the new replay is selected right away (before, the list kept the old one selected)
    for (int i = 0; i < static_cast<int>(s.names.size()); ++i) if (s.names[i] == name) s.sel = i;
    s.msg = "Created " + name;
    return "Created \"" + name + "\" - selected";
}

std::string saveReplay() {
    refreshList();
    if (!hasSelection()) return "Create a replay with New first";
    autosave();
    return "Saved \"" + s.names[s.sel] + "\"";
}

std::string loadReplay() {
    refreshList();
    if (!hasSelection()) return "No replay selected";
    if (!loadSelected()) return "Could not read the file";
    if (auto pl = PlayLayer::get()) syncCues(frameOf(pl));
    s.msg = "Loaded " + s.names[s.sel];
    return "Loaded \"" + s.names[s.sel] + "\" (" + std::to_string(s.clicks.size()) + " clicks)" + repairNote();
}

std::string deleteReplay() {
    refreshList();
    if (!hasSelection()) return "No replay selected";
    std::string name = s.names[s.sel];
    std::remove(replayPath(name).string().c_str());
    s.sel = 0;
    Mod::get()->setSavedValue<std::string>("replayName", "");
    refreshList();
    return "Deleted \"" + name + "\"";
}

void openReplaysFolder() {
    (void)utils::file::openFolder(replaysDir());
}

// ---------- window sounds ----------
// Every band has a sound number 1..9 (set in the band list, 0 = silent).
// Built in: resources/sfx/cue_1.wav .. cue_9.wav (made by tools/gen_cues.ps1 to sound like the reference).
// Your own sounds: 1.wav .. 9.wav (or .ogg / .mp3) in <save dir>/sounds replace them.
namespace {
    asp::fs::Path soundsDir() {
        auto d = Mod::get()->getSaveDir();
        d /= "sounds";
        (void)utils::file::createDirectoryAll(d);
        return d;
    }
    // full path of your sound n (1..9), or "" when there is none
    std::string customSound(int n) {
        static std::string cache[10];
        static bool looked[10] = {};
        static auto lastLook = std::chrono::steady_clock::now();
        // look again every few seconds, so files added while the game runs are picked up
        if (std::chrono::steady_clock::now() - lastLook > std::chrono::seconds(5)) {
            for (auto& l : looked) l = false;
            lastLook = std::chrono::steady_clock::now();
        }
        if (n < 1 || n > 9) return "";
        if (!looked[n]) {
            looked[n] = true;
            cache[n].clear();
            for (char const* ext : {".wav", ".ogg", ".mp3"}) {
                auto p = soundsDir();
                p /= (std::to_string(n) + ext);
                if (std::filesystem::exists(std::filesystem::path(p.string()))) { cache[n] = p.string(); break; }
            }
        }
        return cache[n];
    }
}

void openSoundsFolder() {
    (void)utils::file::openFolder(soundsDir());
}

// Sound n (1..9): your own n.wav (or .ogg / .mp3) in the sounds folder, else the built-in cue_n.wav
// (1 a low "thunk", 2..9 bell dings, higher and higher).
void previewSound(int n) {
    if (n < 1 || n > 9) return;
    std::string path = customSound(n);
    if (path.empty()) {
        auto name = "cue_" + std::to_string(n) + ".wav";
        path = std::string(Mod::get()->expandSpriteName(name.c_str()));
    }
    FMODAudioEngine::sharedEngine()->playEffect(path, 1.f, 1.f, 1.f);
}

// The sound of the window's band (its "Sound" in the band list; none = silent). A window in a gap of the band
// list uses the nearest band, like its ring color.
void playCue(int window, float exact) {
    auto& c = Cfg::get();
    int band = c.colorBandFor(window, exact);
    if (band < 0) return;
    previewSound(c.bands[band].sound);
}

} // namespace kt::counter
