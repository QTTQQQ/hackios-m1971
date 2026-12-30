# Meizu 16s M1971 分区表恢复记录

## 结论

2026-12-30 已把 LUN 0（`/dev/block/sda`）的 GPT 恢复为修改前的原始表。恢复后主 GPT、备份 GPT、`userdata` 第 24 项与原设备捕获逐字节一致；`darwin` 第 25 项已从分区表移除。真机 Recovery 重读分区表返回成功，`/dev/block/sda25` 消失，`/dev/block/sda24` 恢复为原始的 117,780,983,808 字节，`/dev/block/by-name/userdata` 指向 `/dev/block/sda24`。

## 修改证据

2026-12-13 使用了 `D:\codex\hakios-m1971-port\tools\m1971_gpt.py`。该脚本缩短原有 `userdata` GPT 条目，再从原 `userdata` 尾部建立 80 GiB 的 `darwin`：

| 项目 | 原始 GPT | 修改后 GPT |
|---|---|---|
| GPT 分区数 | 24 | 25 |
| `userdata` 第 24 项 | LBA 1,899,336–30,654,458，28,755,123 个 4 KiB 块，117,780,983,808 字节 | LBA 1,899,336–9,682,943，7,783,608 块，31,881,658,368 字节 |
| `darwin` 第 25 项 | 不存在 | LBA 9,682,944–30,654,458，20,971,515 块，85,899,325,440 字节 |
| 分区项 CRC32 | `e1071fc7` | `bd3d04d0` |
| 磁盘 GUID | `206d8e67-5e91-f38a-b58f-208dfd3d364d` | 相同 |

恢复前从手机只读导出的主 GPT 头和表，以及备份 GPT 头和表，与 `gpt-plan` 中当时的修改产物逐字节一致，确认这次修改确实写入了手机。原备份中的主备 GPT 也可互相校验：

- 主 GPT 头位于 LBA 1，当前 LBA 为 1，备用头位于 LBA 30,654,463，头 CRC 为 `23ea1ec8`。
- 主 GPT 分区项位于 LBA 2，共 32 个 128 字节槽位，LBA 2 的一整块为 4,096 字节，分区项 CRC 为 `e1071fc7`。
- 备份分区项位于 LBA 30,654,459，备份头位于 LBA 30,654,463，头 CRC 为 `277c49f6`，分区项 CRC 与主表相同。
- `darwin` 的唯一 GUID 为 `0bf0980b-f008-456f-871d-b3f7241eef43`，与 `phone-dump/partitions.json` 中 `/dev/block/sda25` 的大小一致。

## 恢复操作

手机处于 Recovery，ADB 为 root。恢复前卸载了 `/sdcard`、`/data` 和 `/cache`，并保存了当时的 GPT 快照到本目录。

仅写入 GPT 元数据的四个 4 KiB 块，没有擦除其他分区数据：

| 顺序 | 恢复文件 | LBA | 回读 SHA-256 |
|---:|---|---:|---|
| 1 | `restore-backup-table-lba30654459.bin` | 30,654,459 | `e046a98781605fd05ef1dceb7b815a54f2d9a5f93b2b57b32ad472de502a34d1` |
| 2 | `restore-backup-header-lba30654463.bin` | 30,654,463 | `2f7296c50d29974907eddd84794a4dfc9ef450d03c531b424d6028b6976dd10d` |
| 3 | `restore-primary-table-lba2.bin` | 2 | `e046a98781605fd05ef1dceb7b815a54f2d9a5f93b2b57b32ad472de502a34d1` |
| 4 | `restore-primary-header-lba1.bin` | 1 | `6a6da88e58e20058d092920a9042710c64d90084cc4d6b5e9170b0cf5707fcdf` |

Recovery 自带的 toybox `dd` 禁用了 `conv` 选项。第一次带 `conv=notrunc,fsync` 的写入返回 1，实际没有写入任何字节；随后使用普通块设备 `dd`（块设备不会像普通文件一样截断）完成写入，并逐块从 `/dev/block/sda` 回读校验。

## 恢复后校验

- 主 GPT 头、主分区项、备份分区项、备份头均与修改前捕获逐字节一致。
- 恢复后主 GPT 完整 34 块快照 SHA-256 为 `59ab059a0c7bca80fce93d9ac22e26d9248a663696b66242e585d8a4b8c01104`；其与原始捕获的差异只来自 LBA 8 以后被系统后来写入的普通分区数据，GPT 元数据四个块完全一致。
- 恢复后备份 GPT 5 块快照 SHA-256 为 `86f6ae91718876fa0387221d8ddeaf4ccf1655aa5b58b268e99e7d8164e45312`，与原备份完全相同。
- `blockdev --rereadpt /dev/block/sda` 返回 0；`/proc/partitions` 中 `sda24` 为 115,020,492 个 1 KiB 块，对应 117,780,983,808 字节。
- `/dev/block/sda25` 与 `/dev/block/by-name/darwin` 均不存在。
- `blkid` 与 `tune2fs -l` 可识别 `/dev/block/sda24` 为干净的 ext4，UUID 为 `9a83d38f-edf2-4a90-aba2-11f7b4aa66c6`。

## 仍需单独处理的文件系统容量

本次只恢复了用户要求的分区表。`userdata` 的 ext4 文件系统此前也被缩为 7,783,608 个 4 KiB 块（31,881,658,368 字节）；恢复 GPT 后，分区已经回到 117,780,983,808 字节，但 ext4 超级块仍保留缩小后的块数。

要恢复 Android 用户数据的完整空间，需要在离线状态先检查 ext4，再用 `resize2fs` 扩到新分区末尾。该操作会使用并覆盖恢复出来的尾部 85,899,325,440 字节，也就是原 `darwin` 区域；本次没有执行这一步，也没有擦除原 `darwin` 区域的数据。恢复后的 GPT 已不再引用该区域。

## 资产

| 文件 | 字节 | SHA-256 |
|---|---:|---|
| `original-primary-34blocks.bin` | 139,264 | `84c96fd1a06a54b9d0b456b63b54c6d8940de505561ca6e32b08bb5dd5498341` |
| `original-backup-5blocks.bin` | 20,480 | `86f6ae91718876fa0387221d8ddeaf4ccf1655aa5b58b268e99e7d8164e45312` |
| `current-primary-34blocks.bin` | 139,264 | `f3872650e71db09f585bc8c7df1f093c8be99c4f3c558eea2c0d2c8f4b37a006` |
| `current-backup-5blocks.bin` | 20,480 | `3997ef9650ee30ec9a393428ecdb0e7207e8049be4061037447ec70252933fa7` |
| `restored-primary-34blocks.bin` | 139,264 | `59ab059a0c7bca80fce93d9ac22e26d9248a663696b66242e585d8a4b8c01104` |
| `restored-backup-5blocks.bin` | 20,480 | `86f6ae91718876fa0387221d8ddeaf4ccf1655aa5b58b268e99e7d8164e45312` |
| `restore-plan.json` | 1,341 | `585f33dd29797b7c2c22ff28b6fb4f233bb49904f5bc5ca46eaccbec92e542a8` |
| `restore-verification.json` | 8,265 | `315df8f91b155d4fe72a0e2ab765f448b927cad1ce69700dc120391e709fe3e4` |
