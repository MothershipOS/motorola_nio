# motorola_nio/archive/: reference tools, not part of the build

Nothing here describes the current system; `docs/` does. Bring-up history (the PORT-NOTES diary, EL1/QHEE-era plans,
EL2 debugging runs) is in git history only.

| Dir | What |
|---|---|
| `prototypes/` | one-off bring-up, measurement and reverse-engineering tools, kept as written ([README](prototypes/README.md)) |
| `qhee-analysis/` | offline analysis + emulation of Qualcomm's hypervisor (QHEE) and the XBL/TZ handoff. Still useful when a remote processor needs a QHEE replacement (see `docs/audio.md`) |
| `kvmtool-bringup/` | the first kvmtool guest (source and initrd untracked) |
