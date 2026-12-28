# Fingerprint (FPC1541, behind TrustZone)

**Works:** the transport (kernel patch 0039, module `fpc1541_tee`, options in `rootfs/etc/modprobe.d`) starts
the vendor TA and the signed Keymaster app at EL2, the sensor initialises over SPI, captures work, and the
mothershipOS service `mship-fingerprint` serves the handle `fingerprint` (mship.fingerprint 1.0): per-VM template
sets saved and reloaded through the TA's DB transfer, enrolment authorized by a genuine Gatekeeper token (a per-VM
host credential, contract § Enrolment authorization), the Keymaster app's files persisted
(`/var/lib/mothership/fingerprint/tz-store.bin`, restored before its first call each boot).

**Needs work:**
- Captures report a finger with nobody touching the sensor (2026-11-23, also with `fptool capture`): every capture
  returns ok within a second. Check the sensor side (pressed key, case) before testing enrolment.
- Enrolment, matching and lockout from PixelOS (HAL in pixelOS_17_VM) are not verified with a finger.
- Unverified which of cmnlib / cmnlib64 / keymaster loads the TA really needs (all are in the working sequence).
- The full DT node (rail, reset, IRQ, pin states) instead of the driver's fallbacks.
- `fpc-test` (archive) describes only the load flow: align it with `fptool` or drop it.

**Not implemented:** a signed authentication result for the guest's Keystore (contract 1.x); RPMB (the Keymaster
app's RPMB listener answers failure; Gatekeeper works without it).

The sensor is an FPC1541 (FPC's TAC SDK; the stock TA calls itself `1541s_lenovo_nairobi`, and
`persist/fps/last_vendor_id` reads `fpc`). The stock DT also lists an `egistec,et516` alternative; this phone is the
FPC variant.

## How it fits together

Everything that touches the sensor runs in the secure world. The FP SPI bus is TZ-owned, and scanning and matching
happen in FPC's `fpctzfingerprint` Trusted Application. The normal world powers the sensor, pulses reset, takes the
finger-down IRQ and relays opaque command buffers to the TA (what Android's
`android.hardware.biometrics.fingerprint@2.1-service-fpc` does through QSEECOM). TZ authenticates the TA on load;
nothing here weakens that.

```
 VM (Android/Linux)                 host (EL2 Linux)                 secure world
 guest HAL / fprintd --mship.fingerprint (vsock)--> host service --/dev/fpc_tee--> fpctzfingerprint TA
                                                    power/reset/IRQ + QSEECOM          | SPI (QUP SE14, TZ only)
                                                                                    FPC1541
```

| Piece | Where | State |
|---|---|---|
| QSEECOM app load/unload in `qcom_scm` | mothershipOS [`0029`](https://github.com/MothershipOS/mothershipOS/blob/main/kernel/patches/0029-firmware-qcom-scm-qseecom-app-load.patch) | works |
| QSEECOM calls with x7 = HLOS at EL2 | mothershipOS [`0030`](https://github.com/MothershipOS/mothershipOS/blob/main/kernel/patches/0030-qcom-scm-el2-qseecom-hlos-client.patch) | works |
| `/dev/fpc_tee` transport, Keymaster path + listener file store | mothershipOS [`0039`](https://github.com/MothershipOS/mothershipOS/blob/main/kernel/patches/0039-misc-fpc1541-tee-fingerprint-transport.patch) (`CONFIG_FPC1541_TEE=m`) | works |
| DT node (minimal) | `boot/nio-el2-display.dts` (`fingerprint`, `motorola,fpc1541-tee`) | in the board DT |
| Secure-app region notify | u-boot `arch_preboot_os()` in `boot/nio-uboot-local.patch` | in hyp_b (`boot/u-boot-hyp.padded.img`) |
| Bring-up client | `archive/prototypes/fptool.c` | works |
| Load-path test tool | `archive/prototypes/fingerprint-rust/` (`fpc-test`, not built) | early tool |
| Contract | [mship.fingerprint-1.md](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.fingerprint-1.md) (1.0 = non-crypto unlock) | implemented |
| Host service | mothershipOS `crates/mship-devices/src/bin/fingerprint` (`mship-fingerprint`, enabled by `rootfs/etc/mothership/fingerprint.json`) | works |
| PixelOS HAL | pixelOS_17_VM `device/mothership/mothership_vm/fingerprint` | built, not verified with a finger |

Hardware: IRQ tlmm gpio23 (sensor holds it high when it wants attention), reset gpio119, supply `pm8150a_l11`
(= pm8150l LDO11, also the panel's vdd, so it is already on). SPI = QUP SE14 (0x880000, wrapper QUP2, gpio40-43),
QSEE SPI device 15. gpio23/119 are outside the TZ `gpio-reserved-ranges` (28-31, 40-43). When the DT node has no
reset/IRQ, the driver falls back to gpio119/gpio23 (`fallback_reset_gpio`, `fallback_irq_gpio`).

Firmware (proprietary, local only, from the `modem_a` partition): the TA `fpctzapp.mdt/.bNN` installed as
`/lib/firmware/fpctzfingerprint.*` (the loader asks for that name), cmnlib64 and keymaster as `<name>.mbn`, and
`qcom/sm8250/nio/qupv3fw.elf` (from the `qupfw` partition).

## Requirements at EL2

The chain (XBL -> TZ -> u-boot@EL2 -> Linux) skips QHEE and UEFI/ABL. UEFI normally does the QSEECOM setup and loads
the QUP firmware; three things replace it:

1. **Secure-app region notify, from u-boot.** UEFI's `LoadSecureApps` (TzDxe) announces the relocatable app region
   before Linux. u-boot does it in `arch_preboot_os()`, just before `bootm` enters the kernel:
   `SMC 0x72000105` (QSEE_OS / APP_MGR / cmd 5, SMC64, std call), arginfo 0x22 (RW, VAL), arg0 = region base
   0x82400000 (the address itself, no struct), arg1 = size 0x3a00000, x7 = HLOS (3). env `qsee_notify=0` skips it;
   `qsee_region_base/_size/_x7` override.
2. **The A6 resume token.** Yielding QSEE calls are preempted by normal-world IRQs: TZ returns a0 = INTERRUPTED (1),
   a1 = resume id, and a session token in **x6**. The resume must pass x6 back (`ARM_SMCCC_QUIRK_QCOM_A6`, as
   mainline `qcom_scm-smc.c`). The driver's raw calls go through `fpc_smc()` with that quirk. Without it APP_START
   fails at random points (TZ logs the resume as a failed SMC32 call `70020a 3`).
3. **QUP firmware PIL, pas 19.** Side effect: it also rewrites the setup of the serial engines Linux owns (FIFO
   packing, SPI word length, I2C clock counters, UART framing, DFS enable in 0x80; measured on the touch SPI
   a94000, I2C 884000/888000 and the BT UART 998000; the console a90000 is untouched). Touch SPI transfers then
   time out at the next touch firmware download. The driver keeps the engines in DT `motorola,qup-restore`
   powered (I2C buses locked) and writes back 0x80 and 0x258-0x2ac after the load; patch 0038 stays as SE15's
   per-transfer repair. Engines without runtime PM (the geni UART) are restored without a PM reference. UEFI's GpiDxe loads `qupv3fw.elf` through TZ PAS, and TZ then programs the
   protocol firmware of the serial engines it owns, SE14 included. Without it the TA's SPI never clocks the sensor
   (sensor_init -1, gpio23 stays high). The driver does it at probe (`qup_pil`, default on): `qcom_mdt_load` into a
   DMA buffer -> `qcom_scm_pas_auth_and_reset(19)` -> `qcom_scm_pas_shutdown(19)`. Linux's own SEs (console UART,
   touch spi13, i2c15) keep working.

Also needed: patch 0030 (x7 = HLOS for QSEECOM owners at EL2, as patch 0011 for MEM_ASSIGN; with x7 = 0 every app
call returns -EINVAL), and patch 0029 sizes the image buffer and SHM bridge as `PAGE_ALIGN(mdt_len + img_len)`
(TZ range-checks `[pa, pa + mdt_len + img_len)`).

### SCM calls (from UEFI ScmDxe/TzDxe)

fid = `((owner & 0x3f) << 24) | (svc << 8) | cmd`, `| 0x40000000` for SMC64. QSEE_OS = 50, APP_MGR = svc 1.

| Call | fid | arginfo | args |
|---|---|---|---|
| APP_START | 0x32000101 | 3 (VAL x3) | mdt_len, img_len, phys |
| UNLOAD_APP | 0x32000102 | 1 | app_id |
| LOOKUP | 0x32000103 | 0x22 | name_buf, name_len |
| NOTIFY_REGION | 0x32000105 | 0x22 | region_base, region_size |
| REG_LOG_BUF | 0x32000106 | 0x22 | log_buf, log_len |
| LOAD_LIB / services | 0x32000107 | 3 | mdt_len, img_len, phys |
| QUP fw PIL | 0x02000201/202/205/206 | | PAS init / mem setup / auth_and_reset / shutdown, pas 0x13 |

The SCM transport errors are -1 generic, -2 EINVAL_ARG, -3 EINVAL_ADDR, -4 EOPNOTSUPP, -5 ENOMEM; QSEE-internal codes
(-283, -301) are not in any public header. TZ's diagnostic ring is readable from Linux: IMEM 0x146bf720 holds its
address (0x14695000, magic `tzda` v9.1); mmap `/dev/mem` (arm64 `read()` refuses I/O memory).

### TA protocol (from the vendor HAL's exported `fpc_tee_*` / `fpc_tac_*` symbols)

- QSEECOM request and response are 0x40 bytes. Request = `{u32 shared_len, u32 shared_phys}` (the HAL uses
  `QSEECom_send_modified_cmd`, which patches the phys at offset 4); response word 0 = s32 TA status. The command is
  in a separate page-aligned shared buffer (main one 0x1490 bytes): `{u32 group, u32 cmd, payload...}`. Driver ioctl
  `FPC_TEE_IOC_TAC` (`struct fpc_tee_tac {u64 buf; u32 len; s32 status}`) does exactly this with qcom_tzmem buffers.
- HAL init order: tac_open -> build_info -> sensor_init (`0xa,0`, IRQ init, `0xa,5`) -> bio_init.
- Commands (group, cmd):
  - info: build_info `0xc,1` (own 0x418 buffer, +0x14 = 0x400), sensor_info `6,2` (bytes @8, @9), TA log `0xc,0`
    (empty: the TA sets its log mask to 0).
  - sensor `0xa`: 0 init, 1 finger lost, 2 arm wait-up, 3 arm finger-down (then wait for the IRQ), 4 capture
    (0 ok, 1 = retry), 5 sleep.
  - bio `0xb`: 0 init, 1 begin_enrol, 2 enrol (remaining @8), 3 end_enrol (id @8), 4 identify (id @8, coverage
    @0xc, quality @0x10), 7 load_empty_db, 8 finger ids (count @8, ids @0xc), 9 delete (id @8), 0xa set_gid (@8),
    0xb db id (@0x10).
  - db `4` (the active group's template DB, encrypted by the TA): 6 size (@8); 0xe open (dir @0xc: 0 = out of
    the TA, 1 = into it; size @0x10); 0x10 read chunk / 0x11 write chunk in a `chunk + 0x70` buffer (chunk @8 =
    min(size, 0xfff90), data @0xc; the status is the bytes left); 0xf close. A write that fails with -18 =
    corrupted DB (the HAL then loads an empty one).
  - hw auth `3`: 1 set auth challenge (u64 @8), 2 enrol challenge (u64 @8), 3 authorize enrol (`len @8`, the
    69-byte token @0xc), 4 auth result, 5 token key (Keymaster's KEYMASTER_GET_AUTH_TOKEN_KEY 0x205 blob, relayed),
    6 token validation enable.
- The HAL's set_active_group: load the group's DB (or `0xb,7`), `0xb,0xa` set_gid, `0xb,0xb` db id (= the
  authenticator id). Enrol: authorize (`3,3`) -> begin (`0xb,1`) -> per capture `0xb,2` (6/8 = progress, 7 =
  partial, 9 = dirty, 10 = duplicate, 0 = done) -> `0xb,3` end -> store the DB -> db id.
- Authenticate (the HAL's do_authenticate): `3,1` set auth challenge, then per capture `0xb,4` identify; after
  an identify with status 0: on a match `3,4` get auth result (69-byte token, `len @8`, data @0xc), then
  `0xb,5` update template (updated @8 -> store the DB). Skipping `3,4` leaves the TA in its authentication
  state: later identify and `0xb,1` begin enrol answer -17 FPC_ERROR_STATE.
- Error names: the HAL's table indexed by err + 29 (-29 FPC_ERROR_ALREADY_ENROLLED ... -17 FPC_ERROR_STATE,
  -9 = out of memory in the TA).
- Status decode: if bits 26..30 are not 0 or 0x1f and status <= 0, error = -(bits 20..25).
- The IRQ wait is level based (gpio23 high), as the HAL's `fpc_irq_wait`, not edge based.

## How to test

The module loads from the board DT with the options in `rootfs/etc/modprobe.d/fpc1541_tee.conf`; the firmware
loader needs `fpctzfingerprint.*`, `cmnlib*`, `keymaster.mbn` and the split `keymaster64.*` (below) in
/lib/firmware. `mship-fingerprint` then logs `TA up`, `keymaster files restored` and serves vsock 9700; its
control socket answers `status`. A guest-side test client (vsock loopback, CID 1, needs a VM directory whose
vm.json has `"cid": 1` attached with `attach <vm>`) runs hello, set_active_group, challenge and enroll; enroll
returning ok means the Gatekeeper token was accepted (`3,3` = 0) and `0xb,1` started.

Bring-up tools (stop the service first; they share the TA):
```
insmod fpc1541_tee.ko load_cmnlib=1 load_cmnlib64=1 load_keymaster=1 raw_start=1   # qup_pil is on by default
fptool info        # build_info: JSON with FPC_BUILD_TYPE, date 2020-06-24; then sensor_init/bio_init
fptool build-info # TA only: does not initialise the sensor or touch the template DB
fptool challenge  # TA only: generate an enrolment challenge (3,2), no sensor/SPI needed
fptool capture    # capture a touch, then sleep; does not enroll or inspect templates
fptool enrol       # counts "remaining" down to 0 over ~20 touches; end_enrol then fails (HAT, see below)
fptool raw <group> <cmd> [words] | identify | test | talog
```
Expected: `APP_MGR cmd 1: a0 0`, app id 1; sensor_init, bio_init, set_gid, load_empty_db and finger ids return 0;
`end_enrol` / authorize_enrol fail with FPC_ERROR_STATE or token errors; identify returns a TA state error.

`fptool` stops immediately if sensor initialisation fails: continuing into bio commands can kill the TA until
reboot. `info` and `identify` no longer call `load_empty_db`; only the explicit `enrol` / `test` sample-collection
commands do. Failed enrolment and identify commands return a nonzero exit status.

### PixelOS 17 investigation (2026-11-22)

- On the running nio host (`6.18.54-mothership-nio-dev`), the transport loads with `qup_pil=0`, the signed TA
  starts, and `3,2` returns fresh enrolment challenges without sensor initialisation. Speaker playback still
  succeeds in this state. This does **not** establish capture or enrolment without QUP firmware.
- PAS 19 changes SE15's RX packing vector at offset `0x284` from `0x7f8fe` to `0x7f807`, giving the amplifier
  an invalid chip ID (`0800` instead of `1852`). Reprogramming the standard I²C packing under the adapter lock
  restores the chip ID and speaker playback. The FPC sensor and biometric logic initialize on the same boot.
  Patch 0038 reapplies the packing before transfers on SE15 only. The fingerprint driver uses the DT phandle to
  lock the adapter across the firmware load. Verified the patched kernel on the phone: amplifier ID `1852`,
  active speaker status `0311` during playback, successful sensor and biometric initialization, and PixelOS 17
  reaches Android boot completion.
- Do **not** unbind `884000.i2c` on the existing kernel to recover it. Its NB7VPQ904M USB retimer child crashes
  in `nb7vpq904m_remove` because probe never saved client data. Patch
  `0037-usb-typec-nb7vpq904m-save-client-data.patch` fixes that NULL dereference and was cross-compiled, but has
  not been boot-tested. Unbinding also removes the USB link's retimer, so recovery must not rely on that link.
- PixelOS keeps its own (software) Gatekeeper and KeyMint; enrolment is authorized by the host's per-VM
  credential in the nio Gatekeeper (contract § Enrolment authorization), not by changing the VM's credential stack.
- Keymaster and FPC start together at EL2. The whole partition image loads with `LOAD_SERVICES`, but is
  rejected by `APP_START` in that form. Run `python3 archive/prototypes/split-keymaster.py keymaster.mbn <new-dir>`
  (requires pyelftools), make the resulting `keymaster64.mdt/.bNN` available to the kernel firmware loader,
  and add `start_keymaster_app=1` to the module parameters. This starts the signed app without modifying its
  contents.

### Gatekeeper storage investigation

The nio's signed Keymaster app accepts the stock Gatekeeper HAL's CBOR enroll request
(`GK_NEW_ENROLL`, command `0x21001`). A root-only diagnostic sent a random test credential for a separate
test UID. Keymaster returned `-30` and its secure log showed `qsee_stor_device_init` failing, followed by
`qsee_sfs_open` failing on `gk_sfs_file`. No credential handle or token was returned.

The Kioxia UFS reports specification version 3.1. The RPMB well-known LUN on the test nio
(`/dev/bsg/0:0:0:49476`) answered a counter-read request using security protocol `0xec` and protocol-specific
value `0x0001` for region 0. Its response echoed the nonce and reported `0x0007` (authentication key not
programmed). Counter requests for regions 1 through 3 returned SCSI `ILLEGAL REQUEST` / `INVALID FIELD IN CDB`.
Region 0 is the one the stock Motorola UFS listener selects. This result does not establish an RPMB
prerequisite for fingerprint enrollment. The September 27 stock build enrolled fingerprints on this same phone.
The backed-up Keymaster, SSD and `storsec_a` images match the corresponding live partitions byte for byte.
[Kioxia/Toshiba UFS application note](https://jaehyek.github.io/attach/ppt/2016-03-07-eMMC-UFS-About-UFS-1/M1PCA00-010_TOSHIBA_UFS_Ver2.0_Application_Note_Rev0.1.pdf).

To repeat the read-only check, cross-compile `archive/prototypes/rpmb-read-counter.c` for arm64 and
run it as root with the verified RPMB BSG device and an optional region index (default 0). Exit status 3 indicates the
missing-key result. Verify the LUN on each device before running the check.

The stock daemon registers an RPMB listener (`0x2000`) and a GP filesystem listener (`0x7000`), among others.
The GP listener uses `/data/vendor/tzstorage/` and `/mnt/vendor/persist/data/` on the stock build.
The current mainline SCM driver lacks listener handling.
An EL2 diagnostic registered listener `0x2000` successfully. The read-only QSEE provisioning-status call
requested that listener. The diagnostic returned failure without accessing storage and successfully
unregistered the listener. This verifies the callback path at EL2, but does not provide a storage backend.

With the stock listener IDs registered, Keymaster issued RPMB initialization (`0x101`) and then GPFS
version and file operations (`0xc`, `0x8`, `0x9`, `0xa`) even when the RPMB request failed. It read the
GPFS index and its backup and created storage files.

On a fresh EL2 boot, an isolated RAM backend with the stock `0x7e000`-byte GPFS listener buffer and
offset-based reads and writes completed both `GK_NEW_ENROLL` and `GK_NEW_VERIFY` with status 0 for a
disposable credential. The response included a hardware auth token with the challenge from the FPC app
and a 32-byte MAC. The test did not issue RPMB writes. Keep the GPFS files for as long as the TA is
running: repeating the test with an empty RAM backend against an already initialized TA failed.
The same diagnostic relayed Keymaster's token key blob to FPC (`3,5`) and passed the signed token to
its enrollment authorization command (`3,3`). Both calls returned 0, and the FPC app started sample
collection. The [RAM diagnostic](../archive/prototypes/qsee-gatekeeper-ram/) records the test flow.

On November 23 a user completed 20 accepted samples in a disposable group. `end_enrol` returned
success, the next capture matched the enrolled ID, and enumeration confirmed that ID. The test
template was removed and enumeration returned an empty group. This validates enrollment and
matching on the nio host. PixelOS integration and template persistence across boots remain open.

This removes RPMB provisioning as a prerequisite for the observed Gatekeeper flow. The production
listener still needs durable storage for the TA's opaque files and a transport that serializes SCM requests
with their listener callbacks. The [upstream listener RFC](https://lkml.iu.edu/2611.0/00453.html) is a
starting point for the host transport.

## Rules

- **No normal-world SPI driver.** The TZ-reserved SEs (SE0 0x980000 and SE14 0x880000) are XPU-protected by TZ's
  signed devcfg; Linux can't reclaim them. Their GCC clocks enable fine, but the first GENI register read resets the
  phone (`archive/prototypes/qupprobe.c`).
- **Template persistence needs the Android HardwareAuthToken.** The TA stores a template only after an authorized
  enrol: the HAL passes a `hw_auth_token_t` that gatekeeper + keymaster HMAC with a key shared in the secure world.
  Doing it properly means standing up the gatekeeper/keymaster identity. **Never forge or guess the token** (that
  bypasses the matcher's own binding, and a guessed-key HMAC is refused anyway). mship.fingerprint 1.0 is a
  non-crypto unlock.
- Don't disassemble or RE the TZ image.

## Traps (each one resets the phone or kills the TA)

- The QUP firmware load breaks the Bluetooth UART's first setup if it runs before it (garbage frames, QCA crash-dump
  loops, once memory corruption and a panic at suspend). The module is blacklisted from DT autoload and loaded by
  `mship-fingerprint.service` once `hci0` is up. Root cause in the UART not found (its RCG registers don't change).
- Don't read the QUP0 wrapper's common registers (0x9c0000) or a serial engine's upper half (0x800+) from Linux:
  that reset the phone (2026-11-23), like reading the TZ-owned SE0/SE14.

- Never reload `fpc1541_tee` within a boot (rmmod + insmod): the second load sequence, with cmnlib, keymaster
  and the TA still resident in TZ, reset the phone (2026-11-23). Reboot instead.
- The TA allocates on every bio init and never frees: initialise once per TA instance (`mship-fingerprint`
  keeps `/run/mothership/fingerprint.ta`); a third init in one boot failed with -9, and the exhausted heap then
  failed the template DB transfer (db open -9).

- cmnlib is built into `tz.mbn` (tz_a segments at 0x1c301000 match `cmnlib_a`). Loading it from Linux without the
  u-boot region notify and the A6 resume handling resets TZ, so `load_cmnlib` is off by default. Load it through the
  raw path (`raw_start=1`): TZ then stages it from the secapp region without error. Never use the non-raw path
  (`load_cmnlib=1 raw_start=0`).
- Never send bio commands after a failed sensor_init: the TA data-aborts (NULL + 0x2c) and stays dead until reboot.
- Don't touch the FP SPI from Linux (GENI read of SE0/SE14 = reset), and don't write the secapp region
  0x82400000 from HLOS (reset). MEM_ASSIGN HLOS -> TZ of it returns 96 (HLOS isn't the owner).
- After a failed APP_START, TZ keeps the SHM bridge referenced: every later bridge create/delete returns EBUSY until
  reboot. Reboot between failed attempts (`no_bridge_delete=1` keeps the TZ log readable for one diagnostic run).
- NOTIFY_REGION from Linux with a struct pointer as arg0 is refused; it is done in u-boot (arg0 = the address).
- u-boot's env is compiled in (ENV_IS_NOWHERE): any u-boot change is an EDL reflash. The build needs
  `CONFIG_ENV_DEFAULT_ENV_TEXT_FILE="board/qualcomm/qcom-phone.env"`. hyp_b holds the FAST-notify +
  non-cached secapp remap build (`boot/u-boot-hyp.padded.img`).
- The driver carries bring-up knobs (`raw_start`, `start_x7`, `start_bridge`, `img_excl_mdt`, `ta_name`,
  `app_region*`, `region_*`, `notify_only`, `assign_region`); the defaults are the working values.
- When something works on stock but not at EL2, check the UEFI DXEs this chain skips (the DXE list is in the
  `xbl_a` UEFI volume: TzDxe, ScmDxe, GpiDxe ...).
