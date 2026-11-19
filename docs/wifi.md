# Wi-Fi (QCA6390, ath11k)

- QCA6390 on PCIe0, `ath11k_pci`, works at EL2 as is: enumerates `17cb:1101`, MHI -> mission mode,
  firmware 0x10121492, interface `wlp1s0`, 2.4 + 5 GHz.
- DT (`boot/nio-el2-display.dts`): rb5-style `qcom,qca6390-pmu` power sequencer with the stock cnss supplies
  (s6a aon/pmu/rfa0p95, s4a io (fixed), s5a 1.9 V, s8c 1.35 V; antenna switch l5c 1.8 V always on), wlan-en
  TLMM 20, bt-en TLMM 21 (Bluetooth shares the PMU, [bluetooth.md](bluetooth.md)); pcie0 + phy@1c06000 (l5a/l9a);
  `wifi@0` under `pcie@0`.
- Firmware ([`firmware/nio-wlan-linux`](../firmware/nio-wlan-linux/README.md)): amss/m3 from linux-firmware, `board.bin`
  = the nio's own calibration (stock modem partition `bdwlan.elf.nio.epa`; the chip reports board_id 0xff).
  linux-firmware's `board-2.bin` is set aside so ath11k falls back to the nio board data.
- Userspace: NetworkManager + wpasupplicant (usb0 and the VM interfaces unmanaged). Power save is off
  (`zz-mothership-wifi-powersave.conf`): with it the link stalled for seconds (ssh timeouts). The regulatory country
  is set in Settings > Region (mship-host writes the cfg80211 regdom module option).
- Suspend: ath11k powers down and reloads its firmware on resume; it rejoins in ~13 s.
- VMs: one native Wi-Fi handle per band
  ([mship.wifi](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.wifi-1.md),
  `mship-wifi-bridge.service`).
- Modules: some autoload candidates are blacklisted ([`rootfs/etc/modprobe.d/mothership-blacklist.conf`](../rootfs/etc/modprobe.d/mothership-blacklist.conf):
  TZ-owned crypto and bus monitors, unverified at EL2).
- Open: the Wi-Fi MAC is the `00:03:7f` default (stock takes it from persist, not from the command line).
