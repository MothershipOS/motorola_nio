# Charging and battery

**Works:** PM8150B charger and fuel gauge (patch 0010), temperature-zone charging policy, charge limit and
behaviour, low-battery power-off, battery handle for VMs.

**Not implemented:** charging above 5 V (USB PD offers only the 5 V sink PDO; no higher-voltage PD or QC), USB3 SDP
900 mA, FG profile loading (relies on the stock profile already in FG SRAM), wireless / DC-in.

Without the driver there is no power_supply at all and the SMB5 `CHARGING_ENABLE_CMD` stays 0 (DISABLE_CHARGE): the
phone runs from USB and never charges. The fuel gauge (FG gen4) keeps running with the profile stock firmware
already loaded into its SRAM.

## Driver (patch 0010)

`drivers/power/supply/qcom_pm8150b_charger.c` (`CONFIG_CHARGER_QCOM_PM8150B=m`), DT node `pmic@2/charger@1000`
(`qcom,pm8150b-charger-fg`) in `boot/nio-el2-display.dts`. Two supplies:

- `pm8150b-charger` (USB): input current from APSD (SDP 500 mA / CDP 1500 / DCP 1500) or Type-C Rp (1.5 / 3 A),
  capped at 3 A; HC mode + AICL with periodic rerun. FCC (50 mA/step) and FV (3.6 V + 10 mV/step) are set by the
  policy below.
- `battery`: MSOC, VBATT/IBATT (shadowed registers, 122.07 uV / 488.281 uA per LSB; FG positive = discharge,
  exported negated), temperature = FG SRAM word 328 read by DMA (partition map `0x4420..`, 2 bytes per word step;
  request MEM_ARB + MEM_ACCESS, poll MEM_IF_INT_RT_STS bit 3), learned capacity = word 285.

Policy every 10 s and on USBIN plug-in / APSD / ICL / charger-state IRQs, the stock mmi-temp-zones: below 0 C stop,
0-10 C 2.5 A (0.97 A above 4.2 V), 10-15 C 2.5 A, 15-45 C 4 A (3.6 A), 45-60 C 2.5 A held at 4.2 V, 60 C and up
stop, 2 C hysteresis; FV 4.45 V; iterm 150 mA; unknown temperature -> 1 A. `charge_control_start/end_threshold`
and `charge_behaviour` (inhibit-charge) work. PMIC JEITA and the safety timer stay enabled.

## Userspace

- Charge limit and behaviour: shell Settings > Battery, saved in `/etc/mothership/battery.json`; mothershipd applies
  it at start (the driver starts at 100 %). The limit is enforced by the driver's poll loop, which does not run while
  suspended, so the phone does not suspend while charging towards the limit.
- mothershipd powers the phone off at 2 % or less while discharging.
- VMs see the phone's battery through
  [mship.battery](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.battery-1.md)
  (`mship-battery.service`).

## Traps

- **Silent hard resets** (no oops, no pstore, phone gone ~10 s after starting a VM) are brownouts: check
  `/sys/class/power_supply/battery/{capacity,voltage_now}` first. On a PC port (SDP, 500 mA) with an empty battery
  any VM start resets the phone. Files written just before such a reset can end up empty: sync after writing config.
