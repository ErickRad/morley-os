#!/usr/bin/env python3
"""Tries the commands on the board through the serial port, in about 15 seconds.

  test/boardTests.py [PORT]        needs pyserial; close the serial monitor first

Files are created only in /tmp and removed at the end. The clock is changed.
The console must be open: log in as root first if root has a password.

@author Érick Radmann
"""
import re
import sys
import time

import serial

PROMPT = r"(?m)^/\S* [#$] $"
DENIED = "permission denied"

# command and expected output; a compiled pattern only has to appear in it
CHECKS = [
    # lists of commands and errors
    ("true && echo a || echo b", "a"), ("false && echo a || echo b", "b"), ("false; echo c", "c"), ("echo a # b", "a"),
    ('echo "a;b" "x && y"', "a;b x && y"), ("echo a &&", re.compile("syntax error")), ("ls -z", re.compile("unknown option")),
    # text
    ('echo "b 2" > a; echo "a 10" >> a; echo "c 1" >> a; echo "a 10" >> a', ""), ("sort a", "a 10\na 10\nb 2\nc 1"),
    ("sort -u a", "a 10\nb 2\nc 1"), ("sort a | uniq -c", re.compile(r"^ *2 a 10\n *1 b 2\n *1 c 1$")),
    ('cut -d " " -f 2 a | sort -n', "1\n2\n10\n10"), ("cat a | tr a-c A-C", "B 2\nA 10\nC 1\nA 10"), ("sed s/1/X/ a", "b 2\na X0\nc X\na X0"),
    ("sed -i s/c/z/ a; grep -n z a", re.compile("^3:z 1$")), ("grep -v 10 a", "b 2\nz 1"), ("grep no a && echo yes || echo no", "no"),
    ("tac a", "a 10\nz 1\na 10\nb 2"), ("echo abc | rev", "cba"), ("seq 5 | tee s | wc -l", "5"), ("seq 9 | tail -n 2", "8\n9"),
    ("cp a b; cmp a b && echo same", "same"), ("base64 a | base64 -d | cksum", re.compile("^[0-9a-f]{8} 18")),
    ("echo -n abc | sha256sum", re.compile("^ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")),
    # trees and scripts
    ("mkdir -p x/y/z; echo 1 > x/y/f; cp -r x w; cat w/y/f", "1"), ("rm -rf x w none; ls x", re.compile("not found")),
    ('echo "echo one; false || echo two" > s.sh; echo "echo three | rev" >> s.sh; sh s.sh', "one\ntwo\neerht"),
    ('echo "sh r.sh" > r.sh; sh r.sh', "sh: too many scripts inside each other"), ("seq 3 | xargs echo a", "a 1 2 3"),
    ("[ -f a ] && echo y", "y"), ("test 3 -lt 4 && echo y", "y"), ("time sleep 1", re.compile(r"^real 1\.0\d\d s$")),
    # users
    ("chmod 600 a; su morley; id", "uid=1(morley) gid=1(morley)"), ("cat a", "cat: " + DENIED), ("echo k >> a", "shell: " + DENIED),
    ("echo k > /etc/x", "shell: " + DENIED), ("reboot", re.compile("only root")), ("gpio 4 1", re.compile("only root")),
    ("sudo id", "uid=0(root) gid=0(root)"), ("id", re.compile("uid=1")), ("exit; id", re.compile("uid=0")),
    ("echo k > /tmp/r; mkdir -p d/e; echo k > d/f; chmod 700 d; su morley; cat d/f", re.compile(DENIED)), ("ls d", re.compile(DENIED)), ("cd d", re.compile(DENIED)),
    ("cp -r d /tmp/d2", re.compile(DENIED)), ("find . | grep d/ || echo none", "none"), ("cat /etc/ssh/host_key", re.compile(DENIED)),
    ("cat /etc/ssh/seed", re.compile(DENIED)), ("rm /tmp/r", re.compile("denied|only the owner")), ("chmod 777 a", re.compile("denied|only the owner")),
    ("echo exit > /tmp/m; sh /tmp/m; whoami", "root"), ("whoami", "root"), ("rm -r /tmp/m /tmp/r d; passwd -x", re.compile("usage|option")),
    # clock and tasks
    ('date -s "2028-02-29 12:00:00"; date', re.compile("^Tue 2028-02-29 12:00:00")), ("date -s 2026-02-30", re.compile("invalid")),
    ("bluetooth on", re.compile("announced as")), ("bluetooth status", re.compile("^on, waiting")),
    ("ps | grep -c net", re.compile("^[1-9]")), ("bluetooth off && bluetooth status", "off"),
    ("selftest && echo fine", re.compile("fine$")), ("run spin; pkill spin; pgrep spin || echo none", re.compile("none$")),
    # web page, without changing how it is set up
    ("web status", re.compile("(?s)^(on|off).*\npins allowed: ")), ("web pins 4,99", re.compile("^web: ")), ("web pins 4,", re.compile("^web: ")),
    ("web now", re.compile("usage")), ("su morley; web off; exit", re.compile("only root")),
    # hardware, without anything connected
    ("lshw", re.compile("Chip: +ESP32")), ("adc 34", re.compile(r"^GPIO34 +\d+ +\d+ mV")), ("adc 5", re.compile("analog pins")),
    ("pwm 4 1000 100; sleep 1; gpio 4", "1"), ("pwm 4 1000 0; sleep 1; gpio 4", "0"), ("pwm 4 off; pwm", ""), ("pwm 34 50 5", re.compile("input only")),
    ("netstat", re.compile("^STATE")), ("host a..b", re.compile("invalid name|no network")),
]


def main():
    """Runs the checks and exits with 1 if one fails.

    @author Érick Radmann
    """
    port = serial.Serial(baudrate=115200, timeout=0.01)
    port.port = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyUSB0"
    port.dtr = port.rts = False  # opening the port must not reset the board
    port.open()

    def run(command, limit=8):
        """Types a command.

        @param command command line
        @param limit seconds to wait for the prompt
        @return output, without the echo and the prompt
        @author Érick Radmann
        """
        for byte in command.encode() + b"\r":
            port.write(bytes([byte]))
            time.sleep(0.0005)
        text, end = "", time.monotonic() + limit
        while not re.search(PROMPT, text):
            if time.monotonic() > end:
                raise SystemExit(f"no prompt after {command!r}: {text!r}")
            text += port.read(4096).decode(errors="backslashreplace").replace("\r", "")
        return re.sub(r"\n?/\S* [#$] $", "", text.split("\n", 1)[1])

    time.sleep(2.5)  # some adapters reset the board even so
    port.write(b"\x03")
    time.sleep(0.3)
    port.reset_input_buffer()
    run("rm -rf /tmp/t; mkdir /tmp/t; cd /tmp/t")
    before, failures = run("free"), 0
    for command, expected in CHECKS:
        got = run(command)
        if not (expected.search(got) if isinstance(expected, re.Pattern) else got == expected):
            failures += 1
            print(f"FAIL {command}\n  got      {got!r}\n  expected {expected!r}")
    run("rm -rf /tmp/t/a /tmp/t/b /tmp/t/s /tmp/t/s.sh /tmp/t/r.sh")
    after = run("free")
    def used_bytes(text):
        """Reads the memory in use from the output of free.

        @param text output of free
        @return bytes
        @author Érick Radmann
        """
        return int(re.search(r"Heap in use: +(\d+)", text).group(1))

    # less than before is fine: Bluetooth returns the SSH buffer until the next connection
    if used_bytes(after) > used_bytes(before):
        failures += 1
        print(f"FAIL memory lost\n  before {before!r}\n  after  {after!r}")
    run("cd; rm -r /tmp/t")
    print(f"{len(CHECKS) + 1 - failures} of {len(CHECKS) + 1} checks passed")
    sys.exit(failures != 0)


if __name__ == "__main__":
    main()
