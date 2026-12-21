#!/usr/bin/env python3
"""The car for tests/vm/android-auto-wireless.py (docs/ANDROID-AUTO.md "Wireless"): a TEST car built on bumble (google/bumble), venv python.
- Two virtual Bluetooth controllers on one bumble LocalLink: the PHONE's is handed to the kernel through /dev/vhci (it becomes hci0, bluetoothd and
  apklayer's BlueZ client use it as any controller), the CAR's runs inside this process with a bumble host stack on top (classic, SSP just-works).
- The car publishes the Android Auto wireless service (SDP, UUID 4de17a00-52cb-11e6-bdf4-0800200c9a66) on an RFCOMM server channel. As a real head unit it
  is the RFCOMM server and the access point: after the phone connects it sends WifiVersionRequest and WifiStartRequest (ip, port), answers WifiInfoRequest
  with WifiInfoResponse (ssid, key, bssid, security mode 8 = WPA2, AP type), and logs the phone's answers (WifiStartResponse, WifiConnectionStatus).
- Then it is the AAP server on TCP --port (5288): it accepts the phone and relays the bytes to a second port --hu-port, where AARE's JVM desktop head unit
  (a TCP client) connects. The relay is a TEST SHIM: a real head unit speaks AAP itself.
Protocol: the field numbers of aap_protobuf/aaw (AARE) are hand-encoded here (varints only), frames are [u16 BE length][u16 BE id][protobuf]."""
import argparse
import asyncio
import dataclasses
import logging
import struct
import sys
import time

from bumble import hci, rfcomm, sdp
from bumble.controller import Controller
from bumble.core import UUID, PhysicalTransport
from bumble.device import Device
from bumble.hci import Address, LmpFeatureMask
from bumble.host import Host
from bumble.link import LocalLink
from bumble.pairing import PairingConfig, PairingDelegate
from bumble.transport import open_transport
from bumble.transport.common import AsyncPipeSink

AA_UUID = '4de17a00-52cb-11e6-bdf4-0800200c9a66'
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


class ClassicController(Controller):
    """bumble's controller answers the commands of the kernel's BR/EDR setup it does not implement (read IACs, event filters, inquiry mode, ...) with a bare
    status, a short reply the kernel rejects (the controller is dropped). Those get a success with zeroed return parameters."""
    def on_hci_command(self, command):
        if command.op_code == 0x0c3a:  # Write Current IAC LAP (Discoverable): bumble has no class for it and drops a returned status
            return self.send_hci_packet(hci.HCI_Command_Complete_Event(num_hci_command_packets=1, command_opcode=command.op_code, return_parameters=hci.HCI_StatusReturnParameters(hci.HCI_ErrorCode.SUCCESS)))
        rp = getattr(type(command), 'return_parameters_class', None)
        if rp is None: return super().on_hci_command(command)
        values = {f.name: (b'' if f.type in ('bytes', bytes) else 0) for f in dataclasses.fields(rp) if f.name != 'status'}
        if 'num_support_iac' in values: values['num_support_iac'] = 1
        if 'key_size' in values: values['key_size'] = 16
        if 'connection_handle' in values: values['connection_handle'] = command.connection_handle
        return rp(status=0, **values)


    paired = set()  # the pairs that did SSP once (both controllers share it)

    def on_hci_authentication_requested_command(self, command):
        """bumble's controller answers every authentication with a new SSP exchange (IO capabilities, no challenge-response on the stored key), which the phone's
        kernel starts on each new link of a paired device and bluetoothd's agent would have to confirm again. The first one (the car pairing) runs as bumble has it;
        the later ones of the same pair complete at once: the link key is trusted, the LMP challenge is not emulated."""
        connection = self.find_classic_connection_by_handle(command.connection_handle)
        if connection is not None:
            pair = frozenset((str(self._public_address), str(connection.peer_address)))
            if pair in ClassicController.paired:
                self._send_hci_command_status(0, command.op_code)
                self.send_hci_packet(hci.HCI_Authentication_Complete_Event(status=0, connection_handle=command.connection_handle))
                return
            ClassicController.paired.add(pair)
        super().on_hci_authentication_requested_command(command)

    def on_hci_read_clock_offset_command(self, command):
        self._send_hci_command_status(0, command.op_code)
        self.send_hci_packet(hci.HCI_Read_Clock_Offset_Complete_Event(status=0, connection_handle=command.connection_handle, clock_offset=0))

    def on_hci_set_connection_encryption_command(self, command):
        """Not in bumble's controller: the secure RFCOMM connect of the phone's kernel asks for encryption on the paired link (a real controller runs the LMP exchange)."""
        self._send_hci_command_status(0, command.op_code)
        self.send_hci_packet(hci.HCI_Encryption_Change_Event(status=0, connection_handle=command.connection_handle, encryption_enabled=2 if command.encryption_enable else 0))  # 2: AES-CCM, what the kernel wants on a Secure Connections key


def log(*a): print('[car %.2f]' % (time.monotonic() - T0), *a, flush=True)


T0 = time.monotonic()


class Wpp:
    """The head unit's end of the RFCOMM exchange."""
    def __init__(self, dlc, args):
        self.dlc, self.args, self.buf = dlc, args, b''
        self.status = asyncio.get_running_loop().create_future()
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
                if not self.status.done(): self.status.set_result(status)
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


async def commands(car, args):
    """stdin: `pair` makes the car pair with the phone (the person pressing "pair" on the head unit's Bluetooth screen); `acl` the car's Bluetooth link to the
    paired phone coming up (the car starting, the phone in range), `drop` going down again."""
    reader = asyncio.StreamReader()
    await asyncio.get_running_loop().connect_read_pipe(lambda: asyncio.StreamReaderProtocol(reader), sys.stdin)
    connection = None
    while line := await reader.readline():
        command = line.strip()
        try:
            if command == b'pair' or command == b'acl':
                connection = await car.connect(Address(args.phone_address, Address.PUBLIC_DEVICE_ADDRESS), transport=PhysicalTransport.BR_EDR)
                log('paging the phone: ACL up')
                if command == b'pair':
                    await connection.authenticate()
                    log('PAIRED: authenticated')
                    await connection.encrypt()
                    log('link encrypted')
            elif command == b'drop' and connection is not None:
                await connection.disconnect()
                log('ACL dropped by the car')
        except Exception as e: log('%s FAILED: %r' % (command.decode(), e))


async def main(args):
    logging.basicConfig(level=logging.WARNING)
    link = LocalLink()
    vhci = await open_transport('vhci')  # the kernel host side is bluetoothd's; this process is the controller
    phone_ctrl = ClassicController('phone', host_source=vhci.source, host_sink=vhci.sink, link=link, public_address=args.phone_address)
    car_ctrl = ClassicController('car', link=link, public_address=args.address)
    for c in (phone_ctrl, car_ctrl):  # bumble's controller is LE-only by default: a BR/EDR one with SSP and encryption
        c.lmp_features = (c.lmp_features & ~LmpFeatureMask.BR_EDR_NOT_SUPPORTED) | LmpFeatureMask.ENCRYPTION | LmpFeatureMask.ROLE_SWITCH \
            | LmpFeatureMask.SECURE_SIMPLE_PAIRING_CONTROLLER_SUPPORT | LmpFeatureMask.SECURE_CONNECTIONS_CONTROLLER_SUPPORT | LmpFeatureMask.LMP_3_SLOT_PACKETS
    car = Device(name=args.name, address=Address(args.address), host=Host(car_ctrl, AsyncPipeSink(car_ctrl)))
    car.classic_enabled = True
    car.pairing_config_factory = lambda connection: PairingConfig(sc=True, mitm=False, bonding=True, delegate=PairingDelegate(PairingDelegate.NO_OUTPUT_NO_INPUT))
    server = rfcomm.Server(car)
    wpp = []

    def on_dlc(dlc):
        log('RFCOMM channel accepted from the phone')
        wpp.append(Wpp(dlc, args))
    channel = server.listen(on_dlc)
    car.sdp_service_records = {0x10001: rfcomm.make_service_sdp_records(0x10001, channel, UUID(AA_UUID))}
    car.on('connection', lambda c: log('ACL connection', c.peer_address))
    car.on('disconnection', lambda r: log('ACL disconnection', r))
    await car.power_on()
    await car.set_discoverable(True)
    await car.set_connectable(True)
    log('READY car %s phone-controller %s SDP service %s on RFCOMM channel %d' % (args.address, args.phone_address, AA_UUID, channel))
    task = asyncio.create_task(relay(args))
    asyncio.create_task(commands(car, args))
    await asyncio.sleep(args.seconds)
    task.cancel()
    log('car ends')


p = argparse.ArgumentParser()
p.add_argument('--address', default='C0:FF:EE:00:00:01')
p.add_argument('--phone-address', default='C0:FF:EE:00:00:02')
p.add_argument('--name', default='AARE Test Car')
p.add_argument('--ssid', default='AAW-Test-Car')
p.add_argument('--key', default='aawtest1234')
p.add_argument('--bssid', default='02:00:00:aa:00:01')
p.add_argument('--ip', default='127.0.0.1')
p.add_argument('--bind', default='127.0.0.1')
p.add_argument('--port', type=int, default=5288)
p.add_argument('--hu-port', type=int, default=5289)
p.add_argument('--seconds', type=int, default=120)
asyncio.run(main(p.parse_args()))
