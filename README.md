# Add RTSP to a ZOSI DVR and record it in Frigate

**RTSP streaming for a ZOSI DVR that has none, plus everything needed to record it in Frigate and keep it off the internet.**

![SoC](https://img.shields.io/badge/SoC-HiSilicon%20Hi3520D-blue)
![Codec](https://img.shields.io/badge/video-H.265-green)
![NVR](https://img.shields.io/badge/NVR-Frigate-orange)

The stock firmware offers no RTSP, ONVIF or web interface: video is only reachable through
the vendor's app and cloud. This project adds a small RTSP server to the recorder itself.
No new hardware, no capture card, and no re-encoding.

**Tested on one unit so far** (HiSilicon Hi3520D, firmware V1.6.2). If you try it on another,
[post a compatibility report](https://github.com/flikzzio/zosi-dvr-rtsp/issues/new?template=compatibility-report.yml),
whether it works or not.

```mermaid
flowchart LR
    C[Analog cameras] --> D[DVR recorder]
    D --> T[vtap.so<br/>copies encoded frames]
    T --> R[(ring buffer in RAM)]
    R --> S[dvrtsp<br/>RTSP on port 554]
    S --> F[Frigate]
```

> [!WARNING]
> This changes the boot script on your DVR. It worked on one unit (firmware V1.6.2) and may
> not work on yours. You can brick the device. Use it only on hardware you own, at your own risk.

## Contents

- [Features](#features)
- [Requirements](#requirements)
- [Will it work on my DVR?](#will-it-work-on-my-dvr)
- [Install](#install)
- [Streams](#streams)
- [Frigate](#frigate)
- [Keep the DVR off the internet](#keep-the-dvr-off-the-internet)
- [Keep the clock right](#keep-the-clock-right)
- [How it works](#how-it-works)
- [Uninstall](#uninstall)

## Features

- Main and sub streams for up to 8 channels
- Uses the frames the DVR already encodes, so picture quality is untouched
- Fixes the aspect ratio, so 960x1080 pictures display as 16:9
- Frames stay in RAM, with no writes to flash while streaming
- Falls back to the stock setup after three failed starts

## Requirements

| Item | Details |
|---|---|
| DVR | ZOSI with HiSilicon Hi3520D (ARMv7, Linux 3.18, uClibc 0.9.33) |
| Access | Telnet as `root`. The tested unit had a blank password |
| Computer | Python 3 |
| Compiler | Only to build from source: [Zig](https://ziglang.org), or `pip install ziglang` |

## Will it work on my DVR?

This check only reads from the recorder. Set `DVR_IP` as in step 2 below, then run:

```sh
python dvr_shell.py "uname -a" "ls -l /mnt/mtd/modules/td3515 /mnt/mtd/libhi3515.so" "grep -c 'td3515 &' /mnt/mtd/boot.sh"
```

A close match to the tested unit shows an ARMv7 Linux 3.18 kernel, both files present and a
count of `2`. Anything else means do not install. A match is a good sign, not a guarantee.

## Install

**1. Get the programs.** Download `vtap.so` and `dvrtsp` from the
[latest release](https://github.com/flikzzio/zosi-dvr-rtsp/releases/latest) into a folder
named `out` inside your copy of this repository.

Or build them yourself (in a POSIX shell such as Git Bash):

```sh
ZIG="python -m ziglang" sh build.sh
```

**2. Point the installer at your DVR:**

```sh
export DVR_IP=192.168.1.100
```

PowerShell: `$env:DVR_IP = "192.168.1.100"`

**3. Install, then reboot the DVR:**

```sh
python install.py
```

The installer keeps a copy of the original boot script at `/mnt/mtd/boot.sh.orig`.

## Streams

| Stream | Address |
|---|---|
| Main, channels 1-8 | `rtsp://<dvr>:554/ch1` to `/ch8` |
| Sub, channels 1-8 | `rtsp://<dvr>:554/ch1_sub` to `/ch8_sub` |

RTSP over TCP only. There is no audio and **no login**, so never forward this port to the internet.

Measured on the tested unit: H.265, about 15 fps and 0.8 Mbit/s per main stream.

## Frigate

| File | Purpose |
|---|---|
| [`frigate/config.yml`](frigate/config.yml) | Four cameras, OpenVINO detection and VAAPI decoding on an Intel GPU |
| [`frigate/unraid-template.xml`](frigate/unraid-template.xml) | Unraid Docker template |

Change the two example addresses in the config: `192.168.1.100` (DVR) and `192.168.1.10` (Frigate host).

Recording four cameras continuously takes roughly 35 GB per day.

## Keep the DVR off the internet

The stock software keeps calling vendor servers, falls back to a hardcoded public DNS server
and also connects to fixed IP addresses. DNS blocking alone is therefore not enough. Use both:

**1. DNS blocking (AdGuard Home).** Add the rule from
[`network/adguard-rules.txt`](network/adguard-rules.txt) under *Filters, Custom filtering rules*.
Check *Query log*, filtered by the DVR's address, to see what it tries to reach.

**2. Router block.** Deny the DVR internet access by its MAC address. On a TP-Link router:
*Advanced, Security, Access Control*, turn it on, choose **Deny List** and add the DVR.

Telnet on the tested unit accepts `root` with a blank password, so anyone on your LAN can log in.
Keep the recorder on a network you trust, or on its own VLAN.

Check afterwards that the streams still play on your LAN and that the DVR cannot reach the internet.
Router behavior differs between models.

## Keep the clock right

With internet access blocked, the DVR cannot correct its own clock. `timesync.py` sets it over telnet from a computer on your LAN, such as the Frigate host.

The recorder may add its own offset to the system clock before showing it. Find it by subtracting what `date` prints on the DVR from the time shown on the video, and rounding to the hour. On the tested unit it was `5`. This offset may differ on yours.

To run it inside an existing Frigate container, copy both scripts to its `/config` folder, from the Frigate host:

```sh
docker cp timesync.py frigate:/config/
docker cp dvr_shell.py frigate:/config/
```

Then schedule this hourly on the host (cron, or your NAS scheduler), with your own values:

```sh
docker exec -e DVR_IP=192.168.1.100 -e TZ=Europe/London -e OSD_OFFSET_HOURS=5 frigate python3 /config/timesync.py
```

The host's clock must be right. Only the DVR's system clock is set, so after a reboot it may be wrong until the next run. Check the on-screen time after a daylight saving change.

## How it works

The DVR's C library ignores `LD_PRELOAD`, so `vtap.so` takes the place of the vendor's
`libhi3515.so` through `LD_LIBRARY_PATH`. It passes every call on to the real library and
copies each encoded frame into a ring buffer in `/dev`, which is held in RAM. A separate
server reads the buffer and speaks RTSP.

| File | What it does |
|---|---|
| `vtap.c` | Stand-in library that taps the encoder output |
| `ring.h` | Shared memory layout |
| `dvrtsp.c` | RTSP server |
| `start.sh` | Starts the recorder and server at boot |
| `build.sh` | Cross-compiles both programs |
| `install.py` | Installs or removes the add-on |
| `dvr_shell.py` | Runs commands and copies small files over telnet |
| `timesync.py` | Sets the DVR clock from a computer on your LAN |

No vendor code or firmware is included.

## Uninstall

```sh
python install.py uninstall
```

Then reboot the DVR.

## License

[MIT](LICENSE)

---

*Not affiliated with ZOSI, HiSilicon or Frigate.*
