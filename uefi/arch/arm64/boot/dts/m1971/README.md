# Meizu 16s (`m1971`)

This is the UEFI 0.8.1 loader package for the Meizu 16s (M1971, SM8150).

The loader recognizes the phone by its framebuffer address `0x9c000000` and
passes `/chosen/darwin-board = "m1971"` to the kernel. The same package is
used to generate `loader.*` board data when a payload carries a board entry.

The full hardware driver package (GT9886 touch, OSM, buttons, RPMh, SPMI,
storage policy and boot arguments) lives in the matching
`hackios-xnu-kernel` checkout. Firmware binaries are read from the phone's
partitions by the loader at each start and are not stored in this package.

Verified on the phone:

- 1080 x 2232 display at `0x9c000000`
- SM8150 / 8 cores, GICv3, UFS at `0x1d84000`
- PMIC PON at `0x408`, volume-up GPIO peripheral `0x0c5`
- UEFI ADB over the DWC3 controller at `0xa600000`
