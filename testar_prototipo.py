"""Executa um teste local com limite de tempo; nao valida jogabilidade."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import re
import subprocess
import time
import shutil

root = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--seconds', type=int, default=12, choices=range(1, 601), metavar='1..600')
parser.add_argument('--label', default='', help='Sufixo para preservar os arquivos deste teste.')
parser.add_argument('--hold-x', action='store_true', help='Mantem X pressionado entre 5 e 9 segundos para testar a selecao de idioma.')
parser.add_argument('--pulse-x-once', action='store_true', help='Pressiona X uma unica vez entre 5,0 e 5,75 segundos.')
parser.add_argument('--confirm-at', type=float, help='Pressiona X por 1,5 s no segundo indicado (para testar menus que carregam tarde).')
parser.add_argument('--start-at', type=float, help='Pressiona Start por 1,5 s no segundo indicado (por exemplo, para pular o filme de abertura).')
parser.add_argument('--confirm-repeat', type=float, default=0.0, help='Repete X a cada N segundos após --confirm-at (mínimo 2 s).')
parser.add_argument('--confirm-when-scene', type=lambda v: int(v, 0), help='Pressiona X uma vez por 1,5 s quando a cena ativa atingir este endereço (ex.: 0x1fffd5c).')
parser.add_argument('--stop-when-scene', type=lambda v: int(v, 0), help='Encerra e captura alguns segundos depois que esta cena ficar ativa.')
parser.add_argument('--stop-scene-delay', type=float, default=3.0, help='Segundos entre atingir --stop-when-scene e capturar (padrão: 3).')
parser.add_argument('--no-auto-sequence', action='store_true', help='Desativa os pulsos padrao de X/Start; use com --confirm-at, --start-at ou controle real.')
parser.add_argument('--pad', action='store_true', help='Ativa simulacao continua de controle (Cross/Circle/Start).')
parser.add_argument('--fast', action='store_true', help='Reduz a apresentacao da janela oculta para acelerar diagnosticos; nao altera o iniciador normal.')
args = parser.parse_args()
if sum((args.hold_x, args.pulse_x_once, args.pad)) > 1 or ((args.hold_x or args.pulse_x_once or args.pad) and args.confirm_at is not None):
    parser.error('--hold-x, --pulse-x-once, --confirm-at e --pad nao podem ser combinados.')
if args.confirm_at is not None and not 0.0 < args.confirm_at < args.seconds:
    parser.error('--confirm-at precisa estar entre zero e --seconds.')
if args.start_at is not None and not 0.0 < args.start_at < args.seconds:
    parser.error('--start-at precisa estar entre zero e --seconds.')
if args.confirm_repeat and (args.confirm_at is None or args.confirm_repeat < 2.0):
    parser.error('--confirm-repeat exige --confirm-at e intervalo de pelo menos 2 segundos.')
if args.confirm_when_scene is not None and args.confirm_when_scene <= 0:
    parser.error('--confirm-when-scene precisa ser um endereço diferente de zero.')
if args.stop_when_scene is not None and args.stop_when_scene <= 0:
    parser.error('--stop-when-scene precisa ser um endereço diferente de zero.')
if args.stop_scene_delay < 0:
    parser.error('--stop-scene-delay nao pode ser negativo.')
if args.confirm_when_scene is not None and (args.hold_x or args.pulse_x_once or args.pad):
    parser.error('--confirm-when-scene pode ser combinado com --confirm-at, mas nao com os outros modos de controle.')
if args.no_auto_sequence and not (args.hold_x or args.pulse_x_once or args.confirm_at is not None or args.confirm_when_scene is not None or args.start_at is not None or args.pad):
    parser.error('--no-auto-sequence exige um modo de controle (--confirm-at, --pad etc.).')
if args.label and not re.fullmatch(r'[a-zA-Z0-9_-]{1,60}', args.label):
    parser.error('--label aceita apenas letras, numeros, hifen e sublinhado (ate 60 caracteres).')
suffix = '-' + args.label if args.label else ''
log_path = root / f'logs/execucao-gt3{suffix}.txt'
report_path = root / f'logs/resultado-teste{suffix}.json'
screenshot_path = root / f'logs/teste-frame{suffix}.png'
exe_override = os.environ.get('GT3_TEST_EXE')
exe = Path(exe_override) if exe_override else root / 'build/ps2xRuntime/ps2EntryRunner.exe'
elf = root / 'jogo/1d3a9010cda8/core-refinado.elf'
iso = root / 'jogo/disco/Gran Turismo 3 PAL v1.00.iso'
env = os.environ.copy()
# Desvios especificos do jogo; GT3_NO_GAME_FALLBACKS=1 executa sem nenhum deles.
_game_fallbacks = ('GT3_SKIP_OPENING_MOVIE', 'GT3_ARCADE_ENGINE_FALLBACK', 'GT3_CURVE_EMPTY_FALLBACK',
                   'GT3_GS_RACE_FRAME_FALLBACK', 'GT3_GS_RACE_HUD_OVERLAY', 'GT3_EE_COMPAT_TIME_SLICING')
if env.get('GT3_NO_GAME_FALLBACKS') == '1':
    for _name in _game_fallbacks:
        env.pop(_name, None)
else:
    for _name in _game_fallbacks:
        env.setdefault(_name, '1')
env.setdefault('GT3_TEST_DUMP_FBP', '160,0,241')
env['PATH'] = str(root / 'ferramentas/w64devkit/bin') + os.pathsep + env['PATH']
env['GT3_TEST_SECONDS'] = str(args.seconds)
env['GT3_TEST_HIDDEN'] = '1'
env['GT3_TEST_SCREENSHOT'] = 'teste-frame.png'
if args.fast:
    env['GT3_TEST_FAST'] = '1'
else:
    env.pop('GT3_TEST_FAST', None)
if args.stop_when_scene is not None:
    env['GT3_TEST_STOP_SCENE'] = hex(args.stop_when_scene)
    env['GT3_TEST_STOP_SCENE_DELAY'] = str(args.stop_scene_delay)
else:
    env.pop('GT3_TEST_STOP_SCENE', None)
    env.pop('GT3_TEST_STOP_SCENE_DELAY', None)
if args.hold_x:
    env['GT3_TEST_PAD'] = '1'
    env['GT3_TEST_PAD_HOLD'] = '0xbfff'
elif args.pulse_x_once:
    env['GT3_TEST_PAD'] = '1'
    env.pop('GT3_TEST_PAD_HOLD', None)
    env['GT3_TEST_PAD_PULSE_ONCE'] = '1'
elif args.confirm_at is not None or args.confirm_when_scene is not None or args.start_at is not None:
    env['GT3_TEST_PAD'] = '1'
    env.pop('GT3_TEST_PAD_HOLD', None)
    if args.confirm_at is not None:
        env['GT3_TEST_PAD_CONFIRM_AT'] = str(args.confirm_at)
    else:
        env.pop('GT3_TEST_PAD_CONFIRM_AT', None)
    if args.confirm_repeat:
        env['GT3_TEST_PAD_CONFIRM_REPEAT'] = str(args.confirm_repeat)
    else:
        env.pop('GT3_TEST_PAD_CONFIRM_REPEAT', None)
    if args.confirm_when_scene is not None:
        env['GT3_TEST_PAD_CONFIRM_SCENE'] = hex(args.confirm_when_scene)
    else:
        env.pop('GT3_TEST_PAD_CONFIRM_SCENE', None)
    if args.start_at is not None:
        env['GT3_TEST_PAD_START_AT'] = str(args.start_at)
    else:
        env.pop('GT3_TEST_PAD_START_AT', None)
elif args.pad:
    env['GT3_TEST_PAD'] = '1'
if args.no_auto_sequence:
    env['GT3_TEST_PAD_NO_BOOT_SEQUENCE'] = '1'
else:
    env.pop('GT3_TEST_PAD_NO_BOOT_SEQUENCE', None)
start = time.monotonic()
with log_path.open('wb') as log:
    process = subprocess.Popen([str(exe), str(elf), str(iso)], cwd=elf.parent,
                               env=env, stdout=log, stderr=subprocess.STDOUT,
                               creationflags=subprocess.CREATE_NO_WINDOW)
    timed_out = False
    try:
        # Allow for slow runner startup before its in-runtime diagnostic timer begins,
        # plus a short frame-present window after the stop/screenshot request.
        code = process.wait(timeout=args.seconds + 30)
    except subprocess.TimeoutExpired:
        timed_out = True
        process.kill()
        code = process.wait()
capture = elf.parent / 'teste-frame.png'
capture_valid = capture.exists() and capture.stat().st_mtime >= time.time() - (time.monotonic() - start) - 1
if capture_valid:
    shutil.copyfile(capture, screenshot_path)
for fbp_capture in elf.parent.glob('teste-frame-*.png'):
    if fbp_capture.stat().st_mtime >= time.time() - (time.monotonic() - start) - 1:
        fbp_tag = fbp_capture.stem.replace('teste-frame', '')
        fbp_dest = root / f'logs/teste-frame{fbp_tag}{suffix}.png'
        shutil.copyfile(fbp_capture, fbp_dest)
log_text = log_path.read_text(encoding='utf-8', errors='replace')
samples = re.findall(r'\[GT3-test\] pc=(0x[0-9a-f]+).*? ra=(0x[0-9a-f]+) gs_writes=(\d+)', log_text)
iop_samples = re.findall(r'\[GT3-IOP\] cycles=(\d+) instructions=(\d+) modules=(\d+) threads=(\d+) rpc_servers=(\d+)', log_text)
scene_states = [dict(active=active, pending=pending)
                for active, pending in re.findall(
                    r'\[GT3-SCENE-STATE\].*?active_scene=(0x[0-9a-f]+).*?pending_scene=(0x[0-9a-f]+)',
                    log_text)]
scene_writes = [dict(pc=pc, address=address, old=old, value=value)
                for pc, address, old, value in re.findall(
                    r'\[GT3-SCENE-WRITE\] pc=(0x[0-9a-f]+) addr=(0x[0-9a-f]+).*?old=(0x[0-9a-f]+).*?lo=(0x[0-9a-f]+)',
                    log_text)]
report = dict(return_code=code, force_stopped=timed_out,
              elapsed_seconds=round(time.monotonic()-start, 2),
              requested_seconds=args.seconds,
              log=str(log_path.relative_to(root)),
              screenshot=str(screenshot_path.relative_to(root)) if capture_valid else None,
              exe_sha256=hashlib.sha256(exe.read_bytes()).hexdigest(),
              last_sample=dict(zip(('pc', 'ra', 'gs_writes'), (*samples[-1][:2], int(samples[-1][2])))) if samples else None,
              iop=dict(zip(('cycles', 'instructions', 'modules', 'threads', 'rpc_servers'), map(int, iop_samples[-1]))) if iop_samples else None,
              incomplete_calls=log_text.count('[IOP-call-incomplete]'),
              allocation_failures_reported=log_text.count('[GT3-IOP-heap]'),
              execution_errors=re.findall(r'Error during program execution: ([^\r\n]+)', log_text),
              missing_imports=sorted(set(re.findall(r'\[IOP\] unhandled import ([^\r\n]+)', log_text))),
              missing_guest_targets=re.findall(r'\[guest-branch:missing-target\][^\r\n]*?target=(0x[0-9a-f]+)', log_text),
              null_guest_calls=[dict(source=source, fallthrough=fallthrough, thread=thread)
                                for source, fallthrough, thread in re.findall(
                                    r'\[guest-branch:null-call\] source=(0x[0-9a-f]+) fallthrough=(0x[0-9a-f]+).*?thread=(-?\d+)',
                                    log_text)],
              x_simulado=bool(re.search(r'\[GT3-pad-test\][^\r\n]*buttons=0xbfff', log_text)),
              x_lido=bool(re.search(r'\[GT3-pad-read\][^\r\n]*buttons=0xbfff|\[GT3-auto-(?:menu|arcade)-input\][^\r\n]*observed=0xbfff', log_text)),
              cenas_observadas=[dict(scene=scene, seconds=float(seconds))
                                for scene, seconds in re.findall(
                                    r'\[GT3-auto-menu\] scene=(0x[0-9a-f]+) seconds=([0-9.]+)', log_text)],
              motor_arcade_fallback_observado='[GT3-ARCADE-ENGINE] diagnostic fallback engine_id=' in log_text,
              canvas_fundo_filtrado='[GT3-SCENE-REG] suppressed empty title background canvas' in log_text,
              scene_writes=scene_writes,
              scene_confirm_triggered='[GT3-pad-scene-confirm]' in log_text,
              scene_stop_reached='[GT3-test-stop-scene] reached=' in log_text,
              scene_stop_captured='[GT3-test-stop-scene] capture' in log_text,
              scene_samples=len(scene_states),
              final_scene=scene_states[-1] if scene_states else None,
              note='Codigo de saida zero e janela aberta nao comprovam jogo funcionando.')
report_path.write_text(json.dumps(report, indent=2), encoding='utf-8')
print(json.dumps(report, indent=2))
