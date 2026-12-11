# SPDX-License-Identifier: LicenseRef-CSSL-1.0

"""Plays, in the terminal, the ASCII movie a UE receives from sender.py.

Runs in the network namespace of the UE container and reads the IP packets the UE writes to
its interface (oaimbs_ue1 for broadcast, oaitun_ue1 for multicast) with a packet socket, so it
does not depend on multicast routing or group membership in the container. The status line
counts the datagrams received and, from the gaps in their sequence numbers, those lost since
the first one received.
"""

import argparse
import os
import select
import socket
import struct
import sys
import time

ETH_P_ALL = 0x0003
PACKET_OUTGOING = 4
WIDTH = 68
HEADLESS = False


def open_socket(iface):
    """Waits for the interface: the UE creates it once it receives a session (or has a PDU session)"""
    waiting = False
    while True:
        try:
            s = socket.socket(socket.AF_PACKET, socket.SOCK_DGRAM, socket.htons(ETH_P_ALL))
            s.bind((iface, 0))
            return s
        except OSError:
            if not waiting:
                draw(None, f"waiting for {iface}: the UE has not received the session yet")
                waiting = True
            time.sleep(0.5)


def parse(packet, port):
    """The UDP payload of an IPv4 packet to the port, or None"""
    if len(packet) < 28 or packet[0] >> 4 != 4 or packet[9] != socket.IPPROTO_UDP:
        return None
    ihl = (packet[0] & 0x0F) * 4
    if struct.unpack_from("!H", packet, ihl + 2)[0] != port:
        return None
    return packet[ihl + 8:]


def draw(picture, status):
    if HEADLESS:
        return
    out = ["\x1b[H"]
    lines = picture.split("\n") if picture else []
    for i in range(13):
        out.append((lines[i] if i < len(lines) else "").ljust(WIDTH)[:WIDTH] + "\x1b[K\n")
    out.append("\x1b[K\n\x1b[7m" + status.ljust(WIDTH)[:max(WIDTH, len(status))] + "\x1b[0m\x1b[K")
    sys.stdout.write("".join(out))
    sys.stdout.flush()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--iface", required=True)
    p.add_argument("--port", type=int, default=5004)
    p.add_argument("--name", default=os.uname().nodename)
    p.add_argument("--headless", type=float, metavar="SECONDS",
                   help="draw nothing, print the status line every 5 s and stop after SECONDS")
    a = p.parse_args()
    global HEADLESS
    HEADLESS = a.headless is not None
    t_end = time.monotonic() + a.headless if HEADLESS else None
    t_print = 0.0

    if not HEADLESS:
        sys.stdout.write("\x1b[2J")
    s = open_socket(a.iface)
    first_seq = last_seq = None
    received = 0
    picture = None
    frame = ""
    last_rx = start = None
    status = ""
    draw(None, f"{a.name}: tuned in on {a.iface}, waiting for the stream")
    while True:
        ready, _, _ = select.select([s], [], [], 0.5)
        now = time.monotonic()
        if ready:
            packet, addr = s.recvfrom(65535)
            payload = None if addr[2] == PACKET_OUTGOING else parse(packet, a.port)
            if payload and payload.startswith(b"MBSDEMO "):
                header, _, body = payload.decode(errors="replace").partition("\n")
                _, seq, index, total = header.split()
                seq = int(seq)
                if first_seq is None:
                    first_seq, start = seq, now
                if last_seq is None or seq > last_seq:
                    last_seq = seq
                received += 1
                picture, frame, last_rx = body, f"{index}/{total}", now
        if HEADLESS and now >= t_end:
            print(status if first_seq is not None else f" {a.name} | {a.iface} | nothing received", flush=True)
            return 0
        if first_seq is None:
            continue
        expected = last_seq - first_seq + 1
        lost = max(0, expected - received)
        quiet = now - last_rx
        elapsed = int(now - start)
        status = (f" {a.name} | {a.iface} | frame {frame} | received {received} | lost {lost} "
                  f"({100 * lost / expected:.1f}%) | {elapsed // 60:02d}:{elapsed % 60:02d}")
        if quiet > 1.5:
            status += f" | NO SIGNAL for {quiet:.0f}s"
        draw(picture, status)
        if HEADLESS and now >= t_print:
            print(status, flush=True)
            t_print = now + 5


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.stdout.write("\x1b[0m\n")
