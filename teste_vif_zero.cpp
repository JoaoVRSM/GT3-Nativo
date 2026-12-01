#include "runtime/ps2_memory.h"
#include <array>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>
int main() {
    auto memory=std::make_unique<PS2Memory>();
    if (!memory->initialize()) return 2;
    const std::array<uint32_t,4> row{123,124,125,128};
    std::vector<uint32_t> packet{0x01000400u,0x30000000u};
    packet.insert(packet.end(),row.begin(),row.end());
    packet.insert(packet.end(),{0x20000000u,0x55555555u,0x7c040080u,
        0x01000404u,0x07001234u});
    memory->processVIF1Data(reinterpret_cast<const uint8_t *>(packet.data()),packet.size()*4u);
    bool ok=memory->vif1_regs.cycle==0x404u && memory->vif1_regs.mark==0x1234u;
    for(unsigned n=0;n<4;++n) {
        std::array<uint32_t,4> actual{};
        std::memcpy(actual.data(),memory->getVU1Data()+(0x80+n)*16,16);
        ok &= actual==row;
    }
    if(!ok) {std::cerr<<"FAIL: CL=0 row fill consumed following VIF commands or failed to write all vectors\n";return 1;}
    // WL=0 encodes 256 writes. CL=1 consumes only the first vector.
    packet={0x01000001u,0x6c000100u,11u,22u,33u,44u,0x07005678u};
    memory->processVIF1Data(reinterpret_cast<const uint8_t *>(packet.data()),packet.size()*4u);
    std::array<uint32_t,4> first{},last{};
    std::memcpy(first.data(),memory->getVU1Data()+0x100*16,16);
    std::memcpy(last.data(),memory->getVU1Data()+0x1ff*16,16);
    ok=first==std::array<uint32_t,4>{11,22,33,44} && last==row && memory->vif1_regs.mark==0x5678u;
    if(!ok) {std::cerr<<"FAIL: WL=0 did not produce 256 writes with one input vector\n";return 1;}
    std::cout<<"PASS: CL=0 fill without payload, following-command alignment, WL=0 256-vector cycle\n";
    return 0;
}
