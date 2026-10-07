"""Exercise the production root-shell handshake on an Android emulator.

python tools/test_client_skin_bridge.py --adb <adb.exe> --serial emulator-5556
Only the injector/game/report producer and SELinux relabel operation are mocked.
"""
import argparse
from pathlib import Path
import subprocess

p = argparse.ArgumentParser()
p.add_argument('--adb', required=True)
p.add_argument('--serial', default='emulator-5556')
args = p.parse_args()
assert args.serial.startswith('emulator-'), 'Use the disposable test emulator'
root = Path(__file__).resolve().parents[1]
out = root / 'build/client-skins/bridge-tests'
out.mkdir(parents=True, exist_ok=True)
remote = '/data/local/tmp/anodize-bridge-test'
adb = [args.adb, '-s', args.serial]

def run(*command):
    return subprocess.run([*adb, *command], capture_output=True, text=True, timeout=30)

assert run('shell', 'mkdir', '-p', remote).returncode == 0
script = (root / 'app/src/main/assets/client_skins.sh').read_text()
cases = {'ready': 0, 'missing': 7, 'stale': 7, 'wrong_pid': 7,
         'old': 5, 'injection_failed': 4, 'no_frames': 9, 'wrong_revision': 9,
         'no_game_dir': 6, 'no_obb': 6, 'no_game': 3}
for case, expected in cases.items():
    directory = f'{remote}/{case}'
    # Android's actual shell, stat, file publication, parsing and exit propagation.
    # sleep advances the fixture instead of waiting ten/fifteen wall-clock seconds.
    fixture = f'''CASE={case}
TEST_DIR={directory}
mkdir -p "$TEST_DIR"
SOURCE_CFG=$TEST_DIR/source.cfg
STOP=$TEST_DIR/stop
INJECTOR=injector
PAYLOAD=unused
RESOLVER=resolver
resolver() {{ [ "$CASE" != no_game_dir ] || return 6; echo "$TEST_DIR"; }}
rm -f "$STOP" "$TEST_DIR/anodize_vm.txt" "$TEST_DIR/anodize_vm.txt.tmp"
printf 'SKN1 123456 42\\n' > "$SOURCE_CFG"
touch "$TEST_DIR/anodize_vm.txt.tmp"
chmod 400 "$TEST_DIR/anodize_vm.txt.tmp"
pidof() {{ [ "$CASE" != no_game ] || return 1; echo $$; }}
ls() {{
    case "$*" in *main.*.obb*) [ "$CASE" != no_obb ] || return 1; echo fixture.obb ;; *) command ls "$@" ;; esac
}}
chcon() {{ return 0; }}
logcat() {{ return 0; }}
stage_bundles() {{ printf bundle > "$ASSETS/test.bundle"; }}
COUNT=0
produce() {{
    [ "$CASE" != missing ] || return 0
    read UP REST < /proc/uptime
    BEAT=$((${{UP%%.*}} * 1000))
    PID=$$
    V=clientskins3
    TICKS=$((COUNT+1))
    REV=42
    case "$CASE" in
        stale) BEAT=0 ;;
        wrong_pid) PID=1 ;;
        old) V=clientskins1 ;;
        no_frames) TICKS=0 ;;
        wrong_revision) REV=41 ;;
    esac
    printf 'anodize viewmodel visuals9 %s\\npid %s\\nbeat %s\\nskins: cfg=1 lease=on revision=%s api=ok hook=ok ticks=%s applied=1\\nstage: Unity frames running; applied to FPS renderers\\n' "$V" "$PID" "$BEAT" "$REV" "$TICKS" > "$OUT.tmp"
    mv "$OUT.tmp" "$OUT"
}}
injector() {{
    [ "$CASE" != injection_failed ] || return 2
    [ "$(stat -c %a "$OUT.tmp")" = 660 ] || return 2
    produce
}}
sleep() {{
    COUNT=$((COUNT+1))
    produce
    [ "$CASE" != ready ] || [ "$COUNT" -lt 3 ] || touch "$STOP"
    return 0
}}
'''
    production = script
    production = production.replace('LOG=/sdcard/anodize_skins_log.txt', f'LOG={directory}/log.txt')
    file = out / f'{case}.sh'
    file.write_text(fixture + production, encoding='utf-8', newline='\n')
    assert run('push', str(file), f'{remote}/{case}.sh').returncode == 0
    result = run('shell', 'sh', f'{remote}/{case}.sh')
    (out / f'{case}.log').write_text(result.stdout + result.stderr, encoding='utf-8')
    assert result.returncode == expected, (case, result.returncode, expected, result.stdout, result.stderr)
    assert 'renderer configuration active' not in result.stdout
    if case not in ('no_game_dir', 'no_game'):
        assert run('shell', 'cat', f'{directory}/anodize_skins.cfg').stdout.strip() == 'SKN1 0 0'
    else:
        assert run('shell', 'test', '!', '-e', f'{directory}/anodize_skins.cfg').returncode == 0
    assert run('shell', 'cat', f'{directory}/log.txt').stdout.strip()
    if case == 'ready':
        assert 'applied to FPS renderers' in result.stdout
    print(f'{case}: exit {expected}, configuration disabled, diagnostics saved')
print('Client skin bridge checks passed')
