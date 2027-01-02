
#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/Notification.hpp>
#include <algorithm>
#include <string>
#include <vector>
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
constexpr float RIGHT_MARGIN = 20.f;
constexpr float WIDTH = 40.f;
constexpr float GAP = 6.f;

constexpr float HIT_Y = 55.f;
constexpr float TOP_Y = 260.f;

constexpr double LOOKAHEAD = 1.5;

// Notes at least this long (seconds) get a hold tail
constexpr double HOLD_MIN = 0.2;

// Timing windows (seconds either side of the note)
constexpr double SICK = 0.045;
constexpr double GOOD = 0.090;
constexpr double BAD = 0.135;
constexpr double SHIT = 0.180;

class $modify(HighwayLayer, PlayLayer) {
    struct Fields {
        CCNode* root = nullptr;
        CCNode* rating = nullptr;
        std::vector<Note> notes;
        std::vector<char> state; // 0 waiting, 1 hit, 2 missed
        std::string path;
        bool loaded = false;
        bool held[2] = { false, false };
        int holding[2] = { -1, -1 }; // note hit by the current press
    };

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects))
            return false;

        m_fields->root = CCNode::create();
        m_uiLayer->addChild(m_fields->root, 100);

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
    }

    void reloadIfChanged() {
        auto f = m_fields.self();
        auto name = currentMacro();
        auto key = name + "|" + pickedFile();

        if (f->loaded && key == f->path)
            return;

        f->loaded = true;
        f->path = key;

        if (name.empty()) {
            f->notes.assign(std::begin(MACRO), std::end(MACRO));
        }
        else {
            f->notes = loadMacro(
                name == "*" ? pickedFile() : macroFolder() + "/" + name
            );
            if (f->notes.empty()) {
                Notification::create(
                    "Could not read that macro", NotificationIcon::Error
                )->show();
            }
        }

        resetNotes();
    }

    CCSprite* drawSprite(char const* file, float x, float y) {
        auto spr = CCSprite::create(file);
        if (!spr)
            return nullptr;

        spr->setScale(WIDTH / spr->getContentSize().width);
        spr->setPosition({ x, y });
        m_fields->root->addChild(spr);
        return spr;
    }

    float laneX(int lane) {
        float winWidth = CCDirector::sharedDirector()->getWinSize().width;
        return winWidth - RIGHT_MARGIN - (2.f * WIDTH + GAP)
            + lane * (WIDTH + GAP) + WIDTH / 2.f;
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

        float scale = 80.f / spr->getContentSize().width;
        spr->setScale(scale * 1.3f);
        spr->setPosition({ laneX(0) - 75.f, 140.f });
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

    void onInput(bool down, int lane) {
        auto f = m_fields.self();

        if (lane < 0 || lane > 1)
            return;

        // The hook and the check in postUpdate can both report one press
        if (f->held[lane] == down)
            return;

        f->held[lane] = down;
        f->holding[lane] = -1;

        if (!down || !notesActive())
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

        showRating(
            bestDiff <= SICK ? "sick.png"_spr :
            bestDiff <= GOOD ? "good.png"_spr :
            bestDiff <= BAD ? "bad.png"_spr : "shit.png"_spr
        );
    }

    void resetLevel() {
        PlayLayer::resetLevel();

        m_fields->held[0] = m_fields->held[1] = false;
        resetNotes();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        auto f = m_fields.self();

        if (!f->root)
            return;

        reloadIfChanged();
        f->root->removeAllChildren();

        double now = m_gameState.m_levelTime;
        float scale = (TOP_Y - HIT_Y) / static_cast<float>(LOOKAHEAD);

        // Also read the buttons from the players themselves, in case the
        // handleButton hook does not run on this device
        onInput(m_player1->m_holdingButtons[1], 0);
        if (m_levelSettings->m_twoPlayerMode)
            onInput(m_player2->m_holdingButtons[1], 1);

        // Receptors
        for (int lane = 0; lane < 2; lane++) {
            drawSprite(
                !f->held[lane] ? "receptor_idle.png"_spr :
                f->holding[lane] >= 0 ? "receptor_hit_note.png"_spr :
                "receptor_hit_empty.png"_spr,
                laneX(lane), HIT_Y
            );
        }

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

            float x = laneX(n.lane);
            float y = HIT_Y + static_cast<float>(n.start - now) * scale;
            if (hit)
                y = std::max(y, HIT_Y);

            if (hold) {
                float tail = std::min(
                    HIT_Y + static_cast<float>(n.end - now) * scale,
                    TOP_Y
                );

                if (tail > y) {
                    if (auto body = drawSprite("hold_body.png"_spr, x, y)) {
                        body->setScaleX(body->getScaleX() * 0.55f);
                        body->setScaleY((tail - y) / body->getContentSize().height);
                        body->setAnchorPoint({ 0.5f, 0.f });
                    }
                    if (auto cap = drawSprite("hold_end.png"_spr, x, tail)) {
                        cap->setScale(cap->getScale() * 0.55f);
                        cap->setAnchorPoint({ 0.5f, 0.f });
                    }
                }
            }

            drawSprite("note.png"_spr, x, y);
        }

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
        macroButton->setPosition({ 0.f, 12.f });
        menu->addChild(macroButton);

        auto pickSprite = ButtonSprite::create("Pick");
        pickSprite->setScale(0.6f);
        auto pickButton = CCMenuItemSpriteExtra::create(
            pickSprite, this, menu_selector(MacroPauseLayer::onPick)
        );
        pickButton->setPosition({ 0.f, -22.f });
        menu->addChild(pickButton);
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
                "Put .gdr2, .json or .txt files in:\n" + macroFolder(),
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
