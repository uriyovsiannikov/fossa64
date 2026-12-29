"""Boot the normal console service, check a frame on screen and return to sh."""
import os
from pathlib import Path
import subprocess
import sys
import time

base = Path('src/build/weston')
drm = '--drm' in sys.argv
flip = '--flip' in sys.argv
if drm or flip:
    base /= 'flip-test' if flip else 'drm-test'
polling = '--bcs-polling' in sys.argv
bcs = polling or '--bcs-present' in sys.argv
iso = base / ('i915-guc.iso' if bcs else 'check.iso')
if bcs:
    base /= 'bcs-polling-test' if polling else 'bcs-test'
    base.mkdir(exist_ok=True)
log = base / 'serial.log'
shot = base / 'frame.ppm'
log.write_bytes(b'')
shot.unlink(missing_ok=True)
qemu = subprocess.Popen([
    os.environ['QEMU'], '-cpu', 'max', '-m', '1024', '-smp', '2',
    '-nic', 'none', '-display', 'none', '-no-reboot',
    '-drive', 'if=pflash,format=raw,readonly=on,file=' + os.environ['OVMF_CODE'],
    '-cdrom', str(iso), '-serial', 'file:' + str(log),
    '-monitor', 'stdio',
], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True)


def monitor(command):
    print(command, file=qemu.stdin, flush=True)


def wait_for(predicate, description):
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline and qemu.poll() is None:
        if predicate():
            return
        time.sleep(0.1)
    raise RuntimeError(description + '\n' + log.read_text(errors='replace')[-2000:])


def run_command(command):
    for char in command + '\n':
        key = {'.': 'dot', '/': 'slash', ' ': 'spc', '-': 'minus', '\n': 'ret'}.get(char, char)
        monitor('sendkey ' + key + ' 30')
        time.sleep(0.10)


def frame_visible(terminal=False):
    monitor('screendump ' + str(shot))
    time.sleep(0.25)
    if not shot.exists():
        return False
    ppm = shot.read_bytes().split(b'\n', 3)
    if len(ppm) != 4 or ppm[0] != b'P6':
        return False
    width, height = map(int, ppm[1].split())
    pixels = ppm[3]
    if len(pixels) != width * height * 3:
        return False
    return (pixels[:3] == bytes.fromhex('000b17') and
            pixels.count(bytes.fromhex('002244')) > 100000 and
            (pixels.count(bytes(3)) > 150000) == terminal)


try:
    if bcs:
        # Select the requested test entry on the GuC ISO with QEMU VGA.
        wait_for(lambda: b'BdsDxe: starting' in log.read_bytes(), 'No UEFI boot')
        time.sleep(3)
        if polling:
            monitor('sendkey down 40')
            time.sleep(0.3)
        monitor('sendkey ret 40')
    wait_for(lambda: b'/% ' in log.read_bytes(), 'No console prompt')
    if bcs:
        run_command('cat /tmp/btlog.log')
        wait_for(lambda: b'GuC module bytes=' in log.read_bytes(), 'No GuC module')
        wait_for(lambda: b'guarded BCS0 presentation selected' in log.read_bytes(),
                 'Wrong GuC ISO menu entry')
        wait_for(lambda: b'BCS0 unavailable, using CPU framebuffer' in log.read_bytes(),
                 'Missing CPU fallback diagnosis')
        if not polling:
            wait_for(lambda: b'vblank MSI unavailable, retaining polling' in log.read_bytes(),
                     'Missing MSI fallback diagnosis')
        run_command('pciconf -g')
        wait_for(lambda: b'i915: absent or disabled' in log.read_bytes(), 'Expected QEMU VGA')
    # Exercise Wayland, the terminal and its shell under the packaged policy.
    # Keep the second launch and the display-specific tests as plain controls.
    restricted = not (bcs or drm or flip)
    run_command('pccrun -f /etc/pcc/localipc.psc weston' if restricted else 'weston')
    wait_for(lambda: b'weston: desktop ready' in log.read_bytes(), 'Panel failed')
    wait_for(lambda: b'weston: shared framebuffer active' in log.read_bytes(),
             'No successful shared framebuffer presentation')
    wait_for(frame_visible, 'Desktop missing from framebuffer')
    monitor('mouse_move 20 15')
    time.sleep(0.5)
    monitor('mouse_button 1')
    time.sleep(0.2)
    monitor('mouse_button 0')
    wait_for(lambda: frame_visible(True), 'Launcher failed to open terminal')
    monitor('mouse_move 110 110')
    run_command('uname -a')
    run_command('cd usr')
    run_command('ls bin')
    time.sleep(0.5)
    if not frame_visible(True):
        raise RuntimeError('Lost terminal')
    (base / 'terminal.ppm').write_bytes(shot.read_bytes())
    run_command('exit')
    wait_for(frame_visible, 'Terminal failed to process exit through the PTY')
    monitor('sendkey f12')
    wait_for(lambda: b'/% ' in log.read_bytes().split(b'F12 exits)')[-1],
             'F12 did not return to sh')
    if restricted:
        print('WESTON_PCC_PASS: desktop, terminal and shell under localipc')
    run_command('weston --check')
    wait_for(lambda: b'WESTON_PASS' in log.read_bytes(), 'Second session failed')
    if bcs:
        if polling and b'vblank MSI unavailable' in log.read_bytes():
            raise RuntimeError('Polling entry attempted MSI')
        if log.read_bytes().count(b'weston: shared framebuffer active') != 2:
            raise RuntimeError('Expected shared framebuffer fallback in both sessions')
        print('BCS_FALLBACK_PASS: GuC ISO and CPU presentation without Intel hardware')
    if flip:
        serial = log.read_bytes()
        if b'weston: direct fill unavailable, restoring pixels' not in serial:
            raise RuntimeError('No fallback after unsupported direct fill')
        if serial.count(b'weston: DRM flip event sequence ') != 2 or b'missing DRM flip event' in serial:
            raise RuntimeError('Expected matched flip events in both sessions')
        if b'weston: DRM vblank event sequence ' not in serial:
            raise RuntimeError('No asynchronous vblank event after damage')
        print('VBLANK_PASS: timer-driven WAIT_VBLANK event')
        print('FLIP_PASS: PAGE_FLIP, poll, read and matching cookie in both sessions')
    if drm:
        serial = log.read_bytes()
        if b'weston: DRM direct fill active' not in serial or b'direct fill unavailable' in serial:
            raise RuntimeError('Expected desktop background via DRM direct fill')
        if serial.count(b'weston: DRM DIRTYFB active') != 2 or b'DRM DIRTYFB:' in serial:
            raise RuntimeError('Expected successful DRM damage in both sessions')
        print('DRM_PASS: ADDFB2 and DIRTYFB in both sessions')
    print('WESTON_PASS: panel, mouse, terminal, PTY, xdg-shell, wl_shm, Pixman, framebuffer, F12 and restart')
finally:
    if qemu.poll() is None:
        qemu.terminate()
    qemu.wait(timeout=10)
