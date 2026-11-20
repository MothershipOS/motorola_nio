# Audio

**Works:** the ADSP at EL2 without QHEE; speaker with Awinic SKT protection, earpiece, main and second mic, headset
mic and jack detection, on the host and in PixelOS (mship.audio); DP audio ([usb.md](usb.md)).

**Needs work:**
- Headphone playback is routed but not confirmed by ear (the jack can fall back to unplugged after a "cross
  connection, Plug type 4" detection).
- The S16-only restriction for the speaker front end is only a WirePlumber rule, not enforced in the kernel.
- ADSP stop/restart: QHEE's tear_down (ClockReset(0)) is not ported, only pas_shutdown.
- The fingerprint driver (not built) and the speaker conflict: loading it kills the speaker (see Traps).

**Not implemented:** hardware/UCM volume control (PipeWire soft volume); speaker Re recalibration (factory value
only); CDSP is not started (QHEE likely brings it up the same way as the ADSP: check its subsystem table first).

| Path | Hardware | State |
|---|---|---|
| Speaker | AW882xx amp on TERT_MI2S, Awinic SKT protection in the ADSP | works, stock gain |
| Earpiece | WCD9380 EAR output | works (PixelOS call mode) |
| Main + second mic | WCD9380 AMIC3 + AMIC1 | works |
| Headset mic + jack | WCD9380 AMIC2, MBHC | works |
| Headphones | WCD9380 HPHL/HPHR | routed; by-ear check open |

## ADSP at EL2 (patch 0013)

On stock, QHEE (not TZ) starts the LPASS Q6: its `pil_auth_reset_api_ns` runs memAssign -> TZ auth_and_reset ->
bringUp. TZ only authenticates and leaves the core stopped (symptom: auth 0, ready -110, zero IRQs). Linux does
QHEE's part. Four things are needed, and any one wrong resets the SoC:

1. **LPASS bring-up in `qcom_q6v5_pas`** after auth_and_reset (pas 1): the register sequence of QHEE's
   `lpass_bring_up` (ClockSetup(0) + RST_EVB + ClockEnable(0)), as mainline sc7280 `adsp_start`. Boot vector =
   `mem_phys` 0x8a100000, **not** `mem_reloc` 0x89500000 (the ELF link address; the Q6 executing there resets the
   SoC). The bring-up only runs when items 2 and 3 are in the DT.
2. **apps SMMU stream 0x1800**: the Q6 fetches as SID 0x1800. `iommus = <&apps_smmu 0x1800 0>` on
   remoteproc@17300000, and `qcom,sm8250-adsp-pas` in arm-smmu-qcom's identity list. Unmatched -> reset in ~250 ms.
3. **CMD-DB shared HLOS+ADSP RO before the SHM bridge is enabled** (`mothership,el2-cmdb-share-adsp` on
   /firmware/scm). After bridge enable TZ refuses it (TZ30). kexec keeps the bridge enabled: test this from a cold
   boot.
4. **SMEM ADSP<->SLPI partition** 0x80a73000+0xc000 (HLOS R, ADSP RW, SLPI RW) in el2-mem-assign.

Register sequence reference: the stock hyp image (load address 0x80040000) has a subsystem table at 0x80095b98;
entry 1 (ADSP) -> bring_up 0x8004f200, tear_down 0x8004f288, mem_assign 0x8004f2cc (LPASS AON CBCRs, Q6SS
XO/SLEEP/CORE CBCRs, RST_EVB = carveout >> 4, CORE_START, BOOT_CMD, poll BOOT_STATUS). CDSP is in the same table.

Groundwork patches: 0011 (MEM_ASSIGN with x7 = HLOS VMID at EL2; x7 = 0 gives raw -6) and 0012 (SMEM sharing).
Patch 0013 holds all three ADSP duties.

Firmware: stock `adsp.mdt` + `b00-b18` in `/lib/firmware/qcom/sm8250/nio` (proprietary, local only).

## Sound card

`sm8250-sndcard` "mothership-nio-speaker", DT in `boot/nio-el2-display.dts`. UCM in
`rootfs/usr/share/alsa/ucm2/conf.d/sm8250/` (needs `alsa-ucm-conf`), WirePlumber rules in
`rootfs/etc/wireplumber/wireplumber.conf.d/50-nio-speaker.conf`.

| PCM | Front end | Back end | Use |
|---|---|---|---|
| hw:0,0 | MultiMedia1 | TERT_MI2S_RX (0x1004) | speaker |
| hw:0,2 | MultiMedia3 | RX_CODEC_DMA_RX_0 | earpiece or headphones |
| hw:0,3 | MultiMedia4 | TX_CODEC_DMA_TX_3, 2 ch | mics |

All three routes are set by the UCM verb, not by devices (see traps). All LPASS macros (RX/TX/VA), both
SoundWire masters, LPI pinctrl and the codec probe fine at EL2 with the ADSP up.

## Speaker and SKT protection (patch 0022)

Amp: Awinic AW882xx (chip ID 0x1852) on i2c15 @0x34, reset tlmm 139, irq tlmm 138, driver
`snd-soc-aw882xx` (patch 0031, `sound/soc/codecs/aw882xx.c`, compatible `awinic,aw882xx`, register profile from
`firmware-name` + efuse calibration). I2S: TERT_MI2S, gpio133/135/137 +
SD1 data out, SD0 = **gpio134** (amp V/I feedback in; stock `tert_mi2s_sd0`).

As on stock, Awinic SKT (`skt3_v0.1.9`, `capi_v2_skt_effect` in `adsp.b11`) protects the speaker in the ADSP:

- q6core registers the ACDB custom topologies (AVCS v2) at probe, and retries if that fails.
- TERT_MI2S_RX starts with topology 0x1000FF01 = SKT RX module 0x10013D01, then gets the ACDB speaker tuning
  (RX_SET_ENABLE, RX_PARAMS 2036 B) and the factory Re (param 0x10013D1B, 29747 = 7.26 Ω in q12, from persist
  `aw_cali.bin`).
- TERT_MI2S_TX (0x1005, SD0, 2 ch S32, same clocks) then starts as the V/I feedback port: topology 0x1000FF00 =
  SKT TX module 0x10013D00 instance 0x8000 (TX_SET_ENABLE), plus AFE_MODULE_FEEDBACK /
  AFE_PARAM_ID_FEEDBACK_PATH_CFG -> 0x1004, channels V = 1, I = 2.
- Calibration blobs: `qcom/sm8250/nio/nio-*.bin`, extracted from the stock ACDB with
  `archive/prototypes/audio/acdb_extract.py`.
- The back end is mono S32 (DT flag `mothership,tert-mi2s-s32-mono`; SKT takes only 16 or 32 bit).

Safety rules in code:
- q6afe-dai refuses to start a protected port (one with `mothership,feedback-dai`) unless both the custom
  topology/cal and the feedback port start. There is no unprotected fallback.
- After start it reads the first cal parameter back from each port. The DSP accepts an unregistered topology ID
  without error and runs its default topology (no SKT), so the read-back is the real check.
- aw882xx keeps VOL at -36 dB while muted and on any 16-bit route. Only after unmute on the 32-bit protected
  route does it fade to the profile gain (VOL 0x00 = 0 dB) in 6 dB steps. Mute puts it back to -36 dB.
- **Never give the amp full gain on a path that can run without SKT.**

Reference values: Re 7.04 Ω at 18 °C, F0 917 Hz. Under sustained -12 dBFS white noise the coil goes from 24 to
43 °C in 10 s with Re tracking (7.24 -> 7.85 Ω) and no amp fault bits. The limiter has not been driven.

## Earpiece

The WCD9380 codec's EAR output, not a second amp (stock mixer_paths "handset"). MultiMedia3 -> RX_CODEC_DMA_RX_0
-> RX macro -> RX SoundWire (soundwire@3210000) -> WCD9380 RX device -> EAR. The codec also needs its TX device on
the TX SoundWire to bind. Codec node as sm8250-mtp (reset tlmm 32, 1.8 V S4A supplies). UCM device "Earpiece":
stock control names translated to mainline (RX_MACRO RX0 MUX AIF1_PB, RX INT0_1 MIX1 INP0 RX0, RX INT0 DEM MUX
CLSH_DSM_OUT, HPHL/CLSH port switches, RDAC3_MUX RX1, EAR_RDAC Switch). EAR_PA Volume is at its max (+6 dB).

## Microphones

One capture PCM with two channels, two decimators (channel 1 = DEC0, channel 2 = DEC1), mic bias from BOB at
2.8 V (stock `qcom,cdc-micbias*-mv`). Mics as stock nio wires them (AMIC1..4 on MIC BIAS1..4):

| Mic | Codec input | UCM device, channel |
|---|---|---|
| main (bottom) | AMIC3 = ADC2 input 3 | "Mic", ch 1 |
| second (noise cancelling) | AMIC1 = ADC1 | "Mic" and "Headset Mic", ch 2 |
| headset | AMIC2 = ADC2 input 2, ADC2 Volume 12 | "Headset Mic", ch 1 (JackControl "Mic Jack") |

Main and headset mic share ADC2, so the two UCM devices exclude each other.

## Headset jack and headphones

- Detection: WCD938x MBHC through the card's "Headset Jack" input. The window depends on the mic bias: for 2.8 V
  use stock's 2700/116 mV (`qcom,mbhc-headset-vthreshold-microvolt = <2700000>`,
  `qcom,mbhc-headphone-vthreshold-microvolt = <116000>`, in `nio-el2-display.dts`). sm8250-mtp's 1.7 V/50 mV values
  read a real headset as "cross connection, Plug type 4" (line-out, no mic).
- Headphones: UCM device "Headphones" on hw:0,2 (conflicts with "Earpiece"), JackControl "Headphone Jack", mainline
  wcd938x HPHL/HPHR sequences.
- The card profile follows the jack: `mship-audio` (mothershipOS `crates/mship-devices/src/bin/audio.rs`) watches the
  jack input (EVIOCGSW) and switches the profile to {Headphones | Earpiece} x {Headset Mic | Mic}.

## VMs (mship.audio)

Contract: [mship.audio-1.md](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.audio-1.md).
Six guest PCMs (speaker, earpiece, headset, main mic = `Mic` source FL, back mic = its FR, headset mic =
`Headset_Mic` source FL) and the jack. Host sinks/sources per item: `rootfs/etc/mothership/audio.json`. The items
are hot-pluggable: they can be lent to and taken from a running VM, and the service may start late or restart. New
outputs start at full volume (`device.routes.default-sink-volume = 1.0`): the VM sets the volume. Unplugging pauses
media in Android (ACTION_AUDIO_BECOMING_NOISY), as on a phone. PixelOS earpiece test: MODE_IN_COMMUNICATION ->
PCM 1 -> Earpiece sink.

## How to test

- Sinks/sources: `wpctl status` shows "Built-in Audio Speaker", "... Earpiece", "... Microphone".
- Live SKT state while playing on the speaker:
  `echo "20 0x10013d01 0 0x10013d21 24" > /sys/kernel/debug/q6afe-dai/port_param` (dai 20 = TERT_MI2S_RX).
  Real-data word 0 = live Re (q12), word 1 = voice-coil temperature (°C). A constant 25 °C (the default) or Re 0
  means SKT gets no V/I: it is running unprotected.
- Protection refusal: without `nio-avcs-topologies.bin` (move it away, reboot) playback must be refused and the amp
  stay muted.
- Mic: play 440 Hz on the speaker and record; the main mic shows the tone ~53 dB above silence.
- Amp alive: SYSST 0x0811 (PLL locked + switching) during playback.

## Traps

- **The fingerprint driver's QUP firmware load kills the speaker.** TZ's QUPv3 firmware auth/reset (PAS 0x13, what
  stock UEFI does before Linux) leaves TERT_MI2S without a bit clock: the AW882xx PLL never locks, every unmute fails
  with -110, SKT reads Re 0 / 25 °C. Codec-path audio (mics) keeps working. Not the cause: the TA load alone, the
  pins (TLMM), the image's memory placement, the PAS shutdown; loading it before the ADSP does not help. Unknown:
  what stock's later boot (QHEE's ADSP bring-up) restores. Until fixed the fingerprint driver is not built
  (kernel/wip).
- **Front end must be S16.** With a 24-bit front end (PipeWire picks S24_32LE by default) the speaker is very
  quiet and SKT gets no usable V/I (Re 0, 25 °C): unprotected. `50-nio-speaker.conf` forces S16LE on the speaker
  sink. A raw ALSA client opening the PCM as S24 still gets the bad path.
- `afe_param_id_feedback_path_cfg` layout: minor_version **first**, then dst_portid, num_channels, chan_info[4].
  With minor_version last the DSP rejects it (APR error 2) and SKT TX refuses DEVICE_START ("SP TX: failed Feedback
  info not yet rcvd!").
- gpio136 has no `mi2s2_data0` function ("invalid group"): SD0 is gpio134.
- q6core's topology registration can fail (`memory map failed -5`), and playback would then run unprotected. q6core
  retries; the read-back catches it either way.
- `rmmod`/`insmod` of q6afe unregisters the APR AFE service until reboot. Test q6 changes with a new boot image (the
  modules ship in it).
- Reloading `snd_soc_wcd938x` breaks the codec's SoundWire interrupts (no MBHC events until reboot). Test codec DT
  changes with a boot-time overlay or the real DT.
- Runtime DT overlays for APR DAIs must be applied before the ADSP starts (else the new DAI devices get the wrong
  parent: q6afe NULL oops). Overlays prepend new children, so card links land before FE links and the card fails
  with -19: test card changes in the real DT. In the DT, FE links come before BE links.
- Decimator DEC0/DEC1, not stock's DEC2/DEC3: the back end runs the codec DMA port with 2 channels (mask 0x3);
  with DEC2 every ASM read answers ADSP_ENOTREADY (arecord EIO after 0.7 s).
- A DPCM front end without a connected back end cannot be opened, and PipeWire's probe then drops the sink/source
  or the whole UCM profile ("Dummy Output" only). So routes live in the verb. Devices that share a route or switch
  (earpiece/headphones: MultiMedia3, HPHL/CLSH) must not disable it in their DisableSequence: a profile switch
  enables the new device, then disables the old one ("playback open failed: Invalid argument").
- Without alsa-ucm-conf PipeWire's fallback profile is "unavailable" (the card's Headset Jack).
- On the first boot after flashing PipeWire can offer only off/pro-audio: restart it.
- **Never read Q6/LPASS registers directly (/dev/mem): it resets the phone.** TLMM writes (0x0f100000 + gpio *
  0x1000) are fine for pin-mux tests.
- After hand-poking, the amp can answer I2C with garbage (ID 0x0800) until a reboot; a failed probe then holds it
  in reset.
- arm64 `kexec_file` ignores `--dtb` (reuses the running DT); legacy `kexec -c` resets the phone.
