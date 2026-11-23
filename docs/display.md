# Display: panel via msm KMS, boot console, host compositor

**Works:** the panel at 1080x2520@90 through msm KMS (DSC), WLED backlight, fbcon on the panel, sway, screen
off/on, DRM lease of the panel (and a USB-C display) to VMs, DisplayPort alt mode ([usb.md](usb.md)).

## Panel

Tianma NT36672C 6.7" 1080x2520, DSC (slice 540x20, 8 bpc, 8 bpp, block prediction), video mode, 4 lanes,
90 Hz (h 164/12/56, v 32/10/22). Data from the stock DT node `qcom,mdss_dsi_mot_tm_nt36672c_670_1080x2520_dsc_vid`.

- Kernel patch 0004: `panel-tianma-nt36672c-nio.c` (stock init sequence + PPS; reset 1/10 ms, 0/1 ms, 1/10 ms) and
  `qcom-pm8150l-lcdb.c` (PM8150L LCDB +/-5.5 V bias: toggles MODULE_EN `0x46` bit 7, waits for VREG_OK `0x08`
  bit 7). The voltages stay at the PMIC defaults (`0x13`): the encoding is unverified, so they are deliberately
  not written. The panel driver also exports `nt36672c_nio_keep_powered()` for the touch wake gesture
  ([touch.md](touch.md)).
- Config: `BACKLIGHT_CLASS_DEVICE=y`, `BACKLIGHT_QCOM_WLED=y`, both new drivers `=y`.
- DT (`boot/nio-el2-display.dts`): mdss/dsi0/dsi0-phy enabled; vdda = L9A 1.2 V, vdds = L5A 0.88 V, panel
  vddio = L1C 1.8 V, vsp/vsn = LCDB; reset TLMM gpio75 active low; WLED5 4 strings, OVP 20.5 V, boost 1050 mA,
  default brightness 2048/4095. The ABL splash `simple-framebuffer` is disabled (no ABL at EL2).
- Result: `msm-kms` is card1 (card0 is the render-only Adreno node, [gpu.md](gpu.md)), DSI-1 1080x2520, DSI bit
  clock 826 MHz, pclk 137.7 MHz. Upstream DSC `slice_per_pkt=1` works with this panel (stock uses 2).
  Backlight: `/sys/class/backlight/backlight`, 0..4095.
- One `DSI PLL(0) lock failed` at probe, before bind, is harmless.
- Patch 0018: a display without DSC (DisplayPort) takes mixers from the top, so the panel keeps the pingpongs its
  DSC blocks are wired to. Without it, a panel that gets pingpong 2/3 because DP took 0/1 shows noise.

## Boot console

u-boot's `bootargs` are serial-only and baked into hyp_b. Patch 0005 re-adds `CMDLINE_EXTEND` on arm64
(drivers/of/fdt.c appends `CONFIG_CMDLINE`): `console=ttyMSM0,115200n8 fbcon=font:TER16x32 fbcon=logo-pos:center
fbcon=logo-count:1 vt.global_cursor_default=0 kpti=0` (`kpti=0`: otherwise KPTI is on only because of KASLR; the
A77/A55 cores aren't Meltdown-affected; host syscalls ~30% cheaper). fbcon is 67x78 with Terminus 16x32.

Boot splash: the panel shows the mothershipOS logo, centred, from the moment msm KMS takes the panel (~6 s) until
sway starts (~15 s) (patch 0036, CONFIG_LOGO_MOTHERSHIP_CLUT224; the image is `boot/splash.png`, at most 224 colors, converted
by `cargo xtask host-kernel`). The kernel log goes to the UART only (and the journal); for an on-screen log add
`console=tty0` before `console=ttyMSM0` in `CONFIG_CMDLINE` (it prints over the logo).

The backlight starts dark (WLED `default-brightness = <0>` in `boot/nio-el2-display.dts`) and fades, evenly in
perceived brightness: mship-init (initramfs) fades the logo in to the saved brightness (`/etc/mothership/display.json`)
in 0.7 s; `mship-system splash-out` fades it out (0.45 s) before sway takes the panel, `splash-in` fades the shell
in (0.6 s) once its window is on screen (both in mship-sway.service, so a compositor restart fades too).
systemd-backlight is skipped (a drop-in condition): mothershipOS owns the brightness.

## Host compositor and screen power

- sway runs as user `mship` from `mship-sway.service` (seatd backend, `WLR_DRM_DEVICES=/dev/dri/card1`,
  XDG_RUNTIME_DIR `/run/mship-wayland`), on mothershipOS's patched sway/wlroots
  ([host/sway](https://github.com/MothershipOS/mothershipOS/tree/main/host/sway)): `lease_output`, and a leased
  CRTC stays with its lessee, so the panel and a USB-C display can be leased to two VMs at once. DSI-1 runs at
  1080x2520@90, scale 2. Restarting `mship-sway` restarts the whole session.
- VMs get the panel by DRM lease, guest buffers scanned out zero-copy:
  [mship.display](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.display-1.md).
  The display is hot-pluggable: it can be lent to and taken from a running VM.
- Screen off/on (power key, idle timeout) is DSI-1 DPMS: CRTC off, panel off, WLED `bl_power` 4, touchscreen input
  off. It is run by mothershipd ([system.md](system.md)).
- "Failed to parse EDID" from wlroots is expected (DSI panel).
- Screenshot over ssh: `su mship -c 'XDG_RUNTIME_DIR=/run/mship-wayland WAYLAND_DISPLAY=wayland-1 grim /tmp/shot.png'`.

## External display

DisplayPort alt mode over USB-C (up to 3840x2160@60, with DP audio): [usb.md](usb.md).
