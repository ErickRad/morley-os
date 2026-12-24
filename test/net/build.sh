#!/bin/sh
# Builds the network code for the PC, with checks for invalid memory use.
# usage: test/net/build.sh OUTPUT
set -e
cd "$(dirname "$0")/../.."
objects=$(mktemp -d)
trap 'rm -r "$objects"' EXIT
flags="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude -Ithird_party/monocypher"
for file in monocypher monocypher-ed25519; do
    gcc -g -O2 -c third_party/monocypher/$file.c -o "$objects/$file.o"
done
g++ -std=c++17 -w -fpermissive $flags -include test/net/host.h -c test/net/host.cpp -o "$objects/host.o"
for file in net/station net/wpa net/ip net/dns net/web net/tls net/sshServer crypto/aes crypto/sha1 crypto/sha256 crypto/p256 crypto/tkip crypto/crc32 fs/vfs; do
    g++ -std=c++17 -w $flags -include test/net/host.h -c $file.cpp -o "$objects/$(basename $file).o"
done
g++ $flags "$objects"/*.o -lpthread -o "$1"
