#!/usr/bin/env python3
"""Connects the PC's ssh client to the Morley SSH server through the serial port.

  Once:     tools/morley-ssh.py --setup ~/.ssh/id_ed25519.pub
  Log in:   ssh -o ProxyCommand="tools/morley-ssh.py" root@morley
  Network:  tools/morley-ssh.py --listen 0.0.0.0:2222   (ssh -p 2222 root@PC-ADDRESS)

@author Érick Radmann
"""
import argparse
import os
import re
import secrets
import select
import socket
import sys
import time

import serial

READY = b"MORLEY-SSH-READY\r\n"
END = b"\r\nMORLEY-SSH-END\r\n"


def log(text):
    """Shows a message on the PC terminal.

    @param text message
    @author Érick Radmann
    """
    print(f"morley-ssh: {text}", file=sys.stderr)


def open_port(name):
    """Opens the port for exclusive use; a second connection fails instead of mixing data.

    @param name serial device
    @return open port
    @author Érick Radmann
    """
    return serial.Serial(name, 115200, timeout=0.05, exclusive=True)


def read_until(port, pattern, seconds):
    """Reads until the regular expression is found.

    @param port serial port
    @param pattern regular expression in bytes
    @param seconds time limit
    @return everything that was read
    @author Érick Radmann
    """
    data = b""
    end = time.monotonic() + seconds
    while time.monotonic() < end and not re.search(pattern, data):
        data += port.read(port.in_waiting or 1)
    return data


def start_server(port):
    """Asks the console to start sshd. No client byte goes through before that.

    @param port serial port
    @return bytes that arrived after the ready marker
    @author Érick Radmann
    """
    for _ in range(4):
        port.reset_input_buffer()
        port.write(b"\x03sshd\r")
        # the board ignores input for 1 s after each session: wait longer than that
        data = read_until(port, re.escape(READY) + rb"|\nsshd: [^\n]*\n", 2.5)
        if READY in data:
            return data.split(READY, 1)[1]
        problem = re.search(rb"\nsshd: ([^\r\n]*)", data)
        if problem:
            raise SystemExit(f"morley-ssh: {problem.group(1).decode(errors='replace')}")
    raise SystemExit("morley-ssh: the board did not answer (is Morley running?)")


def relay(port, read_fd, write):
    """Relays bytes until the session ends.

    SECURITY: after END the serial port is a root console without a password again,
    so nothing else from the client may be sent.

    @param port serial port
    @param read_fd descriptor the client data comes from
    @param write function that delivers data to the client
    @author Érick Radmann
    """
    data = start_server(port)
    seen = b""  # tail of what was already relayed: END may arrive in pieces
    port.timeout = 0
    while True:
        seen += data
        if data:
            write(data)
        if END in seen:
            return
        seen = seen[-len(END):]
        data = b""
        ready, _, _ = select.select([port.fileno(), read_fd], [], [], 60)
        if port.fileno() in ready:
            data = port.read(4096)
        elif read_fd in ready:
            from_client = os.read(read_fd, 512)
            if not from_client:
                return  # client gone: the board notices through the keepalive
            port.write(from_client)
        else:
            return


def setup(port, key_file):
    """Sends the random seed and authorizes a public key.

    @param port serial port
    @param key_file .pub file of type ssh-ed25519
    @author Érick Radmann
    """
    with open(key_file, encoding="utf-8") as f:
        fields = f.read().split()
    if len(fields) < 2 or fields[0] != "ssh-ed25519" or not re.fullmatch(r"[A-Za-z0-9+/=]+", fields[1]):
        raise SystemExit("morley-ssh: use an ssh-ed25519 public key (ssh-keygen -t ed25519)")

    def run(command):
        """Runs a command on the board console.

        @param command command line
        @return reply, including the echo
        @author Érick Radmann
        """
        port.reset_input_buffer()
        for byte in command.encode() + b"\r":
            port.write(bytes([byte]))
        reply = read_until(port, rb"\n/[^\n]* [#$] $", 5)
        if reply.endswith(b"$ "):
            raise SystemExit("morley-ssh: the console is not root; type exit on it first")
        if not reply.endswith(b"# "):
            raise SystemExit("morley-ssh: the board did not answer (is Morley running?)")
        return reply

    run("\x03")
    line = f"ssh-ed25519 {fields[1]}"
    if line.encode() in run("cat /etc/ssh/authorized_keys").replace(b"\r", b""):
        log("this key was already authorized")
    else:
        run(f"echo {line} >> /etc/ssh/authorized_keys")
    # added to the current seed, so existing entropy is never reduced
    run(f"echo {secrets.token_hex(32)} >> /etc/ssh/seed")
    # the command holding the seed stays in the history: push it out
    for _ in range(16):
        run("pwd")
    if b"sync:" in run("sync"):
        raise SystemExit("morley-ssh: the board could not write to its flash")
    log("done")


def listen(port_name, address):
    """Serves TCP connections, one at a time.

    @param port_name serial device
    @param address [host:]port
    @author Érick Radmann
    """
    host, _, number = address.rpartition(":")
    server = socket.create_server((host or "127.0.0.1", int(number)))
    log(f"listening on {host or '127.0.0.1'}:{number}")
    while True:
        client, peer = server.accept()
        log(f"connection from {peer[0]}")
        try:
            with client, open_port(port_name) as port:
                relay(port, client.fileno(), client.sendall)
        except (OSError, SystemExit) as error:
            log(f"connection closed: {error}")


def write_stdout(data):
    """Writes everything to standard output.

    @param data bytes
    @author Érick Radmann
    """
    while data:
        data = data[os.write(1, data):]


parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("--port", default="/dev/ttyUSB0")
group = parser.add_mutually_exclusive_group()
group.add_argument("--setup", metavar="KEY.pub")
group.add_argument("--listen", metavar="[HOST:]PORT")
options = parser.parse_args()

try:
    if options.listen:
        listen(options.port, options.listen)
    else:
        with open_port(options.port) as serial_port:
            if options.setup:
                setup(serial_port, options.setup)
            else:
                relay(serial_port, 0, write_stdout)
except (OSError, serial.SerialException) as error:
    raise SystemExit(f"morley-ssh: {error}")
except KeyboardInterrupt:
    pass
