# Intel Arrow Lake-P display bring-up

The initial target is PCI 8086:7d51 at 0000:00:02.0 with 64-bit BAR0
(16 MiB registers) and BAR2 (256 MiB graphics aperture). The host has an
eDP panel supporting 3120×2080. Limine requests 1920×1080, so the actual
firmware mode may differ. The driver uses the dimensions supplied at boot.

## Testing

Run `make check-i915` for the host tests with synthetic PCI and display
registers. Run `make live-iso` to build `src/build/opensillicon-live.iso`.

* Default boot identifies the device and reports the boot buffer offset
  relative to the assigned BAR2 base when it fits the target profile.
* Select **OpenSillicon Live (Intel 7d51 display probe)** or pass
  `i915=probe` to read plane 1 on pipe A. The PCI manager temporarily
  disables decode and bus mastering and writes the BARs during sizing.
  This can interrupt a live display. The MMIO mapping itself is read-only.
* `i915=off` skips the probe, including when both options are present.

Look for `i915:` in the boot log. A match means that the programmed surface
offset, linear layout, dimensions, pitch and RGB masks agree with the
boot framebuffer within the measured aperture. This assumes a GGTT-backed
surface. It does not verify translation entries, panel routing, scaling or
a completed flip. Other planes and power domains are left alone.
The console and userspace keep using the existing firmware framebuffer.

## Porting notes

The decoder adapts the linear 32-bit RGB subset of Linux v6.12
[skl_get_initial_plane_config](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/display/skl_universal_plane.c)
and [universal plane registers](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/i915/display/skl_universal_plane_regs.h).
The PCI transport uses OpenSillicon leases.

Next steps are to obtain register bounds without disrupting PCI decode,
read display power and routing state, parse the firmware VBT and verify
GGTT mappings. Native eDP modesetting, buffer allocation, command submission
and a userspace rendering interface remain unimplemented.
