# GPU: Adreno 650 at EL2

**Works:** msm/freedreno on the host (OpenGL ES 3.2), VMs through virtio-gpu DRM native context, without a zap
shader.

**Not implemented:** secure mode / zap shader (only needed for protected content): TZ loads and authenticates the
zap shader with patch 0003, but the CP then faults on `CP_SET_SECURE_MODE`.

## Driver and firmware

- Driver: upstream `msm` (freedreno). Patch 0002 makes `msm.separate_gpu_kms` the default: the GPU is its own DRM
  device (card0, `renderD128`), the display is card1 ([display.md](display.md)).
- Firmware: `a650_sqe.fw` from linux-firmware (nio's own SQE v93 is too old for upstream, which needs >= 95) and the
  phone's `a650_gmu.bin` (GMU fw 2.1.8), both in the initramfs ([`boot/initramfs.json`](../boot/initramfs.json)).
- **No zap-shader node in the DT.** msm then logs "Zap shader not enabled - using SECVID_TRUST_CNTL instead" and
  writes `RBBM_SECVID_TRUST_CNTL=0` itself. Without QHEE the GPU is not locked to secure mode, so the write sticks
  and no SCM/PAS call is needed.
- Secure mode: patch 0003 makes Linux allocate PAS metadata from the SHM-bridge tzmem pool and bridge the image
  region, as QHEE does. TZ then loads and authenticates the zap shader (nio's and RB5's), but the CP faults on
  `CP_SET_SECURE_MODE` (opcode error `0x70E60001`). The zap files stay in the initramfs for that work.

## Userspace

- Mesa freedreno (`FD650`) for the host compositor; VMs use virtio-gpu DRM native context, their own Mesa
  (freedreno + turnip) on the host kernel driver:
  [mship.gpu](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.gpu-1.md).
- **msm GEM eviction must stay off** (`mship-gpu-noevict.service`, `msm.enable_eviction=N`): VMs map GPU buffers into
  the guest, and KVM faulting on a buffer evicted to swap kills the VM.
- Frequency floors from mship.power go to the GPU's devfreq `min_freq` ([system.md](system.md)).

## Traps

- `kmscube` in legacy mode treats readable stdin as "user interrupted!"; over non-interactive ssh run
  `sleep N | kmscube -D /dev/dri/card1`.
