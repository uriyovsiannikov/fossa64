#!/usr/bin/env python3
"""Boot the actual Live ISO and exercise programs from its normal user shell."""
from pathlib import Path
import json
import os
import socket
import subprocess
import tempfile
import time

accel = os.environ.get("QEMU_ACCEL", "kvm" if os.access("/dev/kvm", os.R_OK | os.W_OK) else "tcg")
cpu = "host" if accel == "kvm" else "max"
out = Path('src/build/musl-system-check').resolve()
out.mkdir(parents=True, exist_ok=True)
log = out / 'serial.log'
log.unlink(missing_ok=True)
firmware = os.environ.get('OVMF_CODE')
if not firmware or not os.path.isfile(firmware) or not os.access(firmware, os.R_OK):
    raise SystemExit('OVMF_CODE must name a readable UEFI firmware image')
with tempfile.TemporaryDirectory(prefix='musl-qmp-') as temporary:
    qmp_path = str(Path(temporary) / 'qmp.sock')
    q = subprocess.Popen([
        'qemu-system-x86_64', '-accel', accel, '-machine', 'q35',
        '-cpu', cpu, '-m', '1024', '-smp', '2',
        '-drive', 'if=pflash,format=raw,readonly=on,file=' + firmware,
        '-cdrom', 'src/build/fossa64-live.iso',
        '-netdev', 'user,id=net0,net=10.15.3.0/24,host=10.15.3.2,dhcpstart=10.15.3.15',
        '-device', 'e1000,netdev=net0', '-display', 'none',
        '-serial', 'file:' + str(log), '-qmp', 'unix:' + qmp_path + ',server=on,wait=off',
        '-no-reboot'], stderr=subprocess.PIPE)
    def wait_for(expected, offset=0, timeout=40):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            text = log.read_text(errors='replace') if log.exists() else ''
            found = text.find(expected, offset)
            if found >= 0:
                return found + len(expected)
            if q.poll() is not None or '/sbin/init exited' in text:
                raise AssertionError(text)
            time.sleep(.1)
        raise AssertionError('Missing ' + expected + '\n' + text[-5000:])
    try:
        wait_for('/% ')
        with socket.socket(socket.AF_UNIX) as control:
            control.settimeout(5)
            control.connect(qmp_path)
            stream = control.makefile('rwb', buffering=0)
            stream.readline()
            def command(name, args=None):
                stream.write((json.dumps({'execute': name, 'arguments': args or {}}) + '\n').encode())
                while True:
                    response = json.loads(stream.readline())
                    if 'return' in response:
                        return response['return']
                    if 'error' in response:
                        raise RuntimeError(response)
            command('qmp_capabilities')
            pcc_allow = ('pccrun -a execve,openat,read,lseek,close,map_library,mmap,mprotect,'
                         'set_fs_base,set_tid_address,write,writev,sysctl ')
            for line, expected in [
                ('svctl list', 'console: running pid='),
                ('host localhost', 'localhost has address 127.0.0.1'),
                ('host 127.0.0.1', '127.0.0.1 has address 127.0.0.1'),
                ('host help', 'usage: host'),
                ('ifconfig bad', 'usage: ifconfig'),
                ('uname', 'Fossa64\n'),
                ('basename /etc/hosts', 'hosts\n'),
                ('basename /tmp/file.txt .txt', 'file\n'),
                ('dirname /etc/hosts', '/etc\n'),
                ('dirname /', '/\n'),
                ('./bin/uname', 'Fossa64\n'),
                ('no-such-command', 'sh: command not found: no-such-command'),
                ('sleep 0', None),
                ('sleep 1', None),
                ('sleep bad', 'usage: sleep whole-seconds'),
                ('ps', 'STATE   COMMAND\n'),
                ('cpuconf', None),
                ('usbconf -l', None),
                ('pciconf -l', None),
                ('blkconf', None),
                ('netconf -l', 'Ethernet'),
                ('netconf -p', 'pcc rx=off instructions=0 max_steps=0 accepted=0 dropped=0'),
                ('pccrun -s', 'pcc syscalls=off denied_calls=0 blocked=none'),
                ('pccrun -S', 'pcc exec=off rejected_images=0 blocked=none'),
                ('pcc-check --elf /bin/cat', '/bin/cat: missing executable policy'),
                ('pcc-check --launch /etc/pcc/netcalls.psc /bin/cat',
                 'PSC verified files=2 guards=0 blocked='),
                ('pcc-check --requires /etc/pcc/readopen.psc --launch /etc/pcc/netcalls.psc /bin/pcccat',
                 'PSC verified files=2 guards=1 blocked='),
                ('pcc-check --requires /etc/pcc/readopen.psc --launch /etc/pcc/readopen.psc /bin/cat',
                 'missing executable policy'),
                ('pcc-check --requires /etc/pcc/readopen.psc --elf /bin/pcccat', 'require OPENAT[106] arg2 & 0x643 = 0x0'),
                ('pcc-check --requires /etc/pcc/readopen.psc --syscalls /etc/pcc/netcalls.psc',
                 'contract mismatch: candidate permits OPENAT[106](0x0, 0x0, 0x643, 0x0, 0x0, 0x0)'),
                ('pccrun -e /etc/pcc/readopen.psc -S', 'require OPENAT[106] arg2 & 0x643 = 0x0'),
                ('pccrun -e /etc/pcc/readopen.psc -c /bin/pcccat', '/bin/pcccat: executable proof accepted'),
                ('pccrun -e /etc/pcc/readopen.psc -c /bin/cat', '/bin/cat: Operation not permitted'),
                ('pccrun -d execve -c /bin/cat', '/bin/cat: Operation not permitted'),
                ('pccrun -f /etc/pcc/netcalls.psc -c /bin/cat', '/bin/cat: launch policy accepted'),
                ('pccrun -e /etc/pcc/readopen.psc -d pcc_check_launch -c /bin/pcccat',
                 '/bin/pcccat: launch policy accepted'),
                ('pccrun -e /etc/pcc/readopen.psc -f /etc/pcc/readopen.psc -c /bin/cat',
                 '/bin/cat: Operation not permitted'),
                ('pccrun -e /etc/pcc/readopen.psc -f /etc/pcc/netcalls.psc /bin/pcccat /etc/hosts',
                 '127.0.0.1 localhost'),
                # The inherited openat restriction takes effect before the loader opens libc.
                ('pccrun -e /etc/pcc/readopen.psc -d openat /bin/pcccat /etc/hosts',
                 'ld-fossa64: libc.so.1'),
                ('pccrun -e /etc/pcc/readopen.psc /bin/cat /etc/hosts', '/bin/cat: Operation not permitted'),
                ('pccrun -e /etc/pcc/readopen.psc /bin/pcccat /etc/hosts', '127.0.0.1 localhost'),
                ('pccrun -e /etc/pcc/netcalls.psc /bin/pcccat /etc/hosts', '127.0.0.1 localhost'),
                ('pccrun -e /etc/pcc/reader.psc /bin/pcccat /etc/hosts', '127.0.0.1 localhost'),
                ('pccrun -d unlink,mkdir pccrun -s', 'pcc syscalls=restricted denied_calls=0 blocked=MKDIR,UNLINK'),
                ('pccrun -d sysctl pccrun -s', 'pccrun: kern.pcc: Operation not permitted'),
                ('pccrun -a write /bin/true', 'pccrun: allow list must include execve'),
                (pcc_allow + '/bin/uname', 'Fossa64\n'),
                (pcc_allow + '/bin/mkdir /tmp/pcc-test', 'mkdir: cannot create: /tmp/pcc-test: Operation not permitted'),
                ('pccrun -d mkdir mkdir /tmp/pcc-test', 'mkdir: cannot create: /tmp/pcc-test: Operation not permitted'),
                ('pccrun -d unlink,mkdir mkdir /tmp/pcc-test', 'mkdir: cannot create: /tmp/pcc-test: Operation not permitted'),
                ('pccrun -d mkdir pccrun -d unlink mkdir /tmp/pcc-test', 'mkdir: cannot create: /tmp/pcc-test: Operation not permitted'),
                ('pccrun -d mkdir /usr/bin/doas /bin/pkg', '/usr/bin/doas: Operation not permitted'),
                ('pccrun -d exit true', 'pccrun: policy rejected: Invalid argument'),
                ('pccrun -d nosuchcall true', 'pccrun: unknown syscall'),
                ('pccrun -f /etc/hosts true', 'pccrun: policy rejected: Invalid argument'),
                ('pccrun -f /etc/pcc/netcalls.psc uname', 'Fossa64\n'),
                ('pccrun -f /etc/pcc/netcalls.psc ping 10.15.3.2', 'ping: Operation not permitted'),
                ('pccrun -f /etc/pcc/localipc.psc pccrun -s',
                 'require SOCKET[113] arg0 & 0xffffffffffffffff = 0x1'),
                ('pccrun -f /etc/pcc/localipc.psc svctl list', 'console: running pid='),
                ('pccrun -f /etc/pcc/localipc.psc ping 10.15.3.2', 'ping: Operation not permitted'),
                ('pccrun -f /etc/pcc/readopen.psc pccrun -s', 'require OPENAT[106] arg2 & 0x643 = 0x0'),
                ('pccrun -f /etc/pcc/readopen.psc cat /etc/hosts', '127.0.0.1 localhost'),
                ('pccrun -f /etc/pcc/readopen.psc touch /tmp/pcc-test', 'touch: /tmp/pcc-test: Operation not permitted'),
                ('mkdir /tmp/pcc-test', None),
                ('rm -r /tmp/pcc-test', None),
                ('kldstat', 'e1000'),
                ('netconf bad', 'usage: netconf'),
                ('kill -s 0 1', 'kill: 1: Operation not permitted'),
                ('kill -s bad 1', 'usage: kill'),
                ('kill -s 0 2147483648', 'kill: invalid pid:'),
                ('uname -snrm', 'Fossa64 fossa64 development amd64\n'),
                ('uname -v', 'Fossa64 development kernel\n'),
                ('uname bad', 'usage: uname'),
                ('pkg', 'usage: pkg repo URL'),
                ('doas /bin/pkg', 'usage: pkg repo URL'),
                ('echo native stdio check', '\nnative stdio check\n'),
                ('seq 1 2 5', '\n1\n3\n5\n'),
                ('seq 1000000000000 1000000000000', '\n1000000000000\n'),
                ('seq 1 0 5', 'usage: seq'),
                ('true', None),
                ('false', 'sh: command exited status 1'),
                ('touch /tmp/native-openat-check', None),
                ('tail -n 0 /tmp/native-openat-check', None),
                ('tail -n 1 /etc/hosts', '127.0.0.1 localhost'),
                ('tail -n bad', 'usage: tail'),
                ('cat /etc/hosts', '127.0.0.1 localhost'),
                ('cat -u /etc/hosts', '127.0.0.1 localhost'),
                ('cat /tmp/native-openat-check', None),
                ('head -n 1 /etc/hosts', '127.0.0.1 localhost'),
                ('head -n 0 /tmp/native-openat-check', None),
                ('head -n bad', 'usage: head'),
                ('wc /tmp/native-openat-check', '0 0 0 /tmp/native-openat-check'),
                ('wc -l /etc/hosts', '1 /etc/hosts'),
                ('wc -z', 'usage: wc'),
                ('stat /tmp/native-openat-check', '  Mode: 644'),
                ('stat -L /tmp/native-openat-check', '  Type: regular file'),
                ('cd /tmp/native-openat-check/..', 'sh: cd: /tmp/native-openat-check/.. failed'),
                ('cd /tmp/no-such-dir/..', 'sh: cd: /tmp/no-such-dir/.. failed'),
                ('pwd', '/\n'),
                ('pwd -P', '/\n'),
                ('rm /tmp/native-openat-check', None),
                ('mkdir /tmp/dir-check', None),
                ('touch /tmp/dir-check/entry', None),
                ('cd /tmp/dir-check', None),
                ('pwd', '/tmp/dir-check\n'),
                ('stat ent\t', '  Type: regular file'),
                ('cd /', None),
                ('help', 'Available commands:'),
                ('whic\tls', '/bin/ls'),
                ('which ./bin/ls', './bin/ls'),
                ('which no-such-command', 'sh: command exited status 1'),
                ('stat /tmp/dir-che\tentry', '  Type: regular file'),
                ('ls /tmp/dir-check', 'entry\n'),
                ('rm /tmp/dir-check', 'is a directory'),
                ('ls /tmp/dir-check', 'entry\n'),
                ('rm -r /tmp/dir-check', None),
                ('stat /tmp/dir-check', 'stat: cannot stat:'),
                ('rm -f /tmp/dir-check', None),
                ('doas /bin/pkg list -i', 'Installed packages (0)'),
                ('doas /bin/pkg repo https://127.0.0.1:1', 'Repository saved in /etc/pkg.conf'),
                ('ifconfig', 'inet 10.15.3.15 netmask 255.255.255.0 gateway 10.15.3.2'),
                ('ping 10.15.3.2', 'ping: 1 replies, 0 failures'),
                ('ping 10.15.3.2 2', 'ping: 2 replies, 0 failures'),
                ('ping 1.2.3.999', 'usage: ping'),
                ('ping 10.15.3.2 0', 'usage: ping'),
                ('ping 10.15.3.2 5', 'usage: ping'),
                ('doas /bin/sysupgrade check', 'sysupgrade: unable to fetch a verified release'),
            ]:
                offset = len(log.read_text(errors='replace'))
                for char in line + '\n':
                    key = {' ': 'spc', '\n': 'ret', '\t': 'tab', '/': 'slash', '-': 'minus',
                           '_': 'shift-minus', '.': 'dot', ',': 'comma', ':': 'shift-semicolon'}.get(char, char)
                    if 'A' <= char <= 'Z':
                        key = 'shift-' + char.lower()
                    command('human-monitor-command', {'command-line': 'sendkey ' + key + ' 1'})
                    time.sleep(.03)
                end = wait_for(expected, offset) if expected is not None else offset
                # Kernel diagnostics can appear between the cwd and prompt writes.
                prompt = wait_for('# ', end)
                finished = wait_for('% ', prompt)
                if expected is None:
                    output = log.read_text(errors='replace')[offset:finished]
                    assert 'sh: command exited status' not in output, output
            command('screendump', {'filename': str(out / 'console.png'), 'format': 'png'})
        print('MUSL_SYSTEM_PASS: init, console, svctl, host, pkg, doas and native openat')
    finally:
        q.terminate()
        try:
            q.wait(timeout=5)
        except subprocess.TimeoutExpired:
            q.kill()
            q.wait()
