// Make Layout (level editor): turns the level that is open in the editor into a layout, like the mod
// "LayoutModeForEditor" by RayDeeUx (which only runs on GD 2.2081, not on 2.2091). Written here from scratch, with
// the same default choices as that mod:
//  - shader triggers and shake triggers are deleted (camera triggers stay)
//  - decoration is deleted "selectively": decoration objects without groups, or whose groups are only used by
//    Alpha or Pulse triggers (decoration that other triggers move / toggle stays)
//  - every object that is left gets No Glow, Don't Fade, Don't Enter, No Particles and No Audio Scale
//  - all color channels are reset: normal channels white, background / ground / middleground the default blue,
//    line / 3D line / object white. Color and pulse triggers are deleted too, so the colors stay like that.
// The button is in the editor's pause menu. It changes the level for good (no undo) - it asks first; save a copy
// of the level before.
#include "Common.hpp"
#include <Geode/modify/EditorPauseLayer.hpp>
#include <algorithm>
#include <set>

using namespace geode::prelude;

namespace kt::editorlayout {

namespace {
    constexpr int kShake = 1520, kPulse = 1006, kAlpha = 1007;
    bool isShaderTrigger(int id) { return id >= 2904 && id <= 2924; }
    bool isColorTrigger(int id) {
        return id == 899 || id == 29 || id == 30 || id == 105 || id == 744 || id == 900 || id == 915;
    }

    void setColor(ColorAction* a, ccColor3B c) {
        if (!a) return;
        a->m_color = c;
        a->m_fromColor = c;
        a->m_toColor = c;
        a->m_blending = false;
        a->m_playerColor = 0;
        a->m_copyID = 0;
        a->m_fromOpacity = 1.f;
        a->m_toOpacity = 1.f;
        a->m_currentOpacity = 1.f;
    }

    void resetColors(LevelEditorLayer* ed) {
        auto ls = ed->m_levelSettings;
        if (!ls || !ls->m_effectManager) return;
        auto em = ls->m_effectManager;
        for (auto a : em->m_colorActionVector)
            if (a && a->m_colorID > 0 && a->m_colorID < 1000) setColor(a, {255, 255, 255});
        setColor(em->getColorAction(1000), {40, 125, 255});    // background
        setColor(em->getColorAction(1001), {0, 102, 255});     // ground
        setColor(em->getColorAction(1009), {0, 102, 255});     // ground 2
        setColor(em->getColorAction(1013), {40, 125, 255});    // middleground
        setColor(em->getColorAction(1014), {40, 125, 255});    // middleground 2
        setColor(em->getColorAction(1002), {255, 255, 255});   // line
        setColor(em->getColorAction(1003), {255, 255, 255});   // 3D line
        setColor(em->getColorAction(1004), {255, 255, 255});   // object
        ed->updateLevelColors();
    }
}

int apply(LevelEditorLayer* ed) {
    if (!ed || !ed->m_objects) return 0;
    if (ed->m_editorUI) ed->m_editorUI->deselectAll();     // nothing selected may be deleted under the editor
    std::vector<GameObject*> all;
    for (auto o : CCArrayExt<GameObject*>(ed->m_objects)) if (o) all.push_back(o);

    // groups that triggers other than Alpha / Pulse work on: decoration in them is kept
    std::set<int> used;
    for (auto o : all) {
        if (!o->m_isTrigger) continue;
        int id = o->m_objectID;
        if (id == kAlpha || id == kPulse) continue;
        if (auto e = typeinfo_cast<EffectGameObject*>(o)) {
            if (e->m_targetGroupID > 0) used.insert(e->m_targetGroupID);
        }
    }

    std::vector<GameObject*> remove;
    for (auto o : all) {
        int id = o->m_objectID;
        if (o->m_isTrigger) {
            if (isShaderTrigger(id) || id == kShake || isColorTrigger(id) || id == kPulse) remove.push_back(o);
            continue;
        }
        if (o->m_objectType == GameObjectType::Decoration) {
            bool keep = false;
            if (o->m_groups) {
                int n = std::min<int>(o->m_groupCount, 10);
                for (int i = 0; i < n; ++i) if (used.count((*o->m_groups)[i])) keep = true;
            }
            if (!keep) {
                remove.push_back(o);
                continue;
            }
        }
        o->m_hasNoGlow = true;
        o->m_isDontFade = true;
        o->m_isDontEnter = true;
        o->m_hasNoParticles = true;
        o->m_hasNoAudioScale = true;
    }
    for (auto o : remove) ed->removeObject(o, true);
    resetColors(ed);
    log::info("[layout] editor level turned into a layout: {} objects removed", remove.size());
    return static_cast<int>(remove.size());
}

} // namespace kt::editorlayout

// the button in the editor's pause menu
class $modify(KtEditorPause, EditorPauseLayer) {
    void customSetup() {
        EditorPauseLayer::customSetup();
        auto win = CCDirector::get()->getWinSize();
        auto spr = ButtonSprite::create("Make Layout", "goldFont.fnt", "GJ_button_04.png", 0.8f);
        spr->setScale(0.7f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(KtEditorPause::onKtMakeLayout));
        auto menu = CCMenu::create();
        menu->setID("kt-layout-menu");
        menu->addChild(btn);
        menu->setPosition({win.width / 2.f, 24.f});
        this->addChild(menu, 20);
    }

    void onKtMakeLayout(CCObject*) {
        LevelEditorLayer* ed = m_editorLayer;
        createQuickPopup("Make Layout",
                         "Turn this level into a <cg>layout</c>?\n"
                         "Deletes decoration, shader / shake / color / pulse triggers, resets all colors and turns "
                         "off glow, fades and particles.\n<cr>This can not be undone - save a copy first.</c>",
                         "Cancel", "Make Layout", [ed](FLAlertLayer*, bool yes) {
                             if (!yes || !ed || LevelEditorLayer::get() != ed) return;
                             int n = kt::editorlayout::apply(ed);
                             Notification::create(fmt::format("Layout done: {} objects removed", n),
                                                  NotificationIcon::Success, 2.5f)
                                 ->show();
                         });
    }
};
