# motorola_nio: Motorola nio (XT2125-4, SM8250 / Snapdragon 870)

Everything mothershipOS needs that is specific to this phone. 8 cores (A55 ×4, A77 ×3, A77 prime), 8 GB,
Adreno 650, 1080×2520 90 Hz panel (NT36672C, DSI), QCA6390 Wi-Fi/BT, SDX55 modem, PM8150/PM8150B/PM8150L.

## Hardware state at EL2

| Subsystem | State | Summary | Doc |
|---|---|---|---|
| Boot chain | Works | u-boot in hyp_b → FIT on boot_b → Linux 7.3 EL2/KVM → persistent root `mship-root` | [boot](docs/boot.md) |
| Display | Works | msm KMS drives the panel; fbcon; sway; DRM lease to VMs | [display](docs/display.md) |
| GPU | Works | Adreno 650, freedreno; VMs via DRM native context (no zap shader needed); secure mode not implemented | [gpu](docs/gpu.md) |
| Touch | Works | NT36672C over SPI; double tap to wake | [touch](docs/touch.md) |
| USB | Works | USB3 gadget dev link, dual role (TCPM), DisplayPort alt mode up to 4K60 with DP audio | [usb](docs/usb.md) |
| Wi-Fi | Works; broken: crash recovery | QCA6390 / ath11k_pci; per-band handles for VMs (hot-plugged); when the firmware crashes during a connection only a reboot brings it back | [wifi](docs/wifi.md) |
| Bluetooth | Works | QCA6390 over UART | [bluetooth](docs/bluetooth.md) |
| CPU / RTC / power key / suspend | Works | cpufreq (3 policies, CPU modes, temperature guard), RTC offset, s2idle | [system](docs/system.md) |
| Charging | Works | PM8150B charger + fuel gauge, charge limit | [charging](docs/charging.md) |
| Audio | Works | ADSP at EL2; speaker (AW882xx with Awinic SKT protection in the ADSP), earpiece, main/second/headset mics, headset detection; headphone playback not confirmed | [audio](docs/audio.md) |
| Camera | Works | all five sensors through CAMSS, libcamera GPU soft ISP, autofocus on the main and ultrawide cameras, cameras in VMs | [camera](docs/camera.md) |
| Video decode | Works | Venus at EL2 (no-TZ bring-up): H.264 / HEVC / VP9 / VP8 in hardware | [video](docs/video.md) |
| Modem | Works | SDX55 over PCIe/MHI: LTE registration, data, SMS, call signalling (`mship-modem`) | [mship.modem](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.modem-1.md) |
| Call audio | Not implemented | no speech path (research and plan) | [voice](docs/voice.md) |
| GNSS | Needs work | engine in the SDX55, handle `gnss:0` served by `mship-gnss` (NMEA, satellites, XTRA); no position fix verified | [gnss](docs/gnss.md) |
| Sensors | Works | SLPI at EL2, accelerometer/gyroscope/magnetometer/proximity/light served to VMs by `mship-sensors`; no SAR | [sensors](docs/sensors.md) |
| Fingerprint | Needs work | FPC1541 TA and signed Keymaster at EL2 (patch 0039); `mship-fingerprint` serves mship.fingerprint with Gatekeeper-authorized enrolment and persistent templates. Captures fire without a finger (unexplained); not verified with a finger from PixelOS. | [fingerprint](docs/fingerprint.md) |
| Standby power | Needs work | s2idle with mship.power votes; real suspend power not measured | [standby](docs/standby.md) |
| CDSP | Not implemented | not started | — |

## Layout

| Dir | What |
|---|---|
| `kernel/` | `patches/` (all the patches of this phone's kernel), `configs/nio-host.config` (its options, on top of mothershipOS `kernel/configs/common.config`), `configs/nio-host.defconfig` (resolved, for review), `dts/` (upstream-style board DTS for the ABL path), `evidence/`, `references.json` (the downstream kernel used as reference). The stock kernel they apply to is mothershipOS's [`kernel/`](https://github.com/MothershipOS/mothershipOS/tree/main/kernel). `cargo xtask host-kernel` builds it (target/host-kernel); `cargo xtask abl-dtb` the ABL-path board DTB |
| `boot/` | FIT inputs: `nio-el2-display.dts` (the board DT, on top of `nio-el2.dts`), `initramfs.json` (early firmware, pinned); u-boot: `nio-hyp-ufs.dts`, `nio-uboot-local.patch`, `UPSTREAM-COMMIT`, `u-boot-src/` (untracked). `cargo xtask boot-image` builds the FIT (target/boot/nio-el2.itb), `mship-dev deploy` installs it. Untracked: `u-boot-hyp.padded.img` (what hyp_b holds) and the recovery FIT `nio-el2-known-good.itb` (the last FIT verified on the phone) |
| `firmware/` | firmware extracted from the stock partitions (untracked blobs; READMEs and SHA256SUMS tracked) |
| `handles.json` | what provides each of mothershipOS's handles on this phone |
| `handle-results.json` | what the handle tests found on this phone (`mship-dev handles`) |
| `port.json` | what mothershipOS's build needs to know ([ports](https://github.com/MothershipOS/mothershipOS/blob/main/docs/ports.md)) |
| `rootfs/` | phone-specific files for the host root, shipped by `cargo xtask dist`: `etc/mothership/device.json` (panel refresh/density/scale/cutout, the assist key as home key, boot_b, DisplayPort audio, the modem's files), the device services' configs, modprobe/modules-load, UCM, WirePlumber, the power key re-arm workaround (`usr/local/lib/mothership/pwrkey-rearm` + its unit) |
| `yocto/` | the Yocto images ([README](https://github.com/MothershipOS/mothershipOS/blob/main/yocto/README.md)): `meta-nio/` (the machine layer), `firmware.json` (the root's firmware, pinned) |
| `unbrick/` | EDL recovery kit (`mship-dev edl`: Sahara + Firehose; `hyp-b.sh`: this phone's hyp partitions) |
| `tools/` | `uart/`: the debug UART ([README](tools/uart/README.md)) and the live log of `mship-dev uart` and `mship-dev sh` |
| `hardware/` | 3D model of a mounting plate |
| `archive/` | prototypes and the QHEE analysis, not part of the build ([README](archive/README.md)) |
| `docs/` | one current-state reference per subsystem |

This repository is the `devices/nio` submodule of [mothershipOS](https://github.com/MothershipOS/mothershipOS). In the mothershipOS root
(`../..`), `./build nio-uboot` makes the phone's images; `cargo xtask` builds this port by default (`MSHIP_PORT=nio`)
into `target/`. `nio-el2` can't be built: there is no EL2 stage for the SM8250, and the phone doesn't need one.

Rules for working on the phone (approval for flashing, slot A fallback, things that reset the SoC):
[dev-workflow.md](https://github.com/MothershipOS/mothershipOS/blob/main/docs/dev-workflow.md).
