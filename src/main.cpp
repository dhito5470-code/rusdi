
#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <algorithm>
#include <string>

using namespace geode::prelude;

struct Note {
    double start;
    double end;
    int lane;
};

#include "macro.hpp"

// Layout
constexpr float RIGHT_MARGIN = 20.f;
constexpr float WIDTH = 30.f;
constexpr float GAP = 4.f;

constexpr float HIT_Y = 50.f;
constexpr float TOP_Y = 250.f;

constexpr double LOOKAHEAD = 1.5;

class $modify(HighwayLayer, PlayLayer) {
    struct Fields {
        CCDrawNode* draw = nullptr;
        int open[2] = { -1, -1 };
    };

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects))
            return false;

        m_fields->draw = CCDrawNode::create();
        m_uiLayer->addChild(m_fields->draw, 100);

        return true;
    }

    void onInput(bool down, int lane) {
        if (lane < 0 || lane > 1)
            return;

        m_fields->open[lane] = down ? 0 : -1;
    }

    void resetLevel() {
        m_fields->open[0] = -1;
        m_fields->open[1] = -1;

        PlayLayer::resetLevel();
    }

    void box(float x, float y0, float y1, ccColor4F color) {
        CCPoint pts[4] = {
            { x, y0 },
            { x + WIDTH, y0 },
            { x + WIDTH, y1 },
            { x, y1 }
        };

        m_fields->draw->drawPolygon(
            pts,
            4,
            color,
            0.f,
            color
        );
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        auto f = m_fields.self();

        if (!f->draw)
            return;

        f->draw->clear();

        // Calculate right-side highway position
        auto winSize =
            CCDirector::sharedDirector()->getWinSize();

        float highwayLeft =
            winSize.width - RIGHT_MARGIN
            - (2.f * WIDTH + GAP);

        double now = m_gameState.m_levelTime;

        float scale =
            (TOP_Y - HIT_Y) /
            static_cast<float>(LOOKAHEAD);

        // Draw lanes and hit indicators
        for (int lane = 0; lane < 2; lane++) {
            float x =
                highwayLeft + lane * (WIDTH + GAP);

            box(
                x,
                HIT_Y,
                TOP_Y,
                { 0.f, 0.f, 0.f, 0.35f }
            );

            bool held = f->open[lane] >= 0;

            box(
                x,
                HIT_Y - 6.f,
                HIT_Y,
                held
                    ? ccColor4F{ 1.f, 1.f, 0.2f, 1.f }
                    : ccColor4F{ 1.f, 1.f, 1.f, 0.6f }
            );
        }

        // Only display on the selected level
        if (
            m_isTestMode ||
            geode::utils::string::toLower(
                std::string(m_level->m_levelName)
            ) != "ispywithmylittleeye"
        ) {
            return;
        }

        // Draw falling notes
        for (auto const& n : MACRO) {
            if (
                n.end < now ||
                n.start > now + LOOKAHEAD
            ) {
                continue;
            }

            float y0 =
                HIT_Y +
                static_cast<float>(
                    std::max(n.start - now, 0.0)
                ) * scale;

            float y1 =
                HIT_Y +
                static_cast<float>(n.end - now) * scale;

            y1 = std::min(
                std::max(y1, y0 + 4.f),
                TOP_Y
            );

            box(
                highwayLeft + n.lane * (WIDTH + GAP),
                y0,
                y1,
                n.lane == 0
                    ? ccColor4F{ 0.2f, 0.8f, 1.f, 0.9f }
                    : ccColor4F{ 1.f, 0.35f, 0.7f, 0.9f }
            );
        }
    }
};

class $modify(GJBaseGameLayer) {
    void handleButton(
        bool down,
        int button,
        bool isPlayer1
    ) {
        GJBaseGameLayer::handleButton(
            down,
            button,
            isPlayer1
        );

        auto play = PlayLayer::get();

        if (
            button == 1 &&
            play &&
            static_cast<GJBaseGameLayer*>(play) == this
        ) {
            static_cast<HighwayLayer*>(play)->onInput(
                down,
                isPlayer1 ? 0 : 1
            );
        }
    }
};
