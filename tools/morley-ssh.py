#!/usr/bin/env python3
"""Connects the PC's ssh client to the Morley SSH server through the serial port or the Bluetooth.

  Once:     tools/morley-ssh.py --setup ~/.ssh/id_ed25519.pub
  Log in:   ssh -o ProxyCommand="tools/morley-ssh.py" root@morley
  Bluetooth, after "bluetooth on" on the board (Linux only):
            ssh -o ProxyCommand="tools/morley-ssh.py --bluetooth" root@morley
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

try:
    import serial
except ImportError:  # not needed for --bluetooth
    serial = None

READY = b"MORLEY-SSH-READY\r\n"
END = b"\r\nMORLEY-SSH-END\r\n"

# Nordic UART service, offered by net/bluetooth.cpp
UART = "6e40000%d-b5a3-f393-e0a9-e50e24dcca9e"
SERVICE, TO_BOARD, FROM_BOARD = UART % 1, UART % 2, UART % 3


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

    SECURITY: after END the serial port is the console again, open to root if there is no
    password, so nothing else from the client may be sent.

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
        reply = read_until(port, rb"\n/[^\n]* [#$] $|login: $", 5)
        if reply.endswith(b"login: "):
            raise SystemExit("morley-ssh: log in as root on the console first")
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
    run("touch /etc/ssh/seed; chmod 600 /etc/ssh/seed")
    # added to the current seed, so existing entropy is never reduced
    run(f"echo {secrets.token_hex(32)} >> /etc/ssh/seed")
    # the command holding the seed stays in the history: push it out
    for _ in range(16):
        run("pwd")
    if b"sync:" in run("sync"):
        raise SystemExit("morley-ssh: the board could not write to its flash")
    log("done")


def find_board(objects, name):
    """Looks for the board among what BlueZ knows.

    @param objects objects of BlueZ
    @param name name of the board
    @return its path, or None
    @author Érick Radmann
    """
    for path, interfaces in objects.items():
        device = interfaces.get("org.bluez.Device1", {})
        # RSSI: heard now, and not only remembered; a previous connection may still be ending
        if SERVICE in device.get("UUIDs", []) and device.get("Alias") == name and "RSSI" in device and not device["Connected"]:
            return path
    return None


def relay_bluetooth(name):
    """Connects to the board through BlueZ and relays the ssh client on the standard input and output.

    @param name name of the board
    @author Érick Radmann
    """
    # packages python3-dbus and python3-gi, which come with most Linux desktops
    import dbus
    from dbus.mainloop.glib import DBusGMainLoop
    from gi.repository import GLib

    bus = dbus.SystemBus(mainloop=DBusGMainLoop())

    def interface(path, kind):
        """Gives access to an object of BlueZ.

        @param path object
        @param kind interface
        @return proxy
        @author Érick Radmann
        """
        return dbus.Interface(bus.get_object("org.bluez", path), kind)

    manager = interface("/", "org.freedesktop.DBus.ObjectManager")

    def wait_for(search, seconds):
        """Waits until BlueZ knows something.

        @param search function that receives the objects and returns something true
        @param seconds time limit
        @return what search returned
        @author Érick Radmann
        """
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            found = search(manager.GetManagedObjects())
            if found:
                return found
            time.sleep(0.1)
        return None

    adapters = [path for path, i in manager.GetManagedObjects().items() if "org.bluez.Adapter1" in i]
    if not adapters:
        raise SystemExit("morley-ssh: this PC has no Bluetooth")
    adapter = interface(adapters[0], "org.bluez.Adapter1")
    adapter.SetDiscoveryFilter({"UUIDs": dbus.Array([SERVICE], signature="s"), "Transport": "le"})
    adapter.StartDiscovery()
    try:
        path = wait_for(lambda objects: find_board(objects, name), 15)
    finally:
        adapter.StopDiscovery()
    if not path:
        raise SystemExit(f"morley-ssh: {name} was not found (run bluetooth on, on the board)")
    device = interface(path, "org.bluez.Device1")
    for attempt in range(3):  # BlueZ sometimes gives up on a connection in the first second
        try:
            device.Connect(timeout=20)
            break
        except dbus.DBusException as error:
            if attempt == 2:
                raise SystemExit(f"morley-ssh: could not connect: {error.get_dbus_message()}")
            time.sleep(0.5)
    try:
        def lines(objects):
            """Finds the two characteristics.

            @param objects objects of BlueZ
            @return their paths, or None while BlueZ is still reading the table of the board
            @author Érick Radmann
            """
            if not objects.get(path, {}).get("org.bluez.Device1", {}).get("ServicesResolved"):
                return None
            paths = {i["org.bluez.GattCharacteristic1"]["UUID"]: p for p, i in objects.items()
                     if p.startswith(path) and "org.bluez.GattCharacteristic1" in i}
            return (paths[TO_BOARD], paths[FROM_BOARD]) if TO_BOARD in paths and FROM_BOARD in paths else None

        found = wait_for(lines, 15)
        if not found:
            raise SystemExit("morley-ssh: the board did not offer the serial line")
        output, incoming = (interface(p, "org.bluez.GattCharacteristic1") for p in found)
        size = bus.get_object("org.bluez", found[0]).Get("org.bluez.GattCharacteristic1", "MTU",
                                                       dbus_interface="org.freedesktop.DBus.Properties") - 3
        loop = GLib.MainLoop()

        def changed(_kind, values, _removed, path=None):
            """Receives the news about the board: data, or the end of the connection.

            @param values properties that changed
            @param path object they belong to
            @author Érick Radmann
            """
            if path == found[1] and "Value" in values:
                write_stdout(bytes(values["Value"]))
            elif path == device.object_path and values.get("Connected") == 0:
                loop.quit()

        def from_client(*_):
            """Sends the next bytes of the client. The board confirms them only when it has room for more.

            @return False: called again only after the confirmation
            @author Érick Radmann
            """
            data = os.read(0, int(size))
            if data:
                output.WriteValue(dbus.ByteArray(data), {"type": "request"}, reply_handler=wait_client,
                                  error_handler=lambda error: loop.quit())
            else:
                loop.quit()
            return False

        def wait_client():
            """Waits for bytes of the client.

            @author Érick Radmann
            """
            GLib.io_add_watch(0, GLib.IO_IN | GLib.IO_HUP, from_client)

        bus.add_signal_receiver(changed, "PropertiesChanged", "org.freedesktop.DBus.Properties", path_keyword="path")
        incoming.StartNotify()
        wait_client()
        loop.run()
        incoming.StopNotify()
    except dbus.DBusException as error:
        if error.get_dbus_name() != "org.bluez.Error.Failed" and "Not connected" not in str(error):
            raise SystemExit(f"morley-ssh: {error.get_dbus_message()}")
    finally:
        try:
            device.Disconnect()
        except dbus.DBusException:
            pass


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
group.add_argument("--bluetooth", metavar="NAME", nargs="?", const="morley", help="name of the board; morley if omitted")
options = parser.parse_args()

try:
    if options.bluetooth:
        relay_bluetooth(options.bluetooth)
    elif serial is None:
        raise SystemExit("morley-ssh: the serial port needs pyserial (pip install pyserial)")
    elif options.listen:
        listen(options.port, options.listen)
    else:
        with open_port(options.port) as serial_port:
            if options.setup:
                setup(serial_port, options.setup)
            else:
                relay(serial_port, 0, write_stdout)
except OSError as error:  # the errors of pyserial are also of this kind
    raise SystemExit(f"morley-ssh: {error}")
except KeyboardInterrupt:
    pass
