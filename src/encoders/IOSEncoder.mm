#include "../Encoder.hpp"

#ifdef GEODE_IS_IOS

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <unistd.h>

using namespace geode::prelude;
namespace fs = std::filesystem;

namespace {
    class IOSEncoder : public Encoder {
        EncoderConfig m_cfg;
        fs::path m_tmp;
        AVAssetWriter* m_writer = nil;
        AVAssetWriterInput* m_input = nil;
        AVAssetWriterInputPixelBufferAdaptor* m_adaptor = nil;
        int64_t m_frames = 0;

        static NSURL* urlFor(fs::path const& p) {
            return [NSURL fileURLWithPath:[NSString stringWithUTF8String:p.c_str()]];
        }

    public:
        bool begin(EncoderConfig const& cfg, std::string& error) override {
            m_cfg = cfg;
            m_tmp = cfg.out;
            m_tmp.replace_extension(".video.mp4");

            NSURL* url = urlFor(m_tmp);
            [[NSFileManager defaultManager] removeItemAtURL:url error:nil];

            NSError* err = nil;
            m_writer = [[AVAssetWriter alloc] initWithURL:url fileType:AVFileTypeMPEG4 error:&err];
            if (!m_writer) {
                error = "could not create the video writer";
                return false;
            }

            int64_t bitrate = std::min<int64_t>(60000000, static_cast<int64_t>(cfg.outW) * cfg.outH * cfg.fps / 7);
            NSDictionary* settings = @{
                AVVideoCodecKey: AVVideoCodecTypeH264,
                AVVideoWidthKey: @(cfg.outW),
                AVVideoHeightKey: @(cfg.outH),
                AVVideoCompressionPropertiesKey: @{ AVVideoAverageBitRateKey: @(bitrate) }
            };
            m_input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:settings];
            m_input.expectsMediaDataInRealTime = NO;

            NSDictionary* pbAttrs = @{
                (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
                (id)kCVPixelBufferWidthKey: @(cfg.outW),
                (id)kCVPixelBufferHeightKey: @(cfg.outH)
            };
            m_adaptor = [AVAssetWriterInputPixelBufferAdaptor
                assetWriterInputPixelBufferAdaptorWithAssetWriterInput:m_input
                sourcePixelBufferAttributes:pbAttrs];

            if (![m_writer canAddInput:m_input]) {
                error = "the video writer rejected these settings";
                return false;
            }
            [m_writer addInput:m_input];
            if (![m_writer startWriting]) {
                error = "could not start writing the video";
                return false;
            }
            [m_writer startSessionAtSourceTime:kCMTimeZero];
            return true;
        }

        bool write(uint8_t const* rgba, size_t) override {
            for (int waits = 0; !m_input.readyForMoreMediaData; ++waits) {
                if (waits > 5000 || m_writer.status == AVAssetWriterStatusFailed) return false;
                usleep(2000);
            }

            CVPixelBufferRef pb = nullptr;
            if (CVPixelBufferPoolCreatePixelBuffer(nullptr, m_adaptor.pixelBufferPool, &pb) != kCVReturnSuccess || !pb) {
                return false;
            }

            CVPixelBufferLockBaseAddress(pb, 0);
            auto* base = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(pb));
            size_t stride = CVPixelBufferGetBytesPerRow(pb);
            int const W = m_cfg.outW, H = m_cfg.outH, sw = m_cfg.srcW, sh = m_cfg.srcH;

            for (int y = 0; y < H; ++y) {
                int sy = (H - 1 - y) * sh / H; // GL frames are bottom-up
                uint8_t const* srow = rgba + static_cast<size_t>(sy) * sw * 4;
                uint8_t* drow = base + static_cast<size_t>(y) * stride;
                for (int x = 0; x < W; ++x) {
                    uint8_t const* s = srow + static_cast<size_t>(x * sw / W) * 4;
                    uint8_t* d = drow + static_cast<size_t>(x) * 4;
                    d[0] = s[2]; // B
                    d[1] = s[1]; // G
                    d[2] = s[0]; // R
                    d[3] = 255;
                }
            }
            CVPixelBufferUnlockBaseAddress(pb, 0);

            BOOL ok = [m_adaptor appendPixelBuffer:pb withPresentationTime:CMTimeMake(m_frames, m_cfg.fps)];
            CVPixelBufferRelease(pb);
            if (!ok) return false;
            ++m_frames;
            return true;
        }

        EncodeResult finish(bool save) override {
            EncodeResult res;
            res.file = m_cfg.out;
            std::error_code ec;

            [m_input markAsFinished];
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [m_writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(sem); }];
            dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);

            if (!save) {
                fs::remove(m_tmp, ec);
                return res;
            }
            if (m_writer.status != AVAssetWriterStatusCompleted) {
                fs::remove(m_tmp, ec);
                res.message = "encoding failed";
                return res;
            }

            // Optional: add the level song with an AVMutableComposition + export.
            bool muxed = false;
            if (!m_cfg.song.empty() && fs::exists(m_cfg.song, ec)) {
                AVURLAsset* video = [AVURLAsset URLAssetWithURL:urlFor(m_tmp) options:nil];
                AVURLAsset* audio = [AVURLAsset URLAssetWithURL:urlFor(m_cfg.song) options:nil];
                AVAssetTrack* vTrack = [[video tracksWithMediaType:AVMediaTypeVideo] firstObject];
                AVAssetTrack* aTrack = [[audio tracksWithMediaType:AVMediaTypeAudio] firstObject];

                if (vTrack && aTrack) {
                    AVMutableComposition* comp = [AVMutableComposition composition];

                    AVMutableCompositionTrack* cv = [comp addMutableTrackWithMediaType:AVMediaTypeVideo
                                                                      preferredTrackID:kCMPersistentTrackID_Invalid];
                    [cv insertTimeRange:CMTimeRangeMake(kCMTimeZero, video.duration)
                                ofTrack:vTrack atTime:kCMTimeZero error:nil];

                    CMTime start = CMTimeMakeWithSeconds(m_cfg.songOffset, 600);
                    CMTime avail = CMTimeSubtract(audio.duration, start);
                    CMTime len = CMTimeMinimum(video.duration, avail);
                    if (CMTIME_IS_VALID(len) && CMTimeGetSeconds(len) > 0.0) {
                        AVMutableCompositionTrack* ca = [comp addMutableTrackWithMediaType:AVMediaTypeAudio
                                                                          preferredTrackID:kCMPersistentTrackID_Invalid];
                        [ca insertTimeRange:CMTimeRangeMake(start, len) ofTrack:aTrack atTime:kCMTimeZero error:nil];
                    }

                    fs::remove(m_cfg.out, ec);
                    AVAssetExportSession* ex = [[AVAssetExportSession alloc]
                        initWithAsset:comp presetName:AVAssetExportPresetHighestQuality];
                    ex.outputURL = urlFor(m_cfg.out);
                    ex.outputFileType = AVFileTypeMPEG4;

                    dispatch_semaphore_t exSem = dispatch_semaphore_create(0);
                    [ex exportAsynchronouslyWithCompletionHandler:^{ dispatch_semaphore_signal(exSem); }];
                    dispatch_semaphore_wait(exSem, DISPATCH_TIME_FOREVER);
                    muxed = (ex.status == AVAssetExportSessionStatusCompleted);
                }
            }

            if (muxed) fs::remove(m_tmp, ec);
            else fs::rename(m_tmp, m_cfg.out, ec);

            res.ok = !ec;
            if (ec) res.message = "could not write the output file";
            return res;
        }
    };
}

std::unique_ptr<Encoder> Encoder::create() {
    return std::make_unique<IOSEncoder>();
}

#endif
