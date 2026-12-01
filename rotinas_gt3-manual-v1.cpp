// Local adaptations for the exact PAL v1.00 CORE extracted by preparar_core.py.
#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include <cstring>
#include <stdexcept>

namespace {
void inicializarTabela243c08(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) {
    // Exact effect of original 0x243c08..0x243c38: 16 records of three zero words.
    // This leaf has no stack prologue and was omitted by heuristic discovery.
    std::memset(rdram + 0x2f5260, 0, 16 * 12);
    SET_GPR_U64(ctx, 2, 0x2f5320u);
    SET_GPR_U64(ctx, 3, UINT64_MAX);
    SET_GPR_U64(ctx, 4, UINT64_MAX);
    ctx->pc = GPR_U32(ctx, 31);
}

void aplicarRotinasGT3(PS2Runtime &runtime) {
    if (!runtime.registerFunction(0x243c08, inicializarTabela243c08)) {
        throw std::runtime_error("Nao foi possivel registrar a rotina original 0x243c08");
    }
}
}

PS2_REGISTER_GAME_OVERRIDE("GT3 PAL v1.00 - leaf function mapping",
                          "core-refinado.elf", 0x100008, 0x6b88976b,
                          aplicarRotinasGT3)
