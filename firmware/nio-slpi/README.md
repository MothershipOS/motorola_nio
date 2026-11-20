# nio SLPI (sensor DSP) firmware

Stock `slpi.mdt` + `slpi.b00`-`b20` (and `slpir.jsn`, `slpius.jsn`) from the stock `modem_a` partition (`/image`),
proprietary: kept local only, checksums in `SHA256SUMS`. On the phone: `/lib/firmware/qcom/sm8250/nio/` (the DT's
`firmware-name = "qcom/sm8250/nio/slpi.mdt"`). Started at EL2 by kernel patch 0032 (see docs/sensors.md).
