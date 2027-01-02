#include "ps2_iop_host.h"

#include "ps2_runtime.h"
#include "ps2_stubs.h"
#include "ps2_syscalls.h"
#include "Kernel/Stubs/SIF.h"
#include "Kernel/Stubs/Helpers/ISO9660.h"
#include "runtime/host_archive_cache.h"
#include "runtime/mod_loader.h"
#include "runtime/ps2_memory.h"
#include "Kernel/Stubs/MemoryCard.h"
#include "ps2_runtime_macros.h"
#include "Kernel/Syscalls/Helpers/Path.h"
#include "Kernel/Syscalls/Helpers/State.h"
#include "Kernel/Syscalls/Helpers/Loader.h"
#include "Kernel/Syscalls/Helpers/Runtime.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <limits>
#include <list>
#include <memory>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef NOGDI
#define NOGDI
#endif
#ifndef NOUSER
#define NOUSER
#endif
#include <windows.h>
#endif

#include "ThreadNaming.h"

#if !defined(_WIN32)
#include <sys/types.h>
#endif

namespace ps2x::io_cache
{
    namespace
    {
        class HostArchiveCacheImpl
        {
        public:
            static constexpr size_t kBlockSize = 262144u;        // 256 KB
            static constexpr size_t kMaxBlocks = 256u;           // 64 MB RAM cache
            static constexpr size_t kBypassThreshold = 1048576u; // > 1 MB bulk read bypasses cache
            static constexpr size_t kMaxOpenHandles = 32u;

            static HostArchiveCacheImpl &instance()
            {
                static HostArchiveCacheImpl s_instance;
                return s_instance;
            }

            ~HostArchiveCacheImpl()
            {
                shutdown();
            }

            void registerIsoSlice(const std::filesystem::path &virtualPath,
                                  const std::filesystem::path &isoPath,
                                  uint64_t baseOffsetBytes,
                                  uint64_t sizeBytes)
            {
                const std::string key = normalizePathKey(virtualPath);
                if (key.empty() || isoPath.empty())
                {
                    return;
                }
                std::lock_guard<std::mutex> lock(m_fileMutex);
                m_isoSlices[key] = IsoSlice{isoPath, baseOffsetBytes, sizeBytes};
            }

            void shutdown()
            {
                {
                    std::lock_guard<std::mutex> lock(m_prefetchMutex);
                    m_stopPrefetch = true;
                }
                m_prefetchCv.notify_all();
                if (m_prefetchThread.joinable())
                {
                    m_prefetchThread.join();
                }
                std::lock_guard<std::mutex> lock(m_fileMutex);
                m_lastFile.reset();
                m_openFiles.clear();
                m_isoSlices.clear();
            }

            bool fileSize(const std::filesystem::path &path, uint64_t &sizeOut)
            {
                auto file = resolveFile(path);
                if (!file || !file->valid())
                {
                    sizeOut = 0u;
                    return false;
                }
                sizeOut = file->size;
                return true;
            }

            bool tryReadCached(const std::filesystem::path &path,
                               uint64_t offsetBytes,
                               uint8_t *dst,
                               size_t byteCount)
            {
                if (byteCount == 0u)
                {
                    return true;
                }
                if (!dst || byteCount > kBypassThreshold)
                {
                    return false;
                }
                auto file = resolveFile(path);
                if (!file || !file->valid() || offsetBytes >= file->size)
                {
                    return false;
                }
                const uint64_t avail = file->size - offsetBytes;
                const size_t wanted = static_cast<size_t>(std::min<uint64_t>(byteCount, avail));
                if (tryReadModOverride(file, offsetBytes, dst, byteCount))
                {
                    return true;
                }
                const uint64_t firstBlock = offsetBytes / kBlockSize;
                const uint64_t lastBlock = (offsetBytes + wanted - 1u) / kBlockSize;

                {
                    std::lock_guard<std::mutex> lock(m_cacheMutex);
                    for (uint64_t blk = firstBlock; blk <= lastBlock; ++blk)
                    {
                        if (m_blockIndex.find(BlockKey{file->id, blk}) == m_blockIndex.end())
                        {
                            return false;
                        }
                    }

                    size_t copied = 0u;
                    for (uint64_t blk = firstBlock; blk <= lastBlock; ++blk)
                    {
                        auto it = m_blockIndex.find(BlockKey{file->id, blk});
                        auto &blkPtr = *(it->second);
                        if (blkPtr->prefetched)
                        {
                            blkPtr->prefetched = false;
                            m_prefetchHits.fetch_add(1u, std::memory_order_relaxed);
                        }
                        touchLruLocked(it->second);
                        const uint64_t blkStart = blk * kBlockSize;
                        const size_t inside = (blk == firstBlock) ? static_cast<size_t>(offsetBytes - blkStart) : 0u;
                        const size_t availInBlk = blkPtr->validBytes > inside ? blkPtr->validBytes - inside : 0u;
                        const size_t canCopy = std::min<size_t>(availInBlk, wanted - copied);
                        if (canCopy > 0u)
                        {
                            std::memcpy(dst + copied, blkPtr->data.data() + inside, canCopy);
                            copied += canCopy;
                        }
                    }
                    m_cacheHits.fetch_add(1u, std::memory_order_relaxed);
                }

                if (wanted < byteCount)
                {
                    std::memset(dst + wanted, 0, byteCount - wanted);
                }
                enqueuePrefetchBlocks(file, lastBlock + 1u, file->isArchive ? 2u : 1u);
                maybeLogStats();
                return true;
            }

            bool readRange(const std::filesystem::path &path,
                           uint64_t offsetBytes,
                           uint8_t *dst,
                           size_t byteCount,
                           bool *allFromCacheOut)
            {
                if (allFromCacheOut)
                {
                    *allFromCacheOut = false;
                }
                if (!dst)
                {
                    return false;
                }
                if (byteCount == 0u)
                {
                    if (allFromCacheOut)
                    {
                        *allFromCacheOut = true;
                    }
                    return true;
                }

                auto file = resolveFile(path);
                if (!file || !file->valid())
                {
                    std::memset(dst, 0, byteCount);
                    return false;
                }
                if (offsetBytes >= file->size)
                {
                    std::memset(dst, 0, byteCount);
                    return true;
                }

                const uint64_t avail = file->size - offsetBytes;
                const size_t wanted = static_cast<size_t>(std::min<uint64_t>(byteCount, avail));

                if (tryReadModOverride(file, offsetBytes, dst, byteCount))
                {
                    if (allFromCacheOut)
                        *allFromCacheOut = true;
                    return true;
                }

                if (byteCount > kBypassThreshold)
                {
                    const auto t0 = std::chrono::steady_clock::now();
                    size_t got = 0u;
                    const bool ok = preadRaw(*file, offsetBytes, dst, wanted, got);
                    const uint64_t dtUs = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count());
                    m_syncReadUs.fetch_add(dtUs, std::memory_order_relaxed);
                    updateMaxUs(m_maxReadUs, dtUs);
                    if (got < byteCount)
                    {
                        std::memset(dst + got, 0, byteCount - got);
                    }
                    maybeLogStats();
                    return ok;
                }

                const uint64_t firstBlock = offsetBytes / kBlockSize;
                const uint64_t lastBlock = (offsetBytes + wanted - 1u) / kBlockSize;
                size_t copied = 0u;
                bool allHits = true;

                for (uint64_t blk = firstBlock; blk <= lastBlock; ++blk)
                {
                    if (!readOneBlock(file, blk, offsetBytes, wanted, dst, copied, allHits, false))
                    {
                        std::memset(dst, 0, byteCount);
                        return false;
                    }
                }

                if (wanted < byteCount)
                {
                    std::memset(dst + wanted, 0, byteCount - wanted);
                }
                if (allFromCacheOut)
                {
                    *allFromCacheOut = allHits;
                }
                if (allHits)
                {
                    m_cacheHits.fetch_add(1u, std::memory_order_relaxed);
                }
                else
                {
                    m_cacheMisses.fetch_add(1u, std::memory_order_relaxed);
                }
                enqueuePrefetchBlocks(file, lastBlock + 1u, file->isArchive ? 2u : 1u);
                maybeLogStats();
                return true;
            }

            void enqueuePrefetch(const std::filesystem::path &path, uint64_t offsetBytes, size_t byteCount)
            {
                if (byteCount == 0u)
                {
                    return;
                }
                auto file = resolveFile(path);
                if (!file || !file->valid() || offsetBytes >= file->size)
                {
                    return;
                }
                const uint64_t clamped = std::min<uint64_t>(byteCount, file->size - offsetBytes);
                const uint64_t firstBlock = offsetBytes / kBlockSize;
                const uint64_t lastBlock = (offsetBytes + clamped - 1u) / kBlockSize;
                const uint64_t count = std::min<uint64_t>(lastBlock - firstBlock + 1u, 4u);
                enqueuePrefetchBlocks(file, firstBlock, static_cast<size_t>(count));
            }

            bool getAfsSubfileRange(const std::filesystem::path &path,
                                    uint32_t fid,
                                    uint64_t &offsetOut,
                                    uint32_t &sizeOut)
            {
                offsetOut = 0u;
                sizeOut = 0u;
                auto file = resolveFile(path);
                if (!file || !file->valid())
                {
                    return false;
                }
                ensureAfsTable(file);

                if (!file->hasAfsTable || fid >= file->afsEntries.size())
                {
                    return false;
                }
                offsetOut = file->afsEntries[fid].offset;
                sizeOut = file->afsEntries[fid].size;
                return offsetOut > 0u && sizeOut > 0u;
            }

            bool findAfsSubfileByOffset(const std::filesystem::path &path,
                                        uint64_t offsetBytes,
                                        uint32_t &fidOut,
                                        uint32_t &sizeOut)
            {
                fidOut = 0u;
                sizeOut = 0u;
                auto file = resolveFile(path);
                if (!file || !file->valid())
                    return false;
                ensureAfsTable(file);
                if (!file->hasAfsTable || file->afsEntries.empty())
                    return false;

                for (size_t i = 0; i < file->afsEntries.size(); ++i)
                {
                    const auto &e = file->afsEntries[i];
                    if (e.offset == 0u || e.size == 0u)
                        continue;
                    const uint64_t start = e.offset;
                    const uint64_t alignedEnd = start + ((static_cast<uint64_t>(e.size) + 2047ull) & ~2047ull);
                    if (offsetBytes >= start && offsetBytes < alignedEnd)
                    {
                        fidOut = static_cast<uint32_t>(i);
                        sizeOut = e.size;
                        return true;
                    }
                    if (start > offsetBytes && i > 0)
                        break;
                }
                return false;
            }

        private:
            struct AfsEntry
            {
                uint32_t offset = 0u;
                uint32_t size = 0u;
            };

            struct AfsModSpan
            {
                uint64_t startOff = 0u;
                uint64_t endOff = 0u;
                std::filesystem::path modPath;
            };

            struct OpenFile
            {
                uint64_t id = 0u;
                std::string key;
                std::filesystem::path path;
                uint64_t baseOffset = 0u;
                uint64_t size = 0u;
                bool isArchive = false;
#if defined(_WIN32)
                HANDLE handle = INVALID_HANDLE_VALUE;
#else
                std::FILE *fp = nullptr;
                std::mutex posixMutex;
#endif
                std::once_flag afsOnce;
                bool hasAfsTable = false;
                std::vector<AfsEntry> afsEntries;
                std::mutex modMutex;
                std::atomic<uint64_t> modSeqBuilt{UINT64_MAX};
                std::vector<AfsModSpan> modSpans;

                bool valid() const noexcept
                {
#if defined(_WIN32)
                    return handle != INVALID_HANDLE_VALUE;
#else
                    return fp != nullptr;
#endif
                }

                ~OpenFile()
                {
#if defined(_WIN32)
                    if (handle != INVALID_HANDLE_VALUE)
                    {
                        ::CloseHandle(handle);
                        handle = INVALID_HANDLE_VALUE;
                    }
#else
                    if (fp)
                    {
                        std::fclose(fp);
                        fp = nullptr;
                    }
#endif
                }
            };

            void ensureAfsTable(const std::shared_ptr<OpenFile> &file)
            {
                std::call_once(file->afsOnce, [this, file]()
                {
                    std::array<uint8_t, 8u> hdr{};
                    if (!readRange(file->path, 0u, hdr.data(), hdr.size(), nullptr))
                    {
                        return;
                    }
                    if (hdr[0] != 'A' || hdr[1] != 'F' || hdr[2] != 'S')
                    {
                        return;
                    }
                    const uint32_t count = static_cast<uint32_t>(hdr[4]) |
                                           (static_cast<uint32_t>(hdr[5]) << 8u) |
                                           (static_cast<uint32_t>(hdr[6]) << 16u) |
                                           (static_cast<uint32_t>(hdr[7]) << 24u);
                    if (count == 0u || count > 0x20000u)
                    {
                        return;
                    }
                    std::vector<uint8_t> raw(static_cast<size_t>(count) * 8u);
                    if (!readRange(file->path, 8u, raw.data(), raw.size(), nullptr))
                    {
                        return;
                    }
                    file->afsEntries.resize(count);
                    for (uint32_t i = 0u; i < count; ++i)
                    {
                        const uint8_t *p = raw.data() + static_cast<size_t>(i) * 8u;
                        file->afsEntries[i].offset = static_cast<uint32_t>(p[0]) |
                                                     (static_cast<uint32_t>(p[1]) << 8u) |
                                                     (static_cast<uint32_t>(p[2]) << 16u) |
                                                     (static_cast<uint32_t>(p[3]) << 24u);
                        file->afsEntries[i].size = static_cast<uint32_t>(p[4]) |
                                                   (static_cast<uint32_t>(p[5]) << 8u) |
                                                   (static_cast<uint32_t>(p[6]) << 16u) |
                                                   (static_cast<uint32_t>(p[7]) << 24u);
                    }
                    file->hasAfsTable = true;
                });
            }

            void ensureModSpans(const std::shared_ptr<OpenFile> &file)
            {
                if (!file->isArchive || !file->hasAfsTable)
                    return;
                const uint64_t curSeq = basara::settings::modsReloadSeq();
                if (file->modSeqBuilt.load(std::memory_order_acquire) == curSeq)
                    return;

                std::lock_guard<std::mutex> lock(file->modMutex);
                if (file->modSeqBuilt.load(std::memory_order_relaxed) == curSeq)
                    return;

                std::vector<AfsModSpan> spans;
                if (basara::settings::modsEnabled())
                {
                    const std::string stem = basara::mods::upperCopy(file->path.stem().string());
                    const auto overrides = basara::mods::getArchiveOverrides(stem);
                    for (const auto &ov : overrides)
                    {
                        if (ov.first >= file->afsEntries.size())
                            continue;
                        const auto &e = file->afsEntries[ov.first];
                        if (e.offset == 0u || e.size == 0u)
                            continue;
                        const uint64_t alignedSize = (static_cast<uint64_t>(e.size) + 2047ull) & ~2047ull;
                        spans.push_back(AfsModSpan{
                            static_cast<uint64_t>(e.offset),
                            static_cast<uint64_t>(e.offset) + alignedSize,
                            ov.second});
                    }
                    std::sort(spans.begin(), spans.end(), [](const AfsModSpan &a, const AfsModSpan &b) {
                        return a.startOff < b.startOff;
                    });
                }
                file->modSpans = std::move(spans);
                file->modSeqBuilt.store(curSeq, std::memory_order_release);
            }

            bool tryReadModOverride(const std::shared_ptr<OpenFile> &file, uint64_t offsetBytes, uint8_t *dst, size_t byteCount)
            {
                if (!file->isArchive || !file->hasAfsTable || offsetBytes < 8u)
                    return false;
                ensureModSpans(file);
                if (file->modSpans.empty())
                    return false;

                std::lock_guard<std::mutex> lock(file->modMutex);
                auto it = std::upper_bound(
                    file->modSpans.begin(),
                    file->modSpans.end(),
                    offsetBytes,
                    [](uint64_t off, const AfsModSpan &s) { return off < s.startOff; });
                if (it == file->modSpans.begin())
                    return false;
                --it;
                if (offsetBytes < it->startOff || offsetBytes >= it->endOff)
                    return false;

                const uint64_t relOff = offsetBytes - it->startOff;
                const uint64_t spanRem = it->endOff - offsetBytes;
                const size_t readWanted = static_cast<size_t>(std::min<uint64_t>(byteCount, spanRem));
                std::memset(dst, 0, byteCount);

                std::ifstream mf(it->modPath, std::ios::binary | std::ios::ate);
                if (!mf.is_open())
                    return false;
                const uint64_t modSize = static_cast<uint64_t>(mf.tellg());
                if (relOff < modSize)
                {
                    const size_t canRead = static_cast<size_t>(std::min<uint64_t>(readWanted, modSize - relOff));
                    mf.seekg(static_cast<std::streamoff>(relOff), std::ios::beg);
                    mf.read(reinterpret_cast<char *>(dst), static_cast<std::streamsize>(canRead));
                }
                return true;
            }

            struct BlockKey
            {
                uint64_t fileId = 0u;
                uint64_t blockIndex = 0u;
                bool operator==(const BlockKey &other) const noexcept
                {
                    return fileId == other.fileId && blockIndex == other.blockIndex;
                }
            };

            struct BlockKeyHash
            {
                size_t operator()(const BlockKey &k) const noexcept
                {
                    const uint64_t h = (k.fileId * 0x9E3779B97F4A7C15ull) ^ (k.blockIndex + 0x517CC1B727220A95ull);
                    return static_cast<size_t>(h ^ (h >> 32u));
                }
            };

            struct CacheBlock
            {
                BlockKey key{};
                std::vector<uint8_t> data;
                size_t validBytes = 0u;
                bool prefetched = false;
            };

            struct InFlightLoad
            {
                std::condition_variable cv;
                bool done = false;
                bool ok = false;
            };

            struct PrefetchTask
            {
                std::shared_ptr<OpenFile> file;
                uint64_t blockIndex = 0u;
            };

            using LruList = std::list<std::unique_ptr<CacheBlock>>;

            HostArchiveCacheImpl() = default;
            HostArchiveCacheImpl(const HostArchiveCacheImpl &) = delete;
            HostArchiveCacheImpl &operator=(const HostArchiveCacheImpl &) = delete;

            static std::string normalizePathKey(const std::filesystem::path &p)
            {
                std::string s = p.lexically_normal().string();
                for (char &ch : s)
                {
                    if (ch == '/')
                    {
                        ch = '\\';
                    }
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                }
                return s;
            }

            static bool hasArchiveExt(const std::filesystem::path &p)
            {
                std::string ext = p.extension().string();
                for (char &ch : ext)
                {
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                }
                return ext == ".afs" || ext == ".iso";
            }

            static void updateMaxUs(std::atomic<uint64_t> &target, uint64_t val)
            {
                uint64_t cur = target.load(std::memory_order_relaxed);
                while (val > cur && !target.compare_exchange_weak(cur, val, std::memory_order_relaxed))
                {
                }
            }

            struct IsoSlice
            {
                std::filesystem::path isoPath;
                uint64_t baseOffset = 0u;
                uint64_t sizeBytes = 0u;
            };

            std::shared_ptr<OpenFile> resolveFile(const std::filesystem::path &path)
            {
                const std::string key = normalizePathKey(path);
                if (key.empty())
                {
                    return nullptr;
                }
                bool hasSlice = false;
                IsoSlice slice{};
                {
                    std::lock_guard<std::mutex> lock(m_fileMutex);
                    if (m_lastFile && m_lastFile->key == key && m_lastFile->valid())
                    {
                        return m_lastFile;
                    }
                    auto it = m_openFiles.find(key);
                    if (it != m_openFiles.end() && it->second && it->second->valid())
                    {
                        m_lastFile = it->second;
                        return it->second;
                    }
                    auto sit = m_isoSlices.find(key);
                    if (sit != m_isoSlices.end())
                    {
                        hasSlice = true;
                        slice = sit->second;
                    }
                }

                const std::filesystem::path &backingPath = hasSlice ? slice.isoPath : path;
                auto entry = std::make_shared<OpenFile>();
                entry->key = key;
                entry->path = path;
                entry->baseOffset = hasSlice ? slice.baseOffset : 0u;
                entry->isArchive = hasArchiveExt(path);

#if defined(_WIN32)
                const std::wstring wpath = backingPath.wstring();
                HANDLE h = ::CreateFileW(wpath.c_str(),
                                         GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr,
                                         OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL,
                                         nullptr);
                if (h == INVALID_HANDLE_VALUE)
                {
                    return nullptr;
                }
                LARGE_INTEGER sz{};
                if (!::GetFileSizeEx(h, &sz) || sz.QuadPart < 0)
                {
                    ::CloseHandle(h);
                    return nullptr;
                }
                const uint64_t physSize = static_cast<uint64_t>(sz.QuadPart);
                if (hasSlice && slice.baseOffset > physSize)
                {
                    ::CloseHandle(h);
                    return nullptr;
                }
                entry->handle = h;
                entry->size = hasSlice ? std::min<uint64_t>(slice.sizeBytes, physSize - slice.baseOffset) : physSize;
#else
                std::FILE *fp = std::fopen(backingPath.string().c_str(), "rb");
                if (!fp)
                {
                    return nullptr;
                }
                std::error_code ec;
                const uint64_t physSize = std::filesystem::file_size(backingPath, ec);
                if (ec || (hasSlice && slice.baseOffset > physSize))
                {
                    std::fclose(fp);
                    return nullptr;
                }
                entry->fp = fp;
                entry->size = hasSlice ? std::min<uint64_t>(slice.sizeBytes, physSize - slice.baseOffset) : physSize;
#endif

                std::lock_guard<std::mutex> lock(m_fileMutex);
                auto existing = m_openFiles.find(key);
                if (existing != m_openFiles.end() && existing->second && existing->second->valid())
                {
                    m_lastFile = existing->second;
                    return existing->second;
                }
                if (m_openFiles.size() >= kMaxOpenHandles)
                {
                    auto victim = m_openFiles.begin();
                    for (auto it = m_openFiles.begin(); it != m_openFiles.end(); ++it)
                    {
                        if (!it->second->isArchive && victim->second->isArchive)
                        {
                            victim = it;
                        }
                    }
                    if (m_lastFile == victim->second)
                    {
                        m_lastFile.reset();
                    }
                    m_openFiles.erase(victim);
                }
                entry->id = ++m_nextFileId;
                m_openFiles.emplace(key, entry);
                m_lastFile = entry;
                return entry;
            }

            static bool preadRaw(OpenFile &file, uint64_t offset, uint8_t *dst, size_t len, size_t &bytesReadOut)
            {
                bytesReadOut = 0u;
                if (len == 0u || offset >= file.size)
                {
                    return true;
                }
                const size_t wanted = static_cast<size_t>(std::min<uint64_t>(len, file.size - offset));
#if defined(_WIN32)
                while (bytesReadOut < wanted)
                {
                    const uint64_t curOff = file.baseOffset + offset + bytesReadOut;
                    const DWORD chunk = static_cast<DWORD>(std::min<size_t>(wanted - bytesReadOut, 0x10000000u));
                    OVERLAPPED ov{};
                    ov.Offset = static_cast<DWORD>(curOff & 0xFFFFFFFFull);
                    ov.OffsetHigh = static_cast<DWORD>((curOff >> 32u) & 0xFFFFFFFFull);
                    DWORD got = 0u;
                    if (!::ReadFile(file.handle, dst + bytesReadOut, chunk, &got, &ov))
                    {
                        const DWORD err = ::GetLastError();
                        if (err == ERROR_HANDLE_EOF)
                        {
                            bytesReadOut += got;
                            break;
                        }
                        return false;
                    }
                    if (got == 0u)
                    {
                        break;
                    }
                    bytesReadOut += got;
                }
                return true;
#else
                std::lock_guard<std::mutex> lock(file.posixMutex);
                if (fseeko(file.fp, static_cast<off_t>(file.baseOffset + offset), SEEK_SET) != 0)
                {
                    std::clearerr(file.fp);
                    return false;
                }
                bytesReadOut = std::fread(dst, 1u, wanted, file.fp);
                if (bytesReadOut < wanted && std::ferror(file.fp))
                {
                    std::clearerr(file.fp);
                    return false;
                }
                return true;
#endif
            }

            void touchLruLocked(LruList::iterator it)
            {
                if (it != m_lru.begin())
                {
                    m_lru.splice(m_lru.begin(), m_lru, it);
                }
            }

            void insertBlockLocked(const BlockKey &key, std::vector<uint8_t> &&buf, size_t validBytes, bool isPrefetch)
            {
                auto existing = m_blockIndex.find(key);
                if (existing != m_blockIndex.end())
                {
                    touchLruLocked(existing->second);
                    return;
                }
                std::unique_ptr<CacheBlock> node;
                if (m_lru.size() >= kMaxBlocks)
                {
                    auto tail = std::prev(m_lru.end());
                    node = std::move(*tail);
                    m_blockIndex.erase(node->key);
                    m_lru.erase(tail);
                }
                else
                {
                    node = std::make_unique<CacheBlock>();
                }
                node->key = key;
                node->data = std::move(buf);
                node->validBytes = validBytes;
                node->prefetched = isPrefetch;
                m_lru.push_front(std::move(node));
                m_blockIndex.emplace(key, m_lru.begin());
            }

            bool readOneBlock(const std::shared_ptr<OpenFile> &file,
                              uint64_t blockIndex,
                              uint64_t reqOffset,
                              size_t reqTotal,
                              uint8_t *dst,
                              size_t &copied,
                              bool &allHits,
                              bool prefetchOnly)
            {
                const BlockKey key{file->id, blockIndex};
                std::shared_ptr<InFlightLoad> loadState;

                {
                    std::unique_lock<std::mutex> lock(m_cacheMutex);
                    for (;;)
                    {
                        auto it = m_blockIndex.find(key);
                        if (it != m_blockIndex.end())
                        {
                            if (!prefetchOnly)
                            {
                                auto &blkPtr = *(it->second);
                                if (blkPtr->prefetched)
                                {
                                    blkPtr->prefetched = false;
                                    m_prefetchHits.fetch_add(1u, std::memory_order_relaxed);
                                }
                                touchLruLocked(it->second);
                                const uint64_t blkStart = blockIndex * kBlockSize;
                                const size_t inside = (reqOffset > blkStart) ? static_cast<size_t>(reqOffset - blkStart) : 0u;
                                const size_t availInBlk = blkPtr->validBytes > inside ? blkPtr->validBytes - inside : 0u;
                                const size_t canCopy = std::min<size_t>(availInBlk, reqTotal - copied);
                                if (canCopy > 0u)
                                {
                                    std::memcpy(dst + copied, blkPtr->data.data() + inside, canCopy);
                                    copied += canCopy;
                                }
                            }
                            return true;
                        }

                        auto inf = m_inFlight.find(key);
                        if (inf == m_inFlight.end())
                        {
                            loadState = std::make_shared<InFlightLoad>();
                            m_inFlight.emplace(key, loadState);
                            break;
                        }

                        if (prefetchOnly)
                        {
                            return true;
                        }
                        allHits = false;
                        auto waitPtr = inf->second;
                        waitPtr->cv.wait(lock, [&waitPtr]()
                                         { return waitPtr->done; });
                        if (!waitPtr->ok)
                        {
                            return false;
                        }
                    }
                }

                if (!prefetchOnly)
                {
                    allHits = false;
                }

                const uint64_t blkOffset = blockIndex * kBlockSize;
                size_t got = 0u;
                bool ok = false;
                std::vector<uint8_t> buf;
                if (blkOffset < file->size)
                {
                    const size_t toRead = static_cast<size_t>(std::min<uint64_t>(kBlockSize, file->size - blkOffset));
                    buf.resize(kBlockSize);
                    const auto t0 = std::chrono::steady_clock::now();
                    ok = preadRaw(*file, blkOffset, buf.data(), toRead, got);
                    const uint64_t dtUs = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count());
                    if (prefetchOnly)
                    {
                        m_prefetchReadUs.fetch_add(dtUs, std::memory_order_relaxed);
                    }
                    else
                    {
                        m_syncReadUs.fetch_add(dtUs, std::memory_order_relaxed);
                        updateMaxUs(m_maxReadUs, dtUs);
                    }
                    if (ok && got < kBlockSize)
                    {
                        std::memset(buf.data() + got, 0, kBlockSize - got);
                    }
                }
                else
                {
                    ok = true;
                }

                if (ok && !prefetchOnly && got > 0u)
                {
                    const uint64_t blkStart = blockIndex * kBlockSize;
                    const size_t inside = (reqOffset > blkStart) ? static_cast<size_t>(reqOffset - blkStart) : 0u;
                    const size_t availInBlk = got > inside ? got - inside : 0u;
                    const size_t canCopy = std::min<size_t>(availInBlk, reqTotal - copied);
                    if (canCopy > 0u)
                    {
                        std::memcpy(dst + copied, buf.data() + inside, canCopy);
                        copied += canCopy;
                    }
                }

                {
                    std::lock_guard<std::mutex> lock(m_cacheMutex);
                    if (ok && got > 0u)
                    {
                        insertBlockLocked(key, std::move(buf), got, prefetchOnly);
                    }
                    loadState->ok = ok;
                    loadState->done = true;
                    m_inFlight.erase(key);
                }
                loadState->cv.notify_all();
                return ok;
            }

            void ensurePrefetchThread()
            {
                std::call_once(m_prefetchOnce, [this]()
                {
                    m_prefetchThread = std::thread([this]()
                    {
                        ThreadNaming::SetCurrentThreadName("BasaraIoPrefetch");
                        for (;;)
                        {
                            PrefetchTask task;
                            {
                                std::unique_lock<std::mutex> lock(m_prefetchMutex);
                                m_prefetchCv.wait(lock, [this]()
                                {
                                    return m_stopPrefetch || !m_prefetchQueue.empty();
                                });
                                if (m_stopPrefetch && m_prefetchQueue.empty())
                                {
                                    break;
                                }
                                task = std::move(m_prefetchQueue.front());
                                m_prefetchQueue.pop_front();
                            }
                            if (task.file && task.file->valid())
                            {
                                size_t dummyCopied = 0u;
                                bool dummyHits = true;
                                (void)readOneBlock(task.file, task.blockIndex, 0u, 0u, nullptr, dummyCopied, dummyHits, true);
                            }
                        }
                    });
                });
            }

            void enqueuePrefetchBlocks(const std::shared_ptr<OpenFile> &file, uint64_t startBlock, size_t count)
            {
                if (!file || !file->valid() || count == 0u)
                {
                    return;
                }
                const uint64_t maxBlock = (file->size + kBlockSize - 1u) / kBlockSize;
                if (startBlock >= maxBlock)
                {
                    return;
                }
                ensurePrefetchThread();
                bool added = false;
                {
                    std::lock_guard<std::mutex> lock(m_prefetchMutex);
                    if (m_stopPrefetch)
                    {
                        return;
                    }
                    for (size_t i = 0u; i < count; ++i)
                    {
                        const uint64_t blk = startBlock + i;
                        if (blk >= maxBlock)
                        {
                            break;
                        }
                        bool alreadyQueued = false;
                        for (const auto &q : m_prefetchQueue)
                        {
                            if (q.file && q.file->id == file->id && q.blockIndex == blk)
                            {
                                alreadyQueued = true;
                                break;
                            }
                        }
                        if (!alreadyQueued && m_prefetchQueue.size() < 24u)
                        {
                            m_prefetchQueue.push_back(PrefetchTask{file, blk});
                            added = true;
                        }
                    }
                }
                if (added)
                {
                    m_prefetchCv.notify_one();
                }
            }

            void maybeLogStats()
            {
                static const bool s_perfOn = []()
                {
                    const char *e = std::getenv("BASARA_PERF");
                    return e && e[0] != '\0' && e[0] != '0';
                }();
                if (!s_perfOn)
                {
                    return;
                }
                const auto nowMs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
                uint64_t prev = m_lastReportMs.load(std::memory_order_relaxed);
                if (prev == 0u)
                {
                    m_lastReportMs.compare_exchange_strong(prev, nowMs, std::memory_order_relaxed);
                    return;
                }
                if (nowMs - prev < 5000u)
                {
                    return;
                }
                if (m_lastReportMs.compare_exchange_strong(prev, nowMs, std::memory_order_relaxed))
                {
                    const uint64_t hits = m_cacheHits.exchange(0u, std::memory_order_relaxed);
                    const uint64_t misses = m_cacheMisses.exchange(0u, std::memory_order_relaxed);
                    const uint64_t pfHits = m_prefetchHits.exchange(0u, std::memory_order_relaxed);
                    const uint64_t syncUs = m_syncReadUs.exchange(0u, std::memory_order_relaxed);
                    const uint64_t pfUs = m_prefetchReadUs.exchange(0u, std::memory_order_relaxed);
                    const uint64_t maxUs = m_maxReadUs.exchange(0u, std::memory_order_relaxed);
                    std::fprintf(stderr,
                                 "[perf:io] hits=%llu misses=%llu pf_hits=%llu sync_ms=%.1f pf_ms=%.1f max_read_ms=%.2f\n",
                                 static_cast<unsigned long long>(hits),
                                 static_cast<unsigned long long>(misses),
                                 static_cast<unsigned long long>(pfHits),
                                 static_cast<double>(syncUs) / 1000.0,
                                 static_cast<double>(pfUs) / 1000.0,
                                 static_cast<double>(maxUs) / 1000.0);
                }
            }

            std::mutex m_fileMutex;
            std::unordered_map<std::string, std::shared_ptr<OpenFile>> m_openFiles;
            std::unordered_map<std::string, IsoSlice> m_isoSlices;
            std::shared_ptr<OpenFile> m_lastFile;
            uint64_t m_nextFileId = 0u;

            std::mutex m_cacheMutex;
            LruList m_lru;
            std::unordered_map<BlockKey, LruList::iterator, BlockKeyHash> m_blockIndex;
            std::unordered_map<BlockKey, std::shared_ptr<InFlightLoad>, BlockKeyHash> m_inFlight;

            std::once_flag m_prefetchOnce;
            std::mutex m_prefetchMutex;
            std::condition_variable m_prefetchCv;
            std::deque<PrefetchTask> m_prefetchQueue;
            std::thread m_prefetchThread;
            bool m_stopPrefetch = false;

            std::atomic<uint64_t> m_cacheHits{0u};
            std::atomic<uint64_t> m_cacheMisses{0u};
            std::atomic<uint64_t> m_prefetchHits{0u};
            std::atomic<uint64_t> m_syncReadUs{0u};
            std::atomic<uint64_t> m_prefetchReadUs{0u};
            std::atomic<uint64_t> m_maxReadUs{0u};
            std::atomic<uint64_t> m_lastReportMs{0u};
        };
    }

    bool getHostFileSize(const std::filesystem::path &path, uint64_t &sizeOut)
    {
        return HostArchiveCacheImpl::instance().fileSize(path, sizeOut);
    }

    bool tryReadCachedRange(const std::filesystem::path &path,
                            uint64_t offsetBytes,
                            uint8_t *dst,
                            size_t byteCount)
    {
        return HostArchiveCacheImpl::instance().tryReadCached(path, offsetBytes, dst, byteCount);
    }

    bool readHostRangeCached(const std::filesystem::path &path,
                             uint64_t offsetBytes,
                             uint8_t *dst,
                             size_t byteCount,
                             bool *allFromCacheOut)
    {
        return HostArchiveCacheImpl::instance().readRange(path, offsetBytes, dst, byteCount, allFromCacheOut);
    }

    void enqueuePrefetchRange(const std::filesystem::path &path,
                              uint64_t offsetBytes,
                              size_t byteCount)
    {
        HostArchiveCacheImpl::instance().enqueuePrefetch(path, offsetBytes, byteCount);
    }

    bool getAfsSubfileRange(const std::filesystem::path &path,
                            uint32_t fid,
                            uint64_t &offsetOut,
                            uint32_t &sizeOut)
    {
        return HostArchiveCacheImpl::instance().getAfsSubfileRange(path, fid, offsetOut, sizeOut);
    }

    bool findAfsSubfileByOffset(const std::filesystem::path &path,
                                uint64_t offsetBytes,
                                uint32_t &fidOut,
                                uint32_t &sizeOut)
    {
        return HostArchiveCacheImpl::instance().findAfsSubfileByOffset(path, offsetBytes, fidOut, sizeOut);
    }

    void registerIsoSlice(const std::filesystem::path &virtualPath,
                          const std::filesystem::path &isoPath,
                          uint64_t baseOffsetBytes,
                          uint64_t sizeBytes)
    {
        HostArchiveCacheImpl::instance().registerIsoSlice(virtualPath, isoPath, baseOffsetBytes, sizeBytes);
    }

    void shutdownHostArchiveCache()
    {
        HostArchiveCacheImpl::instance().shutdown();
    }
}

thread_local bool g_ps2OnIopThread = false;

PS2IopHostAdapter::CallScope::CallScope(PS2IopHostAdapter &owner, R5900Context *context, uint8_t *rdram)
    : m_lock(owner.m_callMutex),
      m_owner(&owner),
      m_previousContext(owner.m_activeContext),
      m_previousRdram(owner.m_activeRdram),
      m_previousToken(owner.m_activeToken)
{
    m_token = owner.m_nextToken++;
    if (m_token == 0)
    {
        m_token = owner.m_nextToken++;
    }
    owner.m_activeContext = context;
    owner.m_activeRdram = rdram;
    owner.m_activeToken = m_token;
}

PS2IopHostAdapter::CallScope::~CallScope()
{
    release();
}

PS2IopHostAdapter::CallScope::CallScope(CallScope &&other) noexcept
    : m_lock(std::move(other.m_lock)),
      m_owner(std::exchange(other.m_owner, nullptr)),
      m_previousContext(other.m_previousContext),
      m_previousRdram(other.m_previousRdram),
      m_previousToken(other.m_previousToken),
      m_token(other.m_token)
{
}

PS2IopHostAdapter::CallScope &PS2IopHostAdapter::CallScope::operator=(CallScope &&other) noexcept
{
    if (this != &other)
    {
        release();
        m_lock = std::move(other.m_lock);
        m_owner = std::exchange(other.m_owner, nullptr);
        m_previousContext = other.m_previousContext;
        m_previousRdram = other.m_previousRdram;
        m_previousToken = other.m_previousToken;
        m_token = other.m_token;
    }
    return *this;
}

void PS2IopHostAdapter::CallScope::release()
{
    if (m_owner)
    {
        m_owner->m_activeContext = m_previousContext;
        m_owner->m_activeRdram = m_previousRdram;
        m_owner->m_activeToken = m_previousToken;
        m_owner = nullptr;
    }
}

PS2IopHostAdapter::PS2IopHostAdapter(PS2Runtime &runtime)
    : m_runtime(runtime)
{
}

PS2IopHostAdapter::~PS2IopHostAdapter()
{
    stopWorker();
    std::lock_guard<std::mutex> lock(m_hostFileMutex);
    for (auto &[handle, file] : m_hostFiles)
    {
        (void)handle;
        if (file.stream)
        {
            std::fclose(file.stream);
        }
    }
    m_hostFiles.clear();
}

PS2IopHostAdapter::CallScope PS2IopHostAdapter::enterCall(R5900Context *context, uint8_t *rdram)
{
    return CallScope(*this, context, rdram);
}

bool PS2IopHostAdapter::guestRange(uint32_t address, size_t size, uint8_t *&begin) const
{
    begin = nullptr;
    uint8_t *const rdram = (m_activeRdram && !g_ps2OnIopThread)
                               ? m_activeRdram
                               : m_runtime.memory().getRDRAM();
    if (!rdram)
    {
        return false;
    }
    if (size == 0)
    {
        begin = getMemPtr(rdram, address);
        return begin != nullptr;
    }
    if (size - 1 > std::numeric_limits<uint32_t>::max() - address)
    {
        return false;
    }
    uint8_t *const first = getMemPtr(rdram, address);
    uint8_t *const last = getMemPtr(rdram, address + static_cast<uint32_t>(size - 1));
    if (!first || !last || last < first || static_cast<size_t>(last - first) != size - 1)
    {
        return false;
    }
    begin = first;
    return true;
}

bool PS2IopHostAdapter::readGuest(uint32_t address, void *destination, size_t size) const
{
    if (!destination && size != 0)
    {
        return false;
    }
    uint8_t *source = nullptr;
    if (!guestRange(address, size, source))
    {
        return false;
    }
    if (size != 0)
    {
        std::memcpy(destination, source, size);
    }
    return true;
}

bool PS2IopHostAdapter::writeGuest(uint32_t address, const void *source, size_t size)
{
    if (!source && size != 0)
    {
        return false;
    }
    uint8_t *destination = nullptr;
    if (!guestRange(address, size, destination))
    {
        return false;
    }
    if (size != 0 && g_ps2OnIopThread)
    {
        DeferredOp op;
        op.kind = DeferredOp::Write;
        op.address = address;
        op.size = size;
        op.data.assign(static_cast<const uint8_t *>(source), static_cast<const uint8_t *>(source) + size);
        {
            std::lock_guard<std::mutex> lock(m_deferredMutex);
            m_deferred.push_back(std::move(op));
            m_hasDeferred.store(true, std::memory_order_release);
        }
        return true;
    }
    if (size != 0)
    {
        uint8_t *const rdram = m_activeRdram ? m_activeRdram : m_runtime.memory().getRDRAM();
        ps2TraceGuestRangeWrite(rdram, address, static_cast<uint32_t>(size), "IopHost::writeGuest", nullptr);
        std::memcpy(destination, source, size);
    }
    return true;
}

bool PS2IopHostAdapter::zeroGuest(uint32_t address, size_t size)
{
    uint8_t *destination = nullptr;
    if (!guestRange(address, size, destination))
    {
        return false;
    }
    if (size != 0 && g_ps2OnIopThread)
    {
        DeferredOp op;
        op.kind = DeferredOp::Zero;
        op.address = address;
        op.size = size;
        {
            std::lock_guard<std::mutex> lock(m_deferredMutex);
            m_deferred.push_back(std::move(op));
            m_hasDeferred.store(true, std::memory_order_release);
        }
        return true;
    }
    if (size != 0)
    {
        uint8_t *const rdram = m_activeRdram ? m_activeRdram : m_runtime.memory().getRDRAM();
        ps2TraceGuestRangeWrite(rdram, address, static_cast<uint32_t>(size), "IopHost::zeroGuest", nullptr);
        std::memset(destination, 0, size);
    }
    return true;
}

bool PS2IopHostAdapter::normalizeGuestAddress(uint32_t address, uint32_t &normalized) const
{
    bool scratchpad = false;
    if (!ps2ResolveGuestPointer(address, normalized, scratchpad) || scratchpad)
    {
        normalized = 0;
        return false;
    }
    return true;
}

bool PS2IopHostAdapter::readIopMemory(uint32_t address, void *destination, size_t size) const
{
    return m_runtime.readIopMemory(address, destination, size);
}

bool PS2IopHostAdapter::writeIopMemory(uint32_t address, const void *source, size_t size)
{
    return m_runtime.writeIopMemory(address, source, size);
}

bool PS2IopHostAdapter::zeroIopMemory(uint32_t address, size_t size)
{
    return m_runtime.zeroIopMemory(address, size);
}

bool PS2IopHostAdapter::normalizeIopAddress(uint32_t address, uint32_t &normalized) const
{
    if (!m_runtime.isIopMemoryRange(address, 0u))
    {
        normalized = 0u;
        return false;
    }
    normalized = address & 0x1FFFFFFFu;
    return true;
}

uint32_t PS2IopHostAdapter::allocateIopHandle(ps2x::iop::IopHandleKind kind)
{
    uint8_t *const rdram = (m_activeRdram && !g_ps2OnIopThread)
                               ? m_activeRdram
                               : m_runtime.memory().getRDRAM();
    if (!rdram)
    {
        return 0;
    }
    return kind == ps2x::iop::IopHandleKind::RpcPacket
               ? rpcAllocPacketAddr(rdram)
               : rpcAllocServerAddr(rdram);
}

uint32_t PS2IopHostAdapter::allocateGuest(uint32_t size, uint32_t alignment)
{
    if (g_ps2OnIopThread)
    {
        std::fprintf(stderr, "[basara-iop] allocateGuest reached from IopThread (size=%u): refused\n", size);
        return 0u;
    }
    return m_runtime.guestMalloc(size, alignment);
}

void PS2IopHostAdapter::freeGuest(uint32_t address)
{
    if (g_ps2OnIopThread)
    {
        std::fprintf(stderr, "[basara-iop] freeGuest reached from IopThread (0x%08x): ignored\n", address);
        return;
    }
    m_runtime.guestFree(address);
}

void PS2IopHostAdapter::audioCommand(uint32_t sid,
                                     uint32_t function,
                                     ps2x::iop::GuestBuffer send,
                                     ps2x::iop::GuestBuffer receive)
{
    if (g_ps2OnIopThread)
    {
        std::fprintf(stderr, "[basara-iop] audioCommand reached from IopThread (sid=0x%08x): ignored\n", sid);
        return;
    }
    uint8_t *sendPointer = nullptr;
    uint8_t *receivePointer = nullptr;
    if (send.address && !guestRange(send.address, send.size, sendPointer))
    {
        sendPointer = nullptr;
    }
    if (receive.address && !guestRange(receive.address, receive.size, receivePointer))
    {
        receivePointer = nullptr;
    }
    m_runtime.audioBackend().onSoundCommand(sid,
                                            function,
                                            sendPointer,
                                            send.size,
                                            receivePointer,
                                            receive.size);
}

std::string PS2IopHostAdapter::hostPath(ps2x::iop::HostPathKind kind) const
{
    const PS2Runtime::IoPaths &paths = PS2Runtime::getIoPaths();
    switch (kind)
    {
    case ps2x::iop::HostPathKind::CdRoot:
        return paths.cdRoot.string();
    case ps2x::iop::HostPathKind::CdImage:
        return paths.cdImage.string();
    case ps2x::iop::HostPathKind::HostRoot:
        return paths.hostRoot.string();
    case ps2x::iop::HostPathKind::MemoryCardRoot:
        return paths.mcRoot.string();
    case ps2x::iop::HostPathKind::ElfDirectory:
    default:
        return paths.elfDirectory.string();
    }
}

std::string PS2IopHostAdapter::translateGuestPath(std::string_view path) const
{
    const PS2Runtime::IoPaths &paths = PS2Runtime::getIoPaths();
    const PS2VfsMounts mounts{paths.hostRoot, paths.cdRoot, paths.mcRoot};
    std::filesystem::path hostPath;
    if (!m_runtime.vfs().resolveHostPath(path, mounts, hostPath))
        return {};

    std::error_code ec;
    if (std::filesystem::exists(hostPath, ec))
        return hostPath.string();

    if (!paths.cdImage.empty() && !path.empty())
    {
        auto startsWithCdrom = [](std::string_view s) {
            if (s.size() < 6)
                return false;
            const char *p = s.data();
            auto eq = [](char a, char b) {
                return static_cast<char>(std::tolower(static_cast<unsigned char>(a))) == b;
            };
            return eq(p[0], 'c') && eq(p[1], 'd') && eq(p[2], 'r') && eq(p[3], 'o') && eq(p[4], 'm') &&
                   (p[5] == ':' || (s.size() >= 7 && p[5] == '0' && p[6] == ':'));
        };

        if (startsWithCdrom(path))
        {
            static std::mutex s_isoMutex;
            static std::filesystem::path s_cachedIsoPath;
            static std::map<std::string, ps2_stubs::iso9660::FileEntry> s_cachedFiles;
            static bool s_cachedValid = false;

            std::lock_guard<std::mutex> lock(s_isoMutex);
            if (s_cachedIsoPath != paths.cdImage)
            {
                s_cachedIsoPath = paths.cdImage;
                s_cachedFiles.clear();
                s_cachedValid = false;
                auto reader = ps2_stubs::iso9660::createFileReader(paths.cdImage);
                if (reader)
                {
                    uint32_t rootLbn = 0;
                    uint32_t rootSize = 0;
                    s_cachedValid = ps2_stubs::iso9660::parseVolume(reader, s_cachedFiles, rootLbn, rootSize);
                }
            }
            if (s_cachedValid)
            {
                ps2_stubs::iso9660::FileEntry entry{};
                if (ps2_stubs::iso9660::lookupFile(s_cachedFiles, std::string(path), entry) &&
                    !entry.isDirectory && entry.sizeBytes > 0u)
                {
                    ps2x::io_cache::registerIsoSlice(hostPath,
                                                     paths.cdImage,
                                                     static_cast<uint64_t>(entry.lbn) * 2048ull,
                                                     static_cast<uint64_t>(entry.sizeBytes));
                }
            }
        }
    }
    return hostPath.string();
}

uint64_t PS2IopHostAdapter::openHostFile(std::string_view path)
{
    if (path.empty())
    {
        return 0u;
    }

    const std::filesystem::path hostPath{std::string(path)};
    uint64_t size = 0u;
#if defined(_WIN32)
    if (!ps2x::io_cache::getHostFileSize(hostPath, size))
    {
        return 0u;
    }
    std::FILE *stream = nullptr;
#else
    std::FILE *stream = std::fopen(hostPath.string().c_str(), "rb");
    if (!stream)
    {
        return 0u;
    }

    std::error_code error;
    size = std::filesystem::file_size(hostPath, error);
    if (error)
    {
        std::fclose(stream);
        return 0u;
    }
#endif

    std::lock_guard<std::mutex> lock(m_hostFileMutex);
    uint64_t handle = m_nextHostFileHandle++;
    if (handle == 0u)
    {
        handle = m_nextHostFileHandle++;
    }
    m_hostFiles.emplace(handle, HostFile{hostPath, stream, size});
    return handle;
}

bool PS2IopHostAdapter::hostFileSize(uint64_t handle, uint64_t &size) const
{
    size = 0u;
    std::lock_guard<std::mutex> lock(m_hostFileMutex);
    const auto it = m_hostFiles.find(handle);
    if (it == m_hostFiles.end())
    {
        return false;
    }
#if !defined(_WIN32)
    if (!it->second.stream)
    {
        return false;
    }
#endif
    size = it->second.size;
    return true;
}

bool PS2IopHostAdapter::readHostFile(uint64_t handle,
                                     uint64_t offset,
                                     void *destination,
                                     size_t size,
                                     size_t &bytesRead)
{
    bytesRead = 0u;
    if (!destination && size != 0u)
    {
        return false;
    }

#if defined(_WIN32)
    std::filesystem::path filePath;
    uint64_t fileSize = 0u;
    {
        std::lock_guard<std::mutex> lock(m_hostFileMutex);
        const auto it = m_hostFiles.find(handle);
        if (it == m_hostFiles.end())
        {
            return false;
        }
        filePath = it->second.path;
        fileSize = it->second.size;
    }
    if (size == 0u)
    {
        return true;
    }
    if (offset >= fileSize)
    {
        bytesRead = 0u;
        return true;
    }
    const size_t expected = static_cast<size_t>(std::min<uint64_t>(size, fileSize - offset));
    if (!ps2x::io_cache::readHostRangeCached(filePath, offset, static_cast<uint8_t *>(destination), expected, nullptr))
    {
        return false;
    }
    bytesRead = expected;
    return true;
#else
    std::lock_guard<std::mutex> lock(m_hostFileMutex);
    const auto it = m_hostFiles.find(handle);
    if (it == m_hostFiles.end() || !it->second.stream)
    {
        return false;
    }

    if (offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) ||
        fseeko(it->second.stream, static_cast<off_t>(offset), SEEK_SET) != 0)
    {
        return false;
    }

    bytesRead = size == 0u
                    ? 0u
                    : std::fread(destination, 1u, size, it->second.stream);
    if (bytesRead < size && std::ferror(it->second.stream))
    {
        std::clearerr(it->second.stream);
        return false;
    }
    return true;
#endif
}

void PS2IopHostAdapter::closeHostFile(uint64_t handle)
{
    std::FILE *stream = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_hostFileMutex);
        const auto it = m_hostFiles.find(handle);
        if (it == m_hostFiles.end())
        {
            return;
        }
        stream = it->second.stream;
        m_hostFiles.erase(it);
    }
    if (stream)
    {
        std::fclose(stream);
    }
}

int32_t PS2IopHostAdapter::memoryCard(const ps2x::iop::MemoryCardRequest &request)
{
    if (g_ps2OnIopThread)
    {
        std::fprintf(stderr, "[basara-iop] memoryCard reached from IopThread (op=%d): refused\n",
                     static_cast<int>(request.operation));
        return -1;
    }
    using Handler = void (*)(uint8_t *, R5900Context *, PS2Runtime *);
    Handler handler = nullptr;
    switch (request.operation)
    {
    case ps2x::iop::MemoryCardOperation::Init:
        handler = ps2_stubs::sceMcInit;
        break;
    case ps2x::iop::MemoryCardOperation::GetInfo:
        handler = ps2_stubs::sceMcGetInfo;
        break;
    case ps2x::iop::MemoryCardOperation::Open:
        handler = ps2_stubs::sceMcOpen;
        break;
    case ps2x::iop::MemoryCardOperation::Close:
        handler = ps2_stubs::sceMcClose;
        break;
    case ps2x::iop::MemoryCardOperation::Seek:
        handler = ps2_stubs::sceMcSeek;
        break;
    case ps2x::iop::MemoryCardOperation::Read:
        handler = ps2_stubs::sceMcRead;
        break;
    case ps2x::iop::MemoryCardOperation::Write:
        handler = ps2_stubs::sceMcWrite;
        break;
    case ps2x::iop::MemoryCardOperation::Flush:
        handler = ps2_stubs::sceMcFlush;
        break;
    case ps2x::iop::MemoryCardOperation::Chdir:
        handler = ps2_stubs::sceMcChdir;
        break;
    case ps2x::iop::MemoryCardOperation::GetDir:
        handler = ps2_stubs::sceMcGetDir;
        break;
    case ps2x::iop::MemoryCardOperation::SetFileInfo:
        handler = ps2_stubs::sceMcSetFileInfo;
        break;
    case ps2x::iop::MemoryCardOperation::Delete:
        handler = ps2_stubs::sceMcDelete;
        break;
    case ps2x::iop::MemoryCardOperation::Format:
        handler = ps2_stubs::sceMcFormat;
        break;
    case ps2x::iop::MemoryCardOperation::Unformat:
        handler = ps2_stubs::sceMcUnformat;
        break;
    case ps2x::iop::MemoryCardOperation::Mkdir:
        handler = ps2_stubs::sceMcMkdir;
        break;
    }
    if (!handler)
    {
        return -1;
    }

    R5900Context context{};
    for (size_t i = 0; i < 4u; ++i)
    {
        setRegU32(&context, static_cast<int>(4 + i), request.arguments[i]);
    }

    // EE n32 ABI: the fifth argument travels in $t0, matching the sceMc* stubs.
    setRegU32(&context, 8, request.arguments[4]);

    handler(m_activeRdram ? m_activeRdram : m_runtime.memory().getRDRAM(),
            &context,
            &m_runtime);
    return ps2_stubs::getMemoryCardDebugSnapshot().lastResult;
}

bool PS2IopHostAdapter::hasGuestFunction(uint32_t address) const
{
    return m_runtime.hasFunction(address);
}

bool PS2IopHostAdapter::invokeGuestFunction(uint64_t callToken,
                                            uint32_t address,
                                            uint32_t a0,
                                            uint32_t a1,
                                            uint32_t a2,
                                            uint32_t a3,
                                            uint32_t *resultAddress)
{
    (void)callToken;
    (void)address;
    (void)a0;
    (void)a1;
    (void)a2;
    (void)a3;
    if (resultAddress)
    {
        *resultAddress = 0u;
    }
    return false;
}

bool PS2IopHostAdapter::sendSifCommand(uint32_t commandId,
                                       const void *packet,
                                       size_t packetSize)
{
    if (g_ps2OnIopThread)
    {
        DeferredOp op;
        op.kind = DeferredOp::Command;
        op.address = commandId;
        op.size = packetSize;
        if (packet && packetSize != 0u)
            op.data.assign(static_cast<const uint8_t *>(packet), static_cast<const uint8_t *>(packet) + packetSize);
        {
            std::lock_guard<std::mutex> lock(m_deferredMutex);
            m_deferred.push_back(std::move(op));
            m_hasDeferred.store(true, std::memory_order_release);
        }
        return true;
    }
    uint8_t *const rdram = m_activeRdram
                               ? m_activeRdram
                               : m_runtime.memory().getRDRAM();
    return ps2_stubs::dispatchSifCommand(rdram,
                                         &m_runtime,
                                         commandId,
                                         packet,
                                         packetSize);
}

void PS2IopHostAdapter::drainDeferred()
{
    if (!m_hasDeferred.load(std::memory_order_acquire))
        return;
    std::vector<DeferredOp> ops;
    {
        std::lock_guard<std::mutex> lock(m_deferredMutex);
        if (m_deferred.empty())
        {
            m_hasDeferred.store(false, std::memory_order_release);
            return;
        }
        ops.swap(m_deferred);
        m_hasDeferred.store(false, std::memory_order_release);
    }
    for (const DeferredOp &op : ops)
    {
        switch (op.kind)
        {
        case DeferredOp::Write:
            (void)writeGuest(op.address, op.data.data(), op.size);
            break;
        case DeferredOp::Zero:
            (void)zeroGuest(op.address, op.size);
            break;
        case DeferredOp::Command:
            (void)sendSifCommand(op.address, op.data.data(), op.size);
            break;
        }
    }
}

void PS2IopHostAdapter::workerMain()
{
    g_ps2OnIopThread = true;
    ThreadNaming::SetCurrentThreadName("IopThread");
    uint64_t stressUs = 0u;
    if (const char *stress = std::getenv("BASARA_IOP_STRESS_US"); stress && stress[0] != '\0')
        stressUs = std::strtoull(stress, nullptr, 10);
    else if (const char *donStress = std::getenv("DON_IOP_STRESS_US"); donStress && donStress[0] != '\0')
        stressUs = std::strtoull(donStress, nullptr, 10);
    uint64_t rng = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) | 1u;

    static const bool s_perfLog = []()
    {
        const char *env = std::getenv("BASARA_PERF");
        return env != nullptr && env[0] != '\0' && env[0] != '0';
    }();
    uint64_t sliceCount = 0u;
    uint64_t activeUs = 0u;
    auto lastReport = std::chrono::steady_clock::now();

    std::unique_lock<std::mutex> lock(m_workerMutex);
    for (;;)
    {
        m_workerCv.wait(lock, [this]()
                        { return m_queuedCycles > 0u || m_workerStop; });
        if (m_workerStop)
            break;
        const uint64_t cycles = m_queuedCycles;
        m_queuedCycles = 0u;
        m_workerRunning = true;
        lock.unlock();

        if (stressUs != 0u)
        {
            rng ^= rng << 13;
            rng ^= rng >> 7;
            rng ^= rng << 17;
            std::this_thread::sleep_for(std::chrono::microseconds(rng % (stressUs + 1u)));
        }

        const auto t0 = s_perfLog ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        if (m_workerRunSlice)
            m_workerRunSlice(cycles);
        if (s_perfLog)
        {
            const auto now = std::chrono::steady_clock::now();
            activeUs += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now - t0).count());
            ++sliceCount;
            if (now - lastReport >= std::chrono::seconds(5))
            {
                std::fprintf(stderr, "[perf:iop-worker] active_ms=%.1f slices=%llu\n",
                             static_cast<double>(activeUs) / 1000.0,
                             static_cast<unsigned long long>(sliceCount));
                activeUs = 0u;
                sliceCount = 0u;
                lastReport = now;
            }
        }

        lock.lock();
        m_workerRunning = false;
        m_workerBusy.store(m_queuedCycles > 0u, std::memory_order_release);
        m_workerCv.notify_all();
    }
}

void PS2IopHostAdapter::waitWorkerIdle()
{
    if (!m_workerBusy.load(std::memory_order_acquire))
        return;
    if (!m_workerThread.joinable())
        return;
    std::unique_lock<std::mutex> lock(m_workerMutex);
    m_workerCv.wait(lock, [this]()
                    { return (!m_workerRunning && m_queuedCycles == 0u) || m_workerStop; });
    m_workerBusy.store(false, std::memory_order_release);
}

void PS2IopHostAdapter::stopWorker()
{
    if (!m_workerThread.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(m_workerMutex);
        m_workerStop = true;
    }
    m_workerCv.notify_all();
    m_workerThread.join();
    drainDeferred();
}

void PS2IopHostAdapter::enqueueOrRunSlice(uint64_t eeCycles, const std::function<void(uint64_t)> &runSlice)
{
    if (!m_workerChecked)
    {
        m_workerChecked = true;
        bool enable = true;
        if (const char *b = std::getenv("BASARA_IOP_THREAD"); b && b[0] == '0')
            enable = false;
        if (const char *d = std::getenv("DON_IOP_THREAD"); d && d[0] == '0')
            enable = false;
        m_workerEnabled = enable;
        if (m_workerEnabled)
        {
            m_workerRunSlice = runSlice;
            m_workerThread = std::thread([this]()
                                         { workerMain(); });
            std::cerr << "[basara-iop] Async IOP worker thread enabled (IopThread)" << std::endl;
        }
    }
    if (m_workerEnabled)
    {
        if (eeCycles == 0u)
        {
            waitWorkerIdle();
            drainDeferred();
            return;
        }
        // Accumulate up to ~1 frame of IOP cycles asynchronously so EE never stalls on 1.77 ms
        // debt flushes during SPU2/reverb spikes; real SIF/RPC/MC barriers still call waitWorkerIdle().
        constexpr uint64_t kMaxQueuedEeCycles = 4915200ull;
        {
            std::unique_lock<std::mutex> lock(m_workerMutex);
            if (m_queuedCycles >= kMaxQueuedEeCycles && !m_workerStop)
            {
                m_workerCv.wait(lock, [this]()
                                { return m_queuedCycles < kMaxQueuedEeCycles || m_workerStop; });
            }
            m_queuedCycles += eeCycles;
            m_workerBusy.store(true, std::memory_order_release);
        }
        m_workerCv.notify_one();
        drainDeferred();
        return;
    }
    if (eeCycles == 0u)
        return;
    runSlice(eeCycles);
}

void PS2IopHostAdapter::log(ps2x::iop::LogLevel level, std::string_view message)
{
    const char *prefix = "[ps2xIOP]";
    if (level == ps2x::iop::LogLevel::Warning)
    {
        prefix = "[ps2xIOP:warning]";
    }
    else if (level == ps2x::iop::LogLevel::Error)
    {
        prefix = "[ps2xIOP:error]";
    }
    std::cerr << prefix << ' ' << message << std::endl;
}
