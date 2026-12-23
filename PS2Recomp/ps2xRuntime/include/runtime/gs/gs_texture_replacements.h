#pragma once

#include <array>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "runtime/mod_loader.h"

namespace ps2x::tex_repl
{
    struct TexReplKey
    {
        uint64_t tex0Hash = 0;
        uint64_t clutHash = 0;
        uint32_t metaBits = 0;

        bool operator==(const TexReplKey &rhs) const
        {
            return tex0Hash == rhs.tex0Hash && clutHash == rhs.clutHash && metaBits == rhs.metaBits;
        }
    };

    struct TexReplKeyHasher
    {
        size_t operator()(const TexReplKey &k) const noexcept
        {
            uint64_t h = k.tex0Hash ^ (k.clutHash * 0x9E3779B97F4A7C15ull);
            h ^= static_cast<uint64_t>(k.metaBits) * 0xBF58476D1CE4E5B9ull;
            h ^= h >> 33;
            return static_cast<size_t>(h);
        }
    };

    struct TextureReplacementStatus
    {
        bool dumpEnabled = false;
        bool replaceEnabled = false;
        std::string serial = "SLPM-66848";
        std::string baseDir;
        uint32_t dumpedCount = 0u;
        uint32_t indexedFiles = 0u;
        uint32_t loadedCpuCount = 0u;
        uint32_t pendingAsyncCount = 0u;
        uint32_t activeGlCount = 0u;
        uint64_t glBytes = 0u;
        std::string lastDumpedFile;
        std::string lastReplacedFile;
    };

    TextureReplacementStatus getStatus();
} // namespace ps2x::tex_repl

#ifdef PS2_GS_TEX_REPL_IMPL

extern "C"
{
    unsigned char *stbi_load_from_memory(const unsigned char *buffer,
                                         int len,
                                         int *x,
                                         int *y,
                                         int *channels_in_file,
                                         int desired_channels);
    void stbi_image_free(void *retval_from_stbi_load);
    int stbi_write_png(const char *filename,
                       int w,
                       int h,
                       int comp,
                       const void *data,
                       int stride_in_bytes);
}

namespace ps2x::tex_repl
{
    namespace
    {
        struct StatusBridge
        {
            std::mutex mutex;
            TextureReplacementStatus snap;
        };

        StatusBridge &statusBridge()
        {
            static StatusBridge b;
            return b;
        }

        inline uint32_t makeMetaBits(uint8_t psm, uint8_t tw, uint8_t th, uint8_t ta0, bool aem, uint8_t ta1)
        {
            return (static_cast<uint32_t>(psm & 0x3Fu)) |
                   (static_cast<uint32_t>(tw & 0xFu) << 6u) |
                   (static_cast<uint32_t>(th & 0xFu) << 10u) |
                   (static_cast<uint32_t>(ta0 & 0xFFu) << 15u) |
                   ((aem ? 1u : 0u) << 23u) |
                   (static_cast<uint32_t>(ta1 & 0xFFu) << 24u);
        }

        inline bool keyHasPalette(const TexReplKey &k)
        {
            const uint8_t psm = static_cast<uint8_t>(k.metaBits & 0x3Fu);
            return psm == 0x13u || psm == 0x14u || psm == 0x1Bu || psm == 0x24u || psm == 0x2Cu;
        }

        inline std::string formatPngName(const TexReplKey &k)
        {
            char buf[96]{};
            if (keyHasPalette(k))
            {
                std::snprintf(buf, sizeof(buf), "%llx-%llx-%08x.png",
                              static_cast<unsigned long long>(k.tex0Hash),
                              static_cast<unsigned long long>(k.clutHash),
                              k.metaBits);
            }
            else
            {
                std::snprintf(buf, sizeof(buf), "%llx-%08x.png",
                              static_cast<unsigned long long>(k.tex0Hash),
                              k.metaBits);
            }
            return std::string(buf);
        }

        inline bool parsePngReplacementName(const std::string &filename, TexReplKey &outKey)
        {
            unsigned long long t0 = 0, cl = 0;
            unsigned int bits = 0;
            char dot = '\0';
            if (std::sscanf(filename.c_str(), "%llx-%llx-%08x%c", &t0, &cl, &bits, &dot) == 4 && dot == '.')
            {
                outKey.tex0Hash = t0;
                outKey.clutHash = cl;
                outKey.metaBits = static_cast<uint32_t>(bits);
                return true;
            }
            if (std::sscanf(filename.c_str(), "%llx-%08x%c", &t0, &bits, &dot) == 3 && dot == '.')
            {
                outKey.tex0Hash = t0;
                outKey.clutHash = 0u;
                outKey.metaBits = static_cast<uint32_t>(bits);
                return true;
            }
            return false;
        }
    } // namespace

    TextureReplacementStatus getStatus()
    {
        auto &b = statusBridge();
        std::lock_guard<std::mutex> lock(b.mutex);
        return b.snap;
    }

    struct ReadyReplacementCpu
    {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint8_t> rgba;
        bool alphaRescaled = false;
        std::string filename;
    };

    class TextureReplacementManager
    {
    public:
        ~TextureReplacementManager()
        {
            shutdown();
        }

        std::string baseTexturesDir() const
        {
            if (const char *envDir = std::getenv("BASARA_TEXTURES_DIR"); envDir && *envDir)
            {
                return (std::filesystem::path(envDir) / m_serial).generic_string();
            }
            return (basara::recomp_launcher::dataPath("textures") / m_serial).generic_string();
        }

        void syncConfig(bool dumpOn, bool replaceOn, uint64_t reloadSeq)
        {
            const bool needWorker = dumpOn || replaceOn;
            if (needWorker && !m_workerRunning)
                startWorker();
            else if (!needWorker && m_workerRunning)
                stopWorker();

            if (!dumpOn && m_dumpEnabled)
            {
                std::lock_guard<std::mutex> lk(m_dataMutex);
                m_dumpedSet.clear();
            }

            const bool reloadTriggered = (reloadSeq != m_lastReloadSeq);
            const bool replaceTurnedOn = (replaceOn && !m_replaceEnabled);
            const bool replaceTurnedOff = (!replaceOn && m_replaceEnabled);

            m_dumpEnabled = dumpOn;
            m_replaceEnabled = replaceOn;
            m_lastReloadSeq = reloadSeq;

            if (replaceTurnedOff)
            {
                clearReplacementCpuState();
            }
            else if (replaceOn && (replaceTurnedOn || reloadTriggered))
            {
                reloadReplacementMap();
            }

            publishStatus(0u, 0u);
        }

        void shutdown()
        {
            stopWorker();
            clearReplacementCpuState();
            {
                std::lock_guard<std::mutex> lk(m_dataMutex);
                m_dumpedSet.clear();
            }
            m_dumpEnabled = false;
            m_replaceEnabled = false;
            publishStatus(0u, 0u);
        }

        bool hasReplacementFiles() const
        {
            return m_hasAnyReplacements.load(std::memory_order_acquire);
        }

        bool isDumped(const TexReplKey &key)
        {
            std::lock_guard<std::mutex> lk(m_dataMutex);
            return m_dumpedSet.find(key) != m_dumpedSet.end() ||
                   m_replacementFiles.find(key) != m_replacementFiles.end();
        }

        void queueDumpDirect(uint64_t tex0Hash,
                             uint32_t metaBits,
                             uint32_t width,
                             uint32_t height,
                             const std::vector<uint32_t> &rgbaPixels)
        {
            if (!m_dumpEnabled || tex0Hash == 0u || width == 0u || height == 0u || rgbaPixels.empty())
                return;
            TexReplKey key{tex0Hash, 0u, metaBits};
            {
                std::lock_guard<std::mutex> lk(m_dataMutex);
                if (m_dumpedSet.find(key) != m_dumpedSet.end() ||
                    m_replacementFiles.find(key) != m_replacementFiles.end())
                    return;
                m_dumpedSet.insert(key);
            }

            const std::string outPath = ensureDumpFilePath(key);
            if (outPath.empty())
                return;

            std::vector<uint8_t> bytes(rgbaPixels.size() * sizeof(uint32_t));
            std::memcpy(bytes.data(), rgbaPixels.data(), bytes.size());

            enqueueWork([this, outPath, width, height, px = std::move(bytes)]() {
                if (stbi_write_png(outPath.c_str(),
                                   static_cast<int>(width),
                                   static_cast<int>(height),
                                   4,
                                   px.data(),
                                   static_cast<int>(width * 4u)) != 0)
                {
                    std::lock_guard<std::mutex> lk(m_dataMutex);
                    m_lastDumpedFile = outPath;
                }
            }, false);
        }

        void queueDumpIndexed(uint64_t tex0Hash,
                              uint64_t clutHash,
                              uint32_t metaBits,
                              uint32_t width,
                              uint32_t height,
                              std::vector<uint8_t> indices,
                              const std::array<uint32_t, 256> &paletteColors)
        {
            if (!m_dumpEnabled || tex0Hash == 0u || width == 0u || height == 0u || indices.empty())
                return;
            TexReplKey key{tex0Hash, clutHash, metaBits};
            {
                std::lock_guard<std::mutex> lk(m_dataMutex);
                if (m_dumpedSet.find(key) != m_dumpedSet.end() ||
                    m_replacementFiles.find(key) != m_replacementFiles.end())
                    return;
                m_dumpedSet.insert(key);
            }

            const std::string outPath = ensureDumpFilePath(key);
            if (outPath.empty())
                return;

            enqueueWork([this, outPath, width, height, idx = std::move(indices), pal = paletteColors]() {
                std::vector<uint32_t> rgba(idx.size());
                for (size_t i = 0; i < idx.size(); ++i)
                {
                    rgba[i] = pal[idx[i]];
                }
                if (stbi_write_png(outPath.c_str(),
                                   static_cast<int>(width),
                                   static_cast<int>(height),
                                   4,
                                   rgba.data(),
                                   static_cast<int>(width * 4u)) != 0)
                {
                    std::lock_guard<std::mutex> lk(m_dataMutex);
                    m_lastDumpedFile = outPath;
                }
            }, false);
        }

        // Fast non-blocking lookup: checks exact (tex0, clut, meta), then wildcard CLUT (tex0, 0, meta).
        // Returns true if a replacement exists for this key (even if still loading asynchronously).
        // If decoded CPU RGBA is ready, populates outReady and moves ownership to the caller (for GL upload).
        bool resolveReplacement(const TexReplKey &queryKey,
                                TexReplKey &outMatchedKey,
                                bool &outReadyCpu,
                                ReadyReplacementCpu &outCpuTex,
                                bool allowCpuTake = true)
        {
            outReadyCpu = false;
            if (!m_replaceEnabled || !m_hasAnyReplacements.load(std::memory_order_acquire))
                return false;

            std::string filePath;
            {
                std::lock_guard<std::mutex> lk(m_dataMutex);
                auto fit = m_replacementFiles.find(queryKey);
                if (fit == m_replacementFiles.end() && queryKey.clutHash != 0u)
                {
                    TexReplKey noClutKey = queryKey;
                    noClutKey.clutHash = 0u;
                    fit = m_replacementFiles.find(noClutKey);
                }
                if (fit == m_replacementFiles.end())
                    return false;

                outMatchedKey = fit->first;
                filePath = fit->second;

                auto rit = m_readyCpuCache.find(outMatchedKey);
                if (rit != m_readyCpuCache.end())
                {
                    if (!allowCpuTake)
                        return true;
                    outCpuTex = std::move(rit->second);
                    m_readyCpuCache.erase(rit);
                    m_loadedCount.store(static_cast<uint32_t>(m_readyCpuCache.size()), std::memory_order_relaxed);
                    outReadyCpu = true;
                    return true;
                }

                if (m_pendingKeys.find(outMatchedKey) != m_pendingKeys.end())
                    return true;

                m_pendingKeys.insert(outMatchedKey);
            }

            enqueueAsyncDecode(outMatchedKey, filePath, true);
            return true;
        }

        void reloadReplacementMap()
        {
            clearReplacementCpuState();
            if (!m_replaceEnabled)
                return;

            if (!m_workerRunning)
                startWorker();

            const std::filesystem::path baseDir = baseTexturesDir();
            const std::filesystem::path replDir = baseDir / "replacements";
            std::error_code ec;
            std::filesystem::create_directories(baseDir / "dumps", ec);
            std::filesystem::create_directories(replDir, ec);

            std::vector<std::pair<TexReplKey, std::string>> discovered;
            auto scanFolder = [&](const std::filesystem::path &dir)
            {
                if (!std::filesystem::exists(dir, ec))
                    return;
                for (std::filesystem::recursive_directory_iterator it(dir, ec), end; it != end && !ec; it.increment(ec))
                {
                    if (!it->is_regular_file(ec))
                        continue;
                    std::string ext = it->path().extension().string();
                    for (char &ch : ext)
                        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    if (ext != ".png")
                        continue;

                    TexReplKey key{};
                    if (parsePngReplacementName(it->path().filename().string(), key))
                    {
                        discovered.emplace_back(key, it->path().generic_string());
                    }
                }
            };
            for (const auto &modTexDir : basara::mods::activeTextureDirs())
                scanFolder(modTexDir);
            scanFolder(replDir);

            {
                std::lock_guard<std::mutex> lk(m_dataMutex);
                for (auto &kv : discovered)
                {
                    m_replacementFiles.emplace(kv.first, kv.second);
                }
                m_hasAnyReplacements.store(!m_replacementFiles.empty(), std::memory_order_release);
            }

            // On-demand async decode happens inside resolveReplacement() so startup and F1 toggles never queue all 1,600+ PNGs at once.
            if (!discovered.empty())
            {
                std::fprintf(stderr, "[gs-tex] indexed %zu replacement PNG(s) in %s\n",
                             discovered.size(), replDir.generic_string().c_str());
            }
        }

        void publishStatus(uint32_t activeGlCount, uint64_t glBytes)
        {
            TextureReplacementStatus st{};
            st.dumpEnabled = m_dumpEnabled;
            st.replaceEnabled = m_replaceEnabled;
            st.serial = m_serial;
            st.baseDir = baseTexturesDir();
            st.activeGlCount = activeGlCount;
            st.glBytes = glBytes;
            {
                std::lock_guard<std::mutex> lk(m_dataMutex);
                st.dumpedCount = static_cast<uint32_t>(m_dumpedSet.size());
                st.indexedFiles = static_cast<uint32_t>(m_replacementFiles.size());
                st.loadedCpuCount = static_cast<uint32_t>(m_readyCpuCache.size());
                st.pendingAsyncCount = static_cast<uint32_t>(m_pendingKeys.size());
                st.lastDumpedFile = m_lastDumpedFile;
                st.lastReplacedFile = m_lastReplacedFile;
            }
            auto &b = statusBridge();
            std::lock_guard<std::mutex> lock(b.mutex);
            b.snap = std::move(st);
        }

        void noteReplacedFile(const std::string &path)
        {
            std::lock_guard<std::mutex> lk(m_dataMutex);
            m_lastReplacedFile = path;
        }

    private:
        std::string m_serial = "SLPM-66848";
        bool m_dumpEnabled = false;
        bool m_replaceEnabled = false;
        uint64_t m_lastReloadSeq = 0;

        std::atomic<bool> m_hasAnyReplacements{false};
        std::atomic<uint32_t> m_loadedCount{0};
        std::atomic<uint64_t> m_generation{0};

        std::mutex m_dataMutex;
        std::unordered_set<TexReplKey, TexReplKeyHasher> m_dumpedSet;
        std::unordered_map<TexReplKey, std::string, TexReplKeyHasher> m_replacementFiles;
        std::unordered_map<TexReplKey, ReadyReplacementCpu, TexReplKeyHasher> m_readyCpuCache;
        std::unordered_set<TexReplKey, TexReplKeyHasher> m_pendingKeys;
        std::string m_lastDumpedFile;
        std::string m_lastReplacedFile;

        std::mutex m_workerMutex;
        std::condition_variable m_workerCv;
        std::deque<std::function<void()>> m_workerQueue;
        std::vector<std::thread> m_workers;
        bool m_workerRunning = false;

        std::string ensureDumpFilePath(const TexReplKey &key) const
        {
            const std::filesystem::path base = baseTexturesDir();
            const std::filesystem::path dumpsDir = base / "dumps";
            const std::filesystem::path replDir = base / "replacements";
            std::error_code ec;
            if (!std::filesystem::exists(dumpsDir, ec))
            {
                std::filesystem::create_directories(dumpsDir, ec);
                std::filesystem::create_directories(replDir, ec);
            }
            const std::filesystem::path file = dumpsDir / formatPngName(key);
            if (std::filesystem::exists(file, ec))
                return {};
            return file.generic_string();
        }

        void enqueueAsyncDecode(const TexReplKey &key, const std::string &path, bool highPriority)
        {
            const uint64_t gen = m_generation.load(std::memory_order_acquire);
            enqueueWork([this, key, path, gen]() {
                if (m_generation.load(std::memory_order_acquire) != gen)
                    return;

                ReadyReplacementCpu decoded;
                bool ok = false;

                std::ifstream in(path, std::ios::binary | std::ios::ate);
                if (in.is_open())
                {
                    const std::streamsize sz = in.tellg();
                    if (sz > 0 && sz < 64 * 1024 * 1024)
                    {
                        in.seekg(0, std::ios::beg);
                        std::vector<uint8_t> raw(static_cast<size_t>(sz));
                        if (in.read(reinterpret_cast<char *>(raw.data()), sz))
                        {
                            int w = 0, h = 0, comp = 0;
                            unsigned char *px = stbi_load_from_memory(raw.data(),
                                                                      static_cast<int>(raw.size()),
                                                                      &w,
                                                                      &h,
                                                                      &comp,
                                                                      4);
                            if (px && w > 0 && h > 0)
                            {
                                const size_t byteLen = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
                                decoded.width = static_cast<uint32_t>(w);
                                decoded.height = static_cast<uint32_t>(h);
                                decoded.rgba.assign(px, px + byteLen);
                                decoded.filename = path;

                                // Detect standard 0..255 PC alpha and rescale cleanly to PS2 GS 0..128 alpha scale.
                                uint8_t maxAlpha = 0u;
                                for (size_t i = 3u; i < byteLen; i += 4u)
                                {
                                    if (decoded.rgba[i] > maxAlpha)
                                        maxAlpha = decoded.rgba[i];
                                }
                                if (maxAlpha > 128u)
                                {
                                    decoded.alphaRescaled = true;
                                    for (size_t i = 3u; i < byteLen; i += 4u)
                                    {
                                        decoded.rgba[i] = static_cast<uint8_t>((static_cast<uint32_t>(decoded.rgba[i]) + 1u) >> 1u);
                                    }
                                }
                                ok = true;
                            }
                            if (px)
                                stbi_image_free(px);
                        }
                    }
                }

                std::lock_guard<std::mutex> lk(m_dataMutex);
                if (m_generation.load(std::memory_order_acquire) != gen)
                    return;
                m_pendingKeys.erase(key);
                if (ok && m_replaceEnabled &&
                    m_replacementFiles.find(key) != m_replacementFiles.end())
                {
                    m_readyCpuCache[key] = std::move(decoded);
                    m_loadedCount.store(static_cast<uint32_t>(m_readyCpuCache.size()), std::memory_order_relaxed);
                    static const bool s_texLog = []() {
                        const char *e = std::getenv("BASARA_TEX_LOG");
                        return e != nullptr && e[0] != '\0' && e[0] != '0';
                    }();
                    if (s_texLog)
                    {
                        std::fprintf(stderr, "[gs-tex] async decoded replacement %s (%ux%u, alpha=%s)\n",
                                     path.c_str(),
                                     m_readyCpuCache[key].width,
                                     m_readyCpuCache[key].height,
                                     m_readyCpuCache[key].alphaRescaled ? "255->128" : "ps2-128");
                    }
                }
            }, highPriority);
        }

        void clearReplacementCpuState()
        {
            m_generation.fetch_add(1u, std::memory_order_acq_rel);
            m_hasAnyReplacements.store(false, std::memory_order_release);
            std::lock_guard<std::mutex> lk(m_dataMutex);
            m_replacementFiles.clear();
            m_readyCpuCache.clear();
            m_pendingKeys.clear();
            m_loadedCount.store(0u, std::memory_order_relaxed);
        }

        void startWorker()
        {
            std::lock_guard<std::mutex> lk(m_workerMutex);
            if (m_workerRunning)
                return;
            m_workerRunning = true;
            const unsigned hc = std::thread::hardware_concurrency();
            const size_t workerCount = (hc >= 4u) ? 2u : 1u;
            m_workers.reserve(workerCount);
            for (size_t i = 0; i < workerCount; ++i)
            {
                m_workers.emplace_back([this]() {
                    for (;;)
                    {
                        std::function<void()> task;
                        {
                            std::unique_lock<std::mutex> ul(m_workerMutex);
                            m_workerCv.wait(ul, [this]() {
                                return !m_workerRunning || !m_workerQueue.empty();
                            });
                            if (!m_workerRunning && m_workerQueue.empty())
                                break;
                            task = std::move(m_workerQueue.front());
                            m_workerQueue.pop_front();
                        }
                        if (task)
                            task();
                    }
                });
            }
        }

        void stopWorker()
        {
            std::vector<std::thread> toJoin;
            {
                std::lock_guard<std::mutex> lk(m_workerMutex);
                if (!m_workerRunning && m_workers.empty())
                    return;
                m_workerRunning = false;
                m_workerQueue.clear();
                toJoin.swap(m_workers);
            }
            m_workerCv.notify_all();
            for (std::thread &t : toJoin)
            {
                if (t.joinable())
                    t.join();
            }
        }

        void enqueueWork(std::function<void()> fn, bool highPriority)
        {
            {
                std::lock_guard<std::mutex> lk(m_workerMutex);
                if (!m_workerRunning)
                    return;
                if (highPriority)
                    m_workerQueue.push_front(std::move(fn));
                else
                    m_workerQueue.push_back(std::move(fn));
            }
            m_workerCv.notify_one();
        }
    };
} // namespace ps2x::tex_repl

#endif // PS2_GS_TEX_REPL_IMPL
