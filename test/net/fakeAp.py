"""Wi-Fi access point in software, for testing Morley's network code on the PC.

Joins the radio socket of test/net/host.cpp to a virtual network card of Linux.
Written from the IEEE 802.11 text, sharing no code with the kernel.

@author Érick Radmann
"""
import fcntl
import hashlib
import hmac
import os
import random
import select
import struct
import threading
import time
import zlib

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.decrepit.ciphers.algorithms import ARC4
from cryptography.hazmat.primitives.ciphers import Cipher
from cryptography.hazmat.primitives.ciphers.aead import AESCCM
from cryptography.hazmat.primitives.keywrap import aes_key_wrap

BSSID = bytes.fromhex("02aabbccdd01")
EVERYONE = b"\xff" * 6
CHANNEL = 6
SNAP = b"\xaa\xaa\x03\0\0\0"


def suite(number):
    """Cipher or login suite of the standard.

    @param number suite number
    @return 4 bytes
    @author Érick Radmann
    """
    return b"\x00\x0f\xac" + bytes([number])


def rsn(group=4, pairwise=(4,), login=(2,), capabilities=0):
    """Builds the security element of an announcement.

    @param group group cipher
    @param pairwise ciphers offered
    @param login login methods offered
    @param capabilities flags
    @return element
    @author Érick Radmann
    """
    body = b"\1\0" + suite(group) + struct.pack("<H", len(pairwise)) + b"".join(map(suite, pairwise))
    body += struct.pack("<H", len(login)) + b"".join(map(suite, login)) + struct.pack("<H", capabilities)
    return bytes([48, len(body)]) + body


def tkip_seal(key, number, transmitter, destination, source, body):
    """Encrypts a broadcast with TKIP, as the access points in WPA/WPA2 mixed mode do.

    @param key 32 bytes
    @param number packet number
    @param transmitter address of the access point
    @param destination receiver
    @param source original sender
    @param body contents
    @return encrypted contents, MAC and checksum
    @author Érick Radmann
    """
    # the AES table, computed
    table = [0x63] * 256
    p = q = 1
    while True:
        p ^= (p << 1) & 255 ^ (0x1B if p & 0x80 else 0)
        for shift in (1, 2, 4):
            q ^= q << shift & 255
        q ^= 9 if q & 0x80 else 0
        table[p] = q ^ 0x63
        for shift in (1, 2, 3, 4):
            table[p] ^= (q << shift | q >> 8 - shift) & 255
        if p == 1:
            break

    def substitute(value):
        """Substitution of the key mixing."""
        result = 0
        for byte, swap in ((value & 255, False), (value >> 8, True)):
            x = table[byte]
            twice = x << 1 & 255 ^ (0x1B if x & 0x80 else 0)
            pair = (twice, twice ^ x)
            result ^= pair[swap] << 8 | pair[not swap]
        return result

    k = struct.unpack("<8H", key[:16])
    low, high = number & 0xFFFF, number >> 16
    m = [high & 0xFFFF, high >> 16, *struct.unpack("<3H", transmitter)]
    for i in range(8):
        for n in range(5):
            m[n] = m[n] + substitute(m[n - 1] ^ k[(2 * n + (i & 1)) % 8]) + (i if n == 4 else 0) & 0xFFFF
    m.append(m[4] + low & 0xFFFF)
    for n in range(6):
        m[n] = m[n] + substitute(m[n - 1] ^ k[n]) & 0xFFFF
    for n in range(6):
        x = m[n - 1] ^ (k[6 + n] if n < 2 else 0)
        m[n] = m[n] + (x >> 1 | (x & 1) << 15) & 0xFFFF
    packet_key = bytes([low >> 8, (low >> 8 | 0x20) & 0x7F, low & 255, ((m[5] ^ k[0]) >> 1) & 255]) + struct.pack("<6H", *m)

    left, right = struct.unpack("<2I", key[16:24])
    text = destination + source + bytes(4) + body + b"\x5a" + bytes(4)
    text += bytes(-len(text) % 4)
    turn = lambda v, n: (v << n | v >> 32 - n) & 0xFFFFFFFF
    for word in struct.unpack(f"<{len(text) // 4}I", text):
        left ^= word
        for step in (lambda v: turn(v, 17), lambda v: (v & 0xFF00FF00) >> 8 | (v & 0x00FF00FF) << 8, lambda v: turn(v, 3), lambda v: turn(v, 30)):
            right ^= step(left)
            left = left + right & 0xFFFFFFFF
    body += struct.pack("<2I", left, right)
    return Cipher(ARC4(packet_key), None).encryptor().update(body + struct.pack("<I", zlib.crc32(body)))


class FakeAp:
    """Access point with one client.

    @author Érick Radmann
    """

    def __init__(self, radio, name, password="", element=None, loss=0.0, qos=False, card="tap0"):
        """Creates the access point and its network card.

        @param radio socket shared with the client
        @param name network name
        @param password empty for an open network
        @param element security element, when not the usual one
        @param loss fraction of the frames lost in each direction
        @param qos True to send data in the format with priorities
        @param card name of the network card
        @author Érick Radmann
        """
        self.radio, self.name, self.loss, self.qos = radio, name.encode(), loss, qos
        self.element = element if element is not None else (rsn() if password else b"")
        self.element_in_handshake = self.element
        self.secured = bool(self.element)
        self.master = hashlib.pbkdf2_hmac("sha1", password.encode(), self.name, 4096, 32) if password else bytes(32)
        self.tap = os.open("/dev/net/tun", os.O_RDWR)
        fcntl.ioctl(self.tap, 0x400454CA, struct.pack("16sH", card.encode(), 0x1002))
        self.client = None
        self.joined = self.silent = False
        self.keys = None
        self.received_number = 0
        self.tkip = self.element[4:8] == suite(2)
        self.group_key, self.group_id = os.urandom(32 if self.tkip else 16), 1
        self.group_number = 100
        self.counter = 0
        self.client_nonce = None
        self.sequence = 0
        self.log = []          # events seen by the tests
        self.on_air = []       # last frames sent, for replay
        self.numbers = []      # packet numbers used by the client
        self.lock = threading.RLock()
        threading.Thread(target=self.run, daemon=True).start()

    # frames

    def put(self, frame, lossy=True):
        """Transmits a frame.

        @param frame frame without checksum
        @param lossy False if it must arrive
        @author Érick Radmann
        """
        if not self.silent and not (lossy and random.random() < self.loss):
            self.radio.send(bytes([CHANNEL]) + frame)

    def header(self, kind, flags, to, third=BSSID):
        """Builds a frame header.

        @param kind first byte
        @param flags second byte
        @param to receiver
        @param third third address
        @return 24 bytes
        @author Érick Radmann
        """
        self.sequence = (self.sequence + 1) & 0xFFF
        return bytes([kind, flags, 0, 0]) + to + BSSID + third + struct.pack("<H", self.sequence << 4)

    @staticmethod
    def seal_parts(frame, header, number):
        """Nonce and authenticated data of an encrypted frame.

        @param frame frame
        @param header header bytes
        @param number packet number
        @return nonce and data
        @author Érick Radmann
        """
        priority = frame[24] & 15 if header == 26 else 0
        nonce = bytes([priority]) + frame[10:16] + number.to_bytes(6, "big")
        covered = bytes([frame[0] & 0x8F, (frame[1] & 0xC7) | 0x40]) + frame[4:22] + bytes([frame[22] & 15, 0])
        return nonce, covered + (bytes([priority, 0]) if header == 26 else b"")

    def data_frame(self, to, source, kind, payload, encrypted=None, number=None, key=None):
        """Builds a data frame.

        @param to receiver
        @param source original sender
        @param kind Ethernet type
        @param payload packet
        @param encrypted True or False to force it
        @param number packet number to force
        @param key key to force
        @return frame
        @author Érick Radmann
        """
        encrypted = self.keys is not None if encrypted is None else encrypted
        group = to[0] & 1
        qos = self.qos and not group
        frame = self.header(0x88 if qos else 0x08, 0x42 if encrypted else 0x02, to, source) + (b"\x05\0" if qos else b"")
        body = SNAP + struct.pack(">H", kind) + payload
        if not encrypted:
            return frame + body
        if number is None:
            if group:
                self.group_number += 1
                number = self.group_number
            else:
                self.sent_number += 1
                number = self.sent_number
        if group and self.tkip:
            n = number.to_bytes(6, "little")
            head = bytes([n[1], (n[1] | 0x20) & 0x7F, n[0], 0x20 | self.group_id << 6]) + n[2:]
            return frame + head + tkip_seal(key or self.group_key, number, BSSID, to, source, body)
        key = key or (self.group_key if group else self.keys[32:48])
        nonce, covered = self.seal_parts(frame, len(frame), number)
        n = number.to_bytes(6, "little")
        ccmp = n[:2] + bytes([0, 0x20 | (self.group_id if group else 0) << 6]) + n[2:]
        return frame + ccmp + AESCCM(key, tag_length=8).encrypt(nonce, body, covered)

    def send_data(self, to, source, kind, payload, **force):
        """Transmits a data frame and remembers it.

        @author Érick Radmann
        """
        with self.lock:
            frame = self.data_frame(to, source, kind, payload, **force)
            self.on_air = (self.on_air + [frame])[-200:]
            self.put(frame)

    # keys

    def key_message(self, info, nonce=bytes(32), data=b"", sign=True, used=bytes(8), counter=None):
        """Builds a handshake message.

        @param info key information
        @param nonce access point's nonce
        @param data key data, to be encrypted when info asks for it
        @param sign False leaves the MAC at zero
        @param used packet number of the group key
        @param counter counter to force
        @return EAPOL message
        @author Érick Radmann
        """
        if counter is None:
            self.counter += 1
            counter = self.counter
        if info & 0x1000:
            data += b"\xdd" + bytes(-(len(data) + 1) % 8) if len(data) % 8 else b""
            data = aes_key_wrap(self.new_keys[16:32], data)
        body = struct.pack(">BHHQ", 2, info, 16, counter) + nonce + bytes(16) + used + bytes(8)
        message = b"\2\3" + struct.pack(">H", len(body) + 18 + len(data)) + body + bytes(16) + struct.pack(">H", len(data)) + data
        if sign:
            mac = hmac.new(self.new_keys[:16], message, "sha1").digest()[:16]
            message = message[:81] + mac + message[97:]
        return message

    def group_data(self):
        """Element that carries the group key.

        @return element
        @author Érick Radmann
        """
        return bytes([0xDD, 6 + len(self.group_key)]) + suite(1) + bytes([self.group_id, 0]) + self.group_key

    def start_handshake(self):
        """Sends message 1.

        @author Érick Radmann
        """
        self.nonce = os.urandom(32)
        self.last_try = time.monotonic()
        self.first = self.key_message(0x008A, self.nonce, sign=False)
        self.send_data(self.client, BSSID, 0x888E, self.first)

    def third_message(self):
        """Builds message 3.

        @return EAPOL message
        @author Érick Radmann
        """
        return self.key_message(0x13CA, self.nonce, self.element_in_handshake + self.group_data(),
                                used=self.group_number.to_bytes(8, "little"))

    def change_group_key(self):
        """Starts using another group key.

        @author Érick Radmann
        """
        with self.lock:
            self.group_id ^= 3
            self.group_key, self.group_number = os.urandom(len(self.group_key)), 0
            self.send_data(self.client, BSSID, 0x888E, self.key_message(0x1382, data=self.group_data()))

    def handle_key(self, message):
        """Handles a handshake message from the client.

        @param message EAPOL message
        @author Érick Radmann
        """
        info = struct.unpack(">H", message[5:7])[0]
        if info & 0x0208 == 0x0008:
            nonce = message[17:49]
            text = b"Pairwise key expansion\0" + min(BSSID, self.client) + max(BSSID, self.client)
            text += min(self.nonce, nonce) + max(self.nonce, nonce)
            keys = b"".join(hmac.new(self.master, text + bytes([i]), "sha1").digest() for i in range(3))[:48]
        else:
            keys = self.new_keys or bytes(48)
        mac = hmac.new(keys[:16], message[:81] + bytes(16) + message[97:], "sha1").digest()[:16]
        if mac != message[81:97]:
            self.log.append("bad mac")
            return
        if info & 0x0208 == 0x0008:
            assert message[99:] == rsn(2 if self.tkip else 4), "element of message 2"
            self.log.append("message 2")
            self.new_keys = keys
            self.send_data(self.client, BSSID, 0x888E, self.third_message())
        elif info & 8:
            self.log.append("message 4")
            if self.keys != keys:
                self.keys, self.sent_number, self.received_number = keys, 0, 0
        else:
            self.log.append("group message 2")

    # main loop

    def handle(self, frame):
        """Handles a frame from the client.

        @param frame frame
        @author Érick Radmann
        """
        assert frame[4:10] == BSSID and len(frame) >= 24
        kind, client = frame[0], frame[10:16]
        if kind == 0xB0:
            assert frame[24:30] == b"\0\0\1\0\0\0"
            self.client, self.keys, self.new_keys, self.joined = client, None, None, False
            self.put(self.header(0xB0, 0, client) + b"\0\0\2\0\0\0")
        elif kind == 0x00:
            name_length = frame[29]
            assert frame[30:30 + name_length] == self.name
            assert (rsn(2 if self.tkip else 4) in frame) == self.secured
            if not self.joined:
                self.log.append("joined")
            self.joined = True
            self.put(self.header(0x10, 0, client) + b"\x31\4\0\0\1\xc0\1\1\x8c")
            if self.secured:
                self.start_handshake()
        elif kind == 0xC0:
            self.log.append("goodbye")
            self.joined = False
        elif kind == 0x48:
            self.log.append("keepalive")
        elif kind == 0x08:
            self.handle_data(frame)
        else:
            raise AssertionError(f"unexpected frame {frame.hex()}")

    def handle_data(self, frame):
        """Handles a data frame from the client.

        @param frame frame
        @author Érick Radmann
        """
        assert frame[1] & 3 == 1
        body = frame[24:]
        if frame[1] & 0x40:
            number = int.from_bytes(body[:2] + body[4:8], "little")
            assert body[2] == 0 and body[3] == 0x20
            self.numbers.append(number)
            if self.keys is None:
                return
            nonce, covered = self.seal_parts(frame, 24, number)
            try:
                body = AESCCM(self.keys[32:48], tag_length=8).decrypt(nonce, body[8:], covered)
            except InvalidTag:
                self.log.append("bad packet")
                return
            if number <= self.received_number:
                self.log.append("repeated number")
                return
            self.received_number = number
        elif self.secured and body[6:8] != b"\x88\x8e":
            self.log.append("data in the clear")
            return
        assert body[:6] == SNAP
        kind = struct.unpack(">H", body[6:8])[0]
        if kind == 0x888E:
            self.handle_key(body[8:])
            return
        os.write(self.tap, frame[16:22] + frame[10:16] + body[6:])
        if frame[16] & 1:  # broadcasts are repeated to everyone, including who sent them
            self.send_data(frame[16:22], frame[10:16], kind, body[8:])

    def beacon(self):
        """Announces the network.

        @author Érick Radmann
        """
        security = 0x11 if self.secured else 0x01
        self.put(self.header(0x80, 0, EVERYONE) + bytes(8) + b"\x64\0" + bytes([security, 4, 0, len(self.name)]) + self.name
                 + b"\1\4\x82\x84\x8b\x96\3\1" + bytes([CHANNEL]) + self.element)

    def run(self):
        """Serves the client until the socket closes.

        @author Érick Radmann
        """
        next_beacon = 0
        while True:
            now = time.monotonic()
            with self.lock:
                if now >= next_beacon:
                    next_beacon = now + 0.05
                    self.beacon()
                # repeats what was lost in the handshake
                if self.joined and self.secured and self.keys is None and now - self.last_try > 0.3:
                    self.last_try = now
                    if self.new_keys is None:
                        self.start_handshake()
                    else:
                        self.send_data(self.client, BSSID, 0x888E, self.third_message())
            for ready in select.select([self.radio, self.tap], [], [], 0.02)[0]:
                if ready is self.radio:
                    frame = self.radio.recv(4096)
                    if not frame:
                        return
                    if frame[0] == CHANNEL and not self.silent and random.random() >= self.loss:
                        with self.lock:
                            self.handle(frame[1:])
                else:
                    packet = os.read(self.tap, 4096)
                    if self.joined and (self.keys or not self.secured) and (packet[0] & 1 or packet[:6] == self.client):
                        self.send_data(packet[:6], packet[6:12], struct.unpack(">H", packet[12:14])[0], packet[14:])
