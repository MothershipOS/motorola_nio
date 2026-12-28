# CPU scaling, RTC, power key, suspend

**Works:** cpufreq on three policies with CPU modes and a temperature guard, wall clock across reboots (RTC +
offset), power key (with a re-arm watchdog), s2idle suspend with RTC/power key/touch-gesture wake.

**Needs work:** the PON KPDPWR interrupt enable gets cleared some time after boot (cause unknown); a watchdog
re-arms it. Cluster / CX collapse in s2idle is not verified.

## CPU frequency

- `qcom-cpufreq-hw` needs the EPSS L3 interconnect (`icc_osm_l3`); it is a module, and without it cpufreq defers
  forever ("Failed to find icc paths"). It is loaded from
  [`rootfs/etc/modules-load.d/mothership.conf`](../rootfs/etc/modules-load.d/mothership.conf).
- Three policies: policy0 A55 x4 0.3-1.8 GHz, policy4 A77 x3 0.71-2.42 GHz, policy7 prime A77 0.84-3.09 GHz.
  cpufreq cooling devices throttle at ~90 C.
- CPU modes (Cool / Balanced / Performance / Custom: governor, per-cluster caps, a temperature limit) are set in the
  shell and saved in `/etc/mothership/cpu.json`; mothershipd applies them at start. Its CPU guard steps the caps
  down while the hottest CPU zone is over the mode's limit (big cores first) and back up once 5 C under it.
  mship.power frequency floors go to `scaling_min_freq`.

## RTC and clock

- `rtc-pm8xxx` reads the PM8150 counter (seconds since PMIC init, ~1970-01-04), and HCTOSYS sets exactly that at
  boot. Linux cannot write the counter (stock keeps an offset in time_daemon), and the only stock-described SDAM
  (pm8150 sdam@b100) is used by FG/PBS. So wall time = RTC + an offset kept in `/var/lib/mothership/rtc-offset`.
- `mship-rtc.service` (`mship-system rtc restore`) sets the clock before sysinit and saves the offset at shutdown;
  `mship-timesync` (hourly timer: HTTP Date header, directly over Wi-Fi, else through `mship-dev proxy` on the dev
  PC) saves it after each sync. The clock survives reboots without network.

## Power key

- Power key: read by mothershipd (`powerkey.rs`; sway leaves it unbound, logind ignores it). Short: screen off/on
  (DSI-1 DPMS, WLED off, touchscreen input off; [display.md](display.md)); held 1 s: the shell's power menu. swayidle turns the screen off after the timeout in
  `/etc/mothership/power.json`. While a VM has the display, the key goes to the VM (mship-inputd).
- **The PON KPDPWR interrupt enable (PON `0x815` bit 0) gets cleared some time after boot** (not by suspend/resume,
  not by DPMS off/on; resin, bit 1, stays enabled), and the power key then stops working. Rebinding
  `pm8941-pwrkey` re-requests the IRQ and sets the bit again. `mship-pwrkey-rearm.service`
  ([`rootfs/etc/systemd/system`](../rootfs/etc/systemd/system/mship-pwrkey-rearm.service),
  `mship-system pwrkey-rearm watch`) checks every 2 s, re-arms, and logs each occurrence: its journal timestamps
  are the lead to the culprit.

## Suspend

- mothershipd suspends the phone (s2idle, `systemctl suspend`) once the screen has been off for the sleep delay and
  every mship.power participant agrees (the host itself, from screen, USB dev link, external display and charging;
  every running VM): [mship.power](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.power-1.md).
- At EL2: ath11k powers down and reloads its firmware (rejoins in ~13 s), touch re-initialises, the USB gadget
  re-enumerates, the RTC alarm wakes it. Wakeup sources: pm8941_pwrkey, gpio-keys, the touch wake gesture
  ([touch.md](touch.md)).
- Power draw, what keeps the phone awake, and the open standby items: [standby.md](standby.md).
