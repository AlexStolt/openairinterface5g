# MBS video demo

## Setup

```bash
docker pull phinetech/open5gs_core:mbs-mc
docker tag phinetech/open5gs_core:mbs-mc open5gs_core:mbs-mc
docker pull python:3.13-alpine
cd ~/openairinterface5g
docker build . -f docker/Dockerfile.base.ubuntu  --tag ran-base:latest
docker build . -f docker/Dockerfile.build.ubuntu --tag ran-build:latest
docker build . -f docker/Dockerfile.gNB.ubuntu   --tag oai-gnb:mbs
docker build . -f docker/Dockerfile.nrUE.ubuntu  --tag oai-nr-ue:mbs
cd ci-scripts/yaml_files/5g_rfsimulator_mbs_broadcast/demo
```

## Broadcast

```bash
./mbs-demo.sh up broadcast
./mbs-demo.sh ue 1
./mbs-demo.sh watch 1          # new terminal
./mbs-demo.sh ue 2
./mbs-demo.sh watch 2          # new terminal
./mbs-demo.sh ue 3
./mbs-demo.sh watch 3          # new terminal
./mbs-demo.sh impair 3 19      # ue3 stutters
./mbs-demo.sh impair 3 0
./mbs-demo.sh down
```

## Multicast without HARQ

```bash
./mbs-demo.sh up multicast-noharq
./mbs-demo.sh ue 1
./mbs-demo.sh watch 1          # new terminal
./mbs-demo.sh ue 2
./mbs-demo.sh watch 2          # new terminal
./mbs-demo.sh ue 3
./mbs-demo.sh watch 3          # new terminal
./mbs-demo.sh impair 3 19      # ue3 stutters
./mbs-demo.sh impair 3 0
./mbs-demo.sh down
```

## Multicast with HARQ

```bash
./mbs-demo.sh up multicast
./mbs-demo.sh ue 1
./mbs-demo.sh watch 1          # new terminal
./mbs-demo.sh ue 2
./mbs-demo.sh watch 2          # new terminal
./mbs-demo.sh ue 3
./mbs-demo.sh watch 3          # new terminal
./mbs-demo.sh impair 3 19      # ue3 keeps playing
./mbs-demo.sh impair 3 0
./mbs-demo.sh down
```
