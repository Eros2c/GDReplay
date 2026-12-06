#include "../Encoder.hpp"

#ifdef GEODE_IS_ANDROID

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <media/NdkMediaMuxer.h>
#include <unistd.h>
#include <vector>

using namespace geode::prelude;
namespace fs = std::filesystem;

namespace {
    // MediaCodec colour format "YUV420SemiPlanar" (NV12-style: Y plane, then interleaved UV).
    constexpr int32_t kColorFormatNV12 = 21;

    class AndroidEncoder : public Encoder {
        EncoderConfig m_cfg;
        AMediaCodec* m_codec = nullptr;
        AMediaMuxer* m_muxer = nullptr;
        int m_fd = -1;
        ssize_t m_track = -1;
        bool m_started = false;
        int64_t m_frames = 0;
        std::vector<uint8_t> m_nv12;

        // Flip vertically, scale (nearest) and convert RGBA -> NV12 in one pass.
        void convert(uint8_t const* src) {
            int const W = m_cfg.outW, H = m_cfg.outH, sw = m_cfg.srcW, sh = m_cfg.srcH;
            uint8_t* yPlane = m_nv12.data();
            uint8_t* uvPlane = yPlane + static_cast<size_t>(W) * H;

            for (int y = 0; y < H; ++y) {
                int sy = (H - 1 - y) * sh / H; // GL frames are bottom-up
                uint8_t const* row = src + static_cast<size_t>(sy) * sw * 4;
                uint8_t* yRow = yPlane + static_cast<size_t>(y) * W;
                uint8_t* uvRow = uvPlane + static_cast<size_t>(y / 2) * W;
                for (int x = 0; x < W; ++x) {
                    uint8_t const* p = row + static_cast<size_t>(x * sw / W) * 4;
                    int r = p[0], g = p[1], b = p[2];
                    yRow[x] = static_cast<uint8_t>(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
                    if ((y & 1) == 0 && (x & 1) == 0) {
                        uvRow[x]     = static_cast<uint8_t>(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128); // U
                        uvRow[x + 1] = static_cast<uint8_t>(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);  // V
                    }
                }
            }
        }

        // Pulls encoded data out of the codec into the muxer. Returns true once end-of-stream is seen.
        bool drain() {
            while (true) {
                AMediaCodecBufferInfo info;
                ssize_t i = AMediaCodec_dequeueOutputBuffer(m_codec, &info, 0);
                if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                    AMediaFormat* fmt = AMediaCodec_getOutputFormat(m_codec);
                    m_track = AMediaMuxer_addTrack(m_muxer, fmt);
                    AMediaFormat_delete(fmt);
                    AMediaMuxer_start(m_muxer);
                    m_started = true;
                    continue;
                }
                if (i == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
                if (i < 0) return false; // try again later

                size_t size = 0;
                uint8_t* data = AMediaCodec_getOutputBuffer(m_codec, i, &size);
                bool config = (info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) != 0;
                if (data && !config && info.size > 0 && m_started) {
                    AMediaMuxer_writeSampleData(m_muxer, m_track, data, &info);
                }
                bool eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
                AMediaCodec_releaseOutputBuffer(m_codec, i, false);
                if (eos) return true;
            }
        }

        int64_t pts() const { return m_frames * 1000000LL / m_cfg.fps; }

    public:
        bool begin(EncoderConfig const& cfg, std::string& error) override {
            m_cfg = cfg;
            m_nv12.resize(static_cast<size_t>(cfg.outW) * cfg.outH * 3 / 2);

            m_fd = open(cfg.out.c_str(), O_CREAT | O_RDWR | O_TRUNC, 0644);
            if (m_fd < 0) {
                error = "could not create the output file";
                return false;
            }
            m_muxer = AMediaMuxer_new(m_fd, AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4);

            m_codec = AMediaCodec_createEncoderByType("video/avc");
            if (!m_codec || !m_muxer) {
                error = "this device has no H.264 hardware encoder";
                return false;
            }

            int64_t bitrate = std::min<int64_t>(60'000'000, static_cast<int64_t>(cfg.outW) * cfg.outH * cfg.fps / 7);

            AMediaFormat* f = AMediaFormat_new();
            AMediaFormat_setString(f, "mime", "video/avc");
            AMediaFormat_setInt32(f, "width", cfg.outW);
            AMediaFormat_setInt32(f, "height", cfg.outH);
            AMediaFormat_setInt32(f, "color-format", kColorFormatNV12);
            AMediaFormat_setInt32(f, "bitrate", static_cast<int32_t>(bitrate));
            AMediaFormat_setInt32(f, "frame-rate", cfg.fps);
            AMediaFormat_setInt32(f, "i-frame-interval", 1);

            media_status_t st = AMediaCodec_configure(m_codec, f, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
            AMediaFormat_delete(f);
            if (st != AMEDIA_OK || AMediaCodec_start(m_codec) != AMEDIA_OK) {
                error = "the H.264 encoder rejected these settings, try a smaller output size";
                return false;
            }
            return true;
        }

        bool write(uint8_t const* rgba, size_t) override {
            convert(rgba);

            ssize_t idx = -1;
            for (int tries = 0; tries < 500; ++tries) {
                idx = AMediaCodec_dequeueInputBuffer(m_codec, 10000);
                if (idx >= 0) break;
                drain(); // make room by emptying the output side
            }
            if (idx < 0) return false;

            size_t cap = 0;
            uint8_t* buf = AMediaCodec_getInputBuffer(m_codec, idx, &cap);
            if (!buf || cap < m_nv12.size()) return false;
            std::memcpy(buf, m_nv12.data(), m_nv12.size());

            if (AMediaCodec_queueInputBuffer(m_codec, idx, 0, m_nv12.size(), pts(), 0) != AMEDIA_OK) return false;
            ++m_frames;
            drain();
            return true;
        }

        EncodeResult finish(bool save) override {
            EncodeResult res;
            res.file = m_cfg.out;

            if (save && m_codec) {
                // Tell the encoder the stream is over, then collect what is left.
                for (int tries = 0; tries < 500; ++tries) {
                    ssize_t idx = AMediaCodec_dequeueInputBuffer(m_codec, 10000);
                    if (idx >= 0) {
                        AMediaCodec_queueInputBuffer(m_codec, idx, 0, 0, pts(), AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                        break;
                    }
                    drain();
                }
                for (int tries = 0; tries < 2000; ++tries) {
                    if (drain()) break;
                    usleep(5000);
                }
            }

            if (m_codec) {
                AMediaCodec_stop(m_codec);
                AMediaCodec_delete(m_codec);
            }
            if (m_muxer) {
                if (m_started) AMediaMuxer_stop(m_muxer);
                AMediaMuxer_delete(m_muxer);
            }
            if (m_fd >= 0) close(m_fd);

            std::error_code ec;
            if (!save) {
                fs::remove(m_cfg.out, ec);
                return res;
            }
            res.ok = m_started;
            if (!res.ok) res.message = "the encoder produced no video";
            return res;
        }
    };
}

std::unique_ptr<Encoder> Encoder::create() {
    return std::make_unique<AndroidEncoder>();
}

#endif
