// Small info text (bottom right), YOUR clicks per second (top right), the big "3f" flash in the middle and the
// red noclip death flash.
// Performance: the labels are kept as pointers and the text is only set again when it really changed
// (setting a bitmap font label rebuilds all its letters, which is expensive when done every frame).
#include "Common.hpp"
#include <chrono>
#include <cstdio>
#include <deque>

using namespace geode::prelude;

namespace kt::hud {

namespace {
    using Clock = std::chrono::steady_clock;

    CCLabelBMFont* g_info = nullptr;
    CCLabelBMFont* g_flash = nullptr;
    CCLabelBMFont* g_cps = nullptr;     // "12 CPS" top right
    CCLayerColor* g_red = nullptr;      // full-screen red, normally invisible
    std::string g_infoText;
    PlayLayer* g_owner = nullptr;

    // CPS: the times of your presses in the last second (real time - a speedhack does not change it)
    std::deque<Clock::time_point> g_clicks;
    bool g_held[2] = {false, false};    // player 1 / player 2 button is down (a held key is one click, not many)
    int g_cpsShown = -1;
    bool g_cpsGreen = false;

    constexpr ccColor3B kCpsIdle{255, 255, 255};
    constexpr ccColor3B kCpsHeld{77, 214, 164};    // green while you hold the button

    void dropOld(Clock::time_point now) {
        while (!g_clicks.empty() && now - g_clicks.front() >= std::chrono::seconds(1)) g_clicks.pop_front();
    }

    void updateCps() {
        if (!g_cps) return;
        bool on = Cfg::get().showCps;
        if (g_cps->isVisible() != on) g_cps->setVisible(on);
        if (!on) return;
        dropOld(Clock::now());
        int n = static_cast<int>(g_clicks.size());
        if (n != g_cpsShown) {
            g_cpsShown = n;
            g_cps->setString(fmt::format("{} CPS", n).c_str());
        }
        bool green = g_held[0] || g_held[1];
        if (green != g_cpsGreen) {
            g_cpsGreen = green;
            g_cps->setColor(green ? kCpsHeld : kCpsIdle);
        }
    }
}

void onUserButton(bool down, bool p1) {
    int i = p1 ? 0 : 1;
    if (!down) {
        g_held[i] = false;
    } else if (!g_held[i]) {
        g_held[i] = true;
        auto now = Clock::now();
        dropOld(now);
        g_clicks.push_back(now);
        if (g_clicks.size() > 200) g_clicks.pop_front();   // never grows without end
    }
    updateCps();          // right away, not only on the next frame
}

void attach(PlayLayer* pl) {
    auto win = CCDirector::get()->getWinSize();
    g_owner = pl;

    // top right, left of GD's pause button
    g_cps = CCLabelBMFont::create("0 CPS", "bigFont.fnt");
    g_cps->setScale(0.42f);
    g_cps->setAnchorPoint({1.f, 1.f});
    g_cps->setAlignment(kCCTextAlignmentRight);
    g_cps->setOpacity(220);
    g_cps->setPosition({win.width - 46.f, win.height - 6.f});
    pl->m_uiLayer->addChild(g_cps, 100);
    g_clicks.clear();
    g_held[0] = g_held[1] = false;
    g_cpsShown = 0;
    g_cpsGreen = false;
    g_cps->setVisible(Cfg::get().showCps);

    g_red = CCLayerColor::create({255, 0, 0, 0}, win.width, win.height);
    g_red->setPosition({0.f, 0.f});
    pl->m_uiLayer->addChild(g_red, 80);

    g_info = CCLabelBMFont::create("", "bigFont.fnt");
    g_info->setScale(0.32f);
    g_info->setAnchorPoint({1.f, 0.f});          // bottom right, so it never covers the counter stats
    g_info->setAlignment(kCCTextAlignmentRight);
    g_info->setOpacity(190);
    g_info->setPosition({win.width - 8.f, 8.f});
    pl->m_uiLayer->addChild(g_info, 100);
    g_infoText.clear();

    g_flash = CCLabelBMFont::create("", "bigFont.fnt");
    g_flash->setScale(0.9f);
    g_flash->setOpacity(0);
    g_flash->setColor({77, 214, 164});
    g_flash->setPosition({win.width / 2.f, win.height * 0.78f});
    pl->m_uiLayer->addChild(g_flash, 100);
}

void detach() {
    g_info = nullptr;
    g_flash = nullptr;
    g_cps = nullptr;
    g_red = nullptr;
    g_owner = nullptr;
    g_infoText.clear();
    g_clicks.clear();
    g_held[0] = g_held[1] = false;
}

void update(PlayLayer* pl) {
    if (!g_info || pl != g_owner) return;
    updateCps();          // also counts down to 0 when you stop clicking
    auto& c = Cfg::get();
    std::string text;
    char buf[96];
    if (c.showTps) {
        std::snprintf(buf, sizeof buf, "TPS %.0f\n", speed::measuredTps());
        text += buf;
    }
    if (c.noclip) {
        std::snprintf(buf, sizeof buf, "Noclip %.1f%%  Deaths %d\n", noclip::accuracy(), noclip::deaths());
        text += buf;
    }
    if (counter::isRecording()) text += counter::statusText() + "\n";   // counting has its own big text
    if (bot::searching()) text += bot::statusText() + "\n";            // Pathfinder v2: how far it got
    if (safe::tainted()) text += "Safe mode: this attempt is not saved\n";
    if (text == g_infoText) return;
    g_infoText = text;
    g_info->setString(text.c_str());
}

void flash(std::string const& text) {
    if (!g_flash || !g_owner || PlayLayer::get() != g_owner) return;
    g_flash->stopAllActions();
    g_flash->setString(text.c_str());
    g_flash->setOpacity(255);
    g_flash->runAction(CCSequence::create(CCDelayTime::create(0.15f), CCFadeOut::create(0.45f), nullptr));
}

// noclip death: the screen turns slightly red for a moment
void noclipFlash() {
    if (!g_red || !g_owner || PlayLayer::get() != g_owner) return;
    g_red->stopAllActions();
    g_red->setOpacity(90);
    g_red->runAction(CCFadeTo::create(0.35f, 0));
}

} // namespace kt::hud
