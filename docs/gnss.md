# GNSS (GPS)

**Works:** the GNSS engine is the handle `gnss:0` (hardware item `location`, contract
[mship.gnss](https://github.com/MothershipOS/mothershipOS/blob/main/docs/contracts/mship.gnss-1.md)), served by
`mship-gnss`: the host keeps the engine unlocked, injects time and XTRA (Inject XTRA Data 0xA7), and sends the
holder (PixelOS, or the host's own clients) standard NMEA epochs. NMEA and the satellite list arrive. The handle is
hot-pluggable: it can be lent to and taken from a running VM, and the service may start late or restart.

**Needs work:** no position fix verified yet (tested indoors only).

**Not implemented:** the Ubuntu guest (planned: a named virtio-console port into gpsd, with a device hook for
START/STOP); the guest's network location as position assistance; SUPL.

## Where it is

The engine is in the SDX55 modem (the SM8250 has no modem of its own), offered as QMI LOC (service 16, v2) on QRTR
node 3, next to the services `mship-modem` uses. Its RF path is the modem's SDR865
(`rfc_card_gnss.cpp: GNSS L1 sig path is 247`). Nothing on the host side (regulator, GPIO, DT node) is needed.

## What a session needs

1. **Unlock the engine.** It ships locked for mobile- and network-initiated sessions (`tm_pdapi_iface.c: MI GPS is
   locked`, lock type 3) and ends every session at once. Stock Android clears it at boot (gps.conf `GPS_LOCK`):
   `qmicli -d qrtr://3 --loc-set-engine-lock=none`. Set it at every service start (persistence over a modem restart
   is unchecked).
2. **One client for the whole session.** LOC state is per client, and a QRTR client ends with its socket (the
   modem logs `locQmiShimClientDisconnectCb` and stops). In one process: register events (position report, NMEA,
   satellite info, engine state, inject-time request), set NMEA types (GGA, RMC, GSA, GSV), start (periodic,
   1000 ms).
3. **Answer the time request.** The engine asks for UTC (`inject-time-request`, time.xtracloud.net): inject the
   host clock (Inject UTC Time). Results of LOC requests arrive as indications, not in the response.
4. **Predicted orbits (XTRA).** Get Predicted Orbits Data Source (0x36) names the servers (`xtrapath*.izatcloud.net`);
   the SDX55 takes the file (~43 KB) as Inject XTRA Data (0xA7) in parts and refuses Inject Predicted Orbits Data
   (0x35, `QMI_ERR_NOT_SUPPORTED`). With it the engine lists about 30 GPS, GLONASS and Galileo satellites right after
   start.

What the engine reports: GLONASS satellites in the SV info list by slot (1-24, system 5), not 65-96; the position
report's satellites-used list uses the global numbering. The SV info indication also carries TLVs 0x11-0x13 that
libqmi doesn't describe (larger entries: probably per-signal data).

## Tools

`archive/prototypes/modem/`:
- `gnss-probe.py`: a session as above (libqmi GI). In Python keep references to bus/node/device/client.
- `f3log.py` + `f3dec.py`: the modem's F3 debug log, decoded with `image/sdx55/qdsp6m.qdb` from the stock `modem_a`
  partition (zlib from offset 0x40; QShrink-4 packets: cmd 0x99, hash at offset 12, args from 18, byte 2 =
  count << 4 | size).
