# Wi-Fi (QCA6390, ath11k)

**Works:** QCA6390 on PCIe0 with `ath11k_pci` at EL2, 2.4 + 5 GHz, NetworkManager on the host, one native Wi-Fi
handle per band for VMs, suspend/resume (the PCIe controller is off in suspend: docs/standby.md).
**Broken:** a second station of the phone: the firmware crashes adding its peer ("Failed to add peer ... for VDEV"),
on the AP the other station is on and on another AP alike. mship-wifi-bridge therefore holds the host's station
disconnected while VMs use Wi-Fi (the host has no Wi-Fi of its own meanwhile). Some BSSes don't answer this phone at
all (one 5 GHz AP times out for the host too); the bridge skips those for the VM.
Recovery from a firmware crash. The QCA6390 firmware can crash during a connection: "Failed to add peer",
then "firmware crashed: MHI_CB_EE_RDDM". ath11k does not recover it, and `modprobe -r ath11k_pci; modprobe ath11k_pci` does not bring the
firmware back (it stops after "qca6390 hw2.0"). A reboot is needed; until then neither the host nor a VM has Wi-Fi.

**Needs work:** the Wi-Fi MAC is the `00:03:7f` default (stock takes it from persist, not from the command line).
Power save is off (link stalls with it on).

## Hardware and driver

- `ath11k_pci` as is: enumerates `17cb:1101`, MHI -> mission mode, firmware 0x10121492, interface `wlp1s0`.
- DT (`boot/nio-el2-display.dts`): rb5-style `qcom,qca6390-pmu` power sequencer with the stock cnss supplies
  (s6a aon/pmu/rfa0p95, s4a io (fixed), s5a 1.9 V, s8c 1.35 V; antenna switch l5c 1.8 V always on), wlan-en
  TLMM 20, bt-en TLMM 21 (Bluetooth shares the PMU, [bluetooth.md](bluetooth.md)); pcie0 + phy@1c06000 (l5a/l9a);
  `wifi@0` under `pcie@0`.
- Firmware ([`firmware/nio-wlan-linux`](../firmware/nio-wlan-linux/README.md)): amss/m3 from linux-firmware, `board.bin`
  = the nio's own calibration (stock modem partition `bdwlan.elf.nio.epa`; the chip reports board_id 0xff).
  linux-firmware's `board-2.bin` must stay set aside so ath11k falls back to the nio board data.
- Modules: some autoload candidates are blacklisted ([`rootfs/etc/modprobe.d/mothership-blacklist.conf`](../rootfs/etc/modprobe.d/mothership-blacklist.conf):
  TZ-owned crypto and bus monitors, unverified at EL2).

## Userspace

- NetworkManager + wpasupplicant (usb0 and the VM interfaces unmanaged).
- Power save stays off (`zz-mothership-wifi-powersave.conf`): with it the link stalls for seconds (ssh timeouts).
- The regulatory country is set in Settings > Region (mship-host writes the cfg80211 regdom module option).
- Suspend: ath11k powers down and reloads its firmware on resume; it rejoins in ~13 s.

## VMs

One native Wi-Fi handle per band
([mship.wifi](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.wifi-1.md),
`mship-wifi-bridge.service`). Handles are hot-pluggable: they can be lent to and taken from a running VM, and the
service may start late or restart.
