# Debug UART (uart12)

The hardware serial console carries the Qualcomm boot log (PBL/XBL), u-boot and Linux. It is the out-of-band
channel when the phone resets or ends in EDL. `live.log` here (untracked) is the shared log of `mship-dev uart`
and `mship-dev sh`.

## The port

| Property | Value |
|----------|-------|
| SoC block | QUPv3 wrap1 SE4, GENI debug UART: `uart12: serial@a90000` (mainline `qcom,geni-debug-uart`) |
| MMIO base | `0x00a90000`, size `0x4000` |
| Clock / IRQ | `GCC_QUPV3_WRAP1_S4_CLK`; `GIC_SPI 357` |
| Linux | ttyMSM0, `earlycon=qcom_geni,0x00a90000` (u-boot bootargs, [docs/boot.md](../../docs/boot.md)) |
| Line settings | **115200 8N1**, no flow control |

## PC side

- Adapter: FTDI FT232 (`0403:6001`), usually `/dev/ttyUSB0`. The EDL QDLoader (9008) can bind ttyUSB0 too; they
  are not used at the same time.
- `mship-dev uart [device]`: a feeder that owns the port only while nothing else opens it (it steps aside for a
  `cat` or a capture and takes it back afterwards) and appends each line with a host timestamp to `live.log`; the
  display tails that log with the phone's USB mode (EDL / fastboot / adb / off). Keys: m writes a MARK line,
  r reopens the port, c clears, q quits. It survives the phone and the adapter going away.
- Plain capture:

```sh
stty -F /dev/ttyUSB0 115200 raw -echo cs8 -cstopb -parenb -crtscts clocal
cat /dev/ttyUSB0 > capture.bin &
```

## What it shows

PBL/SBL1 configure and clock the UART long before the hyp image is loaded, so XBL's log (`B/D/S` lines with
microsecond timestamps) comes out in the clear, including `Secure Boot: Off` on this unit and the hyp image load
(`QHEE Image Loaded, Delta - (<bytes>)`: ~1.5 MB with our u-boot in hyp_b, 444216 bytes for stock QHEE). On the
stock path UEFI/ABL follows with `[ms]`-bracketed lines (`UEFI Start` ... `Exit EBS`); on slot B u-boot's banner
follows `SBL1, End` directly.

## Printing from the hyp stage

Code running at hyp entry can print here, with three rules:

1. The base is `0x00a90000` (not `0xa9000000`).
2. Only the cold-boot CPU0 may touch it: hyp entry runs on every CPU power-on, and the UART clock is gated at
   runtime, so a secondary CPU would hang the bus.
3. Reset the GENI serial engine before TX: cancel, then abort the SE, set FIFO mode + TX packing again, then
   `UART_START_TX`.
