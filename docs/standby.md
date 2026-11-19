# Standby power

What draws power while the phone idles, what is implemented to lower it, and what is still open. Numbers come from
one measurement sweep (2026-10-13..15); suspend policy has changed since (mship.power 1.0, 2026-10-25).

## Implemented

- **Suspend policy** is in `mothershipd` (mothershipOS `crates/mothershipd/src/power.rs`), contract
  [mship.power-1.md](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.power-1.md).
  mothershipOS and every running VM vote. The phone suspends (suspend-to-idle; `s2idle` is the only state the kernel
  offers) after the screen has been off for the sleep delay, and only when every vote allows it. The host's own vote
  holds the phone awake for: screen on, the USB dev link (configurable, `stay_awake_usb`), a connected external
  display (a suspended phone stops answering the monitor's USB PD), and charging towards the charge limit (the
  limit is enforced by the charger driver's poll loop, which does not run in suspend).
- **VMs:** a running VM without a fresh vote blocks sleep. A VM's sleep is a host-side freeze (`crosvm suspend`,
  USB devices taken back, input grabbed until the first key/motion). Ubuntu's vote is built from outside (display
  blank, decoder sessions, PSCI SYSTEM_SUSPEND); PixelOS has no guest adapter, only the host-built vote.
- **Clock floors:** the highest `cpu`/`gpu` demand of any participant sets `scaling_min_freq` / the GPU devfreq
  `min_freq`, under the host's caps (CPU mode, temperature guard).
- **Screen off:** host and Android paths switch off the panel/CRTC and backlight; touch delivery stops (the
  controller stays powered in gesture mode for double-tap wake, see [touch.md](touch.md)).
- **Wi-Fi power save is off** (mothershipOS `dist/rootfs/etc/NetworkManager/conf.d/zz-mothership-wifi-powersave.conf`,
  `wifi.powersave = 2`): with it the link stalled for seconds (0.5-1.5 s pings, ssh timeouts). That costs about
  300 mW (see below). Guest power-save requests go through mship.wifi to the driver.
- **CPU:** the deeper CPU idle states (rail power collapse) stay enabled. CPU modes are cool / balanced /
  performance (`crates/mship-host/src/cpu.rs`); the measured "powersave" profile became "cool" with the conservative
  governor on 2026-10-21 and was not re-measured.
- **Power-key watchdog** (mothershipOS `crates/mship-system/src/pwrkey.rs`): the PON KPDPWR interrupt enable gets
  cleared some time after boot (cause unknown) and the watchdog rebinds pm8941-pwrkey. Its polling cost ~19 mW awake
  in the sweep; it stays until the cause is found.

## Measured (2026-10-13..15)

Whole-phone battery-gauge readings, host awake (not suspended), screen off unless noted, USB power input suspended
(PM8150B `force-discharge`; `inhibit-charge` alone still powers the phone from USB) with the data cable attached. 30 minutes per condition after 5 minutes settling, matched
control runs, settings restored after each. Estimates from one sweep: small differences need replication, and
savings from different rows don't add up.

| Option | Control mW | Option mW | Saving |
|---|---:|---:|---:|
| Panel/display path off (2.2 °C drift) | 1911.6 | 1230.3 | +681 mW (35.6%) |
| Wi-Fi power save on (associated) | 1521.2 | 1225.3 | +296 mW (19.4%) |
| USB dev link (gadget) unbound | 1220.2 | 999.4 | +221 mW (18.1%) |
| Idle Android VM shut down | 1362.3 | 1226.2 | +136 mW (10.0%) |
| Android: GPU runtime PM auto vs on | 1446.1 | 1359.8 | +86 mW (6.0%) |
| Deeper CPU idle vs WFI only | 1294.0 | 1227.2 | +67 mW (5.2%) |
| Wi-Fi radio off (vs associated, power save on) | 1220.4 | 1172.3 | +48 mW (3.9%) |
| Balanced vs performance profile | 1270.2 | 1226.5 | +44 mW (3.4%) |
| Camera ISP (CAMSS) runtime PM | 1246.4 | 1224.8 | +22 mW (1.7%) |
| USB idle vs 1 MiB/s SSH upload | 1237.7 | 1217.3 | +20 mW (1.7%) |
| Power-key polling paused | 1229.7 | 1210.3 | +19 mW (1.6%) |
| Host GPU runtime PM auto vs on | 1251.9 | 1237.9 | +14 mW (1.1%) |
| Android forced deep Doze | 1359.9 | 1351.0 | +9 mW (0.7%) |
| Touch delivery disabled | 1226.6 | 1218.0 | +9 mW (0.7%) |
| UFS runtime PM | 1237.6 | 1230.0 | +8 mW (0.6%) |
| Powersave (now "cool") vs balanced profile | 1222.4 | 1216.8 | +6 mW (0.5%) |
| Secondary USB controller runtime PM auto | 1214.6 | 1233.6 | -19 mW (-1.6%) |
| Fixed minimum CPU caps | 1222.4 | 1352.2 | -130 mW (-10.6%) |
| Bluetooth radio blocked | 1242.7 | 1387.3 | -145 mW (-11.6%) |

Baselines: host only, screen off, awake: ~1230 mW / ~313 mA; with an idle PixelOS (Doze off): ~1362 mW / ~343 mA.

Takeaways: screen, Wi-Fi power save (now off, see above) and the USB dev link dominate; minimum CPU caps and blocking Bluetooth cost
power instead of saving it. An earlier unplugged host-only test (2026-10-13, USB disconnected) gave the same
picture for CPU idle: WFI-only 272.9 mA vs deeper idle 216.2 mA (balanced), ~76% residency in the deep states.

Not measured: real suspend power (needs external instrumentation: continuous sampling keeps the host awake and the
fuel gauge has no suitable sleep-energy counter), Android screen-on (dropped: keyguard forced sleep after 10 s),
stock Android or other guests for comparison.

Raw data: `<nas>:<backups>/phone-power-tests/20261013-power-sweep/`. Harness and sweep queue:
[`archive/prototypes/power/`](../archive/prototypes/power/README.md).

## Open

- Real suspend: measure power in suspend, entry/residency, wake reasons, repeated resume cycles (network recovery,
  hardware ownership, power-key wake).
- Sleep preparation for guests (`prepare_sleep`/`ready`) and timed wakes (guest deadlines -> PM8xxx RTC `wakealarm`,
  which exists and is wake-enabled): not in mship.power 1.0.
- PixelOS: a guest adapter (wakelocks, idle, Doze); whether its host-built vote reaches `screen_off`.
- Guest wake-lock bridge: how a guest says "keep awake" (downloads, playback) without blocking standby forever.
- Charge limit in suspend: today charging towards the limit blocks sleep; use a hardware limit or a wake-capable
  mechanism if the PMIC has one.
- Wi-Fi power save without the link stalls (the biggest saving left on the table), WoWLAN, and notification
  delivery during suspend.
- Device runtime PM audit: sensors, DSP/audio, interconnect; touch controller hardware sleep when gesture wake is
  off.
- Modem, Bluetooth, sensors, call/SMS wake paths to the right guest.
- Power-key interrupt enable being cleared (the cause; then drop the watchdog).
