#include "iop_compat_test_support.h"
#include <iomanip>

// Synthetic module: a JAL delay-slot load supplies the allocation size.
// By the time the imported function starts, that load has retired.
int main() try
{
    using namespace iop_test;
    Host host;
    IopSubsystem iop(host);
    Irx image;
    image.words(0, {
        0x03e08021u,                         // move s0, ra
        0x3c080001u, 0x35080100u,            // t0 = 0x10100
        0x24040000u, 0x24050010u,            // mode=0, stale size=16
        0x24060000u,                         // fixed address=0
        0x0c004025u, 0x8d050000u,            // jal 0x10094; lw a1, 0(t0)
        0xad020004u,                         // save returned allocation at 0x10104
        0x0200f821u,                         // restore ra
        0x03e00008u, 0x00001021u,            // jr ra; v0=0 (resident)
    });
    image.words(0x80, {0x41e00000u, 0, 0x101u, 0x6d737973u, 0x00006d65u,
                      0x03e00008u, 0x24000004u, 0, 0}); // sysmem:4
    image.words(0x100, {0x200u, 0});
    image.install(host);
    const auto loaded = iop.loadModuleBuffer(0x1000u);
    require(loaded.moduleId > 0 && loaded.startResult == 0, "module load failed");
    uint32_t first = 0;
    require(iop.readMemory(0x10104u, &first, sizeof(first)), "allocation pointer missing");
    const uint32_t next = iop.allocateMemory(16);
    std::cout << "first=0x" << std::hex << first << " next=0x" << next
              << " allocated_size=0x" << (next - first) << std::endl;
    require(first != 0 && next == first + 0x200u, "import used stale size from before JAL delay slot");
    std::cout << "PASS: imported function receives retired delay-slot load\n";
}
catch (const std::exception &error)
{
    std::cerr << "FAIL: " << error.what() << std::endl;
    return 1;
}
