# Intel AX201 probe and passive scan

Build with `make root`. After mounting the root filesystem the kernel loads
`/boot/modules/iwlprobe.ko` for PCI 8086:7740 with subsystem 8086:0074.
Look for `iwlprobe: HW_REV=` in the boot log. The probe reports raw CSR
values. Intel's [CSR definitions](https://github.com/torvalds/linux/blob/master/drivers/net/wireless/intel/iwlwifi/iwl-csr.h)
describe the register offsets. PCI BAR sizing temporarily changes PCI
configuration and restores it. The module maps the CSRs read-only and
releases the mapping and device claim after probing.

On the development machine Linux identified an AX201 160 MHz with
revision 0x461 and RF ID 0x10a100 and loaded
`iwlwifi-bz-b0-hr-b0-100.ucode`. These are reference observations.
Without an iwl boot option the probe reads the optional image into host memory after releasing PCI
resources and logs the version and runtime section counts. This checks
structure only. It does not authenticate the firmware, upload it to the
radio or create an interface.

## Optional firmware in the root image

Set `IWL_FW_DIR` to a directory with the uncompressed Intel firmware and
its license. Use the same variable for `make live-iso` or `make run`.
The build automatically uses `src/build/iwl-fw` when present. Pass
`IWL_FW_DIR=` to omit the firmware. Example for Arch Linux with
linux-firmware-intel and zstd installed

```sh
mkdir -p src/build/iwl-fw
fw=iwlwifi-bz-b0-hr-b0-100.ucode
zstd -dc "/usr/lib/firmware/intel/iwlwifi/$fw.zst" > "src/build/iwl-fw/$fw"
pnvm=iwlwifi-bz-b0-hr-b0.pnvm
zstd -dc "/usr/lib/firmware/intel/iwlwifi/$pnvm.zst" > "src/build/iwl-fw/$pnvm"
cp /usr/share/licenses/linux-firmware-intel/LICENCE.iwlwifi_firmware src/build/iwl-fw/
make root IWL_FW_DIR=src/build/iwl-fw
```


Run the parser test against the same file with

```sh
cc -Wall -Wextra -Werror -fsanitize=address,undefined \
    src/kernel/drivers/net/iwl/firmware.c src/kernel/drivers/net/iwl/test_firmware.c \
    -o src/build/test_iwl_fw
src/build/test_iwl_fw src/build/iwl-fw/iwlwifi-bz-b0-hr-b0-100.ucode
```

`make iwl-check IWL_FW_DIR=src/build/iwl-fw` runs the probe and parser
tests, exercises the module with valid firmware under unavailable, failing and
working DMA configurations, and mounts the built root image in a host test. It reads the
firmware through the kernel driver API and compares every byte with
the local source file.

## DMA preparation

After parsing, the probe copies IML and the runtime sections to CPU-owned
DMA memory, prepares 256 RX pages, a 128-entry command ring and a v2
context, then releases all buffers. Look for `context v2 prepared and released`
in the boot log. The radio receives no addresses. This requires the kernel's identity
DMA boot contract and six contiguous allocations below 4 GiB.

The [Intel DRAM layout](https://github.com/torvalds/linux/blob/v6.16/drivers/net/wireless/intel/iwlwifi/iwl-context-info.h)
places UMAC before LMAC. The [v2 boot path](https://github.com/torvalds/linux/blob/v6.16/drivers/net/wireless/intel/iwlwifi/pcie/ctxt-info-v2.c)
also needs receive and command rings and peripheral scratch storage before
the device can use the map. The host DMA test uses the kernel allocator
with simulated physical pages and checks each allocation failure.

## Self-load diagnostic

`iwl_boot_kick` hands all six allocations to the device before publishing
the context and IML addresses. The host test uses simulated BAR0 storage
and checks that an invalid DMA handle prevents register writes. The
ALIVE test simulates the interrupt cause and completion posted by firmware.
The receive queue is published after the ALIVE interrupt cause. The log shows
`iwlprobe: firmware ALIVE <major>.<minor>` after validating the RX notification.
After ALIVE, the diagnostic submits one `ECHO_CMD` if RF kill is clear.
`iwlprobe: ECHO_CMD response verified` means the matching reply returned
the four bytes sent by the host. The DMA buffers stay reserved through shutdown.

Build `make live-iso IWL_FW_DIR=src/build/iwl-fw` and choose
**OpenSillicon Live (Intel Wi-Fi firmware test)** in Limine on the matching
laptop. On an installed system use `iwl-selfload` on the Limine kernel command
line. A regular boot runs the read-only probe. The self-load diagnostic uses polled interrupt
causes, stops DMA after the test and disables PCI bus mastering. It keeps
unconfirmed DMA allocations reserved until reboot. This diagnostic ends
before network interface setup.

## One-shot passive scan

Build `make live-iso IWL_FW_DIR=src/build/iwl-fw` with the files above.
Select **OpenSillicon Live (Intel AX201 passive scan)** or pass `iwl-scan`
on the installed kernel command line. This takes precedence over
`iwl-selfload`. Use trusted firmware on the matching BZ-HR machine.
This mode enables PCI bus mastering and records nearby network names
and BSSIDs in the kernel log.

After ALIVE, a nonzero SKU requires matching PNVM. The driver checks
the hardware type and SKU, publishes the two fragments and waits for
the PNVM notification. It sends extended initialization and PHY
configuration, waits for INIT_COMPLETE, then requests NVM_GET_INFO.
Look for `iwlprobe: NVM version=` with the antenna masks and channel count.
Only valid 2.4 and 5 GHz channels from the NVM profile are requested.
The UMAC request forces passive operation without probe requests.

A matching successful completion produces `iwlprobe: passive scan complete`
and up to 64 distinct BSSIDs with channel, available RSSI and SSID.
Non-printable and non-ASCII bytes appear as question marks.
The driver stops the controller after the scan or a failure.
Association, authentication and packet service are outside this mode.

The host tests simulate the controller, including early notifications,
RX wraparound, bad NVM, RF kill, SKU mismatch, abort and timeout.
They cannot verify reception on the physical adapter. Compare the boot
log with a known nearby access point when testing on hardware.

Firmware ABI references include Intel's
[initialization sequence](https://github.com/torvalds/linux/blob/v6.16/drivers/net/wireless/intel/iwlwifi/mld/fw.c),
[NVM formats](https://github.com/torvalds/linux/blob/v6.16/drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h),
[scan commands](https://github.com/torvalds/linux/blob/v6.16/drivers/net/wireless/intel/iwlwifi/fw/api/scan.h)
and [receive descriptors](https://github.com/torvalds/linux/blob/v6.16/drivers/net/wireless/intel/iwlwifi/fw/api/rx.h).

## Persistent station (experimental)

With firmware included, the first **OpenSillicon Live** and **Weston Live
(Intel 7d51)** entries pass `iwl-wlan` automatically. The Weston GuC polling
entry and **OpenSillicon Live (without Wi-Fi)** omit it. For a custom entry,
add `iwl-wlan` to the kernel command line. This profile takes the single CycloneTCP network
slot before wired NICs and pins the PCI and DMA resources until reboot.
Wait for `iwlprobe: wlan0 ready, radio online`. The two diagnostic modes
above still stop DMA and cannot serve interactive requests.

```sh
iw status
iw list
doas iw scan
doas iw connect "My SSID"
ifconfig
doas iw disconnect
```

Use the exact SSID from the scan. Enter the 8–63 printable ASCII character
WPA2 passphrase at the hidden terminal prompt. For an open network, use
`doas iw connect "My SSID" open`. The live image allows user 1000 to invoke
/bin/iw through doas. Read-only queries use the cached results. Disconnect
before scanning again or selecting another AP. Association starts DHCP via
the existing network service. Check the lease with ifconfig and ping the
reported gateway to test both directions. A DHCP timeout leaves the station
associated while the client continues trying.

The initial implementation uses legacy 20 MHz rates, three-address frames,
and open or WPA2-Personal CCMP-128 networks without required PMF. It skips
radar and passive-only channels. Hidden SSIDs, roaming, WPA3, enterprise
authentication and pairwise rekey are unsupported. A fatal controller or
queue error requires reboot. Record the command and register line together
with the failing iw command, omitting credentials.

The host suite requires OpenSSL development headers for the independent
WPA2 authenticator. It simulates an open association and Ethernet packet
exchange and checks the WPA2 handshake and CCMP separately. Successful
host tests do not establish firmware compatibility or a working DHCP
lease on the laptop.
