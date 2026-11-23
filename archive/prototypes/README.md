# Prototypes

One-off bring-up, measurement and reverse-engineering tools, kept as they were written (Python, shell, C). They are
not part of the build and not maintained: paths and commands in them refer to the system at the time
(e.g. `/usr/local/bin/mship-power`, `mship-vm-pixelos-crosvm`, `root@10.42.0.2`).

| | |
|---|---|
| `camera/` | Chromatix sensor-module parser (`chromatix.py summary|ctable`), RAW10 quick-look (`raw10view.py`) |
| `audio/acdb_extract.py` | Awinic speaker-protection setup from the stock ACDB (produced the nio-*-cal.bin firmware files) |
| `power/` | The standby power campaign: phone harness `power_test.py`, PC queue `sweep.py`, its plan `sweep.json` and cases; results in [docs/standby.md](../../docs/standby.md) |
| `backup/` | The userdata rescue: dual SD+USB backup, card ingest/salvage, progress watch, `lpdump.py` (super partition layout) |
| `gpubench/` | `mshbench.c`: GLES 3 benchmark, host vs. Android guest |
| `touchinject/` | Synthetic uinput touchscreen for testing touch without a finger |
| `usb/` | `usb-test-device.sh` (dummy_hcd + mass-storage gadget: a USB device without a cable, for testing the USB handle), `dockwatch.sh` (log Type-C/DP/USB changes while testing docks) |
| `modem/` | SDX55 DIAG: `f3log.py` (F3 messages over /dev/wwan0qcdm0), `f3dec.py` (QShrink-4 decode against the stock `qdsp6m.qdb`), `gnss-probe.py` (QMI LOC session over QRTR with libqmi; motorola_nio/docs/gnss.md) |
| `diag-initramfs/` | The first RAM-only diagnostic init (ACM shell, auto return to fastboot), superseded by mship-init |
| `fingerprint-rust/` | `fpc-test`: the load-path test for the FPC1541 TA (`fpc_test.rs` over `fpc.rs`, the `/dev/fpc_tee` transport); was a binary of mothershipOS's mship-devices |
| `fptool.c` | Fingerprint bring-up client for `/dev/fpc_tee` (info, enrol, identify, raw capture); motorola_nio/docs/fingerprint.md |
| `rpmb-read-counter.c` | Read the UFS RPMB write counter to check whether the region is provisioned for Gatekeeper |
| `qsee-gatekeeper-ram/` | One-shot Gatekeeper and FPC enrollment authorization test with disposable GPFS files in RAM |
| `qupprobe.c` | One-shot module that enables the GCC clocks of the TZ-reserved QUP engines (showed the FP SPI is locked to TZ) |
| `l11cvote.c` | One-shot module that votes the L11C 3.3 V rail on via RPMh (fingerprint sensor supply test) |
