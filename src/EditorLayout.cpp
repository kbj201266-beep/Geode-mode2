// Make Layout (level editor): turns the level that is open in the editor into a layout, like the mod
// "LayoutModeForEditor" by RayDeeUx (which only runs on GD 2.2081, not on 2.2091). Written here from scratch:
//  - EVERY object without a hitbox is deleted (decoration, "no touch" objects, text, particles...) - except the
//    blue and orange teleport portals. What stays: objects with a hitbox, the teleport portals, and the level's
//    invisible logic (triggers, collision blocks, start positions) - see objinfo in Common.hpp
//  - special blocks like the D block (and the other letter blocks) stay - they change the player
//  - shader and shake triggers, EVERY color-changing trigger (color, old color triggers, pulse, gradient, area /
//    enter tint, background / ground / middleground change) and the see-through triggers (alpha, area / enter
//    fade) are deleted (camera triggers stay)
//  - every object with a hitbox becomes solid white and visible (also see-through, hidden and invisible blocks)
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
    constexpr int kShake = 1520;
    bool isShaderTrigger(int id) { return id >= 2904 && id <= 2924; }
    // every trigger that changes a color: color (899 and the old ones), pulse, gradient, area / enter tint,
    // background / ground / middleground change
    bool isColorTrigger(int id) {
        switch (id) {
            case 899:                                           // color trigger
            case 29: case 30: case 104: case 105: case 221:     // old color triggers (BG, G, line, obj, col 1)
            case 717: case 718: case 743: case 744:             // old color triggers (col 2-4, 3DL)
            case 900: case 915:                                 // old G2 / line color triggers
            case 1006:                                          // pulse
            case 2903:                                          // gradient
            case 3010: case 3015: case 3021:                    // area tint, edit area tint, enter tint
            case 3029: case 3030: case 3031:                    // background / ground / middleground change
                return true;
            default: return false;
        }
    }
    // triggers that make objects see-through: alpha, area fade, edit area fade, enter fade
    bool isFadeTrigger(int id) { return id == 1007 || id == 3009 || id == 3014 || id == 3020; }

    // see-through blocks become solid white: the white channel (always fully opaque), no HSV, full opacity
    void makeWhite(GJSpriteColor* c) {
        if (!c) return;
        c->m_colorID = 1011;
        c->m_opacity = 1.f;
        c->m_usesHSV = false;
        c->m_hsv = ccHSVValue{0.f, 1.f, 1.f, false, false};
        c->m_usesCustomBlend = false;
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

    std::vector<GameObject*> remove;
    for (auto o : all) {
        int id = o->m_objectID;
        if (o->m_isTrigger) {
            if (isShaderTrigger(id) || id == kShake || isColorTrigger(id) || isFadeTrigger(id)) remove.push_back(o);
            continue;
        }
        // no hitbox = gone, whatever its groups (special blocks like the D block, the blue / orange teleport
        // portals and the level's invisible logic stay)
        if (!objinfo::keepInLayout(o)) {
            remove.push_back(o);
            continue;
        }
        // every object with a hitbox: solid white and always visible (see-through / hidden / invisible blocks
        // too). Teleport portals and special blocks keep their own look.
        if (objinfo::hasHitbox(o) && !objinfo::isTeleportPortal(o)) {
            o->m_isHide = false;
            o->m_isInvisibleBlock = false;
            makeWhite(o->m_baseColor);
            makeWhite(o->m_detailColor);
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
                         "Deletes <cy>every object without a hitbox</c> (D blocks and the blue / orange teleport "
                         "portals stay) and every color / fade / shader / shake trigger, makes all blocks solid "
                         "white and turns off glow, fades and particles.\n"
                         "<cr>This can not be undone - save a copy first.</c>",
                         "Cancel", "Make Layout", [ed](FLAlertLayer*, bool yes) {
                             if (!yes || !ed || LevelEditorLayer::get() != ed) return;
                             int n = kt::editorlayout::apply(ed);
                             Notification::create(fmt::format("Layout done: {} objects removed", n),
                                                  NotificationIcon::Success, 2.5f)
                                 ->show();
                         });
    }
};
