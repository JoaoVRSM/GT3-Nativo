"""Compila e executa contratos IOP e suites originais sem depender do make."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import os
import subprocess

root = Path(__file__).resolve().parent
source = root / 'PS2Recomp/ps2xIOP'
compiler = root / 'ferramentas/w64devkit/bin/g++.exe'
library = root / 'build/ps2xIOP/libps2_iop.a'
env = os.environ.copy()
env['PATH'] = str(compiler.parent) + os.pathsep + env['PATH']
env['TEMP'] = env['TMP'] = str(root / 'temporarios')
compile_timeout = float(env.get('GT3_VERIFY_COMPILE_TIMEOUT', '180'))
run_timeout = float(env.get('GT3_VERIFY_RUN_TIMEOUT', '60'))
tests = [(name, source / f'tests/{name}.cpp') for name in
         ('iop_emulator_tests', 'iop_import_tests', 'iop_compatibility_tests', 'iop_import_version_tests')]
tests += [(name, root / f'{name}.cpp') for name in
          ('teste_relogio_iop', 'teste_memoria_iop', 'teste_import_delay',
           'teste_rpc_continuacao', 'teste_bandeja_iop', 'teste_iso_iop')]
tests.append(('teste_dma_sif_iop', root / 'teste_dma_sif_iop.cpp'))
tests.append(('teste_load_desalinhado_iop', root / 'teste_load_desalinhado_iop.cpp'))
tests.append(('teste_jalr_iop', root / 'teste_jalr_iop.cpp'))
tests.append(('teste_spu_dma_iop', root / 'teste_spu_dma_iop.cpp'))

def check(test):
    name, path = test
    exe = root / 'ferramentas' / (name + '.exe')
    try:
        compile_result = subprocess.run([str(compiler), '-std=c++20', '-O1', '-Wall', '-Wextra',
                                        '-I' + str(source / 'include'), '-I' + str(source / 'src'),
                                        '-I' + str(source / 'tests'), str(path), str(library), '-o', str(exe)],
                                       env=env, capture_output=True, timeout=compile_timeout,
                                       creationflags=subprocess.CREATE_NO_WINDOW)
    except subprocess.TimeoutExpired as exc:
        output = (exc.stdout or b'') + (exc.stderr or b'')
        (root / f'logs/verificar-{name}.txt').write_bytes(output)
        print('FAIL: ' + name + ' (compile timeout)', flush=True)
        return dict(name=name, compile_code='timeout', passed=False)
    result = dict(name=name, compile_code=compile_result.returncode)
    output = compile_result.stdout + compile_result.stderr
    if compile_result.returncode == 0:
        try:
            run_result = subprocess.run([str(exe)], env=env, capture_output=True, timeout=run_timeout,
                                        creationflags=subprocess.CREATE_NO_WINDOW)
            result['exit_code'] = run_result.returncode
            output += run_result.stdout + run_result.stderr
        except subprocess.TimeoutExpired:
            result['exit_code'] = 'timeout'
    (root / f'logs/verificar-{name}.txt').write_bytes(output)
    result['passed'] = result.get('exit_code') == 0
    print(('PASS: ' if result['passed'] else 'FAIL: ') + name, flush=True)
    return result

if __name__ == '__main__':
    with ThreadPoolExecutor(max_workers=4) as pool:
        results = list(pool.map(check, tests))
    (root / 'logs/verificacao-runtime.json').write_text(json.dumps(results, indent=2), encoding='utf-8')
    raise SystemExit(0 if all(result['passed'] for result in results) else 1)
