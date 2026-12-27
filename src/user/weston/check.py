"""Boot the normal console service, check a frame on screen and return to sh."""
import os
from pathlib import Path
import subprocess
import time

base = Path('src/build/weston')
log = base / 'serial.log'
shot = base / 'frame.ppm'
log.write_bytes(b'')
shot.unlink(missing_ok=True)
qemu = subprocess.Popen([
    os.environ['QEMU'], '-cpu', 'max', '-m', '1024', '-smp', '2',
    '-nic', 'none', '-display', 'none', '-no-reboot',
    '-drive', 'if=pflash,format=raw,readonly=on,file=' + os.environ['OVMF_CODE'],
    '-cdrom', str(base / 'check.iso'), '-serial', 'file:' + str(log),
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
        key = {' ': 'spc', '-': 'minus', '\n': 'ret'}.get(char, char)
        monitor('sendkey ' + key + ' 30')
        time.sleep(0.10)


def frame_visible():
    monitor('screendump ' + str(shot))
    time.sleep(0.25)
    if not shot.exists():
        return False
    ppm = shot.read_bytes().split(b'\n', 3)
    if len(ppm) != 4 or ppm[0] != b'P6':
        return False
    width, height = map(int, ppm[1].split())
    return (len(ppm[3]) == width * height * 3 and
            ppm[3][:3] == bytes.fromhex('0c1727') and
            ppm[3].count(bytes.fromhex('28c4ac')) > 9000)


try:
    wait_for(lambda: b'/% ' in log.read_bytes(), 'No console prompt')
    run_command('weston -- weston --client')
    wait_for(frame_visible, 'Client pixels missing from QEMU framebuffer')
    monitor('sendkey f12')
    wait_for(lambda: b'/% ' in log.read_bytes().split(b'F12 exits)')[-1],
             'F12 did not return to sh')
    run_command('weston --check')
    wait_for(lambda: b'WESTON_PASS' in log.read_bytes(), 'Second session failed')
    print('WESTON_PASS: xdg-shell, wl_shm, Pixman, framebuffer, F12 and restart')
finally:
    if qemu.poll() is None:
        qemu.terminate()
    qemu.wait(timeout=10)
