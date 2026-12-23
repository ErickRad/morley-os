#!/usr/bin/env python3
"""Liga o cliente ssh do PC ao servidor SSH do Morley pela porta serial.

  Uma vez:  tools/morley-ssh.py --setup ~/.ssh/id_ed25519.pub
  Entrar:   ssh -o ProxyCommand="tools/morley-ssh.py" root@morley
  Rede:     tools/morley-ssh.py --listen 0.0.0.0:2222   (ssh -p 2222 root@IP-DO-PC)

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
    """Mostra uma mensagem no terminal do PC.

    @param text mensagem
    @author Érick Radmann
    """
    print(f"morley-ssh: {text}", file=sys.stderr)


def open_port(name):
    """Abre a porta com uso exclusivo; uma segunda conexao falha em vez de misturar dados.

    @param name dispositivo serial
    @return porta aberta
    @author Érick Radmann
    """
    return serial.Serial(name, 115200, timeout=0.05, exclusive=True)


def read_until(port, pattern, seconds):
    """Le ate encontrar a expressao regular.

    @param port porta serial
    @param pattern expressao regular em bytes
    @param seconds tempo limite
    @return tudo o que foi lido
    @author Érick Radmann
    """
    data = b""
    end = time.monotonic() + seconds
    while time.monotonic() < end and not re.search(pattern, data):
        data += port.read(port.in_waiting or 1)
    return data


def start_server(port):
    """Pede ao console para iniciar o sshd. Nenhum byte do cliente passa antes disso.

    @param port porta serial
    @return bytes que chegaram depois do aviso de pronto
    @author Érick Radmann
    """
    for _ in range(4):
        port.reset_input_buffer()
        port.write(b"\x03sshd\r")
        # a placa ignora a entrada por 1 s depois de cada sessao: esperar mais que isso
        data = read_until(port, re.escape(READY) + rb"|\nsshd: [^\n]*\n", 2.5)
        if READY in data:
            return data.split(READY, 1)[1]
        problem = re.search(rb"\nsshd: ([^\r\n]*)", data)
        if problem:
            raise SystemExit(f"morley-ssh: {problem.group(1).decode(errors='replace')}")
    raise SystemExit("morley-ssh: a placa nao respondeu (o Morley esta rodando?)")


def relay(port, read_fd, write):
    """Repassa bytes ate a sessao acabar.

    SEGURANCA: depois de END a serial volta a ser um console root sem senha,
    entao nada mais do cliente pode ser enviado.

    @param port porta serial
    @param read_fd descritor de onde vem os dados do cliente
    @param write funcao que entrega dados ao cliente
    @author Érick Radmann
    """
    data = start_server(port)
    seen = b""  # final do que ja foi repassado: END pode chegar em pedacos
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
                return  # cliente caiu: a placa percebe pelo keepalive
            port.write(from_client)
        else:
            return


def setup(port, key_file):
    """Envia a semente aleatoria e autoriza uma chave publica.

    @param port porta serial
    @param key_file arquivo .pub do tipo ssh-ed25519
    @author Érick Radmann
    """
    with open(key_file, encoding="utf-8") as f:
        fields = f.read().split()
    if len(fields) < 2 or fields[0] != "ssh-ed25519" or not re.fullmatch(r"[A-Za-z0-9+/=]+", fields[1]):
        raise SystemExit("morley-ssh: use uma chave publica ssh-ed25519 (ssh-keygen -t ed25519)")

    def run(command):
        """Executa um comando no console da placa.

        @param command linha de comando
        @return resposta, com o eco
        @author Érick Radmann
        """
        port.reset_input_buffer()
        for byte in command.encode() + b"\r":
            port.write(bytes([byte]))
        reply = read_until(port, rb"\n/[^\n]* \$ $", 5)
        if not reply.rstrip().endswith(b"$"):
            raise SystemExit("morley-ssh: a placa nao respondeu (o Morley esta rodando?)")
        return reply

    run("\x03")
    line = f"ssh-ed25519 {fields[1]}"
    if line.encode() in run("cat /etc/ssh/authorized_keys").replace(b"\r", b""):
        log("esta chave ja estava autorizada")
    else:
        run(f"echo {line} >> /etc/ssh/authorized_keys")
    # soma a semente atual, para nunca reduzir a entropia que ja existe
    run(f"echo {secrets.token_hex(32)} >> /etc/ssh/seed")
    # o comando com a semente fica no historico: empurra-o para fora
    for _ in range(16):
        run("pwd")
    if b"sync:" in run("sync"):
        raise SystemExit("morley-ssh: a placa nao conseguiu gravar na flash")
    log("pronto")


def listen(port_name, address):
    """Atende conexoes TCP, uma por vez.

    @param port_name dispositivo serial
    @param address [host:]porta
    @author Érick Radmann
    """
    host, _, number = address.rpartition(":")
    server = socket.create_server((host or "127.0.0.1", int(number)))
    log(f"ouvindo em {host or '127.0.0.1'}:{number}")
    while True:
        client, peer = server.accept()
        log(f"conexao de {peer[0]}")
        try:
            with client, open_port(port_name) as port:
                relay(port, client.fileno(), client.sendall)
        except (OSError, SystemExit) as error:
            log(f"conexao encerrada: {error}")


def write_stdout(data):
    """Escreve tudo na saida padrao.

    @param data bytes
    @author Érick Radmann
    """
    while data:
        data = data[os.write(1, data):]


parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("--port", default="/dev/ttyUSB0")
group = parser.add_mutually_exclusive_group()
group.add_argument("--setup", metavar="CHAVE.pub")
group.add_argument("--listen", metavar="[HOST:]PORTA")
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
