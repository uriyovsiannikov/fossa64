# Intel Arrow Lake-P display bring-up

The initial target is PCI 8086:7d51 at 0000:00:02.0 with 64-bit BAR0
(16 MiB registers) and BAR2 (256 MiB graphics aperture). The host has an
eDP panel supporting 3120×2080. The Live AUX and memory entries request 3120×2080
from Limine. Other entries still request 1920×1080. The firmware may
select a fallback. The kernel uses the dimensions actually supplied at boot.
Passing `i915=aux` alone leaves resolution selection to the bootloader.

## FreeBSD drm-kmod port

The first imported modules come from the FreeBSD
[6.12-lts tree at 1d7e0340](https://github.com/freebsd/drm-kmod/tree/1d7e0340741b8634b7348c66e16d6aedf3c64060).
The Intel PCI definitions group device 7d51 under ARL_H.
OpenSillicon still requires the exact target board before mapping registers.
The driver builds the original `drm_rect.c` translation unit and selected
function bodies from `intel_dp_aux.c` and `drm_dp_helper.c`. The latter
are extracted into include files with their copyright notices. Register
definitions, PCI IDs and DP definitions come from the same commit.

Only i915 uses the private `linuxkpi/` include path. It provides the small
subset of types, register bitfields, arithmetic and diagnostic macros used
by these modules. The kernel links the functions statically. PCI leases,
page ownership, timer polling, framebuffer and sysctl remain native.
The create, mmap-offset and destroy handlers from `drm_dumb_buffers.c`
call into the native GEM implementation in `gem.c`. The public ABI subset
in `src/include/abi/drm.h` uses fixed-width types and BSD ioctl numbers.

All imported source is in the repository. To reproduce it from the pinned
archive, run the following in `src/kernel/drivers/gpu/i915`.

```sh
curl -fL https://codeload.github.com/freebsd/drm-kmod/tar.gz/1d7e0340741b8634b7348c66e16d6aedf3c64060 -o /tmp/drm-kmod.tar.gz
python3 import-drm.py /tmp/drm-kmod.tar.gz
git diff --exit-code -- upstream
```

The importer verifies the archive SHA-256 before reading any files.
`make check-i915` verifies the individual imported files offline.
An update requires reviewing the source spans and the checksum in the
importer, then rebuilding and testing the port.

## CPU drawing through card0

When the boot probe verifies the entire firmware surface in the GGTT,
devfs publishes `/dev/dri/card0` with mode 0660 and group 1000. Use
`i915=probe` for the read-only display probe. Identification alone and
`i915=off` leave the node absent.

Open the card read/write and query `DRM_CAP_DUMB_BUFFER` with
`DRM_IOCTL_GET_CAP`. Use `MODE_CREATE_DUMB` with 32 bpp and zero flags.
Rows are aligned to 64 bytes. The allocation is rounded to 4096 bytes.
Each dimension is limited to 8192, each buffer to 32 MiB and each open
description to 16 live handles totalling at most 64 MiB. Use the offset
from `MODE_MAP_DUMB` and the full returned size with read/write shared
mmap. Handles and offsets are local to the open description. Closing
a handle with `GEM_CLOSE` or `MODE_DESTROY_DUMB` removes its mapping
permission. Existing mappings keep their own page references until
unmapped, so they can outlive the handle limits and the card descriptor.

Weston logs `weston: DRM dumb buffer active` when Pixman can draw into
a tightly packed mapping. It falls back to anonymous shared memory if
the card is absent or allocation, pitch or mapping is unsuitable.
Weston registers one full-size linear XRGB8888 buffer per open description
with `ADDFB2`. The framebuffer keeps its own reference after `GEM_CLOSE`.
`DIRTYFB` accepts up to 64 damage rectangles for the active output. Zero
clips and a null pointer request a full update. The caller must own the
graphics console or run as root. `RMFB` and final descriptor close release
the registration. The first successful update logs
`weston: DRM DIRTYFB active`. Weston can still use `OS_TIOCPRESENT` if
registration or DRM presentation fails.

## KMS discovery

`GETRESOURCES` reports the caller's registered framebuffer and, when
the pipe timing and measured refresh agree with a DisplayID mode, a single
eDP connector, DDI A encoder and pipe A CRTC. Query counts first and then
provide storage for the returned IDs. Use `GETCONNECTOR` the same way
to retrieve the active timing and encoder ID. `GETENCODER` links to the
CRTC. `GETCRTC` reports the verified timing with framebuffer ID zero,
because neither the firmware surface nor private flip targets have user IDs. The timing comes
from the boot snapshot. No alternate modes, modeset operations, render
node or GPU execution ioctls are exposed.

## Flip completion events

In experimental flip mode the console graphics owner can pass the CRTC
ID from GETRESOURCES and the file's ADDFB2 ID to DRM_IOCTL_MODE_PAGE_FLIP.
Use zero reserved bits and either zero flags or DRM_MODE_PAGE_FLIP_EVENT.
The ioctl synchronously uploads the whole image and waits for a verified
latch. No event is generated on error or for a firmware copy.

Each open description has 16 event slots. A full queue rejects a request
for another event with EBUSY before modifying the plane. Use poll with
POLLIN and read one or more complete 32-byte drm_event_vblank records.
Each DRM_EVENT_FLIP_COMPLETE carries the original 64-bit user_data,
CRTC ID, wrapping pipe sequence and monotonic observation time in seconds
and microseconds. The timestamp records when the driver observed the
latch. It does not measure the exact beginning of vblank. Empty nonblocking
reads return EAGAIN. Dup and fork share the queue.

Weston tries PAGE_FLIP on the first frame and on full repaints. It checks
the returned event type, CRTC and cookie before skipping the extra frame
counter wait. Partial repaints continue to use DIRTYFB. Run `pciconf -g`
after exiting Weston to see `pipe A flips` when the persistent buffers
were attached. `presented` counts all confirmed user frames, including
`page_flips`. Console restoration does not change `last_sequence`.

## Experimental pipe A vblank MSI

The sixth Weston Live entry selects `i915=flip i915_irq=msi`. The extra
option takes effect only after persistent scanout attachment. This mode
changes PCI MSI routing and display interrupt registers on the verified
board. A fault can hang the system. Hardware verification is outstanding.
Keep the default entry for read-only inspection or select the fifth
entry to test flips with polling alone.

After enabling CPU interrupts the BSP registers vector 0x51 and attempts
one physical-destination MSI message. The PCI claim must have ECAM, bus
mastering, a disabled conventional MSI capability and an APIC ID below
255. MSI-X, per-vector masking and interrupt remapping are unsupported.
The driver requires idle tile and display gates and a clear pipe A IER
and IIR. It uses the drm-kmod DG1 master enable and disable functions
and handles only tile 0, display, pipe A and vblank indications.

Startup requires two interrupts with distinct frame numbers within
100 ms. A failed trial masks the source and attempts to restore the
saved MSI configuration. A foreign interrupt, repeated frame number,
interrupts less than 1 ms apart or a 100 ms runtime stall shuts the
display interrupt gates. The handler stays registered for late messages.
Run `pciconf -g` twice to check that `pipe A vblank MSI` is enabled and
its interrupt count advances. These counters do not require MMIO reads.

The console graphics owner can submit one outstanding DRM_IOCTL_WAIT_VBLANK
request with type `_DRM_VBLANK_RELATIVE | _DRM_VBLANK_EVENT` and sequence
1. The next valid interrupt delivers DRM_EVENT_VBLANK with the request's
signal cookie and a monotonic timestamp sampled by the handler. Poll
and read use the same event queue as flip completions. Final close cancels
the subscription. If the source stops, a pending reader receives EIO.
Weston uses a separate nonblocking card descriptor for these events and
retains frame-counter pacing when MSI is unavailable.

## Testing

The synthetic PCI tests in `make check-i915` exercise both MSI address
widths, capability validation, register acknowledgments, startup timeout,
late delivery, foreign causes and runtime signal loss.

`make weston-flip-check` builds an isolated test kernel in
`src/build/weston/flip-test`. A synthetic CRTC and framebuffer copy stand
in for the Intel display hardware. Both Weston sessions must receive
matching events through the kernel ioctl, poll and read paths.
A test-only BSP timer callback supplies asynchronous vblank events for
partial updates. This check does not exercise physical MSI routing.

`make weston-drm-check` links a separate kernel for QEMU under
`src/build/weston/drm-test`. Only card publication is forced. The test
checks actual desktop and terminal pixels and requires successful
`DIRTYFB` calls before and after the compositor restart. It cannot verify
Intel register access or hardware scanout. `make weston-check` covers the
ordinary QEMU boot without the card.

Run `make check-i915` for the host tests with synthetic PCI and display
registers. The PCI test covers missing EDID and synthetic 3120×2080
timings at 60 and 120 Hz. Run `make live-iso` to build `src/build/opensillicon-live.iso`.

* Default boot identifies the device and reports the boot buffer offset
  relative to the assigned BAR2 base when it fits the target profile.
* Select **OpenSillicon Live (Intel 7d51 display probe)** or pass
  `i915=probe` to read plane 1 on pipe A. The PCI manager checks
  revision 03, subsystem 1ee7:2065, current assignments and fixed BAR
  geometry. It keeps PCI decode enabled, makes no config writes, and
  reads display registers through read-only ranges of BAR0. Unknown boards
  skip MMIO.
* **OpenSillicon Live (Intel 7d51 AUX probe)** or `i915=aux` also enables
  native AUX reads on an active eDP link confirmed by VBT and transcoder A.
  This experimental mode writes AUX A controller registers, temporarily
  requests AUX power and polls with a calibrated TSC. It sends no sink
  writes and leaves panel power and link training under firmware control.
  If firmware has enabled panel self-refresh (PSR or PSR2), the driver skips
  AUX to avoid concurrent access. PSR and variable refresh (VRR) also
  suppress fixed-rate publication to the framebuffer.
  If SEND stays busy, the driver stops without dropping the power request.
* **Intel 7d51 memory scan** or `i915=memory` adds a full read-only GGTT
  scan to the display probe. This mode takes precedence over AUX and
  sends no AUX requests.
* The experimental manual boot option `i915=bind` can temporarily write
  two actual GGTT ranges on the verified board. It requires direct GSM
  permission, explicit firmware reservation, native timing and identity
  DMA. It attempts to restore the entries before freeing the pages.
  It never switches the active plane. This option is absent from the ISO
  menus and has only been tested against simulated registers. A hardware
  fault may hang the machine. Use `i915=memory` for the read-only trial.
* **EXPERIMENTAL Intel 7d51 hardware flips** is the fifth entry in
  `src/build/weston/i915.iso`. It selects `i915=flip`. This mode writes
  GGTT entries and can change the active display surface. A fault could
  blank the panel or hang the machine. Hardware testing is outstanding.
  The default entry stays read-only. Combining the flip option with
  another recognized i915 boot mode suppresses flips.
* `i915=off` takes precedence over all probes.

Run `pciconf -g` to read boot and flip statistics through the read-only BSD
sysctl node `hw.i915`. Reading the report never touches hardware.
When Limine supplies a complete EDID in bootloader memory, the report also
lists progressive DisplayID 2.0 Type VII revision 0 timings. These describe
firmware output capabilities, independent of the current plane. To check the
target panel on the Linux build host after `make check-i915`, run
`src/build/test-i915 /sys/class/drm/card1-eDP-1/edid`.

Look for `i915:` in the boot log. A match requires the same linear layout, dimensions,
pitch and RGB masks. For a GGTT-backed surface the driver checks every
4 KiB translation against the framebuffer in BAR2, including the final
partial page. It requires local pages inside the GGC stolen memory bounds.
The driver compares PLANE_SURF with PLANE_SURFLIVE and rechecks the
address and layout after the GGTT walk and optional frame measurement.
The [i915 framebuffer implementation](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/display/intel_fb.c)
excludes linear surfaces from display page table translation. Tiled
surfaces remain unsupported.

For a verified linear boot buffer matching the active dimensions the driver
samples three full periods of the pipe A frame counter. It checks PIPESRC
and both pipe A scaler controls before and after measurement. It skips
fixed-rate publication when scaling is enabled or the source dimensions
differ from the active timing. A bounded 90 ms
timeout, missed frame, or more than 2% period spread rejects the sample.
The report distinguishes this measurement from the nominal link rate.
When the counter agrees with a matching EDID timing and the link rate
(if known), the nominal rate is published in the last four bytes of
`os_framebuffer_info` as `refresh_millihz`. Zero means unknown. The struct
remains 48 bytes. To test both rates with the host display data run
`src/build/test-i915-pci /sys/class/drm/card1-eDP-1/edid` after the host tests.
Only the EDID comes from the machine. All PCI and MMIO in this test are simulated.
The console and userspace keep using the existing firmware framebuffer.

## Graphics memory report

The driver checks the top reservation from STOLEN_RESERVED against the
DSM size and excludes it from boot buffer validation. The size in
`reserved_top_bytes` is a minimum hardware reservation. Firmware may
have additional users such as GSCPSMI.

With `i915=memory`, a matching linear boot buffer triggers a walk of all
1,048,576 GGTT entries through 64 KiB uncached read-only mappings of GSM.
Following [Intel workaround 22018444074](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/i915_utils.c),
all GGTT checks require bare metal, PCODE permission, adjacent GSM and DSM
bases, and an 8 MiB region accepted by the VMM. When any check fails the
driver skips GGTT access and refresh feedback. It never falls back to
reading the table via BAR0. The boot framebuffer itself still uses the
firmware mapping. Run
`pciconf -g` to see page counts in units of 4096 bytes.

* `verified_pages` is the boot buffer footprint, including pitch padding.
* `mapped_pages` counts present GGTT entries, including aliases and
  system memory. `largest_zero_run` counts consecutive all-zero entries
  outside the null page.
* `referenced_pages` counts distinct local DSM pages in present mappings.
  `largest_unmapped_run` counts consecutive unreferenced DSM pages below
  the top reservation.

A run shorter than the boot footprint cannot fit a contiguous copy of
that footprint. A longer run still needs an ownership check. The scan
is a snapshot and cannot identify every firmware allocation. It never
reserves pages, modifies PTEs or selects a second scanout buffer. On
scan failure the kernel suppresses partial counts and refresh feedback.

## System memory scanout trial

The memory entry looks for two nonoverlapping all-zero GGTT ranges
between 256 MiB and 2 GiB with an extra entry on both sides. When it
finds both, the kernel reads both ranges again, including their guards,
and rejects any changed entry. The read-only mappings are released before
the kernel allocates two zeroed system buffers at the boot pitch and
height and pins their pages under the identity DMA contract.

The trial writes 46-bit system-memory translations into **private copies**
of those ranges, reads back every entry and clears the bindings in reverse
order before returning the pages. A conflicting translation stops cleanup
of that object and keeps its pages pinned. See `scanout trial` in
`pciconf -g`. A successful trial tests the kernel allocation and binding
logic. It does not demonstrate GPU access or change the live display.
The hardware GGTT remains read-only throughout.

The host test also exercises copying damage to alternating buffers with
different source and destination strides. The inactive buffer receives
the previous and current damage from the latest complete source image.
The first upload to each buffer copies the entire image. Cache lines are
flushed after CPU writes.

## GT identification and offline BCS0 trial

The display probe reads the always-on GMD_ID_GRAPHICS register through a
temporary read-only BAR0 lease. `pciconf -g` reports the graphics IP and
step. A zero major version gets the MTL fallback estimate from workaround
22012778468. Only a measured IP in the 12.70–12.74 range selects the MTL
uncached MOCS index 9 and enables the offline command builder.

Select **Intel 7d51 memory scan** (the fourth entry in the Weston i915
image) or boot with `i915=memory`. If both trial buffers bind in the
private GGTT copies, `pciconf -g` reports a separate `BCS0 trial` result.
The successful result is `batch, PPGTT and BCS0 ring verified in RAM`.
The driver leaves `BCS0 submission=off` throughout.

* `blt.c` uses the drm-kmod intel_migrate emit_copy and emit_clear
  functions. The importer adds an unsigned cast before shifting the
  system-memory flag into bit 31. Copy commands use checked linear
  XRGB8888 rectangles and independent byte pitches. The clear command
  covers the entire private destination allocation including padding.
  The 4 KiB command page reserves space for MI_BATCH_BUFFER_END and MI_NOOP.
* `ppgtt.c` builds four levels of GPU page tables in pinned system RAM
  using the upstream gen8_pde_encode and gen12_pte_encode functions.
  The batch at 2 MiB and source at 64 MiB use read-only entries. Only
  the destination at 128 MiB uses writable entries. These are private
  GPU virtual addresses. The trial verifies the entries, command bytes
  and unmapped boundaries before releasing the pages.
* `lrc.c` builds a fresh BCS0 register image with the pinned PPGTT root.
  A private GGTT window at 32 MiB models six additional pages for context
  status, registers, indirect and per-context workarounds, the ring and
  completion. The XeHP dispatch uses a PPGTT batch and a GGTT predicate
  fixup. Two flushes precede the interrupt, with the second writing a
  sequence number. The status word stays zero throughout the RAM trial.
* `make check-i915` runs an independent packet decoder against 3120×2080
  host buffers with 12480 and 12544 byte pitches. A separate walker
  checks noncontiguous pages, access bits, guard holes and pin rollback.

The trial never starts a command streamer or writes engine registers.
The staged image is incomplete for hardware use. GT initialization,
cache policy, invalidation, indirect context setup, GuC firmware and
scheduling, interrupt handling and timeout recovery remain outstanding.
Weston uses Pixman.

## Optional GuC firmware trial

Run `make weston-i915-guc-iso` for `src/build/weston/i915-guc.iso`.
This separate target uses the local Zstandard file
`/usr/lib/firmware/i915/mtl_guc_70.bin.zst` and copies the Intel notice
from `/usr/share/licenses/linux-firmware-intel/LICENSE.i915`. Override
`I915_GUC_FW` and `I915_GUC_LICENSE` for other host layouts. The regular
`weston-i915-iso` target has no firmware dependency.

Each of entries four, seven and eight passes the decompressed binary through Limine as
`i915/mtl_guc_70.bin`. On the verified board with a complete memory probe,
`pciconf -g` shows the CSS firmware version, submission API, DMA length
and signature size. The trial accepts GuC 70.12.1 or later in the 70
series with API major 1 and the MTL CSS layout. It stages the CSS header,
microcode and signature in pinned pages and releases them immediately.
The transfer model reserves the primary firmware slot at 0xfee00000 and
a separate signature page at 0x10000000 in a simulated 4 GiB GGTT. It
copies the 384-byte signature into this page and clears its padding.
The trial pins and clears another 275 pages for the GuC log state,
crash dump, debug and capture sections. A RAM trace encodes the scratch
parameters, shim and doorbell setup with scheduling disabled. The early
ADS at simulated address 0x12000000 contains scheduler policies, the
BCS0-only mapping and the doorbell count from GEN12_DIST_DBS_POPULATED.
Its fixed data spans six pages. Two zeroed pages reserve the BCS0 golden
context and one page holds the empty capture list. The private area
follows, rounded up to pages and limited to 16 MiB for this boot trial.
The firmware requests its size in the CSS header. Hardware submission
still needs full engine discovery, register sets, workaround lists and
the actual context saved by the GPU.
The imported DMA setup records seven writes in RAM including the
signature pointer, WOPCM destination 0x2000 and the masked start command.
The DMA byte count excludes the signature. These addresses are never
installed in the hardware GGTT and the model has no MMIO access.
The driver neither authenticates the
binary nor starts GuC. No firmware is stored in the repository.

## Experimental GT forcewake and WOPCM probe

Entry seven in `i915-guc.iso` selects `i915=wopcm`. Use entry four for
the RAM-only firmware trial. Entry seven additionally writes the GT
and Render forcewake request bits. A hardware fault can hang the machine. Select
this mode alone. Combining it with a display, memory, AUX, bind, flip
or MSI probe falls back to display inspection.

After successful firmware staging the driver requests both primary GT
forcewake domains. GT uses BAR0 offsets 0xa188 and 0xdfc for request
and acknowledgement. Render uses 0xa278 and 0xd84. The standalone
media GT is outside this probe. If either kernel bit is already held,
the driver leaves both domains alone. Acquisition and release each
have a shared 50 ms deadline and a poll limit. The driver drops both
requests even on partial acquisition. WOPCM and GuC status use a
read-only lease.
A separate read-only GDRST mapping detects full GT and GuC resets. If
either is already active, the probe waits up to 2 ms for acknowledgement
and another 50 microseconds for registers to settle. It discards samples
if a reset is observed during inspection. It never requests a reset.

`pciconf -g` reports the firmware lock and partition capacity. The
drm-kmod layout check reserves 36 KiB for hardware contexts and 24 KiB
for GuC reserved space and stack. The firmware-managed partition may
extend beyond the default 2 MiB bound, up to 8 MiB. The reported boot
ROM, microkernel and authentication fields are sampled raw status codes.
The GuC hardware line describes the existing controller. An active GuC
DMA transfer is observed for up to 100 ms while forcewake remains held.
Other transfers are left alone. The driver uses drm-kmod guc_load_done
to decode startup errors and reports authentication separately from
readiness. No observation authenticates the file passed by Limine.
A fit only confirms capacity. The driver leaves the BIOS partition,
DMA controls, GuC reset state and command queues untouched.

## Experimental GuC reset

Entry eight in `i915-guc.iso` selects `i915=guc-reset`. This trial
can hang physical hardware. Use entry seven for inspection without reset.
Combining the reset option with another supported i915 probe or MSI
disables reset. The default ISO contains no reset entry.

Only this trial requests a writable four-byte GDRST lease at 0x941c.
It requires the verified board, a staged firmware image, a locked WOPCM
partition with sufficient space, GT and Render acknowledgements, and
repeated idle reads of DMA_CTRL, GUC_STATUS and GDRST. A GuC already
held in reset needs no write. The driver writes only bit 3 once, waits
up to 2 ms for hardware to clear the request and allows 50 microseconds
for settling. It checks GS_MIA_IN_RESET and reports the result through
`pciconf -g`. There is no full GT reset or retry. A successful reset
leaves GuC in reset until a subsequent boot or firmware load. This
trial never starts firmware DMA or submits GPU commands.

## Experimental fixed-mode flips

Only `i915=flip` attempts to retain both guarded GGTT windows and the
pipe A register mapping. It requires the verified 3120×2080 linear XRGB
layout, stable fixed refresh, identity DMA, firmware-reserved GSM and
two empty windows outside the CPU aperture. The driver keeps the PCI
claim and pinned pages until shutdown. At a pitch of 12544 this uses
12,740 pages (about 49.8 MiB) in addition to the Weston buffer. Empty
entries alone cannot establish that firmware will never reuse them.

The boot log reports `i915: persistent GGTT pair ready` on attachment.
The firmware surface stays active until a graphics owner presents a
registered framebuffer through PAGE_FLIP or DIRTYFB. The driver copies damage into
the inactive surface, checks its translations and writes PLANE_SURF
using the existing plane configuration. It waits synchronously for a
frame edge and matching PLANE_SURFLIVE, for at most 50 ms or 500,000
polls per attempt. Look for `i915: pipe A flip confirmed by live surface
and frame counter` after the first successful update.

On a failed latch the driver disables further flips and attempts to
restore the boot address. It refuses to overwrite an unrelated surface
or changed plane layout. A confirmed restoration permits a full CPU
repaint. Framebuffer removal, final close and console handoff also
request restoration. Pages stay pinned even if recovery fails.

`make check-i915` runs the full simulated PCI attachment and presentation
test as `src/build/test-i915-pci --flip`. The host tests also model
stalled counters, delayed latching, a conflicting PTE and changed geometry.
QEMU without the target GPU exercises the firmware fallback.

## Console presentation

Outside flip mode, after verifying the refresh rate, the driver tries to retain a PCI claim
and one read-only MMIO page for the lifetime of the integrated display.
Only the graphics owner can use the console ioctl `OS_TIOCGFRAME` to read
the 32-bit pipe A frame count. The count wraps through zero. The call
returns immediately and reports ENODEV when no counter is attached,
the transcoder is inactive or interlaced, the plane is disabled, or
either surface register differs from the expected active address. These
checks do not detect a change that was reversed between samples.

For partial updates Weston uses `DIRTYFB` or `OS_TIOCPRESENT`. The console checks
the entire damage list before drawing, retains the shared memory object
during the CPU copy and fences the stores before returning. When vblank
events are unavailable, Weston samples
the frame count after the copy and checks again on its completion timer.
It schedules one retry per millisecond with a limit based on two frame
periods, then disables tracking if the count stays unchanged.
The counter provides a pacing signal. Direct firmware copies can still
tear. PAGE_FLIP completion uses bounded polling of the live surface
and frame counter.

## Porting notes

The decoder adapts the linear 32-bit RGB subset of Linux v6.12
[skl_get_initial_plane_config](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/display/skl_universal_plane.c)
and [universal plane registers](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/display/skl_universal_plane_regs.h).
The PCI transport uses OpenSillicon leases.

The optional board probe reads the Intel OpRegion from ACPI NVS. It tries
the raw VBT (absolute in 2.0, relative in 2.1 and 3.x), then mailbox 4.
A valid VBT checksum and bounded BDB child records are required. The report
shows raw DVO and AUX codes only for a single internal DP connector.
For DPA/AUX A the probe also reads PPS0, transcoder A and DDI A.
It requires stable on-idle power, a progressive single-stream link and
consistent sync intervals. EDID timing is a one-based match on dimensions,
totals, sync intervals and polarities. Zero means no match. The comparison
does not measure pixel clock or refresh rate.
See [OpRegion](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/display/intel_opregion.c)
and [VBT definitions](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/display/intel_vbt_defs.h).

In AUX mode the DRM helpers check the six-byte link status starting at
DPCD 0x202 for clock recovery, channel equalization and lane alignment.
If that read fails the report keeps the negotiated lane rate and omits
the status verdict. The driver never initiates link training.
The AUX report includes the DPCD revision, maximum receiver lane count
and configured line rate per lane in kbit/s. The latter can use the eDP
1.4 indexed rate table. With valid LINK_M/N the driver also derives nominal
pixel clock and refresh from the receiver rate and transcoder totals.
Variable refresh and panel self-refresh can change actual frame cadence.
For DPCD 1.4 and newer the driver checks receiver DSC support and the
decompression enable bit. The reported 8b/10b payload ceiling excludes
FEC and packet overhead. The RGB figure is the theoretical uncompressed
requirement at the programmed color depth. A lower figure alone does not
prove that a mode can be set.
See [i915 clock calculation](https://codebrowser.dev/linux/linux/drivers/gpu/drm/i915/display/intel_display.c.html#4040). Reference implementations are
[DP AUX](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/display/intel_dp_aux.c)
and [power wells](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/display/intel_display_power_well.c).

Native eDP modesetting, asynchronous page-flip submission,
GPU command submission and a userspace rendering interface remain
unimplemented.


Memory layout references in Linux v6.12 i915 are
[GGTT access](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/gt/intel_ggtt.c),
[PTE fields](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/gt/intel_gtt.h)
and [stolen memory](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/gem/i915_gem_stolen.c).
