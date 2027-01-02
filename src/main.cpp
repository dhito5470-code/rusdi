
#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/Notification.hpp>
#include <algorithm>
#include <string>
#include <vector>
#include <map>
#include <functional>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace geode::prelude;

struct Note {
    double start;
    double end;
    int lane;
};

#include "macro.hpp"
#include "loader.hpp"

// "macro-name" holds the choice: empty = built-in, "*" = the picked file,
// anything else = a file in the macro folder
inline std::string pickedFile() {
    return std::string(
        Mod::get()->getSettingValue<asp::fs::Path>("macro-file").string()
    );
}

// Picking a new file in the settings switches to it
inline std::string currentMacro() {
    auto picked = pickedFile();

    if (picked != Mod::get()->getSavedValue<std::string>("last-picked")) {
        Mod::get()->setSavedValue<std::string>("last-picked", picked);
        Mod::get()->setSavedValue<std::string>(
            "macro-name", std::string(picked.empty() ? "" : "*")
        );
    }

    return Mod::get()->getSavedValue<std::string>("macro-name");
}

// Layout
constexpr float MARGIN = 20.f;
constexpr float WIDTH = 40.f;
constexpr float GAP = 6.f;

constexpr float HIT_Y = 55.f;
constexpr float TRAVEL = 205.f; // how far notes fall to the arrows

constexpr double LOOKAHEAD = 1.5;

// Notes at least this long (seconds) get a hold tail
constexpr double HOLD_MIN = 0.2;

// Timing windows (seconds either side of the note)
constexpr double SICK = 0.045;
constexpr double GOOD = 0.090;
constexpr double BAD = 0.135;
constexpr double SHIT = 0.180;

// Seconds each of the 4 note splash frames stays up
constexpr float SPLASH_FRAME = 0.05f;

constexpr int DUAL_PORTAL_ID = 286;

// Watches every touch without taking it away from the game
class TouchCatcher : public CCLayer {
public:
    std::function<void(int, bool, bool)> onTouch; // id, down, left half

    static TouchCatcher* create() {
        auto ret = new TouchCatcher();
        if (ret->init()) {
            ret->autorelease();
            ret->setTouchEnabled(true);
            return ret;
        }
        delete ret;
        return nullptr;
    }

    void registerWithTouchDispatcher() override {
        CCDirector::sharedDirector()->getTouchDispatcher()
            ->addTargetedDelegate(this, -500, false);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        float half = CCDirector::sharedDirector()->getWinSize().width / 2.f;
        if (onTouch)
            onTouch(touch->getID(), true, touch->getLocation().x < half);
        return true;
    }

    void ccTouchEnded(CCTouch* touch, CCEvent*) override {
        if (onTouch)
            onTouch(touch->getID(), false, false);
    }

    void ccTouchCancelled(CCTouch* touch, CCEvent* event) override {
        this->ccTouchEnded(touch, event);
    }
};

struct Splash {
    int lane;
    float time;
};

class $modify(HighwayLayer, PlayLayer) {
    struct Fields {
        CCNode* root = nullptr;
        CCNode* rating = nullptr;

        std::vector<Note> raw;   // as loaded from the macro
        std::vector<Note> notes; // as shown on this level
        std::vector<char> state; // 0 waiting, 1 hit, 2 missed
        std::vector<Splash> splashes;
        std::string path;
        bool loaded = false;

        bool scanned = false;
        bool dual = false;
        bool twoPlayer = false;
        bool showSecond = false;
        bool split = false; // right half = player 1, left half = player 2

        std::map<int, bool> touches; // touch id -> began on the left half
        int holding[2] = { -1, -1 }; // note hit by the current press

        // one entry per player
        float laneX[2] = { 0.f, 0.f };
        float laneY[2] = { HIT_Y, HIT_Y };
        float direction[2] = { 1.f, 1.f }; // 1: notes fall, -1: they rise

        // cube tracking
        float anchorY[2] = { HIT_Y, HIT_Y };
        float inAir[2] = { 0.f, 0.f };
        bool tracking[2] = { false, false };
        float trackX[2] = { 0.f, 0.f };
        float airTime = 0.f;
        float shake = 0.f;  // seconds of landing shake left
        float clock = 0.f;
    };

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects))
            return false;

        m_fields->root = CCNode::create();
        m_uiLayer->addChild(m_fields->root, 100);

        auto catcher = TouchCatcher::create();
        catcher->onTouch = [this](int id, bool down, bool left) {
            this->handleTouch(id, down, left);
        };
        m_uiLayer->addChild(catcher);

        return true;
    }

    bool notesActive() {
        if (m_isTestMode)
            return false;

        auto wanted = geode::utils::string::toLower(
            Mod::get()->getSettingValue<std::string>("level-name")
        );

        return wanted.empty() || wanted == geode::utils::string::toLower(
            std::string(m_level->m_levelName)
        );
    }

    // Does anything in this level use a second player?
    void scanLevel() {
        auto f = m_fields.self();
        f->scanned = true;
        f->twoPlayer = m_levelSettings->m_twoPlayerMode;
        f->dual = f->twoPlayer || m_levelSettings->m_startDual;

        for (auto object : CCArrayExt<GameObject*>(m_objects)) {
            if (object->m_objectID == DUAL_PORTAL_ID)
                f->dual = true;
        }
    }

    // Skip everything already behind us (after a restart or macro change)
    void resetNotes() {
        auto f = m_fields.self();
        double now = m_gameState.m_levelTime;

        f->state.assign(f->notes.size(), 0);
        for (size_t i = 0; i < f->notes.size(); i++) {
            if (f->notes[i].start < now - SHIT)
                f->state[i] = 2;
        }
        f->holding[0] = f->holding[1] = -1;
        f->splashes.clear();
    }

    void buildNotes() {
        auto f = m_fields.self();
        f->notes = f->raw;

        bool hasFirst = false;
        for (auto const& n : f->notes) {
            if (n.lane == 0)
                hasFirst = true;
        }

        // Some bots save everything as player 2: move it to player 1
        if (!f->showSecond || (!f->twoPlayer && !hasFirst)) {
            std::vector<Note> merged;
            for (auto n : f->notes) {
                n.lane = 0;
                // the same press recorded for both players counts once
                if (!merged.empty() && std::abs(merged.back().start - n.start) < 0.02)
                    continue;
                merged.push_back(n);
            }
            f->notes = merged;
        }

        // two arrows always means separate halves of the screen
        f->split = f->showSecond;
    }

    void reloadIfChanged() {
        auto f = m_fields.self();
        auto name = currentMacro();
        bool showSecond =
            f->dual || !Mod::get()->getSettingValue<bool>("hide-second-player");
        auto key = name + "|" + pickedFile() + (showSecond ? "|2" : "|1");

        if (f->loaded && key == f->path)
            return;

        f->loaded = true;
        f->path = key;
        f->showSecond = showSecond;

        if (name.empty()) {
            f->raw.assign(std::begin(MACRO), std::end(MACRO));
        }
        else {
            f->raw = loadMacro(
                name == "*" ? pickedFile() : macroFolder() + "/" + name
            );
            if (f->raw.empty()) {
                Notification::create(
                    "Could not read that macro", NotificationIcon::Error
                )->show();
            }
        }

        buildNotes();
        resetNotes();
    }

    CCSprite* drawSprite(char const* file, float x, float y, float width = WIDTH) {
        auto spr = CCSprite::create(file);
        if (!spr)
            return nullptr;

        spr->setScale(width / spr->getContentSize().width);
        spr->setPosition({ x, y });
        spr->setOpacity(static_cast<unsigned char>(
            Mod::get()->getSettingValue<int64_t>("opacity") * 255 / 100
        ));
        m_fields->root->addChild(spr);
        return spr;
    }

    float highwayWidth() {
        return m_fields->showSecond ? 2.f * WIDTH + GAP : WIDTH;
    }

    bool cubeBehind() {
        return Mod::get()->getSettingValue<std::string>("cube-position") == "Behind";
    }

    float cubeDistance() {
        return static_cast<float>(
            Mod::get()->getSettingValue<int64_t>("cube-distance")
        );
    }

    // Keeps a lane near a cube, on the side picked in the
    // settings, following a softened version of it
    void trackCube(int lane, PlayerObject* player, float offsetX, float dt) {
        auto f = m_fields.self();
        if (!player || !player->getParent())
            return;

        auto win = CCDirector::sharedDirector()->getWinSize();
        auto cube = player->getParent()->convertToWorldSpace(player->getPosition());

        // The anchor is the height of the surface the cube runs on. It
        // also catches up during long flights (ship, wave, and so on).
        f->inAir[lane] = player->m_isOnGround ? 0.f : f->inAir[lane] + dt;
        if (!f->tracking[lane])
            f->anchorY[lane] = cube.y;
        if (player->m_isOnGround || f->inAir[lane] > 1.f)
            f->anchorY[lane] += (cube.y - f->anchorY[lane]) * std::min(1.f, dt * 5.f);

        if (player->m_isGoingLeft)
            offsetX = -offsetX;

        float follow =
            Mod::get()->getSettingValue<int64_t>("jump-follow") / 100.f;

        float x = std::clamp(
            cube.x + offsetX, MARGIN + WIDTH / 2.f, win.width - MARGIN - WIDTH / 2.f
        );
        float y = std::clamp(
            f->anchorY[lane] + (cube.y - f->anchorY[lane]) * follow,
            WIDTH / 2.f, win.height - WIDTH / 2.f
        );

        float t = f->tracking[lane] ? std::min(1.f, dt * 12.f) : 1.f;
        if (!f->tracking[lane])
            f->trackX[lane] = x;
        f->trackX[lane] += (x - f->trackX[lane]) * t;
        f->laneX[lane] = f->trackX[lane];
        f->laneY[lane] += (y - f->laneY[lane]) * t;
        f->tracking[lane] = true;
    }

    // Where each arrow goes this frame
    void updatePosition(float dt) {
        auto f = m_fields.self();
        auto win = CCDirector::sharedDirector()->getWinSize();
        auto side = Mod::get()->getSettingValue<std::string>("note-side");
        auto dualMode = Mod::get()->getSettingValue<std::string>("dual-mode");

        // the dual setting only counts while two cubes are on screen
        bool dual = m_gameState.m_isDualMode && f->showSecond;
        if (!dual)
            dualMode = "Same";

        f->direction[0] = f->direction[1] = 1.f;

        if (dualMode == "Track Both") {
            // blue stays left of green, matching the screen halves
            float near = cubeDistance();
            float far = near + WIDTH + GAP;
            trackCube(0, m_player1, cubeBehind() ? -near : far, dt);
            trackCube(1, m_player2, cubeBehind() ? -far : near, dt);

            // an arrow near the top gets its notes from below
            for (int lane = 0; lane < 2; lane++) {
                if (f->laneY[lane] > win.height * 0.55f)
                    f->direction[lane] = -1.f;
            }
            return;
        }

        float width = highwayWidth();
        float left = win.width - MARGIN - width;
        float y = HIT_Y;

        if (dualMode == "Middle") {
            left = (win.width - width) / 2.f;
            y = win.height * 0.42f;
        }
        else if (side == "Left") {
            left = MARGIN;
        }
        else if (side == "Center") {
            left = (win.width - width) / 2.f;
        }
        else if (side == "Custom") {
            float px = Mod::get()->getSettingValue<int64_t>("arrow-x") / 100.f;
            float py = Mod::get()->getSettingValue<int64_t>("arrow-y") / 100.f;
            left = (win.width - width) * px;
            y = WIDTH / 2.f + (win.height - WIDTH) * py;
        }

        // Player 2 is on the left, player 1 on the right
        float second = f->showSecond ? WIDTH + GAP : 0.f;

        if (dualMode == "Same" && side == "Cube") {
            float offset = cubeBehind() ? -(cubeDistance() + second) : cubeDistance();
            trackCube(0, m_player1, offset, dt);
            f->laneX[1] = f->laneX[0];
            f->laneX[0] += second;
            f->laneY[1] = f->laneY[0];
            return;
        }

        f->tracking[0] = f->tracking[1] = false;
        f->laneX[0] = left + second + WIDTH / 2.f;
        f->laneX[1] = left + WIDTH / 2.f;
        f->laneY[0] = f->laneY[1] = y;
    }

    // Gentle floating, plus a jolt when the player lands
    void updateShake(float dt) {
        auto f = m_fields.self();
        f->clock += dt;

        if (m_player1->m_isOnGround) {
            if (f->airTime > 0.15f)
                f->shake = 0.25f;
            f->airTime = 0.f;
        }
        else {
            f->airTime += dt;
        }

        float x = 0.f;
        float y = 0.f;

        if (Mod::get()->getSettingValue<bool>("idle-float"))
            y += std::sin(f->clock * 2.5f) * 1.5f;

        if (f->shake > 0.f) {
            f->shake -= dt;
            if (Mod::get()->getSettingValue<bool>("landing-shake")) {
                float power = std::max(0.f, f->shake) / 0.25f * 4.f;
                x += std::sin(f->clock * 90.f) * power * 0.5f;
                y += std::cos(f->clock * 70.f) * power;
            }
        }

        f->root->setPosition({ x, y });
    }


    void showRating(char const* file) {
        auto f = m_fields.self();

        if (f->rating) {
            f->rating->removeFromParent();
            f->rating = nullptr;
        }

        auto spr = CCSprite::create(file);
        if (!spr)
            return;

        float winWidth = CCDirector::sharedDirector()->getWinSize().width;
        float first = f->laneX[0];
        float other = f->showSecond ? f->laneX[1] : first;
        float x = first < winWidth / 2.f
            ? std::max(first, other) + 75.f
            : std::min(first, other) - 75.f;

        float scale = 80.f / spr->getContentSize().width;
        spr->setScale(scale * 1.3f);
        spr->setPosition({ x, std::min(f->laneY[0] + 85.f, 260.f) });
        spr->runAction(CCScaleTo::create(0.1f, scale));
        spr->runAction(CCSequence::create(
            CCDelayTime::create(0.4f),
            CCFadeOut::create(0.2f),
            nullptr
        ));

        // separate node so the per-frame redraw doesn't wipe it
        m_uiLayer->addChild(spr, 101);
        f->rating = spr;
    }

    int laneOfTouch(bool leftHalf) {
        return (m_fields->split && leftHalf) ? 1 : 0;
    }

    bool isHeld(int lane) {
        for (auto const& touch : m_fields->touches) {
            if (laneOfTouch(touch.second) == lane)
                return true;
        }
        return false;
    }

    void handleTouch(int id, bool down, bool leftHalf) {
        auto f = m_fields.self();

        if (down) {
            if (m_isPaused)
                return;
            f->touches[id] = leftHalf;
            press(laneOfTouch(leftHalf));
            return;
        }

        auto found = f->touches.find(id);
        if (found == f->touches.end())
            return;

        int lane = laneOfTouch(found->second);
        f->touches.erase(found);
        if (!isHeld(lane))
            f->holding[lane] = -1;
    }

    void press(int lane) {
        auto f = m_fields.self();
        f->holding[lane] = -1;

        if (!Mod::get()->getSettingValue<bool>("enabled") || !notesActive())
            return;

        double now = m_gameState.m_levelTime;
        int best = -1;
        double bestDiff = SHIT;

        for (size_t i = 0; i < f->notes.size(); i++) {
            auto const& n = f->notes[i];
            if (n.lane != lane || f->state[i] != 0)
                continue;

            double diff = std::abs(n.start - now);
            if (diff <= bestDiff) {
                best = static_cast<int>(i);
                bestDiff = diff;
            }
        }

        if (best < 0)
            return;

        f->state[best] = 1;
        f->holding[lane] = best;

        if (bestDiff <= GOOD)
            f->splashes.push_back({ lane, 0.f });

        showRating(
            bestDiff <= SICK ? "sick.png"_spr :
            bestDiff <= GOOD ? "good.png"_spr :
            bestDiff <= BAD ? "bad.png"_spr : "shit.png"_spr
        );
    }

    // Arrows swell on each beat, then settle
    float beatScale() {
        if (!Mod::get()->getSettingValue<bool>("beat-bounce"))
            return 1.f;

        double beats = m_gameState.m_levelTime
            * Mod::get()->getSettingValue<double>("bpm") / 60.0;
        float rest = 1.f - static_cast<float>(beats - std::floor(beats));
        return 1.f + 0.18f * rest * rest * rest;
    }

    void drawReceptor(int lane, float pulse) {
        bool held = isHeld(lane);
        bool hit = m_fields->holding[lane] >= 0;

        char const* file = lane == 0
            ? (!held ? "receptor_idle.png"_spr :
               hit ? "receptor_hit_note.png"_spr : "receptor_hit_empty.png"_spr)
            : (!held ? "p2_receptor_idle.png"_spr :
               hit ? "p2_receptor_hit_note.png"_spr : "p2_receptor_hit_empty.png"_spr);

        drawSprite(file, m_fields->laneX[lane], m_fields->laneY[lane], held ? WIDTH * 0.9f : WIDTH * pulse);
    }

    void drawSplashes(float dt) {
        auto& splashes = m_fields->splashes;

        for (size_t i = 0; i < splashes.size();) {
            splashes[i].time += dt;
            int frame = static_cast<int>(splashes[i].time / SPLASH_FRAME);
            if (frame > 3) {
                splashes.erase(splashes.begin() + i);
                continue;
            }

            int lane = splashes[i].lane;
            float x = m_fields->laneX[lane];
            float y = m_fields->laneY[lane];
            float size = WIDTH * 2.3f;

            if (lane == 0) {
                drawSprite(
                    frame == 0 ? "splash_p1_0.png"_spr :
                    frame == 1 ? "splash_p1_1.png"_spr :
                    frame == 2 ? "splash_p1_2.png"_spr : "splash_p1_3.png"_spr,
                    x, y, size
                );
            }
            else {
                drawSprite(
                    frame == 0 ? "splash_p2_0.png"_spr :
                    frame == 1 ? "splash_p2_1.png"_spr :
                    frame == 2 ? "splash_p2_2.png"_spr : "splash_p2_3.png"_spr,
                    x, y, size
                );
            }
            i++;
        }
    }

    void resetLevel() {
        PlayLayer::resetLevel();

        resetNotes();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        auto f = m_fields.self();

        if (!f->root)
            return;

        // Switched off: clear everything this mod has on screen
        if (!Mod::get()->getSettingValue<bool>("enabled")) {
            f->root->removeAllChildren();
            f->splashes.clear();
            if (f->rating) {
                f->rating->removeFromParent();
                f->rating = nullptr;
            }
            f->loaded = false; // reload and skip past notes when back on
            return;
        }

        if (!f->scanned)
            scanLevel();

        reloadIfChanged();
        f->root->removeAllChildren();

        updatePosition(dt);
        updateShake(dt);

        double now = m_gameState.m_levelTime;
        float scale = TRAVEL / static_cast<float>(LOOKAHEAD);
        float pulse = beatScale();

        drawReceptor(0, pulse);
        if (f->showSecond)
            drawReceptor(1, pulse);

        if (!notesActive())
            return;

        bool missed = false;

        for (size_t i = 0; i < f->notes.size(); i++) {
            auto const& n = f->notes[i];

            if (f->state[i] == 0 && now > n.start + SHIT) {
                f->state[i] = 2;
                missed = true;
            }

            bool hold = n.end - n.start >= HOLD_MIN;
            bool hit = f->state[i] == 1;

            if (n.start > now + LOOKAHEAD)
                continue;
            if (hold ? n.end < now : (hit || now > n.start + SHIT))
                continue;

            bool second = n.lane == 1;
            float x = f->laneX[n.lane];
            float hitY = f->laneY[n.lane];
            float dir = f->direction[n.lane];

            // distance still to travel to the arrow
            float ahead = static_cast<float>(n.start - now) * scale;
            if (hit)
                ahead = std::max(ahead, 0.f);
            float y = hitY + dir * ahead;

            if (hold) {
                float end = std::min(
                    static_cast<float>(n.end - now) * scale, TRAVEL
                );

                if (end > ahead) {
                    CCPoint anchor = { 0.5f, dir > 0.f ? 0.f : 1.f };
                    char const* bodyFile =
                        second ? "p2_hold_body.png"_spr : "hold_body.png"_spr;
                    if (auto body = drawSprite(bodyFile, x, y)) {
                        body->setScaleX(body->getScaleX() * 0.55f);
                        body->setScaleY((end - ahead) / body->getContentSize().height);
                        body->setAnchorPoint(anchor);
                    }
                    char const* capFile =
                        second ? "p2_hold_end.png"_spr : "hold_end.png"_spr;
                    if (auto cap = drawSprite(capFile, x, hitY + dir * end)) {
                        cap->setScale(cap->getScale() * 0.55f);
                        cap->setFlipY(dir < 0.f);
                        cap->setAnchorPoint(anchor);
                    }
                }
            }

            char const* noteFile = second ? "p2_note.png"_spr : "note.png"_spr;
            drawSprite(noteFile, x, y);
        }

        drawSplashes(dt);

        if (missed && !m_player1->m_isDead)
            showRating("shit.png"_spr);
    }
};

// Pause menu button so the macro can be changed in game
class $modify(MacroPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        // Our own menu, on the right side of the pause screen
        auto winSize = CCDirector::sharedDirector()->getWinSize();
        auto menu = CCMenu::create();
        menu->setPosition({ winSize.width - 65.f, winSize.height / 2.f });
        this->addChild(menu, 100);

        auto macroSprite = ButtonSprite::create("Macro");
        macroSprite->setScale(0.6f);
        auto macroButton = CCMenuItemSpriteExtra::create(
            macroSprite, this, menu_selector(MacroPauseLayer::onMacro)
        );
        macroButton->setPosition({ 0.f, -4.f });
        menu->addChild(macroButton);

        auto pickSprite = ButtonSprite::create("Pick");
        pickSprite->setScale(0.6f);
        auto pickButton = CCMenuItemSpriteExtra::create(
            pickSprite, this, menu_selector(MacroPauseLayer::onPick)
        );
        pickButton->setPosition({ 0.f, -38.f });
        menu->addChild(pickButton);

        auto toggle = CCMenuItemSpriteExtra::create(
            toggleSprite(), this, menu_selector(MacroPauseLayer::onToggle)
        );
        toggle->setPosition({ 0.f, 30.f });
        menu->addChild(toggle);
    }

    ButtonSprite* toggleSprite() {
        bool on = Mod::get()->getSettingValue<bool>("enabled");
        auto sprite = ButtonSprite::create(on ? "Mod: ON" : "Mod: OFF");
        sprite->setScale(0.6f);
        return sprite;
    }

    void onToggle(CCObject* sender) {
        bool on = Mod::get()->getSettingValue<bool>("enabled");
        Mod::get()->setSettingValue<bool>("enabled", !on);
        static_cast<CCMenuItemSpriteExtra*>(sender)->setNormalImage(toggleSprite());
    }

    void onPick(CCObject*) {
        openSettingsPopup(Mod::get());
    }

    // Each tap moves to the next macro in the folder, then back to built-in
    void onMacro(CCObject*) {
        auto current = currentMacro();
        auto files = listMacros();

        if (!pickedFile().empty())
            files.insert(files.begin(), "*");

        if (files.empty()) {
            Mod::get()->setSavedValue<std::string>("macro-name", std::string());
            FLAlertLayer::create(
                "No macros yet",
                "Put .gdr, .gdr2, .json or .txt files in:\n" + macroFolder(),
                "OK"
            )->show();
            return;
        }

        auto found = std::find(files.begin(), files.end(), current);

        std::string next;
        if (current.empty())
            next = files.front();
        else if (found != files.end() && found + 1 != files.end())
            next = *(found + 1);

        Mod::get()->setSavedValue<std::string>("macro-name", next);

        std::string label =
            next.empty() ? "built-in" : next == "*" ? "picked file" : next;

        Notification::create(
            "Macro: " + label, NotificationIcon::Success
        )->show();
    }
};
