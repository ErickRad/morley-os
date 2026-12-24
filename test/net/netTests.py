#!/usr/bin/env python3
"""Tests Morley's network code on the PC, against a software access point and the TCP/IP of Linux.

  test/net/netTests.py             all scenarios at the same time, about 40 seconds
  test/net/netTests.py attacks     one scenario, with the kernel's output

Each scenario runs in a private network of its own (no root needed; the PC's network is
not touched). Needs g++, iproute2, ping, dnsmasq, ssh and Python's cryptography package.

@author Érick Radmann
"""
import hashlib
import hmac
import http.client
import json
import os
import random
import re
import shutil
import signal
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time

from cryptography import x509

from fakeAp import BSSID, EVERYONE, FakeAp, rsn

HERE = os.path.dirname(os.path.abspath(__file__))
SERVER = "192.168.77.1"
PASSWORD = "correct horse battery"
PC_ADDRESS = b"\2\0\0\0\0\1"


class Board:
    """Kernel code running against a fake access point.

    @author Érick Radmann
    """

    def __init__(self, folder, password=PASSWORD, typed=None, app="echo", persistent=False, keys=b"", dns=False, **ap):
        """Starts the access point, the DHCP server and the kernel code.

        @param folder temporary folder
        @param password password of the network
        @param typed password given to the kernel, when different
        @param app echo, ssh or client
        @param persistent True to keep trying after a failure
        @param keys contents of authorized_keys, or lines for the client app
        @param dns True to also answer names under .test
        @param ap options of FakeAp
        @author Érick Radmann
        """
        mine, other = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.ap = FakeAp(mine, "Test net", password, **ap)
        for command in (f"addr add {SERVER}/24 dev tap0", "link set tap0 address 02:00:00:00:00:01 up", "link set lo up"):
            subprocess.run(["ip", *command.split()], check=True)
        names = ["-R", "-h", "--address=/host.test/10.1.2.3", "--address=/test/"] if dns else ["-p0"]
        self.dhcp = subprocess.Popen(["dnsmasq", "-k", "-C", "/dev/null", *names, "-i", "tap0", "-u", "root", "-g", "", "-l",
                                      f"{folder}/leases", "-x", f"{folder}/pid", "-F", "192.168.77.50,192.168.77.60,120"],
                                     stderr=subprocess.DEVNULL)
        arguments = [os.environ["MORLEY_HOST"], str(other.fileno()), "Test net", password if typed is None else typed, app]
        self.process = subprocess.Popen(arguments + ["persistent"] * persistent, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, pass_fds=[other.fileno()])
        other.close()
        self.process.stdin.write(keys)
        self.process.stdin.close()
        self.output = ""
        self.address = None
        threading.Thread(target=self.collect, daemon=True).start()

    def collect(self):
        """Keeps the output of the kernel code.

        @author Érick Radmann
        """
        for line in self.process.stdout:
            self.output += line.decode(errors="replace")
            if os.environ.get("MORLEY_SHOW"):
                print("   |", line.decode(errors="replace").rstrip(), flush=True)

    def expect(self, pattern, seconds=15, count=1):
        """Waits for some output.

        @param pattern regular expression
        @param seconds time limit
        @param count how many times it must appear
        @return last match
        @author Érick Radmann
        """
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            found = list(re.finditer(pattern, self.output))
            if len(found) >= count:
                return found[-1]
            time.sleep(0.02)
        raise AssertionError(f"expected {pattern!r}, got:\n{self.output}")

    def online(self, count=1):
        """Waits for an address.

        @param count addresses expected since the start
        @return this object
        @author Érick Radmann
        """
        self.address = self.expect(r"net: address (\S+)", 20, count).group(1)
        return self

    def ping(self, count=5, size=56):
        """Sends pings.

        @param count number of pings
        @param size bytes in each
        @return answers received
        @author Érick Radmann
        """
        r = subprocess.run(["ping", "-c", str(count), "-i", "0.05", "-W", "1", "-s", str(size), self.address], capture_output=True, text=True)
        return int(re.search(r"(\d+) received", r.stdout).group(1))

    def connect(self):
        """Opens a TCP connection to the kernel code.

        @return socket
        @author Érick Radmann
        """
        return socket.create_connection((self.address, 22), timeout=20)

    def echo(self, size, pause=0.0):
        """Checks that data comes back unchanged.

        @param size bytes to send
        @param pause seconds before starting to read
        @author Érick Radmann
        """
        data = random.randbytes(size)
        with self.connect() as c:
            def send():
                """Sends in pieces, because the timeout of sendall covers the whole call."""
                for at in range(0, size, 1000):
                    c.sendall(data[at:at + 1000])
                c.shutdown(socket.SHUT_WR)

            sender = threading.Thread(target=send, daemon=True)
            sender.start()
            time.sleep(pause)
            got = b""
            while chunk := c.recv(65536):
                got += chunk
        assert hashlib.md5(got).digest() == hashlib.md5(data).digest(), f"sent {size}, received {len(got)}"


def until(condition, seconds=5):
    """Waits for a condition.

    @param condition function without arguments
    @param seconds time limit
    @author Érick Radmann
    """
    end = time.monotonic() + seconds
    while not condition():
        assert time.monotonic() < end, "timeout"
        time.sleep(0.01)


def scenario_open(folder):
    """Open network: address, pings of every size, TCP."""
    b = Board(folder, password="").online()
    assert b.ping() == 5 and b.ping(3, 1) == 3 and b.ping(3, 1472) == 3
    b.echo(200000)


def scenario_wpa2(folder):
    """WPA2: pings, TCP, both data formats, many connections, client that reads slowly."""
    b = Board(folder, qos=True).online()
    assert b.ping(5, 1400) == 5
    b.echo(200000)
    b.echo(60000, pause=3)
    for i in range(40):
        b.echo(i * 37)
    assert not {"bad mac", "bad packet", "repeated number", "data in the clear"} & set(b.ap.log), b.ap.log


def scenario_tkip(folder):
    """WPA/WPA2 mixed mode: broadcasts arrive with TKIP, everything else with AES."""
    b = Board(folder, element=rsn(group=2, pairwise=(2, 4))).online()
    assert b.ping() == 5  # finding the address takes a broadcast
    b.ap.change_group_key()
    until(lambda: "group message 2" in b.ap.log)
    for key, answers in ((None, 1), (os.urandom(32), 0), (b.ap.group_key[:16] + os.urandom(16), 0)):
        before = len(b.ap.numbers)
        question = bytes.fromhex("0001080006040001") + PC_ADDRESS + socket.inet_aton(SERVER) + bytes(6) + socket.inet_aton(b.address)
        b.ap.send_data(EVERYONE, PC_ADDRESS, 0x0806, question, key=key)
        time.sleep(0.2)
        assert len(b.ap.numbers) - before == answers, "broadcast with a wrong key"
    b.echo(100000)


def scenario_loss(folder):
    """One frame in ten lost in each direction: slower, but nothing missing."""
    b = Board(folder, loss=0.1, persistent=True).online()
    b.echo(40000)
    b.echo(100)


def scenario_refusals(folder):
    """Networks that must be refused, each with its reason."""
    b = Board(folder, typed="wrong password")
    b.expect("wrong password.*\n(.*\n)*state: failed")
    assert "bad mac" in b.ap.log


def scenario_unsupported(folder):
    """Security that is not supported, or that somebody made weaker."""
    cases = [({"element": rsn(group=1)}, "unknown security"), ({"element": rsn(login=(8,))}, "only WPA2"),
             ({"element": rsn(login=(2, 8), capabilities=0xC0)}, "protected management"), ({"element": rsn(pairwise=(2,))}, "AES"),
             ({"element": b"\x30\x05\x01"}, "network"), ({"element": b"", "typed": PASSWORD, "password": ""}, "is open"),
             ({"typed": ""}, "needs a password")]
    boards = []
    for i, (options, reason) in enumerate(cases):
        options = {"password": PASSWORD, **options}
        mine, other = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        typed = options.pop("typed", options["password"])
        FakeAp(mine, "Test net", card=f"x{i}", **options)
        p = subprocess.Popen([os.environ["MORLEY_HOST"], str(other.fileno()), "Test net", typed, "echo"], stdout=subprocess.PIPE,
                             stdin=subprocess.DEVNULL, pass_fds=[other.fileno()], text=True)
        boards.append((p, mine, reason))
        other.close()
    for p, mine, reason in boards:
        text = ""
        while "state: failed" not in text and "joined" not in text:
            text += p.stdout.readline()
        assert reason in text and "joined" not in text, (reason, text)
        p.kill()


def scenario_attacks(folder):
    """Forged, repeated and unencrypted frames are ignored; keys are never installed twice."""
    b = Board(folder, persistent=True).online()
    ap = b.ap

    def ping_from(source, **force):
        """Sends one ping and counts the answers that come back."""
        body = b"\x08\0\0\0\x12\x34\0\1" + os.urandom(16)
        total = lambda d: (lambda s: ~((s & 0xFFFF) + (s >> 16)) & 0xFFFF)(sum(struct.unpack(f">{len(d) // 2}H", d)))
        body = body[:2] + struct.pack(">H", total(body)) + body[4:]
        head = b"\x45\0" + struct.pack(">H", 20 + len(body)) + b"\0\1\0\0\x40\1\0\0" + socket.inet_aton(SERVER) + socket.inet_aton(b.address)
        head = head[:10] + struct.pack(">H", total(head)) + head[12:]
        before = len(ap.numbers)
        ap.send_data(ap.client, source, 0x0800, head + body, **force)
        time.sleep(0.15)
        return len(ap.numbers) - before

    router = os.urandom(5).join([b"\2", b""])
    assert ping_from(router) == 1, "a normal ping is answered"
    ap.put(ap.on_air[-1])
    time.sleep(0.15)
    count = len(ap.numbers)
    ap.put(ap.on_air[-1])
    time.sleep(0.15)
    assert len(ap.numbers) == count, "repeated frame accepted"
    assert ping_from(router, encrypted=False) == 0, "data in the clear accepted"
    assert ping_from(router, key=os.urandom(16)) == 0, "wrong key accepted"
    assert ping_from(router, number=1) == 0, "old number accepted"
    assert ping_from(router) == 1
    broken = bytearray(ap.data_frame(ap.client, router, 0x0800, bytes(40)))
    broken[1] |= 4  # one part of a larger frame
    ap.put(bytes(broken))

    # message 1 from a stranger must not disturb the keys in use
    for _ in range(3):
        ap.send_data(ap.client, BSSID, 0x888E, ap.key_message(0x008A, os.urandom(32), sign=False), encrypted=False)
    time.sleep(0.1)
    ap.change_group_key()
    until(lambda: "group message 2" in ap.log)

    # KRACK: message 3 again is answered, but the packet numbers go on
    top, answers = max(ap.numbers), ap.log.count("message 4")
    ap.send_data(ap.client, BSSID, 0x888E, ap.third_message(), encrypted=False)
    until(lambda: ap.log.count("message 4") == answers + 1)
    assert ping_from(router) == 1 and ap.numbers[-1] > top, "packet numbers restarted"
    assert len(set(ap.numbers)) == len(ap.numbers), "packet number used twice"
    old = ap.key_message(0x13CA, ap.nonce, ap.element + ap.group_data(), counter=1)
    ap.send_data(ap.client, BSSID, 0x888E, old, encrypted=False)
    time.sleep(0.2)
    assert ap.log.count("message 4") == answers + 1, "old message 3 accepted"

    # a connection survives losing the network for a moment
    with b.connect() as c:
        c.sendall(b"before")
        assert c.recv(100) == b"before"
        ap.put(ap.header(0xC0, 0, ap.client) + b"\7\0")
        b.expect("ended the connection")
        c.sendall(b"after")
        b.online(2)
        assert c.recv(100) == b"after"
    assert "repeated number" not in ap.log

    # an announcement different from the one in the handshake is an attack
    ap.element_in_handshake = rsn(capabilities=0x0C)
    ap.put(ap.header(0xC0, 0, ap.client) + b"\7\0")
    b.expect("wrong password", 15)
    ap.element_in_handshake = ap.element
    b.online(3)

    # silence
    ap.silent = True
    b.expect("signal was lost", 10)
    ap.silent = False
    b.online(4)
    b.echo(5000)


def raw_tcp(b, source_port, flags, number=0, acknowledged=0, data=b"", port=22, options=b""):
    """Injects a TCP segment as if it came from the PC.

    @author Érick Radmann
    """
    source, target = socket.inet_aton(SERVER), socket.inet_aton(b.address)
    t = struct.pack(">HHIIBBHHH", source_port, port, number, acknowledged, (20 + len(options)) << 2, flags, 1000, 0, 0) + options + data
    padded = source + target + struct.pack(">HH", 6, len(t)) + t + bytes(len(t) % 2)
    total = sum(struct.unpack(f">{len(padded) // 2}H", padded))
    total = (total & 0xFFFF) + (total >> 16)
    total = ~((total & 0xFFFF) + (total >> 16)) & 0xFFFF
    t = t[:16] + struct.pack(">H", total) + t[18:]
    head = b"\x45\0" + struct.pack(">HHHBBH", 20 + len(t), 7, 0, 64, 6, 0) + source + target
    s = sum(struct.unpack(">10H", head))
    head = head[:10] + struct.pack(">H", ~((s & 0xFFFF) + (s >> 16)) & 0xFFFF) + head[12:]
    b.ap.send_data(b.ap.client, PC_ADDRESS, 0x0800, head + t)


def scenario_tcp(folder):
    """Second client, closed port, strangers resetting or flooding, client that disappears."""
    b = Board(folder).online()
    with b.connect() as first:
        first.sendall(b"one")
        assert first.recv(10) == b"one"
        try:
            socket.create_connection((b.address, 80), timeout=5).close()
            raise AssertionError("connection accepted")
        except ConnectionRefusedError:
            pass
        second = socket.socket()  # waits for the first one to leave
        second.settimeout(20)
        waiting = threading.Thread(target=second.connect, args=((b.address, 22),))
        waiting.start()
        for _ in range(200):  # resets with numbers that are not exact
            raw_tcp(b, first.getsockname()[1], 4, random.getrandbits(32))
        first.sendall(b"two")
        assert first.recv(10) == b"two" and waiting.is_alive()
    left = time.monotonic()
    waiting.join()
    assert time.monotonic() - left < 0.5, "answered only when it asked again"
    second.sendall(b"three")
    assert second.recv(10) == b"three"
    second.close()
    b.echo(1000)
    c = b.connect()  # a reset from the client itself
    c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    c.close()
    b.echo(1000)
    for i in range(300):  # requests that are never completed
        raw_tcp(b, 1024 + i, 2, i)
    time.sleep(1.2)
    b.echo(1000)
    numbers = []
    for _ in range(3):
        with b.connect() as c:
            numbers.append(c)
    subprocess.run(["ip", "addr", "add", "192.168.77.9/24", "dev", "tap0"], check=True)
    gone = socket.create_connection((b.address, 22), 5, ("192.168.77.9", 0))
    gone.sendall(b"x" * 3000)
    gone.recv(10)
    subprocess.run("ip addr del 192.168.77.9/24 dev tap0; ip addr add 192.168.77.9/32 dev lo", shell=True, check=True)
    gone.close()
    b.expect("state: joined")


def scenario_client(folder):
    """Pings, routes, names and connections started by the kernel; forged answers are ignored."""
    page = random.randbytes(150000)
    total = 0
    for byte in page:
        total = (total * 31 + byte) & 0xFFFFFFFF
    received = []

    def serve(listener, connections):
        """Sends the page to the first client of each group, and keeps what the second one sends."""
        for i in range(connections):
            c, _ = listener.accept()
            if i == 1:
                data = b""
                while chunk := c.recv(65536):
                    data += chunk
                received.append(data)
            else:
                c.sendall(page)
            c.close()

    lines = """ping c0a84d01 64 56
ping c0a84d01 64 500
ping c0a84d63 64 56
ping 0a090909 1 56
ping 0a080808 5 56
name host.test
name HOST.test.
name missing.test
name a..b
get c0a84d01 8000
put c0a84d01 8000 70000
get c0a84d01 8000
both c0a84d01 8000 8000
get c0a84d01 8001
get c0a84d63 8000
fuzz 200000
ping 0a070707 9 56
"""
    listener = socket.create_server(("0.0.0.0", 8000))
    threading.Thread(target=serve, args=(listener, 5), daemon=True).start()
    with open("/proc/sys/net/ipv4/ip_forward", "w") as f:
        f.write("1")
    b = Board(folder, app="client", keys=lines.encode(), dns=True)
    # one route whose next router is this PC, and one that swallows everything
    subprocess.run("ip neigh add 192.168.77.77 lladdr 02:00:00:00:00:77 dev tap0; ip route add 10.9.9.0/24 via 192.168.77.77;"
                   "ip route add 10.7.7.0/24 via 192.168.77.77", shell=True, check=True)
    b.online()
    good = f"open, {len(page)} bytes, sum {total}"
    expected = ["ping: arrived from c0a84d01, 56 bytes, same", "ping: arrived from c0a84d01, 500 bytes, same", "ping: waiting",
                "ping: expired from c0a84d01", "ping: unreachable from c0a84d01", "name: 0a010203", "name: 0a010203",
                "name: name not found", "name: no answer", f"get: {good}", "put: open, 0 bytes", f"get: {good}",
                f"both: {len(page)} bytes, sum {total}, {len(page)} bytes, sum {total}, third refused", "get: refused",
                "get: no answer", "fuzz: good 01020304", "fuzz: done"]
    b.expect("fuzz: done", 40)

    def icmp(kind, body, source):
        """Injects an ICMP packet."""
        body = bytes([kind, 0, 0, 0]) + body + bytes(len(body) % 2)
        add = lambda d: (lambda s: ~((s & 0xFFFF) + (s >> 16)) & 0xFFFF)(sum(struct.unpack(f">{len(d) // 2}H", d)))
        body = body[:2] + struct.pack(">H", add(body)) + body[4:]
        head = b"\x45\0" + struct.pack(">HHHBBH", 20 + len(body), 9, 0, 64, 1, 0) + source + socket.inet_aton(b.address)
        head = head[:10] + struct.pack(">H", add(head)) + head[12:]
        b.ap.send_data(b.ap.client, PC_ADDRESS, 0x0800, head + body)

    target = socket.inet_aton("10.7.7.7")
    while "ping: " not in b.output.split("fuzz: done")[1]:
        size = random.randrange(40)
        icmp(0, struct.pack(">HH", random.getrandbits(16), 7) + bytes(size), target)
        quoted = bytes([random.choice((0x45, 0x4F, 0x40))]) + bytes(8) + b"\1" + bytes(6) + target + random.randbytes(12)
        icmp(random.choice((3, 11)), bytes(4) + quoted[:random.randrange(len(quoted) + 1)], target)
        time.sleep(0.002)
    expected.append("ping: ")  # waiting; once in many runs an answer above has the right 16-bit number by luck
    got = [line for line in b.output.splitlines() if re.match("(ping|name|get|put|both|fuzz): ", line)]
    assert len(got) == len(expected) and all(g.startswith(e) for g, e in zip(got, expected)), "\n".join(got)
    assert received == [(bytes(range(256)) * 6)[:1400] * 50], "data sent to the server"
    b.echo(5000)


def scenario_garbage(folder):
    """Random changes to real traffic: no crash and no invalid memory use."""
    b = Board(folder, password="", persistent=True).online()
    ap = b.ap
    b.echo(3000)
    b.ping(3)
    random.seed(1)
    samples = list(ap.on_air) + [ap.header(k, f, ap.client) + random.randbytes(n) for k in (0x08, 0x88, 0x80, 0x50, 0xB0, 0x10, 0xD0)
                                 for f in (0, 2, 0x42, 3) for n in (0, 1, 7, 8, 16, 60)]
    options = [b"\2\4\0\0", b"\2\0\0\0", b"\2\4\5", b"\1" * 40, b"\x05\xff\0\0", b"\2"]
    for i in range(12000):
        frame = bytearray(random.choice(samples))
        for _ in range(random.randint(0, 4)):
            at = random.randrange(16, max(17, len(frame)))
            if at < len(frame):
                frame[at] = random.choice((0, 1, 0x7F, 0x80, 0xFF, random.getrandbits(8)))
        if random.random() < 0.3:
            frame = frame[:random.randrange(len(frame) + 1)]
        if len(frame) > 0 and frame[0] not in (0xC0, 0xA0):
            ap.put(bytes(frame))
        if i % 20 == 0:
            raw_tcp(b, random.randrange(65536), random.getrandbits(6), random.getrandbits(32), random.getrandbits(32),
                    random.randbytes(random.randrange(30)), options=random.choice(options).ljust(4, b"\0")[:40 - 40 % 4])
        if i % 100 == 0:
            assert b.process.poll() is None, b.output
            time.sleep(0.01)
    time.sleep(1.5)
    assert b.process.poll() is None, b.output
    until(lambda: b.ap.joined, 20)
    time.sleep(3)
    b.address = re.findall(r"net: address (\S+)", b.output)[-1]
    b.echo(5000)


def scenario_handshake_garbage(folder):
    """Random changes to encrypted traffic and to handshake messages."""
    b = Board(folder, persistent=True).online()
    ap = b.ap
    random.seed(2)
    for i in range(4000):
        message = bytearray(random.choice((ap.first, ap.key_message(0x13CA, ap.nonce, ap.element + ap.group_data()),
                                           ap.key_message(0x1382, data=random.randbytes(random.randrange(16, 60))))))
        for _ in range(random.randint(1, 3)):
            message[random.randrange(len(message))] = random.choice((0, 1, 0xFF, random.getrandbits(8)))
        if i % 3 == 0:
            message = message[:random.randrange(len(message))]
        ap.send_data(ap.client, BSSID, 0x888E, bytes(message), encrypted=random.random() < 0.5)
        if i % 4 == 0:  # correctly signed, with random contents
            data = bytes(random.choice((0xDD, 0x30, 0, 0xFF, 22, 6)) for _ in range(random.randrange(16, 64)))
            ap.send_data(ap.client, BSSID, 0x888E, ap.key_message(0x13CA, ap.nonce, data), encrypted=False)
        if i % 100 == 0:
            assert b.process.poll() is None, b.output
            time.sleep(0.01)
    time.sleep(1)
    assert b.process.poll() is None, b.output
    ap.put(ap.header(0xC0, 0, ap.client) + b"\7\0")
    b.online(2)
    b.echo(5000)


def ssh_board(folder, **options):
    """Starts a board with the SSH server and two keys, of which one is authorized.

    @param folder temporary folder
    @param options options of Board
    @return the board and a function that starts the ssh client
    @author Érick Radmann
    """
    for name in ("good", "bad"):
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", f"{folder}/{name}"], check=True)
    b = Board(folder, app="ssh", keys=open(f"{folder}/good.pub", "rb").read(), **options).online()

    def ssh(*command, key="good", **options):
        """Runs the ssh client."""
        base = ["ssh", "-F", "/dev/null", "-i", f"{folder}/{key}", "-o", "IdentitiesOnly=yes", "-o", "IdentityAgent=none", "-o",
                "BatchMode=yes", "-o", "StrictHostKeyChecking=no", "-o", f"UserKnownHostsFile={folder}/known", "-o", "LogLevel=ERROR"]
        return subprocess.Popen(base + [f"root@{b.address}", *command], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, **options)

    return b, ssh


def scenario_ssh_loss(folder):
    """SSH connections one after the other on a bad signal: none may block the next."""
    b, ssh = ssh_board(folder, loss=0.08, persistent=True)
    for i in range(25):
        p = ssh("saves")
        started = time.monotonic()
        output = p.communicate(timeout=40)
        assert output[0] == b"1", (i, time.monotonic() - started, output)


def scenario_ssh(folder):
    """OpenSSH client: commands, much data, wrong key, killed client; the flash is written once."""
    b, ssh = ssh_board(folder)
    p = ssh("big")
    assert p.communicate(timeout=30)[0].decode().split() == [str(i) for i in range(50000)] and p.returncode == 0
    data = random.randbytes(60000).replace(b"\4", b"")
    p = ssh("repeat")
    assert p.communicate(data, timeout=30)[0] == data and p.returncode == 7
    p = ssh("repeat", key="bad")
    assert b"Permission denied" in p.communicate(timeout=20)[1]
    p = ssh("big")
    p.stdout.read(5000)
    p.kill()
    with b.connect() as c:  # not an SSH client
        c.sendall(b"GET / HTTP/1.0\r\n\r\n")
        while c.recv(1000):
            pass
    p = ssh("saves")
    assert p.communicate(timeout=30)[0] == b"1", "the flash must be written once per boot"


class Page:
    """Client of the web page's API.

    @author Érick Radmann
    """

    def __init__(self, address, password):
        """Asks for a session.

        @param address address of the board
        @param password password of the page
        @author Érick Radmann
        """
        self.address, self.number = address, 0
        self.context = ssl.create_default_context()
        self.context.check_hostname = False
        self.context.verify_mode = ssl.CERT_NONE  # the scenario checks the certificate
        hello = self.request("GET", "/api/hello")[1]
        self.session = hello["session"]
        self.key = hashlib.pbkdf2_hmac("sha256", password, bytes.fromhex(hello["salt"]), 10000)

    def raw(self, data, port=443, secure=True, seconds=10):
        """Sends bytes and reads until the board closes.

        @param data bytes
        @param port port
        @param secure False to send them without encryption
        @param seconds time limit
        @return answer
        @author Érick Radmann
        """
        with socket.create_connection((self.address, port), timeout=seconds) as c:
            answer = b""
            try:
                c = self.context.wrap_socket(c) if secure else c
                c.sendall(data)
                socket.socket.shutdown(c, socket.SHUT_WR)  # or the board would wait for another request
                while piece := c.recv(65536):
                    answer += piece
            except (ConnectionError, ssl.SSLError):
                pass
            c.close()
            return answer

    def request(self, method, path, head=None, connection=None):
        """Makes a request.

        @param method GET or POST
        @param path path
        @param head value of X-Morley
        @param connection open connection to use, or None for a new one
        @return status and JSON
        @author Érick Radmann
        """
        c = connection or http.client.HTTPSConnection(self.address, context=self.context, timeout=10)
        c.request(method, path, headers={} if head is None else {"X-Morley": head})
        answer = c.getresponse()
        status, body = answer.status, json.loads(answer.read())
        if connection is None:
            c.close()
        return status, body

    def signature(self, method, path):
        """Signs the next request.

        @param method GET or POST
        @param path path
        @return value of the header
        @author Érick Radmann
        """
        self.number += 1
        head = f"{self.session} {self.number} "
        return head + hmac.new(self.key, (head + method + " " + path).encode(), "sha256").hexdigest()

    def call(self, method, path, connection=None):
        """Makes a signed request.

        @param method GET or POST
        @param path path
        @param connection as in request
        @return status and JSON
        @author Érick Radmann
        """
        return self.request(method, path, self.signature(method, path), connection)


def scenario_web(folder):
    """Web page: encryption, password, repeated and changed requests, pins, broken requests, and SSH's port at the same time."""
    password = "senha comprida é boa".encode()
    b = Board(folder, app="web", keys=password).online()
    p = Page(b.address, password)
    c = http.client.HTTPSConnection(b.address, context=p.context, timeout=10)
    c.request("GET", "/")
    answer = c.getresponse()
    with open(f"{HERE}/../../net/webPage.html", "rb") as f:
        assert answer.read() == f.read() and "frame-ancestors 'none'" in answer.headers["Content-Security-Policy"]
    first = c.sock
    for _ in range(5):
        assert p.call("GET", "/api/state", c)[0] == 200
    assert c.sock is first, "the connection must stay open between requests"
    c.close()
    answer = p.raw(b"GET / HTTP/1.1\r\n\r\n", port=80, secure=False)
    assert answer.startswith(b"HTTP/1.1 307 ") and f"Location: https://{b.address}/\r\n".encode() in answer, answer

    # the certificate: it checks itself, belongs to the address, and does not change
    pem = ssl.get_server_certificate((b.address, 443))
    assert pem == ssl.get_server_certificate((b.address, 443))
    certificate = x509.load_pem_x509_certificate(pem.encode())
    certificate.verify_directly_issued_by(certificate)
    names = certificate.extensions.get_extension_for_class(x509.SubjectAlternativeName).value
    assert [str(a) for a in names.get_values_for_type(x509.IPAddress)] == [b.address]
    trusting = ssl.create_default_context(cadata=pem)  # also checks the address
    with trusting.wrap_socket(socket.create_connection((b.address, 443), timeout=10), server_hostname=b.address) as s:
        assert s.version() == "TLSv1.3" and s.cipher()[0] == "TLS_CHACHA20_POLY1305_SHA256"
    try:
        ssl.create_default_context().wrap_socket(socket.create_connection((b.address, 443), timeout=10), server_hostname=b.address)
        raise AssertionError("a client that does not trust the certificate must leave")
    except ssl.SSLCertVerificationError:
        pass
    old = ssl.create_default_context(cadata=pem)
    old.maximum_version = ssl.TLSVersion.TLSv1_2
    try:
        old.wrap_socket(socket.create_connection((b.address, 443), timeout=10), server_hostname=b.address)
        raise AssertionError("TLS 1.2 must be refused")
    except ssl.SSLError as e:
        assert "PROTOCOL_VERSION" in str(e).upper(), e

    status, state = p.call("GET", "/api/state")
    assert status == 200 and [x["pin"] for x in state["pins"]] == [4, 34] and [x["name"] for x in state["tasks"]] == ["one"], state
    assert [x["pin"] for x in state["analog"]] == [34, 35, 36, 38, 39] and state["temperature"] is None, state

    # what is allowed
    assert p.call("POST", "/api/pin?n=4&v=1")[0] == 200 and p.call("GET", "/api/state")[1]["pins"][0]["value"] == 1
    assert p.call("POST", "/api/pwm?n=4&hz=50&on=75") == (200, {})
    assert p.call("POST", "/api/pwm?n=4&hz=7&on=75") == (409, {"error": "no channel"})
    b.expect("wave 4 50 75")
    before = len(b.output)
    for path in ("pin?n=5&v=1", "pin?n=34&v=1", "pin?n=36&v=1", "pin?n=40&v=1", "pwm?n=5&hz=50&on=1"):
        assert p.call("POST", "/api/" + path)[0] == 403, path
    for path in ("pin?n=4&v=2", "pin?n=4", "pin?n=&v=1", "pin?n=4294967300&v=1", "pin?n=4&v=1x", "pwm?n=4&hz=0&on=1", "pwm?n=4&hz=50&on=1001"):
        assert p.call("POST", "/api/" + path)[0] == 400, path
    assert p.call("GET", "/api/pin?n=4&v=1")[0] == 404 and p.call("POST", "/api/other")[0] == 400

    # who does not know the password, repeats a request, or changes it
    line = p.signature("POST", "/api/pin?n=4&v=0")
    assert p.request("POST", "/api/pin?n=4&v=1", line)[0] == 401
    assert p.request("GET", "/api/pin?n=4&v=0", line)[0] == 401
    assert "pin 4" not in b.output[before:]
    assert p.request("POST", "/api/pin?n=4&v=0", line)[0] == 200
    assert p.request("POST", "/api/pin?n=4&v=0", line)[0] == 401
    p.number -= 2
    assert p.call("GET", "/api/state")[0] == 401
    p.number += 5
    for head in (None, "", "0" * 32 + " 1 " + "0" * 64, line.replace(" ", "  ", 1), line[:-2], line + "0", "a" * 3000):
        assert p.request("GET", "/api/state", head)[0] == 401, head
    wrong = Page(b.address, b"another password")
    assert wrong.call("GET", "/api/state")[0] == 401
    for _ in range(20):
        wrong.request("GET", "/api/hello")
    assert p.call("GET", "/api/state")[0] == 200, "strangers must not push out who knows the password"

    # broken requests
    r = random.Random(1)
    good = f"GET /api/state HTTP/1.1\r\nX-Morley: {line}\r\n\r\n".encode()
    broken = [b"\0" * 9000, b"A" * 9000, b"\n", b"\n\n", b"GET /\n\n", b"POST / HTTP/1.1\r\n\r\n", b"GET " + b"/" * 191 + b"\n\n", b"x: y\r\n" * 2000]
    for _ in range(150):
        data = bytearray(good)
        for _ in range(r.randrange(1, 8)):
            data[r.randrange(len(data))] = r.choice(b"\0\r\n :\xff0aX")
        broken.append(bytes(data) + b"\r\nConnection: close\r\n\r\n")
    for data in broken:
        p.raw(data + b"\r\n", *((80, False) if r.randrange(4) == 0 else (443, True)))
    # what comes after a body is not a request
    for head in (b"Content-Length: 5", b"Transfer-Encoding: chunked"):
        assert p.raw(b"POST /api/x HTTP/1.1\r\n" + head + b"\r\n\r\nGET / HTTP/1.1\r\n\r\n").count(b"HTTP/1.1 ") == 1

    # broken encryption: changed first messages, changed records, and messages out of place
    incoming, outgoing = ssl.MemoryBIO(), ssl.MemoryBIO()
    try:
        p.context.wrap_bio(incoming, outgoing).do_handshake()
    except ssl.SSLWantReadError:
        pass
    hello = outgoing.read()
    body = hello[5:]
    attacks = [hello[:n] + b"\0" * 200 for n in range(5, 100, 9)] + [b"\x16\3\1\0\0", b"\x16\3\1\xff\xff" + b"a" * 9000, b"\x17\3\3\0\x20" + b"a" * 32,
               b"\x16\3\1\0\4\1\0\xff\xff" + b"\x16\3\1\1\0" * 60, hello + b"\x17\3\3\0\x40" + b"a" * 64, hello + hello,
               hello + b"\x14\3\3\0\1\1" * 500, hello + b"\x15\3\3\0\2\2\x30"]
    for _ in range(300):
        data = bytearray(hello)
        for _ in range(r.randrange(1, 6)):
            data[r.randrange(5, len(data))] = r.choice((0, 1, 255, r.randrange(256)))
        attacks.append(bytes(data))
    for data in attacks:
        with socket.create_connection((b.address, 443), timeout=10) as s:
            try:
                s.sendall(data)
                s.shutdown(socket.SHUT_WR)
                while s.recv(4096):
                    pass
            except ConnectionError:
                pass
    zero = body.index(bytes.fromhex("001d0020")) + 4  # a key that would make the secret known
    with socket.create_connection((b.address, 443), timeout=10) as s:
        s.sendall(hello[:5] + body[:zero] + b"\0" * 32 + body[zero + 32:])
        assert s.recv(100) == b"\x15\3\3\0\2\2\x2f"
    # the first message in pieces is valid
    with socket.create_connection((b.address, 443), timeout=10) as s:
        s.sendall(b"".join(b"\x16\3\1" + struct.pack(">H", len(body[n:n + 60])) + body[n:n + 60] for n in range(0, len(body), 60)))
        assert s.recv(5)[:3] == b"\x16\3\3"
    # one bit changed on the way ends the connection without an answer
    inside, outside = ssl.MemoryBIO(), ssl.MemoryBIO()
    tls = p.context.wrap_bio(inside, outside)
    with socket.create_connection((b.address, 443), timeout=10) as s:
        while True:
            try:
                tls.do_handshake()
                break
            except ssl.SSLWantReadError:
                s.sendall(outside.read())
                inside.write(s.recv(4096))
        tls.write(b"GET / HTTP/1.1\r\n\r\n")
        data = bytearray(outside.read())
        data[-20] ^= 1
        s.sendall(data)
        answer = b""
        while piece := s.recv(4096):
            answer += piece
        assert len(answer) < 60, answer
    # a connection without a request, as browsers open, and one that never ends its request
    for data, limit in ((b"", 6), (hello, 6)):
        idle = socket.create_connection((b.address, 443))
        idle.sendall(data)
        start = time.monotonic()
        assert p.call("GET", "/api/state")[0] == 200
        assert time.monotonic() - start < limit, time.monotonic() - start
        idle.close()
    # a page that stays open gives its place at once
    c = http.client.HTTPSConnection(b.address, context=p.context, timeout=10)
    assert p.call("GET", "/api/state", c)[0] == 200
    start = time.monotonic()
    assert p.call("GET", "/api/state")[0] == 200
    assert time.monotonic() - start < 1, time.monotonic() - start
    c.close()
    # both ports together
    sender = threading.Thread(target=b.echo, args=(200000,))
    sender.start()
    while sender.is_alive():
        assert p.call("GET", "/api/state")[0] == 200
    sender.join()
    b.echo(1000)
    assert b.process.poll() is None


def scenario_page_script(folder):
    """The cryptography written for the page gives the same as Python's; needs node."""
    if shutil.which("node") is None:
        return print("skipped: no node")
    with open(f"{HERE}/../../net/webPage.html") as f:
        script = f.read().split("<script>")[1].split("const $ =")[0]
    cases = [(os.urandom(r % 65).hex(), os.urandom(r * 7 % 200).hex()) for r in range(1, 130)]
    script += f"""
        const derived = ["12345678", "é".repeat(32)].map(p => hex(derive(p, unhex("00112233445566778899aabbccddeeff"))));
        console.log(JSON.stringify([derived, {json.dumps(cases)}.map(([k, m]) => hex(hmac(unhex(k + "00"))(m ? unhex(m) : new Uint8Array())))]));"""
    derived, signed = json.loads(subprocess.run(["node", "-e", script], capture_output=True, check=True).stdout)
    salt = bytes.fromhex("00112233445566778899aabbccddeeff")
    assert derived == [hashlib.pbkdf2_hmac("sha256", p.encode(), salt, 10000).hex() for p in ("12345678", "é" * 32)]
    # HMAC pads short keys with zeros, so the zero added for unhex changes nothing (keys of 64 bytes ignore it in the page)
    assert signed == [hmac.new(bytes.fromhex(k), bytes.fromhex(m), "sha256").hexdigest() for k, m in cases]


def main():
    """Runs the scenarios.

    @author Érick Radmann
    """
    scenarios = {n[9:]: f for n, f in globals().items() if n.startswith("scenario_")}
    if len(sys.argv) == 3 and sys.argv[1] == "--inside":
        with tempfile.TemporaryDirectory() as folder:
            status = 1
            try:
                scenarios[sys.argv[2]](folder)
                status = 0
            finally:
                sys.stdout.flush()
                if status != 0:
                    import traceback
                    traceback.print_exc()
                subprocess.run(["rm", "-rf", folder])
                os.killpg(0, signal.SIGKILL) if status == 0 and not print("passed", flush=True) else os._exit(1)
    chosen = sys.argv[1:] or list(scenarios)
    with tempfile.TemporaryDirectory() as folder:
        environment = dict(os.environ, MORLEY_HOST=f"{folder}/host")
        if len(sys.argv) > 1:
            environment["MORLEY_SHOW"] = "1"
        subprocess.run([f"{HERE}/build.sh", f"{folder}/host"], check=True)
        started = [(n, subprocess.Popen(["unshare", "-Urn", "--pid", "--fork", "--kill-child", sys.executable, __file__, "--inside", n],
                                        env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True))
                   for n in chosen]
        failures = 0
        for name, process in started:
            try:
                output = process.communicate(timeout=150)[0].decode(errors="replace")
            except subprocess.TimeoutExpired:
                process.kill()
                output = "timeout\n" + process.communicate()[0].decode(errors="replace")
            passed = output.rstrip().endswith("passed")
            failures += not passed
            print(f"{'ok  ' if passed else 'FAIL'} {name}", flush=True)
            if not passed or len(sys.argv) > 1:
                print(output)
    sys.exit(failures != 0)


if __name__ == "__main__":
    main()
