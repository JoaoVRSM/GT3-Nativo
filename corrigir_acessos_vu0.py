"""Atualiza funcoes ja recompiladas para enderecar a memoria local da VU0.

O gerador corrigido em vu_translation_helpers.cpp cobre futuras recompilacoes.
Este ajuste e idempotente e so altera as linhas geradas para VLQI/VSQI/VLQD/VSQD.
"""

from pathlib import Path
import re


ROOT = Path(__file__).resolve().parent
OUTPUT = ROOT / "jogo/1d3a9010cda8/core-refinado-output"
PREFIX = "uint32_t addr = ((uint32_t)(ctx->vi["
CALLS = {
    "READ128(addr)": "READ128(0x11004000u + addr)",
    "WRITE128(addr,": "WRITE128(0x11004000u + addr,",
}


def main():
    files_changed = calls_changed = stores_changed = checked_stores = 0
    wrong_stores = []
    for path in OUTPUT.glob("*.cpp"):
        source = path.read_text(encoding="utf-8")
        lines = source.splitlines(keepends=True)
        changed = False
        for index, line in enumerate(lines):
            if PREFIX not in line:
                continue
            for before, after in CALLS.items():
                if before in line:
                    calls_changed += line.count(before)
                    line = line.replace(before, after)
                    changed = True
            if index >= 1:
                instruction = re.search(r'\bvsq[di]\.[a-z]+\s+\$vf(\d+),\s*\(\$vi(\d+)',
                                        "".join(lines[max(0, index - 2):index]), re.IGNORECASE)
                if instruction:
                    vf, vi = map(int, instruction.groups())
                    wrong_vi = f'ctx->vi[{vf}]'
                    wrong_vf = f'ctx->vu0_vf[{vi}]'
                    if wrong_vi in line and wrong_vf in line:
                        line = line.replace(wrong_vi, f'ctx->vi[{vi}]')
                        line = line.replace(wrong_vf, f'ctx->vu0_vf[{vf}]')
                        stores_changed += 1
                        changed = True
            lines[index] = line
        if changed:
            path.write_text("".join(lines), encoding="utf-8", newline="")
            files_changed += 1
        for index, line in enumerate(lines):
            instruction = re.search(r'\bvsq[di]\.[a-z]+\s+\$vf(\d+),\s*\(\$vi(\d+)',
                                    line, re.IGNORECASE)
            if not instruction:
                continue
            checked_stores += 1
            vf, vi = map(int, instruction.groups())
            generated = "".join(lines[index + 1:index + 4])
            if f'ctx->vi[{vi}]' not in generated or f'ctx->vu0_vf[{vf}]' not in generated:
                wrong_stores.append(f'{path.name}:{index + 1}')
    if wrong_stores:
        raise RuntimeError(f"Stores ainda incorretos: {', '.join(wrong_stores)}")
    print(f"Arquivos atualizados: {files_changed}; enderecos corrigidos: {calls_changed}; stores corrigidos: {stores_changed}")
    print(f"Stores verificados: {checked_stores}")


if __name__ == "__main__":
    main()
