# MBS video broadcast tutorial: Star Wars over 5G broadcast

Two UEs watch the ASCII Star Wars movie over one MBS broadcast session. While
it plays, a third UE is switched on: it finds the session in the cell's MCCH
by itself and joins the movie in the middle. The gNB sends each picture once,
on the session's group address (G-RNTI), however many UEs watch.

```
towel.blinkenlights.nl ──► sender ──► MB-UPF ──► gNB ──► one PTM transmission ──► mbs-ue1, mbs-ue2 (mbs-ue3 later)
       (telnet)          (mbs-as)    (mbs-cn)                                      oaimbs_ue1 ──► receiver
```

- **movie**: the ASCII movie of Simon Jansen (asciimation.co.nz), streamed by
  the telnet server `towel.blinkenlights.nl`, which sends every picture
  complete. The host needs access to the internet.
- **sender**: runs in the network of the application server `mbs-as`, sends
  each picture as one UDP datagram (about 1 KB) to `239.0.0.25:5000`, and the
  current picture again every second.
- **receiver**: runs on a UE, receives the datagrams on the UE's broadcast
  interface `oaimbs_ue1` and prints them.

This tutorial builds on the [MBS tutorial](MBS_Tutorial.md): same testbed
(`ci-scripts/yaml_files/5g_rfsimulator_mbs`), core and images. Get
the code, the core and the images as described there: the core
`phinetech/open5gs_core:mbs-mc-71802f518` and the gNB and UE
`phinetech/oai-gnb:mbs-b4ff5c0799` and `phinetech/oai-nr-ue:mbs-b4ff5c0799`
(commit `b4ff5c0799` of the branch `mbs-tutorial-images` of
https://github.com/phinetech/openairinterface5g). A UE image without the
broadcast HARQ fix in it can crash when the third UE starts during the movie.
You need five terminals of at least 80×25 characters. Run all commands from the testbed
directory:

```bash
cd ~/openairinterface5g/ci-scripts/yaml_files/5g_rfsimulator_mbs
```

Pull the images and name them in a `.env` there, which `docker compose`
reads in every terminal. Without it, the compose file takes the local images
`open5gs_core:mbs-mc`, `oai-gnb:mbs` and `oai-nr-ue:mbs` instead, whatever
they contain:

```bash
docker pull phinetech/open5gs_core:mbs-mc-71802f518
docker pull phinetech/oai-gnb:mbs-b4ff5c0799
docker pull phinetech/oai-nr-ue:mbs-b4ff5c0799
cat > .env <<'EOF'
CN_IMG=phinetech/open5gs_core:mbs-mc-71802f518
REGISTRY=phinetech/
TAG=mbs-b4ff5c0799
EOF
```

`docker compose config --images` shows which images it will start.

## Write the sender and the receiver

Both are short Python scripts that need nothing but the standard library.
Write them to `/tmp` of the host:

```bash
cat > /tmp/mbs-movie-sender.py <<'EOF'
# nc towel.blinkenlights.nl 23 | python3 mbs-movie-sender.py
# Each picture of the telnet stream starts with ESC [H and is complete: one picture, one datagram.
import select, socket, sys, time

GROUP, PORT, SOURCE = "239.0.0.25", 5000, "192.168.77.20"   # the session's group and source (mbs-as)
HOME = b"\x1b[H"

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(SOURCE))
sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 4)

stdin = sys.stdin.buffer
buf, picture, sent_picture, last_sent, sent = b"", None, None, 0.0, 0
while True:
    if select.select([stdin], [], [], 1.0)[0]:
        data = stdin.read1(4096)
        if not data:
            break                                    # the movie is over
        buf += data
        *complete, buf = buf.split(HOME)             # everything before the last ESC [H is a whole picture
        pictures = [p for p in complete if p.strip(b"\r\n\x1b[J ")]
        if pictures:
            picture = HOME + pictures[-1]
    # a new picture, or the current one again after a second, for a UE that starts receiving late
    if picture is not None and (picture != sent_picture or time.monotonic() - last_sent >= 1.0):
        sock.sendto(picture, (GROUP, PORT))
        sent_picture, last_sent, sent = picture, time.monotonic(), sent + 1
        print(f"\r{sent} pictures sent", end="", file=sys.stderr)
EOF

cat > /tmp/mbs-movie-receiver.py <<'EOF'
# Receives the movie on the UE's broadcast interface and prints it.
import socket, struct, sys, time

GROUP, PORT = "239.0.0.25", 5000
IFACE_ADDR = "169.254.0.1"         # the UE's broadcast interface oaimbs_ue1

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
sock.bind(("", PORT))

print("waiting for the broadcast ...")
while True:  # oaimbs_ue1 only exists once the UE has found a broadcast session in the MCCH
    try:
        mreq = struct.pack("4s4s", socket.inet_aton(GROUP), socket.inet_aton(IFACE_ADDR))
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
        break
    except OSError:
        time.sleep(1)

try:
    sys.stdout.write("\x1b[2J\x1b[?25l")   # clear the screen and hide the cursor
    while True:
        sys.stdout.buffer.write(sock.recv(2048))
        sys.stdout.flush()
except KeyboardInterrupt:
    sys.stdout.write("\x1b[?25h\x1b[0m\n")   # give the cursor back
EOF
```

The sender splits the telnet stream at `ESC [H`, which starts every new
picture, sends each complete picture as one datagram, and repeats the current
one every second. The receiver joins the group on `oaimbs_ue1` and writes each
datagram to the terminal unchanged; the escape codes in it redraw the picture.

A few values have to match:

- `GROUP` and `SOURCE` in the sender are the `destIpAddr` and `sourceIpAddr`
  of the session created below. The core forwards only what the session
  names; to use another group, change it in the session and in both scripts.
- The port, `5000`, is free to choose, but the same in both scripts.
- `IFACE_ADDR` is the fixed address of the UE's broadcast interface
  `oaimbs_ue1`. The receiver has to join the group there, not on `oaitun_ue1`,
  which is the UE's unicast PDU session.

## Start the testbed with two UEs

Start everything except `mbs-ue3`:

```bash
docker compose up -d mbs-mongo mbs-cn mbs-as mbs-gnb mbs-ue1 mbs-ue2
```

Wait until both UEs have an address (about a minute):

```bash
for n in 1 2; do docker exec mbs-ue$n ip -4 addr show oaitun_ue1 | grep inet; done
```

## Start the receivers on the first two UEs

In one terminal each:

```bash
docker cp /tmp/mbs-movie-receiver.py mbs-ue1:/tmp/receiver.py
docker exec -it mbs-ue1 python3 /tmp/receiver.py
```

```bash
docker cp /tmp/mbs-movie-receiver.py mbs-ue2:/tmp/receiver.py
docker exec -it mbs-ue2 python3 /tmp/receiver.py
```

Both show `waiting for the broadcast ...`: there is no session yet, so the UEs
have no broadcast interface yet.

## Create the broadcast session

In another terminal, as in the [MBS tutorial](MBS_Tutorial.md#create-the-broadcast-session):

```bash
docker exec mbs-cn curl -s --http2-prior-knowledge -X POST \
  -H 'Content-Type: application/json' \
  -d '{"mbsSession":{"ssm":{"sourceIpAddr":{"ipv4Addr":"192.168.77.20"},
       "destIpAddr":{"ipv4Addr":"239.0.0.25"}},"tmgiAllocReq":true,
       "serviceType":"BROADCAST","snssai":{"sst":1},
       "mbsServiceArea":{"tais":[{"plmnId":{"mcc":"999","mnc":"70"},"tac":"000001"}]}}}' \
  127.0.0.4:7777/nmbsmf-mbssession/v1/mbs-sessions
```

Between the core and the gNB, the session travels in a tunnel to a group of
the core's own (`232.0.0.x` in the gNB log). The packets inside keep their
group `239.0.0.25`, and the UE hands them to `oaimbs_ue1` as they are: the UE
itself does not use the address, only the receiver does.

Wait until both UEs have found it in the MCCH:

```bash
for n in 1 2; do docker logs mbs-ue$n 2>&1 | grep "broadcast session with service ID"; done
```

## Start the movie

In another terminal:

```bash
docker run --rm -it --network container:mbs-as -v /tmp/mbs-movie-sender.py:/sender.py:ro \
  python:3.12-alpine sh -c "nc towel.blinkenlights.nl 23 | python3 /sender.py"
```

The sender runs in a small Python container that shares the network of
`mbs-as`, so its datagrams come from the session's source address
`192.168.77.20`. The movie now plays in both receiver terminals at the same
time.

## Switch on the third UE

While the movie plays, start `mbs-ue3`:

```bash
docker compose up -d mbs-ue3
```

It registers and gets its PDU session like the other two:

```bash
docker exec mbs-ue3 ip -4 addr show oaitun_ue1 | grep inet
```

Nobody tells it about the movie. It reads SIB20 and the MCCH of the cell and
finds the running broadcast session by itself:

```bash
docker logs mbs-ue3 2>&1 | grep "MBS:"
```

```
[NR_RRC] MBS: MCCH acquired
[NR_RRC] MBS: broadcast sessions are delivered on oaimbs_ue1 (169.254.0.1)
[NR_RRC] MBS: broadcast session with service ID ... announced on G-RNTI ..., MTCH on LCID 32
```

Start its receiver in the last terminal:

```bash
docker cp /tmp/mbs-movie-receiver.py mbs-ue3:/tmp/receiver.py
docker exec -it mbs-ue3 python3 /tmp/receiver.py
```

It shows the movie at the same picture as the other two within a second:
every datagram is a whole picture, and the sender repeats the current one
every second. For the same reason a lost datagram is repaired by the next
picture.

A broadcast session does not need a PDU session at all; see
[Receive-only UE](MBS_Tutorial.md#receive-only-ue) for a UE that receives
it without registering.

## One transmission for all UEs

While the movie plays:

```bash
docker logs mbs-gnb 2>&1 | grep "MBS broadcast session G-RNTI" | tail -1
```

The gNB counts the transmissions on the session's group address: one per
picture, the same with two UEs and with three. Unicast would need one
transmission per UE.

## Stop

Stop the movie and the receivers with `Ctrl+C`, then release the session and
stop the testbed. The `1` is the session ID, the end of the `Location`
header of the answer to the create request (`curl -i` shows it); the first
session gets `1`, so if you created sessions before, use yours:

```bash
docker exec mbs-cn curl -s --http2-prior-knowledge -X DELETE 127.0.0.4:7777/nmbsmf-mbssession/v1/mbs-sessions/1
docker compose down -v
rm /tmp/mbs-movie-sender.py /tmp/mbs-movie-receiver.py
```
