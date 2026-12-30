# Meizu 16s M1971

Device package for the Meizu 16s, Qualcomm SM8150. This package is imported
into the sibling kernel source with HackiOS's official tools/device.py.

Hardware-backed board data covers SM8150 OSM CPU frequency, PM8150 PON
buttons, Goodix GT9886 GENI I2C touch, the M1971 AMOLED panel, Adreno 640,
PM8150B power and battery blocks, WCN3990 SNOC Wi-Fi, WCN3990 UART
Bluetooth, CS35L41 speaker amplifiers, and the CS48L32 audio codec.

The UEFI assembles FirmwarePack from the phone's own partitions. Vendor
firmware binaries and Android device-tree dumps do not belong in this
package.

See ../../docs/PORTING.md for hardware evidence and remaining work.
