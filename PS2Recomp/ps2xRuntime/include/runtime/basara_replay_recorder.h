#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace basara::replay
{
    inline constexpr int kWidth = 640;
    inline constexpr int kHeight = 360;
    inline constexpr size_t kFrameBytes = static_cast<size_t>(kWidth) * kHeight * 3u;
    inline constexpr size_t kMaxFrames = 150u; // ~5s at 30 fps capture cadence
    inline constexpr int kCaptureFps = 30;

    using EncodeMp4Fn = bool (*)(const std::string &outPath,
                                 const std::vector<std::vector<uint8_t>> &frames,
                                 int width,
                                 int height,
                                 int fps,
                                 std::string &errOut);

    struct State
    {
        std::mutex mutex;
        std::vector<std::vector<uint8_t>> ring;
        size_t head = 0u;
        size_t count = 0u;
        uint64_t frameTick = 0u;
        bool exporting = false;
        std::string lastStatus = "Idle";
        EncodeMp4Fn encodeMp4 = nullptr;
    };

    inline State &state()
    {
        static State s;
        return s;
    }

    inline void registerMp4Encoder(EncodeMp4Fn fn)
    {
        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        s.encodeMp4 = fn;
    }

    inline bool shouldCapturePresentFrame()
    {
        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        const bool take = ((s.frameTick++ & 1u) == 0u);
        return take;
    }

    inline size_t bufferedFrames()
    {
        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        return s.count;
    }

    inline std::string lastStatus()
    {
        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        return s.lastStatus;
    }

    inline void captureFrameRgb(const uint8_t *rgbaBottomUp, int srcW, int srcH)
    {
        if (!rgbaBottomUp || srcW <= 0 || srcH <= 0)
            return;

        std::vector<uint8_t> rgb(kFrameBytes);
        for (int dy = 0; dy < kHeight; ++dy)
        {
            const int sy = (srcH - 1) - ((dy * srcH) / kHeight);
            const uint8_t *srcRow = rgbaBottomUp + static_cast<size_t>(sy) * srcW * 4u;
            uint8_t *dstRow = rgb.data() + static_cast<size_t>(dy) * kWidth * 3u;
            for (int dx = 0; dx < kWidth; ++dx)
            {
                const int sx = (dx * srcW) / kWidth;
                dstRow[dx * 3u + 0u] = srcRow[sx * 4u + 0u];
                dstRow[dx * 3u + 1u] = srcRow[sx * 4u + 1u];
                dstRow[dx * 3u + 2u] = srcRow[sx * 4u + 2u];
            }
        }

        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.ring.size() < kMaxFrames)
            s.ring.resize(kMaxFrames);
        s.ring[s.head] = std::move(rgb);
        s.head = (s.head + 1u) % kMaxFrames;
        if (s.count < kMaxFrames)
            ++s.count;
    }

    inline void exportClipAsync()
    {
        std::vector<std::vector<uint8_t>> snap;
        EncodeMp4Fn encoder = nullptr;
        {
            auto &s = state();
            std::lock_guard<std::mutex> lock(s.mutex);
            if (s.exporting)
            {
                s.lastStatus = "Export already in progress...";
                return;
            }
            if (s.count == 0u)
            {
                s.lastStatus = "Buffer empty (enable Replay Ring-Buffer first).";
                return;
            }
            s.exporting = true;
            s.lastStatus = "Exporting " + std::to_string(s.count) + " frames...";
            encoder = s.encodeMp4;
            snap.reserve(s.count);
            const size_t start = (s.head + kMaxFrames - s.count) % kMaxFrames;
            for (size_t i = 0u; i < s.count; ++i)
            {
                const size_t idx = (start + i) % kMaxFrames;
                if (s.ring[idx].size() == kFrameBytes)
                    snap.push_back(s.ring[idx]);
            }
        }

        std::thread([frames = std::move(snap), encoder]() mutable {
            std::error_code ec;
            const std::filesystem::path dir("04_LOGS/clips");
            std::filesystem::create_directories(dir, ec);

            const std::time_t now = std::time(nullptr);
            char stamp[32];
            std::tm tmBuf{};
#ifdef _WIN32
            localtime_s(&tmBuf, &now);
#else
            localtime_r(&now, &tmBuf);
#endif
            std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &tmBuf);

            std::string statusMsg;
            bool encoded = false;
            if (encoder && !frames.empty())
            {
                const std::string outMp4 = (dir / (std::string("basara_clip_") + stamp + ".mp4")).string();
                std::string err;
                if (encoder(outMp4, frames, kWidth, kHeight, kCaptureFps, err))
                {
                    statusMsg = "Saved MP4: " + outMp4;
                    encoded = true;
                }
                else
                {
                    statusMsg = "MP4 failed (" + err + "); saving PPM...";
                }
            }

            if (!encoded && !frames.empty())
            {
                const std::string prefix = std::string("clip_") + stamp + "_frame_";
                size_t saved = 0u;
                for (size_t i = 0u; i < frames.size(); ++i)
                {
                    char fname[64];
                    std::snprintf(fname, sizeof(fname), "%s%04zu.ppm", prefix.c_str(), i);
                    std::ofstream out(dir / fname, std::ios::binary | std::ios::trunc);
                    if (!out)
                        continue;
                    out << "P6\n" << kWidth << " " << kHeight << "\n255\n";
                    out.write(reinterpret_cast<const char *>(frames[i].data()), static_cast<std::streamsize>(kFrameBytes));
                    ++saved;
                }
                statusMsg = "Saved " + std::to_string(saved) + " PPM frames in 04_LOGS/clips/" + prefix + "*.ppm";
            }

            auto &s = state();
            std::lock_guard<std::mutex> lock(s.mutex);
            s.exporting = false;
            s.lastStatus = statusMsg;
        }).detach();
    }
} // namespace basara::replay
