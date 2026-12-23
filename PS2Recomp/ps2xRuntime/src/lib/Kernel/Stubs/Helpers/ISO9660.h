#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace ps2_stubs
{
    namespace iso9660
    {
        struct FileEntry
        {
            uint32_t lbn = 0;
            uint32_t sizeBytes = 0;
            bool isDirectory = false;
        };

        // Callback: (lbn, sectorCount, dst) -> success
        using SectorReader = std::function<bool(uint32_t, uint32_t, uint8_t *)>;

        // Normalize a PS2/ISO9660 path (strips cdrom0:/cdrom:, strips ;version, / -> \, uppercase, leading \)
        std::string normalizePath(std::string p);

        // Parse ISO9660 volume and build file table
        // Returns map: normalized path (uppercase, backslash, no version) -> entry
        bool parseVolume(const SectorReader &reader, std::map<std::string, FileEntry> &filesOut,
                         uint32_t &rootLbnOut, uint32_t &rootSizeOut);

        // Look up a file entry in a parsed ISO9660 map using normalized path
        bool lookupFile(const std::map<std::string, FileEntry> &files, const std::string &isoPath, FileEntry &outEntry);

        // Find BOOT2 path from SYSTEM.CNF (returns empty if not found)
        std::string findBoot2Path(const SectorReader &reader, const std::map<std::string, FileEntry> &files);

        // Read a file from ISO into memory
        bool readFileToMemory(const SectorReader &reader, const std::map<std::string, FileEntry> &files,
                              const std::string &isoPath, std::vector<uint8_t> &outBytes);

        // Extract a file from ISO to host path
        bool extractFile(const SectorReader &reader, const std::map<std::string, FileEntry> &files,
                         const std::string &isoPath, const std::filesystem::path &hostPath);

        // Open ISO file and get sector reader
        SectorReader createFileReader(const std::filesystem::path &isoPath);
    } // namespace iso9660
} // namespace ps2_stubs
