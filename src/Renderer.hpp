#pragma once
#include "Encoder.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

// Captures frames from the OpenGL back buffer and hands them to a platform Encoder.
class Renderer {
public:
    static Renderer& get();

    // Toggled by the "Render" button. When true, the next level run is recorded.
    bool armed = false;

    bool isRecording() const { return m_recording; }
    int fps() const { return m_fps; }

    bool start(GJGameLevel* level, std::filesystem::path const& song, float songOffset);
    void captureFrame();
    void onLevelComplete();
    void stop(bool save);

private:
    void writerLoop();

    std::atomic_bool m_recording = false;
    std::atomic_bool m_failed = false;
    bool m_closing = false;
    bool m_completed = false;

    int m_fps = 60;
    int m_vpX = 0, m_vpY = 0, m_w = 0, m_h = 0;
    int m_endFrames = 0, m_endLimit = 0;
    int m_frames = 0;

    std::unique_ptr<Encoder> m_enc;

    std::thread m_writer;
    std::mutex m_mtx;
    std::condition_variable m_cv;
    std::deque<std::vector<uint8_t>> m_queue;
    std::vector<uint8_t> m_last;
};
