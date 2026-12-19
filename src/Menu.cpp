// The toolkit menu: dark rounded panel, tab list on the left, settings on the right.
// Built on FLAlertLayer directly (no Popup template) so it does not depend on the Popup API of a given Geode version.
// One extra window opens from the Window counter tab: Bands (the band list: color, range, name, sound, on/off,
// order). The counter settings (decimals, the TPS frames are counted at, multi-press labels) are further down in
// the Window counter tab itself.
//
// Layout (v1.10.7) - made so that nothing can overlap, on any screen size:
//   left:  the sidebar - the mod name and the installed version on top, under it one wide button per tab
//          (icon + name), the open tab highlighted
//   right: the tab's title and the close button on top, under it the tab's rows. Every row has its text on the
//          left (made smaller when it is long, never wider than its own space) and its control in a fixed column
//          on the right; buttons in one row share the width equally with a gap between them. Every tab scrolls
//          (mouse wheel, dragging, or the arrows on the right) when it is taller than the window, so rows never
//          have to be squeezed together.
#include "Common.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>

using namespace geode::prelude;

namespace kt::ui {

namespace {
    constexpr ccColor3B kPanel{22, 26, 36};
    constexpr ccColor3B kSide{16, 19, 27};
    constexpr ccColor3B kAccent{77, 214, 164};
    constexpr ccColor3B kMuted{120, 128, 145};
    constexpr ccColor3B kText{225, 230, 240};
    constexpr ccColor3B kTabIdle{30, 35, 48};
    constexpr ccColor3B kTabOn{34, 92, 75};
    constexpr ccColor3B kCard{34, 39, 52};

    enum Tab { Cheats, Hitbox, Path, Display, Replay, Counter, TabCount };
    constexpr char const* kTabIcons[TabCount] = {"kt_tab_hacks.png", "kt_tab_hitbox.png", "kt_tab_path.png",
                                                  "kt_tab_display.png", "kt_tab_speed.png", "kt_tab_counter.png"};
    // the title shown on top of the open tab, and the short name on its button in the sidebar
    constexpr char const* kTabNames[TabCount] = {"Cheats", "Hitbox", "Pathfinder", "Display", "Replay", "Window counter"};
    constexpr char const* kTabShort[TabCount] = {"Cheats", "Hitbox", "Path", "Display", "Replay", "Counter"};

    // band colors to tap through (the CBF colors first, then a counter-like set)
    constexpr int kPalette[] = {0xF34D86, 0xF34F53, 0xEFAF5F, 0xF4F789, 0x96F198, 0x93F4F3, 0x79B6F3, 0x7872F3,
                                0xB072F3, 0xFF4D4D, 0xFFB060, 0xFFFF80, 0xFFFFFF, 0x80FF8C, 0x8CC8FF, 0x7070FF,
                                0xC08CFF, 0xFF80FF, 0xC8FFDC, 0xA0A0A0};
    constexpr int kPaletteSize = sizeof(kPalette) / sizeof(kPalette[0]);
    constexpr char const* kLabelChars =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 !?+-*/<>=()[]#%&.,:_~";

    bool g_open = false;

    void note(std::string const& msg) {
        Notification::create(msg.c_str(), NotificationIcon::Info, 1.8f)->show();
    }

    ccColor3B rgb(int v) {
        return {static_cast<GLubyte>((v >> 16) & 0xFF), static_cast<GLubyte>((v >> 8) & 0xFF),
                static_cast<GLubyte>(v & 0xFF)};
    }
    std::string numText(float v) {
        char b[32];
        std::snprintf(b, sizeof b, "%g", v);
        return b;
    }

    // a label is never wider than maxW: it is shrunk below `scale` when its text is long
    void fitLabel(CCLabelBMFont* l, float scale, float maxW) {
        if (!l) return;
        float w = l->getContentSize().width;
        l->setScale(w > 0.f && w * scale > maxW ? std::max(0.05f, maxW / w) : scale);
    }
    // The caption of a button never sticks out of it, and the button itself is never wider than `width` (GD's
    // buttons can come out wider than asked - side by side they then overlapped).
    void fitButton(ButtonSprite* spr, float width) {
        if (!spr) return;
        if (auto l = spr->m_label) {
            float w = l->getContentSize().width * l->getScale();
            float room = std::max(10.f, width - 12.f);
            if (w > room && w > 0.f) l->setScale(l->getScale() * room / w);
        }
        float bw = spr->getContentSize().width * spr->getScale();
        if (bw > width && bw > 0.f) spr->setScale(spr->getScale() * width / bw);
    }

    struct BoolRef { bool* v; bool restart; };
    struct SliderRef {
        float* f; int* i; float lo, hi;
        CCLabelBMFont* label;      // value text (plain sliders)
        TextInput* input;          // typed value (editable sliders)
        Slider* slider;
        char const* fmt;
        bool noMax = false;        // a typed value may go past the slider's end (TPS: no upper limit)
    };

    // ---------------------------------------------------------------- small popup base
    // dark panel, gold title, close button top left; saves the settings when it closes
    class KtPopup : public FLAlertLayer {
    protected:
        CCPoint m_c;
        float m_w = 0.f, m_h = 0.f;

        bool initPopup(float w, float h, char const* titleText) {
            if (!FLAlertLayer::init(150)) return false;
            this->setTouchEnabled(true);
            this->setKeypadEnabled(true);
            m_noElasticity = true;

            m_mainLayer = CCLayer::create();
            this->addChild(m_mainLayer);
            m_buttonMenu = CCMenu::create();
            m_buttonMenu->setPosition({0.f, 0.f});
            m_mainLayer->addChild(m_buttonMenu, 10);

            auto win = CCDirector::get()->getWinSize();
            m_w = std::min(w, win.width - 10.f);
            m_h = std::min(h, win.height - 6.f);
            m_c = ccp(win.width / 2, win.height / 2);

            auto panel = CCScale9Sprite::create("square02b_001.png");
            panel->setContentSize({m_w, m_h});
            panel->setColor(kPanel);
            panel->setOpacity(250);
            panel->setPosition(m_c);
            m_mainLayer->addChild(panel);

            auto title = CCLabelBMFont::create(titleText, "goldFont.fnt");
            title->setScale(0.6f);
            title->setPosition(m_c + ccp(0.f, m_h / 2 - 16.f));
            m_mainLayer->addChild(title, 2);

            auto x = CCSprite::createWithSpriteFrameName("GJ_closeBtn_001.png");
            x->setScale(0.55f);
            auto close = CCMenuItemSpriteExtra::create(x, this, menu_selector(KtPopup::onClosePopup));
            close->setPosition(m_c + ccp(-m_w / 2 + 16.f, m_h / 2 - 16.f));
            m_buttonMenu->addChild(close);
            return true;
        }

        CCLabelBMFont* text(std::string const& s, CCPoint pos, float scale, ccColor3B col, CCNode* parent,
                            float anchorX = 0.f) {
            auto l = CCLabelBMFont::create(s.c_str(), "bigFont.fnt");
            l->setScale(scale);
            l->setColor(col);
            l->setAnchorPoint({anchorX, 0.5f});
            l->setPosition(pos);
            parent->addChild(l, 3);
            return l;
        }

        CCMenuItemSpriteExtra* button(CCMenu* menu, char const* caption, CCPoint pos, SEL_MenuHandler cb,
                                      char const* tex, int width, int tag = 0) {
            auto spr = ButtonSprite::create(caption, width, true, "bigFont.fnt", tex, 22.f, 0.5f);
            fitButton(spr, static_cast<float>(width));
            auto b = CCMenuItemSpriteExtra::create(spr, this, cb);
            b->setPosition(pos);
            b->setTag(tag);
            menu->addChild(b);
            return b;
        }

        TextInput* input(CCNode* parent, float width, CCPoint pos, std::string const& value, char const* filter,
                         int maxChars, std::function<void(std::string const&)> cb) {
            auto in = TextInput::create(width, "");
            in->setScale(0.62f);
            in->setPosition(pos);
            in->setFilter(filter);
            in->setMaxCharCount(maxChars);
            in->setString(value);
            in->setCallback(std::move(cb));
            parent->addChild(in, 4);
            return in;
        }

        void closePopup() {
            Cfg::get().save();
            this->setKeypadEnabled(false);
            this->removeFromParentAndCleanup(true);
        }
        void keyBackClicked() override { closePopup(); }
        void onClosePopup(CCObject*) { closePopup(); }
    };

    // ---------------------------------------------------------------- Bands
    // The band list, like a counter's band editor: every row is one band -
    //   color (tap = next color) | from - to (frames, decimals allowed) | name | sound 1-9 (tap = next, plays it)
    //   | on / off | move up / down | delete
    // A window belongs to the first switched-on band with  from <= window < to  ("2 - 2" = 2.00 up to 2.99).
    // Add Band, Sort by Window (by "from") and Reset (the 9 CBF bands) at the bottom; 7 rows per page.
    // On a narrow screen every column, box and button gets narrower together (m_s), so nothing overlaps.
    class BandsPopup : public KtPopup {
    public:
        static BandsPopup* create() {
            auto r = new BandsPopup();
            if (r && r->setup()) { r->autorelease(); return r; }
            CC_SAFE_DELETE(r);
            return nullptr;
        }

    private:
        static constexpr int kPerPage = 7;
        static constexpr int kMaxBands = 24;
        int m_page = 0;
        CCNode* m_rows = nullptr;
        CCMenu* m_rowMenu = nullptr;
        float m_s = 1.f;                   // horizontal scale of the columns (narrow screens)

        int sw(float w) const { return static_cast<int>(w * m_s); }

        bool setup() {
            if (!initPopup(520.f, 300.f, "Bands")) return false;
            m_s = std::min(1.f, (m_w - 20.f) / 500.f);

            float hy = m_c.y + m_h / 2 - 38.f;
            char const* heads[] = {"Color", "From", "To", "Name", "Sound", "On", "Move", "Del"};
            float hx[] = {-228.f, -183.f, -123.f, -40.f, 40.f, 85.f, 136.f, 185.f};
            for (int i = 0; i < 8; ++i) text(heads[i], {m_c.x + hx[i] * m_s, hy}, 0.26f * m_s, kMuted, m_mainLayer, 0.5f);

            auto hint = text("window in frames: from <= window < to - the first band that fits wins",
                             {m_c.x, m_c.y - m_h / 2 + 42.f}, 0.22f, kMuted, m_mainLayer, 0.5f);
            fitLabel(hint, 0.22f, m_w - 24.f);

            float fy = m_c.y - m_h / 2 + 20.f;
            button(m_buttonMenu, "Add Band", {m_c.x - 175.f * m_s, fy}, menu_selector(BandsPopup::onAdd),
                   "GJ_button_01.png", sw(84.f));
            button(m_buttonMenu, "Sort by Window", {m_c.x - 70.f * m_s, fy}, menu_selector(BandsPopup::onSort),
                   "GJ_button_04.png", sw(110.f));
            button(m_buttonMenu, "Reset", {m_c.x + 30.f * m_s, fy}, menu_selector(BandsPopup::onReset),
                   "GJ_button_06.png", sw(64.f));
            for (int d : {-1, 1}) {
                auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
                arrow->setScale(0.4f * m_s);
                arrow->setFlipX(d > 0);
                auto b = CCMenuItemSpriteExtra::create(arrow, this, menu_selector(BandsPopup::onPage));
                b->setTag(d);
                b->setPosition({m_c.x + (d < 0 ? 120.f : 205.f) * m_s, fy});
                m_buttonMenu->addChild(b);
            }

            buildRows();
            this->show();
            return true;
        }

        int pages() const {
            int n = static_cast<int>(Cfg::get().bands.size());
            return std::max(1, (n + kPerPage - 1) / kPerPage);
        }

        void buildRows() {
            if (m_rows) m_rows->removeFromParentAndCleanup(true);
            m_rows = CCNode::create();
            m_mainLayer->addChild(m_rows, 5);
            m_rowMenu = CCMenu::create();
            m_rowMenu->setPosition({0.f, 0.f});
            m_rows->addChild(m_rowMenu, 6);

            auto& bands = Cfg::get().bands;
            m_page = std::clamp(m_page, 0, pages() - 1);
            text(std::to_string(m_page + 1) + "/" + std::to_string(pages()),
                 {m_c.x + 162.f * m_s, m_c.y - m_h / 2 + 20.f}, 0.3f * m_s, kText, m_rows, 0.5f);

            // v2.0.4: three band lists - 1 (yours as it was), 2 CBF (NaN's CBF groups), 3 your own (starts empty)
            {
                auto& cfg = Cfg::get();
                float sy = m_c.y + m_h / 2 - 16.f;
                char const* names[] = {"Band 1", "2 CBF", "3 Mine"};
                for (int k = 0; k < Cfg::kBandSets; ++k) {
                    button(m_rowMenu, names[k], {m_c.x + (-178.f + k * 56.f) * m_s, sy},
                           menu_selector(BandsPopup::onSet),
                           cfg.bandSet == k ? "GJ_button_01.png" : "GJ_button_04.png", sw(52.f), k);
                }
                // Gradient off = every ring exactly its band's color (the same as this list)
                text("Gradient", {m_c.x + 150.f * m_s, sy}, 0.26f * m_s, kMuted, m_rows, 1.f);
                auto g = CCMenuItemToggler::createWithStandardSprites(this, menu_selector(BandsPopup::onGradient),
                                                                     0.45f * m_s);
                g->toggle(cfg.ringGradient);
                g->setPosition({m_c.x + 168.f * m_s, sy});
                m_rowMenu->addChild(g);
            }

            float top = m_c.y + m_h / 2 - 60.f;
            int first = m_page * kPerPage;
            for (int row = 0; row < kPerPage; ++row) {
                int i = first + row;
                if (i >= static_cast<int>(bands.size())) break;
                auto& b = bands[i];
                float y = top - row * 27.f;
                auto at = [&](float x) { return CCPoint(m_c.x + x * m_s, y); };

                // color: tap for the next color
                auto sq = CCSprite::create("square02b_001.png");
                sq->setScale(20.f * m_s / std::max(1.f, sq->getContentSize().width));
                sq->setColor(rgb(b.color));
                auto swb = CCMenuItemSpriteExtra::create(sq, this, menu_selector(BandsPopup::onColor));
                swb->setTag(i);
                swb->setPosition(at(-228.f));
                m_rowMenu->addChild(swb);

                input(m_rows, 64.f * m_s, at(-183.f), numText(b.lo), "0123456789.", 6, [i](std::string const& s) {
                    auto& v = Cfg::get().bands;
                    if (i >= static_cast<int>(v.size()) || s.empty()) return;
                    v[i].lo = std::max(0.f, std::strtof(s.c_str(), nullptr));
                    Cfg::get().save();
                });
                text("-", at(-153.f), 0.4f * m_s, kText, m_rows, 0.5f);
                input(m_rows, 64.f * m_s, at(-123.f), numText(b.hi), "0123456789.", 6, [i](std::string const& s) {
                    auto& v = Cfg::get().bands;
                    if (i >= static_cast<int>(v.size()) || s.empty()) return;
                    v[i].hi = std::max(0.f, std::strtof(s.c_str(), nullptr));
                    Cfg::get().save();
                });
                input(m_rows, 150.f * m_s, at(-40.f), b.name, kLabelChars, 12, [i](std::string const& s) {
                    auto& v = Cfg::get().bands;
                    if (i >= static_cast<int>(v.size())) return;
                    v[i].name = s;
                    Cfg::get().save();
                });

                // sound 1..9 (or none): tap for the next one, it plays right away
                std::string snd = b.sound > 0 ? "S" + std::to_string(b.sound) : std::string("--");
                button(m_rowMenu, snd.c_str(), at(40.f), menu_selector(BandsPopup::onSound), "GJ_button_04.png",
                       sw(36.f), i);

                auto t = CCMenuItemToggler::createWithStandardSprites(this, menu_selector(BandsPopup::onOn), 0.45f * m_s);
                t->toggle(b.on);
                t->setTag(i);
                t->setPosition(at(85.f));
                m_rowMenu->addChild(t);

                for (int d : {-1, 1}) {
                    auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
                    arrow->setScale(0.32f * m_s);
                    arrow->setRotation(d < 0 ? 90.f : -90.f);       // left arrow turned: up / down
                    auto mb = CCMenuItemSpriteExtra::create(
                        arrow, this, d < 0 ? menu_selector(BandsPopup::onUp) : menu_selector(BandsPopup::onDown));
                    mb->setTag(i);
                    mb->setPosition(at(d < 0 ? 122.f : 150.f));
                    m_rowMenu->addChild(mb);
                }

                auto del = CCSprite::createWithSpriteFrameName("GJ_closeBtn_001.png");
                del->setScale(0.4f * m_s);
                auto db = CCMenuItemSpriteExtra::create(del, this, menu_selector(BandsPopup::onDelete));
                db->setTag(i);
                db->setPosition(at(185.f));
                m_rowMenu->addChild(db);
            }
            if (bands.empty()) text("No bands - tap Add Band or Reset", {m_c.x, top}, 0.3f, kMuted, m_rows, 0.5f);
        }

        int tagOf(CCObject* s) const { return static_cast<CCNode*>(s)->getTag(); }
        bool valid(int i) const { return i >= 0 && i < static_cast<int>(Cfg::get().bands.size()); }
        void changed() {
            Cfg::get().save();
            buildRows();
        }

        void onColor(CCObject* s) {
            int i = tagOf(s);
            if (!valid(i)) return;
            int& col = Cfg::get().bands[i].color;
            int idx = -1;
            for (int k = 0; k < kPaletteSize; ++k) if (kPalette[k] == col) idx = k;
            col = kPalette[(idx + 1) % kPaletteSize];
            changed();
        }
        void onSound(CCObject* s) {
            int i = tagOf(s);
            if (!valid(i)) return;
            int& snd = Cfg::get().bands[i].sound;
            snd = (snd + 1) % 10;
            counter::previewSound(snd);
            changed();
        }
        void onOn(CCObject* s) {
            int i = tagOf(s);
            if (!valid(i)) return;
            // the toggler still shows the old state while its callback runs
            Cfg::get().bands[i].on = !static_cast<CCMenuItemToggler*>(s)->isToggled();
            Cfg::get().save();
        }
        void onUp(CCObject* s) {
            int i = tagOf(s);
            auto& v = Cfg::get().bands;
            if (!valid(i) || i == 0) return;
            std::swap(v[i], v[i - 1]);
            if (i - 1 < m_page * kPerPage) --m_page;
            changed();
        }
        void onDown(CCObject* s) {
            int i = tagOf(s);
            auto& v = Cfg::get().bands;
            if (!valid(i) || i + 1 >= static_cast<int>(v.size())) return;
            std::swap(v[i], v[i + 1]);
            if (i + 1 >= (m_page + 1) * kPerPage) ++m_page;
            changed();
        }
        void onDelete(CCObject* s) {
            int i = tagOf(s);
            auto& v = Cfg::get().bands;
            if (!valid(i)) return;
            v.erase(v.begin() + i);
            changed();
        }
        void onAdd(CCObject*) {
            auto& v = Cfg::get().bands;
            if (static_cast<int>(v.size()) >= kMaxBands) { note("At most 24 bands"); return; }
            Band b;
            float from = 0.f;
            for (auto& o : v) from = std::max(from, o.top() >= 1000.f ? o.lo + 1.f : o.top());
            b.lo = from;
            b.hi = from + 1.f;
            b.color = kPalette[v.size() % kPaletteSize];
            b.sound = 0;
            v.push_back(b);
            m_page = pages() - 1;
            changed();
        }
        void onSort(CCObject*) {
            Cfg::get().sortBands();
            changed();
        }
        void onSet(CCObject* s) {
            int k = tagOf(s);
            if (k == Cfg::get().bandSet) return;
            Cfg::get().selectBandSet(k);
            m_page = 0;
            changed();
        }
        void onGradient(CCObject* s) {
            // the toggler still shows the old state while its callback runs
            Cfg::get().ringGradient = !static_cast<CCMenuItemToggler*>(s)->isToggled();
            Cfg::get().save();
        }
        void onReset(CCObject*) {
            if (Cfg::get().bandSet == 2) {
                createQuickPopup("Reset bands", "Empty Band 3 (your own list)?", "No", "Yes",
                                 [this](FLAlertLayer*, bool yes) {
                                     if (!yes) return;
                                     Cfg::get().resetBands();
                                     m_page = 0;
                                     changed();
                                 });
                return;
            }
            createQuickPopup("Reset bands", "Back to the 9 CBF bands: 0-1, 1-2 ... 10+?", "No", "Yes",
                             [this](FLAlertLayer*, bool yes) {
                                 if (!yes) return;
                                 Cfg::get().resetBands();
                                 m_page = 0;
                                 changed();
                             });
        }
        void onPage(CCObject* s) {
            m_page = std::clamp(m_page + tagOf(s), 0, pages() - 1);
            buildRows();
        }
    };

    // ---------------------------------------------------------------- name prompt (New replay)
    class NamePrompt : public FLAlertLayer {
    public:
        static NamePrompt* create(std::function<void(std::string const&)> cb, std::string const& name = "") {
            auto r = new NamePrompt();
            r->m_cb = std::move(cb);
            r->m_default = name;
            if (r->setup()) { r->autorelease(); return r; }
            CC_SAFE_DELETE(r);
            return nullptr;
        }

    private:
        std::function<void(std::string const&)> m_cb;
        std::string m_default;             // the level's name, already filled in
        TextInput* m_input = nullptr;

        bool setup() {
            if (!FLAlertLayer::init(150)) return false;
            this->setTouchEnabled(true);
            this->setKeypadEnabled(true);
            m_noElasticity = true;

            m_mainLayer = CCLayer::create();
            this->addChild(m_mainLayer);
            m_buttonMenu = CCMenu::create();
            m_buttonMenu->setPosition({0.f, 0.f});
            m_mainLayer->addChild(m_buttonMenu, 10);

            auto win = CCDirector::get()->getWinSize();
            auto c = ccp(win.width / 2, win.height / 2);

            auto panel = CCScale9Sprite::create("square02b_001.png");
            panel->setContentSize({290.f, 150.f});
            panel->setColor(kPanel);
            panel->setOpacity(250);
            panel->setPosition(c);
            m_mainLayer->addChild(panel);

            auto title = CCLabelBMFont::create("New replay", "bigFont.fnt");
            title->setScale(0.5f);
            title->setColor(kAccent);
            title->setPosition(c + ccp(0.f, 50.f));
            m_mainLayer->addChild(title);

            m_input = TextInput::create(230.f, "Replay name");
            m_input->setPosition(c + ccp(0.f, 8.f));
            m_input->setMaxCharCount(32);
            m_input->setFilter("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-()");
            if (!m_default.empty()) m_input->setString(m_default);
            m_mainLayer->addChild(m_input, 5);

            auto cancel = CCMenuItemSpriteExtra::create(
                ButtonSprite::create("Cancel", 90, true, "bigFont.fnt", "GJ_button_04.png", 24.f, 0.5f), this,
                menu_selector(NamePrompt::onCancel));
            cancel->setPosition(c + ccp(-62.f, -44.f));
            m_buttonMenu->addChild(cancel);
            auto create = CCMenuItemSpriteExtra::create(
                ButtonSprite::create("Create", 90, true, "bigFont.fnt", "GJ_button_01.png", 24.f, 0.5f), this,
                menu_selector(NamePrompt::onCreate));
            create->setPosition(c + ccp(62.f, -44.f));
            m_buttonMenu->addChild(create);

            this->show();
            return true;
        }

        void close() {
            this->setKeypadEnabled(false);
            this->removeFromParentAndCleanup(true);
        }
        void keyBackClicked() override { close(); }
        void onCancel(CCObject*) { close(); }
        void onCreate(CCObject*) {
            auto cb = m_cb;
            std::string name = m_input->getString();
            close();
            if (cb) cb(name);
        }
    };

    // ---------------------------------------------------------------- main menu
    class ToolkitMenu : public FLAlertLayer {
    public:
        static ToolkitMenu* create() {
            auto r = new ToolkitMenu();
            if (r && r->setup()) { r->autorelease(); s_current = r; return r; }
            CC_SAFE_DELETE(r);
            return nullptr;
        }
        static inline ToolkitMenu* s_current = nullptr;     // the open menu (for the mouse wheel)
        ~ToolkitMenu() {
            if (s_current == this) s_current = nullptr;
            g_open = false;
            Cfg::get().save();      // slider changes are saved however the menu gets closed
        }

        // Mouse wheel: turn it down and the tab goes down (in the Window counter tab: to the Counter Settings), up
        // goes back up. It comes straight to the menu (in a level and in the editor) and, in the editor, also
        // through the editor hook - one wheel step is used only once per frame. Like Geode's own scroll lists:
        // y > 0 = down.
        void wheel(float y) {
            unsigned frame = CCDirector::get()->getTotalFrames();
            if (frame == m_wheelFrame || y == 0.f) return;
            m_wheelFrame = frame;
            scrollBy(y > 0.f ? 36.f : -36.f);
        }
        // the wheel event itself: used up here, so nothing behind the menu (the map) moves
        bool scrollWheel(float y, float) override {
            wheel(y);
            return true;
        }

    private:
        static constexpr float H = 300.f;        // panel height
        static constexpr float SIDE = 128.f;     // sidebar (from the panel's left edge)
        static constexpr float GUTTER = 30.f;    // right edge: scroll arrows and bar
        static constexpr float HEAD = 44.f;      // top of the right side: tab title + close button
        static constexpr float ROW = 30.f;       // one row (switch, slider, text box) - room between neighbours
        static constexpr float kToggleScale = 0.48f;
        float W = 560.f;                          // panel width (from the screen width)
        float m_cw = 360.f;                       // width of the rows
        float m_viewH = 246.f;                    // visible height of the rows
        CCPoint m_origin;                         // the panel's bottom-left corner

        CCNode* m_content = nullptr;              // fixed: the top-left corner of the rows area
        CCNode* m_inner = nullptr;                // the rows (moves up / down when scrolling)
        CCMenu* m_menu = nullptr;                 // switches / buttons of the rows (moves with them)
        CCLabelBMFont* m_tabTitle = nullptr;
        std::vector<CCScale9Sprite*> m_tabBg;
        std::vector<CCSprite*> m_tabIcon;
        std::vector<CCLabelBMFont*> m_tabName;
        std::vector<BoolRef> m_bools;
        std::vector<SliderRef> m_sliders;
        std::vector<TextInput*> m_inputs;
        // labels whose text changes (refreshed by tick): never wider than maxW
        struct Fit { CCLabelBMFont* l = nullptr; float scale = 0.3f; float maxW = 100.f; };
        Fit m_status, m_summary, m_cardName, m_cardSub, m_replayName;
        Fit m_botStatus;                          // Pathfinder v2's status line
        CCMenuItemToggler* m_radios[3] = {nullptr, nullptr, nullptr};
        CCMenuItemSpriteExtra* m_dec[3] = {nullptr, nullptr, nullptr};   // decimals buttons (counter settings)
        int m_tab = Counter;
        float m_y = 0.f;                          // top of the next row (rows go downwards from 0)

        // scrolling
        float m_scrollY = 0.f, m_scrollMax = 0.f, m_lastTouchY = 0.f;
        bool m_dragging = false;
        unsigned m_wheelFrame = 0;
        CCLayerColor* m_thumb = nullptr;
        float m_trackTop = 0.f, m_trackLen = 0.f, m_thumbLen = 0.f;

        bool setup() {
            if (!FLAlertLayer::init(110)) return false;
            this->setTouchEnabled(true);
            this->setKeypadEnabled(true);
            // the mouse wheel reaches the menu itself (in a level too, not only in the editor): see scrollWheel
            this->setMouseEnabled(true);
            m_noElasticity = true;
            g_open = true;

            m_mainLayer = CCLayer::create();
            this->addChild(m_mainLayer);
            m_buttonMenu = CCMenu::create();
            m_buttonMenu->setPosition({0.f, 0.f});
            m_mainLayer->addChild(m_buttonMenu, 10);

            auto win = CCDirector::get()->getWinSize();
            W = std::clamp(win.width - 12.f, 400.f, 620.f);
            m_origin = ccp(win.width / 2 - W / 2, win.height / 2 - H / 2);
            m_cw = W - SIDE - 14.f - GUTTER;
            m_viewH = H - HEAD - 10.f;

            auto panel = CCScale9Sprite::create("square02b_001.png");
            panel->setContentSize({W, H});
            panel->setColor(kPanel);
            panel->setOpacity(245);
            panel->setPosition(m_origin + ccp(W / 2, H / 2));
            m_mainLayer->addChild(panel);

            auto side = CCScale9Sprite::create("square02b_001.png");
            side->setContentSize({SIDE - 6.f, H - 12.f});
            side->setColor(kSide);
            side->setOpacity(255);
            side->setPosition(m_origin + ccp(6.f + (SIDE - 6.f) / 2.f, H / 2));
            m_mainLayer->addChild(side, 1);

            // the mod's name and the installed version (check it after every GitHub build)
            float sx = 6.f + (SIDE - 6.f) / 2.f;
            label("GD Toolkit", "goldFont.fnt", 0.6f, {255, 255, 255}, m_origin + ccp(sx, H - 22.f), {0.5f, 0.5f},
                  SIDE - 22.f, m_mainLayer, 6);
            label(Mod::get()->getVersion().toVString(), "bigFont.fnt", 0.3f, kMuted, m_origin + ccp(sx, H - 40.f),
                  {0.5f, 0.5f}, SIDE - 22.f, m_mainLayer, 6);

            // one wide button per tab (icon + name), one under the other
            float bw = SIDE - 18.f, bh = 34.f;
            for (int i = 0; i < TabCount; ++i) {
                auto box = CCNode::create();
                box->setContentSize({bw, bh});
                auto bg = CCScale9Sprite::create("square02b_001.png");
                bg->setContentSize({bw, bh});
                bg->setPosition({bw / 2.f, bh / 2.f});
                bg->setColor(kTabIdle);
                bg->setOpacity(255);
                box->addChild(bg);
                auto icon = modSprite(kTabIcons[i]);
                if (icon) {
                    icon->setScale(24.f / std::max(1.f, icon->getContentSize().height));
                    icon->setPosition({17.f, bh / 2.f});
                    box->addChild(icon, 1);
                }
                auto name = CCLabelBMFont::create(kTabShort[i], "bigFont.fnt");
                name->setAnchorPoint({0.f, 0.5f});
                name->setPosition({34.f, bh / 2.f});
                fitLabel(name, 0.34f, bw - 40.f);
                box->addChild(name, 1);
                auto btn = CCMenuItemSpriteExtra::create(box, this, menu_selector(ToolkitMenu::onTab));
                btn->setTag(i);
                btn->setPosition(m_origin + ccp(sx, H - 70.f - i * 38.f));
                m_buttonMenu->addChild(btn);
                m_tabBg.push_back(bg);
                m_tabIcon.push_back(icon);
                m_tabName.push_back(name);
            }

            // close (top right) and the open tab's title (left of it)
            auto x = CCSprite::createWithSpriteFrameName("GJ_closeBtn_001.png");
            x->setScale(0.6f);
            auto close = CCMenuItemSpriteExtra::create(x, this, menu_selector(ToolkitMenu::onClose));
            close->setPosition(m_origin + ccp(W - 18.f, H - 18.f));
            m_buttonMenu->addChild(close);
            m_tabTitle = label("", "goldFont.fnt", 0.6f, {255, 255, 255}, m_origin + ccp(SIDE + 14.f, H - 22.f),
                               {0.f, 0.5f}, m_cw - 10.f, m_mainLayer, 6);

            m_content = CCNode::create();
            m_content->setPosition(m_origin + ccp(SIDE + 14.f, H - HEAD));
            m_mainLayer->addChild(m_content, 5);

            this->schedule(schedule_selector(ToolkitMenu::tick), 0.2f);
            rebuild();
            this->show();
            return true;
        }

        void keyBackClicked() override { onClose(nullptr); }
        void onClose(CCObject*) {
            Cfg::get().save();
            g_open = false;
            this->setKeypadEnabled(false);
            this->removeFromParentAndCleanup(true);
        }
        void onTab(CCObject* s) {
            m_tab = static_cast<CCNode*>(s)->getTag();
            rebuild();
        }

        // ---------- building blocks: every row has its own height, nothing is placed on top of anything ----------
        CCLabelBMFont* label(std::string const& s, char const* font, float scale, ccColor3B col, CCPoint pos,
                             CCPoint anchor, float maxW, CCNode* parent, int z = 3) {
            auto l = CCLabelBMFont::create(s.c_str(), font);
            l->setColor(col);
            l->setAnchorPoint(anchor);
            l->setPosition(pos);
            fitLabel(l, scale, maxW);
            parent->addChild(l, z);
            return l;
        }
        void setFit(Fit& f, std::string const& s) {
            if (!f.l) return;
            f.l->setString(s.c_str());
            fitLabel(f.l, f.scale, f.maxW);
        }

        // reserves a row of height h and returns its middle
        float rowCenter(float h) {
            float c = m_y - h / 2.f;
            m_y -= h;
            return c;
        }

        // a group title with a thin line to the right edge
        void addSection(char const* name) {
            float c = rowCenter(m_y < -4.f ? 26.f : 20.f);       // a little more room above later groups
            auto l = label(name, "goldFont.fnt", 0.45f, {255, 255, 255}, {0.f, c}, {0.f, 0.5f}, m_cw * 0.7f, m_inner);
            float lw = l->getContentSize().width * l->getScale();
            float lineW = m_cw - lw - 10.f;
            if (lineW > 8.f) {
                auto line = CCLayerColor::create({56, 64, 82, 255}, lineW, 1.f);
                line->setPosition({lw + 8.f, c});
                m_inner->addChild(line, 1);
            }
        }

        void addHint(std::string const& s) {
            float c = rowCenter(16.f);
            label(s, "bigFont.fnt", 0.26f, kMuted, {4.f, c}, {0.f, 0.5f}, m_cw - 8.f, m_inner);
        }

        // text left, switch in the right column
        void addToggle(char const* text, bool& ref, bool restart = false) {
            float c = rowCenter(ROW);
            label(text, "bigFont.fnt", 0.36f, kText, {4.f, c}, {0.f, 0.5f}, m_cw - 44.f, m_inner);
            auto t = CCMenuItemToggler::createWithStandardSprites(this, menu_selector(ToolkitMenu::onToggle),
                                                                  kToggleScale);
            t->toggle(ref);
            t->setTag(static_cast<int>(m_bools.size()));
            t->setPosition({m_cw - 13.f, c});
            m_menu->addChild(t);
            m_bools.push_back({&ref, restart});
        }

        static float sliderWidth(Slider* sl, float scale) {
            float w = 0.f;
            if (sl && sl->m_groove) w = sl->m_groove->boundingBox().size.width * sl->getScale();
            return w > 20.f && w < 400.f ? w : 210.f * scale;
        }

        // text box: visible width visW, centered on (x, y)
        TextInput* makeInput(float x, float y, float visW, std::string const& value, char const* filter, int maxChars,
                             std::function<void(std::string const&)> cb) {
            constexpr float kScale = 0.62f;
            auto in = TextInput::create(visW / kScale, "");
            in->setScale(kScale);
            in->setPosition({x, y});
            in->setFilter(filter);
            in->setMaxCharCount(maxChars);
            in->setString(value);
            in->setCallback(std::move(cb));
            m_inner->addChild(in, 6);
            m_inputs.push_back(in);
            return in;
        }

        // text left, slider in the middle, the value (can be typed) in the right column. The slider's knob sticks
        // out over both ends of its bar (at 0 and at the maximum): kKnob of room is kept free on each side.
        void addSlider(char const* text, float* f, int* i, float lo, float hi, char const* fmt, bool noMax = false) {
            float c = rowCenter(ROW);
            constexpr float boxW = 50.f;
            constexpr float kKnob = 12.f;
            constexpr float kSliderScale = 0.45f;
            auto sl = Slider::create(this, menu_selector(ToolkitMenu::onSlider), kSliderScale);
            float cur = f ? *f : static_cast<float>(*i);
            sl->setValue(std::clamp((cur - lo) / (hi - lo), 0.f, 1.f));
            float sw = sliderWidth(sl, kSliderScale);
            float sliderX = m_cw - boxW - 8.f - kKnob - sw / 2.f;
            sl->setPosition({sliderX, c});
            size_t idx = m_sliders.size();
            sl->getThumb()->setTag(static_cast<int>(idx));
            m_inner->addChild(sl, 4);
            float textW = sliderX - sw / 2.f - kKnob - 8.f - 4.f;
            label(text, "bigFont.fnt", 0.36f, kText, {4.f, c}, {0.f, 0.5f}, std::max(40.f, textW), m_inner);
            char buf[32];
            std::snprintf(buf, sizeof buf, fmt, cur);
            auto in = makeInput(m_cw - boxW / 2.f, c, boxW, buf, "0123456789.", noMax ? 9 : 7,
                                [this, idx](std::string const& s) { onTyped(idx, s); });
            m_sliders.push_back({f, i, lo, hi, nullptr, in, sl, fmt, noMax});
        }

        // text left, a text box in the right column
        void addInputRow(char const* text, std::string const& value, char const* filter, int maxChars,
                         std::function<void(std::string const&)> cb) {
            float c = rowCenter(ROW);
            constexpr float w = 70.f;
            label(text, "bigFont.fnt", 0.36f, kText, {4.f, c}, {0.f, 0.5f}, m_cw - w - 14.f, m_inner);
            makeInput(m_cw - w / 2.f, c, w, value, filter, maxChars, std::move(cb));
        }

        // text left, a small button showing the value in the right column (tap = next value)
        CCMenuItemSpriteExtra* addChoice(char const* text, std::string const& value, SEL_MenuHandler sel, int tag) {
            float c = rowCenter(ROW);
            constexpr float w = 44.f;
            label(text, "bigFont.fnt", 0.36f, kText, {4.f, c}, {0.f, 0.5f}, m_cw - w - 14.f, m_inner);
            auto spr = ButtonSprite::create(value.c_str(), static_cast<int>(w), true, "bigFont.fnt", "GJ_button_04.png",
                                            24.f, 0.5f);
            fitButton(spr, w);
            auto item = CCMenuItemSpriteExtra::create(spr, this, sel);
            item->setTag(tag);
            item->setPosition({m_cw - w / 2.f, c});
            m_menu->addChild(item);
            return item;
        }

        // buttons side by side: they share the row's width equally, with a gap between them
        struct Btn { char const* caption; SEL_MenuHandler sel; char const* tex; };
        void addButtons(std::initializer_list<Btn> btns) {
            float c = rowCenter(34.f);
            int n = static_cast<int>(btns.size());
            if (n <= 0) return;
            constexpr float gap = 8.f;
            float bw = (m_cw - gap * static_cast<float>(n - 1)) / static_cast<float>(n);
            int k = 0;
            for (auto const& b : btns) {
                auto spr = ButtonSprite::create(b.caption, static_cast<int>(bw), true, "bigFont.fnt", b.tex, 26.f, 0.5f);
                fitButton(spr, bw);
                auto item = CCMenuItemSpriteExtra::create(spr, this, b.sel);
                item->setPosition({bw / 2.f + static_cast<float>(k) * (bw + gap), c});
                m_menu->addChild(item);
                ++k;
            }
        }

        // ---------- typed values / switches / sliders ----------
        void onTyped(size_t idx, std::string const& s) {
            if (idx >= m_sliders.size()) return;
            auto& r = m_sliders[idx];
            char* end = nullptr;
            float v = std::strtof(s.c_str(), &end);
            if (end == s.c_str()) return;            // nothing parseable yet
            // TPS: no upper limit when typed (the slider just stays at its end)
            v = r.noMax ? std::max(v, r.lo) : std::clamp(v, r.lo, r.hi);
            if (!std::isfinite(v)) return;
            if (r.i) *r.i = static_cast<int>(std::round(v));
            else *r.f = v;
            r.slider->setValue(std::clamp((v - r.lo) / (r.hi - r.lo), 0.f, 1.f));
            Cfg::get().save();
        }

        void onToggle(CCObject* s) {
            auto t = static_cast<CCMenuItemToggler*>(s);
            auto& r = m_bools[t->getTag()];
            *r.v = !t->isToggled();
            Cfg::get().save();
            if (r.restart) note("Applies after restarting the level");
        }

        void onSlider(CCObject* s) {
            float v = static_cast<SliderThumb*>(s)->getValue();
            auto& r = m_sliders[static_cast<CCNode*>(s)->getTag()];
            float val = r.lo + v * (r.hi - r.lo);
            char buf[32];
            if (r.i) { *r.i = static_cast<int>(std::round(val)); std::snprintf(buf, sizeof buf, r.fmt, static_cast<float>(*r.i)); }
            else { *r.f = std::round(val * 100.f) / 100.f; std::snprintf(buf, sizeof buf, r.fmt, *r.f); }
            if (r.label) r.label->setString(buf);
            if (r.input) r.input->setString(buf);
            refreshButton();
        }

        // ---------- tabs ----------
        void rebuild() {
            m_content->removeAllChildrenWithCleanup(true);
            m_bools.clear();
            m_sliders.clear();
            m_inputs.clear();
            m_status = m_summary = m_cardName = m_cardSub = m_replayName = m_botStatus = Fit{};
            for (auto& r : m_radios) r = nullptr;
            for (auto& d : m_dec) d = nullptr;
            m_thumb = nullptr;
            m_scrollY = m_scrollMax = 0.f;
            m_dragging = false;

            m_inner = CCNode::create();
            m_content->addChild(m_inner, 3);
            m_menu = CCMenu::create();
            m_menu->setPosition({0.f, 0.f});
            m_inner->addChild(m_menu, 5);

            for (int i = 0; i < TabCount && i < static_cast<int>(m_tabBg.size()); ++i) {
                bool on = i == m_tab;
                m_tabBg[i]->setColor(on ? kTabOn : kTabIdle);
                if (m_tabIcon[i]) m_tabIcon[i]->setColor(on ? ccColor3B{255, 255, 255} : kMuted);
                m_tabName[i]->setColor(on ? ccColor3B{255, 255, 255} : kMuted);
            }
            m_tabTitle->setString(kTabNames[m_tab]);
            fitLabel(m_tabTitle, 0.6f, m_cw - 10.f);

            m_y = -2.f;
            auto& c = Cfg::get();
            switch (m_tab) {
                case Cheats: buildCheats(c); break;
                case Hitbox: buildHitbox(c); break;
                case Path: buildPath(c); break;
                case Display: buildDisplay(c); break;
                case Replay: buildReplay(); break;
                case Counter: buildCounter(); break;
                default: break;
            }
            finishScroll();
            tick(0.f);
        }

        void buildCheats(Cfg& c) {
            addSection("Player");
            addToggle("Noclip", c.noclip);
            addToggle("Auto Safe Mode", c.safeMode);
            addToggle("Unlock all icons + colors", c.unlockIcons);
            addSection("Speed");
            addToggle("Speedhack", c.speedhack);
            addSlider("Speed", &c.speed, nullptr, 0.01f, 10.f, "%.2f");
            addHint("normal speed while the level loads, resets, is paused or you are dead");
            addToggle("Physical TPS", c.tpsBypass);
            // drag up to 2000, or type any number (no upper limit)
            addSlider("TPS", &c.tps, nullptr, 240.f, 2000.f, "%.0f", true);
            addHint("TPS: drag up to 2000 or type any number");
            addToggle("Show TPS", c.showTps);
            addSection("Autoclicker");
            addToggle("Autoclicker", c.autoclicker);
            // v2.0.9: up to 100 (before 60) - spam parts; type a number for more (at most TPS / 2)
            addSlider("Clicks per second", &c.cps, nullptr, 1.f, 100.f, "%.1f", true);
            addHint("spam up to 100 CPS (type more: at most TPS / 2, 120 at 240 TPS)");
        }

        void buildHitbox(Cfg& c) {
            // QOLMod look: thin outlines (0.35), no fill, trail of 480 ticks - also in the level editor
            addSection("Show");
            addToggle("Hitboxes", c.hitboxes);                   // also in the level editor
            // when you die the hitboxes appear (also with Hitboxes off) - instead of GD's own automatic ones
            addToggle("Hitboxes on death", c.deathHitboxes);
            addToggle("Player hitbox", c.playerHitbox);
            addToggle("Hitbox trail", c.hitboxTrail);
            addToggle("Hitborders", c.hitborders);               // NaN style
            addToggle("Fill hitboxes", c.hitboxFill);
            addSection("Look");
            // ticks at 240 TPS: the trail gets one box per physics tick, at a higher TPS it is smoother and as
            // long in time
            addSlider("Trail length", nullptr, &c.trailTicks, 10.f, 2000.f, "%.0f");
            addSlider("Trail opacity", &c.trailAlpha, nullptr, 0.05f, 1.f, "%.2f");
            addSlider("Fill opacity", &c.boxFillAlpha, nullptr, 0.f, 1.f, "%.2f");
            addSlider("Line width", &c.hitLine, nullptr, 0.1f, 2.f, "%.2f");
            addSlider("Hitborder width", &c.hitBorder, nullptr, 0.5f, 4.f, "%.1f");
        }

        void buildPath(Cfg& c) {
            addSection("Pathfinder");
            addToggle("Pathfinder", c.pathfinder);                // experimental
            addSlider("Length", nullptr, &c.pathLen, 10.f, 300.f, "%.0f");
            addHint("green = hold    red = release");
            // Pathfinder v2 (Bot.cpp): plays the level by itself until it finds a way to the end
            addSection("Pathfinder v2 - bot");
            addHint("Plays the level by itself until it reaches the end");
            addHint("Holds as early and lets go as late as it can");
            addHint("Uses your TPS - another TPS finds another way");
            addButtons({{"Find Path", menu_selector(ToolkitMenu::onBotStart), "GJ_button_01.png"},
                        {"Stop", menu_selector(ToolkitMenu::onBotStop), "GJ_button_06.png"}});
            float st = rowCenter(18.f);
            m_botStatus = {label("", "bigFont.fnt", 0.28f, kAccent, {4.f, st}, {0.f, 0.5f}, m_cw - 8.f, m_inner), 0.28f,
                           m_cw - 8.f};
            addHint("Found: saved as replay \"<level> bot\" and played by the bot");
        }

        void buildDisplay(Cfg& c) {
            addSection("Overlay");
            addToggle("Show CPS", c.showCps);                     // top right
            addToggle("Counter overlay", c.counterOverlay);
            addToggle("Window + Hz", c.counterHud);               // bottom right
            addToggle("Window cue sound", c.counterSfx);
            addSection("Level");
            addToggle("Layout mode", c.layoutMode);
            addToggle("Practice music sync", c.practiceSync);
            addSection("Menu button");
            addSlider("Button size", &c.btnScale, nullptr, 0.3f, 1.2f, "%.2f");
            addHint("drag the round button to move it");
        }

        // Replay tab: like a bot menu - mode, replay picker, ignore inputs, file buttons.
        void buildReplay() {
            addSection("Mode");
            float c = rowCenter(ROW);
            char const* names[3] = {"Disabled", "Record", "Playback"};
            float seg = m_cw / 3.f;
            for (int i = 0; i < 3; ++i) {
                auto t = CCMenuItemToggler::createWithStandardSprites(this, menu_selector(ToolkitMenu::onMode),
                                                                      kToggleScale);
                t->setTag(i);
                t->setPosition({static_cast<float>(i) * seg + 12.f, c});
                m_menu->addChild(t);
                m_radios[i] = t;
                label(names[i], "bigFont.fnt", 0.36f, kText, {static_cast<float>(i) * seg + 28.f, c}, {0.f, 0.5f},
                      seg - 34.f, m_inner);
            }

            addSection("Replay file");
            float r = rowCenter(30.f);
            for (int d : {-1, 1}) {
                auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
                arrow->setScale(0.45f);
                arrow->setFlipX(d > 0);
                auto b = CCMenuItemSpriteExtra::create(
                    arrow, this, d < 0 ? menu_selector(ToolkitMenu::onPrev) : menu_selector(ToolkitMenu::onNext));
                b->setPosition({d < 0 ? 12.f : m_cw - 12.f, r});
                m_menu->addChild(b);
            }
            float nameW = m_cw - 64.f;
            m_replayName = {label("", "bigFont.fnt", 0.36f, kAccent, {m_cw / 2.f, r}, {0.5f, 0.5f}, nameW, m_inner),
                            0.36f, nameW};
            addToggle("Ignore Inputs", Cfg::get().ignoreInputs);  // only the bot clicks while it plays
            char const* tex = "GJ_button_04.png";
            addButtons({{"New", menu_selector(ToolkitMenu::onNew), tex},
                        {"Save", menu_selector(ToolkitMenu::onSave), tex},
                        {"Load", menu_selector(ToolkitMenu::onLoad), tex}});
            addButtons({{"Delete", menu_selector(ToolkitMenu::onDelete), "GJ_button_06.png"},
                        {"Open Folder", menu_selector(ToolkitMenu::onFolder), tex}});
        }

        // Window counter tab. At the top, in the order you use it: 1 Record (play the level)  2 Count  (Stop),
        // then the replay card, the switches, Bands / Copy Info / My Sounds, status and results. Further down:
        // the Counter Settings (decimals, the TPS frames are counted at, multi-press labels).
        void buildCounter() {
            float cw = m_cw;
            addHint("1. Record    2. Count");
            addButtons({{"Record", menu_selector(ToolkitMenu::onRecord), "GJ_button_02.png"},
                        {"Count", menu_selector(ToolkitMenu::onCount), "GJ_button_01.png"},
                        {"Stop", menu_selector(ToolkitMenu::onCancel), "GJ_button_06.png"}});

            // replay card: which replay is counted; Change picks the next one
            {
                float c = rowCenter(44.f);
                auto card = CCScale9Sprite::create("square02b_001.png");
                card->setContentSize({cw, 38.f});
                card->setColor(kCard);
                card->setOpacity(255);
                card->setPosition({cw / 2.f, c});
                m_inner->addChild(card, 1);
                constexpr float chW = 64.f;
                float tw = cw - chW - 22.f;
                m_cardName = {label("", "bigFont.fnt", 0.36f, {255, 255, 255}, {8.f, c + 7.f}, {0.f, 0.5f}, tw, m_inner),
                              0.36f, tw};
                m_cardSub = {label("", "bigFont.fnt", 0.24f, kMuted, {8.f, c - 8.f}, {0.f, 0.5f}, tw, m_inner), 0.24f, tw};
                auto spr = ButtonSprite::create("Change", static_cast<int>(chW), true, "bigFont.fnt", "GJ_button_04.png",
                                                24.f, 0.5f);
                fitButton(spr, chW);
                auto b = CCMenuItemSpriteExtra::create(spr, this, menu_selector(ToolkitMenu::onChange));
                b->setPosition({cw - chW / 2.f - 6.f, c});
                m_menu->addChild(b);
            }

            addToggle("Show Rings", Cfg::get().counterOverlay);   // the circles with the window
            addToggle("Show Results List", Cfg::get().counterList);
            // CBF Count: every edge is measured with the input placed BETWEEN two frames (like Click Between
            // Frames), to 1/4096 frame - a few extra runs per click. Off: whole frames only; windows counted with
            // it show without decimals right away (switch it on again and the decimals are back)
            addToggle("CBF Count", Cfg::get().preciseCount);
            // Count every click: 25+ frame windows (free inputs) get a "25+" ring too - nothing is skipped
            addToggle("Count every click", Cfg::get().showFree);
            addButtons({{"Bands", menu_selector(ToolkitMenu::onBands), "GJ_button_01.png"},
                        {"Copy Info", menu_selector(ToolkitMenu::onCopy), "GJ_button_04.png"},
                        {"My Sounds", menu_selector(ToolkitMenu::onSounds), "GJ_button_04.png"}});

            // status line and the results summary (up to 5 lines)
            float st = rowCenter(18.f);
            m_status = {label("", "bigFont.fnt", 0.28f, kAccent, {4.f, st}, {0.f, 0.5f}, cw - 8.f, m_inner), 0.28f,
                        cw - 8.f};
            float sm = rowCenter(56.f);
            m_summary = {label("", "bigFont.fnt", 0.24f, kText, {4.f, sm}, {0.f, 0.5f}, cw - 8.f, m_inner), 0.24f,
                         cw - 8.f};

            buildCounterSettings();
        }

        // ---------- counter settings (further down in the Window counter tab) ----------
        int* decRef(int k) {
            auto& c = Cfg::get();
            return k == 0 ? &c.decFrames : k == 1 ? &c.decMs : &c.decHz;
        }

        void buildCounterSettings() {
            auto& c = Cfg::get();
            addSection("Counter Settings");
            char const* decNames[3] = {"Frame decimals", "ms decimals", "Hz decimals"};      // 0 .. 10
            for (int k = 0; k < 3; ++k) {
                m_dec[k] = addChoice(decNames[k], std::to_string(std::clamp(*decRef(k), 0, Cfg::kMaxDecimals)),
                                     menu_selector(ToolkitMenu::onDecimals), k);
            }
            // 0 = 240
            addInputRow("Frames counted at TPS", std::to_string(c.frameTps), "0123456789", 9,
                        [](std::string const& s) {
                            Cfg::get().frameTps = std::clamp(std::atoi(s.c_str()), 0, 999999999);
                            Cfg::get().save();
                        });
            addToggle("Multi-press labels", c.multiOn);           // presses on the same frame
            // frames, 0 = the same frame
            addInputRow("Multi-press gap", std::to_string(c.multiGap), "0123456789", 2,
                        [](std::string const& s) {
                            Cfg::get().multiGap = std::clamp(std::atoi(s.c_str()), 0, 24);
                            Cfg::get().save();
                        });
            addHint("Labels for 2 to 10 presses together:");
            // three per row: "2:" and its text box
            float colW = m_cw / 3.f;
            float iw = std::min(colW - 30.f, 80.f);
            float rc = 0.f;
            for (int n = 2; n <= 10; ++n) {
                int col = (n - 2) % 3;
                if (col == 0) rc = rowCenter(ROW);
                float x = static_cast<float>(col) * colW;
                label(std::to_string(n) + ":", "bigFont.fnt", 0.34f, kAccent, {x + 20.f, rc}, {1.f, 0.5f}, 20.f, m_inner);
                auto ref = c.multiLabelRef(n);
                makeInput(x + 24.f + iw / 2.f, rc, iw, ref ? *ref : std::string(), kLabelChars, 10,
                          [n](std::string const& s) {
                              if (auto r = Cfg::get().multiLabelRef(n)) *r = s;
                              Cfg::get().save();
                          });
            }
            addHint("They show above the ring and bottom right.");
            addHint("The game font has no Korean letters.");
        }

        void onDecimals(CCObject* s) {
            int k = static_cast<CCNode*>(s)->getTag();
            if (k < 0 || k > 2 || !m_dec[k]) return;
            int* v = decRef(k);
            // tap: 0 -> 1 -> ... -> 10 -> 0 (v2.0.1: up to 10 decimals; more frame / ms decimals also make the
            // counter measure the decimal edges finer - a little slower)
            *v = (std::clamp(*v, 0, Cfg::kMaxDecimals) + 1) % (Cfg::kMaxDecimals + 1);
            Cfg::get().save();
            if (auto spr = static_cast<ButtonSprite*>(m_dec[k]->getNormalImage()))
                spr->setString(std::to_string(*v).c_str());
        }

        // ---------- scrolling: every tab that is taller than the window ----------
        // the mouse wheel (in a level and in the editor), dragging (finger / mouse) or the arrows on the right
        void finishScroll() {
            float contentH = -m_y + 4.f;
            m_scrollMax = std::max(0.f, contentH - m_viewH);
            m_scrollY = 0.f;
            m_inner->setPositionY(0.f);
            if (m_scrollMax > 0.f) {
                auto fixed = CCMenu::create();          // the arrows do not move with the rows
                fixed->setPosition({0.f, 0.f});
                m_content->addChild(fixed, 6);
                float gx = m_cw + GUTTER / 2.f;
                for (int d : {1, -1}) {
                    auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
                    arrow->setScale(0.36f);
                    arrow->setRotation(d > 0 ? 90.f : -90.f);     // up / down
                    auto b = CCMenuItemSpriteExtra::create(arrow, this, menu_selector(ToolkitMenu::onScrollArrow));
                    b->setTag(d);
                    b->setPosition({gx, d > 0 ? -10.f : -m_viewH + 10.f});
                    fixed->addChild(b);
                }
                // the bar between the arrows shows where you are in the tab
                m_trackTop = -24.f;
                m_trackLen = std::max(10.f, m_viewH - 48.f);
                auto track = CCLayerColor::create({50, 57, 74, 255}, 3.f, m_trackLen);
                track->setPosition({gx - 1.5f, m_trackTop - m_trackLen});
                m_content->addChild(track, 4);
                m_thumbLen = std::clamp(m_trackLen * m_viewH / contentH, 14.f, m_trackLen);
                m_thumb = CCLayerColor::create({kAccent.r, kAccent.g, kAccent.b, 255}, 3.f, m_thumbLen);
                m_content->addChild(m_thumb, 5);
                placeThumb();
            }
            clipScroll();
        }

        void placeThumb() {
            if (!m_thumb) return;
            float f = m_scrollMax > 0.f ? m_scrollY / m_scrollMax : 0.f;
            m_thumb->setPosition({m_cw + GUTTER / 2.f - 1.5f, m_trackTop - m_thumbLen - (m_trackLen - m_thumbLen) * f});
        }

        void scrollBy(float dy) {
            if (!m_inner || m_scrollMax <= 0.f) return;
            float v = std::clamp(m_scrollY + dy, 0.f, m_scrollMax);
            if (v == m_scrollY) return;
            m_scrollY = v;
            m_inner->setPositionY(m_scrollY);
            placeThumb();
            clipScroll();
        }

        // Only what is completely inside the visible part is shown (and can be tapped / typed into).
        void clipScroll() {
            if (!m_inner) return;
            float top = 1.f, bottom = -m_viewH - 1.f;
            auto inside = [&](float lo, float hi) { return hi <= top && lo >= bottom; };
            auto byPos = [&](CCNode* n) {
                float y = n->getPositionY() + m_scrollY;
                return inside(y - 10.f, y + 10.f);
            };
            if (auto arr = m_inner->getChildren()) {
                for (auto n : CCArrayExt<CCNode*>(arr)) {
                    if (n == m_menu) continue;
                    bool vis;
                    if (typeinfo_cast<CCLabelBMFont*>(n) || typeinfo_cast<CCScale9Sprite*>(n) ||
                        typeinfo_cast<CCLayerColor*>(n)) {
                        auto bb = n->boundingBox();
                        vis = inside(bb.getMinY() + m_scrollY, bb.getMaxY() + m_scrollY);
                    } else {
                        vis = byPos(n);         // sliders, text boxes
                    }
                    n->setVisible(vis);
                }
            }
            if (m_menu) {
                if (auto arr = m_menu->getChildren()) {
                    for (auto n : CCArrayExt<CCNode*>(arr)) n->setVisible(byPos(n));
                }
            }
            for (auto in : m_inputs) in->setEnabled(in->isVisible());
        }

        void onScrollArrow(CCObject* s) { scrollBy(static_cast<CCNode*>(s)->getTag() > 0 ? -60.f : 60.f); }

        bool ccTouchBegan(CCTouch* t, CCEvent* e) override {
            m_dragging = false;
            if (m_inner && m_scrollMax > 0.f) {
                auto p = m_content->convertToNodeSpace(t->getLocation());
                if (p.x > -6.f && p.x < m_cw + GUTTER && p.y < 0.f && p.y > -m_viewH) {
                    m_dragging = true;
                    m_lastTouchY = t->getLocation().y;
                }
            }
            return FLAlertLayer::ccTouchBegan(t, e);
        }
        void ccTouchMoved(CCTouch* t, CCEvent* e) override {
            if (m_dragging) {
                float y = t->getLocation().y;
                scrollBy(y - m_lastTouchY);          // finger up = the page moves up
                m_lastTouchY = y;
            }
            FLAlertLayer::ccTouchMoved(t, e);
        }
        void ccTouchEnded(CCTouch* t, CCEvent* e) override {
            m_dragging = false;
            FLAlertLayer::ccTouchEnded(t, e);
        }
        void ccTouchCancelled(CCTouch* t, CCEvent* e) override {
            m_dragging = false;
            FLAlertLayer::ccTouchCancelled(t, e);
        }

        // ---------- live texts ----------
        void tick(float) {
            if (m_status.l) setFit(m_status, counter::statusText());
            if (m_summary.l) setFit(m_summary, counter::summaryText());
            if (m_cardName.l) setFit(m_cardName, counter::currentName());
            if (m_cardSub.l) setFit(m_cardSub, counter::macroInfo());
            if (m_replayName.l) setFit(m_replayName, counter::currentName());
            if (m_botStatus.l) setFit(m_botStatus, bot::statusText());
            for (int i = 0; i < 3; ++i) {
                if (m_radios[i]) m_radios[i]->toggle(static_cast<int>(counter::mode()) == i);
            }
            if (m_status.l || m_summary.l || m_botStatus.l) clipScroll();     // their size changes with the text
        }

        // ---------- actions ----------
        void onBands(CCObject*) { BandsPopup::create(); }

        // your own window sounds: the folder opens; 1.wav .. 9.wav (or .ogg / .mp3) replace the built-in sounds
        // 1..9 (each band picks one of them in the band list)
        void onSounds(CCObject*) {
            counter::openSoundsFolder();
            note("Optional: 1.wav-9.wav replace the built-in sounds 1-9");
        }

        // Record from the counter tab: the level restarts when you resume and your run is recorded
        void onRecord(CCObject*) {
            if (!PlayLayer::get()) { note("Open this inside a level"); return; }
            if (bot::searching()) { note("Stop Pathfinder v2 first"); return; }
            counter::setMode(counter::Mode::Record);
            note("Resume - the level restarts and your run is recorded");
            tick(0.f);
        }

        void onMode(CCObject* s) {
            if (bot::searching()) {
                note("Stop Pathfinder v2 first");
                tick(0.f);                   // the switch shows the mode that is really on
                return;
            }
            counter::setMode(static_cast<counter::Mode>(static_cast<CCNode*>(s)->getTag()));
            tick(0.f);
        }

        // Pathfinder v2: Find Path starts the search (it runs once you resume), Stop ends it
        void onBotStart(CCObject*) {
            note(bot::start());
            tick(0.f);
        }
        void onBotStop(CCObject*) {
            note(bot::stop());
            tick(0.f);
        }
        void onPrev(CCObject*) { counter::selectReplay(-1); tick(0.f); }
        void onNext(CCObject*) { counter::selectReplay(1); tick(0.f); }
        void onNew(CCObject*) {
            // the level's name is filled in ("Level", or "Level (1)" ... if it is taken); the new replay is
            // selected right away
            NamePrompt::create([](std::string const& n) { note(counter::newReplay(n)); },
                               PlayLayer::get() ? counter::suggestedReplayName() : std::string());
        }
        void onSave(CCObject*) { note(counter::saveReplay()); }
        void onLoad(CCObject*) { note(counter::loadReplay()); }
        void onDelete(CCObject*) {
            createQuickPopup("Delete replay", "Delete \"" + counter::currentName() + "\"?", "No", "Yes",
                             [](FLAlertLayer*, bool yes) {
                                 if (yes) note(counter::deleteReplay());
                             });
        }
        void onFolder(CCObject*) { counter::openReplaysFolder(); }
        void onCount(CCObject*) {
            if (!PlayLayer::get()) { note("Open this inside a level"); return; }
            if (bot::searching()) { note("Stop Pathfinder v2 first"); return; }
            note(counter::startCounting());     // says exactly what happens (or why it cannot count)
            tick(0.f);
        }
        // Stop: ends counting right away (the level restarts), or ends recording / bot playback
        void onCancel(CCObject*) {
            if (counter::isCounting()) {
                counter::cancelCounting();
            } else {
                bool any = counter::mode() != counter::Mode::Disabled;
                counter::setMode(counter::Mode::Disabled);
                note(any ? "Stopped" : "Nothing is running");
            }
            tick(0.f);
        }
        void onChange(CCObject*) {
            counter::selectReplay(1);
            note(counter::loadReplay());
            tick(0.f);
        }
        void onCopy(CCObject*) {
            auto info = counter::infoText();
            utils::clipboard::write(info.c_str());
            note("Copied to clipboard");
        }
    };
}

void open() {
    if (g_open) return;
    ToolkitMenu::create();
}

bool isOpen() { return g_open; }

// the mouse wheel while the menu is open (the editor hook forwards it): scrolls the open tab
void wheel(float y) {
    if (g_open && ToolkitMenu::s_current) ToolkitMenu::s_current->wheel(y);
}

} // namespace kt::ui
