#include "runtime/ps2_vu1.h"
#include "runtime/gs/gs_frontend.h"
#include <fstream>
#include <iostream>
#include <memory>
#include <vector>
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    std::ifstream input(argv[1], std::ios::binary);
    uint32_t header[4]{};
    input.read(reinterpret_cast<char *>(header),sizeof(header));
    if (header[3] != sizeof(VU1State)) return 3;
    auto vu = std::make_unique<VU1Interpreter>();
    input.read(reinterpret_cast<char *>(&vu->state()),sizeof(VU1State));
    std::vector<uint8_t> code(16384), data(16384), vram(4194304);
    input.read(reinterpret_cast<char *>(code.data()),code.size());
    input.read(reinterpret_cast<char *>(data.data()),data.size());
    if (!input) return 4;
    auto gs=std::make_unique<GS>();
    gs->init(vram.data(),vram.size());
    gs->setDebugHistoryPaused(false);
    vu->execute(code.data(),code.size(),data.data(),data.size(),*gs,nullptr,header[0],header[1],header[2],65536);
    unsigned draws=0;
    for(const auto &event: gs->getDebugHistory()) {
        if(event.kind!=GSDebugEventKind::Draw)continue;
        ++draws;
        std::cout<<"draw "<<event.xMin<<","<<event.yMin<<" .. "<<event.xMax<<","<<event.yMax<<"\n";
    }
    std::cout<<"draws="<<draws<<" cycles="<<vu->state().cycles<<" pc="<<std::hex<<vu->state().pc<<"\n";
    return draws ? 0 : 5;
}
