// The menu button: big, draggable, and present in every scene (it lives in Geode's OverlayManager).
// Tap = open the menu. Hold it a moment (kHoldToDrag), then drag = move it; the position is remembered.
// While it just sits there it is see-through (kIdleOpacity); touched it gets clearer, picked up for dragging it is
// fully visible and a bit bigger, and after you let go it fades back after a short pause. A quick swipe over it
// (moved before the hold time) does nothing - before, every touch that moved a little dragged it away.
#include "Common.hpp"
#include <Geode/ui/OverlayManager.hpp>
#include <algorithm>
#include <cmath>

using namespace geode::prelude;

namespace kt::ui {

CCSprite* modSprite(char const* name) {
    std::string path(Mod::get()->expandSpriteName(name));
    return CCSprite::create(path.c_str());
}

namespace {
    constexpr char const* kId = "kbjgd.gd-toolkit/float-button";
    constexpr GLubyte kIdleOpacity = 110;     // see-through while it just sits there
    constexpr GLubyte kTouchOpacity = 190;    // touched
    constexpr float kHoldToDrag = 0.18f;      // hold this long (seconds) before it can be dragged
    constexpr float kFadeBackDelay = 0.6f;    // after you let go: wait this long, then fade back

    class FloatButton : public CCNode, public CCTouchDelegate {
    public:
        static FloatButton* create() {
            auto r = new FloatButton();
            if (r && r->setup()) { r->autorelease(); return r; }
            CC_SAFE_DELETE(r);
            return nullptr;
        }

        void applyScale() { m_icon->setScale(Cfg::get().btnScale); }
        void applyPos() {
            auto win = CCDirector::get()->getWinSize();
            this->setPosition({win.width * Cfg::get().btnX, win.height * Cfg::get().btnY});
        }

        void onEnter() override {
            CCNode::onEnter();
            CCTouchDispatcher::get()->addTargetedDelegate(this, -400, true);
        }
        void onExit() override {
            CCTouchDispatcher::get()->removeDelegate(this);
            CCNode::onExit();
        }

        bool ccTouchBegan(CCTouch* t, CCEvent*) override {
            if (!this->isVisible()) return false;
            auto p = this->convertTouchToNodeSpace(t);
            float radius = m_icon->getContentSize().width * m_icon->getScale() / 2.f;
            if (std::sqrt(p.x * p.x + p.y * p.y) > radius) return false;
            m_down = true;
            m_drag = false;
            m_grab = false;
            m_moved = false;
            m_start = t->getLocation();
            fadeTo(kTouchOpacity, 0.08f);
            this->unschedule(schedule_selector(FloatButton::onHold));
            this->scheduleOnce(schedule_selector(FloatButton::onHold), kHoldToDrag);
            return true;
        }

        // held long enough without moving: picked up - fully visible and a bit bigger, now it can be dragged
        void onHold(float) {
            if (!m_down || m_moved) return;
            m_grab = true;
            fadeTo(255, 0.08f);
            m_icon->setScale(Cfg::get().btnScale * 1.12f);
        }

        void ccTouchMoved(CCTouch* t, CCEvent*) override {
            if (!m_down) return;
            auto loc = t->getLocation();
            float dx = loc.x - m_start.x, dy = loc.y - m_start.y;
            if (!m_grab) {
                // moved before it was picked up: a swipe over the button, not a drag (and no tap either)
                if (std::sqrt(dx * dx + dy * dy) > 12.f) m_moved = true;
                return;
            }
            m_drag = true;
            auto win = CCDirector::get()->getWinSize();
            auto np = this->getParent()->convertToNodeSpace(loc);
            np.x = std::clamp(np.x, 10.f, win.width - 10.f);
            np.y = std::clamp(np.y, 10.f, win.height - 10.f);
            this->setPosition(np);
        }

        void ccTouchEnded(CCTouch*, CCEvent*) override {
            if (!m_down) return;
            bool drag = m_drag, moved = m_moved;
            letGo();
            if (drag) {
                auto win = CCDirector::get()->getWinSize();
                auto& c = Cfg::get();
                c.btnX = this->getPositionX() / win.width;
                c.btnY = this->getPositionY() / win.height;
                c.save();
            } else if (!moved && !isOpen()) {
                open();
            }
        }

        void ccTouchCancelled(CCTouch*, CCEvent*) override {
            if (m_down) letGo();
        }

        // let go: normal size again, see-through again after a short pause
        void letGo() {
            m_down = m_grab = m_drag = m_moved = false;
            this->unschedule(schedule_selector(FloatButton::onHold));
            m_icon->setScale(Cfg::get().btnScale);
            m_icon->stopAllActions();
            m_icon->runAction(CCSequence::create(CCDelayTime::create(kFadeBackDelay),
                                                 CCFadeTo::create(0.3f, kIdleOpacity), nullptr));
        }

        void fadeTo(GLubyte opacity, float time) {
            m_icon->stopAllActions();
            m_icon->runAction(CCFadeTo::create(time, opacity));
        }

        // Hidden while you play a level (normal or practice) and while the menu is open. Shown when you pause,
        // on the level-complete screen - and while the window counter or Pathfinder v2 runs (you are not playing
        // then), so Stop can always be reached.
        void tick(float) {
            bool hide = isOpen();
            if (auto pl = PlayLayer::get()) {
                bool finished = pl->m_hasCompletedLevel || pl->m_levelEndAnimationStarted;
                bool playing = !pl->m_isPaused && !finished && !counter::isCounting() && !bot::searching();
                hide = hide || playing;
            }
            if (hide && m_down) letGo();
            this->setVisible(!hide);
        }

    private:
        CCSprite* m_icon = nullptr;
        bool m_down = false, m_drag = false;
        bool m_grab = false;      // held long enough: it can be dragged
        bool m_moved = false;     // moved before it was picked up (a swipe, not a tap)
        CCPoint m_start;

        bool setup() {
            if (!CCNode::init()) return false;
            m_icon = modSprite("kt_menu.png");
            m_icon->setOpacity(kIdleOpacity);
            this->addChild(m_icon);
            applyScale();
            applyPos();
            this->setID(kId);
            this->schedule(schedule_selector(FloatButton::tick), 0.1f);
            return true;
        }
    };

    FloatButton* find() {
        return static_cast<FloatButton*>(OverlayManager::get()->getChildByID(kId));
    }
}

void spawnButton() {
    if (find()) return;
    if (auto b = FloatButton::create()) OverlayManager::get()->addChild(b, 1000);
}

void refreshButton() {
    if (auto b = find()) b->applyScale();
}

} // namespace kt::ui
