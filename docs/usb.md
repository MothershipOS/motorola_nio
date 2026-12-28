# USB / Type-C

**Works:** USB3 SuperSpeed gadget (the dev link), dual role under TCPM, host mode with automatic role swap,
DisplayPort alt mode up to 3840x2160@60 with the monitor's hub, DP audio, USB devices for VMs (mship.usb).

**Broken:** a monitor attached while the phone boots: PD fails (TCPM's two hard resets go unanswered), no alt
mode; a physical replug fixes it.

**Not implemented:** NB7VPQ904M EQ/gain tuning (power-on defaults); charging above 5 V ([charging.md](charging.md)).

**Not supported (hardware):** Thunderbolt / USB4. SM8250 has no Thunderbolt controller, so a Thunderbolt-only
dock (one whose alternate modes list only SVID `0x8087`, no DisplayPort `0xff01`) gives no video and only its
USB 2.0 devices; it presents a USB Billboard device (class `0x11`, kept on the host by mship-usb). Docks and
monitors with DisplayPort alt mode work.

The USB-C port is dual role: the dev link to the PC as a USB3 gadget, and host mode with DisplayPort alt mode
for monitors and docks. Everything below is in `boot/nio-el2-display.dts` ("USB-C" section) unless noted.

## USB3 (dwc3 + QMP combo PHY)

- QMP USB3/DP combo PHY supplies: vdda-phy = L9A 1.2 V, vdda-pll = L18A 0.912 V (stock ssphy core = pm8150_l9,
  vdd = pm8150_l18).
- **The base DT (`nio-el2.dts`) sets `qcom,select-utmi-as-pipe-clk` on the dwc3 glue; it must be deleted here.**
  With it the DWC3 PIPE side runs from UTMI and SuperSpeed never starts (GDBGLTSSM frozen).
- Redriver: ON Semi NB7VPQ904M at i2c15 `0x1a` (retimer + orientation switch), enabled by TLMM gpio12
  (gpio-hog, output high). `GEN_DEV_SET` reads `0xfb` after enable (on, 4 channels, USB mode), so USB needs no I2C
  init. The Diodes `0x52` variant and fsa4480 `0x42` don't answer. i2c15 + the QUP2 wrapper are enabled with the
  QUP firmware from `qupv3fw.elf` ([touch.md](touch.md)).
- **The NB7VPQ904M driver needs a vcc supply** (`devm_regulator_get_optional` -> -ENODEV, the probe fails silently,
  then TCPM and DP stay deferred). The rail isn't modelled; the chip is powered from boot, so a software-only fixed
  1.8 V regulator (`nb7_vcc`) satisfies it.
- Result: `current_speed` super-speed, the PC sees cdc_ncm at 5000M; NCM phone -> PC ~118 MiB/s.
- Dev link gadget `m` (NCM 10.42.0.2 + ACM) is set up by mship-init ([boot.md](boot.md)).

## Type-C, PD, roles (TCPM)

- The PM8150B Type-C/PD block (`typec@1500`, both register blocks) runs under TCPM (`qcom_pmic_tcpm`). Patch 0007
  (`qcom-pmic-cc-orientation`, orientation only, CC/PD left in PMIC hardware mode) is in the series but not used by
  the DT.
- usb-c-connector: power role dual, try-power-role sink, data role dual; source PDO 5 V/0.9 A, sink PDO 5 V/3 A
  (numeric PDOs: the DTS goes through dtc without cpp); DP alt mode SVID `0xff01`, VDO `0x1c46` (as qrb5165-rb5).
- Graph (as rb5): connector HS - dwc3 port@0; connector SS - NB7VPQ904M port@0, retimer port@1 - QMP PHY port@0;
  connector SBU - retimer port@2; DP controller (`ae90000`) - PHY port@2. dwc3 `dr_mode` otg + usb-role-switch,
  default role peripheral. VBUS regulator 0.5-1.5 A.
- udev rules from mothershipOS (`mship-system`): `gadget-rebind` binds the dev link gadget again when the dwc3
  re-registers its UDC (it disappears while the port is a host), so the PC link comes back by itself;
  `typec-host` asks a PD partner that left the phone as the device for the host role (as the device the phone
  never enters a monitor's alt modes). Manual: `echo host > /sys/class/typec/port0/data_role`.
- VMs get USB devices through [mship.usb](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.usb-1.md);
  devices are hot-pluggable (lent to and taken from a running VM).
- Boot-time PD failure: the qcom TCPM driver's `set_cc(TYPEC_CC_OPEN)` doesn't open CC, so tcpm_init's PORT_RESET
  is no real disconnect. TYPEC_DISABLE_CMD does disconnect, but the monitor then does not present Rp again until
  replugged, so it is not used.

## DisplayPort alt mode

- Alt mode is entered by itself with a USB-C monitor with a hub: DP-1 offers 3840x2160 / 2560x1440 / 1920x1080,
  the monitor's hub enumerates on the phone.
- 4-lane DP (pin assignment C/E, 4K60): `mode-switch` on the PHY, DP `data-lanes <0 1 2 3>`. The PHY then powers its
  USB3 half off and the dwc3 loses its PIPE clock (even a USB 2.0 hub stops enumerating). Patch 0017: the QMP combo
  PHY notifies the dwc3-qcom glue, which switches to the UTMI clock and restarts its role, and back when USB3
  returns. 3840x2160@60 runs with the hub and a USB receiver enumerating.
- Leasing DP-1 while the panel is leased needs mothershipOS's wlroots patch (a leased CRTC stays with its lessee,
  [display.md](display.md)). Panel/DP mixer allocation: patch 0018.
- DP audio: the sound card's `dp-link` (Q6 AFE `DISPLAY_PORT_RX` -> the DP controller as codec, as
  qcm6490-fairphone-fp5), front end MultiMedia2 (`hw:0,1`, route `DISPLAY_PORT_RX Audio Mixer MultiMedia2`).
  Patch 0019: in 6.18 the DP driver turns its audio engine on in the codec prepare, after Q6 has tried to start the
  port (`AFE enable for port 0x6020 failed -110`, then DSP error 9 until the card is reloaded). Plays only while the
  DP link is up (monitor leased and lit).
