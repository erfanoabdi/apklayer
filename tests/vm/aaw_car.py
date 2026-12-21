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

from aaw_wpp import AA_UUID, Wpp, log, relay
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
