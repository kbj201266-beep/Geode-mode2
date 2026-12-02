// The toolkit menu: dark rounded panel, icon sidebar on the left, settings on the right.
// Built on FLAlertLayer directly (no Popup template) so it does not depend on the Popup API of a given Geode version.
// Two extra windows open from the Window counter tab: Bands (the band list: color, range, name, sound, on/off,
// order) and Counter Settings (decimals, the TPS frames are counted at, multi-press labels).
#include "Common.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>

using namespace geode::prelude;

namespace kt::ui {

namespace {
    constexpr ccColor3B kPanel{22, 26, 36};
    constexpr ccColor3B kSide{16, 19, 27};
    constexpr ccColor3B kAccent{77, 214, 164};
    constexpr ccColor3B kMuted{120, 128, 145};
    constexpr ccColor3B kText{225, 230, 240};

    enum Tab { Cheats, Hitbox, Path, Display, Replay, Counter, TabCount };
    constexpr char const* kTabIcons[TabCount] = {"kt_tab_hacks.png", "kt_tab_hitbox.png", "kt_tab_path.png",
                                                  "kt_tab_display.png", "kt_tab_speed.png", "kt_tab_counter.png"};
    constexpr char const* kTabNames[TabCount] = {"Cheats", "Hitbox", "Pathfinder", "Display", "Replay", "Window counter"};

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

        bool setup() {
            if (!initPopup(520.f, 300.f, "Bands")) return false;
            m_s = std::min(1.f, (m_w - 20.f) / 500.f);

            float hy = m_c.y + m_h / 2 - 38.f;
            char const* heads[] = {"Color", "From", "To", "Name", "Sound", "On", "Move", "Del"};
            float hx[] = {-228.f, -183.f, -123.f, -40.f, 40.f, 85.f, 136.f, 185.f};
            for (int i = 0; i < 8; ++i) text(heads[i], {m_c.x + hx[i] * m_s, hy}, 0.26f, kMuted, m_mainLayer, 0.5f);

            text("window in frames:  from <= window < to   (2 - 2 = 2.00 to 2.99)   first band that fits wins",
                 {m_c.x, m_c.y - m_h / 2 + 42.f}, 0.22f, kMuted, m_mainLayer, 0.5f);

            float fy = m_c.y - m_h / 2 + 20.f;
            button(m_buttonMenu, "Add Band", {m_c.x - 175.f * m_s, fy}, menu_selector(BandsPopup::onAdd),
                   "GJ_button_01.png", 84);
            button(m_buttonMenu, "Sort by Window", {m_c.x - 70.f * m_s, fy}, menu_selector(BandsPopup::onSort),
                   "GJ_button_04.png", 110);
            button(m_buttonMenu, "Reset", {m_c.x + 30.f * m_s, fy}, menu_selector(BandsPopup::onReset),
                   "GJ_button_06.png", 64);
            for (int d : {-1, 1}) {
                auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
                arrow->setScale(0.4f);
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
                 {m_c.x + 162.f * m_s, m_c.y - m_h / 2 + 20.f}, 0.3f, kText, m_rows, 0.5f);

            float top = m_c.y + m_h / 2 - 60.f;
            int first = m_page * kPerPage;
            for (int row = 0; row < kPerPage; ++row) {
                int i = first + row;
                if (i >= static_cast<int>(bands.size())) break;
                auto& b = bands[i];
                float y = top - row * 27.f;
                auto at = [&](float x) { return CCPoint(m_c.x + x * m_s, y); };

                // color: tap for the next color
                auto sw = CCSprite::create("square02b_001.png");
                sw->setScale(20.f / std::max(1.f, sw->getContentSize().width));
                sw->setColor(rgb(b.color));
                auto swb = CCMenuItemSpriteExtra::create(sw, this, menu_selector(BandsPopup::onColor));
                swb->setTag(i);
                swb->setPosition(at(-228.f));
                m_rowMenu->addChild(swb);

                input(m_rows, 64.f, at(-183.f), numText(b.lo), "0123456789.", 6, [i](std::string const& s) {
                    auto& v = Cfg::get().bands;
                    if (i >= static_cast<int>(v.size()) || s.empty()) return;
                    v[i].lo = std::max(0.f, std::strtof(s.c_str(), nullptr));
                    Cfg::get().save();
                });
                text("-", at(-153.f), 0.4f, kText, m_rows, 0.5f);
                input(m_rows, 64.f, at(-123.f), numText(b.hi), "0123456789.", 6, [i](std::string const& s) {
                    auto& v = Cfg::get().bands;
                    if (i >= static_cast<int>(v.size()) || s.empty()) return;
                    v[i].hi = std::max(0.f, std::strtof(s.c_str(), nullptr));
                    Cfg::get().save();
                });
                input(m_rows, 150.f, at(-40.f), b.name, kLabelChars, 12, [i](std::string const& s) {
                    auto& v = Cfg::get().bands;
                    if (i >= static_cast<int>(v.size())) return;
                    v[i].name = s;
                    Cfg::get().save();
                });

                // sound 1..9 (or none): tap for the next one, it plays right away
                std::string snd = b.sound > 0 ? "S" + std::to_string(b.sound) : std::string("--");
                button(m_rowMenu, snd.c_str(), at(40.f), menu_selector(BandsPopup::onSound), "GJ_button_04.png",
                       36, i);

                auto t = CCMenuItemToggler::createWithStandardSprites(this, menu_selector(BandsPopup::onOn), 0.45f);
                t->toggle(b.on);
                t->setTag(i);
                t->setPosition(at(85.f));
                m_rowMenu->addChild(t);

                for (int d : {-1, 1}) {
                    auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
                    arrow->setScale(0.32f);
                    arrow->setRotation(d < 0 ? 90.f : -90.f);       // left arrow turned: up / down
                    auto mb = CCMenuItemSpriteExtra::create(
                        arrow, this, d < 0 ? menu_selector(BandsPopup::onUp) : menu_selector(BandsPopup::onDown));
                    mb->setTag(i);
                    mb->setPosition(at(d < 0 ? 122.f : 150.f));
                    m_rowMenu->addChild(mb);
                }

                auto del = CCSprite::createWithSpriteFrameName("GJ_closeBtn_001.png");
                del->setScale(0.4f);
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
        void onReset(CCObject*) {
            createQuickPopup("Reset bands", "Back to the 9 CBF bands (0-1, 1-2 ... 10+)?", "No", "Yes",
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

    private:
        // the sidebar holds the 6 tab buttons in 2 columns x 3 rows, so each button can be big and easy to tap
        static constexpr float H = 300.f, SIDE = 150.f;
        float W = 600.f;                   // set from the screen width in setup()
        CCNode* m_content = nullptr;
        CCMenu* m_contentMenu = nullptr;
        std::vector<CCMenuItemSpriteExtra*> m_tabBtns;
        std::vector<BoolRef> m_bools;
        std::vector<SliderRef> m_sliders;
        CCLabelBMFont* m_status = nullptr;
        CCLabelBMFont* m_summary = nullptr;
        CCLabelBMFont* m_nameLabel = nullptr;
        CCLabelBMFont* m_cardName = nullptr;
        CCLabelBMFont* m_cardSub = nullptr;
        CCMenuItemToggler* m_radios[3] = {nullptr, nullptr, nullptr};
        CCMenuItemSpriteExtra* m_dec[3] = {nullptr, nullptr, nullptr};   // decimals buttons (counter settings)
        int m_tab = Counter;
        float m_y = 0.f;
        float m_step = 30.f;               // row height (smaller on tabs with many rows)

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
            W = std::clamp(win.width - 16.f, 500.f, 640.f);
            auto origin = ccp(win.width / 2 - W / 2, win.height / 2 - H / 2);

            auto panel = CCScale9Sprite::create("square02b_001.png");
            panel->setContentSize({W, H});
            panel->setColor(kPanel);
            panel->setOpacity(245);
            panel->setPosition(ccp(win.width / 2, win.height / 2));
            m_mainLayer->addChild(panel);

            auto side = CCScale9Sprite::create("square02b_001.png");
            side->setContentSize({SIDE, H - 12.f});
            side->setColor(kSide);
            side->setOpacity(255);
            side->setPosition(origin + ccp(SIDE / 2 + 6.f, H / 2));
            m_mainLayer->addChild(side);

            // sidebar tab buttons: big icons (64 px) with their name under them, 2 columns x 3 rows
            for (int i = 0; i < TabCount; ++i) {
                float cx = 6.f + (i % 2 == 0 ? SIDE * 0.25f + 2.f : SIDE * 0.75f - 2.f);
                float cy = H - 62.f - (i / 2) * 88.f;
                auto icon = modSprite(kTabIcons[i]);
                icon->setScale(0.5f);
                auto btn = CCMenuItemSpriteExtra::create(icon, this, menu_selector(ToolkitMenu::onTab));
                btn->setTag(i);
                btn->setPosition(origin + ccp(cx, cy));
                m_buttonMenu->addChild(btn);
                m_tabBtns.push_back(btn);
                auto name = CCLabelBMFont::create(kTabNames[i], "bigFont.fnt");
                name->setScale(0.22f);
                name->setColor(kMuted);
                name->setPosition(origin + ccp(cx, cy - 40.f));
                m_mainLayer->addChild(name, 6);
            }

            // close
            auto x = CCSprite::createWithSpriteFrameName("GJ_closeBtn_001.png");
            x->setScale(0.6f);
            auto close = CCMenuItemSpriteExtra::create(x, this, menu_selector(ToolkitMenu::onClose));
            close->setPosition(origin + ccp(W - 16.f, H - 16.f));
            m_buttonMenu->addChild(close);

            // the version shows which build is really installed (check it after every GitHub build)
            std::string titleText = "GD Toolkit " + Mod::get()->getVersion().toVString();
            auto title = CCLabelBMFont::create(titleText.c_str(), "goldFont.fnt");
            title->setScale(0.6f);
            title->setPosition(ccp(win.width / 2 + SIDE / 2, origin.y + H - 16.f));
            m_mainLayer->addChild(title, 6);

            m_content = CCNode::create();
            m_content->setPosition(origin + ccp(SIDE + 26.f, H - 40.f));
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

        // ---------- layout helpers ----------
        CCLabelBMFont* text(std::string const& s, float x, float y, float scale, ccColor3B col, CCNode* parent, float anchorX = 0.f) {
            auto l = CCLabelBMFont::create(s.c_str(), "bigFont.fnt");
            l->setScale(scale);
            l->setColor(col);
            l->setAnchorPoint({anchorX, 0.5f});
            l->setPosition({x, y});
            parent->addChild(l);
            return l;
        }

        float contentW() const { return std::max(320.f, W - SIDE - 56.f); }

        void addToggle(char const* label, bool& ref, bool restart = false) {
            text(label, 0.f, m_y, 0.38f, kText, m_content);
            auto t = CCMenuItemToggler::createWithStandardSprites(this, menu_selector(ToolkitMenu::onToggle), 0.55f);
            t->toggle(ref);
            t->setTag(static_cast<int>(m_bools.size()));
            t->setPosition({contentW(), m_y});
            m_contentMenu->addChild(t);
            m_bools.push_back({&ref, restart});
            m_y -= m_step;
        }

        // editable = a small text box next to the slider where the exact value can be typed
        void addSlider(char const* label, float* f, int* i, float lo, float hi, char const* fmt, bool editable = false,
                       bool noMax = false) {
            text(label, 0.f, m_y, 0.38f, kText, m_content);
            auto sl = Slider::create(this, menu_selector(ToolkitMenu::onSlider), 0.55f);
            float cur = f ? *f : static_cast<float>(*i);
            sl->setValue(std::clamp((cur - lo) / (hi - lo), 0.f, 1.f));
            sl->setPosition({contentW() - (editable ? 100.f : 78.f), m_y});
            size_t idx = m_sliders.size();
            sl->getThumb()->setTag(static_cast<int>(idx));
            m_content->addChild(sl);
            char buf[32];
            std::snprintf(buf, sizeof buf, fmt, cur);
            CCLabelBMFont* val = nullptr;
            TextInput* input = nullptr;
            if (editable) {
                input = TextInput::create(60.f, "");
                input->setScale(0.75f);
                input->setPosition({contentW() - 12.f, m_y});
                input->setFilter("0123456789.");
                input->setMaxCharCount(noMax ? 9 : 7);
                input->setString(buf);
                input->setCallback([this, idx](std::string const& s) { onTyped(idx, s); });
                m_content->addChild(input, 4);
            } else {
                val = text(buf, contentW() + 10.f, m_y, 0.32f, kAccent, m_content, 1.f);
            }
            m_sliders.push_back({f, i, lo, hi, val, input, sl, fmt, noMax});
            m_y -= m_step;
        }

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

        CCMenuItemSpriteExtra* addButton(char const* caption, float x, float y, SEL_MenuHandler cb, char const* tex, int width = 70) {
            auto spr = ButtonSprite::create(caption, width, true, "bigFont.fnt", tex, 24.f, 0.5f);
            auto b = CCMenuItemSpriteExtra::create(spr, this, cb);
            b->setPosition({x, y});
            m_contentMenu->addChild(b);
            return b;
        }

        // ---------- tabs ----------
        void rebuild() {
            m_content->removeAllChildrenWithCleanup(true);
            m_bools.clear();
            m_sliders.clear();
            m_status = m_summary = m_nameLabel = m_cardName = m_cardSub = nullptr;
            for (auto& r : m_radios) r = nullptr;
            for (auto& d : m_dec) d = nullptr;
            m_scrollInner = nullptr;
            m_scrollMenu = nullptr;
            m_scrollY = m_scrollMax = 0.f;
            m_dragging = false;
            m_step = 30.f;
            m_contentMenu = CCMenu::create();
            m_contentMenu->setPosition({0.f, 0.f});
            m_content->addChild(m_contentMenu, 2);

            for (int i = 0; i < TabCount; ++i) {
                auto spr = static_cast<CCSprite*>(m_tabBtns[i]->getNormalImage());
                spr->setColor(i == m_tab ? kAccent : kMuted);
            }
            auto tabTitle = CCLabelBMFont::create(kTabNames[m_tab], "goldFont.fnt");
            tabTitle->setScale(0.55f);
            tabTitle->setAnchorPoint({0.f, 0.5f});
            m_content->addChild(tabTitle);
            m_y = -30.f;

            auto& c = Cfg::get();
            switch (m_tab) {
                case Cheats:
                    m_step = 23.f;
                    addToggle("Noclip", c.noclip);
                    addToggle("Auto Safe Mode", c.safeMode);
                    addToggle("Speedhack", c.speedhack);
                    addSlider("Speed", &c.speed, nullptr, 0.01f, 10.f, "%.2f", true);
                    addToggle("Physical TPS (240+)", c.tpsBypass);
                    // drag up to 2000, or type any number (no upper limit)
                    addSlider("TPS (type: no limit)", &c.tps, nullptr, 240.f, 2000.f, "%.0f", true, true);
                    addToggle("Show TPS", c.showTps);
                    addToggle("Autoclicker", c.autoclicker);
                    addSlider("CPS (clicks / s)", &c.cps, nullptr, 1.f, 60.f, "%.1f", true);
                    addToggle("Unlock all icons + colors", c.unlockIcons);
                    break;
                case Hitbox:
                    // QOLMod look: thin outlines (0.35), no fill, trail of 480 ticks - also in the level editor
                    m_step = 23.f;
                    addToggle("Show hitboxes (also in editor)", c.hitboxes);
                    addToggle("Player hitbox", c.playerHitbox);
                    addToggle("Hitbox trail", c.hitboxTrail);
                    addToggle("Hitborders (NaN style)", c.hitborders);
                    addToggle("Fill hitboxes", c.hitboxFill);
                    // the trail gets one box per physics tick: at a higher TPS it is smoother, as long in time
                    addSlider("Trail length (ticks at 240 TPS)", nullptr, &c.trailTicks, 10.f, 2000.f, "%.0f");
                    addSlider("Trail opacity", &c.trailAlpha, nullptr, 0.05f, 1.f, "%.2f");
                    addSlider("Fill opacity", &c.boxFillAlpha, nullptr, 0.f, 1.f, "%.2f");
                    addSlider("Line width", &c.hitLine, nullptr, 0.1f, 2.f, "%.2f");
                    addSlider("Hitborder width", &c.hitBorder, nullptr, 0.5f, 4.f, "%.1f");
                    break;
                case Path:
                    addToggle("Pathfinder (experimental)", c.pathfinder);
                    addSlider("Length", nullptr, &c.pathLen, 10, 300, "%.0f");
                    text("green = hold   red = release", 0.f, m_y - 2.f, 0.3f, kMuted, m_content);
                    break;
                case Display:
                    addToggle("Show CPS (top right)", c.showCps);
                    addToggle("Layout mode", c.layoutMode);
                    addToggle("Practice music sync", c.practiceSync);
                    addToggle("Counter overlay", c.counterOverlay);
                    addToggle("Window + Hz (bottom right)", c.counterHud);
                    addToggle("Window cue sound", c.counterSfx);
                    addSlider("Menu button size", &c.btnScale, nullptr, 0.3f, 1.2f, "%.2f");
                    text("drag the round button to move it", 0.f, m_y - 2.f, 0.3f, kMuted, m_content);
                    break;
                case Replay: buildReplay(); break;
                case Counter: buildCounter(); break;
                default: break;
            }
            tick(0.f);
        }

        // Replay tab: same layout as a bot menu - mode, replay picker, ignore inputs, file buttons.
        void buildReplay() {
            float cw = contentW();
            char const* names[3] = {"Disabled", "Record", "Playback"};
            float xs[3] = {2.f, 108.f, 214.f};
            for (int i = 0; i < 3; ++i) {
                auto t = CCMenuItemToggler::createWithStandardSprites(this, menu_selector(ToolkitMenu::onMode), 0.55f);
                t->setTag(i);
                t->setPosition({xs[i] + 12.f, m_y});
                m_contentMenu->addChild(t);
                m_radios[i] = t;
                text(names[i], xs[i] + 30.f, m_y, 0.36f, kText, m_content);
            }
            m_y -= 30.f;

            text("Replays", 0.f, m_y, 0.38f, kText, m_content);
            auto left = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
            left->setScale(0.5f);
            auto lb = CCMenuItemSpriteExtra::create(left, this, menu_selector(ToolkitMenu::onPrev));
            lb->setPosition({cw - 178.f, m_y});
            m_contentMenu->addChild(lb);
            auto right = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
            right->setScale(0.5f);
            right->setFlipX(true);
            auto rb = CCMenuItemSpriteExtra::create(right, this, menu_selector(ToolkitMenu::onNext));
            rb->setPosition({cw - 12.f, m_y});
            m_contentMenu->addChild(rb);
            m_nameLabel = text("", cw - 95.f, m_y, 0.32f, kAccent, m_content, 0.5f);
            m_y -= 30.f;

            addToggle("Ignore Inputs", Cfg::get().ignoreInputs);

            float bx = cw / 2.f;
            char const* tex = "GJ_button_04.png";
            addButton("New", bx, m_y, menu_selector(ToolkitMenu::onNew), tex, 230);
            m_y -= 28.f;
            addButton("Save", bx, m_y, menu_selector(ToolkitMenu::onSave), tex, 230);
            m_y -= 28.f;
            addButton("Load", bx, m_y, menu_selector(ToolkitMenu::onLoad), tex, 230);
            m_y -= 28.f;
            addButton("Delete", bx, m_y, menu_selector(ToolkitMenu::onDelete), tex, 230);
            m_y -= 28.f;
            addButton("Open Replays Folder", bx, m_y, menu_selector(ToolkitMenu::onFolder), tex, 230);
        }

        // Window counter tab - it scrolls (drag it, or the mouse wheel). At the top, in the order you use it:
        //   1 Record (play the level)   2 Count   (Stop)
        // then the replay card, the switches, Bands / Copy Info / My Sounds, status and results. Scroll down for
        // the counter settings: decimals, the TPS frames are counted at, multi-press labels.
        // (v1.10.1 used Geode's ScrollLayer here and the whole tab came out empty. Now the tab moves its own
        // node up and down and hides what is outside the visible part - nothing can disappear any more.)
        void buildCounter() {
            float cw = contentW();
            // everything of the tab is built into "inner", in the same place as before; scrolling moves it up
            auto inner = CCNode::create();
            m_content->addChild(inner, 3);
            CCNode* outer = m_content;
            m_content = inner;
            m_contentMenu = CCMenu::create();
            m_contentMenu->setPosition({0.f, 0.f});
            inner->addChild(m_contentMenu, 2);

            buildCounterTop(cw);
            buildCounterSettings(cw);

            m_scrollInner = inner;
            m_scrollMenu = m_contentMenu;
            m_scrollY = 0.f;
            m_scrollMax = std::max(0.f, -m_y - (kViewTop - kViewBottom()) + 4.f);
            m_content = outer;
            m_contentMenu = CCMenu::create();       // the arrows on the right, outside the moving part
            m_contentMenu->setPosition({0.f, 0.f});
            m_content->addChild(m_contentMenu, 6);
            if (m_scrollMax > 0.f) {
                for (int d : {1, -1}) {
                    auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
                    arrow->setScale(0.38f);
                    arrow->setRotation(d > 0 ? 90.f : -90.f);     // up / down
                    auto b = CCMenuItemSpriteExtra::create(arrow, this, menu_selector(ToolkitMenu::onScrollArrow));
                    b->setTag(d);
                    b->setPosition({cw + 22.f, d > 0 ? kViewTop - 12.f : kViewBottom() + 12.f});
                    m_contentMenu->addChild(b);
                }
                text("scroll", cw + 22.f, (kViewTop + kViewBottom()) / 2.f, 0.2f, kMuted, m_content, 0.5f)
                    ->setRotation(-90.f);
            }
            clipScroll();
        }

        // ---------- scrolling of the Window counter tab ----------
        // the mouse wheel (in a level and in the editor), dragging (finger / mouse) or the arrows on the right
        static constexpr float kViewTop = -14.f;          // visible part, in the tab's coordinates
        float kViewBottom() const { return -(H - 46.f); }
        CCNode* m_scrollInner = nullptr;
        CCMenu* m_scrollMenu = nullptr;
        float m_scrollY = 0.f, m_scrollMax = 0.f, m_lastTouchY = 0.f;
        bool m_dragging = false;

        void scrollBy(float dy) {
            if (!m_scrollInner) return;
            float v = std::clamp(m_scrollY + dy, 0.f, m_scrollMax);
            if (v == m_scrollY) return;
            m_scrollY = v;
            m_scrollInner->setPositionY(m_scrollY);
            clipScroll();
        }
        // only what is inside the visible part is shown (and can be tapped)
        void clipScroll() {
            if (!m_scrollInner) return;
            float top = kViewTop + 6.f, bottom = kViewBottom() - 2.f;
            auto clip = [&](CCNode* n) {
                float y = n->getPositionY() + m_scrollY;
                n->setVisible(y <= top && y >= bottom);
            };
            for (auto n : CCArrayExt<CCNode*>(m_scrollInner->getChildren())) {
                if (n == m_scrollMenu) continue;
                clip(n);
            }
            if (m_scrollMenu)
                for (auto n : CCArrayExt<CCNode*>(m_scrollMenu->getChildren())) clip(n);
        }
        void onScrollArrow(CCObject* s) { scrollBy(static_cast<CCNode*>(s)->getTag() > 0 ? -60.f : 60.f); }

        bool ccTouchBegan(CCTouch* t, CCEvent* e) override {
            m_dragging = false;
            if (m_scrollInner && m_scrollMax > 0.f) {
                auto p = m_content->convertToNodeSpace(t->getLocation());
                if (p.x > -12.f && p.x < contentW() + 20.f && p.y < kViewTop && p.y > kViewBottom()) {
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

    public:
        // Mouse wheel: turn it down and the Window counter tab goes down (to the Counter Settings), up goes back
        // up. It comes straight to the menu (in a level and in the editor) and, in the editor, also through the
        // editor hook - one wheel step is used only once per frame. Like Geode's own scroll lists: y > 0 = down.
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
        unsigned m_wheelFrame = 0;
    public:

    private:

        void buildCounterTop(float cw) {
            text("1. Record (practice mode = whole level)   2. Count", 0.f, m_y + 2.f, 0.24f, kMuted, m_content);
            m_y -= 22.f;
            addButton("Record", cw / 6.f, m_y, menu_selector(ToolkitMenu::onRecord), "GJ_button_02.png", 96);
            addButton("Count", cw / 2.f, m_y, menu_selector(ToolkitMenu::onCount), "GJ_button_01.png", 96);
            addButton("Stop", cw * 5.f / 6.f, m_y, menu_selector(ToolkitMenu::onCancel), "GJ_button_06.png", 96);
            m_y -= 36.f;

            // replay card: which replay is counted, and Change to pick another one
            auto card = CCScale9Sprite::create("square02b_001.png");
            card->setContentSize({cw + 16.f, 36.f});
            card->setColor({34, 39, 52});
            card->setOpacity(255);
            card->setPosition({cw / 2.f, m_y});
            m_content->addChild(card, 1);
            m_cardName = text("", 0.f, m_y + 7.f, 0.36f, {255, 255, 255}, m_content);
            m_cardSub = text("", 0.f, m_y - 8.f, 0.24f, kMuted, m_content);
            m_cardName->setZOrder(3);
            m_cardSub->setZOrder(3);
            addButton("Change", cw - 26.f, m_y, menu_selector(ToolkitMenu::onChange), "GJ_button_04.png", 56);
            m_y -= 32.f;

            m_step = 20.f;               // switches close together (the settings are further down the scroll)
            addToggle("Show Rings (circles with the window)", Cfg::get().counterOverlay);
            addToggle("Show Results List", Cfg::get().counterList);
            // CBF Count: every edge is measured with the input placed BETWEEN two frames (like Click Between
            // Frames), to 1/1024 frame - a few extra runs per click. Off: whole frames only; windows counted with
            // it show without decimals right away (switch it on again and the decimals are back)
            addToggle("CBF Count (off = whole frames)", Cfg::get().preciseCount);
            // Count every click: 25+ frame windows (free inputs) get a "25+" ring too - nothing is skipped
            addToggle("Count every click (25+ too)", Cfg::get().showFree);

            // the band list (colors, names, sounds, ranges), Copy Info, your own sounds
            addButton("Bands", cw / 6.f, m_y, menu_selector(ToolkitMenu::onBands), "GJ_button_01.png", 100);
            addButton("Copy Info", cw / 2.f, m_y, menu_selector(ToolkitMenu::onCopy), "GJ_button_04.png", 100);
            addButton("My Sounds", cw * 5.f / 6.f, m_y, menu_selector(ToolkitMenu::onSounds), "GJ_button_04.png", 100);
            m_y -= 24.f;

            m_status = text("", 0.f, m_y, 0.28f, kAccent, m_content);
            m_summary = text("", 0.f, m_y - 11.f, 0.24f, kText, m_content);
            m_summary->setAnchorPoint({0.f, 1.f});
            m_y -= 62.f;                  // room for the results summary (4 lines)
        }

        // ---------- counter settings (scroll down in the Window counter tab) ----------
        int* decRef(int k) {
            auto& c = Cfg::get();
            return k == 0 ? &c.decFrames : k == 1 ? &c.decMs : &c.decHz;
        }

        TextInput* addInput(float x, float y, float width, std::string const& value, char const* filter, int maxChars,
                            std::function<void(std::string const&)> cb) {
            auto in = TextInput::create(width, "");
            in->setScale(0.62f);
            in->setPosition({x, y});
            in->setFilter(filter);
            in->setMaxCharCount(maxChars);
            in->setString(value);
            in->setCallback(std::move(cb));
            m_content->addChild(in, 4);
            return in;
        }

        void buildCounterSettings(float cw) {
            auto& c = Cfg::get();
            auto head = CCLabelBMFont::create("Counter Settings", "goldFont.fnt");
            head->setScale(0.5f);
            head->setAnchorPoint({0.f, 0.5f});
            head->setPosition({0.f, m_y});
            m_content->addChild(head);
            m_y -= 26.f;
            m_step = 24.f;

            char const* decNames[3] = {"Frame decimals (0-2)", "ms decimals (0-2)", "Hz decimals (0-2)"};
            for (int k = 0; k < 3; ++k) {
                text(decNames[k], 0.f, m_y, 0.34f, kText, m_content);
                m_dec[k] = addButton(std::to_string(std::clamp(*decRef(k), 0, 2)).c_str(), cw - 10.f, m_y,
                                     menu_selector(ToolkitMenu::onDecimals), "GJ_button_04.png", 40);
                m_dec[k]->setTag(k);
                m_y -= m_step;
            }

            text("Frames counted at TPS (0 = 240)", 0.f, m_y, 0.34f, kText, m_content);
            addInput(cw - 18.f, m_y, 90.f, std::to_string(c.frameTps), "0123456789", 9, [](std::string const& s) {
                Cfg::get().frameTps = std::clamp(std::atoi(s.c_str()), 0, 999999999);
                Cfg::get().save();
            });
            m_y -= m_step;

            addToggle("Multi-press labels (same frame)", c.multiOn);

            text("Multi-press gap (frames, 0 = same frame)", 0.f, m_y, 0.34f, kText, m_content);
            addInput(cw - 18.f, m_y, 90.f, std::to_string(c.multiGap), "0123456789", 2, [](std::string const& s) {
                Cfg::get().multiGap = std::clamp(std::atoi(s.c_str()), 0, 24);
                Cfg::get().save();
            });
            m_y -= m_step;

            // the labels for 2 .. 10 presses together, three per row
            float colW = (cw + 10.f) / 3.f;
            for (int n = 2; n <= 10; ++n) {
                int col = (n - 2) % 3;
                float x = col * colW;
                text(std::to_string(n) + ":", x + 18.f, m_y, 0.34f, kAccent, m_content, 1.f);
                auto ref = c.multiLabelRef(n);
                addInput(x + 62.f, m_y, 120.f, ref ? *ref : std::string(), kLabelChars, 10, [n](std::string const& s) {
                    if (auto r = Cfg::get().multiLabelRef(n)) *r = s;
                    Cfg::get().save();
                });
                if (col == 2) m_y -= m_step;
            }
            text("Labels show above the ring and bottom right (the game font has no Korean letters)", 0.f, m_y,
                 0.22f, kMuted, m_content);
            m_y -= 14.f;
        }

        void onDecimals(CCObject* s) {
            int k = static_cast<CCNode*>(s)->getTag();
            if (k < 0 || k > 2 || !m_dec[k]) return;
            int* v = decRef(k);
            *v = (std::clamp(*v, 0, 2) + 1) % 3;
            Cfg::get().save();
            if (auto spr = static_cast<ButtonSprite*>(m_dec[k]->getNormalImage()))
                spr->setString(std::to_string(*v).c_str());
        }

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
            counter::setMode(counter::Mode::Record);
            note("Resume - the level restarts and your run is recorded");
            tick(0.f);
        }

        void tick(float) {
            if (m_status) m_status->setString(counter::statusText().c_str());
            if (m_summary) m_summary->setString(counter::summaryText().c_str());
            if (m_cardName) {
                auto n = counter::currentName();
                if (n.size() > 22) n = n.substr(0, 20) + "..";
                m_cardName->setString(n.c_str());
            }
            if (m_cardSub) m_cardSub->setString(counter::macroInfo().c_str());
            if (m_nameLabel) {
                auto n = counter::currentName();
                if (n.size() > 18) n = n.substr(0, 16) + "..";
                m_nameLabel->setString(n.c_str());
            }
            for (int i = 0; i < 3; ++i) {
                if (m_radios[i]) m_radios[i]->toggle(static_cast<int>(counter::mode()) == i);
            }
        }

        // ---------- actions ----------
        void onMode(CCObject* s) {
            counter::setMode(static_cast<counter::Mode>(static_cast<CCNode*>(s)->getTag()));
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

// the mouse wheel while the menu is open (the editor hook forwards it): scrolls the Window counter tab
void wheel(float y) {
    if (g_open && ToolkitMenu::s_current) ToolkitMenu::s_current->wheel(y);
}

} // namespace kt::ui
