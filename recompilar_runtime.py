"""Recompila bibliotecas locais e religa o runner usando as receitas CMake existentes.

Alternativa incremental para quando o make fica bloqueado no ambiente restrito.
Nao configura dependencias nem regenera as funcoes do jogo.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os
import re
import shlex
import subprocess

root = Path(__file__).resolve().parent
build = root / 'build'
compiler = root / 'ferramentas/w64devkit/bin/g++.exe'
env = os.environ.copy()
env['PATH'] = str(compiler.parent) + os.pathsep + env['PATH']
temp_dir = root / 'temporarios/tmp'
temp_dir.mkdir(parents=True, exist_ok=True)
env['TEMP'] = env['TMP'] = str(temp_dir)
opt_level = env.get('GT3_BUILD_OPT_LEVEL', '3')
iop_cxx_flags = ['-msse4.1', f'-O{opt_level}', '-DNDEBUG', '-std=gnu++20']
runtime_cxx_flags = [
    '-msse4.1', f'-O{opt_level}', '-DNDEBUG', '-std=gnu++20',
    '-mavx2', '-mfma', '-fno-math-errno', '-fomit-frame-pointer'
]

def run(argv, cwd):
    result = subprocess.run(list(map(str, argv)), cwd=cwd, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    if result.returncode:
        print(result.stdout.decode(errors='replace'), flush=True)
        raise RuntimeError(f'Falha ({result.returncode}): {argv[0]}')

def words(line):
    return [part.strip('"') for part in shlex.split(line, posix=False)]

def compile_source(task):
    component, source, defines = task
    work = build / component
    target = 'ps2_iop' if component == 'ps2xIOP' else 'ps2_runtime'
    flags = iop_cxx_flags if component == 'ps2xIOP' else runtime_cxx_flags
    obj = work / f'CMakeFiles/{target}.dir/{source}.obj'
    print('Compilando ' + source, flush=True)
    run([compiler, *defines, f'@CMakeFiles/{target}.dir/includes_CXX.rsp',
         *flags, '-o', obj, '-c', root / 'PS2Recomp' / component / source], work)

def repack(component, target):
    work = build / component
    lines = (work / f'CMakeFiles/{target}.dir/link.txt').read_text().splitlines()
    argv = words(lines[0])
    output = work / argv[2]
    temp = output.with_suffix('.pending.a')
    # Rebuild a new archive: appending to the old one can keep stale members.
    if temp.exists():
        temp.unlink()
    argv[2] = str(temp)
    run(argv, work)
    run([compiler.parent / 'ranlib.exe', temp], work)
    os.replace(temp, output)
    print('Biblioteca pronta: ' + output.name, flush=True)

def ensure_runner_pch(runner, runtime_defines, runtime_headers_time):
    pch_dir = runner / 'CMakeFiles/ps2EntryRunner.dir'
    pch = pch_dir / 'cmake_pch.hxx'
    pch_cxx = pch_dir / 'cmake_pch.hxx.cxx'
    pch_gch = pch_dir / 'cmake_pch.hxx.gch'
    pch_marker = pch_dir / 'gt3_pch_flags.txt'
    flags_sig = ' '.join([*runtime_defines, *runtime_cxx_flags])
    stale = (not pch_gch.exists() or
             not pch_marker.exists() or pch_marker.read_text().strip() != flags_sig or
             max(pch.stat().st_mtime_ns, pch_cxx.stat().st_mtime_ns, runtime_headers_time) > pch_gch.stat().st_mtime_ns)
    if stale:
        print('Recompilando PCH cmake_pch.hxx.gch...', flush=True)
        run([compiler, *runtime_defines, '@CMakeFiles/ps2EntryRunner.dir/includes_CXX.rsp',
             *runtime_cxx_flags, '-Winvalid-pch', '-x', 'c++-header',
             '-include', pch, '-o', pch_gch, '-c', pch_cxx], runner)
        pch_marker.write_text(flags_sig + '\n')
    return pch, pch_gch.stat().st_mtime_ns


def compile_changed_game_unities(runner, runtime_defines, runtime_headers_time, pch, pch_time):
    skip_game_unities = os.environ.get('GT3_SKIP_GAME_UNITIES') == '1'
    if skip_game_unities:
        print('Ignorando unities puras do jogo conforme GT3_SKIP_GAME_UNITIES=1 (mantendo unities do runtime)', flush=True)
    unity_dir = runner / 'CMakeFiles/ps2EntryRunner.dir/Unity'
    opt_marker = runner / 'CMakeFiles/ps2EntryRunner.dir/gt3_opt_level.txt'
    force_optimization_rebuild = (not opt_marker.exists() or
                                  opt_marker.read_text().strip() != opt_level)
    deps_time = max(runtime_headers_time, pch_time)
    inl_mtime_cache = {}
    def dir_inl_mtime(directory):
        cached = inl_mtime_cache.get(directory)
        if cached is None:
            cached = max((inl.stat().st_mtime_ns for inl in directory.glob('*.inl')), default=0)
            inl_mtime_cache[directory] = cached
        return cached
    tasks = []
    for source in unity_dir.glob('unity_*_cxx.cxx'):
        text = source.read_text()
        is_runtime_unity = 'PS2Recomp/ps2xRuntime/src/' in text.replace('\\', '/')
        if skip_game_unities and not is_runtime_unity:
            continue
        obj = source.with_suffix(source.suffix + '.obj')
        included = [Path(name) for name in re.findall(r'^#include "([^"]+\.(?:cpp|cxx|cc))"',
                                                       text, re.MULTILINE)]
        local_inl_time = max((dir_inl_mtime(parent) for parent in {p.parent for p in included}), default=0)
        if ((force_optimization_rebuild and not skip_game_unities) or not obj.exists() or
                max(deps_time, local_inl_time) > obj.stat().st_mtime_ns or
                any(path.stat().st_mtime_ns > obj.stat().st_mtime_ns for path in included)):
            tasks.append((source, obj))

    def compile_unity(task):
        source, obj = task
        print('Compilando ' + source.name, flush=True)
        run([compiler, *runtime_defines, '@CMakeFiles/ps2EntryRunner.dir/includes_CXX.rsp',
             *runtime_cxx_flags, '-Winvalid-pch', '-include', pch, '-c', source, '-o', obj], runner)

    if tasks:
        cpu_workers = min(int(os.environ.get('GT3_COMPILE_WORKERS', '2')), os.cpu_count() or 4)
        with ThreadPoolExecutor(max_workers=cpu_workers) as pool:
            list(pool.map(compile_unity, tasks))
    if not skip_game_unities and (tasks or force_optimization_rebuild):
        opt_marker.write_text(opt_level + '\n')
    return len(tasks)

if __name__ == '__main__':
    cpu_workers = min(int(os.environ.get('GT3_COMPILE_WORKERS', '4')), os.cpu_count() or 4)
    iop_source = root / 'PS2Recomp/ps2xIOP'
    iop_headers_time = max((p.stat().st_mtime_ns for p in iop_source.rglob('*.h')), default=0)
    tasks = []
    for path in (iop_source / 'src').rglob('*.cpp'):
        relative = path.relative_to(iop_source)
        obj = build / 'ps2xIOP/CMakeFiles/ps2_iop.dir' / (str(relative) + '.obj')
        if not obj.exists() or max(path.stat().st_mtime_ns, iop_headers_time) > obj.stat().st_mtime_ns:
            tasks.append(('ps2xIOP', str(relative), []))
    runtime_defines = ['-DGRAPHICS_API_OPENGL_33', '-DPLATFORM_DESKTOP',
                       '-DPS2X_ENABLE_IOP_RPC_TRACE=1', '-DPS2X_HAS_FFMPEG=1',
                       '-DPS2_RUNTIME_LOGS=1']
    runtime_source = root / 'PS2Recomp/ps2xRuntime'
    runtime_headers_time = max((p.stat().st_mtime_ns for p in runtime_source.rglob('*.h')), default=0)
    runtime_work = build / 'ps2xRuntime'
    runtime_flags_marker = runtime_work / 'CMakeFiles/ps2_runtime.dir/gt3_runtime_flags.txt'
    runtime_flags_sig = ' '.join(runtime_cxx_flags)
    force_runtime_flags = (not runtime_flags_marker.exists() or
                           runtime_flags_marker.read_text().strip() != runtime_flags_sig)
    runtime_link = (runtime_work / 'CMakeFiles/ps2_runtime.dir/link.txt').read_text().splitlines()[0]
    for object_name in words(runtime_link)[3:]:
        obj = runtime_work / object_name
        source_name = object_name.replace('\\', '/').removeprefix('CMakeFiles/ps2_runtime.dir/').removesuffix('.obj')
        relative = Path(source_name)
        path = runtime_source / relative
        local_inl_time = max((p.stat().st_mtime_ns for p in path.parent.glob('*.inl')), default=0)
        if force_runtime_flags or not obj.exists() or max(path.stat().st_mtime_ns, runtime_headers_time, local_inl_time) > obj.stat().st_mtime_ns:
            tasks.append(('ps2xRuntime', str(relative), runtime_defines))
    with ThreadPoolExecutor(max_workers=cpu_workers) as pool:
        list(pool.map(compile_source, tasks))
    if any(task[0] == 'ps2xRuntime' for task in tasks) or force_runtime_flags:
        runtime_flags_marker.write_text(runtime_flags_sig + '\n')
    for component, target in [('ps2xIOP', 'ps2_iop'), ('ps2xRuntime', 'ps2_runtime')]:
        if any(task[0] == component for task in tasks):
            repack(component, target)
    runner = build / 'ps2xRuntime'
    runner_defines = [define for define in runtime_defines if not define.startswith('-DPS2X_HAS_FFMPEG=')]
    pch, pch_time = ensure_runner_pch(runner, runner_defines, runtime_headers_time)
    changed_unities = compile_changed_game_unities(runner, runner_defines, runtime_headers_time, pch, pch_time)
    supplement = root / 'rotinas_gt3.cpp'
    supplement_object = runner / 'CMakeFiles/ps2EntryRunner.dir/E_/GT3-Nativo/rotinas_gt3.cpp.obj'
    if (supplement.stat().st_mtime_ns > supplement_object.stat().st_mtime_ns or
            max(runtime_headers_time, pch_time) > supplement_object.stat().st_mtime_ns):
        print('Compilando suplemento de funcoes originais...', flush=True)
        run([compiler, *runner_defines, '@CMakeFiles/ps2EntryRunner.dir/includes_CXX.rsp',
             *runtime_cxx_flags, '-Winvalid-pch', '-include', pch,
             '-c', supplement, '-o', supplement_object], runner)
        changed_unities += 1
    if changed_unities:
        pending = runner / 'CMakeFiles/ps2EntryRunner.dir/objects.pending.a'
        if pending.exists():
            pending.unlink()
        run([compiler.parent / 'ar.exe', 'qc', pending, '@CMakeFiles/ps2EntryRunner.dir/objects1.rsp'], runner)
        os.replace(pending, runner / 'CMakeFiles/ps2EntryRunner.dir/objects.a')
    link_line = (runner / 'CMakeFiles/ps2EntryRunner.dir/link.txt').read_text().splitlines()[-1]
    link_argv = words(link_line)
    if '-Wl,--stack,16777216' not in link_argv:
        link_argv.insert(1, '-Wl,--stack,16777216')
    print('Religando executavel Windows...', flush=True)
    run(link_argv, runner)
    print('Compilacao incremental concluida.', flush=True)
