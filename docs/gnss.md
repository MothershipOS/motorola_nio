# GNSS (GPS)

The GNSS engine runs from the host (2026-10-27): NMEA and the satellite list arrive. No fix has been tested yet
(indoors only), and there is no service or VM handle.

## Where it is

The engine is in the SDX55 modem (the SM8250 has no modem of its own), offered as QMI LOC (service 16, v2) on QRTR
node 3, next to the services `mship-modem` already uses. Its RF path is the modem's SDR865
(`rfc_card_gnss.cpp: GNSS L1 sig path is 247`). Nothing on the host side (regulator, GPIO, DT node) is needed.

## What a session needs

1. **Unlock the engine.** It ships locked for mobile- and network-initiated sessions (`tm_pdapi_iface.c: MI GPS is
   locked`, lock type 3) and ends every session at once. Stock Android clears it at boot (gps.conf `GPS_LOCK`):
   `qmicli -d qrtr://3 --loc-set-engine-lock=none`. A service should set it at every start (persistence over a
   modem restart is unchecked).
2. **One client for the whole session.** LOC state is per client, and a QRTR client ends with its socket (the
   modem logs `locQmiShimClientDisconnectCb` and stops). In one process: register events (position report, NMEA,
   satellite info, engine state, inject-time request), set NMEA types (GGA, RMC, GSA, GSV), start (periodic,
   1000 ms). In Python keep references to bus/node/device/client.
3. **Answer the time request.** The engine asks for UTC (`inject-time-request`, time.xtracloud.net): inject the
   host clock (Inject UTC Time). Results of LOC requests arrive as indications, not in the response.

A 2-minute indoor session with these: 836 NMEA sentences, 13 GPS satellites listed (from almanac, no signal),
120 position reports without a fix. XTRA (predicted orbits) is not set up (`loc_xtra: Error 14346`), so a cold
start takes minutes.

## Tools

`archive/prototypes/modem/`:
- `gnss-probe.py`: the session above (libqmi GI).
- `f3log.py` + `f3dec.py`: the modem's F3 debug log, decoded with `image/sdx55/qdsp6m.qdb` from the stock `modem_a`
  partition (zlib from offset 0x40; QShrink-4 packets: cmd 0x99, hash at offset 12, args from 18, byte 2 =
  count << 4 | size).

## Open

1. Location client in `mship-modem` (QMI LOC over QRTR: unlock, time injection, NMEA/position stream), contract
   `mship.gnss`, handover item "location" (one VM at a time).
2. Ubuntu guest: NMEA over a virtio console into gpsd or GeoClue.
3. Android guest: Cuttlefish's GNSS HAL already reads location from the host over a virtual console; feed it real
   NMEA.
4. XTRA download for fast fixes.
5. A first outdoor fix.
