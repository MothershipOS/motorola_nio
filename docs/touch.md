# Touchscreen (NT36672C over SPI)

**Works:** multitouch (10 fingers, pressure) on the host and in VMs (mship.touch), double tap to wake (host and
PixelOS).

Novatek NT36672C TDDI touch, 0-flash: its firmware must be written to SRAM over SPI after every panel power-on.

## Hardware

- Stock: `novatek,NVT-ts-spi` on spi@a94000 (QUP1 SE5 = spi13), pins gpio36-39 function qup13 drive 6, 9.6 MHz,
  IRQ gpio24 rising. The reset gpio50 is never driven: TDDI shares the panel's reset.
- Firmware: vendor_a `/firmware/novatek_ts_fw.bin`, kept in `firmware/nio-touch/` (with the MP bin/csv and the stock
  `nova_0flash_mmi.ko` for reference), installed as `novatek/nt36672c-tianma-nio.bin` (initramfs and mship-root).
  Stock driver source: MotorolaMobilityLLC/motorola-kernel-modules, branch android-11-release-rrn,
  `drivers/input/touchscreen/nova_0flash_mmi` (GPL).
- QUP SE13 comes up with protocol INVALID in this chain (XBL does not load its SE firmware). The 6.18 geni driver
  loads it itself: geniqup@ac0000 `firmware-name = "qcom/sm8250/nio/qupv3fw.elf"`, a raw dump of the `qupfw`
  partition (same on a/b), in `firmware/nio-qup/`, the initramfs and mship-root.

## Driver (patch 0006)

`drivers/input/touchscreen/novatek-nt36xxx-spi.c` (`TOUCHSCREEN_NOVATEK_NT36XXX_SPI`), a drm_panel follower
(`panel = <&nio_panel>` in `boot/nio-el2-display.dts`):

- On panel prepared (in a work item): eng reset, chip trim check (`0x3f004` -> `0c xx xx 72 66 03` = NT36672C,
  NT36675 memory map), bootloader reset, write the ILM/DLM/info/overlay partitions (63 KiB SPI chunks), program the
  BLD hardware-CRC banks, enable CRC, BOOT_RDY, wait for reset state `0xA0` then `0xA1`, read the firmware info.
  Download takes ~100 ms. Firmware ver 10, 16x36 sensors, 1080x2520.
- IRQ: 65-byte point packet (10 x 6 + force + checksum), MT type B, 10 fingers, pressure 1-1000.
- sway sees it as `type:touch` (`map_to_output DSI-1`). VMs get it through
  [mship.touch](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.touch-1.md); the handle
  is hot-pluggable (lent to and taken from a running VM).

## Double tap to wake

As stock (nova_0flash_mmi + the panel's `qcom,tp_state_check_enable`), interrupt-driven, no polling on the host:

- Panel off with `wakeup_gesture` set (sysfs on spi13.0, default 1): the touch driver (runs before the panel's
  unprepare) writes host command `0x13` (EVENT_MAP_HOST_CMD): the firmware scans at its low gesture rate and
  interrupts only on a gesture. It keeps gpio24 enabled and armed with `enable_irq_wake()`, and asks the panel to
  stay powered (`nt36672c_nio_keep_powered()`, `include/drm/panel-tianma-nt36672c-nio.h`, patch 0004): the panel then
  only sends display off + sleep in, its supplies (vddio, LCDB VSP/VSN) stay on and the shared reset stays released.
  TDDI: resetting or unpowering the panel stops touch.
- A double tap gives one interrupt with packet `7f 01 0f ...` (gesture id 15 = `d[0] >> 3`; data protocol 30 is
  also handled) -> KEY_WAKEUP on its own input device "Novatek NT36672C Wake Gesture". Not KEY_POWER as stock: that
  would turn an awake screen off. The touchscreen device stays a pure touchscreen.
- Panel on: the IRQ is disarmed, the panel's normal reset + init runs (no regulator enables: still on) and the
  firmware is downloaded again (as stock). A firmware watchdog reload while off re-enters gesture mode.
- `wakeup_gesture` 0: deep power-off (panel and touch unpowered).
- VMs: mship-inputd treats the gesture device like the power key (grabbed and forwarded while a VM has the
  display); crosvm's virtio keyboard needs KEY_WAKEUP in its key bitmap (`host/gpu/patches/crosvm/0011`).
  PixelOS logs `Waking up from Asleep (reason=WAKE_REASON_WAKE_KEY)`.

## Traps

- The controller ignores taps until it is in gesture mode; the host command byte reads `00` once the firmware has
  taken `0x13`.
- An oops inside a system-workqueue item wedges that CPU's worker pool, which stalls UFS runtime PM and so all
  block I/O (mount and dd stuck in D). Offlining that CPU (`echo 0 > /sys/devices/system/cpu/cpuN/online`, N from
  the oops) unbinds the pool and unsticks it.
