#pragma once

#include "runtime/recomp_launcher.h"
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps2x::gs_shader_cache
{
    struct SourceKey
    {
        uint64_t vsHashA = 0;
        uint64_t vsHashB = 0;
        uint32_t vsLength = 0;
        uint64_t fsHashA = 0;
        uint64_t fsHashB = 0;
        uint32_t fsLength = 0;

        bool operator==(const SourceKey &rhs) const noexcept
        {
            return vsHashA == rhs.vsHashA && vsHashB == rhs.vsHashB && vsLength == rhs.vsLength &&
                   fsHashA == rhs.fsHashA && fsHashB == rhs.fsHashB && fsLength == rhs.fsLength;
        }
    };

    struct SourceKeyHash
    {
        size_t operator()(const SourceKey &k) const noexcept
        {
            uint64_t h = k.vsHashA ^ (k.fsHashA * 0x9E3779B97F4A7C15ull);
            h ^= (k.vsHashB << 13) | (k.vsHashB >> 51);
            h ^= (k.fsHashB * 0xBF58476D1CE4E5B9ull) ^ (static_cast<uint64_t>(k.vsLength) << 32) ^ k.fsLength;
            h ^= h >> 30;
            h *= 0xBF58476D1CE4E5B9ull;
            h ^= h >> 27;
            return static_cast<size_t>(h);
        }
    };

    inline void hashDual64(const void *data, size_t len, uint64_t &outA, uint64_t &outB)
    {
        const auto *bytes = static_cast<const uint8_t *>(data);
        uint64_t a = 14695981039346656037ull;
        uint64_t b = 0x9E3779B97F4A7C15ull ^ (static_cast<uint64_t>(len) * 0xBF58476D1CE4E5B9ull);
        for (size_t i = 0; i < len; ++i)
        {
            const uint8_t v = bytes[i];
            a = (a ^ v) * 1099511628211ull;
            b = (b ^ (static_cast<uint64_t>(v) + (i & 0xFFu))) * 0x94D049BB133111EBull;
            b = (b << 29) | (b >> 35);
        }
        a ^= a >> 33;
        a *= 0xFF51AFD7ED558CCDull;
        a ^= a >> 33;
        outA = a;
        outB = b;
    }

    inline std::string joinParts(std::initializer_list<const char *> parts)
    {
        size_t total = 0;
        for (const char *p : parts)
            total += p ? std::strlen(p) : 0u;
        std::string out;
        out.reserve(total);
        for (const char *p : parts)
            if (p)
                out.append(p);
        return out;
    }

    class DiskShaderCache
    {
    public:
        static constexpr uint32_t kFileMagic = 0x53433242u; // "B2CS"
        static constexpr uint32_t kFileVersion = 1u;

        struct Stats
        {
            bool enabled = false;
            bool supported = false;
            uint32_t hits = 0;
            uint32_t misses = 0;
            uint32_t invalidated = 0;
            double totalMs = 0.0;
            std::string cacheDir;
        };

        ~DiskShaderCache() { close(); }

        void initialize(const GSGL::Api &g, std::string cacheDirectory = "cache/gl_shaders")
        {
            close();
            stats_ = {};
            if (cacheDirectory == "cache/gl_shaders")
                cacheDirectory = basara::recomp_launcher::shaderCacheDir().string();
            stats_.cacheDir = std::move(cacheDirectory);

            const char *disableEnv = std::getenv("BASARA_DISABLE_SHADER_CACHE");
            if (disableEnv && disableEnv[0] == '1')
            {
                std::fprintf(stderr, "[gs-shader-cache] disabled via BASARA_DISABLE_SHADER_CACHE=1\n");
                return;
            }

            if (!g.ProgramParameteri || !g.GetProgramBinary || !g.ProgramBinary || !g.GetIntegerv || !g.GetProgramiv)
                return;

            GSGL::GLint numFormats = 0;
            g.GetIntegerv(GSGL::kNumProgramBinaryFormats, &numFormats);
            if (numFormats <= 0)
            {
                std::fprintf(stderr, "[gs-shader-cache] driver reports 0 binary formats; falling back to compile\n");
                return;
            }
            stats_.supported = true;

            const char *vendor = g.GetString ? reinterpret_cast<const char *>(g.GetString(GSGL::kVendor)) : "";
            const char *renderer = g.GetString ? reinterpret_cast<const char *>(g.GetString(GSGL::kRenderer)) : "";
            const char *version = g.GetString ? reinterpret_cast<const char *>(g.GetString(GSGL::kVersion)) : "";
            std::string gpuId = std::string(vendor ? vendor : "") + "|" + (renderer ? renderer : "") + "|" + (version ? version : "");
            uint64_t idA = 0, idB = 0;
            hashDual64(gpuId.data(), gpuId.size(), idA, idB);
            gpuHash_ = idA ^ idB;

            std::error_code ec;
            std::filesystem::create_directories(stats_.cacheDir, ec);
            if (ec)
            {
                std::fprintf(stderr, "[gs-shader-cache] failed to create '%s': %s\n", stats_.cacheDir.c_str(), ec.message().c_str());
                return;
            }

            char suffix[32]{};
            std::snprintf(suffix, sizeof(suffix), "shaders_%016llx", static_cast<unsigned long long>(gpuHash_));
            const std::filesystem::path dirPath(stats_.cacheDir);
            indexPath_ = (dirPath / (std::string(suffix) + ".idx")).string();
            blobPath_ = (dirPath / (std::string(suffix) + ".bin")).string();

            if (!openExisting())
                recreate();

            stats_.enabled = (indexFile_ != nullptr && blobFile_ != nullptr);
            if (stats_.enabled)
            {
                std::fprintf(stderr, "[gs-shader-cache] ready (%zu cached entries, formats=%d, dir=%s)\n",
                             index_.size(), static_cast<int>(numFormats), stats_.cacheDir.c_str());
            }
        }

        void close()
        {
            index_.clear();
            if (indexFile_)
            {
                std::fclose(indexFile_);
                indexFile_ = nullptr;
            }
            if (blobFile_)
            {
                std::fclose(blobFile_);
                blobFile_ = nullptr;
            }
        }

        template <typename CompileFn>
        bool getOrCreateProgram(const GSGL::Api &g,
                                const char *label,
                                std::initializer_list<const char *> vsParts,
                                std::initializer_list<const char *> fsParts,
                                const CompileFn &compileShaderFn,
                                GSGL::GLuint &outProgram,
                                std::string &outError,
                                bool *outFromCache = nullptr)
        {
            outProgram = 0;
            outError.clear();
            if (outFromCache)
                *outFromCache = false;

            const auto began = std::chrono::steady_clock::now();
            const std::string vsSrc = joinParts(vsParts);
            const std::string fsSrc = joinParts(fsParts);

            SourceKey key{};
            key.vsLength = static_cast<uint32_t>(vsSrc.size());
            key.fsLength = static_cast<uint32_t>(fsSrc.size());
            hashDual64(vsSrc.data(), vsSrc.size(), key.vsHashA, key.vsHashB);
            hashDual64(fsSrc.data(), fsSrc.size(), key.fsHashA, key.fsHashB);

            if (stats_.enabled && indexFile_ && blobFile_)
            {
                const auto it = index_.find(key);
                if (it != index_.end())
                {
                    const EntryValue &entry = it->second;
                    std::vector<uint8_t> blob(entry.blobSize);
                    const bool readOk =
                        std::fseek(blobFile_, static_cast<long>(entry.fileOffset), SEEK_SET) == 0 &&
                        std::fread(blob.data(), 1, blob.size(), blobFile_) == blob.size();
                    if (readOk)
                    {
                        const GSGL::GLuint prog = g.CreateProgram();
                        g.ProgramBinary(prog, static_cast<GSGL::GLenum>(entry.binaryFormat),
                                        blob.data(), static_cast<GSGL::GLsizei>(blob.size()));
                        GSGL::GLint linked = 0;
                        g.GetProgramiv(prog, GSGL::kLinkStatus, &linked);
                        if (linked)
                        {
                            const double ms = std::chrono::duration<double, std::milli>(
                                                  std::chrono::steady_clock::now() - began)
                                                  .count();
                            ++stats_.hits;
                            stats_.totalMs += ms;
                            outProgram = prog;
                            if (outFromCache)
                                *outFromCache = true;
                            std::fprintf(stderr, "[gs-shader-cache] hit '%s' (%zu bytes, %.2f ms)\n",
                                         label ? label : "program", blob.size(), ms);
                            return true;
                        }
                        g.DeleteProgram(prog);
                    }
                    ++stats_.invalidated;
                    std::fprintf(stderr, "[gs-shader-cache] binary rejected for '%s', recreating cache\n",
                                 label ? label : "program");
                    recreate();
                }
            }

            const GSGL::GLuint v = compileShaderFn(GSGL::kVertexShader, vsSrc.c_str());
            const GSGL::GLuint f = compileShaderFn(GSGL::kFragmentShader, fsSrc.c_str());
            if (!v || !f)
            {
                if (v) g.DeleteShader(v);
                if (f) g.DeleteShader(f);
                outError = "shader compile failed";
                return false;
            }

            const GSGL::GLuint prog = g.CreateProgram();
            g.AttachShader(prog, v);
            g.AttachShader(prog, f);
            if (stats_.supported && g.ProgramParameteri)
                g.ProgramParameteri(prog, GSGL::kProgramBinaryRetrievableHint, 1);
            g.LinkProgram(prog);
            g.DeleteShader(v);
            g.DeleteShader(f);

            GSGL::GLint linked = 0;
            g.GetProgramiv(prog, GSGL::kLinkStatus, &linked);
            if (!linked)
            {
                char log[2048]{};
                GSGL::GLsizei n = 0;
                if (g.GetProgramInfoLog)
                    g.GetProgramInfoLog(prog, sizeof(log), &n, log);
                outError = log;
                g.DeleteProgram(prog);
                return false;
            }

            const double ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - began)
                                  .count();
            ++stats_.misses;
            stats_.totalMs += ms;
            outProgram = prog;

            if (stats_.enabled && indexFile_ && blobFile_)
            {
                GSGL::GLint binLen = 0;
                g.GetProgramiv(prog, GSGL::kProgramBinaryLength, &binLen);
                if (binLen > 0)
                {
                    std::vector<uint8_t> binData(static_cast<size_t>(binLen));
                    GSGL::GLsizei written = 0;
                    GSGL::GLenum format = 0;
                    g.GetProgramBinary(prog, binLen, &written, &format, binData.data());
                    if (written > 0 && static_cast<size_t>(written) <= binData.size())
                    {
                        binData.resize(static_cast<size_t>(written));
                        if (writeEntry(key, binData, static_cast<uint32_t>(format)))
                        {
                            std::fprintf(stderr, "[gs-shader-cache] miss '%s' -> compiled & cached (%zu bytes, %.2f ms)\n",
                                         label ? label : "program", binData.size(), ms);
                            return true;
                        }
                    }
                }
            }

            std::fprintf(stderr, "[gs-shader-cache] compiled '%s' (uncached, %.2f ms)\n",
                         label ? label : "program", ms);
            return true;
        }

        const Stats &stats() const noexcept { return stats_; }

    private:
#pragma pack(push, 1)
        struct FileHeader
        {
            uint32_t magic = 0;
            uint32_t version = 0;
            uint64_t gpuHash = 0;
        };

        struct DiskEntry
        {
            uint64_t vsHashA = 0;
            uint64_t vsHashB = 0;
            uint32_t vsLength = 0;
            uint64_t fsHashA = 0;
            uint64_t fsHashB = 0;
            uint32_t fsLength = 0;
            uint32_t fileOffset = 0;
            uint32_t blobSize = 0;
            uint32_t binaryFormat = 0;
        };
#pragma pack(pop)

        struct EntryValue
        {
            uint32_t fileOffset = 0;
            uint32_t blobSize = 0;
            uint32_t binaryFormat = 0;
        };

        bool openExisting()
        {
            indexFile_ = std::fopen(indexPath_.c_str(), "r+b");
            blobFile_ = std::fopen(blobPath_.c_str(), "r+b");
            if (!indexFile_ || !blobFile_)
            {
                close();
                return false;
            }

            if (std::fseek(indexFile_, 0, SEEK_END) != 0)
            {
                close();
                return false;
            }
            const long idxLenSigned = std::ftell(indexFile_);
            if (idxLenSigned < static_cast<long>(sizeof(FileHeader)) ||
                ((static_cast<size_t>(idxLenSigned) - sizeof(FileHeader)) % sizeof(DiskEntry)) != 0u ||
                std::fseek(indexFile_, 0, SEEK_SET) != 0)
            {
                close();
                return false;
            }

            FileHeader hdr{};
            if (std::fread(&hdr, sizeof(hdr), 1, indexFile_) != 1 ||
                hdr.magic != kFileMagic || hdr.version != kFileVersion || hdr.gpuHash != gpuHash_)
            {
                close();
                return false;
            }

            if (std::fseek(blobFile_, 0, SEEK_END) != 0)
            {
                close();
                return false;
            }
            const long blobLenSigned = std::ftell(blobFile_);
            if (blobLenSigned < 0)
            {
                close();
                return false;
            }
            const uint64_t blobFileSize = static_cast<uint64_t>(blobLenSigned);

            for (;;)
            {
                DiskEntry entry{};
                if (std::fread(&entry, sizeof(entry), 1, indexFile_) != 1)
                {
                    if (std::feof(indexFile_))
                        break;
                    close();
                    return false;
                }
                if (entry.blobSize == 0u ||
                    static_cast<uint64_t>(entry.fileOffset) + static_cast<uint64_t>(entry.blobSize) > blobFileSize)
                {
                    close();
                    return false;
                }
                const SourceKey key{entry.vsHashA, entry.vsHashB, entry.vsLength,
                                    entry.fsHashA, entry.fsHashB, entry.fsLength};
                index_[key] = EntryValue{entry.fileOffset, entry.blobSize, entry.binaryFormat};
            }
            return true;
        }

        bool recreate()
        {
            close();
            indexFile_ = std::fopen(indexPath_.c_str(), "w+b");
            blobFile_ = std::fopen(blobPath_.c_str(), "w+b");
            if (!indexFile_ || !blobFile_)
            {
                close();
                stats_.enabled = false;
                return false;
            }

            FileHeader hdr{kFileMagic, kFileVersion, gpuHash_};
            if (std::fwrite(&hdr, sizeof(hdr), 1, indexFile_) != 1)
            {
                close();
                stats_.enabled = false;
                return false;
            }
            std::fflush(indexFile_);
            stats_.enabled = true;
            return true;
        }

        bool writeEntry(const SourceKey &key, const std::vector<uint8_t> &blob, uint32_t binaryFormat)
        {
            if (!blobFile_ || !indexFile_ || blob.empty())
                return false;
            if (std::fseek(blobFile_, 0, SEEK_END) != 0)
                return false;
            const long offsetSigned = std::ftell(blobFile_);
            if (offsetSigned < 0 || offsetSigned > 0x7FFFFFFFL)
                return false;

            const uint32_t fileOffset = static_cast<uint32_t>(offsetSigned);
            const uint32_t blobSize = static_cast<uint32_t>(blob.size());
            if (std::fwrite(blob.data(), 1, blob.size(), blobFile_) != blob.size())
                return false;

            DiskEntry entry{};
            entry.vsHashA = key.vsHashA;
            entry.vsHashB = key.vsHashB;
            entry.vsLength = key.vsLength;
            entry.fsHashA = key.fsHashA;
            entry.fsHashB = key.fsHashB;
            entry.fsLength = key.fsLength;
            entry.fileOffset = fileOffset;
            entry.blobSize = blobSize;
            entry.binaryFormat = binaryFormat;

            if (std::fseek(indexFile_, 0, SEEK_END) != 0 ||
                std::fwrite(&entry, sizeof(entry), 1, indexFile_) != 1)
                return false;

            std::fflush(blobFile_);
            std::fflush(indexFile_);
            index_[key] = EntryValue{fileOffset, blobSize, binaryFormat};
            return true;
        }

        std::FILE *indexFile_ = nullptr;
        std::FILE *blobFile_ = nullptr;
        std::string indexPath_;
        std::string blobPath_;
        uint64_t gpuHash_ = 0;
        std::unordered_map<SourceKey, EntryValue, SourceKeyHash> index_;
        Stats stats_{};
    };
} // namespace ps2x::gs_shader_cache
