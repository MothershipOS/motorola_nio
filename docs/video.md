# Video decode (Venus / iris2)

Hardware decode works at EL2 without the stock hypervisor (QHEE), on the host and in PixelOS. The host driver is
mainline `qcom-venus`; it registers a `qcom-venus-decoder` and a `qcom-venus-encoder` V4L2 node and decodes H.264,
HEVC, VP9, VP8 and MPEG-2 (4K H.264 verified on the host). PixelOS uses it for H.264, HEVC (Main), VP9 (profile 0)
and VP8, zero copy.

## Why the no-TZ path

The stock bring-up programs a secure-SID register block at 0x0aac2000 (Venus wrapper + 0x2000) that only the stock
hypervisor's bus identity may write. From our EL2 those writes are dropped silently, and releasing the Venus CPU
without them resets the SoC instantly with no diagnostic. Every route to that block was ruled out (power, the full
register-interface clock tree incl. the QMIP AHB clocks, CPU identity, MMU memory type, every SCM/MEM_ASSIGN path;
the reset prints nothing even on the hardware UART). The wall is bypassed, not beaten.

Mainline brings Venus up on sc7180/sc7280 without TrustZone through a `video-firmware` DT subnode
(`drivers/media/platform/qcom/venus/firmware.c`): the driver sets `use_tz = false`, loads the firmware itself
(`qcom_mdt_load_no_init`), maps it for the firmware's own SMMU stream and releases the core, never touching the
secure-SID block. sc7280 is iris2_1, the same core family as our iris2. Patches 0020 and 0024 adapt it to
sm8250.

Two pieces make it work on the nio:

1. **Non-secure firmware.** The stock `venus.mdt` (modem partition) is the signed secure PAS build and resets the SoC
   on core release. We use the upstream reference blob, linux-firmware `qcom/vpu-1.0/venus.mbn`
   (VIDEO.VPU.1.0-00119): staged in `firmware/nio-venus/venus.mbn`, installed as
   `/usr/lib/firmware/qcom/sm8250/nio/venus-vpu.mbn`, shipped in the host initramfs (`boot/initramfs.json`). Same
   core, entry 0x0f500000.
2. **The firmware's SMMU streams.** The nio firmware fetches with SIDs {0x2102, 0x2502}: the subnode maps
   `<&apps_smmu 0x2102 0x400>` (mask 0x400 covers both; disjoint from the codec data streams 0x2100/0x2500 of the
   main node). The sc7180/sc7280 "base + 0x42" convention (0x2142) is wrong here: it faults on 0x2102.

## Configuration

The Venus node (the `&venus` stanza of `boot/nio-el2-display.dts`, the board DT in the FIT; the ABL-path
`kernel/dts/sm8250-motorola-nio.dts` carries the same stanza) has `status = "okay"`, `firmware-name = "qcom/sm8250/nio/venus-vpu.mbn"` and
`video-firmware { iommus = <&apps_smmu 0x2102 0x400>; }`. Venus probes at boot.

## PixelOS (mship.video)

The guest gets the host decoder through virtio-media (crosvm `--v4l2-proxy=/dev/<qcom-venus-decoder>`) and
`external/v4l2_codec2` as Codec2 components over the AIDL HAL. Bitstream goes through MMAP buffers (copied); frames
are the app's gralloc buffers (virtio-gpu blobs) written by Venus directly. Measured: 1080p ~290-400 fps, 4K
~110-120 fps; Instagram VP9 at ~7% CPU against ~48% for the software decoder. Details, patches and traps:
[pixelOS_16_VM docs/android-vm.md, "Hardware video decode"](https://github.com/MothershipOS/pixelOS_16_VM/blob/main/docs/android-vm.md#hardware-video-decode-mshipvideo).

## How to test

- Resolve the node by name, not index: `grep -l qcom-venus-decoder /sys/class/video4linux/video*/name`.
- H.264 on the host: `v4l2-ctl --stream-from` with a raw `.h264` file.
- HEVC/VP9: feed whole frames (the PixelOS `VDec` tool or another frame-splitting client), see traps.

## Traps

- The `/dev/videoN` index changes between boots (decoder and encoder race to register).
- HEVC: a buffer that holds only VPS/SPS/PPS (+SEI) is swallowed: no source-change event, no buffer back. Send the
  headers together with the first picture (PixelOS v4l2_codec2 patch 0009). H.264 accepts header-only buffers.
- `v4l2-ctl --stream-from` only splits H.264 into frames. HEVC/VP9 files go in as `sizeimage` (2 MB) slices, so only
  each slice's first frame decodes and the rest come back "P-frame, error": a test artifact, not a decoder fault.
- If a firmware update changes the SIDs, the core faults on the new stream and the SoC resets: find the SID from the
  apps-SMMU GFSR/GFSYNR1 (GR0 0x15000000) before the reset, as the bring-up did (git history: patch 0023).

## Open

- The encoder node registers but is untested.
- The stock secure firmware (and with it any secure/DRM decode) stays unusable at EL2.
