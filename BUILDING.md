# Building the Meizu 16s HackiOS port

This single repository follows the HackiOS porting order while keeping the
M1971 board package at device/m1971, the kernel at kernel, and UEFI at uefi.

## Validate the board package

From the repository root, or run the equivalent commands in CI:

    cd kernel
    tools/device.py add --from ../device/m1971
    tools/boards.py check
    tools/boards.py status m1971

The package imported into kernel/arch/arm64/boot/dts/m1971 is generated and
ignored there. Edit board data in device/m1971 and import it again.

## Build the paired kernel

Use the official HackiOS build guide in kernel/Documentation/building.md.
The tested kernel source starts from official commit
4c336d7265cf0d313dd166bf919f06334a38f964 and pins Apple XNU
xnu-12377.121.6 at ac9718fb1af618d5ce8678d0dc6e8a58f252216f.

The build host needs Ubuntu/WSL, the packages in the upstream guide, the
iPhoneOS 16.5 SDK, Theos cctools/ld64, and the assembled Apple XNU tree.
Those SDKs and Apple's source trees are intentionally outside this Git repo.

## Build the paired UEFI

The tested UEFI starts from the official xnu-uefi v0.8.1 source in uefi/.
Follow uefi/boot/opencore/Docs/TWRP.md and use the M1971 board files in
uefi/arch/arm64/boot/dts/m1971.

Prefer a RAM-only fastboot boot test for a newly built image. The historical
port used a darwin partition, but the phone currently has its original GPT
and full-size USERDATA restored. Reinstalling HackiOS requires a fresh device
backup and a separately reviewed partition plan.

## Validation and images

The GitHub Actions workflow imports device/m1971 with the official
tools/device.py and runs boards.py check and status. A complete kernel make
check currently reports the same documentation and missing Metal-subtree
reference failures on the untouched 4c336d72 upstream base archive. The
device-package checks and both upstream check-publishable scripts pass.

No images are published in this repository. Do not add an IPSW, Apple
identity, vendor firmware dump, device-tree dump, or a generated payload.
