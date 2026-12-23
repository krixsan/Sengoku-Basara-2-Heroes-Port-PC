#include "ISO9660.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace ps2_stubs::iso9660
{
    namespace
    {
        constexpr uint32_t kSectorSize = 2048;
        constexpr uint32_t kPvdLbn = 16;

        std::string toUpperAscii(std::string s)
        {
            for (char &ch : s)
            {
                ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            }
            return s;
        }

        void scanDir(const SectorReader &reader, std::map<std::string, FileEntry> &out, uint32_t lbn, uint32_t size,
                     const std::string &prefix, int depth)
        {
            if (depth > 8 || size == 0)
                return;

            const uint32_t sectorCount = (size + kSectorSize - 1) / kSectorSize;
            std::vector<uint8_t> data(static_cast<size_t>(sectorCount) * kSectorSize, 0);

            if (!reader(lbn, sectorCount, data.data()))
                return;

            uint32_t offset = 0;
            while (offset < size && offset < data.size())
            {
                const uint8_t len = data[offset];
                if (len == 0)
                {
                    offset = ((offset / kSectorSize) + 1u) * kSectorSize;
                    continue;
                }
                if (len < 33 || static_cast<size_t>(offset) + len > data.size())
                    break;

                uint32_t elsn = 0;
                uint32_t esize = 0;
                std::memcpy(&elsn, &data[offset + 2], 4);
                std::memcpy(&esize, &data[offset + 10], 4);
                const uint8_t flags = data[offset + 25];
                const uint8_t nlen = data[offset + 32];
                if (static_cast<size_t>(offset) + 33u + nlen > data.size())
                    break;

                const std::string name(reinterpret_cast<const char *>(&data[offset + 33]), nlen);
                offset += len;

                // Skip '.' and '..' entries
                if (nlen == 1 && (name[0] == 0 || name[0] == 1))
                    continue;

                const std::string full = normalizePath(prefix + "\\" + name);
                FileEntry entry;
                entry.lbn = elsn;
                entry.sizeBytes = esize;
                entry.isDirectory = (flags & 2u) != 0;
                out[full] = entry;

                if ((flags & 2u) != 0)
                    scanDir(reader, out, elsn, esize, full, depth + 1);
            }
        }
    } // namespace

    std::string normalizePath(std::string p)
    {
        while (!p.empty() && std::isspace(static_cast<unsigned char>(p.front())))
            p.erase(p.begin());
        while (!p.empty() && std::isspace(static_cast<unsigned char>(p.back())))
            p.pop_back();

        std::replace(p.begin(), p.end(), '/', '\\');

        const std::string upper = toUpperAscii(p);
        if (upper.rfind("CDROM0:", 0) == 0)
            p = p.substr(7);
        else if (upper.rfind("CDROM:", 0) == 0)
            p = p.substr(6);

        while (!p.empty() && std::isspace(static_cast<unsigned char>(p.front())))
            p.erase(p.begin());

        const size_t sc = p.rfind(';');
        if (sc != std::string::npos && sc + 1 < p.size())
        {
            bool digits = true;
            for (size_t i = sc + 1; i < p.size(); ++i)
            {
                if (!std::isdigit(static_cast<unsigned char>(p[i])))
                {
                    digits = false;
                    break;
                }
            }
            if (digits)
                p = p.substr(0, sc);
        }

        p = toUpperAscii(std::move(p));

        std::string collapsed;
        collapsed.reserve(p.size() + 1);
        for (char ch : p)
        {
            if (ch == '\\' && !collapsed.empty() && collapsed.back() == '\\')
                continue;
            collapsed.push_back(ch);
        }
        if (collapsed.empty() || collapsed.front() != '\\')
            collapsed.insert(collapsed.begin(), '\\');
        return collapsed;
    }

    bool parseVolume(const SectorReader &reader, std::map<std::string, FileEntry> &filesOut,
                     uint32_t &rootLbnOut, uint32_t &rootSizeOut)
    {
        filesOut.clear();
        rootLbnOut = 0;
        rootSizeOut = 0;

        if (!reader)
            return false;

        std::vector<uint8_t> pvd(kSectorSize, 0);
        if (!reader(kPvdLbn, 1, pvd.data()))
            return false;

        if (std::memcmp(pvd.data() + 1, "CD001", 5) != 0)
            return false;

        uint32_t rlsn = 0;
        uint32_t rsize = 0;
        std::memcpy(&rlsn, pvd.data() + 156 + 2, 4);
        std::memcpy(&rsize, pvd.data() + 156 + 10, 4);

        rootLbnOut = rlsn;
        rootSizeOut = rsize;

        scanDir(reader, filesOut, rlsn, rsize, "", 0);
        return true;
    }

    bool lookupFile(const std::map<std::string, FileEntry> &files, const std::string &isoPath, FileEntry &outEntry)
    {
        const std::string normalized = normalizePath(isoPath);
        const auto it = files.find(normalized);
        if (it == files.end())
            return false;
        outEntry = it->second;
        return true;
    }

    std::string findBoot2Path(const SectorReader &reader, const std::map<std::string, FileEntry> &files)
    {
        std::vector<uint8_t> cnfBytes;
        if (!readFileToMemory(reader, files, "\\SYSTEM.CNF", cnfBytes))
            return "";

        const std::string text(reinterpret_cast<const char *>(cnfBytes.data()), cnfBytes.size());
        const char *boot2_key = "BOOT2";
        const char *boot_key = "BOOT";

        for (const char *search_key : {boot2_key, boot_key})
        {
            size_t pos = text.find(search_key);
            if (pos == std::string::npos)
                continue;

            pos = text.find('=', pos);
            if (pos == std::string::npos)
                continue;
            ++pos;

            while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t'))
                ++pos;

            size_t end = text.find_first_of("\r\n", pos);
            if (end == std::string::npos)
                end = text.size();

            std::string boot_path = text.substr(pos, end - pos);
            while (!boot_path.empty() && (boot_path.back() == ' ' || boot_path.back() == '\t'))
                boot_path.pop_back();

            if (!boot_path.empty())
                return boot_path;
        }

        return "";
    }

    SectorReader createFileReader(const std::filesystem::path &isoPath)
    {
#if defined(_WIN32)
        const std::wstring wpath = isoPath.wstring();
        HANDLE h = ::CreateFileW(wpath.c_str(),
                                 GENERIC_READ,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr,
                                 OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS,
                                 nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            return [](uint32_t, uint32_t, uint8_t *) { return false; };
        }

        auto handleOwner = std::shared_ptr<void>(h, [](void *p) {
            if (p && p != INVALID_HANDLE_VALUE)
                ::CloseHandle(static_cast<HANDLE>(p));
        });

        return [handleOwner](uint32_t lbn, uint32_t count, uint8_t *dst) -> bool {
            if (!dst)
                return false;
            if (count == 0)
                return true;

            HANDLE raw = static_cast<HANDLE>(handleOwner.get());
            const uint64_t offset = static_cast<uint64_t>(lbn) * kSectorSize;
            const uint32_t bytes = count * kSectorSize;

            OVERLAPPED ov{};
            ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFull);
            ov.OffsetHigh = static_cast<DWORD>((offset >> 32u) & 0xFFFFFFFFull);

            DWORD got = 0;
            if (!::ReadFile(raw, dst, bytes, &got, &ov))
                return false;

            return got == bytes;
        };
#else
        std::FILE *fp = std::fopen(isoPath.string().c_str(), "rb");
        if (!fp)
        {
            return [](uint32_t, uint32_t, uint8_t *) { return false; };
        }
        auto fileState = std::make_shared<std::pair<std::FILE *, std::mutex>>();
        fileState->first = fp;
        auto owner = std::shared_ptr<void>(fileState.get(), [fileState](void *) {
            if (fileState->first)
            {
                std::fclose(fileState->first);
                fileState->first = nullptr;
            }
        });
        return [owner, fileState](uint32_t lbn, uint32_t count, uint8_t *dst) -> bool {
            if (!dst)
                return false;
            if (count == 0)
                return true;
            std::lock_guard<std::mutex> lock(fileState->second);
            if (!fileState->first)
                return false;
            const uint64_t offset = static_cast<uint64_t>(lbn) * kSectorSize;
            const size_t bytes = static_cast<size_t>(count) * kSectorSize;
            if (fseeko(fileState->first, static_cast<off_t>(offset), SEEK_SET) != 0)
                return false;
            return std::fread(dst, 1, bytes, fileState->first) == bytes;
        };
#endif
    }

    bool readFileToMemory(const SectorReader &reader, const std::map<std::string, FileEntry> &files,
                          const std::string &isoPath, std::vector<uint8_t> &outBytes)
    {
        outBytes.clear();
        FileEntry entry;
        if (!lookupFile(files, isoPath, entry) || entry.isDirectory)
            return false;

        if (entry.sizeBytes == 0)
            return true;

        const uint32_t sectorCount = (entry.sizeBytes + kSectorSize - 1) / kSectorSize;
        std::vector<uint8_t> buf(static_cast<size_t>(sectorCount) * kSectorSize, 0);
        if (!reader(entry.lbn, sectorCount, buf.data()))
            return false;

        buf.resize(entry.sizeBytes);
        outBytes = std::move(buf);
        return true;
    }

    bool extractFile(const SectorReader &reader, const std::map<std::string, FileEntry> &files,
                     const std::string &isoPath, const std::filesystem::path &hostPath)
    {
        FileEntry entry;
        if (!lookupFile(files, isoPath, entry))
        {
            std::cerr << "File not found in ISO: " << isoPath
                      << " (normalized: " << normalizePath(isoPath) << ")" << std::endl;
            return false;
        }
        if (entry.isDirectory)
        {
            std::cerr << "Cannot extract directory: " << isoPath << std::endl;
            return false;
        }

        std::error_code ec;
        if (hostPath.has_parent_path())
            std::filesystem::create_directories(hostPath.parent_path(), ec);

        FILE *fp = nullptr;
#ifdef _WIN32
        fp = _wfopen(hostPath.c_str(), L"wb");
#else
        fp = std::fopen(hostPath.c_str(), "wb");
#endif
        if (!fp)
        {
            std::cerr << "Cannot open output file: " << hostPath << std::endl;
            return false;
        }

        uint32_t remaining = entry.sizeBytes;
        uint32_t lbn = entry.lbn;
        std::vector<uint8_t> buf(static_cast<size_t>(kSectorSize) * 256u, 0);

        while (remaining > 0)
        {
            const uint32_t toRead = std::min<uint32_t>(remaining, kSectorSize * 256u);
            const uint32_t sectorCount = (toRead + kSectorSize - 1) / kSectorSize;

            if (!reader(lbn, sectorCount, buf.data()))
            {
                std::cerr << "Failed to read ISO sectors" << std::endl;
                std::fclose(fp);
                return false;
            }

            if (std::fwrite(buf.data(), 1, toRead, fp) != toRead)
            {
                std::cerr << "Failed to write extracted file" << std::endl;
                std::fclose(fp);
                return false;
            }

            remaining -= toRead;
            lbn += sectorCount;
        }

        std::fclose(fp);
        std::cout << "[ISO] Extracted " << isoPath << " -> " << hostPath << std::endl;
        return true;
    }
} // namespace ps2_stubs::iso9660
