# Meizu 16s M1971 回退记录

## 当前结果

2026-12-30 已把设备从 HAKIOS 状态回退到原机 Boot、Recovery、GPT 和完整容量的 `userdata`：

| 对象 | 设备节点 | 当前结果 | 回读 SHA-256 |
|---|---|---|---|
| Boot | `/dev/block/sde11` | 2026-11-21 原机备份，100,663,296 字节 | `8e56ed0a98afc83c72023c386f129167c156eec8f5478f581424210601c04fd6` |
| Recovery | `/dev/block/sda13` | 2026-11-21 原机备份，67,108,864 字节 | `64fc5a6b65881933f1545fd6f04789abc318762e35011c4f3cda65ccea6579ca` |
| `userdata` | `/dev/block/sda24` | 完整 ext4，117,780,983,808 字节 | UUID `c8b1cbb4-4e2b-443e-8b74-4b33b75f98a1` |

`userdata` 的 ext4 参数：

- 块大小：4096 字节
- 块数：28,755,123
- 卷标：`data`
- 状态：clean
- `e2fsck -fn`：0 个错误

## GPT

LUN 0 GPT 已恢复到 2026-12-13 修改前的备份：

- 主 GPT 头 CRC：`0x23ea1ec8`
- 备份 GPT 头 CRC：`0x277c49f6`
- 分区项 CRC：`0xe1071fc7`
- 24 个分区，第 24 项 `userdata` 为 LBA `1,899,336..30,654,458`
- `darwin` 与 `/dev/block/sda25` 已不存在

完整细节见 `docs/partition-restore/PARTITION-RESTORE.md`。

## 回滚前快照

写回原始 Boot/Recovery 前已另存 HAKIOS 状态，便于必要时反向恢复：

| 文件 | 内容 | SHA-256 |
|---|---|---|
| `local rollback archive/boot-uefi-before-restore.img` | 回滚前的 UEFI Boot，100,663,296 字节 | `dce5f447667e083d8fe0e5e4544691603f3bcc060f683b013b2703d3292e2747` |
| `local rollback archive/recovery-live.img` | 回滚前正在运行的 TWRP Recovery，67,108,864 字节 | `65df01c45445620e00d9f426ef27be07cda72df52014958e972b0d5c6c40f419` |
| `local rollback archive/lineage-boot.img` | 从 Lineage 17.1 ZIP 中提取的 `boot.img`，100,663,296 字节 | `e33b7e5e192ecf1c5c429f86923851fb4ff35828b560560c360c662b53dd6f6f` |

## 执行过程

1. 在 Recovery 中确认 `/dev/block/by-name/boot` 指向 `/dev/block/sde11`，`recovery` 指向 `/dev/block/sda13`。
2. 校验备份文件 SHA-256 与 2026-11-21 的 `backup-manifest.json` 一致。
3. 将原始 `boot.img` 与 `recovery.img` 写入对应块设备，`sync` 后从块设备完整回读 SHA-256，两个分区均与原始备份逐字节一致。
4. 因为 `userdata` 的 GPT 已恢复为完整容量，但旧 ext4 仍只有 7,783,608 个 4 KiB 块，先执行 TWRP 的 `format data`；发现该版本只删除文件，没有重建文件系统。
5. 卸载 `/data`、`/sdcard`，使用 `mke2fs -t ext4 -F -b 4096 -L data -m 0 /dev/block/sda24` 重建完整文件系统，随后执行 `sync`、`tune2fs` 参数核对和只读 `e2fsck -fn`。

## 尚未执行

- 没有重新刷入 RADIO 或 Lineage 17.1 ZIP。
- 没有修改 `bootbak`、`dtbo`、`dtbobak`、`vbmeta`、`vbmetabak`、modem、persist、fsg 等其他分区。
- 格式化 `userdata` 后，Android/Lineage 首次启动会重新初始化用户数据与加密状态。
