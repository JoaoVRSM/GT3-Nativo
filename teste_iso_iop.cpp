#include "emulator/services/iop_iso9660.h"
#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_kernel.h"
#include "emulator/core/iop_memory.h"
#include "emulator/imports/iop_cdvd.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using namespace ps2x::iop;
    using namespace ps2x::iop::detail;
    constexpr uint32_t kSector = 2048u;
    constexpr uint32_t kRootLsn = 21u;
    constexpr uint32_t kDirLsn = 22u;
    constexpr uint32_t kLargeLsn = 0x110000u;
    constexpr uint32_t kLargeSize = 0xC0000000u; // 3 GiB, larger than signed 32-bit.
    constexpr uint32_t kVolumeSectors = 0x300000u; // sparse virtual 6-GiB image.

    // Only the directory metadata occupies RAM. File offsets and image length
    // deliberately exceed 2 GiB, so no large fixture download/file is needed.
    class SparseIsoHost final : public IopHost
    {
    public:
        std::vector<uint8_t> bytes = std::vector<uint8_t>(32u * kSector, 0u);
        uint64_t imageLength = uint64_t{kVolumeSectors} * kSector;
        std::string imagePath = "virtual-test.iso";
        std::string cdRoot;
        std::string virtualFilePath;
        std::vector<uint8_t> virtualFileBytes;
        bool missingImage = false;
        bool failSize = false;
        uint64_t shortReadOffset = UINT64_MAX;
        uint64_t failedReadOffset = UINT64_MAX;
        unsigned opens = 0u, closes = 0u, liveHandles = 0u;
        bool wrongHandle = false;
        std::vector<uint64_t> readOffsets;

        bool readGuest(uint32_t, void *, size_t) const override { return false; }
        bool writeGuest(uint32_t, const void *, size_t) override { return false; }
        bool zeroGuest(uint32_t, size_t) override { return false; }
        bool normalizeGuestAddress(uint32_t address, uint32_t &normalized) const override
        { normalized = address; return false; }
        uint32_t allocateIopHandle(IopHandleKind) override { return 1u; }
        uint32_t allocateGuest(uint32_t, uint32_t) override { return 0u; }
        void freeGuest(uint32_t) override {}
        void audioCommand(uint32_t, uint32_t, GuestBuffer, GuestBuffer) override {}
        std::string hostPath(HostPathKind kind) const override
        {
            if (kind == HostPathKind::CdImage) return imagePath;
            if (kind == HostPathKind::CdRoot) return cdRoot;
            return {};
        }
        std::string translateGuestPath(std::string_view path) const override { return std::string(path); }
        uint64_t openHostFile(std::string_view path) override
        {
            ++opens;
            if (!virtualFilePath.empty() && std::filesystem::path(path) == std::filesystem::path(virtualFilePath))
            {
                ++liveHandles;
                return 0x123456789ABDull;
            }
            if (path != imagePath || missingImage) return 0u;
            ++liveHandles;
            return 0x123456789ABCull; // Handle truncation is also detectable.
        }
        bool hostFileSize(uint64_t handle, uint64_t &size) const override
        {
            if (handle == 0x123456789ABDull) { size = virtualFileBytes.size(); return true; }
            if (handle != 0x123456789ABCull || failSize) return false;
            size = imageLength;
            return true;
        }
        bool readHostFile(uint64_t handle, uint64_t offset, void *destination,
                          size_t size, size_t &bytesRead) override
        {
            bytesRead = 0u;
            if (handle == 0x123456789ABDull)
            {
                if (offset > virtualFileBytes.size() || size > virtualFileBytes.size() - offset) return false;
                if (size != 0u) std::memcpy(destination, virtualFileBytes.data() + offset, size);
                bytesRead = size;
                return true;
            }
            if (handle != 0x123456789ABCull)
            { wrongHandle = true; return false; }
            readOffsets.push_back(offset);
            if (offset == failedReadOffset || offset > imageLength || size > imageLength - offset) return false;
            const size_t actual = offset == shortReadOffset && size != 0u ? size - 1u : size;
            if (actual != 0u) std::memset(destination, 0, actual);
            if (offset < bytes.size())
            {
                const size_t available = static_cast<size_t>(std::min<uint64_t>(actual, bytes.size() - offset));
                if (available != 0u) std::memcpy(destination, bytes.data() + offset, available);
            }
            bytesRead = actual;
            return true;
        }
        void closeHostFile(uint64_t handle) override
        {
            if ((handle != 0x123456789ABCull && handle != 0x123456789ABDull) || liveHandles == 0u) wrongHandle = true;
            else { --liveHandles; ++closes; }
        }
        int32_t memoryCard(const MemoryCardRequest &) override { return 0; }
        bool hasGuestFunction(uint32_t) const override { return false; }
        bool invokeGuestFunction(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                 uint32_t, uint32_t *) override { return false; }
        void log(LogLevel, std::string_view) override {}
    };

    void both16(uint8_t *out, uint16_t value)
    {
        out[0] = uint8_t(value); out[1] = uint8_t(value >> 8u);
        out[2] = uint8_t(value >> 8u); out[3] = uint8_t(value);
    }

    void both32(uint8_t *out, uint32_t value)
    {
        for (unsigned n = 0u; n < 4u; ++n)
        { out[n] = uint8_t(value >> (8u * n)); out[4u + n] = uint8_t(value >> (8u * (3u - n))); }
    }

    std::vector<uint8_t> directoryRecord(std::string_view name, uint32_t lsn, uint32_t size, bool directory = false)
    {
        std::vector<uint8_t> record(33u + name.size() + (name.size() % 2u == 0u ? 1u : 0u), 0u);
        record[0] = static_cast<uint8_t>(record.size());
        both32(record.data() + 2u, lsn);
        both32(record.data() + 10u, size);
        record[25u] = directory ? 2u : 0u;
        both16(record.data() + 28u, 1u);
        record[32u] = static_cast<uint8_t>(name.size());
        std::memcpy(record.data() + 33u, name.data(), name.size());
        return record;
    }

    SparseIsoHost goodImage()
    {
        SparseIsoHost host;
        auto *pvd = host.bytes.data() + 16u * kSector;
        pvd[0] = 1u; std::memcpy(pvd + 1u, "CD001", 5u); pvd[6] = 1u;
        both32(pvd + 80u, kVolumeSectors);
        both16(pvd + 120u, 1u); both16(pvd + 124u, 1u); both16(pvd + 128u, kSector);
        pvd[881u] = 1u;
        const std::string dot(1u, '\0'), parent(1u, '\1');
        const auto root = directoryRecord(dot, kRootLsn, kSector, true);
        std::memcpy(pvd + 156u, root.data(), root.size());
        auto *terminator = host.bytes.data() + 17u * kSector;
        terminator[0] = 255u; std::memcpy(terminator + 1u, "CD001", 5u); terminator[6] = 1u;
        size_t rootCursor = kRootLsn * kSector;
        const auto putRoot = [&](const std::vector<uint8_t> &record)
        { std::memcpy(host.bytes.data() + rootCursor, record.data(), record.size()); rootCursor += record.size(); };
        putRoot(root);
        putRoot(directoryRecord(parent, kRootLsn, kSector, true));
        putRoot(directoryRecord("DIR", kDirLsn, kSector, true));
        putRoot(directoryRecord("GT3.VOL;1", kLargeLsn, kLargeSize));
        putRoot(directoryRecord("ROOT.TXT;1", 23u, 16u));
        size_t dirCursor = kDirLsn * kSector;
        const auto putDir = [&](const std::vector<uint8_t> &record)
        { std::memcpy(host.bytes.data() + dirCursor, record.data(), record.size()); dirCursor += record.size(); };
        putDir(directoryRecord(dot, kDirLsn, kSector, true));
        putDir(directoryRecord(parent, kRootLsn, kSector, true));
        putDir(directoryRecord("CORE.GT3;1", 24u, 32u));
        return host;
    }

    bool expect(bool value, const std::string &message)
    {
        if (!value) std::cerr << "FAIL: " << message << '\n';
        return value;
    }

    bool handlesClosed(const SparseIsoHost &host)
    { return host.liveHandles == 0u && !host.wrongHandle && host.closes <= host.opens; }

    bool expectStatus(SparseIsoHost &host, std::string_view path, Iso9660LookupStatus status, const char *label)
    {
        const auto result = lookupIso9660(host, path);
        return expect(result.status == status && bool(result) == (status == Iso9660LookupStatus::Found), label) &&
               expect(handlesClosed(host), std::string(label) + ": leaked or truncated handle");
    }

    // A real directory makes virtual-disc fallback capable of succeeding. Its
    // tiny GT3.VOL must never replace the configured ISO's 3-GiB file/real LSN.
    struct VirtualRootFixture
    {
        std::filesystem::path directory;
        std::filesystem::path file;
        VirtualRootFixture()
        {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            directory = std::filesystem::path("E:/GT3-Nativo/temporarios") / ("teste-iso-iop-" + std::to_string(stamp));
            std::filesystem::create_directories(directory);
            file = directory / "GT3.VOL";
            std::ofstream output(file, std::ios::binary);
            output << "VIRTUAL!";
        }
        ~VirtualRootFixture()
        {
            // Remove only the two exact objects created above; no recursive deletion.
            std::error_code ignored;
            std::filesystem::remove(file, ignored);
            std::filesystem::remove(directory, ignored);
        }
        void configure(SparseIsoHost &host) const
        {
            host.cdRoot = directory.string();
            host.virtualFilePath = file.string();
            host.virtualFileBytes.assign({'V', 'I', 'R', 'T', 'U', 'A', 'L', '!'});
        }
    };

    bool searchThroughCdvd(SparseIsoHost &host, uint32_t expectedLsn, uint32_t expectedSize)
    {
        IopMemory memory;
        IopKernel kernel(memory);
        IopCdvd cdvd(host, memory, kernel);
        IopCpuState cpu{};
        constexpr uint32_t nameAddress = 0x1000u, outputAddress = 0x2000u;
        constexpr char path[] = "cdrom0:\\GT3.VOL;1";
        bool ok = expect(memory.writeRam(nameAddress, path, sizeof(path)), "Could not prepare CDVD search path");
        std::array<uint8_t, 32u> result{};
        result.fill(0xA5u);
        ok &= expect(memory.writeRam(outputAddress, result.data(), result.size()), "Could not prepare CDVD output");
        cpu.gpr[4] = outputAddress; cpu.gpr[5] = nameAddress;
        ok &= expect(cdvd.dispatchImport(10u, cpu) && cpu.gpr[2] == 1u, "IopCdvd search did not find configured ISO file");
        ok &= expect(memory.read32(outputAddress) == expectedLsn && memory.read32(outputAddress + 4u) == expectedSize,
                     "IopCdvd search returned synthetic LSN/size instead of ISO metadata");
        return ok;
    }

    bool checkCdvdIntegration()
    {
        VirtualRootFixture virtualRoot;
        bool ok = true;
        {
            auto host = goodImage();
            virtualRoot.configure(host);
            ok &= searchThroughCdvd(host, kLargeLsn, kLargeSize);
            ok &= expect(handlesClosed(host), "CDVD search leaked an image handle");
        }
        {
            auto host = goodImage();
            virtualRoot.configure(host);
            host.bytes[16u * kSector + 1u] = 'X';
            {
                IopMemory memory;
                IopKernel kernel(memory);
                IopCdvd cdvd(host, memory, kernel);
                IopCpuState cpu{};
                constexpr char path[] = "cdrom0:\\GT3.VOL;1";
                std::array<uint8_t, 32u> before{}, after{};
                before.fill(0xA5u);
                ok &= expect(memory.writeRam(0x1000u, path, sizeof(path)) && memory.writeRam(0x2000u, before.data(), before.size()),
                             "Could not prepare malformed ISO search");
                cpu.gpr[4] = 0x2000u; cpu.gpr[5] = 0x1000u;
                ok &= expect(cdvd.dispatchImport(10u, cpu) && cpu.gpr[2] == 0u,
                             "Configured malformed ISO search silently fell back to virtual disc");
                ok &= expect(memory.readRam(0x2000u, after.data(), after.size()) && before == after,
                             "Failed configured ISO search altered the output structure");
            }
            ok &= expect(handlesClosed(host), "Failed CDVD search leaked an image handle");
        }
        {
            auto host = goodImage();
            virtualRoot.configure(host);
            host.failedReadOffset = 16u * kSector;
            {
                IopMemory memory;
                IopKernel kernel(memory);
                IopCdvd cdvd(host, memory, kernel);
                IopCpuState cpu{};
                std::array<uint8_t, kSector> before{}, after{};
                before.fill(0xA5u);
                ok &= expect(memory.writeRam(0x4000u, before.data(), before.size()), "Could not prepare CDVD read destination");
                cpu.gpr[4] = 16u; cpu.gpr[5] = 1u; cpu.gpr[6] = 0x4000u;
                ok &= expect(cdvd.dispatchImport(6u, cpu) && cpu.gpr[2] == 0u,
                             "Configured ISO read failure silently fell back to synthetic PVD");
                ok &= expect(memory.readRam(0x4000u, after.data(), after.size()) && before == after,
                             "Failed configured ISO read altered the destination buffer");
            }
            ok &= expect(handlesClosed(host), "Failed CDVD read leaked the persistent image handle");
        }
        if (ok) std::cout << "PASS: IopCdvd uses actual ISO LSNs and preserves configured-image failures\n";
        return ok;
    }

    bool checkRealGt3Metadata()
    {
        const std::filesystem::path image = "E:/GT3-Nativo/jogo/disco/Gran Turismo 3 PAL v1.00.iso";
        SparseIsoHost host;
        std::error_code error;
        host.imageLength = std::filesystem::file_size(image, error);
        if (!expect(!error, "GT3 ISO unavailable for optional metadata test")) return false;
        host.bytes.resize(1024u * 1024u);
        std::ifstream input(image, std::ios::binary);
        input.read(reinterpret_cast<char *>(host.bytes.data()), static_cast<std::streamsize>(host.bytes.size()));
        if (!expect(input.gcount() == static_cast<std::streamsize>(host.bytes.size()), "Could not read first 1 MiB of GT3 ISO")) return false;
        const auto result = lookupIso9660(host, "cdrom0:\\GT3.VOL;1");
        bool ok = expect(result.status == Iso9660LookupStatus::Found && result.info.lsn == 1181u && result.info.size == 3684579328u,
                         "Actual GT3 metadata did not yield LSN 1181 and 3684579328 bytes");
        ok &= searchThroughCdvd(host, 1181u, 3684579328u);
        ok &= expect(std::all_of(host.readOffsets.begin(), host.readOffsets.end(), [&](uint64_t offset) { return offset < host.bytes.size(); }),
                     "Metadata-only lookup attempted to read beyond the first 1 MiB");
        ok &= expect(handlesClosed(host), "Actual GT3 metadata lookup leaked handles");
        if (ok) std::cout << "PASS: first 1 MiB of actual GT3 ISO identifies GT3.VOL LSN=1181 size=3684579328\n";
        return ok;
    }
}

int main(int argc, char **argv)
{
    if (argc > 1 && std::string_view(argv[1]) == "--gt3-metadata") return checkRealGt3Metadata() ? 0 : 1;
    bool ok = true;
    for (std::string_view path : {"GT3.VOL", "gt3.vol;1", "/GT3.VOL;1", "cdrom0:\\GT3.VOL;1", "CDROM0:/gt3.vol"})
    {
        auto host = goodImage();
        const auto result = lookupIso9660(host, path);
        ok &= expect(result.status == Iso9660LookupStatus::Found && bool(result), "Valid large-file lookup failed: " + std::string(path));
        ok &= expect(result.info.lsn == kLargeLsn && result.info.size == kLargeSize && !result.info.directory,
                     "Lost real LSN or unsigned size above 2 GiB");
        ok &= expect(uint64_t{result.info.lsn} * kSector > 0x7FFFFFFFull, "Fixture file offset did not exceed 2 GiB");
        ok &= expect(handlesClosed(host) && host.opens == 1u && host.closes == 1u, "Successful lookup leaked a handle");
    }
    for (std::string_view path : {"dir/core.gt3", "/DIR/CORE.GT3;1", "cdrom0:\\DIR\\CORE.GT3;1"})
    {
        auto host = goodImage();
        const auto result = lookupIso9660(host, path);
        ok &= expect(result.status == Iso9660LookupStatus::Found && result.info.lsn == 24u && result.info.size == 32u,
                     "Nested, case-insensitive directory lookup failed: " + std::string(path));
        ok &= expect(handlesClosed(host), "Nested lookup leaked a handle");
    }
    for (std::string_view path : {"MISSING.BIN", "DIR/MISSING", "GT3.VOL;2", "DIR/CORE.GT3;2", "ROOT.TXT/CHILD"})
    {
        auto host = goodImage();
        ok &= expectStatus(host, path, Iso9660LookupStatus::NotFound, "Missing file, wrong version or non-directory path matched");
    }
    for (const std::string &path : std::vector<std::string>{"../GT3.VOL", "DIR/../CORE.GT3", "cdrom0:\\..\\GT3.VOL;1", "host0:/GT3.VOL", "cdrom2:/GT3.VOL", std::string("GT3.VOL\0;1", 10u)})
    {
        auto host = goodImage();
        ok &= expectStatus(host, path, Iso9660LookupStatus::InvalidPath, "Unsafe path was not rejected");
    }
    {
        auto host = goodImage(); host.imagePath.clear();
        ok &= expectStatus(host, "GT3.VOL", Iso9660LookupStatus::NotConfigured, "No configured ISO was not distinguished");
        ok &= expect(host.opens == 0u && host.closes == 0u, "Unconfigured image performed file I/O");
    }
    {
        auto host = goodImage(); host.missingImage = true;
        ok &= expectStatus(host, "GT3.VOL", Iso9660LookupStatus::ReadError, "Configured missing image was treated as unconfigured");
        ok &= expect(host.opens == 1u && host.closes == 0u, "Failed open closed a nonexistent handle");
    }
    {
        auto host = goodImage(); host.failSize = true;
        ok &= expectStatus(host, "GT3.VOL", Iso9660LookupStatus::ReadError, "Image size failure was ignored");
        ok &= expect(host.closes == 1u, "Size failure leaked a handle");
    }
    {
        auto host = goodImage(); host.bytes[16u * kSector + 1u] = 'X';
        ok &= expectStatus(host, "GT3.VOL", Iso9660LookupStatus::InvalidImage, "Malformed PVD signature accepted");
    }
    {
        auto host = goodImage(); host.bytes[16u * kSector + 84u] ^= 1u;
        ok &= expectStatus(host, "GT3.VOL", Iso9660LookupStatus::InvalidImage, "Mismatched dual-endian volume size accepted");
    }
    {
        auto host = goodImage(); both16(host.bytes.data() + 16u * kSector + 128u, 1024u);
        ok &= expectStatus(host, "GT3.VOL", Iso9660LookupStatus::InvalidImage, "Unsupported logical block size accepted");
    }
    {
        auto host = goodImage(); host.bytes[16u * kSector + 130u] ^= 1u;
        ok &= expectStatus(host, "GT3.VOL", Iso9660LookupStatus::InvalidImage, "Mismatched dual-endian block size accepted");
    }
    {
        auto host = goodImage(); both32(host.bytes.data() + 16u * kSector + 156u + 2u, kVolumeSectors);
        ok &= expectStatus(host, "GT3.VOL", Iso9660LookupStatus::InvalidImage, "Root extent outside the image accepted");
    }
    {
        auto host = goodImage(); host.imageLength = uint64_t{kVolumeSectors - 1u} * kSector;
        ok &= expectStatus(host, "GT3.VOL", Iso9660LookupStatus::InvalidImage, "Volume larger than image accepted");
    }
    {
        auto host = goodImage();
        // Replace all root entries with records that reach byte 2032. The next
        // record claims 40 bytes and must not cross the directory sector edge.
        auto *root = host.bytes.data() + kRootLsn * kSector;
        std::memset(root, 0, kSector);
        const auto paddingRecord = directoryRecord(std::string(221u, 'A'), 23u, 1u);
        for (size_t n = 0u; n < 8u; ++n) std::memcpy(root + n * paddingRecord.size(), paddingRecord.data(), paddingRecord.size());
        const auto crossing = directoryRecord("BAD;1", 23u, 1u);
        std::memcpy(root + 2032u, crossing.data(), 16u); root[2032u] = 40u;
        ok &= expectStatus(host, "MISSING", Iso9660LookupStatus::InvalidImage, "Directory record crossing a sector accepted");
    }
    {
        auto host = goodImage(); host.bytes[kRootLsn * kSector] = 33u;
        ok &= expectStatus(host, "MISSING", Iso9660LookupStatus::InvalidImage, "Directory record with truncated identifier accepted");
    }
    for (uint64_t offset : {uint64_t{16u} * kSector, uint64_t{kRootLsn} * kSector, uint64_t{kDirLsn} * kSector})
    {
        auto host = goodImage(); host.shortReadOffset = offset;
        ok &= expectStatus(host, "DIR/CORE.GT3", Iso9660LookupStatus::ReadError, "Short successful read accepted as a full sector");
        ok &= expect(host.closes == 1u, "Short read leaked a handle");
    }
    {
        auto host = goodImage(); host.failedReadOffset = uint64_t{kRootLsn} * kSector;
        ok &= expectStatus(host, "GT3.VOL", Iso9660LookupStatus::ReadError, "Failed directory read ignored");
    }
    if (ok) std::cout << "PASS: ISO9660 paths, true LSNs, sizes over 2 GiB, malformed-image bounds and handle cleanup\n";
    ok &= checkCdvdIntegration();
    return ok ? 0 : 1;
}
