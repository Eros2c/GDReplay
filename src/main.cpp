#include <Geode/Geode.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#ifdef GEODE_IS_DESKTOP
    #include <Geode/modify/CCEGLView.hpp>
#endif

#include "Renderer.hpp"

using namespace geode::prelude;

// ------------------------------------------------------------------ Render button

static char const* renderLabel(bool on) { return on ? "Render: ON" : "Render: OFF"; }
static char const* renderTexture(bool on) { return on ? "GJ_button_01.png" : "GJ_button_06.png"; }

static CCMenuItemSpriteExtra* makeRenderButton(CCObject* target, SEL_MenuHandler cb) {
    bool on = Renderer::get().armed;
    auto spr = ButtonSprite::create(renderLabel(on), 100, true, "goldFont.fnt", renderTexture(on), 30.f, .7f);
    auto btn = CCMenuItemSpriteExtra::create(spr, target, cb);
    btn->setID("render-button"_spr);
    return btn;
}

static void toggleRender(CCObject* sender) {
    auto& r = Renderer::get();
    r.armed = !r.armed;

    auto spr = static_cast<ButtonSprite*>(static_cast<CCMenuItemSpriteExtra*>(sender)->getNormalImage());
    spr->setString(renderLabel(r.armed));
    spr->updateBGImage(renderTexture(r.armed));

    Notification::create(
        r.armed ? "GDReplay armed: start the level to record" : "GDReplay disarmed",
        r.armed ? NotificationIcon::Success : NotificationIcon::Info
    )->show();
}

class $modify(GDRInfoLayer, LevelInfoLayer) {
    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;

        auto win = CCDirector::get()->getWinSize();
        auto menu = CCMenu::create();
        menu->addChild(makeRenderButton(this, menu_selector(GDRInfoLayer::onRender)));
        menu->setPosition({ win.width - 70.f, win.height - 22.f });
        this->addChild(menu);
        return true;
    }
    void onRender(CCObject* s) { toggleRender(s); }
};

class $modify(GDRPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto win = CCDirector::get()->getWinSize();
        auto menu = CCMenu::create();
        menu->addChild(makeRenderButton(this, menu_selector(GDRPauseLayer::onRender)));
        menu->setPosition({ win.width - 70.f, 30.f });
        this->addChild(menu);
    }
    void onRender(CCObject* s) { toggleRender(s); }
};

// ------------------------------------------------------------------ PlayLayer

static void setGameUIHidden(PlayLayer* pl, bool hidden) {
    if (pl->m_uiLayer) pl->m_uiLayer->setVisible(!hidden);
    for (auto id : { "progress-bar", "percentage-label" }) {
        if (auto n = pl->getChildByID(id)) n->setVisible(!hidden);
    }
}

class $modify(GDRPlayLayer, PlayLayer) {
    void resetLevel() {
        PlayLayer::resetLevel();

        auto& r = Renderer::get();
        if (!r.armed) return;

        // Which song file belongs to this level (for the audio step; ignored on Android).
        std::filesystem::path song;
        if (m_level->m_songID) {
            song = std::string(MusicDownloadManager::sharedState()->pathForSong(m_level->m_songID));
        } else {
            auto name = LevelTools::getAudioFileName(m_level->m_audioTrack);
            song = std::string(CCFileUtils::sharedFileUtils()->fullPathForFilename(name.c_str(), false));
        }
        float offset = m_levelSettings ? m_levelSettings->m_songOffset : 0.f;

        // Every (re)start of the level begins a fresh recording, so deaths are discarded.
        if (r.start(m_level, song, offset) && Mod::get()->getSettingValue<bool>("hide-ui")) {
            setGameUIHidden(this, true);
        }
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        Renderer::get().onLevelComplete();
    }

    void onQuit() {
        Renderer::get().stop(true);
        PlayLayer::onQuit();
    }
};

// ------------------------------------------------------------------ Fixed timestep
// While recording, every rendered frame advances the game by exactly 1/fps seconds,
// so the video is smooth no matter how slow the render is.

class $modify(GDRScheduler, CCScheduler) {
    void update(float dt) {
        auto& r = Renderer::get();
        if (r.isRecording()) dt = 1.f / static_cast<float>(r.fps());
        CCScheduler::update(dt);
    }
};

// ------------------------------------------------------------------ Hide overlays (+ mobile capture)
// While a frame is drawn, everything in the scene that isn't the PlayLayer (Geode notifications,
// nodes added by other mods, the pause menu) plus the end-level screen is hidden.
//
// Desktop: the frame is read in CCEGLView::swapBuffers (below), which happens inside drawScene.
// Mobile : the platform swaps after drawScene returns, so the frame is read right here.

class $modify(GDRDirector, CCDirector) {
    void drawScene() {
        auto& r = Renderer::get();
        if (!r.isRecording()) return CCDirector::drawScene();

        std::vector<Ref<CCNode>> hidden;
        auto scene = this->getRunningScene();
        if (Mod::get()->getSettingValue<bool>("hide-ui") && scene && scene->getChildrenCount() > 0) {
            for (auto child : CCArrayExt<CCNode*>(scene->getChildren())) {
                if (!child->isVisible()) continue;

                if (auto pl = typeinfo_cast<PlayLayer*>(child)) {
                    if (pl->getChildrenCount() == 0) continue;
                    for (auto inner : CCArrayExt<CCNode*>(pl->getChildren())) {
                        if (inner->isVisible() &&
                            (typeinfo_cast<EndLevelLayer*>(inner) || typeinfo_cast<PauseLayer*>(inner))) {
                            inner->setVisible(false);
                            hidden.push_back(inner);
                        }
                    }
                } else {
                    child->setVisible(false);
                    hidden.push_back(child);
                }
            }
        }

        CCDirector::drawScene();

#ifdef GEODE_IS_MOBILE
        r.captureFrame();
#endif

        for (auto& n : hidden) n->setVisible(true);
    }
};

// ------------------------------------------------------------------ Desktop frame capture
// Runs BEFORE the swap and before overlay mods (ImGui-style menus such as GDH, Eclipse,
// Prism, QOLMod) draw on top, so those menus never reach the video.

#ifdef GEODE_IS_DESKTOP
class $modify(GDRView, CCEGLView) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("cocos2d::CCEGLView::swapBuffers", Priority::First);
    }

    void swapBuffers() {
        Renderer::get().captureFrame();
        CCEGLView::swapBuffers();
    }
};
#endif
