# Fingerprint (FPC1541, behind TrustZone)

The sensor is an FPC1541 (FPC's TAC SDK; the stock TA calls itself `1541s_lenovo_nairobi`, and
`persist/fps/last_vendor_id` reads `fpc`). The stock DT also lists an `egistec,et516` alternative; this phone is the
FPC variant.

State (2026-11-15): the hardware and secure-app side works at EL2. The vendor TA loads and answers, the sensor
initialises over SPI, live captures work, and an enrol collects all its samples. A template can't be stored yet:
the TA wants an Android HardwareAuthToken for that, which is deferred to 1.x (see Decisions). The driver is
insmod-only; nothing is flashed or committed for it.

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
| QSEECOM app load/unload in `qcom_scm` | `kernel/patches/0029-firmware-qcom-scm-qseecom-app-load.patch` | works |
| QSEECOM calls with x7 = HLOS at EL2 | `kernel/patches/0030-qcom-scm-el2-qseecom-hlos-client.patch` | works |
| `/dev/fpc_tee` transport | `kernel/wip/fpc1541_tee.c`, `.h` (not built until the audio conflict is fixed) | works, insmod only |
| DT node (minimal) | `boot/nio-el2-display.dts` (`fingerprint`, `motorola,fpc1541-tee`) | flashed |
| Secure-app region notify | u-boot `arch_preboot_os()` in `boot/nio-uboot-local.patch` | flashed (`boot/u-boot-hyp.padded.img`) |
| Bring-up client | `archive/prototypes/fptool.c` | works |
| Load-path test tool | mothershipOS `crates/mship-devices/src/bin/fpc_test.rs` (`fpc-test`) | early tool |
| Contract | [mship.fingerprint-1.md](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.fingerprint-1.md) (1.0 = non-crypto unlock) | written |
| Host service, guest HAL | mothershipOS / VM repos | not started |

Hardware: IRQ tlmm gpio23 (sensor holds it high when it wants attention), reset gpio119, supply `pm8150a_l11`
(= pm8150l LDO11, also the panel's vdd, so it is already on). SPI = QUP SE14 (0x880000, wrapper QUP2, gpio40-43),
QSEE SPI device 15. gpio23/119 are outside the TZ `gpio-reserved-ranges` (28-31, 40-43). When the DT node has no
reset/IRQ, the driver falls back to gpio119/gpio23 (`fallback_reset_gpio`, `fallback_irq_gpio`).

Firmware (proprietary, local only, from the `modem_a` partition): the TA `fpctzapp.mdt/.bNN` installed as
`/lib/firmware/fpctzfingerprint.*` (the loader asks for that name), cmnlib64 and keymaster as `<name>.mbn`, and
`qcom/sm8250/nio/qupv3fw.elf` (from the `qupfw` partition).

## What made it work

Our chain (XBL -> TZ -> u-boot@EL2 -> Linux) skips QHEE and UEFI/ABL. UEFI normally does the QSEECOM setup and loads
the QUP firmware; three things replace it:

1. **Secure-app region notify, from u-boot.** UEFI's `LoadSecureApps` (TzDxe) announces the relocatable app region
   before Linux. u-boot does it in `arch_preboot_os()`, just before `bootm` enters the kernel:
   `SMC 0x72000105` (QSEE_OS / APP_MGR / cmd 5, SMC64, std call), arginfo 0x22 (RW, VAL), arg0 = region base
   0x82400000 (the address itself, no struct), arg1 = size 0x3a00000, x7 = HLOS (3). env `qsee_notify=0` skips it;
   `qsee_region_base/_size/_x7` override.
2. **The A6 resume token.** Yielding QSEE calls are preempted by normal-world IRQs: TZ returns a0 = INTERRUPTED (1),
   a1 = resume id, and a session token in **x6**. The resume must pass x6 back (`ARM_SMCCC_QUIRK_QCOM_A6`, as
   mainline `qcom_scm-smc.c`). The driver's raw calls go through `fpc_smc()` with that quirk. Without it APP_START
   failed at random points (TZ logged the resume as a failed SMC32 call `70020a 3`) and was long mistaken for a
   QHEE memory-protection wall.
3. **QUP firmware PIL, pas 19.** UEFI's GpiDxe loads `qupv3fw.elf` through TZ PAS, and TZ then programs the
   protocol firmware of the serial engines it owns, SE14 included. Without it the TA's SPI never clocks the sensor
   (sensor_init -1, gpio23 stays high). The driver does it at probe (`qup_pil`, default on): `qcom_mdt_load` into a
   DMA buffer -> `qcom_scm_pas_auth_and_reset(19)` -> `qcom_scm_pas_shutdown(19)`. Linux's own SEs (console UART,
   touch spi13, i2c15) keep working.

Also needed: patch 0030 (x7 = HLOS for QSEECOM owners at EL2, as patch 0011 for MEM_ASSIGN; with x7 = 0 every app
call returned -EINVAL), and patch 0029 sizes the image buffer and SHM bridge as `PAGE_ALIGN(mdt_len + img_len)`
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
  - db `4`: 6 size, 0xe open (dir @0xc, size @0x10), 0x10 read chunk, 0x11 write chunk (len @8, data @0xc,
    chunk <= 0xfff90), 0xf close.
  - hw auth `3,5`: needs keymaster's KEYMASTER_GET_AUTH_TOKEN_KEY (0x205).
- Status decode: if bits 26..30 are not 0 or 0x1f and status <= 0, error = -(bits 20..25).
- The IRQ wait is level based (gpio23 high), as the HAL's `fpc_irq_wait`, not edge based.

## How to test

```
insmod fpc1541_tee.ko load_cmnlib=1 load_cmnlib64=1 load_keymaster=1 raw_start=1   # qup_pil is on by default
fptool info        # build_info: JSON with FPC_BUILD_TYPE, date 2020-06-24; then sensor_init/bio_init
fptool enrol       # counts "remaining" down to 0 over ~20 touches; end_enrol then fails (HAT, see below)
fptool raw <group> <cmd> [words] | identify | test | talog
```
Expected today: `APP_MGR cmd 1: a0 0`, app id 1; sensor_init, bio_init, set_gid, load_empty_db and finger ids return
0; `end_enrol` / authorize_enrol fail with FPC_ERROR_STATE or token errors; identify returns a TA state error.

## Decisions

- **Path B (own normal-world driver over SPI) is closed.** `archive/prototypes/qupprobe.c` enables the GCC clocks of
  the TZ-reserved SEs (SE0 0x980000 and SE14 0x880000: all enable fine) and the first GENI register read resets the
  phone, every time. Both are XPU-protected by TZ's signed devcfg; Linux can't reclaim them.
- **Template persistence needs the Android HardwareAuthToken: deferred to 1.x.** The TA stores a template only
  after an authorized enrol: the HAL passes a `hw_auth_token_t` that gatekeeper + keymaster HMAC with a key shared in
  the secure world. Doing it properly means standing up the gatekeeper/keymaster identity. **Never forge or guess the
  token** (that bypasses the matcher's own binding, and a guessed-key HMAC is refused anyway). mship.fingerprint 1.0
  is a non-crypto unlock.

## Traps (each one reset the phone or killed the TA)

- cmnlib is built into `tz.mbn` (tz_a segments at 0x1c301000 match `cmnlib_a`). Loading it from Linux before the
  u-boot region notify and the A6 fix reset TZ, so `load_cmnlib` is off by default. The working sequence above
  loads it through the raw path (`raw_start=1`), and TZ then stages it from the secapp region without error. Don't
  use the non-raw path (`load_cmnlib=1 raw_start=0`).
- Never send bio commands after a failed sensor_init: the TA data-aborts (NULL + 0x2c) and stays dead until reboot.
- Don't touch the FP SPI from Linux (GENI read of SE0/SE14 = reset), and don't write the secapp region
  0x82400000 from HLOS (reset). MEM_ASSIGN HLOS -> TZ of it returns 96 (HLOS isn't the owner).
- After a failed APP_START, TZ keeps the SHM bridge referenced: every later bridge create/delete returns EBUSY until
  reboot. Reboot between failed attempts (`no_bridge_delete=1` keeps the TZ log readable for one diagnostic run).
- NOTIFY_REGION from Linux was always refused as tried (a struct pointer as arg0); it is done in u-boot now.
- u-boot's env is compiled in (ENV_IS_NOWHERE): any u-boot change is an EDL reflash. The build needs
  `CONFIG_ENV_DEFAULT_ENV_TEXT_FILE="board/qualcomm/qcom-phone.env"`. hyp_b holds the FAST-notify +
  non-cached secapp remap build (`boot/u-boot-hyp.padded.img`).
- Don't disassemble or RE the TZ image.
- The driver still carries the bring-up knobs (`raw_start`, `start_x7`, `start_bridge`, `img_excl_mdt`, `ta_name`,
  `app_region*`, `region_*`, `notify_only`, `assign_region`); the defaults are the working values.
- When something works on stock but not at EL2, check the UEFI DXEs our chain skips (the DXE list is in the
  `xbl_a` UEFI volume: TzDxe, ScmDxe, GpiDxe ...).

## Open

- **Blocked by audio:** loading `fpc1541_tee` breaks the speaker (no TERT_MI2S bit clock after its QUP firmware
  auth/reset; see audio.md Traps). The driver is in `kernel/wip` (not built) until that is fixed.

- Gatekeeper/keymaster identity and the HardwareAuthToken chain (1.x): enrol persistence, identify, HAT for Android
  keystore.
- Host service (`mship-fpd` or in mship-devices) owning `/dev/fpc_tee`, and the guest side (Android HAL, Linux
  fprintd driver) speaking mship.fingerprint.
- Build the driver into the host kernel image and add the full DT node (rail, reset, IRQ, pin states) instead of the
  fallbacks.
- Unverified: which of the cmnlib / cmnlib64 / keymaster loads are really needed for the TA (all three are in the
  working sequence; keymaster will be for the HAT).
- `fpc-test` still describes the early load-only flow; align it with `fptool` or drop it.

The session-by-session bring-up log is kept locally in `reports/fingerprint-sessions-2026-11.md` (local only, not in
git).
