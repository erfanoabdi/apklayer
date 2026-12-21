"""The head unit's end of wireless Android Auto, shared by the two test cars (aaw_car.py: virtual controller; aaw_car_bluez.py: a real BlueZ adapter): the WPP
messages over RFCOMM (field numbers of AARE's aap_protobuf/aaw, hand-encoded; frames [u16 BE length][u16 BE id][protobuf]) and the TCP relay of the AAP server."""
import asyncio
import struct
import time

AA_UUID = '4de17a00-52cb-11e6-bdf4-0800200c9a66'
def log(*a): print('[car %.2f]' % (time.monotonic() - T0), *a, flush=True)


T0 = time.monotonic()


NAMES = {1: 'WifiStartRequest', 2: 'WifiInfoRequest', 3: 'WifiInfoResponse', 4: 'WifiVersionRequest', 5: 'WifiVersionResponse', 6: 'WifiConnectionStatus',
         7: 'WifiStartResponse', 8: 'WifiPingRequest', 9: 'WifiPingResponse'}


def varint(n):
    out = bytearray()
    while True:
        b = n & 0x7f
        n >>= 7
        out.append(b | (0x80 if n else 0))
        if not n: return bytes(out)


def f_str(field, s): s = s.encode(); return varint(field << 3 | 2) + varint(len(s)) + s
def f_int(field, n): return varint(field << 3) + varint(n)


def fields(payload):
    """Top-level fields of a protobuf message: {number: value (int or bytes)}."""
    out, i = {}, 0
    while i < len(payload):
        tag = shift = 0
        while True:
            b = payload[i]; i += 1; tag |= (b & 0x7f) << shift; shift += 7
            if not b & 0x80: break
        if tag & 7 == 0:
            v = shift = 0
            while True:
                b = payload[i]; i += 1; v |= (b & 0x7f) << shift; shift += 7
                if not b & 0x80: break
            out[tag >> 3] = v
        elif tag & 7 == 2:
            n = shift = 0
            while True:
                b = payload[i]; i += 1; n |= (b & 0x7f) << shift; shift += 7
                if not b & 0x80: break
            out[tag >> 3] = payload[i:i + n]; i += n
        else: raise ValueError('wire type %d' % (tag & 7))
    return out


class Wpp:
    """The head unit's end of the RFCOMM exchange."""
    def __init__(self, dlc, args):
        self.dlc, self.args, self.buf = dlc, args, b''
        dlc.sink = self.on_data
        self.send(4, f_int(1, 1) + f_int(2, 7) + f_int(3, 2))  # WifiVersionRequest: major 1, minor 7, dual band
        self.send(1, f_str(1, args.ip) + f_int(2, args.port))  # WifiStartRequest: the AAP server

    def send(self, mid, payload):
        log('WPP tx', NAMES[mid], len(payload), 'B', payload.hex() if mid != 3 else '(credentials)')
        self.dlc.write(struct.pack('>HH', len(payload), mid) + payload)

    def on_data(self, data):
        self.buf += data
        while len(self.buf) >= 4:
            n, mid = struct.unpack('>HH', self.buf[:4])
            if len(self.buf) < 4 + n: return
            payload, self.buf = self.buf[4:4 + n], self.buf[4 + n:]
            log('WPP rx', NAMES.get(mid, mid), n, 'B')
            if mid == 2:
                a = self.args
                self.send(3, f_str(1, a.ssid) + f_str(2, a.key) + f_str(3, a.bssid) + f_int(4, 8) + f_int(5, 0))
            elif mid == 6:
                status = fields(payload).get(1, 0)
                log('WifiConnectionStatus status=%d' % status)
            elif mid == 8: self.send(9, payload)
            elif mid == 5: log('WifiVersionResponse', fields(payload))


async def relay(args):
    """The AAP server on args.port (the phone connects) joined to args.hu_port (the desktop head unit connects), session after session."""
    loop = asyncio.get_running_loop()
    phones, hus = asyncio.Queue(), asyncio.Queue()

    def accept(queue, name):
        async def on(reader, writer):
            log('TCP', name, 'connected from', writer.get_extra_info('peername'))
            await queue.put((reader, writer))
        return on
    await asyncio.start_server(accept(phones, 'phone'), args.bind, args.port)
    await asyncio.start_server(accept(hus, 'head unit'), '127.0.0.1', args.hu_port)

    async def pipe(r, w, what):
        total = 0
        try:
            while data := await r.read(65536):
                w.write(data); await w.drain(); total += len(data)
        except (ConnectionError, OSError): pass
        log('relay', what, 'ended after', total, 'B')
        w.close()
    while True:
        (pr, pw), (hr, hw) = await phones.get(), await hus.get()
        await asyncio.gather(pipe(pr, hw, 'phone->head unit'), pipe(hr, pw, 'head unit->phone'))
