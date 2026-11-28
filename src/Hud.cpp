// Small info text (bottom right), the big "3f" flash in the middle and the red noclip death flash.
// Performance: the labels are kept as pointers and the text is only set again when it really changed
// (setting a bitmap font label rebuilds all its letters, which is expensive when done every frame).
#include "Common.hpp"
#include <cstdio>

using namespace geode::prelude;

namespace kt::hud {

namespace {
    CCLabelBMFont* g_info = nullptr;
    CCLabelBMFont* g_flash = nullptr;
    CCLayerColor* g_red = nullptr;      // full-screen red, normally invisible
    std::string g_infoText;
    PlayLayer* g_owner = nullptr;
}

void attach(PlayLayer* pl) {
    auto win = CCDirector::get()->getWinSize();
    g_owner = pl;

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
    g_red = nullptr;
    g_owner = nullptr;
    g_infoText.clear();
}

void update(PlayLayer* pl) {
    if (!g_info || pl != g_owner) return;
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
