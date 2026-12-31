# RTL8723BE station on x86_64

Experimental user-space service for PCI **10ec:b723**. Disabled by default.
The register model runs on a host. No physical card has been tested.

The existing PCI service assigns the MSI on reservation and returns it through
PCI_ILR. This service requires MSI, maps BAR2 and uses coherent DMA below 4 GiB.
It presents wlan0 through libnetdriver. The MLME and WPA2 state machine are
compiled from ../wcn. The driver handles data sequence numbers and software
CCMP-128 because the Realtek path has no WCN data offload.

## Build and run manually

After the usual amd64 toolchain, headers, libraries and services are built,
run from the repository root. The usual amd64 build list omits libcrypto.

```sh
MACHINE=amd64 bash port/build-dirs.sh crypto/external/apache2/openssl/lib/libcrypto
sh port/test/rtl8723be/target.sh
```

The target test runs `MACHINE=amd64 bash port/build-dirs.sh minix/drivers/net/rtl8723be`.
It checks the installed static ELF64 executable with the cross-toolchain,
checks the link for undefined symbols and compares the installed privilege
file with the source. This step requires the target libraries, including
libcrypt, libcrypto, libnetdriver and libsys.

The service and its privileges go to /service/rtl8723be and
/etc/system.conf.d/rtl8723be in DESTDIR. For recursive network driver builds
the opt-in is MKRTL8723BE=yes. No boot script or default image list includes
this driver. On the test machine provide these files, the firmware below,
the PCI server and lwIP. WPA2 needs a seeded /dev/random.

* `wifitest [seconds]` does the first run: it starts the service listening,
  prints every network heard once and stops it. A card that is refused says
  at which step, with the value read there. On the ramdisk it is there, with
  the service and the firmware, when the image is made with
  `RAMDISK_WIFI=DIR bash releasetools/amd64_ramimage.sh -b`; DIR holds
  rtl8723befw_36.bin and LICENCE.rtlwifi-firmware.txt.
* Run `minix-service up /service/rtl8723be` for passive scanning only.
  Results go to the service console with channel, estimated RSSI, security
  and printable SSID. No profile is read. Stop with
  `minix-service down rtl8723be` before changing modes.
* To associate, create /etc/rtl8723be.conf locally as a root-owned regular
  file with mode 0600. Line one is the SSID (1–32 bytes). Line two is the
  WPA2 passphrase (8–63 printable ASCII characters) or 64 hex PSK digits.
  End both lines with LF. A deliberately empty second line selects open
  networks only. Never put the profile in a build tree or a command line.
* Run `minix-service up /service/rtl8723be -args 'join=1'`. The driver
  scans and tries the strongest matching BSS. A protected profile never
  selects an open BSS. The Ethernet port opens after association for open
  networks or after M4 is queued and keys installed for WPA2. Configure IP
  through the normal lwIP tools. Restart the service to change profiles.

## Firmware and terms

Install the unmodified [linux-firmware image](https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main/rtlwifi/rtl8723befw_36.bin)
as /etc/firmware/rtl8723befw_36.bin. The service checks the entire file before
reserving PCI. Version 36 is 31,762 bytes, SHA-256
`adba42ade555a5e4383373b76706443f27bf0f006fbc296a640c7155192febf2`.
The little-endian signature is 0x5301. FreeBSD compares the high 12 bits
(0x530). The 32-byte header declares 31,730 payload bytes.

[WHENCE](https://gitlab.com/kernel-firmware/linux-firmware/-/blob/main/WHENCE)
points to [Realtek's license](https://gitlab.com/kernel-firmware/linux-firmware/-/blob/main/LICENSES/LICENCE.rtlwifi-firmware.txt).
It permits binary use and redistribution without modification. If shipping
the image, include the full vendor notice and disclaimer. Do not use Realtek
or supplier names for endorsement without prior written permission. Reverse
engineering, decompilation and disassembly are prohibited. The patent grant
is limited to the software alone or combined with an OS under an OSI-approved
license and does not cover hardware. No image is redistributed here.
See [NOTICE](NOTICE) for code provenance and license notices.

## Calibration and Bluetooth

Startup runs LC and IQ calibration before enabling the MAC. The driver
brackets IQK with firmware notifications, pauses traffic, saves the RF,
baseband and antenna state and runs path A TX, reference TX and RX shots.
Two complete results out of three must agree within five counts on each
component. The calibration restores temporary settings before applying the
correction matrix. A failed calibration or mailbox timeout stops startup.
One exception: when the measurements do not agree and the service only
listens (no `join=1`), it goes on with the factory defaults and says so.
The way to the antenna named by the eFuse is measured first, the other one
when that fails.

The eFuse BT option byte supplies the calibration path and antenna polarity.
An erased byte prevents startup. The driver configures both TRx masks,
informs the firmware of antenna inversion, disables power-save TDMA and then
takes the antenna for Wi-Fi alone (`rtl_antenna()`): the switch in a fixed
position, the Bluetooth grant forced low. Shutdown returns the grant to
Bluetooth even if the firmware mailbox stalls. The policy is static. Firmware reports are kept out of the station path. There is no
Bluetooth host stack or profile-specific scheduling in this service.

The eFuse may name the wrong antenna, so the first two rounds of the scan
listen once on each, and the one that heard more frames stays. Nothing is
joined before that. After each of these rounds the service prints what it
would be asked next:

* `antenna main: N frames; air: cck OK bad false, ofdm OK bad false, dropped`:
  the MAC's own counters. Frames in the air and none in the ring is a DMA
  fault; only false alarms is a receiver out of tune; all zeroes is a deaf one.
* `ring F/R`: descriptors completed, and those from the firmware; `events`:
  every interrupt cause seen; `bb`: the baseband's false alarm counters
  (0xcf0, 0xda0, 0xa60); `switch`: 0x948 and 0x764; `rf`: 0x18 and 0xb0.
* `calibration main: stage S, X Y STATUS`, when it failed: the last shot on
  that way (stage 1 TX, 2 RX reference, 3 RX).

## Verification and limits

```sh
sh port/test/rtl8723be/run.sh
sh port/test/rtl8723be/run.sh /absolute/path/to/rtl8723befw_36.bin
sh port/test/rtl8723be/objects.sh
sh port/test/wcn/run-mlme.sh
sh port/test/wcn/run-wpa.sh
```

The first two use a host C compiler with ASan/UBSan and OpenSSL 3 development
headers. The default fixture has a synthetic payload. The optional file also
exercises the SHA-256 check. The model emulates eFuse, register side effects,
firmware page writes and completion flags, LLT, descriptor ownership and W1C
interrupts. It checks IQK triggers, signed corrections, retries, outliers,
restoration on failure, both antenna routes, the H2C command sequence and
timeouts, and return of the Bluetooth grant. It drives an AP through the
DMA buffers and checks clear and protected traffic, replay, authentication
failures, rekey and timeouts.
The object check uses GCC, Perl and make on x86_64 with tree headers.

The model does not execute the 8051, deliver real MSI, exercise the MINIX
runtime or measure RF emissions. The first run on a card
(2026-12-31, HP 22C6) passed power-on, eFuse, firmware and mailboxes; IQK did
not agree and nothing was heard. The antenna grant, the synthesizer bits of
RF 0x18 and the order of bus mastering were corrected after it and wait for
the next run. Hardware validation is still needed for antenna routing, calibration, DMA timing and interoperability.
Test on an isolated bench with local regulatory approval. Check simultaneous
Wi-Fi and Bluetooth traffic on each board variant, including scan, association,
sustained data, shutdown and restart.

Only factory channel plans 00, 20, 21, 22 and 26 (hex, ignoring the hardware
selection bit) are accepted. The driver restricts all of them to channels
1–11 at 20 MHz. Unknown plans and invalid eFuse data fail startup.
All path A TX gain indices are set to the hardware minimum. There is no
region or power override. Rates are fixed at 1 or 6 Mbps. No HT, aggregation,
PMF, enterprise authentication or WPA3. A stuck TX queue stops the radio to
prevent frames from crossing associations. Restart manually after a fault.
