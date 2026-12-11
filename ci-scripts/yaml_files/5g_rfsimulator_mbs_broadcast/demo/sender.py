# SPDX-License-Identifier: LicenseRef-CSSL-1.0

"""Streams an ASCII movie to a multicast group over UDP, one datagram per frame, in a loop.

The movie is in the format of sw1.txt from the Star Wars ASCIIMATION: each frame is a line
with its duration in 1/15 s, followed by 13 lines of picture. Like a video stream, it sends
at a constant rate, one datagram every 1/15 s with the current picture, so a receiver that
tunes in sees it at once. Each datagram carries a header line "MBSDEMO <seq> <frame> <frames>"
and the 13 lines; seq counts every datagram sent, so that a receiver can count what it lost.
"""

import argparse
import socket
import sys
import time

LINES_PER_FRAME = 13
TICK = 1 / 15


def load(path):
    lines = open(path, encoding="ascii", errors="replace").read().split("\n")
    step = LINES_PER_FRAME + 1
    frames = []
    for i in range(0, len(lines) - step + 1, step):
        try:
            duration = int(lines[i].strip() or 1)
        except ValueError:
            continue
        frames.append((duration, "\n".join(line.rstrip() for line in lines[i + 1:i + step])))
    return frames


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--movie", required=True)
    p.add_argument("--group", required=True)
    p.add_argument("--port", type=int, default=5004)
    p.add_argument("--speed", type=float, default=1.0, help="playback speed factor")
    a = p.parse_args()

    frames = load(a.movie)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 8)
    print(f"streaming {len(frames)} frames to {a.group}:{a.port}", flush=True)
    seq = 0
    deadline = time.monotonic()
    while True:
        for index, (duration, picture) in enumerate(frames):
            for _ in range(max(1, duration)):
                seq += 1
                s.sendto(f"MBSDEMO {seq} {index + 1} {len(frames)}\n{picture}".encode(), (a.group, a.port))
                if seq % 450 == 0:
                    print(f"sent {seq} datagrams (frame {index + 1}/{len(frames)})", flush=True)
                deadline += TICK / a.speed
                time.sleep(max(0.0, deadline - time.monotonic()))


if __name__ == "__main__":
    sys.exit(main())
