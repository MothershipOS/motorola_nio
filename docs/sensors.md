# Sensors

**Works:** end to end. The motion and light sensors run on the sensor DSP (SLPI / SSC Q6), as on stock. The SLPI
boots at EL2 and its sensor framework (Qualcomm SEE) streams real data to the host over QMI, set up at every boot by
`mship-sensors`, which serves them to every VM at once (contract
[mship.sensors](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.sensors-1.md); PixelOS:
its stock goldfish sensors HAL on hvc13).

**Not implemented:**
- SAR (sx933x on AP i2c15) for the modem's SAR backoff.
- The DSP's step counter, significant motion, tilt and Motorola gestures for VMs (PixelOS's goldfish HAL has no
  slots for them).
- Linux guests (IIO or iio-sensor-proxy).

| Sensor | Part | Bus (SSC) | Data |
|---|---|---|---|
| Accelerometer, gyroscope, temperature | STMicro LSM6DS3C | SPI 3, IRQ tlmm 123 | works (m/s², rad/s) |
| Magnetometer | Memsic MMC56x3x | I2C/I3C 1 | works (µT) |
| Proximity, ambient light | Vishay VCNL36866 | I2C 5, IRQ tlmm 122 | works (events) |
| SAR (body proximity for the radios) | Semtech SX933x | AP i2c15 @0x28, IRQ tlmm 64 | not set up (an AP-side driver) |

The registry also lists an ICM-4x6xx as an alternative IMU (another hardware variant); it does not probe on this
unit. Motorola's algorithms (`mot_*`: flat, stowed, chop-chop, camera gesture, off-body, tap...) and Qualcomm's
(rotation vector, gravity, step counter, significant motion...) are in the SLPI image and the registry.

## The chain

1. **SLPI at EL2** (kernel patch 0032, DT `remoteproc@5c00000`). Like the ADSP ([audio.md](audio.md)), stock QHEE
   starts it; TZ only authenticates. Linux runs QHEE's subsystem table entry 12 (pas 12): bring_up `0x800512b4` =
   ClockSetup(6) (GCC SSC clocks `0x163004-0x163020`, SSC clocks/memories `0x2b0xxxx`, Q6SS `0x2400000`), RST_EVB =
   image, SSC efuse override `0x2b0b000` bit 0 cleared, `RESTORE_SEC_CFG(0x1c, 0)`, ClockEnable(6) (CORE_START,
   BOOT_CMD, BOOT_STATUS). **tear_down `0x800513a0` (AXI halt in TCSR `0x1f66000`, SSC reset pulses) must run before
   every PAS shutdown**, otherwise a restart (crash recovery) resets the SoC. Register sequence reference: the stock
   hyp image (`unbrick/images/hyp_a.img`).
   - apps SMMU: the Q6 fetches as SIDs 0x540 (mask 0x20) and 0x56b (QHEE's context for VMID 5): identity domain.
   - CMD-DB shared read-only with VMID 5 too (QHEE shares it with eight VMIDs), SMEM partition `smem-p-slpi`.
   - Firmware: stock `slpi.mdt` + `b00-b20` (firmware/nio-slpi) in `/lib/firmware/qcom/sm8250/nio`.
   - It starts at boot (the kernel's auto boot). `mothership,manual-boot` on the node leaves it to be started by
     hand (patch 0032).
   - QUP firmware PAS 19 is not needed for the sensors.
2. **Files over FastRPC** (`/dev/fastrpc-sdsp`): the sensor process (`sensorspd`) reads its registry, config and
   libraries from the host. `mship-sensors` (mothershipOS `crates/mship-devices/src/bin/sensors`, config
   `rootfs/etc/mothership/sensors.json`) prepares the tree and runs hexagonrpcd with `-s` (attach to the sensor
   process), root `/var/lib/mothership/sensors/root`:
   - `sensors/registry` -> a writable copy of the stock `persist/sensors/registry/registry` (233 groups, JSON, from
     stock Android's first boot) in `/var/lib/mothership/sensors/registry`, copied once with the partition mounted
     read-only; never the persist partition itself.
   - `sensors/sns_reg.conf` (Qualcomm's generic `sns_reg_config`), `sensors/config` empty (the registry is complete).
   - `socinfo/` (hw_platform `MTP`, platform_subtype `Unknown`, subtype id 0, platform_version 65536, soc_id 356,
     revision 2.1; mainline exposes the platform fields only in debugfs).
   - `dsp/` = the stock `dsp_a` partition (adsp, cdsp, sdsp libraries).
   hexagonrpcd is mothershipOS's build (`host/hexagonrpc`, static, `/usr/local/lib/mothership/hexagonrpcd`). Ubuntu's
   package must not be installed: its unit attaches to the ADSP, and it recommends droid-juicer, which loops. Changes:
   writes into the persist copy (`-w DIR`: fopen for writing, fwrite, fremove, confined to
   `persist/sensors/registry/{registry/*,sns_reg_version}`); an unsupported call must not end the listener (the
   next registry access would crash the DSP); `sns_reg_version` served next to the registry. The DSP writes the
   version (`version=1`) and removes `persist/sensors/sensors_list.txt`.
3. **Registry override** (`registry_overrides` in sensors.json, applied at every start): `sns_dynamic_sensors` must
   not load `wigig_sensing.so` or `sns_bring_to_ear.so` (from `dsp/sdsp`). With them the sensor process dies ~20 s
   after start ("SEE Sensor exceeded processing time limit", UTMR_CLNT_1); with an empty group it runs. The nio has
   no WiGig; bring-to-ear alone is untested.
4. **The sensor service**: QMI service 400 ("Snapdragon Sensor Core") on QRTR node 9 (the sensor process's own
   node). Request 0x20 (TLV 0x01 = u16 length + `sns_client_request_msg`), indications 0x21/0x22 (TLV 0x02 = u16
   length + `sns_client_event_msg`); SEE protobufs (proto2). Lookup: SUID sensor (all 0xab) msg 512 `sns_suid_req`
   -> 768 `sns_suid_event`; attributes msg 1 -> 128; streaming msg 513 `sns_std_sensor_config{sample_rate}` /
   on-change 514 -> events 1025 `sns_std_sensor_event{data[], status}` (proximity: its own event ids); disable msg
   10. Timestamps are QTimer ticks (19.2 MHz).

Order rules (mship-sensors keeps them): attach hexagonrpcd once per SLPI boot and keep it running for the whole life
of the sensor process (a second attach after the first server died crashes registry init). When the server exits, or
the service starts and finds the sensor service already registered, the SLPI is restarted (clean tear-down) and
attached afresh; at most 5 restarts per 10 minutes. `status` on /run/mothership/sensors.sock.

## Tools

`archive/prototypes/sensors/ssc-probe.py`: `list` (every sensor with name, vendor, rates, ranges) and
`stream <type> [rate] [seconds]`.
