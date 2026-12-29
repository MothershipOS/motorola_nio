# Boot chain: u-boot as the hypervisor, Linux at EL2, persistent root

**Works:** u-boot in hyp_b at EL2, the FIT from boot_b, Linux 7.3 at EL2 with KVM (VHE), mship-init with a boot
counter and RAM-host fallback, the persistent root `mship-root`, FIT install from the running phone, EDL recovery.
Boot to the shell: ~17 s (kernel 7.4 s, userspace 9.3 s); mothershipd is up at ~13 s, before the shell. The panel
is up at ~6 s (the display's whole supplier chain is built in: USB-C port manager, its VBUS regulator, the DP
hot-plug bridge) and shows the mothershipOS boot logo until the compositor starts ([display.md](display.md)).

**Needs work:** the DSI PLL fails to lock on the first probe (~4.7 s); the next one succeeds.

```
PBL -> XBL -> TZ -> hyp_b = u-boot (EL2) -> FIT from boot_b -> Linux 7.3 at EL2 (KVM, VHE)
     -> initramfs (mship-init) -> switch_root to mship-root (systemd)
```

QHEE (Qualcomm's hypervisor) and ABL/UEFI never run on slot B: XBL loads u-boot as the hyp image, TZ enters it
at EL2, and nothing demotes it. Slot A is untouched stock Android and the fallback. Secure boot is not enforced
on this unit. Rules for working on the phone (flashing approval, recovery) are in
[dev-workflow.md](https://github.com/MothershipOS/mothershipOS/blob/main/docs/dev-workflow.md).

## Partitions (UFS, 4 KiB sectors)

| Partition | Where | Content |
|---|---|---|
| `hyp_b` | LUN5, LBA 1184, 2048 sectors (8 MiB) | u-boot as an MBN hyp image |
| `boot_b` | LUN5, LBA 137440, 24576 sectors (96 MiB) | the FIT (`cargo xtask boot-image`) |
| `mship-root` | sde25, 8 GiB, ext4 `LABEL=mship-root` | host root (Ubuntu 26.04 base + systemd), `/` |
| `mship-data` | sde27, 101 GiB, ext4 `LABEL=mship-data` | `/var/lib/mothership` (VMs, settings, swap file) |

`mship-root` (8 GiB) takes the place of the stock `super` partition (there is no `super` partition); `mship-data` is the
stock userdata partition (GPT label still `userdata`), grown.
The stock `super` contents (system, vendor) are not on the phone. A stock super image is readable with
[`lpdump.py`](../archive/prototypes/backup/lpdump.py) (parses the LP metadata), then `losetup -r -o <offset>` +
`mount -o ro,noload`.

## u-boot (hyp_b)

- Source: upstream u-boot at `boot/UPSTREAM-COMMIT` (clone in `boot/u-boot-src/`, untracked), `qcom_defconfig
  qcom-phone.config`, plus `CONFIG_ARMV8_SWITCH_TO_EL1=n` (Linux enters at EL2) and `CONFIG_QCOM_HYP_SMMU=y`.
  SM8250 clocks and pinctrl are upstream.
- Local changes in [`boot/nio-uboot-local.patch`](../boot/nio-uboot-local.patch):
  - `board.c`: at EL2 TZ passes no DTB, so u-boot uses its built-in control DTB (the default one is
    `sdm845-db845c`, the wrong SoC). Built in with `EXT_DTB=`: `boot/nio-hyp-ufs.dts`. Its `/memory` holds the real ranges, since no ABL fills them in:
    `0x80000000+0x3b800000`, `0xc0000000+0xc0000000`, `0x180000000+0x100000000`.
  - `qcom-phone.env`: `bootcmd` runs `ufs init; scsi scan`, finds `boot_b` on a SCSI device, `scsi read` to
    `0x90000000` and `bootm`. `bootargs`: `console=ttyMSM0,115200n8 earlycon=qcom_geni,0x00a90000 root=/dev/ram0
    rdinit=/init rw ignore_loglevel`. They are baked into hyp_b, so the kernel adds the rest itself (patch 0005,
    `CMDLINE_EXTEND`, see [display.md](display.md)).
  - `mkmbn.py`: an `sm8250` hyp entry (load/entry `0x80040000`, MBN v6, sw_id `0x15` = hyp), matching stock QHEE.
  - `arch_preboot_os()`: tells TZ where the QSEE secure-app region is (stock `0x82400000 + 0x3a00000`), as stock
    ABL does, so runtime Trusted Apps can start ([fingerprint.md](fingerprint.md)). `qsee_notify=0` in the env skips it.
- u-boot's env is compiled in (ENV_IS_NOWHERE): any u-boot change is an EDL reflash.
- Flashing hyp_b: fastboot refuses a non-stock hyp ("Preflash validation failed"); write it over EDL:
  `LOADER=prog_firehose_ddr_SM8250.elf unbrick/hyp-b.sh flash <padded mbn> --commit` (`mship-dev edl --program 5 1184
  2048 ... --commit`). The digest is read back. The image hyp_b holds is kept as `boot/u-boot-hyp.padded.img`
  (untracked); keep only that one. Stock hyp back: `unbrick/hyp-b.sh restore <stock hyp_b.img> --commit`.
- A good boot on the UART: `QHEE Image Loaded` (~1.5 MB, our u-boot), no `UEFI Start` / `Exit EBS`, then the
  u-boot banner (`Model: ... Motorola nio`, `DRAM: 8 GiB`), `==EL2-UBOOT: booting Linux FIT from UFS boot_b==`,
  `CPU: All CPU(s) started at EL2`, `kvm [1]: VHE mode initialized successfully`.

## The FIT (boot_b)

- mothershipOS's [`boot.its`](https://github.com/MothershipOS/mothershipOS/blob/main/yocto/meta-mothership/recipes-bsp/boot-image/files/boot.its),
  the same for every device: kernel load/entry `0xa0000000`, fdt `0xa4000000`, ramdisk
  `0xa4200000`, all in free DRAM (`0x9e400000-0xaef9b800`).
- **Never put FIT load addresses inside a `no-map` reserved range of the DT** (e.g. `0x80b00000-0x85e00000`,
  TZ/QTEE, XPU-protected, or `memory@87800000`): the copy stalls the bus, the watchdog fires and the phone ends in
  EDL. Check the DT before choosing addresses.
- `./build nio-uboot` makes it with the phone's images. For the dev loop, in the mothershipOS root (see [xtask/src/boot.rs](https://github.com/MothershipOS/mothershipOS/blob/main/xtask/src/boot.rs)):
  - `cargo xtask host-kernel`: pristine 7.3 LTS (mothershipOS `kernel/sources.lock.json`) + this port's
    [`kernel/patches`](../kernel/patches/), the arm64 defconfig trimmed to Qualcomm plus mothershipOS `kernel/configs/common.config` and
    [`kernel/configs/nio-host.config`](../kernel/configs/nio-host.config); zstd-compressed modules. Our own drivers
    are patches (Kconfig, config options); the nio builds no modules outside the tree (`port.json` `kernel.modules`).
  - `cargo xtask initramfs`: `/init` = mship-init (static), busybox, the firmware needed before the root is mounted
    ([`boot/initramfs.json`](../boot/initramfs.json), pinned by SHA-256) and the kernel's modules.
  - `cargo xtask boot-image`: kernel + `boot/nio-el2-display.dts` (the board DT, layered on `nio-el2.dts`) + initramfs ->
    `target/boot/nio-el2.itb`. The Bluetooth address is substituted from `boot/bd-address` (untracked).
- Install from the running phone, no EDL: `mship-dev deploy [itb] [--no-reboot]` (PC side: serves the FIT over
  the dev link, the phone's shell writes boot_b, reads it back, compares) or `mship-system boot-image <itb>
  [--reboot]` on the phone.
- If a FIT does not boot, the phone drops to EDL: write the known-good FIT back with
  `mship-dev edl --loader <firehose> --program 5 137440 24576 boot/nio-el2-known-good.itb --commit`
  (untracked; replace it with a FIT once that FIT has run on the phone, never keep older ones). EDL kit:
  [`unbrick/`](../unbrick/).
- **Kernel and modules travel together.** The modules are in the FIT's initramfs; mship-init mounts them (tmpfs,
  read-only) on the root's `/usr/lib/modules/<release>` before switching root (`MODULES <release> (from the boot
  image)` in the kernel log). The root disk's directory is only a mount point, so nothing on mship-root can go
  stale.

## Initramfs: mship-init

[mship-init](https://github.com/MothershipOS/mothershipOS/blob/main/crates/mship-init/src/main.rs) runs as PID 1:

1. Mounts, then the dev link: USB gadget `m` (NCM 10.42.0.2/24, gateway 10.42.0.1, plus an ACM serial shell) and
   busybox telnetd on :2323.
2. The root: the partition named `mship-root`, mounted read-only, with a boot counter in
   `/var/lib/mship-boot/attempts`. `mship-boot-ok.service` (`mship-system boot-ok`) resets it after multi-user.
   After 3 unfinished boots, or with `mship.ram` on the command line, it stays in the RAM host; otherwise
   `switch_root` to systemd.
3. The RAM host: a root shell on the UART (uart12), after a KVM report.

Diagnostics in the RAM host: `mship-init kvm` (KVM API version, VM creation), `mship-init reboot [MODE]`.

## Host root

Ubuntu 26.04 base with systemd. `systemd-networkd` keeps usb0 at 10.42.0.2, `ssh root@10.42.0.2` (key auth),
`mship-telnet.service` keeps telnet :2323 for `mship-dev sh`. The mothershipOS userspace comes from the release
tarball (`mship-system install`, see dev-workflow.md). The clock comes from the RTC plus a saved offset
([system.md](system.md)).

## Notes

- KVM runs in VHE mode. The DT has no GICV region, so there is no GICv2 emulation; guests use GICv3.
- The UART (uart12 @ `0xa90000`, 115200 8N1) shows XBL, u-boot and Linux: [tools/uart](../tools/uart/README.md).
- ABL path (EL1: ABL boots u-boot as a "kernel"; only for u-boot bring-up): boot image v2 with an **empty** cmdline
  (a non-empty one trips ABL's SafeString assert). On that path u-boot's early debug UART prints nothing after
  ExitBootServices; bisect with `reset_cpu()` and watch for the clean reset instead.
- Backups of the stock partitions (both slots, GPT, hyp) are on the NAS (`<nas>:<backups>/mothershipOS-backups/`,
  see dev-workflow.md); the EDL recovery set is in `unbrick/images/` (local).
