"""Reproduce the reviewed drm-kmod subset from the pinned GitHub archive."""
from hashlib import sha256
from pathlib import Path
import sys
import tarfile

revision = '1d7e0340741b8634b7348c66e16d6aedf3c64060'
digest = '5c01f5f508a3408f05c608972d9267f9167585bb89bf19b3e4b9bdfdff02d641'
out = Path(__file__).parent / 'upstream'
archive = Path(sys.argv[1])
if sha256(archive.read_bytes()).hexdigest() != digest:
    raise SystemExit('Unexpected drm-kmod archive checksum')
i915 = 'drivers/gpu/drm/i915/'
files = {
    'drivers/gpu/drm/drm_dumb_buffers.c': ((1, 24), (33, 150)),
    'drivers/gpu/drm/drm_rect.c': (),
    'include/drm/drm_rect.h': (),
    'include/uapi/drm/drm_mode.h': ((1, 25), (169, 214)),
    'include/drm/intel/i915_pciids.h': (),
    'include/drm/display/drm_dp.h': (),
    i915 + 'i915_reg_defs.h': (),
    i915 + 'i915_reg.h': ((1, 23), (311, 311), (2499, 2502), (2541, 2541),
                         (2599, 2613), (2621, 2621), (2887, 2889)),
    i915 + 'gt/uc/intel_uc_fw_abi.h': (),
    i915 + 'gt/uc/intel_uc_fw.c': ((1, 4), (582, 588)),
    i915 + 'gt/uc/abi/guc_errors_abi.h': (),
    i915 + 'gt/uc/abi/guc_messages_abi.h': (),
    i915 + 'gt/uc/abi/guc_communication_ctb_abi.h': (),
    i915 + 'gt/uc/abi/guc_actions_abi.h': ((1, 4), (49, 59), (95, 104), (108, 148)),
    i915 + 'gt/uc/abi/guc_klvs_abi.h': ((1, 4), (66, 82)),
    i915 + 'gt/uc/intel_guc_fw.c': ((1, 10), (97, 139)),
    i915 + 'gt/uc/intel_guc_fwif.h': ((1, 4), (22, 24), (27, 28), (39, 47), (82, 137), (229, 242), (322, 327),
                                       (350, 451)),
    i915 + 'gt/uc/intel_guc_submission.c': ((1, 4), (2534, 2555)),
    i915 + 'gt/uc/intel_guc_ads.c': ((1, 4), (62, 69), (524, 524)),
    i915 + 'gt/uc/intel_guc_log.c': ((1, 4), (26, 28)),
    i915 + 'gt/uc/intel_guc.h': ((1, 4), (408, 409)),
    i915 + 'gt/gen8_ppgtt.c': ((1, 4), (19, 30), (61, 86)),
    i915 + 'gt/intel_gtt.h': ((1, 14), (62, 62), (91, 95), (135, 136),
                              (152, 153), (315, 316)),
    i915 + 'gt/intel_gt_regs.h': ((1, 4), (59, 59), (63, 63), (65, 65), (341, 341), (353, 353), (661, 662), (697, 697),
                                (862, 862), (909, 909), (1501, 1501)),
    i915 + 'gt/intel_wopcm.c': ((1, 4), (43, 46), (50, 53), (60, 61), (200, 213)),
    i915 + 'gt/uc/intel_guc_reg.h': ((1, 4), (16, 22), (28, 31), (35, 36), (38, 38), (40, 40), (42, 42), (45, 61),
                                       (70, 73), (77, 78), (83, 84), (88, 95), (98, 99), (103, 104), (127, 129)),
    i915 + 'gt/intel_gpu_commands.h': ((1, 4), (21, 22), (32, 45), (59, 62),
                                       (123, 125), (130, 130), (136, 136), (139, 139), (155, 155), (157, 158),
                                       (159, 159), (163, 164), (169, 169), (174, 174),
                                       (177, 179), (188, 188),
                                       (239, 245), (268, 270), (272, 280), (384, 384)),
    i915 + 'gt/intel_lrc.c': ((1, 4), (47, 104), (257, 289), (1045, 1067), (1257, 1297)),
    i915 + 'gt/intel_lrc.h': ((1, 4), (76, 81), (91, 96), (140, 141)),
    i915 + 'gt/intel_lrc_reg.h': ((1, 4), (11, 11), (13, 28), (51, 51)),
    i915 + 'gt/intel_engine_regs.h': ((1, 4), (20, 20), (27, 27), (78, 78),
                                      (121, 122), (126, 129), (162, 162), (182, 182), (185, 185), (210, 210), (238, 238)),
    i915 + 'gt/gen8_engine_cs.c': ((1, 4), (481, 520), (529, 534), (613, 624), (657, 660)),
    i915 + 'gt/gen8_engine_cs.h': ((1, 4), (117, 140)),
    i915 + 'gt/intel_migrate.c': ((1, 4), (478, 486), (581, 626), (917, 981)),
    i915 + 'i915_irq.c': ((1, 27), (601, 621)),
    i915 + 'display/intel_display_reg_defs.h': (),
    i915 + 'display/intel_dp_aux_regs.h': (),
    i915 + 'display/skl_universal_plane_regs.h': (),
    i915 + 'display/intel_dp_aux.c': ((1, 4), (34, 54), (140, 146)),
    'drivers/gpu/drm/display/drm_dp_helper.c': ((1, 21), (73, 122), (477, 491)),
}
checks = []
with tarfile.open(archive) as source:
    for name, spans in sorted(files.items()):
        data = source.extractfile(f'drm-kmod-{revision}/{name}').read()
        if spans:
            lines = data.splitlines(keepends=True)
            data = b'\n'.join(b''.join(lines[a-1:b]) for a, b in spans)
            if name == i915 + 'gt/uc/intel_uc_fw.c':
                # Keep the DMA setup body separate from the CSS decoder.
                dma = out / (name + '.dma.inc')
                dma.parent.mkdir(parents=True, exist_ok=True)
                dma.write_bytes(b''.join(lines[:4] + lines[1101:1121]))
                checks.append(f'{sha256(dma.read_bytes()).hexdigest()}  {name}.dma.inc\n')
            if name == i915 + 'gt/uc/intel_guc_reg.h':
                # Both WOPCM masks reach bit 31.
                data = data.replace(b'ffff <<', b'ffffU <<').replace(b'0x02 << GS_AUTH', b'0x02U << GS_AUTH')
            if name == i915 + 'gt/intel_migrate.c':
                # The native compiler uses ISO C signed shift semantics.
                data = data.replace(b'!is_lmem <<', b'(u32)!is_lmem <<')
            name += '.inc'
        path = out / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        checks.append(f'{sha256(data).hexdigest()}  {name}\n')
(out / 'SHA256SUMS').write_text(''.join(checks))
