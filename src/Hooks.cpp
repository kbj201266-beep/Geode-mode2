// Every hook of the mod lives here (one $modify per class) so two features never hook the same function twice.
//
// Hook order: the hooks the window counter / bot depend on run FIRST, before other mods (Silicate, QOLMod,
// other bots and counters hook the same functions). Otherwise, for example, another mod's noclip swallowed the
// death before the counter ever saw it, or another practice fix overwrote the player after our respawn.
//
// Level lifetime: the mod works with a level from the moment it finished loading (setupHasCompleted) until you
// quit it (onQuit) or it is destroyed. PlayLayer::onExit is NOT used any more: GD calls it while you are still
// in the level (pausing), and treating that as "left the level" switched everything off - the counter stopped
// with "level was not ready", and hitboxes / the yellow line froze, also after restarting.
#include "Common.hpp"
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/GJGameLevel.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/EffectGameObject.hpp>
#include <Geode/modify/GradientTriggerObject.hpp>
#include <Geode/modify/GameObject.hpp>
#include <Geode/modify/GameManager.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/RingObject.hpp>
#include <Geode/modify/CCCircleWave.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

using namespace geode::prelude;

namespace {
    // Your attempt counts while counting (backup to the updateAttempts hook): remembered when counting starts and
    // put back when it is over, so the level's attempts, the "Attempt N" text and your total attempts stay as
    // they were - however many times the counter restarted the level.
    struct AttemptSave {
        bool on = false;
        int play = 0;                                  // PlayLayer::m_attempts ("Attempt N")
        int stat = 0;                                  // total attempts statistic
        std::optional<geode::SeedValueRSV> level;      // the level's own attempt count
    };
    AttemptSave g_att;
    void trackAttempts(PlayLayer* pl, bool force = false) {
        bool counting = kt::counter::isCounting() || kt::bot::searching();     // (Pathfinder v2's tries too)
        auto gsm = GameStatsManager::sharedState();
        if (counting && !g_att.on) {
            g_att.on = true;
            g_att.play = pl->m_attempts;
            g_att.stat = gsm ? gsm->getStat("2") : 0;
            g_att.level.reset();
            if (pl->m_level) g_att.level = pl->m_level->m_attempts;
        } else if (!counting && g_att.on &&
                   (force || (!kt::counter::restartPending() && !kt::bot::restartPending()))) {
            // (waits for the restart that ends the count, so that one is undone too)
            g_att.on = false;
            if (pl->m_attempts != g_att.play) {
                pl->m_attempts = g_att.play;
                if (pl->m_attemptLabel) pl->m_attemptLabel->setString(fmt::format("Attempt {}", g_att.play).c_str());
            }
            if (pl->m_level && g_att.level) pl->m_level->m_attempts = *g_att.level;
            if (gsm) {
                int now = gsm->getStat("2");
                if (now != g_att.stat) gsm->incrementStat("2", g_att.stat - now);
            }
        }
    }
    // true while the window counter runs many game steps inside one rendered frame: the overlays are then
    // drawn once after the burst instead of after every step
    bool g_fastForward = false;
    struct FastForward {
        FastForward() { g_fastForward = true; }
        ~FastForward() { g_fastForward = false; }     // never stays on, whatever happens inside the burst
    };
    // the pathfinder preview, or a Pathfinder v2 burst: effects nobody sees (circles, particles, shakes, shines,
    // the respawn flash) are skipped - inside a burst they only cost time. NOT while the window counter counts:
    // its runs stay exactly the game's own (v1.10.16 skipped them there too and stepped 8 ticks per update -
    // clicks were skipped and the windows came out wrong).
    bool botBurstNow() { return g_fastForward && kt::bot::searching(); }
    bool quietFx() { return kt::path::simulating() || botBurstNow(); }

    // the level that finished loading and has not been left yet. Nothing of the mod draws or simulates
    // outside of it: the game already runs frames while a level is still loading.
    PlayLayer* g_ready = nullptr;

    int g_steps = 0;          // physics steps run so far (to see whether a counting burst moved the game at all)
    int g_fullSteps = 0;      // the same without half ticks
    // > 0: the next update() runs exactly this much time (decimal windows), not GD's rounded ticks
    double g_forcedDelta = 0.0;
    // GD's getModifiedDelta does not return plain seconds: what it returns per second of real time is measured
    // during normal play (before, the forced steps were given in seconds, the game ran no step at all and the
    // counter stopped with "the game ran no physics steps").
    double g_deltaScale = 0.0, g_sumR = 0.0, g_sumDt = 0.0;
    int g_forcedIdle = 0;     // exact-time updates in a row that ran no step (with the resume timer done)
    // Physical TPS: > 0 while update() runs ONE physics step of exactly this many seconds (see getModifiedDelta)
    double g_tpsStep = 0.0;
    double g_tpsAcc = 0.0;    // real time that has not been stepped yet (Physical TPS)

    // CBF split (counter's decimal windows, see KtPlayer): state of the split tick running right now
    bool g_cbfMid = false;           // inside the split: player updates go straight to the game
    bool g_cbfP2Done = false;        // player 2 already moved inside player 1's update this tick (dual)
    bool g_cbfRot[2] = {false, false};   // the end of the tick finishes these players' rotation with g_cbfRotDt
    float g_cbfRotDt = 0.f;
    CCPoint g_cbfStart[2];           // the players' positions at the start of the tick

    // one game tick at 240 TPS in GD's time (shorter inside a time warp below 1)
    double vanillaTick(GJBaseGameLayer* l) {
        return (1.0 / 240.0) * std::clamp(static_cast<double>(l->m_gameState.m_timeWarp), 0.05, 1.0);
    }
    int g_idleBursts = 0;     // counting bursts in a row that ran no physics step
    int g_warnIn = -1;        // fallback frames for the warning if the level start could not be held
    bool g_warnPending = false;   // someone else's level: the warning comes before the level starts

    std::string cheatWarningText(std::string const& tools) {
        std::string text = "These tools are on:\n<cy>" + tools + "</c>\n\n";
        if (Cfg::get().safeMode) text += "Auto Safe Mode is on: <cg>nothing of this run is saved</c> (no new best, no completion).";
        else text += "<cr>Auto Safe Mode is OFF</c> - this run could be saved with cheats!";
        return text;
    }

    // Fallback only (the level had already started): pause and warn.
    void cheatWarning(PlayLayer* pl) {
        auto tools = kt::safe::toolsOnList();
        if (tools.empty()) return;
        if (!pl->m_isPaused && !pl->m_hasCompletedLevel) pl->pauseGame(false);
        FLAlertLayer::create(nullptr, "Warning", cheatWarningText(tools), "OK", nullptr)->show();
    }

    // everything that holds pointers into a level lets go of them while that level still exists
    void leaveLevel() {
        kt::speed::levelStarted(false);
        kt::bot::onLevelExit();   // Pathfinder v2 lets go of its checkpoints while the level is still alive
        kt::counter::onLevelExit();
        kt::path::reset();        // releases the pathfinder dummy while its level is still alive
        kt::hitbox::enter();
        kt::view::reset();
        kt::hud::detach();
        kt::layout::reset();
        g_ready = nullptr;
    }

    // Lives as a child of the PlayLayer and dies with it. If a level is destroyed without onQuit reaching us
    // (another mod replacing the scene...), the mod forgets it here instead of touching freed nodes later.
    class LevelGuard : public CCNode {
    public:
        PlayLayer* m_owner = nullptr;
        static LevelGuard* create(PlayLayer* owner) {
            auto r = new LevelGuard();
            if (r->init()) {
                r->m_owner = owner;
                r->setID("kt-level-guard");
                r->autorelease();
                return r;
            }
            delete r;
            return nullptr;
        }
        ~LevelGuard() override {
            if (!m_owner || g_ready != m_owner) return;
            kt::speed::levelStarted(false);
            kt::bot::onLevelExit();
            kt::counter::onLevelExit();
            kt::path::forget();       // never touch the dummy: its level is being destroyed right now
            kt::hitbox::enter();
            kt::view::reset();
            kt::hud::detach();
            kt::layout::reset();
            g_ready = nullptr;
        }
    };
}

class $modify(KtPlayLayer, PlayLayer) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("PlayLayer::destroyPlayer", Priority::First);
        (void)self.setHookPriority("PlayLayer::resetLevel", Priority::First);
        (void)self.setHookPriority("PlayLayer::loadFromCheckpoint", Priority::First);
        (void)self.setHookPriority("PlayLayer::storeCheckpoint", Priority::First);
        (void)self.setHookPriority("PlayLayer::levelComplete", Priority::First);
        (void)self.setHookPriority("PlayLayer::postUpdate", Priority::First);
    }

    // every color change of the level (color triggers, level start colors) - layout mode keeps bg/ground blue
    void updateColor(ccColor3B& color, float fadeTime, int colorID, bool blending, float opacity, ccHSVValue& copyHSV,
                     int colorIDToCopy, bool copyOpacity, EffectGameObject* callerObject, int unk1, int unk2) {
        if (!kt::layout::filterColor(colorID, color, fadeTime, colorIDToCopy)) return;
        PlayLayer::updateColor(color, fadeTime, colorID, blending, opacity, copyHSV, colorIDToCopy, copyOpacity,
                               callerObject, unk1, unk2);
    }

    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        kt::speed::levelStarted(false);    // speedhack only once the level has started (see startGame)
        kt::bot::onLevelExit();            // nothing of Pathfinder v2 from another level
        kt::hitbox::enter();
        kt::path::reset();
        kt::view::reset();
        kt::layout::reset();
        kt::noclip::reset();
        kt::hud::attach(this);
        kt::layout::apply(this);
        kt::counter::onLevelEnter(this);
        g_att = AttemptSave{};             // attempt backup belongs to one level only
        kt::safe::onAttemptStart(this, true);
        if (auto guard = LevelGuard::create(this)) this->addChild(guard);
        g_ready = this;
        g_idleBursts = 0;
        // someone else's level: the warning comes BEFORE the level starts (startGame below waits for OK)
        g_warnPending = m_level && m_level->m_levelType != GJLevelType::Editor;
        g_warnIn = g_warnPending ? 180 : -1;
    }

    // The level only starts after OK on the tools warning (someone else's level with tools on).
    void startGame() {
        if (g_warnPending) {
            g_warnPending = false;
            g_warnIn = -1;
            auto tools = kt::safe::toolsOnList();
            if (!tools.empty()) {
                Ref<PlayLayer> self = this;
                createQuickPopup("Warning", cheatWarningText(tools), "OK", nullptr, [self](FLAlertLayer*, bool) {
                    if (PlayLayer::get() == self.data()) self->startGame();     // OK: now the level starts
                });
                return;
            }
        }
        PlayLayer::startGame();
        kt::speed::levelStarted(true);     // from now on the speedhack acts (the entering screen ran at 1x)
    }

    void onQuit() {
        kt::counter::cancelCounting();     // never leave the game running at counting speed
        // quitting in the middle of a count: put the attempt counts back before the level is saved
        if (g_ready == this && g_att.on) trackAttempts(this, true);
        g_att = AttemptSave{};
        if (g_ready == this) leaveLevel();
        PlayLayer::onQuit();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (g_ready != this) return;        // level still loading / already left: touch nothing
        kt::safe::check(this);
        if (g_fastForward) return;          // counting burst: drawn once afterwards
        // fallback: the level started without passing through startGame (another mod?) - warn with a pause
        if (g_warnIn > 0 && --g_warnIn == 0 && g_warnPending) {
            g_warnPending = false;
            cheatWarning(this);
        }
        kt::layout::refresh(this);          // layout mode switched in the menu: applied right away
        // Pathfinder v2: while it searches, the burst in update() drives it; otherwise only its restart after Stop
        if (!kt::bot::searching()) kt::bot::update(this);
        kt::bot::draw(this);
        // pathfinder first: it borrows level objects for its preview and puts them back, so the hitboxes /
        // hitborders are drawn from the restored level
        kt::path::update(this);
        kt::hitbox::update(this);
        kt::counter::update(this);
        trackAttempts(this);                // after the counter: its last restart is already done
        kt::view::update(this);
        kt::hud::update(this);
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        // GD "kills" the player with an invisible anticheat spike at the start of every level. That is not a real
        // death - it must always reach the game, and the counter must never treat it as a failed run.
        if (obj == m_anticheatSpike) {
            PlayLayer::destroyPlayer(player, obj);
            return;
        }
        if (kt::path::simulating()) {          // dummy player died: never touch the real one
            kt::path::onSimDeath(obj);
            return;
        }
        if (kt::bot::onDeath(this, player, obj)) return;     // Pathfinder v2: one of its tries ended

        // counting that is not really running must never act like noclip
        if (kt::counter::isCounting() && g_ready != this)
            kt::counter::abortCounting("Stopped - the level was not ready for counting, try again");
        if (kt::counter::onDeath(this, obj)) return;
        if (Cfg::get().noclip) {
            kt::noclip::onHit();
            return;
        }
        // Auto Safe Mode, second guard: a death in an attempt that used tools never changes your best
        if (kt::safe::blockSaves() && m_level) {
            auto normal = m_level->m_normalPercent;
            auto newNormal = m_level->m_newNormalPercent2;
            PlayLayer::destroyPlayer(player, obj);
            m_level->m_normalPercent = normal;
            m_level->m_newNormalPercent2 = newNormal;
            return;
        }
        PlayLayer::destroyPlayer(player, obj);
    }

    // GD's own hitboxes. GD shows them by itself while you are dead (its "hitboxes on death") - the toolkit's
    // "Hitboxes on death" switch decides that now: on = the toolkit draws its hitboxes when you die, off = none.
    // GD's own "Show hitboxes" (always on in practice) is left as it is.
    bool shouldDrawDebugHitboxes() {
        if (!PlayLayer::shouldDrawDebugHitboxes()) return false;
        bool dead = m_playerDied || (m_player1 && m_player1->m_isDead);
        if (dead && !m_isDebugDrawEnabled) return false;
        return true;
    }

    // no "New Best" popup for an attempt that used tools
    void showNewBest(bool newReward, int orbs, int diamonds, bool demonKey, bool noRetry, bool noTitle) {
        if (kt::safe::tainted()) return;
        PlayLayer::showNewBest(newReward, orbs, diamonds, demonKey, noRetry, noTitle);
    }

    void resetLevel() {
        kt::counter::onLoadCheckpoint(this, nullptr);   // filled in below if this respawn loads a checkpoint
        if (botBurstNow()) {
            // (v2.0.6) Pathfinder v2's time log: how much of a try's load is the game's own level reset
            auto rt0 = std::chrono::steady_clock::now();
            PlayLayer::resetLevel();
            kt::bot::noteGameReset(
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rt0).count());
        } else {
            PlayLayer::resetLevel();
        }
        kt::hitbox::reset();
        kt::noclip::reset();
        kt::autoclick::reset();
        kt::counter::onReset(this);
        kt::counter::onLoadCheckpoint(this, nullptr);
        kt::bot::onReset(this);                         // Pathfinder v2: its next try starts here
        kt::practice::sync(this);
        kt::layout::apply(this);
        kt::safe::onAttemptStart(this, false);          // a new attempt starts clean (if no tool is on)
    }

    // Pathfinder v2 restarts the level thousands of times inside a burst: the song is not started over every time
    // (that only cost time). It starts normally with the restart after the search. (Not while counting: the
    // counter's runs stay exactly the game's own.)
    void startMusic() {
        if (botBurstNow()) return;
        PlayLayer::startMusic();
    }

    // v2.0.5 - Pathfinder v2 much faster: while it searches, which objects are on screen (showing / hiding them,
    // their colors, enter effects) is worked out ONCE per drawn frame (end of botBurst) instead of after every few
    // ticks and every level reset of thousands of tries. That was a big part of each try in levels with lots of
    // decoration. The collisions do not use it. The checks at the end (prune, middle, from the start) run with it
    // as always, so the way that is kept is the game's own.
    void updateVisibility(float dt) {
        if (botBurstNow() && kt::bot::fastSearch()) return;
        PlayLayer::updateVisibility(dt);
    }
    // the progress bar / info text: only what you see, nobody sees them inside a burst
    void updateProgressbar() {
        if (botBurstNow()) return;
        PlayLayer::updateProgressbar();
    }
    void updateInfoLabel() {
        if (botBurstNow()) return;
        PlayLayer::updateInfoLabel();
    }

    // a practice checkpoint is placed: the bot recorder remembers the whole player with it
    void storeCheckpoint(CheckpointObject* cp) {
        PlayLayer::storeCheckpoint(cp);
        kt::counter::onStoreCheckpoint(this, cp);
    }

    void loadFromCheckpoint(CheckpointObject* cp) {
        PlayLayer::loadFromCheckpoint(cp);
        kt::counter::onLoadCheckpoint(this, cp);
        kt::counter::onReset(this);        // keeps the recording, cuts it back to the checkpoint frame
        kt::practice::sync(this);
    }

    // Counting, the restart after it and the bot never add attempts: your attempt count stays as it was.
    void updateAttempts() {
        if (kt::counter::holdAttempts() || kt::bot::holdAttempts()) return;
        PlayLayer::updateAttempts();
    }

    // Reaching the end while counting only means "survived": no end animation, no complete text / effect and
    // no end screen. Before, every trial that reached the end queued its own clear screen.
    // Pathfinder v2: a try that reaches the end has found the way (nothing of the end is shown either).
    void playEndAnimationToPos(CCPoint pos) {
        if (kt::bot::onEnd()) return;
        if (kt::counter::onEndAnimation()) return;
        PlayLayer::playEndAnimationToPos(pos);
    }
    void playPlatformerEndAnimationToPos(CCPoint pos, bool instant) {
        if (kt::bot::onEnd()) return;
        if (kt::counter::onEndAnimation()) return;
        PlayLayer::playPlatformerEndAnimationToPos(pos, instant);
    }
    void showCompleteText() {
        if (kt::counter::isCounting() || kt::bot::searching()) return;
        PlayLayer::showCompleteText();
    }
    void showCompleteEffect() {
        if (kt::counter::isCounting() || kt::bot::searching()) return;
        PlayLayer::showCompleteEffect();
    }
    void showEndLayer() {
        if (kt::counter::isCounting() || kt::bot::searching()) return;
        PlayLayer::showEndLayer();
    }

    void levelComplete() {
        if (kt::bot::onEnd()) return;
        if (kt::counter::onComplete(this)) return;
        // Safe mode: an attempt that used any tool is marked as a test run, so nothing is saved or submitted
        kt::safe::check(this);
        // A level finished by replay playback was not played by you: never save or submit it.
        if (kt::counter::botPlaying()) m_isTestMode = true;
        PlayLayer::levelComplete();
    }
};

class $modify(KtBaseLayer, GJBaseGameLayer) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("GJBaseGameLayer::processCommands", Priority::First);
        (void)self.setHookPriority("GJBaseGameLayer::handleButton", Priority::First);
        (void)self.setHookPriority("GJBaseGameLayer::update", Priority::First);
        (void)self.setHookPriority("GJBaseGameLayer::getModifiedDelta", Priority::First);
    }

    // GD rounds the time of every update to whole 1/240 s ticks (and keeps the rest for later), and update() runs
    // round(time * 240) steps of that time. Exact steps are needed by the counter's decimal runs and by Physical
    // TPS, so while they run this returns exactly the asked time.
    double getModifiedDelta(float dt) {
        if (g_forcedDelta > 0.0) {
            // The game's own function must still run: it also sets up the step (resume timer, step planning).
            // It runs with the carried-over remainder cleared on at least one 240 TPS tick, so it plans
            // round(asked / tick) steps and never 0 (a split step shorter than half a tick planned 0 before), then
            // the remainder is put back and the EXACT asked time is returned as the length.
            double saved = m_extraDelta;
            m_extraDelta = 0.0;
            (void)GJBaseGameLayer::getModifiedDelta(static_cast<float>(std::max(g_forcedDelta, vanillaTick(this))));
            m_extraDelta = saved;
            return g_forcedDelta * (g_deltaScale > 0.0 ? g_deltaScale : 1.0);
        }
        if (g_tpsStep > 0.0) {
            // Physical TPS. Before, the game rounded every short update to whole 1/240 s ticks: at 1000 TPS most
            // updates became 0 and the rest 1/240 s, so the physics stayed at 240 TPS (Physical TPS did nothing).
            // Now the game's own function still runs on one 240 TPS tick (resume timer, planning ONE step), the
            // carried-over time stays as it was, and the step is exactly one tick of your TPS. During GD's short
            // pause after a respawn (resume timer) no physics run, like in the normal game.
            bool resuming = m_resumeTimer > 0;
            double saved = m_extraDelta;
            m_extraDelta = 0.0;
            (void)GJBaseGameLayer::getModifiedDelta(static_cast<float>(vanillaTick(this)));
            m_extraDelta = saved;
            return resuming ? 0.0 : g_tpsStep;
        }
        double r = GJBaseGameLayer::getModifiedDelta(dt);
        // learn what the game returns per second of real time (normal play, not while forcing)
        if (dt > 0.0005f && dt < 0.25f && r > 0.0) {
            g_sumR += r;
            g_sumDt += dt;
            if (g_sumDt > 0.3) g_deltaScale = g_sumR / g_sumDt;
            if (g_sumDt > 20.0) { g_sumR *= 0.5; g_sumDt *= 0.5; }
        }
        return r;
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        g_cbfP2Done = false;                         // (CBF split: see KtPlayer) nothing left from the last tick
        g_cbfRot[0] = g_cbfRot[1] = false;
        ++g_steps;
        if (!isHalfTick) ++g_fullSteps;
        if (!isHalfTick) {
            auto& c = Cfg::get();
            if (c.showTps) kt::speed::onStep();     // only measured when it is shown
            if (c.noclip) kt::noclip::onStep();
        }
        if (kt::bot::searching() && ktIsLevel()) {
            // Pathfinder v2 plays: only it presses (no recording, no replay bot, no autoclicker)
            kt::counter::learn(this);
            kt::bot::beforeStep(this);
        } else {
            kt::counter::beforeStep(this);
            if (!isHalfTick) kt::autoclick::onStep(this);    // inside the step: recorded like a real click
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        kt::counter::afterStep();
        // hitbox trail / center line: one point per physics tick (so it follows the TPS), and in the editor's
        // playtest. Not inside a counting burst (thousands of test ticks per second, nobody sees them as a
        // trail - that work only slowed the count down)
        if (!isHalfTick && !g_fastForward && (ktIsLevel() || ktIsEditor())) kt::hitbox::onTick(this);
    }

    bool ktIsLevel() { return g_ready && static_cast<GJBaseGameLayer*>(g_ready) == this; }
    bool ktIsEditor() {
        auto ed = GameManager::sharedState()->m_levelEditorLayer;
        return ed && static_cast<GJBaseGameLayer*>(ed) == this;
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        // CPS (top right): only YOUR clicks - not the bot, the autoclicker or the counter's test runs. Counted
        // before the counter may swallow the click, so it also shows while the bot plays.
        bool mine = !kt::counter::injecting() && !kt::autoclick::injecting() && !kt::bot::injecting();
        // the toolkit menu is open: your presses go to the menu, never to the level / editor behind it
        // (releases still go through, so a button held while opening the menu is never stuck)
        if (down && mine && kt::ui::isOpen()) return;
        // Pathfinder v2 plays the level: your clicks would change its tries
        if (mine && kt::bot::searching() && ktIsLevel()) return;
        if (button == 1 && ktIsLevel() && mine) kt::hud::onUserButton(down, isPlayer1);
        if (!kt::counter::filterInput(down, button, isPlayer1)) return;
        kt::counter::onInput(this, down, button, isPlayer1);
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
        // trail: the tick of a press green, of a release cyan; hitborders: a dot on the yellow line
        if (button == 1 && !g_fastForward && (ktIsLevel() || ktIsEditor())) kt::hitbox::onClick(this, down, isPlayer1);
    }

    // pathfinder preview: what the dummy does (using an orb / pad / portal, jumping, landing...) fires no event
    // trigger of the level - before, the level reacted as if YOU had used the orb ahead
    void gameEventTriggered(GJGameEvent event, int material, int playerID) {
        if (kt::path::simulating()) return;
        GJBaseGameLayer::gameEventTriggered(event, material, playerID);
    }

    // pathfinder preview (and counting / Pathfinder v2 bursts): a pad / orb / portal never shakes the camera
    void shakeCamera(float duration, float strength, float interval) {
        if (quietFx()) return;
        GJBaseGameLayer::shakeCamera(duration, strength, interval);
    }
    // pathfinder preview (and bursts): particles of a pad / orb / portal are made (the game expects them) but
    // never shown, and they stop at once
    CCParticleSystemQuad* spawnParticle(char const* plist, int zOrder, tCCPositionType type, CCPoint pos) {
        auto p = GJBaseGameLayer::spawnParticle(plist, zOrder, type, pos);
        if (p && quietFx()) {
            p->setVisible(false);
            p->stopSystem();
        }
        return p;
    }

    // Physical TPS: one physics step of exactly one tick of `tps` (see getModifiedDelta)
    void tpsTick(double tps) {
        g_tpsStep = std::clamp(static_cast<double>(m_gameState.m_timeWarp), 0.05, 1.0) / tps;
        GJBaseGameLayer::update(static_cast<float>(g_tpsStep));
        g_tpsStep = 0.0;
    }

    // One update of a counting / Pathfinder v2 burst: exactly like v1.10.15 - 240 TPS: one update of 1/60 s (the
    // game's own 4 steps), Physical TPS: one tick of your TPS. v1.10.16 ran 8 ticks per update (and at Physical
    // TPS several ticks per update): part of GD's work happens once per update, not once per tick, so the runs
    // were no longer the same as your recording - the counter skipped clicks and every window came out alike.
    void burstStep(bool bypass, double tps) {
        if (bypass) tpsTick(tps);
        else GJBaseGameLayer::update(1.f / 60.f);
    }

    // work per drawn frame of a counting burst: as much as possible, but the menu stays smooth while it is open.
    // v2.0.3: 120 ms (before 70) - less time goes to drawing frames nobody needs while it counts (~8 drawn frames
    // per second), the rest goes to the runs
    static std::chrono::milliseconds burstBudget() {
        return kt::ui::isOpen() ? std::chrono::milliseconds(20) : std::chrono::milliseconds(120);
    }
    // Pathfinder v2's work per drawn frame: 25 ms (v2.0.1, ~30 drawn frames per second) - but v2.0.2: always room
    // for one whole try. In big levels one load (the level reset) alone takes 50-90 ms; with 25 ms a try was split
    // over two frames (the load in one, its ticks in the next) and every try paid for two drawn frames. Now a frame
    // is as long as one load plus 25 ms of ticks (at most 110 ms). 16 ms while the menu is open.
    // v2.0.5: room for about 4 tries per drawn frame (at most 300 ms): every drawn frame of a big level costs time
    // too (10-30 ms), and with one try per frame that was a big part of the search. The screen shows a few
    // pictures per second while it searches; the Stop button still reacts.
    static std::chrono::duration<double, std::milli> botBudget() {
        if (kt::ui::isOpen()) return std::chrono::duration<double, std::milli>(16.0);
        return std::chrono::duration<double, std::milli>(std::clamp(kt::bot::loadMs() * 4.0 + 40.0, 60.0, 300.0));
    }

    // the TPS you set (Physical TPS), never below 240
    static double userTps() {
        auto& c = Cfg::get();
        double t = std::isfinite(c.tps) ? static_cast<double>(c.tps) : 240.0;
        return std::max(240.0, t);
    }

    // Window counter: as many game steps per rendered frame as fit into the burst budget (burstBudget). Each run
    // that finishes is followed by the respawn for the next one right inside the burst, so dozens of runs fit in
    // one frame. The steps themselves are the same as in v1.10.15 (burstStep); the decimal runs keep their exact
    // steps.
    void countBurst(PlayLayer* pl) {
        auto& c = Cfg::get();
        bool bypass = c.tpsBypass && c.tps >= 241.f;
        double tps = bypass ? userTps() : 240.0;
        float dt = 1.f / 60.f;                              // 240 TPS: 4 ticks per call
        auto t0 = std::chrono::steady_clock::now();
        auto budget = burstBudget();
        int stepsBefore = g_steps;
        {
            FastForward ff;
            for (int i = 0; i < 20000; ++i) {
                kt::counter::update(pl);                     // finish the run / respawn for the next one
                if (!kt::counter::isCounting()) break;
                if (PlayLayer::get() != pl) break;
                if (kt::counter::pendingReset()) continue;
                // decimal windows: whole ticks up to the moved input, then its tick split in two steps with the
                // input in between (like Click Between Frames). GD's own rounding to whole ticks is bypassed only
                // for these steps (getModifiedDelta below returns exactly the asked length).
                auto plan = kt::counter::planStep(this);
                // One game tick in seconds: GD's step is 1/TPS, shorter inside a time warp (below 1).
                double tick = kt::counter::tickSeconds() * std::min(1.0, static_cast<double>(m_gameState.m_timeWarp));
                // GD's update() runs NO physics while its resume timer counts down (a few frames after every
                // respawn / checkpoint load). Before, the decimal runs treated that first empty frame as "the game
                // does not run exact steps" and switched decimals off for the whole count. Now the timer simply
                // counts down first (an update of zero time: no step, nothing carried over).
                if (plan.kind != kt::counter::StepPlan::Normal && m_resumeTimer > 0) {
                    m_extraDelta = 0.0;
                    GJBaseGameLayer::update(0.f);
                    if (std::chrono::steady_clock::now() - t0 > budget) break;
                    continue;
                }
                if (plan.kind == kt::counter::StepPlan::Ticks) {
                    int before = g_steps;
                    // GD plans its steps for 240 TPS: at a higher TPS one update() may only run ONE tick, so
                    // the ticks are run one by one
                    int reps = bypass ? std::max(1, plan.ticks) : 1;
                    double each = bypass ? tick : plan.ticks * tick;
                    for (int r = 0; r < reps; ++r) {
                        g_forcedDelta = each;
                        GJBaseGameLayer::update(static_cast<float>(each));
                        g_forcedDelta = 0.0;
                    }
                    if (g_steps == before) {
                        // no step although the timer was done: give it a few more tries before giving up
                        if (++g_forcedIdle > 30) {
                            kt::counter::refineUnsupported(g_deltaScale);
                            g_forcedIdle = 0;
                        }
                        // v2.0.4: ONE tick, never the normal 4-tick update. After a respawn the game often runs
                        // no step for a moment; the normal update(1/60) here then ran 4 ticks at once as soon as
                        // it moved again and jumped right over the split tick of a decimal run when the
                        // checkpoint was close to the click (dense clicks). That broke the split, and after 5 of
                        // those every decimal of the count was switched off ("all decimals 0").
                        if (bypass) tpsTick(tps);
                        else {
                            m_extraDelta = 0.0;
                            GJBaseGameLayer::update(static_cast<float>(tick));
                        }
                    } else {
                        g_forcedIdle = 0;
                    }
                } else if (plan.kind == kt::counter::StepPlan::Split) {
                    // the moved input happens at a fraction of this ONE tick, like Click Between Frames: one
                    // normal game step, only the players' movement is split around the input (KtPlayer below)
                    kt::counter::armCbfSplit();
                    g_forcedDelta = tick;
                    GJBaseGameLayer::update(static_cast<float>(tick));
                    g_forcedDelta = 0.0;
                    kt::counter::cbfSplitDone();
                } else {
                    burstStep(bypass, tps);                  // plain run (see burstStep)
                }
                if (PlayLayer::get() != pl) break;
                // the burst budget per drawn frame (the menu and the Stop button still react)
                if (std::chrono::steady_clock::now() - t0 > budget) break;
            }
        }
        // the game must actually step while counting; if another mod stops it, say so instead of hanging
        if (kt::counter::isCounting()) {
            if (g_steps == stepsBefore) {
                if (++g_idleBursts > 120) {
                    g_idleBursts = 0;
                    kt::counter::abortCounting("Stopped - the game ran no physics steps (another mod's bot / "
                                               "frame stepper on?)");
                }
            } else {
                g_idleBursts = 0;
            }
        }
        kt::safe::check(pl);
        kt::hitbox::update(pl);
        kt::view::update(pl);
        kt::hud::update(pl);
    }

    // Pathfinder v2: like the counting burst - as many game ticks per drawn frame as fit into the budget, with
    // the next try loaded right inside the burst. The ticks are the ones of your TPS (Physical TPS), so the bot
    // finds the way for exactly the physics you play with.
    void botBurst(PlayLayer* pl) {
        auto& c = Cfg::get();
        bool bypass = c.tpsBypass && c.tps >= 241.f;
        double tps = bypass ? userTps() : 240.0;
        auto t0 = std::chrono::steady_clock::now();
        auto budget = botBudget();
        int stepsBefore = g_steps;
        int loads = 0;
        {
            FastForward ff;
            for (int i = 0; i < 50000; ++i) {
                auto used = std::chrono::steady_clock::now() - t0;
                if (used > budget) break;
                // the next try's load (a level reset - the slow part of a try in big levels) only if it still fits
                // into this frame, or right at its start; before, a frame could run far over its time
                if (kt::bot::loadPending()) {
                    auto load = std::chrono::duration<double, std::milli>(kt::bot::loadMs());
                    if (used + load > budget && (loads > 0 || used > budget / 4)) break;
                    ++loads;
                }
                kt::bot::update(pl);                       // finish the try / load the next one
                if (!kt::bot::searching()) break;
                if (PlayLayer::get() != pl) break;
                if (kt::bot::busy()) continue;
                kt::bot::onUpdateStart();                  // (its checkpoints: only on an update's first tick)
                burstStep(bypass, tps);                    // (see burstStep)
                if (PlayLayer::get() != pl) break;
            }
        }
        // the game must actually step while it searches; if another mod stops it, say so instead of hanging
        if (kt::bot::searching()) {
            if (g_steps == stepsBefore) {
                if (++g_idleBursts > 120) {
                    g_idleBursts = 0;
                    (void)kt::bot::stop();
                    Notification::create("Pathfinder v2 stopped - the game ran no physics steps (another mod's bot / "
                                         "frame stepper on?)", NotificationIcon::Warning, 4.f)->show();
                }
            } else {
                g_idleBursts = 0;
            }
        }
        if (PlayLayer::get() != pl) return;
        // (v2.0.5) the objects on screen, once for the frame that is drawn now (skipped inside the burst)
        if (kt::bot::searching()) pl->updateVisibility(1.f / 60.f);
        trackAttempts(pl);                 // its tries are not your attempts
        kt::safe::check(pl);
        kt::hitbox::update(pl);
        kt::bot::draw(pl);
        kt::hud::update(pl);
    }

    // Physical TPS: the game's own update() runs once per tick of your TPS, each time exactly ONE physics step of
    // 1 / TPS seconds (getModifiedDelta above). Inside a time warp the ticks get shorter like in the normal game.
    void update(float dt) {
        auto& c = Cfg::get();
        auto pl = PlayLayer::get();
        bool mine = pl && static_cast<GJBaseGameLayer*>(pl) == this;
        // the title card after a count is on screen: the game stands still under it; the level (bot playback)
        // starts from the beginning once the card is over
        if (mine && kt::counter::holdForCard()) return;
        if (mine && kt::counter::isCounting() && !g_fastForward) {
            if (g_ready == pl) {
                countBurst(pl);
                return;
            }
            // counting without a ready level would only block clicks and deaths: stop it
            kt::counter::abortCounting("Stopped - the level was not ready for counting, try again");
        }
        if (mine && kt::bot::searching() && !g_fastForward) {
            if (g_ready == pl) {
                botBurst(pl);
                return;
            }
            (void)kt::bot::stop();
        }
        if (!c.tpsBypass || c.tps < 241.f || !mine) {
            g_tpsAcc = 0.0;
            GJBaseGameLayer::update(dt);
            return;
        }
        // GD's short pause after a respawn / resume (no physics for a few frames): exactly like the game
        if (m_resumeTimer > 0) {
            g_tpsAcc = 0.0;
            GJBaseGameLayer::update(dt);
            return;
        }
        double tps = userTps();
        // real time to step (never more than 1/4 s at once, e.g. after a hitch)
        g_tpsAcc = std::min(g_tpsAcc + std::max(0.0, static_cast<double>(dt)), 0.25);
        // TPS has no upper limit: run the ticks, but never more than ~14 ms per frame. If the device cannot do
        // all of them, the rest is dropped (the game runs slower than real time instead of freezing).
        auto t0 = std::chrono::steady_clock::now();
        for (int n = 1;; ++n) {
            double tick = std::clamp(static_cast<double>(m_gameState.m_timeWarp), 0.05, 1.0) / tps;
            if (g_tpsAcc + 1e-12 < tick) break;
            g_tpsAcc -= tick;
            tpsTick(tps);
            if (PlayLayer::get() != pl) break;      // the level was left inside the loop
            if ((n & 15) == 0 && std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(14)) {
                g_tpsAcc = 0.0;
                break;
            }
        }
    }
};

// Counter, decimal windows ("CBF Count"): the split tick, done the way Click Between Frames v1.5 does it (its
// source is open, MIT license). Within ONE normal game step only the players' movement is split around the moved
// input:
//   1. a player that is not "buffering" moves the part of the tick before the input; its collisions are checked
//      once, its rotation follows and its collision log is cleared
//   2. the input happens
//   3. it moves the rest of the tick; the rest of its rotation is done where the game rotates the player at the
//      end of the tick, and its "last position" is the one from the start of the tick
// A buffering player (a cube in the air, where GD keeps the click for later) does not move in parts: its input
// acts at the start of the tick, like in CBF. Blocks, triggers and the rest of the level run one normal step.
// Outside of a counter's split tick nothing here changes anything (also not with the CBF mod installed).
class $modify(KtPlayer, PlayerObject) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("PlayerObject::update", Priority::First);
    }

    // PlayerObject::resetCollisionLog is inlined on Windows: the same, written out (like CBF)
    static void clearCollisionLog(PlayerObject* p) {
        if (p->m_collisionLogTop) p->m_collisionLogTop->removeAllObjects();
        if (p->m_collisionLogBottom) p->m_collisionLogBottom->removeAllObjects();
        if (p->m_collisionLogLeft) p->m_collisionLogLeft->removeAllObjects();
        if (p->m_collisionLogRight) p->m_collisionLogRight->removeAllObjects();
        p->m_lastCollisionLeft = -1;
        p->m_lastCollisionRight = -1;
        p->m_lastCollisionBottom = -1;
        p->m_lastCollisionTop = -1;
    }

    void update(float dt) {
        auto pl = PlayLayer::get();
        if (g_cbfMid || !pl) {
            PlayerObject::update(dt);
            return;
        }
        if (this == pl->m_player2 && g_cbfP2Done) {      // already moved together with player 1 this tick
            g_cbfP2Done = false;
            return;
        }
        kt::counter::CbfSplit sp;
        if (this != pl->m_player1 || !kt::counter::takeCbfSplit(sp)) {
            PlayerObject::update(dt);
            return;
        }
        splitTick(pl, dt, sp);
    }

    void splitTick(PlayLayer* pl, float dt, kt::counter::CbfSplit const& sp) {
        PlayerObject* p2 = pl->m_player2;
        bool dual = pl->m_gameState.m_isDualMode && p2;
        bool click = sp.down;
        auto rings = [](PlayerObject* p) { return p && p->m_touchingRings && p->m_touchingRings->count() > 0; };
        // CBF's rule: only these players move in parts, the others are "buffering"
        auto moving = [&](PlayerObject* p, PlayerObject* other) {
            return p->m_isOnGround || p->m_isDashing || p->m_isDart || p->m_isBird || p->m_isShip || p->m_isSwing ||
                   (p->m_isRobot && !click) || (rings(p) && click) || (dual && rings(other) && click);
        };
        bool split1 = moving(this, p2);
        bool split2 = dual && moving(p2, this);
        bool ground1 = this->m_isOnGround;
        bool ground2 = dual && p2->m_isOnGround;
        g_cbfStart[0] = this->getPosition();
        if (dual) g_cbfStart[1] = p2->getPosition();
        // (v2.0.1: tau is a double - up to 10 decimals; the two parts are computed in double, then given to the
        // game as its floats)
        float a = static_cast<float>(static_cast<double>(dt) * sp.tau);
        float b = static_cast<float>(static_cast<double>(dt) * (1.0 - sp.tau));
        auto partBefore = [&](PlayerObject* p, bool startedOnGround) {
            p->update(a);
            // (CBF: fixes late inputs on platforms that move down)
            if ((p->m_yVelocity < 0) != p->m_isUpsideDown) p->m_isOnGround = startedOnGround;
            pl->checkCollisions(p, (!p->m_isOnSlope || p->m_isDart) ? 0.f : dt, true);
            p->updateRotation(a);
            clearCollisionLog(p);
        };
        kt::counter::noteSplitMoving(sp.p1 ? split1 : split2);
        g_cbfMid = true;
        if (split1) partBefore(this, ground1);
        if (split2) partBefore(p2, ground2);
        kt::counter::splitInject(pl);                // the moved input, right at its moment
        this->update(split1 ? b : dt);
        if (dual) {
            p2->update(split2 ? b : dt);
            g_cbfP2Done = true;                      // the game's own update of player 2 is skipped this tick
        }
        g_cbfMid = false;
        g_cbfRotDt = b;
        g_cbfRot[0] = split1;
        g_cbfRot[1] = split2;
    }

    // Pathfinder preview: the game applies a speed portal to BOTH of your players (GJBaseGameLayer::updateTimeMod,
    // inlined on Windows, calls this for player 1 and 2) - while the dummy runs, that speed goes to the dummy and
    // you keep yours. Before, you sped up / slowed down before you even reached the speed portal ahead.
    void updateTimeMod(float speed, bool noEffects) {
        if (kt::path::simulating()) {
            if (!kt::path::isDummy(this)) {
                if (auto d = kt::path::dummy()) d->updateTimeMod(speed, true);
                return;
            }
            noEffects = true;
        }
        PlayerObject::updateTimeMod(speed, noEffects);
    }
    // gravity / size / direction of a portal or pad the dummy uses: only the dummy changes (never you)
    void flipGravity(bool flip, bool noEffects) {
        if (kt::path::simulating()) {
            if (!kt::path::isDummy(this)) return;
            noEffects = true;
        }
        PlayerObject::flipGravity(flip, noEffects);
    }
    void togglePlayerScale(bool enable, bool noEffects) {
        if (kt::path::simulating()) {
            if (!kt::path::isDummy(this)) return;
            noEffects = true;
        }
        PlayerObject::togglePlayerScale(enable, noEffects);
    }
    void doReversePlayer(bool reverse) {
        if (kt::path::simulating() && !kt::path::isDummy(this)) return;
        PlayerObject::doReversePlayer(reverse);
    }

    // Pathfinder: the preview dummy uses orbs, pads and portals (so its line follows them), but none of their
    // effects may show in the level - before, they lit up while you were only getting close to them
    // (the same inside counting / Pathfinder v2 bursts: thousands of test runs, nobody sees their effects)
    void playBumpEffect(int type, GameObject* obj) {
        if (quietFx()) return;
        PlayerObject::playBumpEffect(type, obj);
    }
    void spawnPortalCircle(ccColor3B color, float radius) {
        if (quietFx()) return;
        PlayerObject::spawnPortalCircle(color, radius);
    }
    void spawnCircle() {
        if (quietFx()) return;
        PlayerObject::spawnCircle();
    }
    void spawnDualCircle() {
        if (quietFx()) return;
        PlayerObject::spawnDualCircle();
    }
    void playSpiderDashEffect(CCPoint from, CCPoint to) {
        if (quietFx()) return;
        PlayerObject::playSpiderDashEffect(from, to);
    }
    // the respawn flash: a Pathfinder v2 burst respawns thousands of times
    void playSpawnEffect() {
        if (botBurstNow()) return;
        PlayerObject::playSpawnEffect();
    }
    void incrementJumps() {
        if (quietFx()) return;      // the dummy's / the test runs' jumps are not your jumps (stats)
        PlayerObject::incrementJumps();
    }

    // the end of the split tick: the rest of the rotation, and the position from the start of the tick
    void updateRotation(float dt) {
        if (!g_cbfMid && (g_cbfRot[0] || g_cbfRot[1])) {
            if (auto pl = PlayLayer::get()) {
                int i = this == pl->m_player1 ? 0 : this == pl->m_player2 ? 1 : -1;
                if (i >= 0 && g_cbfRot[i]) {
                    g_cbfRot[i] = false;
                    PlayerObject::updateRotation(g_cbfRotDt);
                    this->m_lastPosition = g_cbfStart[i];
                    return;
                }
            }
        }
        PlayerObject::updateRotation(dt);
    }
};

// Auto Safe Mode at the source: an attempt that used a tool can not save a percentage (normal or practice),
// can not count as completed and gives no rewards - whatever path in the game tries to save it.
class $modify(KtLevel, GJGameLevel) {
    void savePercentage(int percent, bool isPracticeMode, int clicks, int attempts, bool isChkValid) {
        if (kt::safe::blockSaves()) return;
        GJGameLevel::savePercentage(percent, isPracticeMode, clicks, attempts, isChkValid);
    }
};

class $modify(KtStats, GameStatsManager) {
    void completedLevel(GJGameLevel* level) {
        if (kt::safe::blockSaves()) return;
        GameStatsManager::completedLevel(level);
    }
    int awardCurrencyForLevel(GJGameLevel* level) {
        if (kt::safe::blockSaves()) return 0;
        return GameStatsManager::awardCurrencyForLevel(level);
    }
};

// Level editor: hitboxes while building (every object on screen) and in the playtest (player + trail too).
class $modify(KtEditorLayer, LevelEditorLayer) {
    // called every frame in the editor, while building and while playtesting
    void updateVisibility(float dt) {
        LevelEditorLayer::updateVisibility(dt);
        kt::hitbox::updateEditor(this);
    }
    void onPlaytest() {
        kt::hitbox::reset();               // a new playtest starts with an empty trail
        LevelEditorLayer::onPlaytest();
    }
    void onStopPlaytest() {
        LevelEditorLayer::onStopPlaytest();
        kt::hitbox::reset();
    }
};

// Layout mode: color / pulse / alpha / shader / shake triggers stay in the level but do nothing when they fire.
class $modify(KtEffectObject, EffectGameObject) {
    void triggerObject(GJBaseGameLayer* layer, int uniqueID, std::vector<int> const* remapKeys) {
        if (kt::layout::blockTrigger(this)) return;
        EffectGameObject::triggerObject(layer, uniqueID, remapKeys);
    }
    // pathfinder preview: a pad / portal the dummy uses plays no animation, it is only marked as used for the
    // rest of this preview (Path.cpp puts the real state back afterwards)
    void triggerActivated(float x) {
        if (kt::path::simulating()) {
            this->m_isActivated = true;
            this->m_activated = true;
            return;
        }
        EffectGameObject::triggerActivated(x);
    }
};

class $modify(KtGradientObject, GradientTriggerObject) {
    void triggerObject(GJBaseGameLayer* layer, int uniqueID, std::vector<int> const* remapKeys) {
        if (kt::layout::blockTrigger(this)) return;
        GradientTriggerObject::triggerObject(layer, uniqueID, remapKeys);
    }
};

// The toolkit menu is open over the editor: the mouse wheel scrolls the menu only, the editor's map behind it
// stays where it is.
class $modify(KtEditorUI, EditorUI) {
    bool scrollWheel(float y, float x) {
        if (kt::ui::isOpen()) {
            kt::ui::wheel(y);
            return true;
        }
        return EditorUI::scrollWheel(y, x);
    }
};

// Unlock all icons + colors (Cheats tab): every icon, color, trail, death effect and ship fire counts as unlocked
// while the switch is on - only on this device, nothing is sent anywhere. Switched off, the game's own unlocks
// count again.
class $modify(KtGameManager, GameManager) {
    bool isIconUnlocked(int id, IconType type) {
        if (Cfg::get().unlockIcons) return true;
        return GameManager::isIconUnlocked(id, type);
    }
    bool isColorUnlocked(int id, UnlockType type) {
        if (Cfg::get().unlockIcons) return true;
        return GameManager::isColorUnlocked(id, type);
    }
};

// Layout mode: GD gives every object its color and opacity while the level runs (color channels, HSV, fading at
// the screen edges, invisible blocks, see-through channels). Objects with a hitbox get white and full opacity
// instead, objects without a hitbox stay hidden (kt::layout in Cheats.cpp decides; off = nothing changes).
class $modify(KtLayoutObject, GameObject) {
    void setObjectColor(ccColor3B const& color) {
        if (kt::layout::whiteObject(this)) {
            GameObject::setObjectColor(ccColor3B{255, 255, 255});
            return;
        }
        GameObject::setObjectColor(color);
    }
    void setChildColor(ccColor3B const& color) {
        if (kt::layout::whiteObject(this)) {
            GameObject::setChildColor(ccColor3B{255, 255, 255});
            return;
        }
        GameObject::setChildColor(color);
    }
    void setOpacity(unsigned char opacity) {
        GameObject::setOpacity(kt::layout::objectOpacity(this, opacity));
    }
    void setVisible(bool visible) {
        if (visible && kt::layout::hideObject(this)) visible = false;
        GameObject::setVisible(visible);
    }
    // pathfinder preview: a portal / pad the dummy uses does not shine
    void playShineEffect() {
        if (quietFx()) return;
        GameObject::playShineEffect();
    }
};

// Pathfinder preview: an orb the dummy uses shows no circle (the jump itself still happens for the dummy)
class $modify(KtRingObject, RingObject) {
    void spawnCircle() {
        if (quietFx()) return;
        RingObject::spawnCircle();
    }
    // the dummy used the orb: no animation, only marked as used for the rest of this preview (Path.cpp puts the
    // real state back afterwards, so you can always use it)
    void triggerActivated(float x) {
        if (kt::path::simulating()) {
            this->m_isActivated = true;
            this->m_activated = true;
            return;
        }
        RingObject::triggerActivated(x);
    }
};

// Pathfinder preview: EVERY wave effect made while the dummy runs is hidden - the big white circle and the blue
// rings around an orb / pad / portal. The game makes them right inside its orb / pad / portal code (not only
// through spawnCircle), and the dummy touched the orb again every frame, so they piled up around it before you
// even got there. The wave still runs and removes itself as usual, it is just never seen.
class $modify(KtCircleWave, CCCircleWave) {
    static CCCircleWave* create(float startRadius, float endRadius, float duration, bool fadeIn, bool easeOut) {
        auto r = CCCircleWave::create(startRadius, endRadius, duration, fadeIn, easeOut);
        if (r && quietFx()) r->setVisible(false);
        return r;
    }
};

// Speedhack: scale every frame's delta time.
class $modify(KtScheduler, CCScheduler) {
    void update(float dt) {
        kt::speed::updatePitch();
        CCScheduler::update(dt * kt::speed::factor());
    }
};

#ifdef GEODE_IS_WINDOWS
#include <Geode/modify/CCKeyboardDispatcher.hpp>
// Windows: the T key opens the menu everywhere - main menu, level list, editor, pause menu, level complete
// screen... - except while a level is actually being played (then T stays a normal game key) and while you
// type into a text box.
class $modify(KtKeyboard, CCKeyboardDispatcher) {
    static bool menuKeyAllowed() {
        if (kt::ui::isOpen()) return false;
        if (auto ime = CCIMEDispatcher::sharedDispatcher(); ime && ime->hasDelegate()) return false;   // typing
        auto scene = CCDirector::get()->getRunningScene();
        if (!scene || typeinfo_cast<CCTransitionScene*>(scene)) return false;    // scene still changing
        if (auto pl = PlayLayer::get()) {
            bool finished = pl->m_hasCompletedLevel || pl->m_levelEndAnimationStarted;
            // playing (counting / Pathfinder v2 is not playing: T opens the menu so you can press Stop)
            if (!pl->m_isPaused && !finished && !kt::counter::isCounting() && !kt::bot::searching()) return false;
        }
        if (auto el = LevelEditorLayer::get(); el && el->m_playbackMode == PlaybackMode::Playing) return false;
        return true;
    }

    bool dispatchKeyboardMSG(enumKeyCodes key, bool down, bool repeat, double time) {
        if (key == KEY_T && down && !repeat && menuKeyAllowed()) {
            kt::ui::open();
            return true;
        }
        return CCKeyboardDispatcher::dispatchKeyboardMSG(key, down, repeat, time);
    }
};
#endif

// The floating menu button is created once, on the first main menu, and then lives in every scene.
class $modify(KtMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        kt::ui::spawnButton();
        return true;
    }
};
