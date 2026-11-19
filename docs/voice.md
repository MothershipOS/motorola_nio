# Call audio (voice) on the nio

Status (2026-11-18): **not working; research done, plan below.** Calls are signalled through mship.modem (dial, ring,
answer, hang up); there is no speech path.

## How speech flows (SM8250 + external SDX55, Qualcomm "fusion")
Verified from the vendor kernel (LineageOS `android_kernel_motorola_sm8250`, `techpack/audio`), its device trees,
the nio audio HAL configs and the nio ADSP / SDX55 firmware strings:

- **No I2S/PCM wire for voice.** The vocoder (CVD: MVM / CVS / CVP services) runs on the **SM8250 ADSP**; the SDX55
  image has no CVD (its voice stack VS only controls one).
- **Speech frames cross PCIe through a 128 KiB "mailbox" in SM8250 DDR** (`kona.dtsi` `mailbox_mem`: no-map,
  below 4 GiB, 4 MiB aligned). The ADSP reaches it through its SMMU (audio SID in IOVA bits 32+), the SDX55 by
  PCIe DMA.
- **`voice_mhi`** (`techpack/audio/dsp/voice_mhi.c`, DT `qcom,voice-mhi-audio`): maps the region for both sides,
  then sends APR MVM `VSS_IPKTEXG_CMD_SET_MAILBOX_MEMORY_CONFIG` (0x0001333B: ADSP address, PCIe address, size).
  It binds MHI channel 80 `AUDIO_VOICE_0` only for the "SDX55 up" event, the DMA device and a power vote held
  for each call. ADSP log on failure: "Memory config not set by HLOS".
- **The SDX55 talks to the ADSP's CVD directly**, APR over an IPC router link the ADSP runs over its own MHI
  channels (`ADSP_0..3` = 50, 51, 70, 71, offload channels; event rings 4/5 client-managed). The host only relays
  that link's control: `mhi_satellite` (glink channel `mhi_sat`: context updates, channel start/reset, IOMMU
  maps). Downstream qrtr does not forward between the ADSP and the SDX55; mainline qrtr forwards nothing.
- **Per call, the HLOS** (Android: RIL `setParameters("vsid=0x11C05000;call_state=2")` → HAL opens the
  VoiceMMode1 PCMs → `voc_start_voice_call`): MHI vote; passive MVM session "11C05000" and passive CVS; dual
  control; CVP full-control session V3 on the codec ports (handset: RX_CDC_DMA_RX_0 / TX_CDC_DMA_TX_3, speaker:
  TERT_MI2S_RX on nio) with endpoint media info, topology commit, enable; attach; START_VOICE. The modem's VS
  creates its own CVS and drives the stream.

## Mainline state
- No q6voice / q6mvm / q6cvs / q6cvp upstream. Out of tree: msm8916-mainline (Stephan Gerhold), generic APR,
  passive MVM, CVP V2, MI2S ports only, no mailbox, no MHI.
- Mainline MHI (`pci_generic` SDX55 config) has neither channel 80 nor the ADSP satellite channels, and the core
  has no offload / satellite support.

## Plan
1. **CVD probe and loopback, no modem:** APR services 9 (MVM), 0xA (CVS), 0xB (CVP) on our ADSP; version query;
   a local full-control session with CVP on the codec DMA ports, CVS in loopback. Proves the vocproc / AFE path.
2. **Mailbox:** reserve the region, map it for the ADSP SMMU and the PCIe device, send 0x1333B after the ADSP
   and the SDX55 are up (and after either restarts).
3. **ADSP ↔ SDX55 link (critical path):** watch for the ADSP opening glink `mhi_sat`; implement the satellite
   relay (offload channels 50/51/70/71, event rings 4/5, channel 80 in our SDX55 channel config), or try QRTR
   forwarding between the ADSP and SDX55 endpoints first (cheaper, may not satisfy the firmware). Success: the
   SDX55 sees the ADSP's services, servreg `avs/audio` → `msm/adsp/audio_pd` resolves.
4. **Per call** (mship-modem knows the call state from QMI VOICE; the audio side is mship.audio's): vote, start
   the codec ports, the session sequence above, VSID 0x11C05000; teardown in reverse.
5. Calibration later (topology none / SM_ECNS without ACDB first).

Risks: the satellite MHI work is undocumented and invasive; the SDX55 may insist on channel 80 and the ADSP
channels existing before it starts voice; VFR / AVTimer timing over PCIe; CVD rejecting a V2 create; SMMU mappings
at EL2 without QHEE; the modem waiting on the ADSP audio PD over servreg.

Sources: research clones in the session scratchpad (vendor kernel `techpack/audio/dsp/{voice_mhi,q6voice}.c`,
`asoc/msm-pcm-voice-v2.c`, `drivers/bus/mhi/devices/mhi_satellite.c`, `net/qrtr/qrtr.c`; DT
`kona.dtsi` / `kona-mhi.dtsi` / `kona-audio.dtsi`; LineageOS `android_device_motorola_nio/audio`;
`android_hardware_qcom_audio` `hal/voice*.c`; msm8916-mainline `sound/soc/qcom/qdsp6/q6voice*.c`).
