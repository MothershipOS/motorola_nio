# Bluetooth (QCA6390 over UART)

**Works:** hci0 (BT 5.2, BR/EDR + LE), bluez, the shell's Settings > Bluetooth, VM handle (mship.bt).

**Not implemented:** passkey entry UI, BT wake from suspend. Bluetooth audio on the host is not validated.

## Hardware and driver

- The QCA6390 BT core is on QUP0 SE6 UART (serial@998000 = ttyHS1, gpio16-19; stock `qcom,qup_uart@998000` +
  `bt_qca6390`).
- DT (`boot/nio-el2-display.dts`): geniqup@9c0000 with `firmware-name` qupv3fw.elf (it has the UART protocol
  segment), per-pin config (cts bus-hold, rts/tx no bias, rx pull-up), alias serial1, child `qcom,qca6390-bt` on
  the qca6390-pmu LDOs (bt-en TLMM 21, shared with [Wi-Fi](wifi.md)).
- **`local-bd-address` must be set**, or hci0 stays "unconfigured: missing public-address". It is the phone's own
  address (stock `androidboot.btmacaddr`), so it is not in git: put it in `boot/bd-address` (`00:11:22:33:44:55`)
  and `cargo xtask fit` writes it into the DT.
- hci_qca: ROME/QCA6390, SoC 0x400a0200, ROM 0x200. Firmware = stock bluetooth_a `/image/htbtfw20.tlv` + `htnv20.bin`
  (`firmware/nio-bt`; the linux-firmware pair is kept as `*.linux-firmware`).
- Modules: UHID (BLE HID / HOGP, in modules-load.d), BT_RFCOMM (+TTY), BT_BNEP.

## Userspace

- bluez (`bluetooth.service`); the shell's Settings > Bluetooth (power, visible, scan, pair with a just-works agent,
  connect/disconnect/forget) through mothershipd.
- VMs: [mship.bt](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.bt-1.md)
  (`mship-bt-bridge.service`). The handle is hot-pluggable: it can be lent to and taken from a running VM, and the
  service may start late or restart.
