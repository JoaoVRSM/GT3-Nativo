#pragma once

#include "ps2x/iop/iop_host.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ps2x::iop::detail
{
    enum class Iso9660LookupStatus
    {
        NotConfigured,
        Found,
        NotFound,
        InvalidPath,
        InvalidImage,
        ReadError,
    };

    struct Iso9660FileInfo
    {
        uint32_t lsn = 0u;
        uint32_t size = 0u;
        std::string leaf;
        bool directory = false;
    };

    struct Iso9660LookupResult
    {
        Iso9660LookupStatus status = Iso9660LookupStatus::NotConfigured;
        Iso9660FileInfo info;
        explicit operator bool() const noexcept { return status == Iso9660LookupStatus::Found; }
    };

    namespace iso9660_detail
    {
        constexpr uint32_t sectorSize = 2048u;
        constexpr uint64_t directoryReadBudget = 32u * 1024u * 1024u;

        inline uint16_t le16(const uint8_t *p)
        {
            return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8u));
        }

        inline uint16_t be16(const uint8_t *p)
        {
            return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8u) | p[1]);
        }

        inline uint32_t le32(const uint8_t *p)
        {
            return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
                   (static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
        }

        inline uint32_t be32(const uint8_t *p)
        {
            return (static_cast<uint32_t>(p[0]) << 24u) | (static_cast<uint32_t>(p[1]) << 16u) |
                   (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
        }

        inline std::string upperAscii(std::string_view value)
        {
            std::string result(value);
            for (char &c : result)
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            return result;
        }

        struct Name
        {
            std::string base;
            std::string version;
        };

        inline bool splitName(std::string_view value, Name &name)
        {
            const size_t semicolon = value.find(';');
            name.base = upperAscii(value.substr(0u, semicolon));
            name.version.clear();
            if (name.base.empty()) return false;
            if (semicolon != std::string_view::npos)
            {
                const std::string_view version = value.substr(semicolon + 1u);
                if (version.empty() || version.size() > 5u ||
                    !std::all_of(version.begin(), version.end(), [](char c) { return c >= '0' && c <= '9'; }))
                    return false;
                uint32_t number = 0u;
                for (const char c : version) number = number * 10u + static_cast<uint32_t>(c - '0');
                if (number == 0u || number > 32767u) return false;
                name.version = std::to_string(number);
            }
            return true;
        }

        inline bool pathComponents(std::string_view path, std::vector<Name> &components)
        {
            if (path.empty() || path.size() > 4096u) return false;
            for (const unsigned char c : path)
                if (c < 0x20u || c == 0x7Fu) return false;
            const size_t colon = path.find(':');
            if (colon != std::string_view::npos)
            {
                const std::string device = upperAscii(path.substr(0u, colon));
                if (device != "CDROM0" && device != "CDROM") return false;
                path.remove_prefix(colon + 1u);
                if (path.find(':') != std::string_view::npos) return false;
            }
            size_t begin = 0u;
            while (begin < path.size())
            {
                const size_t end = path.find_first_of("/\\", begin);
                const std::string_view part = path.substr(begin, end == std::string_view::npos ? path.size() - begin : end - begin);
                begin = end == std::string_view::npos ? path.size() : end + 1u;
                if (part.empty() || part == ".") continue;
                Name name;
                if (!splitName(part, name) || name.base == "." || name.base == ".." || components.size() >= 64u)
                    return false;
                components.push_back(std::move(name));
            }
            return true;
        }

        struct Record
        {
            Iso9660FileInfo info;
            std::string_view identifier;
            bool unsupported = false;
        };

        inline bool parseRecord(const uint8_t *p, size_t available, uint64_t volumeBytes, Record &record)
        {
            if (available < 34u || p[0] < 34u || p[0] > available || (p[0] & 1u) != 0u) return false;
            const size_t identifierSize = p[32];
            const size_t minimum = 33u + identifierSize + ((identifierSize & 1u) == 0u ? 1u : 0u);
            if (identifierSize == 0u || minimum > p[0]) return false;
            const uint32_t extent = le32(p + 2u);
            const uint32_t size = le32(p + 10u);
            if (extent != be32(p + 6u) || size != be32(p + 14u) ||
                le16(p + 28u) != be16(p + 30u) || le16(p + 28u) != 1u) return false;
            const uint64_t dataLsn = static_cast<uint64_t>(extent) + p[1];
            const uint64_t byteOffset = dataLsn * sectorSize;
            if (dataLsn > UINT32_MAX || byteOffset > volumeBytes || size > volumeBytes - byteOffset) return false;
            record.info.lsn = static_cast<uint32_t>(dataLsn);
            record.info.size = size;
            record.info.directory = (p[25] & 2u) != 0u;
            record.identifier = std::string_view(reinterpret_cast<const char *>(p + 33u), identifierSize);
            record.unsupported = (p[25] & 0x80u) != 0u || p[26] != 0u || p[27] != 0u;
            return true;
        }
    }

    // Reads single-extent ISO9660 files from the configured 2048-byte-sector
    // image. NotConfigured is the only result permitting a virtual-disc
    // fallback; malformed/missing configured images must keep their real LSNs
    // authoritative. No file payload is read or allocated during lookup.
    inline Iso9660LookupResult lookupIso9660(IopHost &host, std::string_view guestPath)
    {
        using namespace iso9660_detail;
        using Status = Iso9660LookupStatus;
        const auto failed = [](Status status) { return Iso9660LookupResult{status, {}}; };
        const std::string image = host.hostPath(HostPathKind::CdImage);
        if (image.empty()) return failed(Status::NotConfigured);
        std::vector<Name> components;
        if (!pathComponents(guestPath, components)) return failed(Status::InvalidPath);
        const uint64_t handle = host.openHostFile(image);
        if (handle == 0u) return failed(Status::ReadError);
        struct FileGuard
        {
            IopHost &host;
            uint64_t handle;
            ~FileGuard() { host.closeHostFile(handle); }
        } guard{host, handle};
        uint64_t imageBytes = 0u;
        if (!host.hostFileSize(handle, imageBytes)) return failed(Status::ReadError);
        if (imageBytes < 17u * sectorSize) return failed(Status::InvalidImage);
        const auto readSector = [&](uint64_t lsn, std::array<uint8_t, sectorSize> &sector)
        {
            const uint64_t offset = lsn * static_cast<uint64_t>(sectorSize);
            if (offset > imageBytes || sectorSize > imageBytes - offset) return false;
            size_t count = 0u;
            return host.readHostFile(handle, offset, sector.data(), sector.size(), count) && count == sector.size();
        };

        std::array<uint8_t, sectorSize> sector{};
        bool foundPvd = false;
        for (uint64_t lsn = 16u; lsn < 80u; ++lsn)
        {
            if (!readSector(lsn, sector)) return failed(Status::ReadError);
            if (std::string_view(reinterpret_cast<const char *>(sector.data() + 1u), 5u) != "CD001" || sector[6] != 1u)
                return failed(Status::InvalidImage);
            if (sector[0] == 1u) { foundPvd = true; break; }
            if (sector[0] == 255u) break;
            if (sector[0] > 3u) return failed(Status::InvalidImage);
        }
        if (!foundPvd) return failed(Status::InvalidImage);
        const uint32_t volumeSectors = le32(sector.data() + 80u);
        if (volumeSectors == 0u || volumeSectors != be32(sector.data() + 84u) ||
            le16(sector.data() + 128u) != sectorSize || be16(sector.data() + 130u) != sectorSize)
            return failed(Status::InvalidImage);
        const uint64_t volumeBytes = static_cast<uint64_t>(volumeSectors) * sectorSize;
        if (volumeBytes > imageBytes || volumeBytes < 17u * sectorSize) return failed(Status::InvalidImage);
        Record root;
        if (!parseRecord(sector.data() + 156u, sector.size() - 156u, volumeBytes, root) ||
            !root.info.directory || root.unsupported || root.identifier.size() != 1u || root.identifier[0] != '\0')
            return failed(Status::InvalidImage);
        Iso9660FileInfo current = root.info;
        uint64_t scannedBytes = 0u;
        for (size_t componentIndex = 0u; componentIndex < components.size(); ++componentIndex)
        {
            if (!current.directory) return failed(Status::NotFound);
            if (current.size == 0u || current.size > directoryReadBudget - scannedBytes)
                return failed(Status::InvalidImage);
            bool found = false;
            for (uint64_t cursor = 0u; cursor < current.size && !found; cursor += sectorSize)
            {
                if (!readSector(static_cast<uint64_t>(current.lsn) + cursor / sectorSize, sector))
                    return failed(Status::ReadError);
                const size_t limit = static_cast<size_t>(std::min<uint64_t>(sectorSize, current.size - cursor));
                scannedBytes += limit;
                for (size_t offset = 0u; offset < limit;)
                {
                    const uint8_t length = sector[offset];
                    if (length == 0u) break; // Padding to the next logical block.
                    Record record;
                    if (!parseRecord(sector.data() + offset, limit - offset, volumeBytes, record))
                        return failed(Status::InvalidImage);
                    offset += length;
                    if (record.identifier.size() == 1u &&
                        (record.identifier[0] == '\0' || record.identifier[0] == '\1')) continue;
                    Name candidate;
                    if (!splitName(record.identifier, candidate)) return failed(Status::InvalidImage);
                    const Name &wanted = components[componentIndex];
                    if (candidate.base != wanted.base || (!wanted.version.empty() && wanted.version != candidate.version)) continue;
                    if (record.unsupported) return failed(Status::InvalidImage);
                    record.info.leaf = std::move(candidate.base);
                    current = std::move(record.info);
                    found = true;
                    break;
                }
            }
            if (!found) return failed(Status::NotFound);
        }
        return {Status::Found, std::move(current)};
    }
}
