#!/usr/bin/env python3
# boot the standalone musl probe as init on Fossa64.
# requires built kernel, initramfs, populate_root, shell and OVMF
from pathlib import Path
import os,shutil,subprocess,time,socket,threading
accel = os.environ.get("QEMU_ACCEL", "kvm" if os.access("/dev/kvm", os.R_OK | os.W_OK) else "tcg")
cpu = "host" if accel == "kvm" else "max"
cpus = str(int(os.environ.get('MUSL_CHECK_CPUS', '2')))
p=Path('src/build/musl-check'); iso=p/'iso'
(iso/'EFI/BOOT').mkdir(parents=True,exist_ok=True);(iso/'boot').mkdir(exist_ok=True)
def run(*args):subprocess.run(list(map(str,args)),check=True,stdout=subprocess.DEVNULL)
# a hardware independent module exercises the same file loader as boot drivers
(p/'module_file_probe.c').write_text('int module_init(void) { return 0; }\nvoid module_fini(void) {}\n')
run(os.environ.get('CC','gcc'),'-std=c11','-O2','-ffreestanding','-fno-stack-protector',
    '-fno-pic','-fno-pie','-m64','-mno-red-zone','-mcmodel=kernel',
    '-fno-asynchronous-unwind-tables','-fno-unwind-tables','-c',
    p/'module_file_probe.c','-o',p/'module_file_probe.ko')
run('objcopy','--remove-section=.note.gnu.property',p/'module_file_probe.ko')
# local echo peers exercise real guest IPv4 traffic through QEMU user networking
tcp=socket.socket(); tcp.bind(('127.0.0.1',0)); tcp.listen(1); tcp.settimeout(90)
udp=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); udp.bind(('127.0.0.1',0)); udp.settimeout(90)
refused=socket.socket(); refused.bind(('127.0.0.1',0))
incoming=socket.socket(); incoming.bind(('127.0.0.1',0)); incoming_port=incoming.getsockname()[1]; incoming.close()
peer_errors=[]
def tcp_echo():
 try:
  with tcp.accept()[0] as peer:
   peer.settimeout(30)
   expected=b'hello'+bytes((i*13+7)&255 for i in range(8192))
   message=b''
   while len(message)<len(expected):
    chunk=peer.recv(len(expected)-len(message))
    if not chunk: raise RuntimeError('early TCP EOF')
    message+=chunk
   if message!=expected:
    at=next(i for i in range(len(expected)) if message[i]!=expected[i])
    raise RuntimeError(f'TCP payload mismatch at {at}: {message[at:at+16].hex()} expected {expected[at:at+16].hex()}')
   if peer.recv(1): raise RuntimeError('TCP shutdown did not deliver EOF')
   time.sleep(0.05)
   peer.sendall(b'world'+b'ignored'*32)
 except Exception as error: peer_errors.append(str(error))
def udp_echo():
 try:
  message, address=udp.recvfrom(512)
  if message!=b'datagram': raise RuntimeError(repr(message))
  udp.sendto(message,address)
 except Exception as error: peer_errors.append(str(error))
log=p/'serial.log';log.unlink(missing_ok=True)
def incoming_connect():
 try:
  # QEMU can accept a forwarded connection long before the guest listens.
  # Wait for the guest after the timed top and scheduler probes.
  deadline=time.monotonic()+90
  while not log.exists() or b'MUSL_LISTEN_READY' not in log.read_bytes():
   if time.monotonic()>deadline: raise TimeoutError('guest listener not ready')
   time.sleep(.05)
  while True:
   try:
    with socket.create_connection(('127.0.0.1',incoming_port),timeout=1) as client:
     client.sendall(b'Q'); break
   except OSError:
    if time.monotonic()>deadline: raise
    time.sleep(.1)
 except Exception as error: peer_errors.append(str(error))
threads=[threading.Thread(target=incoming_connect,daemon=True),threading.Thread(target=tcp_echo,daemon=True),threading.Thread(target=udp_echo,daemon=True)]
for thread in threads: thread.start()
link = ["-DMUSL_CHECK_SHARED"] if os.environ.get("MUSL_CHECK_SHARED") == "1" else [
    '-static', '-no-pie', '-Wl,-T,src/user/thirdparty/musl/fossa64/linker.ld']
policy=p/'pcc-probe.psc'
fixture=p/'pcc-probe.elf'
run('python3','src/tools/packers/pcc.py','--syscalls',Path(__file__).with_name('check_pcc.filter'),policy)
run('src/build/musl/sysroot/bin/musl-gcc','-O2','-Isrc/include',*link,'-Wl,--build-id=none',
    '-DPCC_POLICY="'+str(policy)+'"','src/user/pcc/note.S',
    'src/user/thirdparty/musl/fossa64/check_pcc_elf.c','-o',fixture)
offset=fixture.read_bytes().index(policy.read_bytes())
run('src/build/musl/sysroot/bin/musl-gcc','-O2','-fno-stack-protector','-mno-red-zone',
    '-Isrc/include','-Isrc/build/ncurses/target/include',*link,
    '-DMUSL_PCC_OFFSET='+str(offset),
    '-DMUSL_TEST_TCP_PORT='+str(tcp.getsockname()[1]),
    '-DMUSL_TEST_TCP_REFUSED_PORT='+str(refused.getsockname()[1]),'-DMUSL_TEST_UDP_PORT='+str(udp.getsockname()[1]),
    '-Wl,--build-id=none','src/user/thirdparty/musl/fossa64/check.c',
    'src/build/ncurses/target/lib/libncurses.a','-o',p/'check.elf')
run('python3','src/tools/packers/mksilliconfs.py',p/'root.img','--inodes','1024','--reserve-mib','32','--size-from',p/'check.elf',fixture)
stage=p/'priority-stage'
(stage/'bin').mkdir(parents=True,exist_ok=True)
for command in ('nice','renice','ps','top','uptime','vmstat','iostat'):
 shutil.copy('src/build/coreutils/'+command+'.elf',stage/'bin'/command)
run('src/build/populate_root',p/'root.img',str(p/'check.elf'),'src/build/shell.elf','--runtime',
    'src/build/ld-fossa64.so.1','src/build/musl/sysroot/lib/libc.so.1','src/build/rescue-sh.elf',
    '--stage',stage,'--libc',fixture,'--module','src/build/modules/e1000.ko','--module',p/'module_file_probe.ko')
for src,dst in [('src/limine/BOOTX64.EFI','EFI/BOOT/BOOTX64.EFI'),('src/limine/limine-uefi-cd.bin','boot/limine-uefi-cd.bin'),(os.environ.get('MUSL_CHECK_KERNEL','src/build/kernel.elf'),'boot/kernel.elf'),('src/build/initramfs.cpio','boot/initramfs.cpio'),(p/'root.img','boot/root.img')]:shutil.copyfile(src,iso/dst)
(iso/'limine.conf').write_text('timeout: 0\n/musl check\n protocol: limine\n path: boot():/boot/kernel.elf\n module_path: boot():/boot/initramfs.cpio\n module_string: initramfs\n module_path: boot():/boot/root.img\n module_string: live-root\n cmdline: os_probe=bootargs token=verified\n resolution: 1024x768x32\n')
run('xorriso','-as','mkisofs','-R','-r','-J','--efi-boot','boot/limine-uefi-cd.bin','-efi-boot-part','--efi-boot-image','--protective-msdos-label',iso,'-o',p/'check.iso')
firmware=os.environ.get('OVMF_CODE')
if not firmware or not os.path.isfile(firmware) or not os.access(firmware,os.R_OK):
 raise SystemExit('OVMF_CODE must name a readable UEFI firmware image')
q=subprocess.Popen(['qemu-system-x86_64','-accel',accel,'-cpu',cpu,'-m','1024','-drive','if=pflash,format=raw,readonly=on,file='+firmware,'-cdrom',str(p/'check.iso'),'-netdev','user,id=musl-net,hostfwd=tcp:127.0.0.1:'+str(incoming_port)+'-:18769','-device','e1000,netdev=musl-net','-smp',cpus,'-display','none','-serial','file:'+str(log),'-no-reboot'],stderr=subprocess.DEVNULL)
try:
 deadline=time.monotonic()+180
 while time.monotonic()<deadline:
  text=log.read_text(errors='replace') if log.exists() else ''
  if '/sbin/init exited' in text or q.poll() is not None:break
  time.sleep(.5)
 assert 'MUSL_PASS' in text and '/sbin/init exited with status 0' in text,(text,peer_errors)
 for thread in threads: thread.join(timeout=1)
 assert not peer_errors,peer_errors
 assert not any(thread.is_alive() for thread in threads),'network peer unfinished'
 print(text,flush=True)
finally:
 q.terminate();q.wait(timeout=5)
 tcp.close();udp.close();refused.close()
