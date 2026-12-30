# HackiOS Meizu 16s M1971 port

This single public monorepo keeps the Meizu 16s device package, the paired
HackiOS kernel source, the paired UEFI source, and the porting record
together. CI validates the board package with HackiOS's official device
tools.

The phone was restored to LineageOS 17.1 on 2026-12-30. The original GPT,
Boot, and Recovery are restored, and USERDATA has a fresh full-size ext4
filesystem. HackiOS is not currently installed on the phone.

## Repository layout

| Path | Contents |
| --- | --- |
| device/m1971 | Official-style M1971 board package with board.dts, soc.dtsi, and hardware README |
| kernel | HackiOS kernel source based on official commit 4c336d7265cf0d313dd166bf919f06334a38f964, with locally verified M1971 changes |
| uefi | HackiOS UEFI source based on official xnu-uefi v0.8.1, with M1971 board support and firmware-read fixes |
| docs/PORTING.md | Full staged hardware bring-up history, logs, and asset hashes |
| docs/ROLLBACK.md | GPT, Boot, Recovery, and USERDATA recovery record |
| docs/partition-restore | Original GPT backup verification record |

The board package stays in device/m1971. From the kernel directory, the
official tool imports it with tools/device.py add --from ../device/m1971.
The root GitHub Actions workflow runs that command and then runs
tools/boards.py check and tools/boards.py status m1971.

## Verified hardware status

| Area | Status on the Meizu 16s |
| --- | --- |
| UEFI and firmware discovery | UEFI identified the 1080 x 2232 display and read firmware directly from Android partitions into FirmwarePack. iOS 27.2 reached the lock screen and SpringBoard in earlier tests. |
| SM8150, CPU frequency, thermal | SM8150 detected. Three OSM frequency groups read correctly. TSENS thermal limiting and frequency restoration passed. |
| Power and volume buttons | PM8150 PON mapping corrected to peripheral 0x008. Power, volume-up, and volume-down press and release events passed in diagnostic and production payloads. |
| Touch | GT9886 GENI I2C path produced 1,460 valid reports and reached touch ready. |
| UFS | Six UFS logical units and 98 GPT partitions passed read-only comparison across 346 spans and 317,772,174 bytes with zero differences. UFS writes were disabled. |
| Adreno 640 | Steps 1-18, five frequency points, SQE microcode 10/10 rounds, CP, and a 1080 x 2232 test frame passed. Integrated SpringBoard rendering still has black and transparent-layer artifacts. |
| ADSP and DDR | ADSP steps 1-11, persistent operation, GLINK/QRTR/APR, and DDR RPMh vote and restore passed. |
| Battery and charging | PM8150B fuel-gauge telemetry and USB/SMB5 states passed. Fast-charge behavior remains incomplete. |
| Speaker and audio out | CS35L41 identification and audible playback passed. CSPL protection-microcode playback passed with zero underflow. |
| Microphone | CS48L32 DSP1 loaded and ran. An 11.915 s, 48 kHz, 16-bit stereo capture and /dev/darwin-mic lifecycle passed. Application-level recording still needs the full media service and entitlement environment. |
| Wi-Fi | 2.4 GHz and 5 GHz scan, WPA2 association, and IPv4/IPv6 traffic passed on tested builds. |
| Bluetooth | Firmware download, BlueTool/H4BC hand-off, LE/classic discovery, SSP pairing, encryption, and in-session reconnect passed. Full discovery coverage and pairing persistence across cold boots remain open. |
| NAS and cellular | MPSS and DMS reached online. UIM reported no applications, NAS registration returned error 37, and cellular service stayed unavailable. |
| Haptics | Not implemented. Live FDT locates an LRA haptics block under PM8150B. |
| Camera and torch | Not implemented or hardware-verified. |

The complete evidence and remaining work are in docs/PORTING.md.

## Build and validate

Read BUILDING.md for paired-source build notes and required external
SDK/toolchain. The package validation commands are:

    cd kernel
    tools/device.py add --from ../device/m1971
    tools/boards.py check
    tools/boards.py status m1971

Do not publish iOS images, Apple identities, device firmware dumps, or
generated boot payloads. Future redistributable payloads should be made with
the upstream image publishing tools after a clean build and review.

## First upload

This monorepo is intended to be one public repository named hackios-m1971
under QTTQQQ. See UPLOAD.md for the single-repository push command and
GitHub CLI authorization steps.
