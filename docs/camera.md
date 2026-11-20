# Camera (five sensors through CAMSS)

**Works:** all five cameras stream on the host: sensor drivers -> CAMSS raw (RDI) capture -> libcamera's software
ISP on the GPU (the four colour cameras, 1080p30); flash LED; processed frames to VMs (mship.camera); autofocus on
the back and back ultrawide cameras (lens driver `motvcm`, contrast AF in `mship-camera`, guest focus modes); the
depth camera as a grey camera (raw frames unpacked and exposed by `mship-camera`); the dual flash LED (back) and
the ring light around the ultrawide (`white:ring`, leds-regulator) as the VMs' flash / torch; the laser ranger
(VL53L1, `vl53l1-i2c`) as an IIO distance for the main camera's AF; black level from per-sensor libcamera tuning
files.

**Needs work:** only one camera runs at a time (the simple pipeline locks CAMSS's media device); the laser ranger
reports no valid target in the tested scene (status 7 / 4: the cover glass's crosstalk, no crosstalk calibration),
so the AF's distance help is unverified; the ultrawide's full-resolution mode shows its PDAF
pixels; colours are uncalibrated (no colour matrix in the tuning files); libcamera has no sensor helpers or properties for
these sensors (it warns and assumes linear gain and default delays).

Modes offered to VMs (GPU soft ISP, measured): full size at 15 fps (back 4616x3472: 17 fps; back 2 4600x3456: 13),
4K/1080p/720p at 30; 60 fps at 1080p and below on the front and back 2 sensors (binned high-speed modes; the
rate also depends on the light). The OV64B driver exposes one sensor mode at a time, so the back camera has no
high-speed mode.

**Not implemented:** exposure / white balance controls in VMs, PDAF (the sensors' phase
pixels are not used), the modules' EEPROM calibration (lens shading, AF range).

No mainline or public vendor driver exists for any of the sensors; the drivers are built from the stock sensor
modules (vendor `/lib64/camera`, copied to `firmware/nio-camera/`).

## Sensors

Wiring from the stock `kona-camera-sensor-mot-nio.dtsi`; DT in `boot/nio-el2-display.dts`.

| Camera | Sensor | CCI bus/master, addr | CSIPHY | MCLK | Reset | Rails (WL2864C) | Modes |
|---|---|---|---|---|---|---|---|
| back | OV64B | cci0/0, 0x21 | 2 | MCLK2 gpio96 | gpio93 | LDO3 avdd, LDO1 dvdd 1.1 V, LDO7 | 4624x3472@30, 1920x1080@120 |
| back 2 (ultrawide) | OV16A10 | cci1/0, 0x10 | 3 | MCLK4 gpio98 | gpio91 | LDO4 avdd, LDO2 dvdd 1.2 V, LDO7 | 4608x3456@30, 1920x1080@60 |
| depth (mono) | OV02B1B | cci1/0, 0x3d | 4 (1 lane) | MCLK3 gpio97 | gpio99 | LDO4, LDO7 | 1600x1200@30 Y10 |
| front | OV16A1Q | cci0/1, 0x10 | 1 | MCLK1 gpio95 | gpio109 | LDO4, LDO2, LDO7 | 4608x3456@30, 2304x1728@30, 1080p120, 720p240 |
| front 2 (ultrawide) | S5K4H7 | cci0/1, 0x2d | 0 | MCLK0 gpio94 | gpio78 | LDO4, LDO2, LDO7 | 3264x2448@30 GRBG |

- Power: WillSemi WL2864C 7-channel LDO on i2c15 `0x29`, chip select gpio100 (high), vin1 = L1C 1.8 V, vin2 = BOB.
  Driver `wl2864c-regulator` (patch 0008; register layout from Motorola's GPL driver). LDO7 (dovdd 1.8 V) is the
  shared vio. The cam0 CCI bus also has the AF actuator at `0x0c` and the GT24 EEPROM at `0x58`.
- **`power-domains = <&camcc TITAN_TOP_GDSC>` on the sensor node** (OV64B, OV16A1Q): the MCLK branches live in
  that GDSC, and without it the MCLK is "stuck at off" whenever CCI is runtime-suspended.
- Flash: PM8150L flash LED (`leds-qcom-flash`), two channels `white:flash`, `yellow:flash`, torch 100 mA each.

## Autofocus

| Camera | Actuator | Bus, addr | Supplies | Init (stock sensor module) |
|---|---|---|---|---|
| back (OV64B) | Giantec GT9767, id `0xe9` | cci0/0, 0x0c | vdd = WL2864C LDO5 2.8 V (stock cam_main_uw_afvdd), vio = LDO7 | `0x02=00` (300 us), `0x06=09`, `0x07=01`, `0x08=45` |
| back 2 (OV16A10) | Giantec GT9772, id `0xee` | cci1/0, 0x0c | same LDO5 and LDO7 | `0xed=ab`, `0x02=01`, `0x02=00` (300 us), `0x06=84`, `0x07=01`, `0x08=62` |

- Driver `motvcm` (patch 0033, `drivers/media/i2c/motvcm.c`): DW9768-style map, 10-bit current D[9:0] as a 16-bit
  write to `0x03` (MSB) / `0x04`, power down `0x02` bit 0. V4L2 lens subdev (`gt9767 20-000c`, `gt9772 22-000c`),
  V4L2_CID_FOCUS_ABSOLUTE 0..1023: 0 = no current, lens at its far end; larger = nearer. Powered while the subdev is
  open; on close the lens is stepped back to 0 (64 codes per ms) before power down, so it doesn't knock.
- DT: `lens@c` nodes beside the sensors, linked with `lens-focus` on the sensor nodes (libcamera pairs them; the
  media graph shows no link for lenses).
- The actuator settings in the stock modules: `actuatorDriver` record (slave `0x18` 8-bit, DAC register params
  `{byte address, word data, 0x03}`), init `regSetting` after the `actuatorName` record
  ([`chromatix.py`](../archive/prototypes/camera/chromatix.py) data model).
- Focus test without the service: hold the subdev open (`sleep 60 < /dev/v4l-subdevN &`), then
  `v4l2-ctl -d /dev/v4l-subdevN --set-ctrl=focus_absolute=<0..1023>`. A closed subdev ignores the value until the
  next open.
- `mship-camera` runs the AF (see mship.camera); a desk-distance scene settles at ~550 on the main camera.

## Laser ranger and lights

- VL53L1 (model id `0xeaaa`) on QUP2 SE2 (`i2c@888000`, gpio48/49) @0x29, XSHUT gpio158 (high = on), supply
  WL2864C LDO6 2.8 V (`tof_avdd`); driver `vl53l1-i2c` (patch 0034): IIO `in_distance_raw` (mm, scale 0.001), short
  distance mode (~1.3 m), 50 ms timing budget, minimum return signal 0.5 Mcps (the API default 1.5 rejects targets
  behind the cover glass), ranging only while read (off 3 s after the last read). A read without a valid target
  returns ENODATA. `mship-camera` reads it for the main camera (`/etc/mothership/camera.json` `"ranger": "vl53l1"`).
- Ring light: two enables (stock ring flash VIN EN gpio10, WLED_CAM_EN gpio22) as chained fixed regulators, an LED
  `white:ring` on them (leds-regulator, on/off).
- Flash: `white:flash`, `yellow:flash` (PM8150L). `/etc/mothership/camera.json` gives each camera its lights
  (back: both flash LEDs, back 2: the ring light).

## Drivers

- `ov64b` (patch 0008, `drivers/media/i2c/ov64b.c` + `ov64b_regs.h`): v4l2-cci, subdev state API, runtime PM
  (autosuspend 1 s), stock power order (MCLK 24 MHz, RESET low, VANA/VDIG/VIO, RESET high). Mode 4624x3472 SBGGR10
  4 lanes, LINK_FREQ 849.6 MHz, PIXEL_RATE 679.68 MHz, HBLANK 896 (HTS 5520) read-only, VBLANK (VTS `0x380e`,
  default 4102), EXPOSURE (`0x3500`, 8..VTS-32), ANALOGUE_GAIN (`0x3508`, `0x100..0xff0` = 1x..15.9x); rotation 90
  and orientation back from the DT. Stream on = soft reset + 2815 init + 319 mode writes + controls + `0x0100=1`
  (0.35 s). Second mode (stock mode 4, 1920x1080 4x4 binned 120 fps) with `ov64b.mode_idx=1`.
- `motcam` (patch 0028): one table-driven driver for the other four sensors. Register tables generated from the
  stock modules into `motcam_regs.h`; exposure/gain/VTS registers, stream sequences, power order and CSI-2 timing
  from the modules; every stock mode, chosen by `set_fmt` (link frequency, pixel rate and blanking follow). OV02B1B has
  8-bit paged registers (`0xfd` page, `0xfe=2` latches page 1). Gain codes follow each family's convention (only
  OV64B's module states a formula, "256"). Subdevs are named after the sensor (`ov16a10 22-0010`).
- Mounting (DT `rotation`, what libcamera and the VMs' Android sensor orientation use): back sensors 90, front
  sensors 270. The stock `sensor-position-roll` of the front sensors (0) is not this convention.
- CFA: BGGR for the OmniVision parts (black level ~64), GRBG for S5K4H7.
- Debug aid: `echo 1 > /sys/kernel/debug/20-0021/stream` runs the OV64B's real stream-on path without CAMSS.

## Sensor modules (Chromatix)

The stock `.bin` modules are QTI Chromatix "Parameter Parser V2.0.0": a symbol table of 0x48-byte entries
`{ffffffff, 0, offset u64, size u64, index u64, name[40]}` into a data blob (regSetting -> slaveAddr / registerData /
delayUs ...). Decoder: [`archive/prototypes/camera/chromatix.py`](../archive/prototypes/camera/chromatix.py)
(format in its docstring): `summary <bin>` (output in `firmware/nio-camera/SENSORS.txt`), `ctable <bin> <prefix> <mode>`
emits `cci_reg_sequence` tables. `raw10view.py` beside it turns a MIPI RAW10 frame into a PNG for a given CFA.

## CAMSS

- DT: camss enabled, vdda-phy = L5A 0.88 V, vdda-pll = L9A 1.2 V; one CSIPHY port per sensor (see the table;
  OV64B: port@2, clock-lanes 7, data-lanes 0-3, as the RB5 vision mezzanine).
- **Patch 0009 (upstream CAMSS bug on sm8250):** upstream does not scale `camnoc_axi_src` (missing from
  `vfe_match_clock_names`), so the camera NoC runs at 19.2 MHz -> VFE bus CCIF violation on WM23, no buf-done, while
  data reaches the CSID fine. With the patch camnoc runs at 300 MHz and capture is reliable.
- Manual capture: `media-ctl -l` csiphy2:1 -> csid0:0, csid0:1 -> vfe0_rdi0:0; `SBGGR10_1X10` on all pads;
  `v4l2-ctl` on the RDI video node, `pBAA` (stride 5792 at 4624).
- Debug registers: CSID0 = VFE0 base `0xacb4000 + 0x1200`; CSI2 RX total packets `0x160`, ECC `0x164`, CRC `0x168`,
  RDI0 cfg `0x300` / irq status `0x40` (raw, mask 0); VFE bus base `+0xaa00`: irq status `0x28`, CCIF violation
  `0x64`, overflow `0x68`, image-size violation `0x70`; RDI0 = WM23 at bus `+0x200 + 23*0x100`.

## libcamera (host)

- Tuning: `rootfs/usr/share/libcamera/ipa/simple/<sensor>.yaml` (ov64b, ov16a10, ov16a1q, s5k4h7): BlackLevel 4096
  (the 10-bit pedestal of 64, measured on all four from raw frames, in the file's 16-bit scale), Awb, Adjust, Agc.
  Without a file the IPA uses `uncalibrated.yaml` and guesses the black level from the histogram.

- Ubuntu libcamera 0.7, simple pipeline + software ISP on the GPU (`LIBCAMERA_SOFTISP_MODE=gpu`): lists all five,
  processes the four colour cameras. 1080p30 from every colour camera, ~0.7-1 CPU core per running camera.
- **dma-buf heap: the system heap only.** The CMA heap must stay out of the kernel: libcamera prefers it, does not
  fall back, and the 32 MB of CMA is too small.
- Only one camera runs at a time (the simple pipeline locks CAMSS's media device).

## VMs

[mship.camera](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.camera-1.md):
`mship-camera` gives each VM one mship-vcam camera per camera (kernel patch 0035, `CONFIG_VIDEO_MSHIP_VCAM=m`):
libcamera's frames (GStreamer `v4l2sink`, dma-bufs as they are) are rendered on the GPU into the VM's own buffers
(NV12 or XR24, the mode the guest chose; modes in `/etc/mothership/camera.json`), crosvm proxies the capture nodes with
virtio-media. Cameras are hot-pluggable: they can be lent to and taken from a running VM, and the service may start
late or restart. Needed: virtio-media patches 0002/0003 + crosvm patches 0008/0010 (MMAP buffers of devices without
EXPBUF; the guest's virtio-gpu buffers as DMABUFs), and a guest virtio-media driver that survives a session error.
Ubuntu sees V4L2 devices and PipeWire video sources; Android uses the external camera HAL patched for NV12 into its
own buffers (pixelOS_16_VM).
