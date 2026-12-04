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
#include <cmath>
#include <set>
#include <vector>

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

// The button in the editor's pause menu. It never sits on another button: before, it was simply put at the
// bottom middle, where GD's own buttons and other mods' buttons already are. Now it looks at where everything of
// the pause menu is (buttons, switches, texts, small pictures) and takes the first free spot - from the bottom
// row up, from the middle outwards. Other mods add their buttons right after, so it looks again one frame later.
class $modify(KtEditorPause, EditorPauseLayer) {
    void customSetup() {
        EditorPauseLayer::customSetup();
        auto spr = ButtonSprite::create("Make Layout", "goldFont.fnt", "GJ_button_04.png", 0.8f);
        spr->setScale(0.6f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(KtEditorPause::onKtMakeLayout));
        btn->setID("kt-layout-button");
        auto menu = CCMenu::create();
        menu->setID("kt-layout-menu");
        menu->addChild(btn);
        btn->setPosition({0.f, 0.f});
        this->addChild(menu, 20);
        ktPlaceLayoutButton(0.f);
        this->scheduleOnce(schedule_selector(KtEditorPause::ktPlaceLayoutButton), 0.f);
    }

    // a node's box in this layer's space (whatever it is inside of, scaled or moved)
    CCRect ktBoxOf(CCNode* n) {
        auto sz = n->getContentSize();
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (auto const& p : {CCPoint(0.f, 0.f), CCPoint(sz.width, 0.f), CCPoint(0.f, sz.height),
                              CCPoint(sz.width, sz.height)}) {
            auto q = this->convertToNodeSpace(n->convertToWorldSpace(p));
            x0 = std::min(x0, q.x);
            y0 = std::min(y0, q.y);
            x1 = std::max(x1, q.x);
            y1 = std::max(y1, q.y);
        }
        return CCRect(x0, y0, x1 - x0, y1 - y0);
    }

    // everything visible that must stay free: buttons / switches (menu items), texts and small pictures.
    // Menus, layers and sliders are only looked into (a layer's size is the whole screen); big pictures too.
    void ktCollect(CCNode* n, CCNode* skip, std::vector<CCRect>& out, float screenArea) {
        auto kids = n->getChildren();
        if (!kids) return;
        for (auto c : CCArrayExt<CCNode*>(kids)) {
            if (!c || c == skip || !c->isVisible()) continue;
            if (typeinfo_cast<CCScale9Sprite*>(c)) continue;      // panel backgrounds
            bool item = typeinfo_cast<CCMenuItem*>(c) != nullptr;
            bool text = typeinfo_cast<CCLabelBMFont*>(c) != nullptr || typeinfo_cast<CCLabelTTF*>(c) != nullptr;
            bool sprite = !item && !text && typeinfo_cast<CCSprite*>(c) != nullptr;
            if (item || text || sprite) {
                auto r = ktBoxOf(c);
                bool big = r.size.width * r.size.height > screenArea * 0.25f;
                if (!(sprite && big) && r.size.width > 0.5f && r.size.height > 0.5f) out.push_back(r);
                if (item || text) continue;           // their parts are inside their box
            }
            ktCollect(c, skip, out, screenArea);
        }
    }

    void ktPlaceLayoutButton(float) {
        auto menu = this->getChildByID("kt-layout-menu");
        if (!menu) return;
        auto btn = menu->getChildByID("kt-layout-button");
        if (!btn) return;
        auto win = CCDirector::get()->getWinSize();
        std::vector<CCRect> taken;
        ktCollect(this, menu, taken, win.width * win.height);
        float bw = btn->getContentSize().width * btn->getScale() + 6.f;      // a little room around it
        float bh = btn->getContentSize().height * btn->getScale() + 6.f;
        auto freeAt = [&](float x, float y) {
            CCRect r(x - bw / 2.f, y - bh / 2.f, bw, bh);
            if (r.getMinX() < 2.f || r.getMinY() < 2.f || r.getMaxX() > win.width - 2.f || r.getMaxY() > win.height - 2.f)
                return false;
            for (auto const& t : taken) {
                if (r.intersectsRect(t)) return false;
            }
            return true;
        };
        CCPoint best(win.width / 2.f, bh / 2.f + 4.f);       // nothing free anywhere: bottom middle as before
        bool found = false;
        for (float y = bh / 2.f + 2.f; y < win.height - bh / 2.f && !found; y += 6.f) {
            for (int k = 0;; ++k) {
                float dx = static_cast<float>((k + 1) / 2) * 8.f * ((k % 2) ? 1.f : -1.f);
                if (std::fabs(dx) > win.width / 2.f) break;
                if (freeAt(win.width / 2.f + dx, y)) {
                    best = CCPoint(win.width / 2.f + dx, y);
                    found = true;
                    break;
                }
            }
        }
        menu->setPosition(best);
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
