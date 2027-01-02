#include "runtime/ps2_wasapi_audio.h"
#include "runtime/bug_catcher.h"
#include "runtime/basara_settings.h"
#include "runtime/basara_remaster_r3.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#else
#include "raylib.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#ifdef _WIN32
#pragma comment(lib, "ole32.lib")
#endif

namespace ps2x::audio
{
    namespace
    {
        std::atomic<float> g_masterVolume{1.0f};
    }

    void setMasterAudioVolume(float volume)
    {
        if (volume < 0.0f)
            volume = 0.0f;
        else if (volume > 1.0f)
            volume = 1.0f;
        g_masterVolume.store(volume, std::memory_order_relaxed);
    }

    float getMasterAudioVolume()
    {
        return g_masterVolume.load(std::memory_order_relaxed);
    }

    void boostCurrentThreadPriority(int level)
    {
#ifdef _WIN32
        const int prio = (level >= 2) ? THREAD_PRIORITY_HIGHEST
                       : (level == 1) ? THREAD_PRIORITY_ABOVE_NORMAL
                                      : THREAD_PRIORITY_NORMAL;
        SetThreadPriority(GetCurrentThread(), prio);
#else
        (void)level;
#endif
    }

    struct WasapiOutput::Impl
    {
        PullFramesFn pullFn = nullptr;
        QueuedFramesFn queuedFn = nullptr;
        void *user = nullptr;
        std::atomic<bool> running{false};
        std::thread thread;
#ifdef _WIN32
        HANDLE wakeEvent = nullptr;
#endif
        void runLoop();
    };

#ifdef _WIN32
    namespace
    {
        template <typename T>
        struct ComPtr
        {
            T *ptr = nullptr;
            ~ComPtr()
            {
                if (ptr)
                    ptr->Release();
            }
            T **put() { return &ptr; }
            T *operator->() const { return ptr; }
            explicit operator bool() const { return ptr != nullptr; }
        };

        class MmThreadBoost
        {
        public:
            MmThreadBoost()
            {
                m_avrt = LoadLibraryA("avrt.dll");
                if (!m_avrt)
                    return;
                using SetFn = HANDLE(WINAPI *)(LPCWSTR, LPDWORD);
                auto setFn = reinterpret_cast<SetFn>(GetProcAddress(m_avrt, "AvSetMmThreadCharacteristicsW"));
                if (setFn)
                {
                    DWORD taskIndex = 0;
                    m_task = setFn(L"Pro Audio", &taskIndex);
                }
            }
            ~MmThreadBoost()
            {
                if (m_task && m_avrt)
                {
                    using RevertFn = BOOL(WINAPI *)(HANDLE);
                    auto revertFn = reinterpret_cast<RevertFn>(GetProcAddress(m_avrt, "AvRevertMmThreadCharacteristics"));
                    if (revertFn)
                        revertFn(m_task);
                }
                if (m_avrt)
                    FreeLibrary(m_avrt);
            }

        private:
            HMODULE m_avrt = nullptr;
            HANDLE m_task = nullptr;
        };
    } // namespace
#endif

    void WasapiOutput::Impl::runLoop()
    {
#ifdef _WIN32
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool comInit = (comHr == S_OK || comHr == S_FALSE);

        struct WinmmPeriodGuard
        {
            HMODULE mod = nullptr;
            using PeriodFn = UINT(WINAPI *)(UINT);
            PeriodFn endFn = nullptr;
            explicit WinmmPeriodGuard(UINT ms)
            {
                mod = LoadLibraryW(L"winmm.dll");
                if (mod)
                {
                    auto beginFn = reinterpret_cast<PeriodFn>(GetProcAddress(mod, "timeBeginPeriod"));
                    endFn = reinterpret_cast<PeriodFn>(GetProcAddress(mod, "timeEndPeriod"));
                    if (beginFn)
                        beginFn(ms);
                }
            }
            ~WinmmPeriodGuard()
            {
                if (endFn)
                    endFn(1);
                if (mod)
                    FreeLibrary(mod);
            }
        } timerGuard(1u);

        MmThreadBoost mmBoost;
        boostCurrentThreadPriority(2);

        ComPtr<IMMDeviceEnumerator> enumerator;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(enumerator.put()));
        if (FAILED(hr) || !enumerator)
        {
            if (comInit)
                CoUninitialize();
            return;
        }

        ComPtr<IMMDevice> device;
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.put());
        if (FAILED(hr) || !device)
        {
            if (comInit)
                CoUninitialize();
            return;
        }

        ComPtr<IAudioClient> client;
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(client.put()));
        if (FAILED(hr) || !client)
        {
            if (comInit)
                CoUninitialize();
            return;
        }

        WAVEFORMATEX wfx{};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = 2;
        wfx.nSamplesPerSec = 48000;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = 4;
        wfx.nAvgBytesPerSec = 48000 * 4;
        wfx.cbSize = 0;

        constexpr DWORD kStreamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                       AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                       AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        constexpr REFERENCE_TIME kBufferDuration = 400000; // 40 ms
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, kStreamFlags, kBufferDuration, 0, &wfx, nullptr);
        if (FAILED(hr))
        {
            // Retry without EVENTCALLBACK in case a virtual/headless endpoint rejects event mode.
            constexpr DWORD kPollFlags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, kPollFlags, kBufferDuration, 0, &wfx, nullptr);
            if (FAILED(hr))
            {
                if (comInit)
                    CoUninitialize();
                return;
            }
        }
        else
        {
            client->SetEventHandle(wakeEvent);
        }

        UINT32 bufferFrames = 0;
        if (FAILED(client->GetBufferSize(&bufferFrames)) || bufferFrames == 0)
        {
            if (comInit)
                CoUninitialize();
            return;
        }

        ComPtr<IAudioRenderClient> renderClient;
        if (FAILED(client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void **>(renderClient.put()))) || !renderClient)
        {
            if (comInit)
                CoUninitialize();
            return;
        }

        // Start cleanly with silent buffer.
        {
            BYTE *data = nullptr;
            if (SUCCEEDED(renderClient->GetBuffer(bufferFrames, &data)) && data)
            {
                std::memset(data, 0, static_cast<size_t>(bufferFrames) * 4u);
                renderClient->ReleaseBuffer(bufferFrames, AUDCLNT_BUFFERFLAGS_SILENT);
            }
        }

        if (FAILED(client->Start()))
        {
            if (comInit)
                CoUninitialize();
            return;
        }

        // Smooth dynamic resampling + PI rate control locked to imperceptible musical bounds (+-1.5%).
        constexpr size_t kPrebufferStartFrames = 8640u; // 180 ms initial boot/resume cushion (matches target)
        constexpr size_t kReprimeFrames = 7200u;        // 150 ms re-prime threshold so resume starts near target tempo
        constexpr size_t kTargetFrames = 8640u;         // 180 ms steady target cushion
        constexpr size_t kMaxFifoFrames = 14400u;       // 300 ms ceiling before clean post-load trim
        constexpr size_t kTrimTargetFrames = 8640u;     // 180 ms
        uint32_t consecutiveUnderruns = 0u;
        bool activePrimeTargetFull = true;

        std::FILE *wavFile = nullptr;
        uint64_t wavDataBytes = 0u;
        uint64_t wavLastHeaderSyncBytes = 0u;
        auto writeWavHeader = [](std::FILE *f, uint32_t dataBytes)
        {
            uint8_t hdr[44]{};
            std::memcpy(hdr + 0, "RIFF", 4);
            const uint32_t riffSize = 36u + dataBytes;
            std::memcpy(hdr + 4, &riffSize, 4);
            std::memcpy(hdr + 8, "WAVEfmt ", 8);
            const uint32_t fmtSize = 16u;
            const uint16_t audioFmt = 1u;
            const uint16_t channels = 2u;
            const uint32_t sampleRate = 48000u;
            const uint32_t byteRate = 48000u * 4u;
            const uint16_t blockAlign = 4u;
            const uint16_t bitsPerSample = 16u;
            std::memcpy(hdr + 16, &fmtSize, 4);
            std::memcpy(hdr + 20, &audioFmt, 2);
            std::memcpy(hdr + 22, &channels, 2);
            std::memcpy(hdr + 24, &sampleRate, 4);
            std::memcpy(hdr + 28, &byteRate, 4);
            std::memcpy(hdr + 32, &blockAlign, 2);
            std::memcpy(hdr + 34, &bitsPerSample, 2);
            std::memcpy(hdr + 36, "data", 4);
            std::memcpy(hdr + 40, &dataBytes, 4);
            std::fseek(f, 0, SEEK_SET);
            std::fwrite(hdr, 1, sizeof(hdr), f);
        };
        if (const char *wavPath = std::getenv("BASARA_WASAPI_WAV"); wavPath && *wavPath)
        {
            wavFile = std::fopen(wavPath, "wb");
            if (wavFile)
            {
                writeWavHeader(wavFile, 0u);
                std::fseek(wavFile, 44, SEEK_SET);
            }
        }
        auto appendWav = [&](const int16_t *samples, UINT32 frames)
        {
            if (!wavFile || frames == 0u)
                return;
            const size_t bytes = static_cast<size_t>(frames) * 2u * sizeof(int16_t);
            std::fwrite(samples, 1, bytes, wavFile);
            wavDataBytes += bytes;
            if (wavDataBytes - wavLastHeaderSyncBytes >= 48000u * 4u)
            {
                const uint32_t clamped = static_cast<uint32_t>(std::min<uint64_t>(wavDataBytes, 0x7FFFFFF0ull));
                writeWavHeader(wavFile, clamped);
                std::fseek(wavFile, 0, SEEK_END);
                std::fflush(wavFile);
                wavLastHeaderSyncBytes = wavDataBytes;
            }
        };
        constexpr size_t kFadeInFrames = 192u; // 4 ms anti-click ramp
        constexpr size_t kMaxPullChunk = 4096u;
        constexpr size_t kWsolaOverlap = 256u;     // 5.33 ms Hann crossfade
        constexpr size_t kWsolaHopOut = 512u;      // 10.67 ms output grain step
        constexpr size_t kWsolaGrain = kWsolaHopOut + kWsolaOverlap;
        constexpr size_t kWsolaSearch = 160u;      // +-3.33 ms phase-alignment search
        constexpr size_t kWsolaHistoryKeep = 256u; // retained behind fifoRead for backward search
        constexpr size_t kWsolaMinInput = kWsolaSearch + kWsolaGrain;

        struct Wsola_Stretcher
        {
            enum : size_t
            {
                OVERLAP = kWsolaOverlap,
                HOP_OUT = kWsolaHopOut,
                GRAIN = kWsolaGrain,
                SEARCH = kWsolaSearch,
                MIN_INPUT = kWsolaMinInput,
            };

            float hann[OVERLAP]{};
            float overlap_tail[OVERLAP * 2u]{};
            bool has_overlap = false;
            double hop_carry = 0.0;
            std::vector<int16_t> synth;
            size_t synth_read = 0u;

            Wsola_Stretcher()
            {
                constexpr double kPi = 3.14159265358979323846;
                for (size_t i = 0u; i < OVERLAP; ++i)
                {
                    const double phase = kPi * (static_cast<double>(i) + 0.5) / static_cast<double>(OVERLAP);
                    hann[i] = static_cast<float>(0.5 * (1.0 - std::cos(phase)));
                }
                synth.reserve(HOP_OUT * 8u);
            }

            void reset()
            {
                has_overlap = false;
                hop_carry = 0.0;
                synth.clear();
                synth_read = 0u;
            }

            size_t queued_frames() const
            {
                const size_t total = synth.size() / 2u;
                return total > synth_read ? (total - synth_read) : 0u;
            }

            void compact_synth()
            {
                if (synth_read == 0u)
                    return;
                const size_t total = synth.size() / 2u;
                if (synth_read >= total)
                {
                    synth.clear();
                    synth_read = 0u;
                    return;
                }
                if (synth_read >= 2048u)
                {
                    const size_t rem_samples = synth.size() - synth_read * 2u;
                    std::memmove(synth.data(), synth.data() + synth_read * 2u, rem_samples * sizeof(int16_t));
                    synth.resize(rem_samples);
                    synth_read = 0u;
                }
            }

            void synthesize_grain(const std::vector<int16_t> &fifo_buf, size_t &fifo_pos, double tempo)
            {
                const size_t total_frames = fifo_buf.size() / 2u;
                if (total_frames <= fifo_pos || (total_frames - fifo_pos) < MIN_INPUT)
                    return;

                const bool passthrough = (tempo >= 0.997 && tempo <= 1.003);
                size_t cand_start = fifo_pos;

                if (has_overlap && !passthrough)
                {
                    const size_t search_lim = SEARCH;
                    const int min_delta = -static_cast<int>(std::min<size_t>(fifo_pos, search_lim));
                    const int max_delta = static_cast<int>(std::min<size_t>(total_frames - fifo_pos - GRAIN, search_lim));

                    float ref_mono[OVERLAP / 4u];
                    float ref_energy = 0.0f;
                    for (size_t i = 0u; i < OVERLAP / 4u; ++i)
                    {
                        const size_t idx = i * 4u;
                        const float m = 0.5f * (overlap_tail[idx * 2u + 0u] + overlap_tail[idx * 2u + 1u]);
                        ref_mono[i] = m;
                        ref_energy += m * m;
                    }

                    if (ref_energy > 1e-2f && min_delta < max_delta)
                    {
                        int best_coarse = 0;
                        float best_coarse_score = -1e30f;
                        for (int d = min_delta; d <= max_delta; d += 4)
                        {
                            const size_t base = static_cast<size_t>(static_cast<ptrdiff_t>(fifo_pos) + d);
                            const int16_t *p = fifo_buf.data() + base * 2u;
                            float corr = 0.0f;
                            float cand_e = 1.0f;
                            for (size_t i = 0u; i < OVERLAP / 4u; ++i)
                            {
                                const size_t off = i * 8u;
                                const float cm = 0.5f * (static_cast<float>(p[off]) + static_cast<float>(p[off + 1u]));
                                corr += ref_mono[i] * cm;
                                cand_e += cm * cm;
                            }
                            const float score = corr / std::sqrt(cand_e);
                            if (score > best_coarse_score)
                            {
                                best_coarse_score = score;
                                best_coarse = d;
                            }
                        }

                        const int fine_lo = std::max(min_delta, best_coarse - 4);
                        const int fine_hi = std::min(max_delta, best_coarse + 4);
                        int best_delta = best_coarse;
                        float best_fine_score = -1e30f;
                        for (int d = fine_lo; d <= fine_hi; ++d)
                        {
                            const size_t base = static_cast<size_t>(static_cast<ptrdiff_t>(fifo_pos) + d);
                            const int16_t *p = fifo_buf.data() + base * 2u;
                            float corr = 0.0f;
                            float cand_e = 1.0f;
                            for (size_t i = 0u; i < OVERLAP; i += 2u)
                            {
                                const float rm = 0.5f * (overlap_tail[i * 2u + 0u] + overlap_tail[i * 2u + 1u]);
                                const float cm = 0.5f * (static_cast<float>(p[i * 2u + 0u]) + static_cast<float>(p[i * 2u + 1u]));
                                corr += rm * cm;
                                cand_e += cm * cm;
                            }
                            const float score = corr / std::sqrt(cand_e);
                            if (score > best_fine_score)
                            {
                                best_fine_score = score;
                                best_delta = d;
                            }
                        }
                        cand_start = static_cast<size_t>(static_cast<ptrdiff_t>(fifo_pos) + best_delta);
                    }
                }

                const int16_t *cand = fifo_buf.data() + cand_start * 2u;
                compact_synth();
                const size_t write_base = synth.size();
                synth.resize(write_base + HOP_OUT * 2u);
                int16_t *dst = synth.data() + write_base;

                if (has_overlap)
                {
                    for (size_t i = 0u; i < OVERLAP; ++i)
                    {
                        const float w = hann[i];
                        const float inv = 1.0f - w;
                        const float l = overlap_tail[i * 2u + 0u] * inv + static_cast<float>(cand[i * 2u + 0u]) * w;
                        const float r = overlap_tail[i * 2u + 1u] * inv + static_cast<float>(cand[i * 2u + 1u]) * w;
                        dst[i * 2u + 0u] = static_cast<int16_t>(std::clamp(l, -32767.0f, 32767.0f));
                        dst[i * 2u + 1u] = static_cast<int16_t>(std::clamp(r, -32767.0f, 32767.0f));
                    }
                }
                else
                {
                    std::memcpy(dst, cand, OVERLAP * 2u * sizeof(int16_t));
                }

                std::memcpy(dst + OVERLAP * 2u,
                            cand + OVERLAP * 2u,
                            (HOP_OUT - OVERLAP) * 2u * sizeof(int16_t));

                const int16_t *tail_src = cand + HOP_OUT * 2u;
                for (size_t i = 0u; i < OVERLAP; ++i)
                {
                    overlap_tail[i * 2u + 0u] = static_cast<float>(tail_src[i * 2u + 0u]);
                    overlap_tail[i * 2u + 1u] = static_cast<float>(tail_src[i * 2u + 1u]);
                }
                has_overlap = true;

                if (passthrough)
                {
                    fifo_pos += HOP_OUT;
                    hop_carry = 0.0;
                }
                else
                {
                    const double adv = static_cast<double>(HOP_OUT) * tempo + hop_carry;
                    const size_t step_in = static_cast<size_t>(std::max(1.0, std::floor(adv)));
                    hop_carry = adv - static_cast<double>(step_in);
                    fifo_pos += step_in;
                }
            }
        };

        Wsola_Stretcher wsola;
        bool primed = false;
        double tempoAvg = 1.0;
        size_t fadeInLeft = 0u;
        float lastL = 0.0f;
        float lastR = 0.0f;

        std::vector<int16_t> fifo;
        size_t fifoRead = 0u;
        std::vector<int16_t> pullTmp(kMaxPullChunk * 2u);

        auto compactFifo = [&]()
        {
            if (fifoRead == 0u)
                return;
            const size_t totalFrames = fifo.size() / 2u;
            if (fifoRead >= totalFrames)
            {
                if (totalFrames > kWsolaHistoryKeep)
                {
                    const size_t keepStart = totalFrames - kWsolaHistoryKeep;
                    std::memmove(fifo.data(), fifo.data() + keepStart * 2u, kWsolaHistoryKeep * 2u * sizeof(int16_t));
                    fifo.resize(kWsolaHistoryKeep * 2u);
                    fifoRead = kWsolaHistoryKeep;
                }
                return;
            }
            if (fifoRead >= 4096u + kWsolaHistoryKeep)
            {
                const size_t drop = fifoRead - kWsolaHistoryKeep;
                const size_t rem = fifo.size() - drop * 2u;
                std::memmove(fifo.data(), fifo.data() + drop * 2u, rem * sizeof(int16_t));
                fifo.resize(rem);
                fifoRead = kWsolaHistoryKeep;
            }
        };

        auto fifoFrames = [&]() -> size_t
        {
            return (fifo.size() / 2u) > fifoRead ? (fifo.size() / 2u - fifoRead) : 0u;
        };

        const bool diag = []()
        {
            const char *v = std::getenv("BASARA_PERF");
            return v != nullptr && v[0] != '\0' && v[0] != '0';
        }();
        uint64_t statPeriods = 0;
        uint64_t statUnderrunFrames = 0;
        uint64_t statTrimmedFrames = 0;
        uint64_t statPulledFrames = 0;
        uint64_t statOutFrames = 0;
        size_t statMinQ = SIZE_MAX;
        size_t statMaxQ = 0;
        double statMinStep = 2.0;
        double statMaxStep = 0.0;
        auto lastStatTime = std::chrono::steady_clock::now();
        uint64_t bugWinUnderrun = 0;
        auto bugWinStart = lastStatTime;
        bool wasPaused = false;

        while (running.load(std::memory_order_acquire))
        {
            WaitForSingleObject(wakeEvent, 12);
            if (!running.load(std::memory_order_acquire))
                break;

            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding)))
                break;
            if (padding >= bufferFrames)
                continue;
            const UINT32 avail = bufferFrames - padding;

            BYTE *rawOut = nullptr;
            if (FAILED(renderClient->GetBuffer(avail, &rawOut)) || !rawOut)
                continue;

            int16_t *out = reinterpret_cast<int16_t *>(rawOut);
            if (basara::settings::isGamePaused())
            {
                const UINT32 rampLen = (lastL != 0.0f || lastR != 0.0f) ? std::min<UINT32>(avail, 32u) : 0u;
                for (UINT32 i = 0; i < rampLen; ++i)
                {
                    const float gain = 1.0f - (static_cast<float>(i + 1u) / static_cast<float>(rampLen));
                    out[i * 2u + 0u] = static_cast<int16_t>(lastL * gain);
                    out[i * 2u + 1u] = static_cast<int16_t>(lastR * gain);
                }
                if (avail > rampLen)
                {
                    std::memset(out + rampLen * 2u, 0,
                                static_cast<size_t>(avail - rampLen) * 2u * sizeof(int16_t));
                }
                lastL = 0.0f;
                lastR = 0.0f;
                renderClient->ReleaseBuffer(avail, 0);
                wasPaused = true;
                lastStatTime = bugWinStart = std::chrono::steady_clock::now();
                continue;
            }
            if (wasPaused)
            {
                wasPaused = false;
                fadeInLeft = kFadeInFrames;
                lastStatTime = bugWinStart = std::chrono::steady_clock::now();
            }
            ++statPeriods;
            statOutFrames += avail;

            // Drain newly produced IOP frames into our local interpolation FIFO.
            compactFifo();
            for (;;)
            {
                const size_t got = pullFn(pullTmp.data(), kMaxPullChunk, user);
                if (got == 0u)
                    break;
                statPulledFrames += got;
                fifo.insert(fifo.end(), pullTmp.data(), pullTmp.data() + got * 2u);
                if (got < kMaxPullChunk)
                    break;
            }

            size_t buffered = fifoFrames();
            statMinQ = std::min(statMinQ, buffered);
            statMaxQ = std::max(statMaxQ, buffered);
            if (!primed)
            {
                const size_t primeThreshold = activePrimeTargetFull ? kPrebufferStartFrames : kReprimeFrames;
                if (buffered >= primeThreshold)
                {
                    primed = true;
                    tempoAvg = 1.0;
                    wsola.reset();
                    fadeInLeft = kFadeInFrames;
                    consecutiveUnderruns = 0u;
                }
            }

            if (!primed)
            {
                const UINT32 rampLen = (lastL != 0.0f || lastR != 0.0f) ? std::min<UINT32>(avail, 32u) : 0u;
                for (UINT32 i = 0; i < rampLen; ++i)
                {
                    const float gain = 1.0f - (static_cast<float>(i + 1u) / static_cast<float>(rampLen));
                    out[i * 2u + 0u] = static_cast<int16_t>(lastL * gain);
                    out[i * 2u + 1u] = static_cast<int16_t>(lastR * gain);
                }
                if (avail > rampLen)
                {
                    std::memset(out + rampLen * 2u, 0,
                                static_cast<size_t>(avail - rampLen) * 2u * sizeof(int16_t));
                }
                lastL = 0.0f;
                lastR = 0.0f;
                appendWav(out, avail);
                renderClient->ReleaseBuffer(avail, 0);
                continue;
            }

            if (buffered > kMaxFifoFrames)
            {
                const size_t dropFrames = buffered - kTrimTargetFrames;
                fifoRead += dropFrames;
                compactFifo();
                buffered = fifoFrames();
                tempoAvg = 1.0;
                wsola.reset();
                fadeInLeft = kFadeInFrames;
                statTrimmedFrames += dropFrames;
            }

            // Pitch-preserving WSOLA tempo control:
            // - Deadzone [6400..11200] frames (~133..233 ms): bit-exact 1.000x passthrough (0 cents pitch shift).
            // - Below 6400 frames during heavy battle FPS dips: smoothly time-stretch tempo down to 0.62x
            //   using Hann-windowed waveform-aligned overlap-add, preserving exact musical pitch and preventing underruns.
            // - Above 11200 frames during recovery: gently compress tempo up to 1.25x without chipmunk pitch-up.
            constexpr size_t kLowZone = 6400u;
            constexpr size_t kFloorZone = 1400u;
            constexpr size_t kHighZone = 11200u;
            double targetTempo = 1.0;
            if (buffered < kLowZone)
            {
                const double norm = (buffered > kFloorZone)
                                        ? static_cast<double>(buffered - kFloorZone) / static_cast<double>(kLowZone - kFloorZone)
                                        : 0.0;
                targetTempo = 0.62 + 0.38 * norm;
            }
            else if (buffered > kHighZone)
            {
                const double norm = std::min(1.0, static_cast<double>(buffered - kHighZone) / 3200.0);
                targetTempo = 1.0 + 0.25 * norm;
            }
            tempoAvg += (targetTempo - tempoAvg) * 0.08;
            const double step = (std::fabs(tempoAvg - 1.0) < 0.003 && buffered >= kLowZone && buffered <= kHighZone)
                                    ? 1.0
                                    : std::clamp(tempoAvg, 0.62, 1.25);
            statMinStep = std::min(statMinStep, step);
            statMaxStep = std::max(statMaxStep, step);

            while (wsola.queued_frames() < avail && fifoFrames() >= kWsolaMinInput)
            {
                wsola.synthesize_grain(fifo, fifoRead, step);
            }
            buffered = fifoFrames();

            const float masterVol = g_masterVolume.load(std::memory_order_relaxed);
            const bool applyVol = masterVol < 0.999f;
            UINT32 produced = 0u;
            const size_t synthAvail = wsola.queued_frames();
            const size_t takeSynth = std::min<size_t>(avail, synthAvail);
            if (takeSynth > 0u)
            {
                const int16_t *src = wsola.synth.data() + wsola.synth_read * 2u;
                if (applyVol)
                {
                    for (size_t i = 0u; i < takeSynth; ++i)
                    {
                        out[i * 2u + 0u] = static_cast<int16_t>(static_cast<float>(src[i * 2u + 0u]) * masterVol);
                        out[i * 2u + 1u] = static_cast<int16_t>(static_cast<float>(src[i * 2u + 1u]) * masterVol);
                    }
                }
                else
                {
                    std::memcpy(out, src, takeSynth * 2u * sizeof(int16_t));
                }
                wsola.synth_read += takeSynth;
                wsola.compact_synth();
                produced = static_cast<UINT32>(takeSynth);
            }
            // Fallback drain if a sudden stall dropped FIFO below one WSOLA grain window.
            if (produced < avail && buffered > 0u)
            {
                wsola.has_overlap = false;
                const size_t takeRaw = std::min<size_t>(avail - produced, buffered);
                const int16_t *src = fifo.data() + fifoRead * 2u;
                int16_t *dst = out + produced * 2u;
                if (applyVol)
                {
                    for (size_t i = 0u; i < takeRaw; ++i)
                    {
                        dst[i * 2u + 0u] = static_cast<int16_t>(static_cast<float>(src[i * 2u + 0u]) * masterVol);
                        dst[i * 2u + 1u] = static_cast<int16_t>(static_cast<float>(src[i * 2u + 1u]) * masterVol);
                    }
                }
                else
                {
                    std::memcpy(dst, src, takeRaw * 2u * sizeof(int16_t));
                }
                fifoRead += takeRaw;
                buffered -= takeRaw;
                produced += static_cast<UINT32>(takeRaw);
            }

            if (produced > 0u)
            {
                if (fadeInLeft > 0u)
                {
                    const size_t nFade = std::min<size_t>(produced, fadeInLeft);
                    for (size_t i = 0; i < nFade; ++i)
                    {
                        const float g = static_cast<float>(kFadeInFrames - fadeInLeft + i + 1u) /
                                        static_cast<float>(kFadeInFrames);
                        out[i * 2u + 0u] = static_cast<int16_t>(out[i * 2u + 0u] * g);
                        out[i * 2u + 1u] = static_cast<int16_t>(out[i * 2u + 1u] * g);
                    }
                    fadeInLeft -= nFade;
                }
                lastL = static_cast<float>(out[(produced - 1u) * 2u + 0u]);
                lastR = static_cast<float>(out[(produced - 1u) * 2u + 1u]);
            }

            if (produced < avail)
            {
                const size_t missing = static_cast<size_t>(avail - produced);
                statUnderrunFrames += missing;
                const uint64_t totalUnderruns = ps2x::bug_catcher::g_audioUnderrunFramesTotal.fetch_add(missing, std::memory_order_relaxed) + missing;
                if (primed)
                {
                    bugWinUnderrun += missing;
                    const auto nowAudio = std::chrono::steady_clock::now();
                    if (nowAudio - bugWinStart >= std::chrono::seconds(1))
                    {
                        if (bugWinUnderrun >= 960u)
                        {
                            ps2x::bug_catcher::reportAudioUnderrunBurst(bugWinUnderrun, totalUnderruns);
                        }
                        bugWinUnderrun = 0;
                        bugWinStart = nowAudio;
                    }
                }
                else
                {
                    bugWinUnderrun = 0;
                    bugWinStart = std::chrono::steady_clock::now();
                }
                wsola.reset();
                const UINT32 rampLen = static_cast<UINT32>(std::min<size_t>(missing, 32u));
                for (UINT32 i = 0u; i < rampLen; ++i)
                {
                    const float gain = 1.0f - (static_cast<float>(i + 1u) / static_cast<float>(rampLen));
                    out[(produced + i) * 2u + 0u] = static_cast<int16_t>(lastL * gain);
                    out[(produced + i) * 2u + 1u] = static_cast<int16_t>(lastR * gain);
                }
                if (missing > rampLen)
                {
                    std::memset(out + (produced + rampLen) * 2u, 0,
                                static_cast<size_t>(missing - rampLen) * 2u * sizeof(int16_t));
                }
                lastL = 0.0f;
                lastR = 0.0f;
                ++consecutiveUnderruns;
                if ((buffered == 0u && (missing >= 64u || consecutiveUnderruns >= 2u)) || missing >= 480u)
                {
                    primed = false;
                    activePrimeTargetFull = false;
                }
            }
            else
            {
                consecutiveUnderruns = 0u;
            }

            if (const int chMode = basara::remaster::r5AudioChannels(); chMode > 0 && avail > 0u)
            {
                // Lightweight stereo -> 5.1 / 7.1 spatial virtualization (zero allocation)
                static float s_lfeLp = 0.0f;
                static float s_delBuf[512] = {};
                static size_t s_delIdx = 0u;
                const size_t delSamples = (chMode >= 2) ? 384u : 256u; // ~8.0 ms (7.1) / ~5.3 ms (5.1) @ 48 kHz
                const float width = (chMode >= 2) ? 1.24f : 1.12f;
                const float surrGain = (chMode >= 2) ? 0.34f : 0.24f;
                for (UINT32 i = 0u; i < avail; ++i)
                {
                    const float l = static_cast<float>(out[i * 2u + 0u]);
                    const float r = static_cast<float>(out[i * 2u + 1u]);
                    const float mid = 0.5f * (l + r);
                    const float side = 0.5f * (l - r);
                    s_lfeLp += 0.04f * (mid - s_lfeLp);
                    const size_t readIdx = (s_delIdx + 512u - delSamples) & 511u;
                    const float surrDel = s_delBuf[readIdx];
                    s_delBuf[s_delIdx] = side;
                    s_delIdx = (s_delIdx + 1u) & 511u;
                    const float outL = mid * 0.92f + s_lfeLp * 0.14f + side * width + surrDel * surrGain;
                    const float outR = mid * 0.92f + s_lfeLp * 0.14f - side * width - surrDel * surrGain;
                    out[i * 2u + 0u] = static_cast<int16_t>(std::clamp(outL, -32767.0f, 32767.0f));
                    out[i * 2u + 1u] = static_cast<int16_t>(std::clamp(outR, -32767.0f, 32767.0f));
                }
            }

            appendWav(out, avail);
            renderClient->ReleaseBuffer(avail, 0);

            if (diag)
            {
                const auto nowTime = std::chrono::steady_clock::now();
                const auto winUs = std::chrono::duration_cast<std::chrono::microseconds>(nowTime - lastStatTime).count();
                if (winUs >= 5000000)
                {
                    const size_t iopQueued = queuedFn ? queuedFn(user) : 0u;
                    std::fprintf(stderr,
                                 "[wasapi-audio] winMs=%.1f periods=%llu underrunFrames=%llu trimmed=%llu queuedNow=%zu primed=%d bufFrames=%u pulled=%llu out=%llu minQ=%zu maxQ=%zu step=%.5f minStep=%.5f maxStep=%.5f\n",
                                 static_cast<double>(winUs) / 1000.0,
                                 static_cast<unsigned long long>(statPeriods),
                                 static_cast<unsigned long long>(statUnderrunFrames),
                                 static_cast<unsigned long long>(statTrimmedFrames),
                                 iopQueued + fifoFrames(),
                                 primed ? 1 : 0,
                                 bufferFrames,
                                 static_cast<unsigned long long>(statPulledFrames),
                                 static_cast<unsigned long long>(statOutFrames),
                                 statMinQ == SIZE_MAX ? 0u : statMinQ,
                                 statMaxQ,
                                 step,
                                 statMinStep <= statMaxStep ? statMinStep : step,
                                 statMinStep <= statMaxStep ? statMaxStep : step);
                    statPeriods = 0;
                    statUnderrunFrames = 0;
                    statTrimmedFrames = 0;
                    statPulledFrames = 0;
                    statOutFrames = 0;
                    statMinQ = SIZE_MAX;
                    statMaxQ = 0;
                    statMinStep = 2.0;
                    statMaxStep = 0.0;
                    lastStatTime = nowTime;
                }
            }
        }

        if (wavFile)
        {
            const uint32_t clamped = static_cast<uint32_t>(std::min<uint64_t>(wavDataBytes, 0x7FFFFFF0ull));
            writeWavHeader(wavFile, clamped);
            std::fclose(wavFile);
            wavFile = nullptr;
        }
        client->Stop();
        if (comInit)
            CoUninitialize();
#else
        if (!IsAudioDeviceReady())
            return;

        constexpr int kFrames = 1024;
        SetAudioStreamBufferSizeDefault(kFrames);
        AudioStream stream = LoadAudioStream(48000, 16, 2);
        PlayAudioStream(stream);

        std::vector<int16_t> pcm(static_cast<size_t>(kFrames) * 2u, 0);
        while (running.load(std::memory_order_acquire))
        {
            if (IsAudioStreamProcessed(stream))
            {
                const size_t got = pullFn ? pullFn(pcm.data(), static_cast<size_t>(kFrames), user) : 0u;
                if (got < static_cast<size_t>(kFrames))
                {
                    std::fill(pcm.begin() + got * 2u, pcm.end(), static_cast<int16_t>(0));
                }
                const float vol = g_masterVolume.load(std::memory_order_relaxed);
                if (vol < 0.999f)
                {
                    for (int16_t &s : pcm)
                        s = static_cast<int16_t>(std::clamp(static_cast<int>(static_cast<float>(s) * vol), -32768, 32767));
                }
                UpdateAudioStream(stream, pcm.data(), kFrames);
            }
            else
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }

        StopAudioStream(stream);
        UnloadAudioStream(stream);
#endif
    }

    WasapiOutput::~WasapiOutput()
    {
        stop();
    }

    bool WasapiOutput::start(PullFramesFn pullFn, QueuedFramesFn queuedFn, void *user)
    {
#ifdef _WIN32
        stop();
        const char *env = std::getenv("PS2X_AUDIO");
        if (env && env[0] == '0')
            return false;

        m_impl = new Impl();
        m_impl->pullFn = pullFn;
        m_impl->queuedFn = queuedFn;
        m_impl->user = user;
        m_impl->wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!m_impl->wakeEvent)
        {
            delete m_impl;
            m_impl = nullptr;
            return false;
        }
        m_impl->running.store(true, std::memory_order_release);
        m_impl->thread = std::thread(&Impl::runLoop, m_impl);
        return true;
#else
        stop();
        const char *env = std::getenv("PS2X_AUDIO");
        if (env && env[0] == '0')
            return false;

        m_impl = new Impl();
        m_impl->pullFn = pullFn;
        m_impl->queuedFn = queuedFn;
        m_impl->user = user;
        m_impl->running.store(true, std::memory_order_release);
        m_impl->thread = std::thread(&Impl::runLoop, m_impl);
        return true;
#endif
    }

    void WasapiOutput::stop()
    {
        if (!m_impl)
            return;
        m_impl->running.store(false, std::memory_order_release);
#ifdef _WIN32
        if (m_impl->wakeEvent)
            SetEvent(m_impl->wakeEvent);
#endif
        if (m_impl->thread.joinable())
            m_impl->thread.join();
#ifdef _WIN32
        if (m_impl->wakeEvent)
            CloseHandle(m_impl->wakeEvent);
#endif
        delete m_impl;
        m_impl = nullptr;
    }
}

#ifndef _WIN32
namespace basara::remaster::audio_bridge
{
    namespace
    {
        std::mutex &musicMutex()
        {
            static std::mutex m;
            return m;
        }
        Music g_customMusic{};
        bool g_customMusicLoaded = false;
    } // namespace

    bool playCustomMusic(const char *path, float volume)
    {
        std::lock_guard<std::mutex> lock(musicMutex());
        if (g_customMusicLoaded)
        {
            if (IsAudioDeviceReady())
            {
                StopMusicStream(g_customMusic);
                UnloadMusicStream(g_customMusic);
            }
            g_customMusicLoaded = false;
        }
        if (!path || !*path || !IsAudioDeviceReady())
            return false;
        Music m = LoadMusicStream(path);
        if (m.frameCount == 0)
            return false;
        m.looping = true;
        SetMusicVolume(m, volume);
        PlayMusicStream(m);
        g_customMusic = m;
        g_customMusicLoaded = true;
        return true;
    }

    void updateCustomMusic(float volume)
    {
        std::lock_guard<std::mutex> lock(musicMutex());
        if (g_customMusicLoaded && IsAudioDeviceReady())
        {
            SetMusicVolume(g_customMusic, volume);
            UpdateMusicStream(g_customMusic);
        }
    }

    void stopCustomMusic()
    {
        std::lock_guard<std::mutex> lock(musicMutex());
        if (g_customMusicLoaded)
        {
            if (IsAudioDeviceReady())
            {
                StopMusicStream(g_customMusic);
                UnloadMusicStream(g_customMusic);
            }
            g_customMusicLoaded = false;
        }
    }
} // namespace basara::remaster::audio_bridge
#endif
