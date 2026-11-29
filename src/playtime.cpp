#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>

#include <algorithm>
#include <string>

using namespace geode::prelude;

namespace {
double s_attemptSeconds = 0.0;
double s_levelSeconds = 0.0;
double s_totalSeconds = 0.0;

double s_fpsElapsed = 0.0;
int s_fpsFrames = 0;
int s_gameFps = 0;

std::string s_levelTimeKey = "playtime-level-unknown";
bool s_trackingLevel = false;
bool s_totalLoaded = false;

std::string formatPlaytime(double seconds) {
    int total = std::max(0, static_cast<int>(seconds));
    int hours = total / 3600;
    int minutes = (total / 60) % 60;
    int secs = total % 60;

    if (hours > 0) {
        return fmt::format("{}:{:02}:{:02}", hours, minutes, secs);
    }
    return fmt::format("{}:{:02}", total / 60, secs);
}

void savePlaytime() {
    auto mod = Mod::get();
    mod->setSavedValue<int>("playtime-total", static_cast<int>(s_totalSeconds));
    if (s_trackingLevel) {
        mod->setSavedValue<int>(
            s_levelTimeKey,
            static_cast<int>(s_levelSeconds)
        );
    }
}

void beginLevelTracking(GJGameLevel* level) {
    if (!s_totalLoaded) {
        s_totalSeconds = static_cast<double>(
            Mod::get()->getSavedValue<int>("playtime-total", 0)
        );
        s_totalLoaded = true;
    }

    if (!level) {
        s_trackingLevel = false;
        return;
    }

    s_attemptSeconds = 0.0;
    s_levelTimeKey = "playtime-level-" + std::to_string(level->m_levelID);
    s_levelSeconds = static_cast<double>(
        Mod::get()->getSavedValue<int>(s_levelTimeKey, 0)
    );

    s_fpsElapsed = 0.0;
    s_fpsFrames = 0;
    s_gameFps = 0;
    s_trackingLevel = true;
}
} // namespace

class $modify(RenderLiteStatsPlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) {
            return false;
        }

        beginLevelTracking(level);
        return true;
    }

    void update(float dt) {
        PlayLayer::update(dt);

        if (!s_trackingLevel || dt <= 0.0f) {
            return;
        }

        s_attemptSeconds += dt;
        s_levelSeconds += dt;
        s_totalSeconds += dt;

        // A lightweight game-update FPS estimate, refreshed twice per second.
        s_fpsFrames++;
        s_fpsElapsed += dt;
        if (s_fpsElapsed >= 0.5) {
            s_gameFps = static_cast<int>(
                static_cast<double>(s_fpsFrames) / s_fpsElapsed + 0.5
            );
            s_fpsFrames = 0;
            s_fpsElapsed = 0.0;
        }

        // Save periodically so a crash does not lose the entire session.
        static double saveTimer = 0.0;
        saveTimer += dt;
        if (saveTimer >= 30.0) {
            savePlaytime();
            saveTimer = 0.0;
        }
    }

    void resetLevel() {
        s_attemptSeconds = 0.0;
        PlayLayer::resetLevel();
    }

    void levelComplete() {
        savePlaytime();
        PlayLayer::levelComplete();
    }

    void onQuit() {
        savePlaytime();
        s_trackingLevel = false;
        PlayLayer::onQuit();
    }
};

class $modify(RenderLiteStatsPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto mod = Mod::get();
        bool showFps = mod->getSettingValue<bool>("performance-monitor");
        bool showTimes = mod->getSettingValue<bool>("session-statistics");
        if (!showFps && !showTimes) {
            return;
        }

        std::string text;
        if (showFps) {
            text = fmt::format("Game FPS: {}", s_gameFps);
        }

        if (showTimes && s_trackingLevel) {
            if (!text.empty()) {
                text += "\n";
            }
            text += fmt::format("This attempt: {}", formatPlaytime(s_attemptSeconds));
            text += fmt::format("\nThis level: {}", formatPlaytime(s_levelSeconds));
            text += fmt::format("\nTotal played: {}", formatPlaytime(s_totalSeconds));
        }

        auto label = CCLabelBMFont::create(text.c_str(), "chatFont.fnt");
        if (!label) {
            return;
        }

        label->setAnchorPoint({0.0f, 0.0f});
        label->setPosition({18.0f, 18.0f});
        label->setScale(0.42f);
        label->setOpacity(220);
        label->setID("renderlite-pause-stats"_spr);
        this->addChild(label, 100);
    }
};
