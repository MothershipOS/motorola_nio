#!/usr/bin/env python3
"""Throwaway: talk to the SLPI's sensor service (QMI service 400 over QRTR) with hand-encoded SEE protobufs.
usage: ssc-probe.py list            every data type's sensors with name/vendor/type/rates
       ssc-probe.py stream <type> [rate_hz] [seconds]
QMI: request 0x20 (TLV 0x01 = u16 length + sns_client_request_msg, 0x10 use jumbo), indications 0x21/0x22
(TLV 0x01 client id u64, 0x02 = u16 length + sns_client_event_msg)."""
import socket, struct, sys, time

AF_QIPCRTR = 42
SNS = 400
SUID_SENSOR = (0xabababababababab, 0xabababababababab)

# ---------------------------------------------------------------- protobuf (proto2 wire format)
def varint(v):
    out = b""
    while True:
        b = v & 0x7f; v >>= 7
        out += bytes([b | (0x80 if v else 0)])
        if not v: return out

def key(field, wt): return varint(field << 3 | wt)
def f_varint(field, v): return key(field, 0) + varint(v)
def f_fixed32(field, v): return key(field, 5) + struct.pack("<I", v)
def f_fixed64(field, v): return key(field, 1) + struct.pack("<Q", v)
def f_float(field, v): return key(field, 5) + struct.pack("<f", v)
def f_bytes(field, b): return key(field, 2) + varint(len(b)) + b

def decode(b):
    """-> list of (field, wiretype, value)"""
    out, i = [], 0
    while i < len(b):
        k = 0; s = 0
        while True:
            c = b[i]; i += 1; k |= (c & 0x7f) << s; s += 7
            if not c & 0x80: break
        f, wt = k >> 3, k & 7
        if wt == 0:
            v = 0; s = 0
            while True:
                c = b[i]; i += 1; v |= (c & 0x7f) << s; s += 7
                if not c & 0x80: break
        elif wt == 1: v = struct.unpack_from("<Q", b, i)[0]; i += 8
        elif wt == 5: v = b[i:i + 4]; i += 4
        elif wt == 2:
            n = 0; s = 0
            while True:
                c = b[i]; i += 1; n |= (c & 0x7f) << s; s += 7
                if not c & 0x80: break
            v = b[i:i + n]; i += n
        else: raise ValueError(f"wire type {wt}")
        out.append((f, wt, v))
    return out

def suid_msg(suid): return f_fixed64(1, suid[0]) + f_fixed64(2, suid[1])

def request(suid, msg_id, payload=b"", batch=None):
    std = b""
    if batch is not None: std += f_bytes(1, f_varint(1, batch))
    if payload: std += f_bytes(2, payload)
    susp = f_varint(1, 1) + f_varint(2, 1)  # APSS, no wakeup
    return f_bytes(1, suid_msg(suid)) + f_fixed32(2, msg_id) + f_bytes(3, susp) + f_bytes(4, std)

# ---------------------------------------------------------------- QMI over QRTR
class Client:
    def __init__(self):
        self.s = socket.socket(AF_QIPCRTR, socket.SOCK_DGRAM)
        self.node, self.port = self.lookup()
        self.txn = 0

    def lookup(self):
        s = socket.socket(AF_QIPCRTR, socket.SOCK_DGRAM)
        me = s.getsockname()
        s.sendto(struct.pack("<5I", 10, SNS, 0, 0, 0), (me[0], 0xfffffffe))
        s.settimeout(3)
        while True:
            d, _ = s.recvfrom(64)
            cmd, svc, inst, node, port = struct.unpack("<5I", d[:20])
            if cmd == 4 and svc == SNS: return node, port
            if cmd == 4 and svc == 0: raise SystemExit("no sensor service")

    def send(self, req):
        self.txn = (self.txn + 1) & 0xffff or 1
        tl = struct.pack("<BH", 1, len(req) + 2) + struct.pack("<H", len(req)) + req
        tl += struct.pack("<BHB", 0x10, 1, 0)  # no jumbo reports
        self.s.sendto(struct.pack("<BHHH", 0, self.txn, 0x20, len(tl)) + tl, (self.node, self.port))

    def recv(self, timeout):
        """-> ('resp'|'ind', msg id, {tlv: bytes})"""
        self.s.settimeout(timeout)
        d, _ = self.s.recvfrom(65536)
        kind, txn, msg, n = struct.unpack_from("<BHHH", d)
        tlvs, i = {}, 7
        while i + 3 <= 7 + n:
            t, l = struct.unpack_from("<BH", d, i); tlvs[t] = d[i + 3:i + 3 + l]; i += 3 + l
        return ("resp" if kind == 2 else "ind"), msg, tlvs

    def events(self, timeout):
        """yield (suid, msg_id, timestamp, payload) until quiet for `timeout`"""
        while True:
            try: kind, msg, tlvs = self.recv(timeout)
            except socket.timeout: return
            if kind == "resp":
                r = tlvs.get(2, b"\0\0\0\0")
                if struct.unpack_from("<HH", r) != (0, 0): print("  response error", r.hex())
                continue
            p = tlvs.get(2, b"")
            p = p[2:2 + struct.unpack_from("<H", p)[0]] if len(p) >= 2 else b""
            suid = None
            for f, _, v in decode(p):
                if f == 1: s = decode(v); suid = (s[0][2], s[1][2])
                if f == 2:
                    e = {ff: vv for ff, _, vv in decode(v)}
                    yield suid, struct.unpack("<I", e[1])[0], e.get(2), e.get(3, b"")

def suids(c, data_type):
    c.send(request(SUID_SENSOR, 512, f_bytes(1, data_type.encode()) + f_varint(2, 0) + f_varint(3, 0)))
    for _, msg, _, payload in c.events(1.0):
        if msg == 768:
            return [(decode(v)[0][2], decode(v)[1][2]) for f, _, v in decode(payload) if f == 2]
    return []

def attr_values(v):
    out = []
    for f, _, d in decode(v):
        if f != 1: continue
        for ff, wt, x in decode(d):
            if ff == 2: out.append(x.decode(errors="replace"))
            elif ff == 3: out.append(round(struct.unpack("<f", x)[0], 3))
            elif ff == 4: out.append(struct.unpack("<q", struct.pack("<Q", x))[0])
            elif ff == 5: out.append(bool(x))
            elif ff == 1: out.append(attr_values(x))
    return out

def attributes(c, suid):
    c.send(request(suid, 1))
    for _, msg, _, payload in c.events(1.0):
        if msg == 128:
            a = {}
            for f, _, v in decode(payload):
                if f == 1:
                    fs = {ff: vv for ff, _, vv in decode(v)}
                    a[fs[1]] = attr_values(fs[2])
            return a
    return {}

TYPES = ["accel", "gyro", "mag", "proximity", "ambient_light", "pressure", "sar", "hall", "sensor_temperature",
         "gravity", "rotv", "game_rv", "geomag_rv", "sig_motion", "step_detect", "pedometer", "tilt", "amd",
         "device_orient", "accel_cal", "gyro_cal", "mag_cal", "resampler", "mot_stowed", "mot_flatup", "mot_flatdown",
         "mot_glance", "mot_chopchop", "mot_camgest", "mot_ltv", "mot_lts", "mot_disprot", "psmd", "cmc"]

if __name__ == "__main__":
    c = Client()
    print(f"sensor service at node {c.node} port {c.port}")
    if sys.argv[1] == "list":
        for t in TYPES:
            for s in suids(c, t):
                a = attributes(c, s)
                print(f"{t:20} {s[0]:016x}{s[1]:016x} name={a.get(0)} vendor={a.get(1)} type={a.get(2)} "
                      f"rates={a.get(6)} ranges={a.get(11)} stream={a.get(16)} physical={a.get(21)} hw_id={a.get(18)}")
    elif sys.argv[1] == "stream":
        t = sys.argv[2]; rate = float(sys.argv[3]) if len(sys.argv) > 3 else 10; secs = float(sys.argv[4]) if len(sys.argv) > 4 else 3
        s = suids(c, t)[0]
        a = attributes(c, s)
        on_change = a.get(16) == [1]
        print(f"{t}: {a.get(0)} ({a.get(1)}), {'on change' if on_change else f'{rate} Hz'}")
        c.send(request(s, 514) if on_change else request(s, 513, f_float(1, rate)))
        end = time.time() + secs
        n = 0
        for _, msg, ts, payload in c.events(secs):
            if msg == 1025:
                ev = decode(payload)
                data = [round(struct.unpack("<f", v)[0], 4) for f, wt, v in ev if f == 1 and wt == 5]
                for f, wt, v in ev:  # packed floats
                    if f == 1 and wt == 2: data += [round(x, 4) for x in struct.unpack(f"<{len(v)//4}f", v)]
                status = [v for f, _, v in ev if f == 2]
                n += 1
                if n <= 5 or n % 20 == 0: print(f"  t={ts} data={data} status={status}")
            elif msg not in (513, 514):
                print(f"  event {msg} {payload.hex()[:60]}")
            if time.time() > end: break
        c.send(request(s, 10))
        print(f"{n} samples")
