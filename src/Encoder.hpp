#pragma once
#include <Geode/Geode.hpp>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

// UTF-8 <-> std::filesystem::path helpers that do not depend on Geode or the system locale.
inline std::string pathToUtf8(std::filesystem::path const& p) {
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}
inline std::filesystem::path pathFromUtf8(std::string const& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

struct EncoderConfig {
    int srcW = 0, srcH = 0;   // size of the captured frames
    int outW = 0, outH = 0;   // size of the video file
    int fps = 60;
    std::filesystem::path out;     // final .mp4
    std::filesystem::path song;    // level song (may be empty)
    float songOffset = 0.f;        // seconds into the song where the level audio starts
    std::filesystem::path logDir;  // where logs may be written
};

struct EncodeResult {
    bool ok = false;
    std::string message;
    std::filesystem::path file;
};

// One implementation per platform:
//   Windows + macOS : FfmpegEncoder   (spawns ffmpeg and pipes raw frames to it)
//   Android         : AndroidEncoder  (MediaCodec + MediaMuxer, video only)
//   iOS             : IOSEncoder      (AVAssetWriter + AVFoundation, with audio)
class Encoder {
public:
    virtual ~Encoder() = default;

    virtual bool begin(EncoderConfig const& cfg, std::string& error) = 0;

    // Called from the writer thread. Frames are tightly packed RGBA, bottom row first (OpenGL order).
    virtual bool write(uint8_t const* rgba, size_t size) = 0;

    // Blocks until the file is finished. save == false discards everything.
    virtual EncodeResult finish(bool save) = 0;

    static std::unique_ptr<Encoder> create();
};
