#pragma once
#include <Geode/Geode.hpp>
#include <string>
#include <vector>
#include "Config.hpp"

// Public surface of every feature module. Hooks live in Hooks.cpp and only call these.
namespace kt {

// Which objects a layout keeps (Layout mode in a level hides the rest, Make Layout in the editor deletes it):
// only objects with a hitbox, special blocks like the D block, and the blue / orange teleport portals. The
// level's invisible logic stays too (triggers, collision blocks, start positions: nobody sees them while playing,
// and the level needs them).
namespace objinfo {
    // the blue (747) and orange (749) teleport portal
    inline bool isTeleportPortal(GameObject* o) {
        return o->m_objectID == 747 || o->m_objectID == 749 || o->m_objectType == GameObjectType::TeleportPortal;
    }
    // the player touches / uses it: blocks, slopes, spikes, saws, breakable blocks, orbs, pads, portals, coins...
    // Decoration, "no touch" objects, text, particles and other special objects have no hitbox.
    inline bool hasHitbox(GameObject* o) {
        if (o->m_isTrigger || o->m_isDecoration || o->m_isDecoration2 || o->m_isNoTouch) return false;
        switch (o->m_objectType) {
            case GameObjectType::Decoration:
            case GameObjectType::EnterEffectObject:
            case GameObjectType::CollisionObject:
            case GameObjectType::Special: return false;
            default: return true;
        }
    }
    // special objects that are only something to look at: text (914), particle objects (2065), counter labels (1615)
    inline bool isVisualOnly(GameObject* o) {
        int id = o->m_objectID;
        return !o->m_isTrigger && (id == 914 || id == 2065 || id == 1615);
    }
    // special blocks like the D block (and the other letter blocks): they change the player when touched, so a
    // layout keeps them (before they counted as "no hitbox" and were deleted)
    inline bool isSpecialBlock(GameObject* o) {
        return o->m_objectType == GameObjectType::Special && !o->m_isTrigger && !isVisualOnly(o);
    }
    inline bool keepInLayout(GameObject* o) {
        if (isVisualOnly(o)) return false;
        return hasHitbox(o) || isTeleportPortal(o) || isSpecialBlock(o) || o->m_isTrigger ||
               o->m_objectType == GameObjectType::CollisionObject || o->m_objectID == 31;    // 31 = start position
    }
}

// Every draw node of the mod. CCDrawNode normally blends as if colors were premultiplied by their alpha; ours are
// not, so a see-through fill (alpha 0) was ADDED to the screen and every box / line glowed. Normal alpha blending.
inline cocos2d::CCDrawNode* newDrawNode() {
    auto n = cocos2d::CCDrawNode::create();
    if (n) n->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
    return n;
}

namespace hitbox {
    void enter();              // new level: forget cached objects and nodes
    void update(PlayLayer*);   // draws hitboxes / borders / trail each frame
    void updateEditor(LevelEditorLayer*);   // the same in the level editor (building and playtest)
    void onTick(GJBaseGameLayer*);          // once per physics tick: adds one trail box (level or editor)
    void onClick(GJBaseGameLayer*, bool down, bool p1);   // a click / release: trail color, hitborder dot
    void reset();              // clears trail history (on every death / restart)
}

struct PState;                 // a player's whole physics state (PlayerState.hpp)

namespace path {
    void update(PlayLayer*);   // pathfinder: simulates a dummy player forward
    bool simulating();         // true while the dummy is being stepped
    bool isDummy(PlayerObject* p);   // p is the preview dummy (not one of your players)
    PlayerObject* dummy();     // the preview dummy (null if there is none)
    void onSimDeath(GameObject* obj);
    void reset();
    void forget();             // the level is already gone: drop the dummy without touching it
    // Pathfinder v2 (v2.0.3): the dummy plays ahead for the bot - from a saved state of player 1, with the button
    // held (hold) or let go from then on - until it dies, gets to goalX or has run maxTicks ticks of dt each.
    // Far cheaper than a real try. false = nothing was run (no dummy / no time).
    // flipAt (v2.0.5): after this many ticks the dummy switches the button once more (-1 = never); flip2 / flip3
    // (v2.0.8): a third / fourth switch after that many ticks (each later than the one before, -1 = none)
    // p2 (v2.0.9): `st` is player 2's state (2-player levels, dual parts: the dummy plays player 2)
    struct ProbeJob {
        PState const* st = nullptr; bool hold = false; int flipAt = -1; int flip2 = -1; int flip3 = -1; bool p2 = false;
    };
    struct ProbeResult { bool ran = false, dead = false, passed = false; int ticks = 0; float x = 0.f; };
    bool probe(PlayLayer*, std::vector<ProbeJob> const& jobs, float dt, int maxTicks, float goalX,
               std::vector<ProbeResult>& out, double budgetMs);
    // v2.0.9 - the dummy's own search (Bot.cpp, deepPlan): from each root in turn (a saved state at `tick`, the
    // button switched there to `hold`) it plays on and searches by itself - up, down and back, a switch on ANY tick
    // (spam) - depth-first, the latest switch before each death first, states it reached already skipped. It stops
    // at the first way that gets to goalX (or alive for maxTicks ticks, or into a portal past spotX), else it gives
    // the way that got furthest. flips: the ticks of the switches after the root's, in order. Far cheaper than real
    // tries: the real try then plays the whole way at once.
    struct PlanRoot { PState const* st = nullptr; int tick = 0; bool hold = false; };
    struct PlanOut {
        bool reached = false;
        int root = -1;                 // the root the way starts with (-1 = nothing found)
        std::vector<int> flips;
        float x = 0.f;                 // how far it got
        int nodes = 0;                 // pieces of a way it played
        long long ticks = 0;           // ticks it played
    };
    bool plan(PlayLayer*, std::vector<PlanRoot> const& roots, bool p2, float dt, float spotX, float goalX,
              int maxTicks, int maxFlips, int window, double budgetMs, PlanOut& out);
    // the green / red preview lines from a saved state (while Pathfinder v2 searches: from the switch it tries next)
    void previewFrom(PlayLayer*, PState const& st, float dt);
}

namespace noclip {
    void onHit();              // called instead of dying
    void onStep();
    float accuracy();          // 0..100
    int deaths();              // how many times you "died" in this attempt
    bool flashing();           // a hit happened within the last 0.1 s (hitboxes flash)
    void reset();
}

// Autoclicker: clicks by itself at the chosen clicks per second while a level is being played
namespace autoclick {
    void onStep(GJBaseGameLayer*);   // once per physics tick
    void reset();                    // new attempt: the button starts released
    bool injecting();                // the autoclicker is pressing right now (not you)
}

// Safe mode: an attempt in which any tool was used (noclip, speedhack, TPS, hitboxes, trail, hitborders,
// pathfinder, layout mode, bot playback, counter) is never saved - no new best, no completion.
namespace safe {
    bool blockSaves();         // Auto Safe Mode: this attempt used a tool, nothing may be saved
    void onAttemptStart(PlayLayer*, bool newLevel);   // level entered / restarted / respawned
    void check(PlayLayer*);                           // every frame and before a completion
    bool tainted();                                   // this attempt will not be saved
    std::string toolsOnList();                        // the tools that are on now ("" = none)
}

namespace speed {
    float factor();            // total time scale: speedhack * counting speed (used by the scheduler hook)
    void levelStarted(bool);   // the level started (startGame) / is loading or left: speedhack only after the start
    void updatePitch();        // music pitch follows the speedhack
    int planSteps(float dt, float& step);   // (old Physical TPS planner, not used: Hooks.cpp steps per tick)
    void onStep();             // counts physics steps for the TPS readout
    float measuredTps();
}

namespace practice {
    void sync(PlayLayer*);     // re-seek music after a checkpoint respawn
}

namespace layout {
    void apply(PlayLayer*);    // layout mode: hide decoration, paint hitbox objects white (or undo it)
    void refresh(PlayLayer*);  // every frame: applies a switch change right away (no level re-open needed)
    void reset();              // forget everything about the current level (leaving / entering a level)
    bool blockTrigger(GameObject*); // layout mode: true = this color / pulse / alpha / shader / shake trigger does nothing
    // layout mode, asked by the GameObject hooks while the level runs:
    bool whiteObject(GameObject*);                                  // true = color it white (it has a hitbox)
    unsigned char objectOpacity(GameObject*, unsigned char opacity); // see-through -> full opacity
    bool hideObject(GameObject*);                                   // true = keep it hidden (no hitbox)
    // every level color change goes through this; false = ignore it (layout mode keeps bg/ground blue)
    bool filterColor(int colorID, cocos2d::ccColor3B& color, float& fadeTime, int& copyID);
}

namespace counter {
    struct Input {
        int frame;
        bool down;
        bool p1;
        // bot frame fix: where the player was when this input happened in the recording. Playback puts the
        // player exactly there before pressing, so tiny differences can never add up and the bot follows the
        // recorded run exactly.
        bool fix = false;
        float x = 0.f, y = 0.f, rot = 0.f;
        double yv = 0.0;
    };
    struct Result {
        int frame = 0;           // the press
        int early = 0;
        int late = 0;
        bool counted = false;
        int relFrame = -1;       // its release (-1 = held to the end)
        int relEarly = 0;
        int relLate = 0;
        bool relCounted = false;
        // ticks per counted frame: the counter moves inputs in steps of one 240 TPS frame (1 tick at 240 TPS,
        // 2 at 480, 4 at 960). Before, it moved them by single ticks at any TPS, so a high TPS needed many more
        // runs (slow, laggy) and every window came out as a bigger number. early / late stay in ticks.
        int unit = 1;
        int window() const { return early + late + unit; }
        int relWindow() const { return relEarly + relLate + unit; }
        // Sub-frame precision (Decimal windows): how far past each whole-frame edge the input can still go,
        // measured with the input between two frames (like CBF). -1 = not measured. Doubles (v2.0.1): up to 10
        // decimals can be shown - a float only holds about 7 digits.
        double earlyFrac = -1.0, lateFrac = -1.0, relEarlyFrac = -1.0, relLateFrac = -1.0;
        // the window as a length in frames with decimals (e.g. 3.375), -1 if not measured
        double exactWindow() const { return earlyFrac < 0 || lateFrac < 0 ? -1.0 : early + late + earlyFrac + lateFrac; }
        double exactRelWindow() const {
            return relEarlyFrac < 0 || relLateFrac < 0 ? -1.0 : relEarly + relLate + relEarlyFrac + relLateFrac;
        }
        // under 25 frames (240 TPS frames): a real window; 25+ is a free input
        bool shown() const;
        bool relShown() const;
    };
    // Windows up to 24 frames are measured exactly. 25 or more is a free input (counting stops searching once a
    // window reaches 25). With "Count every click" (showFree, on by default) it is shown as "25+" with a ring,
    // its band's sound and a list entry - nothing is skipped. Off: like the reference, it is left out.
    constexpr int kMaxShownWindow = 24;
    inline bool shownWindow(int w, int unit = 1) { return w <= kMaxShownWindow * unit; }
    inline bool Result::shown() const { return shownWindow(window(), unit); }
    inline bool Result::relShown() const { return shownWindow(relWindow(), unit); }
    inline bool listed(bool shown) { return shown || Cfg::get().showFree; }
    // a measured decimal length, or -1 when CBF Count is off (then everything is whole frames)
    inline double cbf(double exact) { return Cfg::get().preciseCount ? exact : -1.0; }
    struct Cue {                 // one counted press or release, as shown in the level
        int frame;
        int window;
        bool release;
        cocos2d::CCPoint pos;    // where it happened in the level
        double exact = -1.0;     // window length with decimals (Decimal windows), -1 = whole frames only
        // how far the input could be early / late (frames, with decimals) - its window is early + late; -1 = unknown
        double earlyEdge = -1.0, lateEdge = -1.0;
        // multi-press ("dongta"): how many presses happen on the same frame (within the gap) as this one; 0 = alone
        int multi = 0;
        bool isFree = false;      // a 25+ frame window (free input), shown as "25+"
    };
    struct TrialLine {
        std::vector<cocos2d::CCPoint> pts;   // path of one counting trial
        bool ok;                              // survived (white) or died (red)
    };

    enum class Mode { Disabled = 0, Record = 1, Playback = 2 };

    void onLevelEnter(PlayLayer*);
    void onLevelExit();                                            // stop counting, free the saved checkpoints
    bool filterInput(bool down, int button, bool p1);              // false = swallow the real input
    void onInput(GJBaseGameLayer*, bool down, int button, bool p1);
    void beforeStep(GJBaseGameLayer*);                             // inject macro / show cues
    void afterStep();                                              // the physics step is over
    void onStoreCheckpoint(PlayLayer*, CheckpointObject*);         // practice checkpoint placed
    void onLoadCheckpoint(PlayLayer*, CheckpointObject*);          // practice respawn (before onReset)
    bool onDeath(PlayLayer*, GameObject* obj);                     // true = swallow the death
    bool onComplete(PlayLayer*);                                   // true = swallow level complete
    void onReset(PlayLayer*);                                      // after a reset AND after a checkpoint load
    void update(PlayLayer*);                                       // state machine (finish a run / respawn)
    bool pendingReset();                                           // a respawn for the next run is waiting

    Mode mode();
    void setMode(Mode);
    std::string startCounting();   // returns what happens ("Counting 5 clicks..." or why it cannot start)
    void cancelCounting();
    void abortCounting(std::string const& why);   // stop counting and show why
    float speedFactor();         // always 1 (counting runs many steps per frame instead, see Hooks.cpp)
    bool isRecording();
    bool isCounting();
    bool botPlaying();           // Playback mode with a replay: the mod is clicking, not the player
    bool injecting();            // the counter / bot is pressing right now (not you)
    std::string statusText();
    std::string summaryText();
    std::string countingText();  // "Counting.. 10/26\nETA ~51s"
    std::string macroInfo();     // "Loaded  -  30 inputs at 240 TPS"
    std::string infoText();      // everything, for Copy Info

    // data for the on-level overlay
    std::vector<Result> const& results();
    std::vector<Cue> const& cues();          // finished windows in frame order (shown one by one while playing)
    std::vector<Cue> countedCues();          // everything counted so far (grows while counting)
    size_t cueCursor();                      // how many cues the player has reached in this attempt
    int lastCue();                           // index in cues() of the last reached one, -1 = none
    bool baselineRunning();                  // the first (path recording) run of a count
    std::vector<cocos2d::CCPoint> const& pathPoints();
    std::vector<TrialLine> const& trialLines();
    std::vector<cocos2d::CCPoint> const& currentTrialPath();
    int version();               // changes whenever the overlay must be redrawn
    int trialSerial();           // changes whenever a counting trial finished (trial lines must be redrawn)

    // replay files (each returns a short message for the user)
    std::string currentName();
    void selectReplay(int delta);
    std::string newReplay(std::string const& name);
    std::string suggestedReplayName();   // "Level", or "Level (1)", "Level (2)" ... if that name is taken
    std::string saveReplay();
    std::string loadReplay();
    std::string deleteReplay();
    void openReplaysFolder();
    bool onEndAnimation();       // end animation / end screen while counting: blocked (true), counts as survived
    bool holdAttempts();         // counting, its restart or the bot: the attempt counter must not go up
    bool restartPending();       // the counter restarts the level on the next frame
    bool holdForCard();          // the title card after a count is up: the game stands still, the level waits
    void releaseCardHold();      // the title card is over: the level starts (bot playback)
    // decimal windows: the counting burst asks what to run next (normal ticks, or one tick split in two steps
    // with a moved input put in between, like Click Between Frames)
    struct StepPlan {
        enum Kind { Normal, Ticks, Split } kind = Normal;
        int ticks = 0;            // Ticks: run this many whole ticks
        double a = 0.0, b = 0.0;  // Split: the two step lengths in ticks
        int frame = 0;            // Split: frame the split starts on
        float tickDx = 0.f;       // Split: how far the player moves in one tick (to check the split)
    };
    StepPlan planStep(GJBaseGameLayer* l);
    // the split tick runs like Click Between Frames: one normal step, only the players' movement is split at
    // tau (the PlayerObject::update hook takes the split once, the moved input happens in the middle)
    struct CbfSplit { double tau = 0.5; bool down = true; bool p1 = true; };
    void armCbfSplit();                  // before the split tick
    bool takeCbfSplit(CbfSplit& out);    // player 1's update of that tick: true once
    void cbfSplitDone();                 // after the split tick
    void splitInject(GJBaseGameLayer* l);
    void noteSplitMoving(bool moving);   // the split tick: the input's player moved in parts (else it buffered)
    void splitDone(GJBaseGameLayer* l, StepPlan const& p, int stepsA, int stepsB, float xA0, float xA1);
    double tickSeconds();        // length of one tick at the counting TPS
    void refineUnsupported(double scale);   // exact-length steps do not run: decimals off for this count
    int tickOf(GJBaseGameLayer* l);   // current physics tick (GD's progress counter goes up 2 per tick)
    void openSoundsFolder();     // your own window sounds: 1.wav .. 9.wav (.ogg / .mp3 work too)
    void playCue(int window, float exact = -1.f);   // the sound of the window's band (see Cfg::bands)
    void previewSound(int n);    // plays sound n (1..9) once - the sound button of the band list

    // Pathfinder v2 (Bot.cpp) works in the same ticks as recording / playback
    void learn(GJBaseGameLayer* l);   // once per physics step: keeps tickOf() right (also while the bot searches)
    double progStep();                // GD's progress counter per tick, as measured (2 at 240 TPS)
    // one tick of a found way: where player 1 / player 2 were at the start of the tick
    struct BotTick {
        float x[2] = {0.f, 0.f}, y[2] = {0.f, 0.f}, rot[2] = {0.f, 0.f};
        double yv[2] = {0.0, 0.0};
        bool ok[2] = {false, false};
    };
    // Saves a way found by Pathfinder v2 as a new replay "<level> bot" (its inputs and its path, one entry per
    // tick), selects it and switches Playback on: the level restarts and the replay bot plays it.
    std::string adoptBotReplay(std::vector<Input> const& inputs, std::vector<BotTick> const& track, int tps);
}

// Pathfinder v2: a bot that plays the level by itself until it finds a way to the end (Bot.cpp). It leaves out the
// clicks that change nothing, presses as early and lets go as late as it can, at your TPS, using practice
// checkpoints so a try never restarts the level. The way it finds becomes a replay that the replay bot (Playback)
// plays.
namespace bot {
    std::string start();         // "Find Path" (returns what happens, or why it cannot start)
    std::string stop();          // "Stop": the search ends, the level restarts
    bool searching();            // the search runs (the mod plays the level, many tries per frame)
    bool busy();                 // a try just ended / the next one must be loaded (no game step now)
    bool loadPending();          // the next try must be loaded now (a level reset)
    double loadMs();             // how long a load takes (ms, average of the last ones)
    bool fastSearch();           // v2.0.5: the search itself runs (not the final checks): level not redrawn per tick
    void noteGameReset(double ms);   // v2.0.6: how long the game's own level reset took (time log)
    bool injecting();            // the bot is pressing right now (not you)
    bool holdAttempts();         // its tries and its restart are not your attempts
    bool restartPending();       // the level restarts on the next frame (after Stop)
    void onUpdateStart();                        // a game update of the search burst starts now (its first tick)
    void beforeStep(GJBaseGameLayer*);           // once per physics step while searching
    void onReset(PlayLayer*);                    // after every level reset / checkpoint load
    bool onDeath(PlayLayer*, PlayerObject*, GameObject*);   // true = the death is the bot's (swallowed)
    bool onEnd();                                // end of the level reached: true = swallowed (the try won)
    void update(PlayLayer*);                     // next try / found / restart after Stop
    void draw(PlayLayer*);                       // the way being tried, as a line in the level
    void onLevelExit();                          // the level is left / destroyed: everything is let go
    std::string statusText();
}

namespace view {
    void reset();              // new level: forget cached nodes
    void update(PlayLayer*);   // window counter overlay: path, donut rings, window numbers, stats
    // the title card (level name + colored legend) after a count; false if it could not be shown
    bool showTitleCard(PlayLayer*);
}

namespace editorlayout {
    int apply(LevelEditorLayer*);   // turns the level in the editor into a layout; returns objects removed
}

namespace hud {
    void attach(PlayLayer*);
    void detach();             // the level is going away: forget its labels
    void update(PlayLayer*);
    void flash(std::string const& text);
    void noclipFlash();          // red screen flash on a noclip death
    // every press / release of YOURS (not the bot, the autoclicker or the counter's test runs): the CPS top right
    void onUserButton(bool down, bool p1);
}

namespace ui {
    void open();                 // opens the toolkit menu
    bool isOpen();
    void wheel(float y);         // mouse wheel while the menu is open: scrolls the open tab
    void spawnButton();          // creates the floating, draggable menu button (shown in every scene)
    void refreshButton();        // re-applies size after the slider changed
    cocos2d::CCSprite* modSprite(char const* name);   // one of this mod's own images
}

} // namespace kt
