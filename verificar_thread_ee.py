"""Recompila e verifica o contrato de StartThread sem abrir janela ou compilar o jogo."""
from pathlib import Path
import os
import subprocess


def main():
    root = Path(__file__).resolve().parent
    cwd = root / 'build/ps2xRuntime'
    compiler = root / 'ferramentas/w64devkit/bin/g++.exe'
    executable = root / 'ferramentas/teste_thread_ee.exe'
    env = os.environ.copy()
    env['PATH'] = str(compiler.parent) + os.pathsep + env['PATH']
    env['TEMP'] = env['TMP'] = str(root / 'temporarios')
    flags = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
    command = [str(compiler), '-std=c++20', '-O1', '-msse4.1', '-DPS2X_HAS_FFMPEG=0',
               '@CMakeFiles/ps2_runtime.dir/includes_CXX.rsp', str(root / 'teste_thread_ee.cpp'),
               '@CMakeFiles/ps2EntryRunner.dir/linkLibs.rsp', '-Wl,--allow-multiple-definition',
               '-o', str(executable)]
    for label, args, timeout in [('compilar', command, 120), ('executar', [str(executable)], 15)]:
        log = root / ('logs/verificar-thread-ee-' + label + '.txt')
        try:
            result = subprocess.run(args, cwd=cwd, env=env, capture_output=True,
                                    timeout=timeout, creationflags=flags)
            log.write_bytes(result.stdout + result.stderr)
        except subprocess.TimeoutExpired as error:
            log.write_bytes((error.stdout or b'') + (error.stderr or b''))
            print(f'FAIL: {label} excedeu {timeout} segundos. Consulte {log}.')
            return 1
        print(f'{label}: exit={result.returncode}; log={log}')
        if result.returncode:
            return result.returncode
    print('PASS: contrato EE StartThread e despacho nativo de workers.')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
