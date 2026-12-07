#include "Renderer.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>

using namespace geode::prelude;
namespace fs = std::filesystem;

Renderer& Renderer::get() {
    static Renderer instance;
    return instance;
}

static std::string sanitize(std::string s) {
    for (auto& c : s) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')) c = '_';
    }
    if (s.empty()) s = "level";
    return s;
}

static void toast(std::string msg, NotificationIcon icon) {
    Loader::get()->queueInMainThread([msg = std::move(msg), icon] {
        Notification::create(msg, icon)->show();
    });
}

// ---------------------------------------------------------------- start

bool Renderer::start(GJGameLevel* level, fs::path const& song, float songOffset) {
    stop(false);

    auto mod = Mod::get();
    m_fps = static_cast<int>(mod->getSettingValue<int64_t>("fps"));

    // The area the game actually drew into (excludes letterbox bars).
    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    m_vpX = vp[0];
    m_vpY = vp[1];
    m_w = vp[2] & ~1;
    m_h = vp[3] & ~1;
    if (m_w < 16 || m_h < 16) return false;

    int ow = static_cast<int>(mod->getSettingValue<int64_t>("width"));
    int oh = static_cast<int>(mod->getSettingValue<int64_t>("height"));
    if (ow <= 0) ow = m_w;
    if (oh <= 0) oh = m_h;
    ow &= ~1;
    oh &= ~1;
#ifdef GEODE_IS_ANDROID
    // Hardware encoders on Android are happiest with 16-aligned sizes.
    ow = std::max(16, ow & ~15);
    oh = std::max(16, oh & ~15);
#endif

    // Mod::getSaveDir() returns an asp::fs::Path in Geode 6, so go through UTF-8.
    auto custom = mod->getSettingValue<std::string>("output-dir");
    fs::path outDir = custom.empty()
        ? (pathFromUtf8(mod->getSaveDir().string()) / "renders")
        : pathFromUtf8(custom);
    std::error_code ec;
    fs::create_directories(outDir, ec);

    std::time_t t = std::time(nullptr);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", std::localtime(&t));

    EncoderConfig cfg;
    cfg.srcW = m_w;
    cfg.srcH = m_h;
    cfg.outW = ow;
    cfg.outH = oh;
    cfg.fps = m_fps;
    cfg.out = outDir / fmt::format("{}_{}.mp4", sanitize(level->m_levelName), stamp);
    cfg.song = mod->getSettingValue<bool>("include-audio") ? song : fs::path();
    cfg.songOffset = songOffset;
    cfg.logDir = outDir;

    auto enc = Encoder::create();
    std::string error;
    if (!enc || !enc->begin(cfg, error)) {
        toast("GDReplay: " + (error.empty() ? std::string("could not start encoder") : error), NotificationIcon::Error);
        return false;
    }
    m_enc = std::move(enc);

    m_failed = false;
    m_closing = false;
    m_completed = false;
    m_frames = 0;
    m_endFrames = 0;
    m_queue.clear();
    m_last.clear();
    m_recording = true;
    m_writer = std::thread(&Renderer::writerLoop, this);
    return true;
}

// ---------------------------------------------------------------- capture

void Renderer::captureFrame() {
    if (!m_recording) return;

    if (m_failed) {
        stop(false);
        toast("GDReplay: the encoder stopped unexpectedly.", NotificationIcon::Error);
        return;
    }

    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);

    std::vector<uint8_t> px;
    if ((vp[2] & ~1) == m_w && (vp[3] & ~1) == m_h) {
        px.resize(static_cast<size_t>(m_w) * m_h * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        // RGBA + UNSIGNED_BYTE is the one combination every desktop GL and mobile GLES supports.
        glReadPixels(m_vpX, m_vpY, m_w, m_h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        m_last = px;
    } else if (!m_last.empty()) {
        px = m_last; // window was resized mid-render: repeat the last good frame
    } else {
        return;
    }

    {
        std::unique_lock lk(m_mtx);
        m_cv.wait(lk, [&] { return m_queue.size() < 4 || m_failed; });
        m_queue.push_back(std::move(px));
    }
    m_cv.notify_all();
    ++m_frames;

    if (m_completed && ++m_endFrames >= m_endLimit) {
        stop(true);
    }
}

void Renderer::writerLoop() {
    while (true) {
        std::vector<uint8_t> frame;
        {
            std::unique_lock lk(m_mtx);
            m_cv.wait(lk, [&] { return !m_queue.empty() || m_closing; });
            if (m_queue.empty()) break;
            frame = std::move(m_queue.front());
            m_queue.pop_front();
        }
        m_cv.notify_all();

        if (!m_enc->write(frame.data(), frame.size())) {
            m_failed = true;
            m_cv.notify_all();
            return;
        }
    }
}

void Renderer::onLevelComplete() {
    if (!m_recording) return;
    auto delay = Mod::get()->getSettingValue<double>("end-delay");
    m_endLimit = static_cast<int>(delay * m_fps);
    m_completed = true;
}

// ---------------------------------------------------------------- finish

void Renderer::stop(bool save) {
    if (!m_recording) return;
    m_recording = false;

    {
        std::lock_guard lk(m_mtx);
        m_closing = true;
        if (!save) m_queue.clear();
    }
    m_cv.notify_all();
    if (m_writer.joinable()) m_writer.join();

    // Finishing (flushing, muxing audio, ...) can take a while: do it off the game thread.
    std::shared_ptr<Encoder> enc = std::move(m_enc);
    bool keep = save && m_frames >= 2;
    std::thread([enc, keep, wanted = save] {
        auto res = enc->finish(keep);
        if (wanted) {
            if (res.ok) {
                toast("GDReplay: saved " + pathToUtf8(res.file.filename()), NotificationIcon::Success);
            } else if (!res.message.empty()) {
                toast("GDReplay: " + res.message, NotificationIcon::Error);
            }
        }
    }).detach();
}
