"""Pack the Xfce live root in a fresh tree without touching a writable disk."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

build = Path('src/build')
port = Path('src/user/xfce')
desktop = build / 'xfce'


def pack(tmp, output, utilities, policies):
    iso = tmp / 'iso'
    boot = iso / 'boot'
    efi = iso / 'EFI/BOOT'
    boot.mkdir(parents=True)
    efi.mkdir(parents=True)
    stage = desktop / 'stage'
    image = boot / 'root.img'
    runtime = [desktop / 'ld-fossa64.so.1', build / 'musl/sysroot/lib/libc.so.1',
               build / 'rescue-sh.elf']
    programs = [build / 'init.elf', build / 'shell.elf']
    svctl = build / 'coreutils/svctl.elf'
    service = port / 'console.conf'
    files = sorted(path for path in stage.rglob('*') if path.is_file())
    subprocess.run([sys.executable, 'src/tools/packers/mksilliconfs.py', image,
                    '--inodes', '4096', '--reserve-mib', '32', '--size-from', *files,
                    *programs, *runtime, svctl, service, *policies, *utilities], check=True)
    args = [build / 'populate_root', image, *programs, '--stage', stage, '--service', service,
            '--svctl', svctl, '--runtime', *runtime]
    for policy in policies:
        args.extend(['--pcc-policy', policy])
    subprocess.run([*args, '--coreutils', *utilities], check=True)

    shutil.copy('src/limine/BOOTX64.EFI', efi)
    shutil.copy('src/limine/limine-uefi-cd.bin', boot)
    shutil.copy(build / 'kernel.elf', boot)
    shutil.copy(build / 'initramfs.cpio', boot)
    (iso / 'limine.conf').write_text("""timeout: 0
/Fossa64 Live - Xfce
    protocol: limine
    path: boot():/boot/kernel.elf
    module_path: boot():/boot/initramfs.cpio
    module_string: initramfs
    module_path: boot():/boot/root.img
    module_string: live-root
    resolution: 1024x768x32
""")
    result = tmp / output.name
    subprocess.run([os.environ.get('XORRISO', 'xorriso'), '-as', 'mkisofs', '-R', '-r',
                    '-J', '--efi-boot', 'boot/limine-uefi-cd.bin', '-efi-boot-part',
                    '--efi-boot-image', '--protective-msdos-label', iso, '-o', result], check=True)
    result.replace(output)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('output', type=Path)
    parser.add_argument('--utilities', nargs='+', required=True)
    parser.add_argument('--policies', nargs='+', required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=desktop) as tmp:
        pack(Path(tmp), args.output, args.utilities, args.policies)
