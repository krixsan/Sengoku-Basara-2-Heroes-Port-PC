#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace ps2x::io_cache
{
    // Lockless-pread + 64 MB 256 KB-block RAM cache + async read-ahead worker shared by
    // EE CRI ADXF (Support.h / game_overrides.cpp) and IOP CDVD (PS2IopHostAdapter / iop_cdvd.cpp).
    bool getHostFileSize(const std::filesystem::path &path, uint64_t &sizeOut);

    // Non-blocking memory-only check: returns true ONLY if every 256 KB block overlapping
    // [offsetBytes, offsetBytes + byteCount) is already resident in RAM (zero disk I/O).
    bool tryReadCachedRange(const std::filesystem::path &path,
                            uint64_t offsetBytes,
                            uint8_t *dst,
                            size_t byteCount);

    // Reads [offsetBytes, offsetBytes + byteCount) into dst using cached 256 KB blocks
    // (or direct positional ReadFile for > 1 MB bulk reads) and schedules background read-ahead.
    bool readHostRangeCached(const std::filesystem::path &path,
                             uint64_t offsetBytes,
                             uint8_t *dst,
                             size_t byteCount,
                             bool *allFromCacheOut = nullptr);

    // Enqueues asynchronous background read-ahead into the 64 MB cache without blocking caller.
    void enqueuePrefetchRange(const std::filesystem::path &path,
                              uint64_t offsetBytes,
                              size_t byteCount);

    // Parses & caches the CRI AFS table once per .AFS archive and returns [offset, size] for `fid`.
    bool getAfsSubfileRange(const std::filesystem::path &path,
                            uint32_t fid,
                            uint64_t &offsetOut,
                            uint32_t &sizeOut);

    // Reverse-maps a byte offset inside an .AFS archive back to its subfile index (`fid`) and size.
    bool findAfsSubfileByOffset(const std::filesystem::path &path,
                                uint64_t offsetBytes,
                                uint32_t &fidOut,
                                uint32_t &sizeOut);

    // Registers a contiguous sub-region inside an ISO9660 image so all cached range reads,
    // background read-ahead, AFS indexing, and mod overrides work transparently against `virtualPath`.
    void registerIsoSlice(const std::filesystem::path &virtualPath,
                          const std::filesystem::path &isoPath,
                          uint64_t baseOffsetBytes,
                          uint64_t sizeBytes);

    void shutdownHostArchiveCache();
}
