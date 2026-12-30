# Meizu 16s M1971 HAKIOS 移植记录

本目录对应 Meizu 16s（M1971，SM8150）的 HAKIOS 0.8.1 运行载荷历史。此前载荷从 boot 分区启动 UEFI，系统和 flashboot.apfs 来自本机已有的 iOS 27 资产。后续分阶段运行测试没有写入 recovery；此前 2026-12-13 的安装准备确实改过 LUN 0 GPT，并建立 `darwin`。2026-12-30 已按用户要求完成分区表、原 Boot、原 Recovery 和 `userdata` 的回退，相关备份与校验证据见下。

> 2026-12-30 回退结果：已恢复 2026-12-13 改动前的 LUN 0 GPT。`darwin`（第 25 项）已移除，`userdata`（第 24 项）恢复为原始的 28,755,123 个 4 KiB 块（117,780,983,808 字节）。随后已将 2026-11-21 的原机备份写回 `/dev/block/sde11`（boot）与 `/dev/block/sda13`（recovery），真机回读 SHA-256 分别为 `8e56ed0a98afc83c72023c386f129167c156eec8f5478f581424210601c04fd6` 与 `64fc5a6b65881933f1545fd6f04789abc318762e35011c4f3cda65ccea6579ca`。`userdata` 已重新格式化为完整 117,780,983,808 字节 ext4，UUID `c8b1cbb4-4e2b-443e-8b74-4b33b75f98a1`，`e2fsck -fn` 通过。GPT 与 Boot/Recovery 原始备份的恢复记录见本仓库 docs/partition-restore/PARTITION-RESTORE.md 和 docs/ROLLBACK.md。当前 boot 已不再是 UEFI，`darwin` 也不存在；继续启动 HAKIOS 前需要重新建立完整 HAKIOS 安装。

## 当前已有资产和环境

以下清单记录当前工作区和 WSL 中已经存在、可以直接接手使用的资源。

### 源码、SDK 和构建环境

| 资产 | 位置 | 当前内容 |
|---|---|---|
| HAKIOS 内核源码 | `work/hackios-kernel` | 由官方发布包 `hackios-xnu-kernel-4c336d72.tar.gz` 解包，SHA-256 为 `0490252a28b1bfd913739c0b330479fad65256c370c23ca256da075e7d417a54`。发布包没有 `.git`。`kernel/UPSTREAM` 固定 `xnu-12377.121.6`，提交为 `ac9718fb1af618d5ce8678d0dc6e8a58f252216f`。M1971 的 `board.dts` 已包含 PON 0x008 修正、默认 `ufs_native=1` 和 `gpu-a640` 特性。`drivers/board/ufshc.c` 已修复 UEFI UCD 与 UTRL 不在同一页时的映射，`drivers/board/adreno.c` 已加入 A640 GMU/HFI、GX、TrustZone/zap、核心 SMMU、SQE/CP 和 2D 首帧的 `a640_step=1..18` 隔离诊断路径，并加入 `a640_sqe_cycles`、`a640_sqe_hold_ms` 和 `a640_sqe_gap_ms` 的 SQE 微码重复稳定性测试。M1971 的 `board.dts`/`soc.dtsi` 已补齐 ADSP 的 SMEM、APCS shared mailbox、RPMh 与固件内存范围配置；`drivers/board/adsp.c` 已加入 APCS 位门铃、非 8 字节对齐固件分段写入和 GLINK 本端队列分配，ADSP step 1–11 全链路已在真机通过。 |
| iOS 27 运行时资产 | WSL `<WSL-root>/ref/ios27` | 已保存 `rootfs`、`dyld-strip`、`flashboot-tree`、`cryptex` 和部分构建对象，用于生成 iOS 27 的 ramdisk、resident 和运行时数据。 |
| iPhoneOS 编译 SDK | WSL `/opt/hackios-build/theos/sdks-git/iPhoneOS16.5.sdk` | 约 234 MiB，内容完整。`/opt/hackios-build/theos/sdks/iPhoneOS16.5.sdk` 是指向它的有效链接。HAKIOS 的 arm64 内核构建配置使用这份 SDK。 |
| Theos arm64e 工具链 | WSL `/opt/hackios-build/theos/toolchain/linux/iphone/bin` | 已包含 `ld64-609`，支持 arm64e。系统同时装有 Ubuntu clang 20.1.2。 |
| 完整 XNU 依赖树 | WSL `<WSL-root>/ref/xnu-12377-hakios-deps` | 约 250 MiB。已包含 `stage1/MacOSX13.3.sdk`、`MacOSX26.5.sdk`、`mig`、`tcsh`、`unifdef` 等主机工具和生成的板级头文件。`sdk/iPhoneOS16.5.xnu.sdk` 链接有效。 |
| 已组装的 XNU 树 | WSL `<WSL-root>/ref/xnu-12377-darwin-m1971` | 分支 `darwin`，基于 `xnu-12377.121.6`。已加入 CS48L32 完整麦克风采集链路（`mic=3` 定时采音和 `mic=4` 的 `/dev/darwin-mic`），当前源码重构建产物为 19,664,608 字节，SHA-256 为 `5254ed5fef1d0b4cd0091cf4914e13e5f531aced06c79d5836dee76db4d27494`；已上机两轮通过的 `mic-r11` 内核 SHA-256 为 `640f8f60fa1265bdd683df03257666b484904be78594034879356a98914de0d0`（仅顶部注释有后续更新）。 |
| 未完成的 Windows 侧构建目录 | `work/xnu-12377-darwin`、`work/xnu-12377-darwin-deps`、`work/m1971-build-bin/curl` | 这是一次未完成的构建残留。依赖目录只有约 26 MiB，`stage1/macos-sdk.tar.xz` 只下载到 13,905,920 字节，`xz` 校验报输入提前结束。`curl` 是 GitHub 代理包装脚本。完整依赖保留在 WSL 路径中。 |

### M1971 启动镜像、载荷和日志

| 资产 | 位置 | 当前内容 |
|---|---|---|
| 已启动过的 M1971 UEFI 镜像 | `outputs/m1971-uefi-0.8.1/UEFI-16s-0.8.1.img` | 约 96 MiB，SHA-256 为 `dce5f447667e083d8fe0e5e4544691603f3bcc060f683b013b2703d3292e2747`。此前已刷入 boot 分区并成功启动。同目录包含 `Darwin-OpenCore-TWRP.zip` 和 `SHA256SUMS`。 |
| UEFI 源码和板级工作区 | `work/uefi-0.8.1` | 已保存 `xnu-uefi-v0.8.1.tar.gz`、0.8.0 的 `board.dts`、`soc.dtsi`、配置、构建输出、phone-dump、TWRP 包和 M1971 镜像。 |
| 已知可启动载荷基线 | `local evidence archive/run-payload.bin` | 27,922,976 字节，SHA-256 为 `c8a999d2845d8c6f346408642bf3cb0904458d672357cc059bf109a788030e7e`。内嵌 19,526,184 字节的旧内核，属于 PON 修正前基线。 |
| 分阶段诊断载荷 | `local evidence archive/run-payload-*.bin` | 已有阶段 0–4 诊断载荷、阶段 5 ADSP step 1–11/常驻、DDR、CS35L41 和 CS48L32 诊断载荷，以及阶段 6 的 Wi-Fi 固件只读清单载荷。`make_staged_payload.py` 支持 `cs48l32_dsp=0/1/2`、GENI 事务状态检查和 boot error 后的芯片 ID 检查。 |
| 阶段 2 正式载荷 | `local evidence archive/run-payload-pon008.bin` | 27,922,976 字节，SHA-256 为 `941d226f38bd0fae464f7aef3d986941bef7446230efa5c78c2e052eb461aea8`。内嵌 PON 0x008 内核，保留 `cpufreq=1 buttons=1 touchscreen=1 battery_fg=1` 正式启动参数。 |
| 阶段 3 综合正式载荷 | `local evidence archive/run-payload-pon008-ufs.bin` | 27,923,056 字节，SHA-256 为 `1c3016b0b163ca16666012c64a72ffc35f486c6a4034402ba8608a63e2ab35df`。内嵌 PON 0x008 和 UFS UCD 修复内核，正式参数增加 `ufs_native=1`，真机已启动到 SpringBoard。 |
| 当前综合正式载荷 | `local evidence archive/run-payload-pon008-ufs-a640.bin` | 27,923,360 字节，SHA-256 为 `ff2031f255562712980eef6cf6d766e30ec6bf3efa44846afd961cc0dbfb505a`。内嵌含 A640 只读探测代码的当前内核，默认参数不开启 `a640_probe`，真机已验证 UFS、按钮、触摸和 SpringBoard 正常。 |
| 阶段 4 探测载荷 | `local evidence archive/run-payload-stage4-gpu-probe-kernel.bin` | 27,923,392 字节，SHA-256 为 `6dbfd4434155db62219db1cdf4699ae08420138b5824b529ec53d8522c6605d2`。通过 `a640_probe=1` 只读检查 A640 固件包、RPMh、GCC、QFPROM 和 GPUCC。 |
| 阶段 4 完整首帧诊断内核 | `local evidence archive/mach.development.bcm2837.a640-step18` | 19,594,048 字节，SHA-256 为 `4c3c252734584cdc0ee8307d06b793eac4c9272f6fd217cbcb41b8cab8f06923`。包含 A640 GMU/HFI、GX、TrustZone/zap、核心 SMMU、`a630_sqe.fw`、CP_ME_INIT、退出安全模式、写内存和 2D 三色首帧。 |
| 阶段 4 完整首帧诊断载荷 | `local evidence archive/run-payload-stage4-gpu-step18-kernel.bin` | 27,990,864 字节，SHA-256 为 `4e430cb262a2f6dfd749971dd31be2cfe134828f5339c97599107db81c3d8fe1`。启动参数为 `a640_step=18 loader_return_after=90`，真机已绘制并验证 1080×2232 三色测试帧。 |
| 阶段 4 SQE 稳定性内核 | `local evidence archive/mach.development.bcm2837.a640-sqe-stability` | 19,594,072 字节，SHA-256 为 `cdef7b158c394dd9ae881a12cd9525583530f416b159758de0335176c304221e`。在 `a640_step=15` 基础上支持 `a640_sqe_cycles` 可配置重复启动（本次验证 10 轮）、`a640_sqe_hold_ms` 保持采样和完整清理。 |
| 阶段 4 SQE 稳定性载荷 | `local evidence archive/run-payload-stage4-gpu-sqe-stability-kernel.bin` | 27,990,960 字节，SHA-256 为 `8803f6102c907d3615e5ce2b0e8e1f32ffde6f1fcacccad8d62077ba3d25d6b4`。启动参数为 `a640_step=15 a640_sqe_cycles=10 a640_sqe_hold_ms=100 a640_sqe_gap_ms=100`，真机 10/10 通过。 |
| 阶段 4 SQE 稳定性真机日志 | `local evidence archive/stage4-a640-sqe-stability-live.log` | 180,643 字节，SHA-256 为 `299a71b0b8ca116382bce7549d67c7bda9c034926185ac49c68e49012884c122`。包含 10 轮完整启动、采样与清理记录。 |
| 阶段 5 ADSP 诊断资产 | `local evidence archive/mach.development.bcm2837.adsp-step1`、`mach.development.bcm2837.adsp-step5`、`mach.development.bcm2837.adsp-step8`、`run-payload-stage5-adsp-*.bin` | step 1–11 真机通过。最终 `adsp-step8` 内核 19,594,416 字节，SHA-256 为 `3ec4c70e8ccd247a4812178be002aa290393d706e8250ce3bbcd55aa379f87c1`；完整内核、载荷、成功日志和失败对照日志哈希见“阶段 5 ADSP 资产哈希”。 |
| 阶段 5 ADSP 常驻载荷/日志 | `local evidence archive/run-payload-stage5-adsp-persistent-kernel.bin`、`run-payload-stage5-adsp-persistent-battmgr2-kernel.bin`、`stage5-adsp-persistent-*.log` | `adsp=1 battmgr=0` 真机常驻通过，DSP 在 5493 ms 内 UP 并保持运行；`battmgr=2` 对照确认 M1971 没有 `PMIC_RTR_ADSP_APPS`；完整哈希见下表。 |
| 阶段 5 CS35L41 功放探测资产 | `local evidence archive/mach.development.bcm2837.cs35l41-r23-clean`、`mach.development.bcm2837.cs48l32-r10`、`run-payload-stage5-speaker-cs35l41-kernel.bin`、`stage5-speaker-cs35l41-r10-live.log` | 两颗 CS35L41 在真机通过 GENI SPI 识别，均为 DEVID `0x35a40`、REVID `0xb0`。SM8150 厂商 SPI 设置确认 `SE_SPI_WORD_LEN = bits_per_word - 4`，8-bit 应写 4；修正后 GENI FIFO 直接识别两颗功放。 |
| 阶段 5 QUAT_MI2S + CS35L41 播放资产 | `mach.development.bcm2837.cs35l41-sound-r3`、`run-payload-stage5-audio-mi2s-sound3-kernel-cs35-audible-r3.bin`、`stage5-audio-mi2s-sound2-mi2s-data-r3-live.log`、`stage5-audio-mi2s-sound3-cs35-audible-r3-live.log` | 内核 19,630,776 字节，SHA-256 `7d7910c03ac37f31e37a4cea17a833d4554f710f78054aa850bda38389b33da9`。真机通过 QUAT_MI2S_RX（AFE port `0x1006`、clock `0x106`、48 kHz/16-bit/SD3）和两颗 CS35L41：BCLK/FSNC/DOUT 均跳变，两颗功放 OTP/errata/boost 完成，`GLOBAL_EN` 上电后 `PUP_DONE` 置位、无 fault，DSP 周期全部回收。详见“阶段 5 M1971 CS35L41 播放链路”。 |
| 阶段 5 CS48L32 codec 探测资产 | `mach.development.bcm2837.cs48l32-geni-id-look`、`run-payload-stage5-codec-cs48l32-kernel-boot-ack-r1.bin`、`stage5-codec-cs48l32-boot-ack-r1-live.log` | 真机通过 GENI SPI 读出 DEVID `0x48a32`、REVID `0xa0`、OTP `0x2`。初始 boot status 为 0、error status 为 `0x8`；按原厂 `tacna_wait_for_boot` 读取 `MCU_CTRL1=0x6000` 并写 `0xA8=0x1` 后，boot status 读回 `0x1`，GENI SPI 识别成功。 |
| 阶段 5 CS48L32 DSP1 固件加载与启动资产 | `mach.development.bcm2837.cs48l32-dsp-r4`、`run-payload-stage5-codec-cs48l32-kernel-dsp2-kernel-dsp2-r4.bin`、`stage5-codec-cs48l32-dsp2-r4-live.log` | 真机以 9.6 MHz GENI SPI 完整写入 `cs48l32-dsp1-ctrl.wmfw` 的 18 个内存区段、587,132 字节，解包读回 Halo v3 头：固件 ID `0x0013f003`、版本 `0x00060602`、1 个算法。`cs48l32_dsp=2` 将核心置位后 scratch 从全 0 变为 `0x19c/0/0x19c/0`，复位后回到全 0，证明 DSP1 微码已实际执行。 |
| 阶段 5 ADSP step 1 成功日志 | `local evidence archive/stage5-adsp-step1-live.log` | 28,985 字节，SHA-256 为 `db52a0650925fac6ea1e9ab2be4b217e1e6b0ea9f88ebcc75267a2d5f007fd0b`。包含 SMEM 分区、APCS IPC 寄存器和步骤 1 完成记录。 |
| 阶段 5 ADSP IPCC 基址错误对照日志 | `local evidence archive/stage5-adsp-step1-ipcc-hang.log` | 5,214 字节，SHA-256 为 `254b6b042161e857c86cd15c9765abb997a677c3ce59f4823c94368a4401c13c`。误用 `0x17990000` 读取 qcom-ipcc 时在 `IPCC_RECEIVED` 处挂住，用于确认 SM8150 必须走 APCS shared mailbox。 |
| 阶段 4 分步诊断资产 | `local evidence archive/mach.development.bcm2837.a640-step11` 至 `step18` | step 11 内核 `a7100a34…` / 载荷 `1ee98eb4…`；step 12 `6f10c2cc…` / `9d5bb60f…`；step 13 `eb8af606…` / `e2073175…`；step 14 r2 `72bf6941…` / `f32db409…`；step 15 r4 `25304e39…` / `1c178c08…`；step 16 `dbb84c98…` / `56965878…`；step 17 `2d024faf…` / `d80d1692…`。完整 SHA-256 见下表。 |
| 阶段 4 GX 基线内核 | `local evidence archive/mach.development.bcm2837.a640-step9-r9` | 19,560,512 字节，SHA-256 为 `3de980d1f9c2c1722c9bc70517d1a84b461e5fa2e70f1f8a937fe498ad7d51cf`。单独验证 GX 上电、核心寄存器和 257/200 MHz 测频。 |
| 板级生成结果 | `local evidence archive/m1971-board.txt` | 3,593 字节，SHA-256 为 `37ca47201939cc95b87625d014ebc7d5b541b3421fec81c221ea24b56b1c8936`。包含 `speaker-cs35l41`、NORTH TLMM tile `0x900000`、`codec-cs48l32` 的 QUP0 SE3/GPIO143–147 数据、`pon = <8>`、`volume-up = <197>`、ADSP 和 A640。 |
| 真机验证日志 | `local evidence archive/` | 已保存阶段 0–5、ADSP step 1–11、常驻、CS35L41 双功放 GENI 识别日志，以及 CS48L32 GENI/GPIO SPI 诊断日志。GENI 和 GPIO SPI 均能读出 CS48L32 ID。 |
| 阶段 6 Wi-Fi FirmwarePack 检查 | `run-payload-stage6-wifi-firmware-look-kernel.bin`、`stage6-wifi-firmware-look-live.log` | 真机确认 FirmwarePack 共 86 个文件、23,972 KiB，包含 34 份不同内容的 `bdwlan.*` 数据和 `wlanmdsp.mbn`（4,071,144 字节）。日志未找到 upstream ath11k 所需的 `amss.bin`、`m3.bin`、`regdb.bin`。完整哈希见“阶段 6 Wi-Fi 固件检查资产哈希”。 |
| 阶段 5 CS35L41 保护微码资产 | `mach.development.bcm2837.cs35l41-prot-play-r2`、`prot-load-r2-test.bin`、`prot-run-r1-test.bin`、`prot-play-r3-test.bin`、`stage5-cs35l41-prot-*-live.log` | `cs35l41_prot=1` 加载固件/系数通过，`cs35l41_prot=2` 启核与 CSPL mailbox 通过，`cs35l41_prot=3` 保护 DSP 路由播放测试音（`DAC_PCM1_SRC=0x32`、0 underflow）及双芯片完整停机读回全部通过。完整 SHA-256 见文末“阶段 5 补充：CS35L41 扬声器保护微码”。 |
| 早期探测记录 | `outputs/m1971-pac-probe-fix`、`outputs/m1971-stay-boot`、`outputs/m1971-uart-console`、`outputs/m1971-live-log` | 保留了 PAC、常驻、串口控制台和实时日志阶段的镜像、载荷与验证记录，作为排查历史资料。 |

### 当前成果边界

- 已确认 UEFI 能启动到 iOS 27 的 SpringBoard 和锁屏。Wi-Fi 固件清单为 86 个文件、23,972 KiB；增加音频匹配项后，Loader 能从本机分区自动组装 96 个文件、24,672 KiB 的完整 FirmwarePack。
- 已确认阶段 0 与阶段 1 通过，SM8150、三组 OSM 频率和 TSENS 限频恢复都有真机日志。
- 已确认 GT9886 触摸产生 1460 条有效报告并在正式载荷下到达 `touch ready`，PM8150B 电量计可直接只读上报。
- 已完成 PON 0x008 内核重建和真机复测。隔离诊断载荷与正式载荷都捕获到电源键、音量加键、音量减键的按下和释放事件，正式载荷已进入 SpringBoard 输入服务。
- 已完成阶段 3 只读 UFS。6 个逻辑单元、98 个分区的 GPT CRC 全部正确，内核原生驱动与 Loader 比较了 346 段、317,772,174 字节，0 差异、0 读取失败。综合正式载荷已用原生 UFS 启动到 SpringBoard。
- 已完成阶段 4 A640 只读探测。Loader FirmwarePack 已包含 `a630_sqe.fw`、`a640_gmu.bin` 和全部 `a640_zap.*`，RPMh、GCC、QFPROM 与 GPUCC 寄存器均安全可读。该探测阶段结束时 GPU 保持关闭。
- 已完成阶段 4 A640 GMU/HFI 与 GX 上电。真机通过 `a640_step=1..10`：GMU firmware init 为 `0xbabeface`，HFI 版本 `0x20000001`，DCVS/总线表、ECP/LM、`CORE_FW_START`、HFI `START`、阻塞式 GX vote、OOB GPU_SET 和五档频率切换均获得固件确认。257、345、427、499.2、585 MHz 的实测值与请求值均相差不到 0.01%。测试结束后 GX slumber、GMU 复位、SMMU 解绑和 CX 关闭均成功。
- 已完成阶段 4 A640 GPU 诊断全通路 `a640_step=11..18`。TrustZone 的 SCM/PAS 调用可用，`a640_zap.mdt` 的 3 段 ELF 头和 6,712 字节哈希被接受，`a640_zap.b02` 被认证并启动；`a630_sqe.fw` 的 31,812 字节微码进入核心 SMMU context 0，SQE 和 CP 均正常，`CP_ME_INIT`、`CP_SET_SECURE_MODE=0`、`CP_MEM_WRITE` 全部成功；2D 引擎绘制并验证 1080×2232 三色帧，像素与事件时间戳均正确。每次都完成 GX slumber、zap 释放、GMU 复位、SMMU 解绑和 CX 关闭。
- 已完成阶段 4 A640 SQE 微码重复稳定性验证。真机以 `a640_step=15 a640_sqe_cycles=10 a640_sqe_hold_ms=100 a640_sqe_gap_ms=100` 连续完成 10 轮完整 GMU/GX 上电、SMMU 映射、`a630_sqe.fw` 加载、`CP_SQE_CNTL=1`、100 ms 保持采样和 GX/GMU/CX 清理。每轮均加载 31,816 字节微码（复制 31,812 字节、7,953 words、FNV-1a `0xd1a9b11c`），每轮 10 个采样点均为 `CP_SQE_CNTL=1`、`RBBM_STATUS=0x1`、`CP_HW_FAULT=0`、核心 SMMU FSR `0x400`（无 fault），10/10 通过。
- 已完成阶段 5 ADSP step 1 只读调查。真机读出 ADSP/AP 共享 SMEM 分区位于 `0x861cf000`，大小 `0x30000`，空闲 `0x2ffe0`，当前 0 个 item；SMP2P 443、本端 429、GLINK 478/479 和 crash reason 423 均尚未建立；SM8150 APCS shared mailbox 的 IPC 寄存器读数为 0。`adsp: step 1: done` 和 `adsp: over after step 1; nothing written` 均出现，确认只读调查完成。
- 已完成阶段 5 ADSP step 2–11 全链路验证。Loader FirmwarePack 自动收集了 `adsp.mdt` 和 14 个分段，共 11,203,456 字节，全部位于 `0x8be00000`/`0x1a00000`；TrustZone 接受镜像头和内存位置，RPMh LCX/LMX 供电与 AOP QMP 消息正常，DSP 在约 35.7 ms 上报 SMP2P UP，GLINK 打开 `IPCRTR`、`apr_audio_svc` 和 `fastrpcglink-apps-dsp`，QRTR 收到 7 个服务，APR 音频服务在 2216 ms 上报 UP 并返回 80 字节服务版本表；随后 DSP 应答停止、TrustZone 关闭、AOP 收到 off。
- 已完成阶段 5 ADSP 常驻模式验证。`adsp=1 battmgr=0` 真机日志确认 `THE AUDIO DSP IS UP AND LINKED... it stays on`，运行期日志显示 `THE AUDIO DSP STAYS ON while the system runs, and the link with it`；结束运行时 DSP 应答停止、TrustZone 关闭。`battmgr=2` 对照确认 M1971 ADSP 不提供 `PMIC_RTR_ADSP_APPS`，M1971 电池继续使用 PM8150B SPMI fuel gauge，正式 ADSP 配置应保持 `battmgr=0`。
- 已完成阶段 5 DDR/RPMh 带宽投票验证。内核板包 `arch/arm64/boot/dts/m1971/board.dts` 已列出 `ddr-rpmh`。`ddr=1` 只读枚举 M1971 command DB 中的 BCM，并确认 TCS slot set 0 为 active；`ddr=2 cpufreq=1` 真机向 MC0 `0x50000` 和 SH0 `0x5003c` 投票 `16383`，退出时 `darwin_ddr_quiesce()` 将请求恢复为 `1024`，日志以 `ddr: memory bandwidth vote 1024 for the loader: done` 结束。
- 已完成阶段 5 QUAT_MI2S_RX 与 CS35L41 播放链路。真机确认两张 CS35L41 均为 B0、OTP ID 1，REVB0 errata、98 项 OTP 校准和 1000 nH / 15 µF / 3500 mA boost 全部读回一致；`sound=2` 下 GPIO137/138/142 分别跳变 7,069/553/3,813 次且 DSP 109 个周期 0 错误，`sound=3` 下两颗功放 `GLOBAL_EN=1`、`PUP_DONE` 置位、无 fault，-7.5 dB 测试音期间 GPIO142 仍跳变 3,799 次且 102 个周期 0 underflow。用户已确认 `sound=3` 的 1 kHz 测试音实际可听见。详见“阶段 5 M1971 CS35L41 播放链路”。
- 现有构建环境完整放在 WSL。Windows 侧的 `work/xnu-12377-darwin-deps` 仍是未完成目录。

## 官方顺序进度

| 阶段 | 适配内容 | 当前状态 | 依据和待办 |
|---|---|---|---|
| 0 | UEFI、Loader、设备树、固件准备 | 基本完成 | UEFI 已识别 M1971，能从本机分区自动读取固件并启动 iOS 27。使用的 custom OpenDuet 镜像可启动，Mu-Silicium 官方打包所需文件仍缺失。 |
| 1 | CPUFREQ、THERMAL、SOCINFO | 已验证 | SoC 识别为 SM8150，7 核启动时三组 OSM 均可读。thermal=2 实测限频，温度越过 70°C 后下降，停止时三组频率恢复。 |
| 2 | BUTTONS、TOUCH | 已验证 | GT9886 单驱动实测 1460 条有效报告，contact 回到 0，正式载荷到达 `touch ready`。新内核使用 PM8150 PPID 0x008，电源键、音量加键、音量减键在隔离载荷和正式载荷下均捕获到按下与释放事件。 |
| 3 | UFS | 只读已验证 | 6 个逻辑单元、98 个分区，GPT CRC 全部正确。内核原生 UFS 与 Loader 逐字节比较 346 段、317,772,174 字节，0 差异、0 读取失败。综合载荷以 `ufs_native=1` 启动到 SpringBoard。写入仍保持 `ufs_write=0`。 |
| 4 | Adreno 640 GPU | 诊断 1–18 通过，常驻渲染联调中 | 五档测频、SQE 10/10、CP 和 2D 首帧通过。已接入 DarwinGPU 服务及 A640 版 Arcturus。以 backboardd 提交、GPU 完成和面板换帧日志验收。 |
| 5 | ADSP、电池、扬声器、声音、麦克风 | DDR/RPMh、ADSP 常驻、电池 SPMI、QUAT_MI2S_RX、CS35L41 直放与 CSPL 保护微码播放、CS48L32 麦克风采集已验证 | `ddr=2 cpufreq=1` 已真机投票并恢复。CS35L41 `sound=3` 1 kHz 直放测试音用户已确认可听见，`sound=4` 的 `/dev/darwin-audio` 写入（`raw_audio`）已验证 14 ms 内开启功放、2,620 周期回收 0 underflow。CS35L41 **CSPL 保护微码**（`-left`/`-right` WMFW 57,992 字节 + 系数 3,760 字节）已实现并通过 `cs35l41_prot=1/2/3` 真机验证：mailbox `PAUSE/RESUME/SPK_OUT_ENABLE` 全部应答正确，保护路由（`DAC_PCM1_SRC=0x32`）播放 159 周期 0 错误 0 underflow，停机后两颗芯片 `CCM=0 PWR1=0`。CS48L32 麦克风链路 `mic=3` 已导出 11.915 秒 48 kHz/16-bit 立体声 WAV（峰值 1,962、RMS 109.8），`mic=4` 的 `/dev/darwin-mic` 可正常创建回收；应用级 `record_test` 卡在 `AVAudioSession` 初始化（精简环境缺 `mediaserverd` 与麦克风 entitlement 签名）。 |
| 6 | Wi-Fi、QMI | r46 真机加入并取址，用户确认 Wi-Fi 可用 | 2.4 GHz 与 5 GHz 扫描、WPA2 关联和收发、IPv4/IPv6 已有记录。开关后的免输重连和两个频段分别复测待确认。 |
| 7 | 触觉、相机、闪光灯、Modem、蓝牙 | 按官方 phone_bt 推进蓝牙 | WCN3990 经 QUP2 S3 UART。MPSS 与 WLFW 已用于 Wi-Fi，蜂窝业务、触觉、相机、闪光灯待验。 |

前一次综合启动同时打开了 CPUFREQ、按键、触摸和电池，因此它只能证明整合启动可用，不能作为逐阶段签收。本轮保留该已知可启动载荷，并增加各阶段隔离诊断载荷。

## 已完成

### UEFI 板级识别

- 新增 m1971 UEFI 板级包，显示参数为 1080×2232，帧缓冲地址为 0x9c000000。
- 修复设备树解析器对父节点 address-cells 和 size-cells 的处理。M1971 的 TLMM、GCC 和 DISPCC 地址现在解析为 0x03000000、0x00100000 和 0x0af00000。
- UEFI 日志已经确认 DWC3 USB 控制器、UFS 和本机固件读取路径可用。
- loader 从 vendor、odm、modem、bluetooth 和 dsp 分区自动生成 FirmwarePack。最近一次日志为 86 个文件、约 23.4 MiB，不需要把厂商固件手工复制到 payload。

### 内核板级数据

- 新增 arch/arm64/boot/dts/m1971/board.dts 和 soc.dtsi。
- 使用 SM8150 OSM 频率块，频率域核心数为 4、3、1。
- 使用 M1971 的 SPMI、RPMh、PMIC 按键、RTC 和 GIC 虚拟定时器 PPI 19。
- GIC VTIMER 不再固定使用 PPI 27，内核从板级数据读取 timer-intid。

### 阶段 0 和阶段 1 真机验证

- 新增 run-payload-stage0-cpu8.bin、run-payload-stage1.bin、run-payload-stage1-cpu8.bin、run-payload-stage1-cpu8-thermal2.bin、run-payload-stage2-buttons.bin、run-payload-stage2-touch.bin 和 make_staged_payload.py。载荷由项目的 arch/arm64/boot/mkpayload.py 从已知可启动载荷重新打包，保留内核、系统镜像、身份、设备板级数据和固件清单。
- 阶段 0 载荷用 cpus=8 启动，thermal、CPUFREQ、按键、触摸和电池驱动都关闭。真机报告 7 个处理器运行，系统到达 SpringBoard，loader 从本机分区生成 86 个文件、约 23.4 MiB 的 FirmwarePack。
- 阶段 1 的单核诊断载荷只启用 cpufreq=1 与只读 thermal=1，关闭按键、触摸和电池驱动。它确认 SM8150 的 CPU 频率表可用，单核所在组报告 2419 MHz，温度在该次运行中为 34.6–49.2°C。
- 随后以 cpus=8 复测阶段 1，三组 OSM 分别报告 1785、2419 和 2841 MHz。TSENS 读数来自 sensor 7 和 11。只读 thermal=1 的长测最高 81.9°C，说明单独观察模式不会限频。
- thermal=2 的隔离载荷在默认 70.0°C trip 下把频率逐行压低。日志先报告 73.8°C 和 held back 1 of 19，再观察到 63.0°C；主动停止后内核报告三组回到开始时的 rows 17、16、19，证明复原路径执行。
- UEFI ADB 在内核运行期间仍可执行 adb shell log。阶段 0 与阶段 1 的筛选日志分别存于 stage0-verification.txt 和 stage1-verification.txt，不含完整身份行。

阶段 1 的 CPU 频率、SoC 识别和 TSENS 限频保护均已在真机验证。

### 阶段 2 按键与触摸的单驱动验证

- 原 run-payload-stage2-buttons.bin 只启用 buttons=1。线程确认 PMIC arbiter version 5、PM8150L PON channel 9、GPIO6 channel 262，SPMI 读取 0 次失败。实际只记录到音量加事件。
- 通过 UEFI ADB 导出的实时 FDT 可见，带 qcom,pon_1 (Linux KEY_POWER) 和 qcom,pon_2 (Linux KEY_VOLUMEDOWN) 定义的 PON 位于 PM8150 SID0、peripheral 0x08。原 board.dts 的 0x408 指向 PM8150L 的另一个空 PON 节点，因此按电源键和音量减时读错了外设。
- 已把 board.dts 的 buttons.pon 从 0x408 改为 0x008，并将名称改成 PM8150 PON。当前源码已重新构建新内核，板级表确认为 `pon = 0x008`，内核 SHA-256 为 `668c0b0ee353f474ba666eedcaceb21dbac23e6299530329c16dcb69f57d53dd`。
- 新内核的 PMIC arbiter 表列出 PPID 0x008 的三个通道，channel 1 属于 system 1，channel 19 属于 system 4，channel 249 属于 system 0 并带中断。HAKIOS 按键驱动选择属于当前系统 system 0 的 channel 249，成功读出 PM8150 PON 类型 0x1、subtype 0x4，同时确认音量加 GPIO6 是 channel 262。
- 新生成的 `run-payload-stage2-buttons-kernel.bin` 只启用 `buttons=1`。真机日志捕获到音量加、音量减和电源键完整 press/release 事件，SPMI 读取失败数为 0。日志保存在 `stage2-buttons-pon008.log` 和 `stage2-buttons-pon008-verification.txt`。
- 正式载荷 `run-payload-pon008.bin` 以 `cpufreq=1 buttons=1 touchscreen=1 battery_fg=1` 启动到 SpringBoard，`hakios: input: touch screen service ..., buttons ...` 已注册。随后再次捕获三类按键事件，确认修复可用于正常系统运行。日志保存在 `production-pon008.log` 和 `production-pon008-verification.txt`。
- run-payload-stage2-touch.bin 只启用 touchscreen=1，buttons=0。真机日志确认 GT9886 configuration accepted、touch ready、1460 valid reports，且报告的 contact 数最终回到 0。
- UEFI ADB 保持在内核运行期间可读。旧 PON 映射阶段的按键和触摸日志保存在 `stage2-buttons-verification.txt` 与 `stage2-touch-verification.txt`，新映射验证日志保存在 `stage2-buttons-pon008-verification.txt` 与 `production-pon008-verification.txt`。

### 阶段 3 UFS 只读验证

- `ufs=1` 只读调查确认 6 个原始逻辑单元和 98 个 GPT 分区，6 个逻辑单元的 GPT 头 CRC 与分区表 CRC 全部正确。调查日志保存在 `stage3-ufs-survey.log` 和 `stage3-ufs-survey-verification.txt`。
- `ufs=1` 对 `aop`、`abl`、`tz`、`hyp`、`bluetooth` 和 `dsp` 计算了参考 FNV 哈希。`xbl` 和 `modem` 的实际 M1971 分区小于通用参考长度，调查工具报告分区较小；后续原生比较按实际分区全长覆盖这两个分区。
- 首次 `ufs_native=2` 探测发现 UEFI 把 UTRL 放在 `0xffff0000`，但把 UCD 放在 `0xffffc000`。原 `ufshc_probe` 只映射 UTRL 的一个 16 KiB 页，因此错误地报告命令描述符不在预期位置并回退到 Loader。
- 已修复 `drivers/board/ufshc.c`。驱动现在按 32 个 UTRD 的长度映射 UTRL，再从 UTRD 读取 UCD 物理地址，对命令描述符所在页单独做内核内存边界检查并建立只读 uncached 映射。
- `ufs_native=2` 复测通过。控制器为 UFSHCI 3.0，CAP 0x1587031f，32 槽，支持 64 位地址。UEFI slot 0 的 UCD 位于 `0xffffc000`，UPIU 为 `01 40 00 00`，CDB 为 `28 00 00 1c 7b 38 00 00 10 00`，即 READ(10) 并通过白名单。日志保存在 `stage3-ufs-look.log` 和 `stage3-ufs-look-verification.txt`。
- `ufs_native=3` 干跑通过。内核列表成功装入、切回 UEFI 列表、再次装入并在结束时恢复，doorbell 和 completion 都保持为 0，没有发送任何存储命令。日志保存在 `stage3-ufs-dry-run.log` 和 `stage3-ufs-dry-run-verification.txt`。
- `ufs_native=1 ufs_native_check=1` 全量逐字节比较通过。比较覆盖 6 个逻辑单元的主备 GPT、`xbl`、`aop`、`tz`、`hyp`、`modem`、`bluetooth`、`abl`、`dsp`、`super` 和 `darwin` 的分散与跨块片段，共 346 段、317,772,174 字节，结果为 0 NOT THE SAME、0 failed reads。原生驱动完成 1,497 次读取、0 错误、0 拒绝、最多 31 个并发请求和 30 次列表切换证明。日志保存在 `stage3-ufs-check.log` 和 `stage3-ufs-check-verification.txt`。
- 综合正式载荷 `run-payload-pon008-ufs.bin` 以 `ufs_native=1` 启动到 SpringBoard，触摸到达 `touch ready`，按键和电池驱动保持正常。返回 Loader 后的统计为 19,750 次原生读取、453,689,344 字节、0 错误、0 拒绝，LUN 0-5 均由内核原生驱动读取。日志保存在 `stage3-ufs-production.log` 和 `stage3-ufs-production-verification.txt`。
- 阶段 3 全程保持 `ufs_write=0`，只调用读取接口，没有写入任何分区。

### 阶段 4 Adreno 640 GPU 验证

- 在 `arch/arm64/boot/dts/m1971/board.dts` 增加 M1971 的 `gpu { }` 数据。数据来自本机 Android FDT 与 speed-bin 0 OPP 表：chip ID `0x06040001`、GMEM 1 MiB、频率 257/345/427/499.2/585 MHz、供应档位 64/128/192/224/256、默认频率 257 MHz。`adreno_profile.h` 现在允许 `gpu-a640` 使用这份描述。
- `a640_step=1` 验证 CX 上电、SM8150 GCC/GPUCC 时钟、GMU 19.2 MHz 计数器和寄存器访问；结束时恢复时钟并关闭 CX。
- `a640_step=2` 写入并回读 A640 的 RSCC/PDC wake-sleep program 和 TCS1/TCS3 字段。识别到 PDC 控制页 `0xb290000` 与 sequencer `0xb490000`。
- `a640_step=3..5` 验证 GMU ITCM/DTCM、`a640_gmu.bin` 的 11 个内存块、SMMU-v2 的 6 个 stream match/5 个 context、GMU context 1/stream 5 映射，以及 103,756 字节固件写入后 5,487 个 TCM 字无回读差异。
- `a640_step=6..7` 释放 CM3 reset，GMU firmware init 返回 `0xbabeface`，HFI 版本为 `0x20000001`，FW_VER 请求收到 verdict 0。每次测试都复位 CM3、关闭 PDC 和 CX。
- `a640_step=8` 发送完整 A640 DCVS 表、动态生成的总线表、ECP 关闭、LM 控制（M1971 `throttle_mask=0x3c`）和 `CORE_FW_START`，全部收到 verdict 0。频率表和供电 vote 为：
  - GPU：`0`、`0x00400203`、`0x00800204`、`0x00c00305`、`0x00e00406`、`0x01000407`
  - GMU：`0`、`0x00400202`
- M1971 的 RPMh BCM 地址和上游 Linux 的固定 A640 表不同。真机读出的实际映射为 `SH0=0x5003c`、`SH0 width=64/unit=3910000/VCD=1`，`MC0=0x50000 width=16/unit=2050000/VCD=0`，`ACV=0x5000c VCD=11`；CNOC 路径为 `SH2=0x50034`、`SN15=0x5007c`、`SN3=0x5004c`。驱动现在从手机自己的 command DB 生成 12 档 DDR vote 和 2 档 CNOC vote，并在 VCD 边界设置 COMMIT。
- `a640_step=9` 验证 HFI `START`、阻塞式 GX vote 与 OOB GPU_SET 的并发握手。HFI `GX_BW_PERF_VOTE` 必须先入队，再写 OOB bit 30；两者完成后分别返回 HFI verdict 0 和 GMU2HOST bit 31。上电后寄存器读数为 `SPTPRAC=0x0`、`GX_GDSCR=0xf8222800`、`RBBM_STATUS=0x1`，257 MHz 实测 `256,999,900 Hz`，GX GMU 实测 `200,000,396 Hz`。`prepare slumber` 返回 verdict 0，GX 回到 `SPTPRAC=0xc0`。
- `a640_step=10` 在同一会话中完成五档测频：257 MHz 默认档为 `256,999,752 Hz`，345 MHz 为 `345,000,380 Hz`，427 MHz 为 `427,001,464 Hz`，499.2 MHz 为 `499,200,072 Hz`，585 MHz 为 `584,999,244 Hz`，最后返回 257 MHz 得到 `257,000,044 Hz`。每次 HFI vote 均返回 verdict 0，误差小于 0.01%；最后 GX slumber、GMU 复位、时钟恢复和 CX 关闭全部成功。
- 调试中确认并修复了四项 A640 专属问题：HFI queue 必须写入厂商的 `rx/tx watermark=1` 和 `rx_request=1`；阻塞式 vote 与 OOB 不能串行等待；A640 的 GPU 寄存器块原实现漏设 `gpu.phys=board->adreno.gpu`；SM8150 的 XO/4 测量寄存器是 `0x43008`，GPUCC debug 选择是 `0x162/0x0b/0x0f`，与 A660 默认值不同。
- `a640_step=11` 发出不经过缓冲区的 SCM/PAS 查询。`SCM_IS_CALL_AVAILABLE` 返回 0/answer 1，`PAS_INIT_IMAGE` 与 `PAS_AUTH_AND_RESET` 均可用。`PAS_IS_SUPPORTED` 对 audio、modem、video、GPU 全部返回 0，这对本机固件没有区分力。
- `a640_step=12` 将本机 `a640_zap.mdt` 的 32 位 ELF 头（3 段、148 字节头表）和 6,712 字节哈希交给 `SCM_PAS_INIT_IMAGE`，TrustZone 返回 0/answer 0。A640 的这个头总长 6,860 字节，超过一页，因此 `zap_header()` 的分配和刷缓存改为按页向上取整。
- `a640_step=13` 完成 A640 首次完整 zap 生命周期。GMU/GX 上电后，`PAS_INIT_IMAGE`、`PAS_MEM_SETUP(0x98715000, 0x1000)`、写入 `a640_zap.b02`（1,968 字节）、`PAS_AUTH_AND_RESET` 全部返回 0；清理阶段 `PAS_SHUTDOWN` 返回 0，GX 回到 `SPTPRAC=0xc0`。
- 冷启动调试确认：在没有 PAS 状态时预先调用 `PAS_SHUTDOWN` 会卡住，而成功认证后的 `PAS_SHUTDOWN` 正常。因此 A640 首次加载不做预卸载，只在 `PAS_AUTH_AND_RESET` 成功后清理。
- `a640_step=14` 在 GPU SMMU context 0 建立核心地址空间。M1971 的 `gfx3d_user` 实际为 `sid=0, mask=0x401`，覆盖 stream 0/1；使用 A660 的 `mask=0x400` 时 SMR0 被硬件读回 0，改成 `0x401` 后读回 `0x84010000`。核心 ring（`0x01000000`）、`a630_sqe.fw` 微码（`0x01100000`，复制 31,812 字节，FNV-1a `0xd1a9b11c`）和 scratch（`0x01200000`）映射及解绑均成功。
- `a640_step=15` 修复 A640 漏设 `gbif.phys = gpu + 4*0x3c00` 的问题，写入 A640 核心寄存器：64 位寻址、UCHE/GMEM 范围、CP ROQ、`CP_MEM_POOL_SIZE=128`、`PC_DBG_ECO_CNTL=0x00180000`、`RB_DBG_ECO_CNTL=0x04100000`、SQE/RB 基址和 `CP_RB_CNTL`。启动 `CP_SQE_CNTL=1` 后，`RBBM_STATUS=0x1`、`CP_HW_FAULT=0`、核心 SMMU FSR 无 fault，SQE 成功执行 `a630_sqe.fw`。
- SQE 稳定性测试：`a640_step=15 a640_sqe_cycles=10 a640_sqe_hold_ms=100 a640_sqe_gap_ms=100` 真机 10/10 轮通过；每轮加载 `a630_sqe.fw` 并保持 100 ms 采样，10 个采样点均无 CP fault、SMMU fault 或中断异常，随后完整清理。
- `a640_step=16` 发送 8-word `CP_ME_INIT`。ring 从 0 写到 9，`CP_RB_RPTR` 到达 9，状态空闲，日志为 `THE A640 COMMAND PROCESSOR TAKES COMMANDS`。
- `a640_step=17` 先发送 `CP_SET_SECURE_MODE=0`，再发送 `CP_MEM_WRITE` 写 `0x01200000 = 0x600dc0de`。ring 依次到达 11、15，scratch 回读为 `0x600dc0de`，确认 zap、CP、SMMU 和内存写通路全部打通。
- `a640_step=18` 用 2D 引擎绘制 M1971 面板尺寸 1080×2232、行跨距 4,352 字节的三色测试帧。ring 到达 123，两个事件时间戳回读为 `0x0c0c0c0c` 与 `0x0d0e0d0e`，采样像素为上橙 `00 80 ff ff`、中白 `ff ff ff ff`、下蓝 `ff 80 00 ff`，并调用 `MiniIOMobileFramebufferShow()` 送显。日志确认 `A PICTURE DRAWN BY THE A640 IS ON THE PANEL`。
- 相关日志为 `stage4-a640-step1.log` 至 `stage4-a640-step7.log`、`stage4-a640-step8-r3.log`、`stage4-a640-step9-r9.log`、`stage4-a640-step10.log`、`stage4-a640-step11-live.log`、`stage4-a640-step12-live.log`、`stage4-a640-step13-live.log`、`stage4-a640-step14-r2-live.log`、`stage4-a640-step15-r4-live.log`、`stage4-a640-step16-live.log`、`stage4-a640-step17-live.log`、`stage4-a640-step18-live.log`、`stage4-a640-sqe-stability-live.log`。

阶段 4 分步资产哈希如下，均为完整内核或最终成功的那一轮载荷：

| 步骤 | 内核 SHA-256 | 载荷 SHA-256 | 验证结果 |
|---|---|---|---|
| 10 | `a70e1520da7841fed89524b4f52e44cfee9b3aae68aedf2ff93d55547c51edf5` | `75c4d5f1a55d6fef47232ac8307f5fac49e19591e4614f6275f0381de16a4657` | 五档 DVFS 实测、GX/GMU/CX 清理通过 |
| 11 | `a7100a34288729da32c00ae09d9729ae944af6ebf7940468836aa276d4d7c698` | `1ee98eb4610343d9659e863718b9951b7c449947fc073878d579c2dd0733272d` | SCM/PAS 查询通道正常 |
| 12 | `6f10c2cc4374ef07ef9695f26e3973c51bb8b6991a2b93fa73f167d679bd2879` | `9d5bb60f56f4c3b255f4c9f183ef386d6d8f9d022827d69e5b00bd7c532f98c1` | A640 zap 签名被接受 |
| 13 | `eb8af606b2b814e7365ce15bce9829aa1a37769470b998aa58d79e655171aa15` | `e207317541ba48c56b0ffdc0bbfd068c24f41dcd6658fb35d8d0854f81827fae` | zap 完整认证、启动、释放 |
| 14 r2 | `72bf6941dfa15f4014319f7381f0bf3758bd88f30434fdeeef7c8bb072144874` | `f32db409a4a0d79836fef11bcc4668c643d1818a04a75b8457ea178ccadd7422` | 核心 SMMU + SQE 微码映射 |
| 15 r4 | `25304e390f13e38b3a242f28579f5aa2c8f58aaa9cb4ec0e7cf729a65c6a5194` | `1c178c089704786db311593a6265734d78e6c08b432f322b6278d7ef508417d1` | SQE 运行，CP/SMMU 无 fault |
| 15 稳定 | `cdef7b158c394dd9ae881a12cd9525583530f416b159758de0335176c304221e` | `8803f6102c907d3615e5ce2b0e8e1f32ffde6f1fcacccad8d62077ba3d25d6b4` | 10/10 轮 SQE 微码启动、100 ms 保持、清理通过 |
| 16 | `dbb84c984552c2eaf105a9b0643c5ecbef98358d81bd6bb43210edcda1f42aba` | `569658789025cf067aac00227ad03ceabb2125a43efd5dc1efa1133ebb469e14` | CP_ME_INIT 被消费 |
| 17 | `2d024faf293e9480105cc1bf1b58052e239e9fbf05e7db6dc5017b68e504adf7` | `d80d1692c9a5dba427e2735f5af9cb694dce7b464ee7001c9821fdbe891f29f1` | 退出 secure mode 并写内存 |
| 18 | `4c3c252734584cdc0ee8307d06b793eac4c9272f6fd217cbcb41b8cab8f06923` | `4e430cb262a2f6dfd749971dd31be2cfe134828f5339c97599107db81c3d8fe1` | 2D 首帧绘制并送显 |

阶段 4 初次验收时，`a640_step=N` 在测试结束后关闭 GPU。后续常驻路径、用户态插件和联合验证记录见文末。

### 阶段 5 ADSP 上电、GLINK/QRTR/APR 验证

- M1971 的 ADSP 节点给出 PAS ID 1、固件名 `adsp`、reserved memory `0x8be00000`/`0x01a00000`；SMEM 位于 `0x86000000`/`0x200000`，hwlock 3 对应 `0x01f43000`。ADSP 的 SMP2P 节点使用 `qcom,ipc = <&apcs 0 10>`，GLINK 节点使用 APCS channel 8。
- 首次按 A660 的 qcom-ipcc 布局把 `ipcc` 设为 `0x17990000`，真机在读取 `0x17990010` 时挂住；失败日志保存在 `stage5-adsp-step1-ipcc-hang.log`。SM8150 实际使用 `apss_shared: mailbox@17c00000`（`qcom,sm8150-apss-shared` / `qcom,sdm845-apss-shared`），APCS IPC 在 `+0x0c`：AOP bit 0、ADSP GLINK bit 8、ADSP SMP2P bit 10。已在 `board.h`、`tools/boards.py`、`_template/soc.dtsi` 和 `m1971/soc.dtsi` 增加 `ipc.apcs` 数据，`adsp.c` 新增 `doorbell_ring()` 按 APCS 位发门铃并保留 qcom-ipcc 分支。
- ADSP 固件写入还修复了两个问题：`step_image()` 原本要求所有分段 8 字节对齐，而本机 segment 12 位于 `0x1784000`、大小 `0x54`，改为对齐快路径加首尾字节写入；`step_our_item()` 原本没有创建 AP 侧 GLINK queue 479，导致 step 8 找不到本端队列，现在创建 16 KiB 的 item 479 并清零。
- `adsp_step=1`：SMEM 分区 `0x861cf000`、大小 `0x30000`、空闲 `0x2ffe0`、0 items；APCS IPC 寄存器 `0x17c0000c` 为 0，`adsp: over after step 1; nothing written`。
- `adsp_step=2`：Loader FirmwarePack 自动收集的 `adsp.mdt` 为 7,900 字节（7,336 字节哈希）、14 个分段、11,203,456 字节文件，整个 0x1a00000 镜像完整落在 `0x8be00000`。
- `adsp_step=3`：AOP QMP mailbox magic `0x4d41494c`、version 1、our box `0x128`/`0x2d8`，通过 APCS bit 0 打开并读到 `0xffff`。
- `adsp_step=4`：TrustZone 接受 ADSP 镜像头（SCM 返回 0/answer 0），接受 `PAS_MEM_SETUP(0x8be00000, 0x1a00000)`。
- `adsp_step=5`：14 个分段写入 11,203,456 字节、清零 16,055,436 字节，回读 0 字节差异；segment 12 通过字节边缘写入完成。
- `adsp_step=6`：SMEM 锁 `0x1f43000` 正常，item 429 建立在 `0x861cf030`，item 479 建立在 `0x861d4380`（16 KiB）。
- `adsp_step=7`：RPMh `lcx.lvl=0x30030`、`lmx.lvl=0x30040` 请求 level 384 并释放；AOP 收到 `adsp on`；TrustZone 认证并启动后，DSP SMP2P item 在约 35.7 ms 出现 `slave-kernel=0x6`，随后应答停止和关机，AOP 收到 `adsp off`。
- `adsp_step=8`：GLINK descriptor 478、本端 queue 479、DSP queue 480 全部就绪（16384+16384），DSP 写入 version 1 `0x7`。
- `adsp_step=9`：GLINK 版本协商成功，`IPCRTR`、`apr_audio_svc` 和 `fastrpcglink-apps-dsp` 打开；QRTR 收到 DSP 节点 5 的服务广播。
- `adsp_step=10`：QRTR 双向 HELLO 成功，DSP 节点 5 上报 7 个服务，收到 8 个、发送 1 个 datagram。
- `adsp_step=11`：APR 音频服务在 2216 ms 上报 UP，`AVCS_CMD_ADSP_EVENT_GET_STATE` 返回 opcode `0x1290d`/`0x1`；服务版本查询返回 80 字节服务表，APR 2 发 2 收；随后 DSP 应答停止，TrustZone 关闭，AOP 收到 `adsp off`。
- APCS 模式的入站中断是 GIC SPI 156/158；当前诊断驱动通过 SMEM 轮询确认状态，所以日志中的 `doorbells heard` 为 0，但 GLINK/QRTR/APR 数据通路已实际验证。`adsp_step=11` 是诊断模式，结束时主动关闭 DSP；常驻模式 `adsp=1` 已单独验证，DSP 和 GLINK 会保持运行直到内核结束。
- 常驻 `adsp=1 battmgr=0`：ADSP 在 5493 ms 内 UP，日志为 `THE AUDIO DSP IS UP AND LINKED... it stays on`，随后出现 `THE AUDIO DSP STAYS ON while the system runs, and the link with it`；结束运行时 DSP 应答停止、TrustZone 关闭，日志为 `the audio DSP is off: it had been up and linked (node 5, 7 services; audio services up), it stopped when asked, and TrustZone has shut it down`。
- 电池管理器对照 `adsp=1 battmgr=2`：ADSP 打开的通道不含 `PMIC_RTR_ADSP_APPS`，`battmgr` 等待 15 秒后报告 `the DSP has not opened PMIC_RTR_ADSP_APPS: nothing is asked`。SM8150 M1971 的电池/充电由 PM8150B SPMI FG/SMB5 直接管理，ADSP 不承担该通道；后续正式配置保持 `battmgr=0`，电池继续由 `battery_fg=1` 提供。
- M1971 实际启用的声卡是 `sound-meizu`。FDT 中的 `sound-tavil`、`sound-pahu` 以及 `tavil_codec`、`pahu_codec`、`wsa881x` 节点全部为 `status = "disabled"`；现有 HAKIOS `speaker-aw88261` 和 `mic-wcd938x` 也不能套用。真实外设是两颗 SPI CS35L41 功放和一颗 SPI CS48L32 codec，详见下一节。

### 阶段 5 音频硬件调查与 CS35L41 功放探测

本机证据来自 `local evidence archive/m1971-live.dtb`、其反编译文件 `m1971-live.dts`，以及 `/vendor` ext4 镜像中的驱动模块、mixer 配置和固件。临时提取目录为 `local vendor-audio analysis`。

- 实际播放路径：`sound-meizu` 的 `QUAT_MI2S_RX` 送入两颗 CS35L41；不是现有 `board/sound.c` 里 AW88261 使用的 primary TDM。`mixer_paths_meizu.xml` 的 `speaker` 选择 `amp-receiver-prot` 和 `amp-speaker-prot`，对应两颗独立 CS35L41 的 Music 保护配置。
- 实际录音路径：模拟麦克风由 CS48L32 的 `IN1L/IN1R` 经 `ASP1TX1/ASP1TX2`、`TERT_MI2S_TX` 进入 ADSP。蓝牙 WCN3990 使用第二个 SLIMbus `slim@17240000`；`slim@171c0000` 下的 Tavil/Pahu codec 都禁用。
- 两颗 CS35L41：共享 GENI SPI `spi@a80000`，即 QUP1 SE0、逻辑 `qup8`。FDT 时钟是 `0x61/0x7b/0x7c`，对应 GCC M AHB `0x18004`、S AHB `0x18008`、SE CBCR `0x18144`，vote 为 `0x5200c` 的 bit 20/21/22。数据/时钟引脚 `gpio88..91` 为功能 2（`qup8`）；第二片选 `gpio95` 为功能 4（`qup_l4`）；共享低有效复位 `gpio93`；中断 `gpio97` 和 `gpio125`。VA 为 PM8150 S4 1.8 V，VP 为 always-on `audio_vsys`。
- CS48L32：位于 GENI SPI `spi@88c000`，即 QUP0 SE3。`gpio144..147` 为 SOUTH tile 的 `qup3`，GPIO143 是 reset，GPIO123 是 interrupt；DT reset GPIO flags 为 0。Cirrus Madera 核心驱动以 raw low assert、raw high release，等待 2–3 ms 后轮询 boot-done。VDD_A/VDD_IO1/VDD1_CP 为 PM8150 S4 1.8 V，VDD_D 为 always-on 1.2 V。`audio_tacna_mfd.ko` 的 regmap 配置确认 SPI 帧为 32-bit 大端寄存器地址、32-bit padding 和 32-bit 大端值，读地址最高位为 1；CS48L32/33 boot status 为 `0xa8` bit 0、error status 为 `0x18014` bit 3；DEVID 寄存器 0 的低 24 位应为 `0x48a32` 或 `0x48a33`，REVID 在寄存器 4，OTP revision 在寄存器 `0x10`。
- 本机固件：`cs48l32-dsp1-ctrl.wmfw`、`cs35l41-dsp1-spk-prot-left/right.wmfw` 和对应的 `.bin`、以及 `cs35l41-dsp1-spk-dt-music.bin`。早期阶段只探测 ID，不加载微码；本轮已加入直接 ASP 播放控制，但仍未加载这些 DSP 保护微码。
- 新增 `speaker-cs35l41` feature、`m1971/board.dts` 的 `speaker-cs35l41 { }`、`drivers/board/cs35l41.c` 和 `CONFIG_SPEAKER_CS35L41`。驱动支持 `cs35l41=-1` 只读查看 GCC/TLMM 状态，以及 `cs35l41=1` 打开 QUP1 SE0 时钟、双片选复位、读取两颗功放的 DEVID/REVID，最后恢复引脚和时钟。`geni_spi.h` 新增了芯片选择写入，`geni_spi_test` 新增 `chip_selects` 场景。
- r1 内核 `mach.development.bcm2837.cs35l41-r1`（SHA-256 `7560e360190dd1f9b326a488e903e0a4cf4becc5adfea98bbd3005973587bbb7`）在真机执行到 `darwin_cs35l41_init+0x7a8` 时触发数据异常；符号化确认原因是把已包含 `gcc` 基址的宏又加了一次 `gcc`，生成非法 `gcc << 1` 地址。失败日志保存在 `stage5-speaker-cs35l41-r1-panic.log`（32,035 字节，SHA-256 `688753c3c58aede769be7ca66f94261d8f34893458322986856670b45275f884`）。
- r2 内核 `mach.development.bcm2837.cs35l41-r2`（SHA-256 `187c5921fdd6539265d97979b4ea6d5458a0240746877d333d4ac751b3a1582c`）修复寄存器基址后，仍误用 QUP1 SE2 的 `0x183a4`/vote 24，导致 SE0 未上电，访问 `0xa80000` 时真机挂起，无日志留下。r3 已改为 FDT 和 Linux SM8150 GCC 表一致的 QUP1 SE0 `0x18144`/vote 22，并加入时钟开启日志。
- r3 内核 `mach.development.bcm2837.cs35l41-r3`：19,594,704 字节，SHA-256 `f38cdd4dc82c795ebf7c083b91ec0cff29d170d229e8f6401b40a98102c1dad5`。真机确认 `QUP1 SE0 clocks are on`、GENI SPI 固件为 `0x100`，但当时尚未定位 TLMM tile，且 GENI 传输只收回 4/10 字节。r4 保存的内核与 r3 内容相同。
- 早期 r5 曾将 GENI `SE_SPI_WORD_LEN` 从 `8 - 4` 改为 `8 - 1`。后续对照 OnePlus SM8150 厂商 `spi-geni-qcom.c` 确认 `MIN_WORD_LEN=4`，因此 8-bit 正确值为 `8 - 4 = 4`。r10 起恢复正确配置，并修正 CS_TOGGLE、RX watermark 与 TX watermark 时序。
- r6 内核 SHA-256 `b60985aa57883b69e5073fb2e059de814ab40e6e738ee4fa1ae2e3087647fecb`，把通用 GENI SPI 传输失败从仅写内核缓冲改为同时写实时 loader 日志，便于无串口定位。r7 内核 SHA-256 `28b59bde642760a2351f91ec363630f1b36ceaa071e5178928341f9d42b23842` 增加 GPIO SPI mode-0 回退；由于仍错误映射 `0x03000000`，位操作读取的 GPIO88–95 全部为零。
- r8/r9 只读检查确认 `smpa4` 在 RPMh 命令数据库中为 `0x40700`，不在 AP 的 SPMI 直连通道表；r10 内核 SHA-256 `b2f40cc3ce1f0a782a8f7b25271170690c78f410d7bb696097c3e0def7d9885e` 通过 RPMh 将 PM8150 S4 以 1800 mV、AUTO mode 上电并正确撤回 vote，但两颗芯片仍未返回数据。
- r11/r12 按厂商 `cs35l41.ko` 的反汇编补齐复位后的等待：轮询寄存器 `0x1001c` 的 bit 1（boot ready，最长 100×1 ms），再读取 `0x10018`、DEVID `0x0` 和 REVID `0x4`。r12 真机仍读到全零和 boot status `0`，说明此前不是等待时间不足。
- r13/r14 加入 TLMM 回读和 `DARWIN_MMIO_SYNC`，发现此前映射的 `0x03000000` 对 GPIO88–95 没有写入效果。r15 开始引入板级 `tlmm-offset`，但最初误填为触摸屏使用的 SOUTH `0x00d00000`；GPIO88/91 的真实写入触发 watchdog 复位，说明选中了错误 tile。
- r16 的 `cs35l41=2` 诊断分支一度放在 TLMM 映射之前，`far=0x58000`（GPIO88 × 0x1000）证明它读取了空基址；已把诊断分支移到映射之后并保留 panic 日志作为回归证据。r19 对已知属于 SOUTH tile 的 GPIO54 执行同样的保存/拉低/恢复成功，回读 `cfg=0x200`，证明 HAKIOS 的 TLMM 写入路径本身正确。
- 根据 Linux 6.8 的 `pinctrl-sm8150.c` 与 `sm8150.dtsi`，SM8150 TLMM 分为 WEST `0x03100000`、EAST `0x03500000`、NORTH `0x03900000`、SOUTH `0x03d00000`。GPIO88–97 属于 NORTH，GPIO54–56/117 属于 SOUTH。r21 已把 M1971 功放的 `tlmm-offset` 改为相对窗口基址 `0x03000000` 的 `0x00900000`，板级生成结果确认 `.tlmm_offset = 0x900000`。
- r21 的 GPIO 单脚、复位和完整探测诊断已由后续 r22/r23/r10 结果取代。CS35L41 当前通过 GENI SPI 识别 2/2。CS48L32 的标准 reset、active-high 诊断和 data-swap 诊断均未读到非零寄存器值。

阶段 5 CS35L41 资产哈希：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `mach.development.bcm2837.cs35l41-r1` | `7560e360190dd1f9b326a488e903e0a4cf4becc5adfea98bbd3005973587bbb7` | 19,594,704 字节；真机触发 double-base panic 的内核 |
| `mach.development.bcm2837.cs35l41-r2` | `187c5921fdd6539265d97979b4ea6d5458a0240746877d333d4ac751b3a1582c` | 19,594,704 字节；修复基址但误选 QUP1 SE2，真机挂起 |
| `mach.development.bcm2837.cs35l41-r3` | `f38cdd4dc82c795ebf7c083b91ec0cff29d170d229e8f6401b40a98102c1dad5` | 19,594,704 字节；改为 QUP1 SE0 |
| `mach.development.bcm2837.cs35l41-r5` | `31166219125065debeb1edeb40e4c7942b14a15dc5965f7250f19ca1b860fa9a` | 19,594,760 字节；GENI 8-bit 字长修正 |
| `mach.development.bcm2837.cs35l41-r10` | `b2f40cc3ce1f0a782a8f7b25271170690c78f410d7bb696097c3e0def7d9885e` | 19,611,336 字节；RPMh `smpa4` 上电 |
| `mach.development.bcm2837.cs35l41-r21` | `a229d29f6204e06a6078be6c819aad94fad6a32b4728175a76cdb8f544346ecb` | 19,611,432 字节；NORTH tile `0x900000`，待物理重启后复测 |
| `run-payload-stage5-speaker-cs35l41-kernel-pin88.bin` | `4aa134e5d49f55b75ae07319f7384fa1a2cce270ee005c002a371946f821436c` | 28,008,272 字节；r21，`cs35l41=3 cs35l41_pin=88` |
| `run-payload-stage5-speaker-cs35l41-kernel-pins.bin` | `ea321828af2a00fca182cc2765259d5c736afc102d06562bdc4154ccff7f9c3c` | 28,008,256 字节；r21，`cs35l41=2` 引脚/复位检查 |
| `run-payload-stage5-speaker-cs35l41-kernel.bin` | `26d3d8f6d22d59331eafd25a26f4787460140a46538ca563c3e2829ee9af0ef4` | 28,008,912 字节；r10，`cs35l41=1`，GENI SPI 识别 2/2 |
| `m1971-board.txt` | `37ca47201939cc95b87625d014ebc7d5b541b3421fec81c221ea24b56b1c8936` | 3,593 字节，含 SOUTH tile codec 和 NORTH tile 功放板级数据 |
| `stage5-speaker-cs35l41-r1-panic.log` | `688753c3c58aede769be7ca66f94261d8f34893458322986856670b45275f884` | 32,035 字节；保留 double-base 失败现场 |
| `stage5-speaker-cs35l41-r10-live.log` | `d28e9415a1ec507bf697311d446c295a5569defc3909f95d40aafcbc628307a8` | 58,995 字节；CS35L41 两颗芯片 GENI SPI 识别成功 |
| `stage5-speaker-cs35l41-r12-live.log` | `31359050fe276c1301598dd94a3d50f33aa12d09311dac9971bd827581b7e06e` | 厂商 boot-ready 等待后状态仍为 0 |
| `stage5-speaker-cs35l41-r14-live.log` | `0936be318617594ed61c79380a9e2f3a96beed2f21395c8c19d5d3e6942a1edd` | MMIO 同步后仍使用错误 TLMM 基址 |
| `stage5-speaker-cs35l41-r15-look-live.log` | `ba878925642e7c6b72c503a0a4709f7ff34740d2158efeff96572945a6600bc8` | 只读映射正常 |
| `stage5-speaker-cs35l41-r16-pins-live.log` | `2aa3ad697a6a0821de14102665e6614e051a7a759a53f8f74687ae702f2ac81e` | 空 TLMM 基址 panic 现场，`far=0x58000` |
| `stage5-speaker-cs35l41-r19-gpio54-live.log` | `a7b94b8e6c850d8672eec89c0602392c43149bda0705d7d4dd7a76a7f05b96f0` | SOUTH tile GPIO54 写入成功，`cfg=0x200` |

### 阶段 5 音频最新复核

ROM RADIO-m1971-20191109205424.zip 已解包检查。overlay 8 启用 spi@88c000 的 CS0 codec 子设备，设置 CS48L32 reset GPIO143 active-low、interrupt GPIO123、SPI mode 0 和 20 MHz 上限。它将 VDD_A、VDD_IO1、VDD1_CP 接到 PM8150 S4 1.8 V，并定义 VDD_D 为 boot-on/always-on 的 1.2 V fixed regulator。ROM 的 audio_cs48l32.ko 与此前提取件 SHA-256 相同。ROM 的 audio_tacna_mfd.ko 二进制哈希不同，但 cs48l32_init_spi_regmap 反汇编相同，仍使用 32-bit register address、32-bit padding、32-bit value。

r14/r15 接入 ROM 的 20 ms reset delay、寄存器 0x90 写 0 和 SPI mode 0。r23 反汇编 ROM Tacna wait path 后修正 boot 逻辑，移除先前错误的 0xa8 写入和 0x18010 BOOT_DONE 轮询，改为只读 boot status 0xa8 与 error status 0x18014。r23 真机读到 boot status 0、error status 0x8，GPIO SPI 仍读出 DEVID 0x48a32、REVID 0xa0、OTP 0x2。r15 将 SPI_TRANS_CFG 清除位修为 bit 1，r16 将 RX watermark 改为 fifo_depth - 3，r17 以 400 kHz 测试，r18 反转 GENI CS 输出，r19 用 GPIO CS 配 GENI 数据/时钟，r20 测试 mux function 3，r21 交换 GPIO 数据线。这些运行在 boot error 后提前返回，未读取 GENI 的 DEVID。

新增资产哈希：ROM ZIP 869a5c36c14d91d55214acb149b4979b226411150c9e88a2821ad13e1e249639；ROM dtbo-8.dtb 4661d7f64a19a80d23b21f3bf35c940be6095d5ad7a34767e301ed6a03712828；ROM audio_cs48l32.ko a0bca08013a6233bb1be369286b2f449e6bdbc4b512b20abdee5e87e5bcd80a2；ROM QUP firmware 2ef68a6d776d607c2d9e4c9218c888454623e1d0f7dc491e0aa0d1d4b91a630d。r18 inverted-CS kernel 9f98c3c3cad923977f8a810cd304ec911ca3bc57590b770c6d1b4bd3d8ac0355，载荷 e5b91fb47f9abeb18bed9df651849b5d41ca9c94e0e962b5bca9cc24ad21d927，日志 9fe815f0522d2b459df5331ba84f3a5683b9ea948bc5f2fc31904ae9f220e239。

r19 GPIO-CS kernel ef2d28dfefa515d65f1b0dc5b05b3a051b00c1292f77cd4b0ec98ab77b4c1020，日志 9329772265d4bbeee775a87d37d5f700f588b4e1ddf7b03119ea20ff60cc8624。r20 mux3 kernel 48132a6fc7026f0f16182ba9e274ffde357fd89182a20fb304c1aebb9b394461，载荷 0ccaa67c439f2893bd8cd56c331b62646df00b315d2fd5e0e50dede021876270，日志 ca4b5d86f8a901e81195a0e0156d0f6c1c52ebc477a8c387ed361d138c94c2d0。r18 日志中的极性提示文字仍写成 cs48l32=3，实际载荷命令行为 cs48l32=4。
通用 GENI 修正的回归载荷 run-payload-stage5-speaker-cs35l41-kernel-r15.bin 在真机仍识别两颗 CS35L41，均为 DEVID 0x35a40、REVID 0xb0。载荷 SHA-256 fa52ae05aa78db057db091f2300f1438e6ab32b00d537229d495338a2d51bec1，日志 SHA-256 ea1e5daf2aab55a86393558c0c6da9c53e432085aa21755c3e83f70276ca4a9f。

- CS35L41 双功放已由 r10 真机载荷通过 QUP1 SE0 GENI SPI 识别，两个芯片均读回 `DEVID 0x35a40 / REVID 0xb0`。`stage5-speaker-cs35l41-r10-live.log` 显示每次读取完整，最后 `2 of 2 amplifiers identified via GENI SPI`，随后撤回 `smpa4` vote。
- 对照 OnePlus SM8150 和 XNU 的 GENI SPI 初始化后，`geni_spi.h` 使用 `SE_SPI_WORD_LEN = 8 - 4`、`SPI_TRANS_CFG` 清除 bit 1、RX watermark 为 `fifo_depth - 3`、RX RFR watermark 为 `fifo_depth - 2`，并在命令启动后预填 TX FIFO。GENI SPI 专项 8 个场景通过，r15 回归真机仍识别两颗 CS35L41。
- 新增 `codec-cs48l32` 和 `drivers/board/cs48l32.c`。板级数据为 QUP0 SE3 `0x88c000`、GCC `0x17004/0x17008/0x174d4`、vote bits 6/7/13、SOUTH tile `0xd00000`、SPI GPIO144–147、reset GPIO143、interrupt GPIO123。驱动只读寄存器，不加载 `cs48l32-dsp1-ctrl.wmfw` 或写 codec 调音值。
- ROM DTBO 与 vendor 模块确认 CS48 SPI 子设备为 CS0、SPI mode 0，SPI 上限 20 MHz，reset GPIO143 active-low，interrupt GPIO123，三路 1.8 V 供电来自 PM8150 S4，VDD_D 为常开 1.2 V。ROM audio_cs48l32.ko 与此前提取件哈希相同。ROM Tacna MFD 的整体文件哈希不同，不过 CS48 regmap 初始化反汇编一致，仍使用 32-bit 地址、32-bit padding 和 32-bit 值。
 - r15 曾加入错误的 BOOT_DONE 请求写入。r23 已按 ROM 驱动移除它，只读取 boot/error status。r23 真机 status 为 0/0x8，GPIO SPI fallback 仍匹配 CS48L32 ID。r16 对齐 XNU RX watermark，r17 降到 400 kHz，r18 反转 CS 输出极性，r19 改用 GPIO CS 配合 GENI 数据/时钟，r20 测试 function 3，r21 交换 GPIO 数据线。这些运行在 boot error 后提前返回，未读取 GENI 的 DEVID。正式板级 mux 保持 function 2。
- 早期 r5 记录将 `8 - 1 = 7` 当作 GENI SPI 正确 word-length 配置，该判断已由 SM8150 厂商驱动证伪，现源码和 r10 以后的内核均写 `8 - 4 = 4`。
- `tools/boards.py check`、97 项 `boards_test.py`、7 项 `bootargs_test.py` 和 `geni_spi_test` 8 个场景通过。完整 `workbench/run.sh` 仍退出非零，失败集中在已有的 tools/maintainers/darwin-tools、FocalTech 文案、MDT bounds 和 backlight expectations 测试；本次 `geni_spi_test` 已全部通过。

当前复核状态：2019 M1971 ROM 的 DTBO overlay 8 确认 CS48L32 使用 QUP0 SE3、CS0、GPIO143 reset、GPIO123 interrupt、mode 0、最高 20 MHz。VDD_D 是 always-on 1.2 V，其他三路供电为 PM8150 S4 1.8 V。ROM base DTB 和当前 live FDT 都把 GPIO144–147 归到 qup3。GENI 与 GPIO SPI mode 0 都能稳定读取 CS48L32 ID。历史频率、CS、数据线和 pinmux 测试在 boot error 后提前返回，未验证 GENI 的 ID 读取。新 level2 诊断确认 GENI 可读 ID。r23 当时的阻塞点为初始 boot status 0、error status `0x8`；后续 `boot-ack-r1` 已按原厂 `tacna_wait_for_boot` 读取 `MCU_CTRL1=0x6000` 并写 `0xA8=0x1` 恢复，见“阶段 5 CS48L32 boot 确认”。
UEFI fwread.c 会从手机分区里的 vendor、odm、modem、bluetooth、dsp 目录自动组装 FirmwarePack，r22 日志显示 86 个文件、23,972 KiB。电脑 D:\Download 中的 ZIP 不会被手机 UEFI 直接读取，安装到手机 vendor/firmware 或其他受支持分区的文件才会进入 FirmwarePack。board.dts 和 soc.dtsi 经 tools/boards.py data 编进 payload board 项，loader 交给 kernel；UEFI 收集固件文件不会自动生成每个外设的驱动配置。
live FDT 中的 qcom,cdc-mclk-clk-rate=0x927c00 出现在 disabled 的 Tavil/Pahu/AQT codec 节点，不属于 CS48L32 子节点，当前不把它当作 CS48 MCLK 设定。CS48 设备树声明的 sound-meizu clock 引用是 audio_ext_clk_lnbb 的 clock ID 2。

新增 `cs48l32=-1` 只读 MCLK 调查。真机没有切换时钟或 codec 寄存器，直接从 RPMh command DB 读到 `lnbclka2` 地址 `0x42f00`、资源类型 `4`（VRM）、数据长度 4，原始数据 `02 00 00 00`。ROM FDT 的 `audio_ext_clk_lnbb` 由 `qcom,rpmhclk` 提供，clock ID 2 对应 `lnbclka2`。RPMh VRM clock 的 enable word 位于资源地址 `+4`，现有驱动在 `0x42f04` 投票开关。RPMh 元数据没有确认时钟频率，因此不从它推导频率请求。
r21 在完整上电后交换 GPIO MISO/MOSI，也没有读出 ID，因此成功的 GPIO SPI 线序仍是 GPIO145 MOSI、GPIO144 MISO。transfer-look 日志显示 GENI command complete，`BOOT_STATUS` 返回 0，`ERROR_STATUS` 返回 `0x8`，QUP3 GPIO 配置回读为 `0x88`。GENI 在 boot error 后继续读取也确认 ID `0x48a32`、REVID `0xa0`、OTP `0x2`。原厂 `tacna_wait_for_boot` 在 DSP1 firmware 请求前检查 boot status 和 error bit 3，r23 当时阻塞于初始 boot；后续 `boot-ack-r1` 已按原厂流程恢复。反相 reset 诊断读到 boot status 0、error status 0，随后 GENI/GPIO 均不能识别 ID。标准低有效 reset 配置保留。function 1/3 的 pin mux 探测均未证明 GENI 可用，正式板级配置保留 2。

2019 ROM 的 audio_cs48l32.ko 与已有提取件完全相同。audio_tacna_mfd.ko 的整体 hash 不同，不过 CS48L32 SPI regmap 初始化代码反汇编相同。r18 log 的极性诊断文案写成 cs48l32=3，实际启动参数为 cs48l32=4。

阶段 5 音频当前资产哈希：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `mach.development.bcm2837.cs48l32-r12` | `4a0412d81f5e8a741449b215ec431ccb8c3633911851e539cd491584b250ca02` | 19,612,096 字节，Clang 20 构建通过，含 CS48L32 驱动和 GENI 修正 |
| `run-payload-stage5-codec-cs48l32-kernel.bin` | `51b5402769227c686947446efa58d1dd0c9d81b89a20ea432c0d4fab6af1ea5c` | 28,008,912 字节，r12，`cs48l32=1` |
| `run-payload-stage5-codec-cs48l32-kernel-reset-high.bin` | `160ef5d2e7ce8758ce3428b946a48f26996f289905e6a8046dc50f7aa005f66e` | 28,008,912 字节，r11，`cs48l32=3` 的另一复位极性诊断 |
| `mach.development.bcm2837.cs48l32-r10` | `3b4c8558dc862adc2553631c34a8d5396035ea8e94ff49fbdfa7132cbc762ba3` | 19,612,096 字节，CS35L41 GENI 成功的测试内核 |
| `run-payload-stage5-speaker-cs35l41-kernel.bin` | `26d3d8f6d22d59331eafd25a26f4787460140a46538ca563c3e2829ee9af0ef4` | 28,008,912 字节；r10，`cs35l41=1`，GENI SPI 识别 2/2 |
| `m1971-board.txt` | `37ca47201939cc95b87625d014ebc7d5b541b3421fec81c221ea24b56b1c8936` | 3,593 字节，包含两个音频器件的板级信息 |
| `stage5-speaker-cs35l41-r10-live.log` | `d28e9415a1ec507bf697311d446c295a5569defc3909f95d40aafcbc628307a8` | 58,995 字节；CS35L41 两颗芯片 GENI SPI 识别成功 |
| `stage5-codec-cs48l32-r11-live.log` | `674542ce54fcf56b2cce794321fe90f1651d7b7b835e50ed1ad352e523d2de09` | 55,331 字节，标准复位极性的 CS48 探测，寄存器读回 0 |
| `stage5-codec-cs48l32-r11-reset-high-live.log` | `eecebfcd85880a9e77aaaf9d1d02659b72a31256fb93c1e48d9c6236f5210794` | 53,934 字节，反相复位极性的 CS48 探测，寄存器读回 0 |
| `kernel-cs48l32-r12-build.log` | `cef82673b94ad8f18d77fc38b7b2911cb3e77c8ceb304c4ac17faebf48869330` | 72,130 字节，最终 r12 构建日志 |
| `mach.development.bcm2837.cs48l32-r18` | `9f98c3c3cad923977f8a810cd304ec911ca3bc57590b770c6d1b4bd3d8ac0355` | 19,612,432 字节，反转 GENI CS 输出诊断 |
| `run-payload-stage5-codec-cs48l32-cs-inverted-r18.bin` | `e5b91fb47f9abeb18bed9df651849b5d41ca9c94e0e962b5bca9cc24ad21d927` | 28,009,248 字节，`cs48l32=4` |
| `stage5-codec-cs48l32-r18-cs-inverted-live.log` | `9fe815f0522d2b459df5331ba84f3a5683b9ea948bc5f2fc31904ae9f220e239` | 反转 GENI CS 输出后仍未识别 codec |
| `mach.development.bcm2837.cs48l32-r19` | `ef2d28dfefa515d65f1b0dc5b05b3a051b00c1292f77cd4b0ec98ab77b4c1020` | 19,612,528 字节，GPIO CS 配 GENI 数据/时钟诊断 |
| `stage5-codec-cs48l32-r19-gpio-cs-live.log` | `9329772265d4bbeee775a87d37d5f700f588b4e1ddf7b03119ea20ff60cc8624` | GENI 无响应，GPIO SPI fallback 识别成功 |
| `mach.development.bcm2837.cs48l32-r20-mux3` | `48132a6fc7026f0f16182ba9e274ffde357fd89182a20fb304c1aebb9b394461` | 19,612,528 字节，QUP3 pin function 3 诊断内核 |
| `run-payload-stage5-codec-cs48l32-gpio-cs-r20-mux3.bin` | `0ccaa67c439f2893bd8cd56c331b62646df00b315d2fd5e0e50dede021876270` | 28,009,344 字节，r20 GPIO CS 诊断载荷 |
| `stage5-codec-cs48l32-r20-mux3-live.log` | `ca4b5d86f8a901e81195a0e0156d0f6c1c52ebc477a8c387ed361d138c94c2d0` | GENI RX FIFO 空，未识别 codec |
| `run-payload-stage5-codec-cs48l32-swap-r19.bin` | `f6d62b8bcd268a0a0ac560eba3083457314c10e6923a8b16248750175876839f` | 28,009,344 字节，完整上电后 GPIO MISO/MOSI 交换诊断 |
| `stage5-codec-cs48l32-r21-swap-live.log` | `dcdf0152c432b22efb4fc6477453644bafcf294f722bcedbdbb96a8428164cd8` | 交换 GPIO data 线后未识别 codec，原 GPIO 顺序正确 |
| `mach.development.bcm2837.cs48l32-r22` | `ef2d28dfefa515d65f1b0dc5b05b3a051b00c1292f77cd4b0ec98ab77b4c1020` | 19,612,528 字节，正式 board function 2 |
| `run-payload-stage5-codec-cs48l32-kernel-r22.bin` | `fe89b232cb45c81390cb764801c7a8580034f8dbf5c04d70d688f44f34dfd476` | 28,009,344 字节，`cs48l32=1` |
| `stage5-codec-cs48l32-r22-live.log` | `f6b4a99f0170e750f2e3dd3d87670541f0c1508cfae76462e05232cde5baf1d6` | r22 真机复测，GPIO SPI 回退识别成功 |
| `mach.development.bcm2837.cs48l32-r23` | `0a7ff812254f47c3ced6094b8609a14d56f1be6085728ce111337124a1a5ce46` | 19,612,488 字节，移除错误 boot-status write 与 MCU boot poll |
| `run-payload-stage5-codec-cs48l32-kernel-r23.bin` | `efeaaf94c6d0ccb78a01275ad0504bb7a2eac1a13324fd5cfc0f1fcbdad4fa82` | 28,009,312 字节，`cs48l32=1` |
| `stage5-codec-cs48l32-r23-live.log` | `48b01da66e3f4ed8cb86c53b1f1a52daa91c104c316c280467bbec93a1033c55` | boot status 0、error status 0x8，GPIO SPI ID match |
| `mach.development.bcm2837.cs48l32-mclk-look` | `b690c2eb28141988ab9445a4629c645b1c8d5f29a9e1d450684db40a1020633f` | 19,612,488 字节，新增 RPMh `lnbclka2` 只读诊断 |
| `run-payload-stage5-codec-cs48l32-kernel-look.bin` | `b59900a1fe2ba3355056d6a5968545be96a674212ed0053472a4a726c6d1b73d` | 28,009,312 字节，`cs48l32=-1 loader_return_after=90` |
| `stage5-codec-cs48l32-mclk-look-live.log` | `22de20d530998f49cfe905398171d96a92cf7b084c637d1c0b338759eae6a3c4` | 真机只读结果，`lnbclka2` 原始数据为 `02 00 00 00` |
| `kernel-cs48l32-mclk-look-build.log` | `b3094730f8df70f3368eadb1b2041bc4b7d44c27f58a974abf1a277f4dff4136` | 72,718 字节，新增诊断构建日志 |
| `mach.development.bcm2837.cs48l32-transfer-look` | `f66e864598848d23b37594137774df5b7e565b4731fedad94737e764059f7806` | 19,612,576 字节，新增 GENI RX transaction、IRQ、FIFO、水位和 pinmux 只读日志 |
| `run-payload-stage5-codec-cs48l32-kernel-transfer-look.bin` | `8b1db0a57b76e1f6a2659623b588f17f393d2452f1596b290fd27a0115dd759c` | 28,009,408 字节，`cs48l32=1 cs48l32_transfer_look=1 loader_return_after=90` |
| `kernel-stage5-cs48l32-transfer-look-build.log` | `cadc8d3e6031dd204febf681416aa61dbf94faf7fa65536c1b7708bbbcc2d7ae` | 72,080 字节，`cs48l32.o` 重新编译并链接成功 |
| `stage5-codec-cs48l32-transfer-look-live.log` | `885ce2ffafe816e65c04a8ae0cf187eecbf1f4f0eaf63c677948d37e8640a340` | 205,255 字节，真机日志，包含 38 项检查通过和 UEFI 自动返回 |
| `mach.development.bcm2837.cs48l32-geni-id-look` | `70457d56d2473209ab54064848fffbc77b8b520a782be5d7d1efee710d396deb` | 19,612,608 字节，GENI SPI 状态寄存器读值和 boot error 后 ID 检查 |
| `run-payload-stage5-codec-cs48l32-kernel-geni-id-look.bin` | `304940abe7918e003949bf5f3750728d744b59de5eb0e1cd9df1dc719b072969` | 28,009,440 字节，`cs48l32=1 cs48l32_transfer_look=2 loader_return_after=90` |
| `kernel-stage5-cs48l32-geni-id-look-build.log` | `618e9a4d2be917c9eb9d29db73cc10c377676bb073ab205f82c146745d25880d` | 72,057 字节，`cs48l32.o` 重编译和链接成功 |
| `stage5-codec-cs48l32-geni-id-look-live.log` | `3ee8fd04bfa63d7e36c39a91e20838a48e28e365f8fb80fd7cdae214db75ef41` | 212,682 字节，GENI 直接读出 ID，38 项检查通过后返回 UEFI |
| `run-payload-stage5-codec-cs48l32-kernel-reset-high-geni-id-look.bin` | `48b3504a4d35ff7638caf89bf6571e38b4f0a649257bd339992e7f79b762cb7d` | 28,009,440 字节，`cs48l32=3 cs48l32_transfer_look=2 loader_return_after=90` |
| `stage5-codec-cs48l32-reset-high-geni-id-look-live.log` | `0ca382187ca374919f6f5a38cea164151dcf3921127604cbde867943ba61f11b` | 86,009 字节，反相 reset 未识别芯片 ID，38 项检查通过 |

阶段 5 DDR/RPMh 资产哈希：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `mach.development.bcm2837.ddr-r1` | `e508881b77e5bc33651c470342aaa623030f7be81ffae2e88890be8e1a301d67` | 19,612,488 字节，`ddr-rpmh` 只读枚举和带宽投票内核 |
| `run-payload-stage5-ddr-look-r1.bin` | `4b630500926d935fd96bc3a7b0f4ef19494d221d8e3a3afce5cffbbe0e4873ae` | 28,009,296 字节，`ddr=1` 只读 BCM/TCS 调查载荷 |
| `stage5-ddr-look-r1-live.log` | `875e5bfd383bebdcce919fa95a0b43bf378de66d67afeefbb7ab80e3fe5edc98` | BCM MC/SH/MM/SN/CO/ACV/ALC/NU 枚举和 active slot 0 记录 |
| `run-payload-stage5-ddr-vote-r1.bin` | `63ceb961db1bf3c27c3ac2959510a5f1ee5352d121f0388b100d4da6d3ddf022` | 28,009,296 字节，`ddr=2 cpufreq=1` 真机投票载荷 |
| `stage5-ddr-vote-r1-live.log` | `aac81196ebfc6c4a3635fc798ca36f84d4d5af25e2e943d5517390e00d1bb3d5` | MC0/SH0 `16383` 投票成功，退出时恢复 Loader 的 `1024` |
| `kernel-ddr-r1-build.log` | `0b818c41f84a1cfbd95499746c055322dbee6af3a37627bd92445027ede5f5c8` | 72,085 字节，DDR r1 构建日志 |

阶段 6 Wi-Fi 固件检查资产哈希：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `mach.development.bcm2837.stage6-wifi-firmware-look` | `78c91e0670983e4ffcf6be0c7d691bba722a28eb7a76b2acee72f97b76994633` | 19,612,488 字节，FirmwarePack 只读清单内核 |
| `run-payload-stage6-wifi-firmware-look-kernel.bin` | `2c5bb22129c8d1ed1c68a51629f28e2ea08a93c3b12a628f3693de30e9dee323` | 28,009,312 字节，`wifi_firmware_look=1` 真机载荷 |
| `stage6-wifi-firmware-look-live.log` | `f101cb8bae8b679b16bf3c0dc37398b91b24a1a2cc09586df8ed939408a88cf0` | 187,106 字节，86 项 FirmwarePack 和 Wi-Fi 文件匹配结果 |
| `kernel-stage6-wifi-firmware-look-build.log` | `6dabdd1b84bf8406b586153f5fd2a388eb4c2fcbbe4ef71680b36af6f6109b73` | 72,715 字节，内核构建日志 |
| `work/m1971-modem-live.img` | `a0c97d2219ee3d964fd45223ad28b7d87fc2926ac0df9b4b451f7a910b9c5986` | 188,743,680 字节，UEFI ADB 只读导出的 modem 分区，用于核对原始文件名 |
| `work/radio-m1971-2019/qca_cld3_wlan.ko` | `2889f63118211939b44b49a3bcb19d1289e2200be14430b21b673a095dd2759f` | 13,235,942 字节，原厂 Qualcomm CLD WLAN 模块。符号表含 ICNSS 注册、SNOC HIF 和 PCI CE helper |

阶段 5 ADSP 资产哈希：

内核：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `mach.development.bcm2837.adsp-step1` | `86629b7634afa9e8b1f428466a1fb029e12b135ba04d4956b1eeaba3cf4de44f` | 19,594,376 字节，APCS 修复 |
| `mach.development.bcm2837.adsp-step5` | `86dae85de122b4e8c89e1eb908bd402609a5d3e91497ce89f1f3762031e3090b` | 19,594,376 字节，未对齐分段写入修复 |
| `mach.development.bcm2837.adsp-step8` | `3ec4c70e8ccd247a4812178be002aa290393d706e8250ce3bbcd55aa379f87c1` | 19,594,416 字节，GLINK 479 队列修复和最终内核 |

载荷：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `run-payload-stage5-adsp-survey-kernel.bin` | `9d578556c5569560010655ca9f26c3ce336a15b567dc2f0d7d86b34a50903375` | 27,991,200 字节，step 1 |
| `run-payload-stage5-adsp-step2-kernel.bin` | `1e62e0bf907eead60ebe6d71dedbb06658fab74c0b5745c2ca39f86b0870992a` | step 2 |
| `run-payload-stage5-adsp-step3-kernel.bin` | `64c84b95e21dad31d2351b748964d3807a2d1248b92bd15daedc2ec8a0ea592a` | step 3 |
| `run-payload-stage5-adsp-step4-kernel.bin` | `f58f18926c8e052e818d1e9a2b5d0ef56a7980ca21a69322ee591e2841805d70` | step 4 |
| `run-payload-stage5-adsp-step5-kernel.bin` | `a4789ba72d5e9b40130d51a7f10d57d7702cc513bdc36a8792868939a0dc7818` | step 5，step5 内核 |
| `run-payload-stage5-adsp-step6-kernel.bin` | `46b2d0a3802735780769872205eaf91f1fcd479a25e0e54d03d0726293c26347` | step 6，step5 内核 |
| `run-payload-stage5-adsp-step7-kernel.bin` | `b8ce37510a34b76a6c4c82625874f07f9545c1b316f8920a98d152341f2a29a4` | step 7，step5 内核 |
| `run-payload-stage5-adsp-step8-kernel.bin` | `673e7d04efb6d0aeb1aa4baa18724a104d1978dbad3fb46589a305264fff3016` | 27,991,232 字节，step 8，step8 内核 |
| `run-payload-stage5-adsp-step9-kernel.bin` | `a61a408ac2b63f24e1abf29aa5b19477d9fb5170991264ab3834b9c6b12ea384` | step 9，step8 内核 |
| `run-payload-stage5-adsp-step10-kernel.bin` | `342136fed459ce8ca8eb17bae706dc07aa1c5f7dbf6c221f82cd955d1425d835` | step 10，step8 内核 |
| `run-payload-stage5-adsp-step11-kernel.bin` | `e3097cad13648556267ed8b7c9c685625a2bce031d2577512a4689ff35d658fa` | step 11，step8 内核 |
| `run-payload-stage5-adsp-persistent-kernel.bin` | `4a5132d6dfa56864d6139e24b28126bb155df8c3e1d22b60ee27a97056fb453c` | 27,991,232 字节，`adsp=1 battmgr=0` 常驻 |
| `run-payload-stage5-adsp-persistent-battmgr2-kernel.bin` | `7150935da14d0e30a93267bbd94f4e417bf18c931562028839650bb4325309ea` | 27,991,232 字节，`adsp=1 battmgr=2` 对照 |

日志：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `stage5-adsp-step1-live.log` | `db52a0650925fac6ea1e9ab2be4b217e1e6b0ea9f88ebcc75267a2d5f007fd0b` | step 1 成功 |
| `stage5-adsp-step1-ipcc-hang.log` | `254b6b042161e857c86cd15c9765abb997a677c3ce59f4823c94368a4401c13c` | qcom-ipcc 基址错误对照 |
| `stage5-adsp-step2-live.log` | `aae6db7a751599d4a7a806e93fe375c9701ca0ff99273c172b642cac94286df4` | step 2 成功 |
| `stage5-adsp-step3-live.log` | `b055b3d711847c6c35106751f9864db8c7f24c85f205fd623162fe19e5d50b8b` | step 3 成功 |
| `stage5-adsp-step4-live.log` | `88e2f9a201c95c6d942c0141f2dc6e2b8eb494700cd96b3d8efc06787632050e` | step 4 成功 |
| `stage5-adsp-step5-align-fail.log` | `ee06327e13c1f5bf7cb541421d9c784a2315043d1655c8d098578dc20627e230` | segment 12 对齐失败对照 |
| `stage5-adsp-step5-live.log` | `a572ae42c1f0e35f654824eba6d78c137447a90b843c7378fb11bca88d732606` | step 5 成功 |
| `stage5-adsp-step6-live.log` | `99c5dacdbed89d93ca8d3118b1054c3da3293fe6078ab4c19072feea96365fe1` | step 6 成功 |
| `stage5-adsp-step7-live.log` | `de145d58327389c71b8023bce8775066c42b2c0c98fa21d3659acb81bb855446` | step 7 成功 |
| `stage5-adsp-step8-no-apqueue-fail.log` | `be189b3a448707af6070ff995b75cfdd914f2ab6005370a59b7c4c7fb8dd127e` | item 479 缺失失败对照 |
| `stage5-adsp-step8-live.log` | `ca712f78970c1de213043c9f51c5bd43abb3e7d3b3a2c5680431797233667a8c` | step 8 成功 |
| `stage5-adsp-step9-live.log` | `216a2d261cb7ec1519a1097b7f6f5160ce3da4c98964e14490397bb4b31f9efd` | step 9 成功 |
| `stage5-adsp-step10-live.log` | `c62bfcc63c1fa5e99cd5e9fa932ec26b87cc57d7aa64f6f043db39bb769c0e72` | step 10 成功 |
| `stage5-adsp-step11-live.log` | `c2ec9fbdeb3715234dafbc58fcd4abd2de517eb8635770cae75e3622abb04c10` | step 11 成功 |
| `stage5-adsp-persistent-live.log` | `5b93a3d0f6f03d7f92c25a64a2af27a4f7de99a386a0d9805106d57f87cd1164` | 41,683 字节，`adsp=1 battmgr=0` 常驻 |
| `stage5-adsp-persistent-battmgr2-live.log` | `a6e75600267d59bab8ff10a3921db88dfe448b9fe6f4af5a6d1057ff62661941` | 52,416 字节，`battmgr=2` 对照，无 PMIC_RTR_ADSP_APPS |
| `stage5-adsp-persistent-stop.log` | `0d21729124b2b3a2985414aa5db72f479c8c176aaf796cad19cfa4c32918c567` | 90,250 字节，常驻模式退出与关闭 DSP |
| `m1971-board.txt` | `37ca47201939cc95b87625d014ebc7d5b541b3421fec81c221ea24b56b1c8936` | 3,593 字节，含 SOUTH tile codec 和 NORTH tile 功放板级数据 |

### 阶段 5 CS48L32 boot 确认（GENI SPI）

r23 真机日志中，CS48L32 在标准低有效复位下读到 `boot status=0`、`error status=0x8`，旧驱动因此拒绝继续初始化。复核原厂 `audio_tacna_mfd.ko` 的 `tacna_wait_for_boot` 反汇编后确认，原厂在读到 `error status` 的 bit3（`0x8`）时，会读取 `MCU_CTRL1`（`0x804`）；在 `error status` 的 bit8（`0x100`）未置位的情况下，向 `boot status`（`0xA8`）写 bit0=1 确认启动，然后继续读取设备 ID。当前 [cs48l32.c](C:/Users/AIMISS/Documents/Codex/2026-12-21/new-chat/kernel source checkout/drivers/board/cs48l32.c) 已实现这条路径，包含读取 `MCU_CTRL1`、写 `0xA8` 确认和重新读取 boot/error 状态。

使用最终内核 `mach.development.bcm2837.cs35l41-sound-r3` 运行 `cs48l32=1` 的真机结果：

- `cs48l32: MCLK: RPMh lnbclka2 (0x42f04) vote enabled at 1`
- `cs48l32: raw read register 0x18014` 返回 `0x08`；`raw read register 0x804` 返回 `0x6000`
- `cs48l32: raw write register 0xa8 = 0x1`
- `cs48l32: boot status 0 acknowledged after MCU_CTRL1 0x6000: status 0x1, error 0x8`
- `cs48l32: codec DEVID 0x48a32 (CS48L32), REVID 0xa0, OTP revision 0x2: match`
- `cs48l32: probe finished: codec identified via GENI SPI; restoring pins and clocks`
- `cs48l32: MCLK: RPMh lnbclka2 (0x42f04) vote withdrawn` 和 `smpa4 vote withdrawn`

这证明 `error status 0x8` 是可恢复的初始 boot 状态，CS48L32 的复位、MCLK vote、GENI SPI 和 ID 读取均已通过，不再阻塞 DSP1/麦克风路径。下一步是加载 `cs48l32-dsp1-ctrl.wmfw`，并实现 CS48L32 的 ASP/TDM 采音和播放配置；当前 HAKIOS 驱动尚未执行 DSP1 固件加载和 codec 调音。

CS48L32 boot 确认资产哈希：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `run-payload-stage5-codec-cs48l32-kernel-boot-ack-r1.bin` | `b1d745666cade7af2af96b98118348b6fdd4f7fb2df5da5960bc57d40d3611e6` | 28,027,600 字节；`cs48l32=1`，current kernel |
| `stage5-codec-cs48l32-boot-ack-r1-live.log` | `69408c07a347295cf6f166ee8d587639425e3f30e3aeb2011e92320162e6f036` | 44,883 字节；boot status 0x1、error 0x8、GENI SPI ID match |

### 阶段 5 CS48L32 DSP1 固件加载与核心启动

本阶段只参考 `local vendor-audio analysis/lib/modules/audio_cs48l32.ko`、`audio_tacna_mfd.ko` 和上游 Cirrus/WM_ADSP 接口语义，不引用 Unixnu/R175 代码。

#### FirmwarePack 与固件格式

- `local evidence archive/firmware-audio.txt` 在既有固件匹配项后加入 `cs35l41*` 和 `cs48l32*`。真机 Loader 组装结果从 86 个文件增加到 96 个文件、24,672 KiB。
- 内核通过 `darwin_adsp_fw_file()` 从 Loader FirmwarePack 读取 `cs48l32-dsp1-ctrl.wmfw`，文件为 593,248 字节，magic `WMFW`。
- 复核原厂 `cs48l32_dsp1_regions[]`：Halo packed XM/YM 的寄存器基址为 `0x02000000` / `0x02c00000`，分别按 3 字节/DSP 字推进；PM_PACKED 基址 `0x03800000`，按 5 字节/字推进。未打包 XM 读取窗口为 `0x02800000`，DSP1 控制窗口 `0x02b80000`，sysinfo 窗口 `0x025e0000`。
- WMFW 头为 40 字节，core=4（Halo）、version=3，声明 XM 187,640 字、YM 64,788 字、PM 7,636 字。文件共 18 个可写入内存区段，合计 587,132 字节。
- 原厂 `cs48l32_dsp1_sram_ext_regs` 有 39 个 `0x170xx` 扩展寄存器；`cs48l32_dsp1_sram_power_regs` 为 `0x1700c/0x17070/0x17094`。上电时先向 39 个扩展寄存器写 `3`，再向 3 个电源寄存器依次写 `1 → 1 µs → 3 → 1 µs`；退出时按相反类别写 `0`。

#### 代码修改

1. 修改 `drivers/board/cs48l32.c`：
   - 增加 Halo packed XM/YM/PM 区域地址映射、WMFW 头/区段两遍校验和原厂单字写入路径。校验先于任何 DSP 内存写入，区段越过声明内存范围时拒绝加载。
   - 增加 CS48L32 DSP1 SRAM 上电/掉电序列，以及 `cs48l32_read_dsp_header()` 从未打包 XM 窗口读回 10 个 big-endian 头字。
   - 增加 `cs48l32_dsp=1`（只加载、读回固件头，不启动核心）和 `cs48l32_dsp=2`（再启动核心、等待 100 ms、读取状态和 scratch、然后 core off + soft reset）。
   - 固件下载前把 GENI SPI 从 400 kHz 切到 9.6 MHz（source 19.2 MHz / divider 2，低于原厂 20 MHz 上限），下载完成后完整交出引脚、时钟和 VA vote。
2. 修改 `drivers/board/geni_spi.h`：
   - `geni_drain()` 把 `RX_FIFO_STATUS` 的字数上限封顶到实际 `fifo_depth`，避免错误状态把 12 字节传输拖入数百万次 MMIO 读取。
   - 每个 DSP 固件原始字最多重试 3 次，并输出大块写入进度。
3. 修改 `local evidence archive/make_staged_payload.py`：增加 `--cs48l32-dsp 0/1/2` 和对应载荷命名。
4. 更新 `Documentation/boot-args.md`，生成记录包含 `cs48l32_dsp`。

#### 真机验证

- `cs48l32_dsp=1` 在 9.6 MHz 下写入全部 18 个区段，日志以 `DSP1 firmware loaded: 18 regions, 587132 bytes` 结束。随后读回：

      cs48l32: DSP1 unpacked header: 00040000 00030000 0000003e 0013f003 00060602 0000005c 00000038 00002d00 0000000e 00000001
      cs48l32: DSP1 firmware id 0x13f003 version 0x60602, XM 0x5c/0x38 YM 0x2d00/0xe, 1 algorithms
      cs48l32: DSP1 after load: status 0, core 0, reset 0, scratch 0 0 0 0

- `cs48l32_dsp=2` 保持同一加载结果，随后出现：

      cs48l32: DSP1 after core start: status 0, core 0x1, reset 0, scratch 0x19c 0 0x19c 0
      cs48l32: DSP1 after core stop: status 0, core 0, reset 0, scratch 0 0 0 0

  核心启动位、scratch 和复位后的清零均发生变化，证明固件不是静态写入，而是已被 DSP1 取指并执行。当前诊断模式仍会在结束时撤回 MCLK/VA 并恢复引脚；下一步将把这条路径改为音频服务常驻持有，并继续接 ASP/TDM 采音。

资产哈希：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `mach.development.bcm2837.cs48l32-fw-r1` | `d4a769b03f20b3ae56b14a010f6a744be3bda90675e9473e395ce45cbb15b37f` | 19,630,984 字节；FirmwarePack 只读检查内核 |
| `run-payload-stage5-codec-cs48l32-kernel-fw-look-pack-r1.bin` | `e17b39f55439bf760c4fe072ef5d15d09da60fec0e5cb1f5586d883411fe7e74` | 28,027,856 字节；96 文件音频 FirmwarePack 检查载荷 |
| `stage5-codec-cs48l32-fw-look-pack-r1-live.log` | `d82554ad0c64ad7128ae4df41a016debdff1af60c6b760ae0630a43481249f7e` | 43,976 字节；确认 96 文件与各个 Cirrus 固件尺寸 |
| `kernel-cs48l32-fw-r1-build.log` | `638353fcbba20280477adb9f9fc21d17e4af8ee32d79b1582e7839fcc84f615a` | 72,057 字节 |
| `mach.development.bcm2837.cs48l32-dsp-r4` | `085f6173b530752990cf73d0774f507920622a8612df9bd213d3321e007c3be6` | 19,647,576 字节；最终 DSP1 加载/启动诊断内核 |
| `run-payload-stage5-codec-cs48l32-kernel-dsp2-kernel-dsp2-r4.bin` | `52f7bc723300424a50363f2ad2e4dd2507e1197e4dce1d98b5e44e8da8204c10` | 28,044,448 字节；`cs48l32=1 cs48l32_dsp=2` |
| `stage5-codec-cs48l32-dsp2-r4-live.log` | `dbb1c26748acaecbdd47cca84e462f5dab966456fa9ef7162fc193b573604287` | 45,482 字节；587,132 字节加载、固件头、core start 与复位 |
| `kernel-cs48l32-dsp-r4-build.log` | `29e10d1612d7f78b14b82769e7af0f4956a7ffde7934a64638ffa1018b268275` | 最终内核构建日志 |
| `drivers/board/cs48l32.c` | `a5ea520d0ab03dfed9b9d37776df9be2d49ae1247c2caf173555aaba2728d7b2` | 41,176 字节；DSP1 校验、加载、SRAM 上电与核心诊断 |
| `drivers/board/geni_spi.h` | `e7726102e7610f270fff61635fcdf05ca5790a9aa2663baee645309e89335754` | 9,595 字节；RX FIFO 深度封顶修复 |
| `local evidence archive/firmware-audio.txt` | `ef800ae4f9a1da454b7c5b553574265b350248615210b1be8e551a1df0fcc4eb` | 97 字节；音频固件匹配清单 |
| `Documentation/boot-args.md` | `c9c3921ff4a8d1d7547c07035bfe2c0112d19c012ebf04ff8619c0bc5c4a594d` | 62,550 字节；已生成 `cs48l32_dsp` 条目 |


### 阶段 5 CS48L32 麦克风采集（IN1L -> ASP1 -> TERT_MI2S_TX -> AFE/ASM）

本阶段只参考原厂 ROM 的 `audio_cs48l32.ko`、`audio_tacna_mfd.ko`、`audio_machine_msmnile.ko`、原厂 `mixer_paths_meizu.xml` 以及上游 Linux `q6asm` / Cirrus CS48L32 驱动源码，不引用 Unixnu/R175 代码。固件 `cs48l32-dsp1-ctrl.wmfw` 仍由 UEFI/Loader 从手机本机分区自动组装进 FirmwarePack，打包诊断载荷时必须带 `--firmware firmware-audio.txt`（该清单在默认模式上增加了 `cs35l41*` 和 `cs48l32*`），漏传会导致固件未进入 FirmwarePack。

#### 数据链路

1. CS48L32 供电与 MCLK：PM8150 S4（`smpa4`）1.8 V、RPMh `lnbclka2`（`0x42f04`）19.2 MHz、QUP0 SE3（`0x88c000`）GENI SPI。启动后写寄存器 `0x90 = 0` 设 SPI mode 0，初始 `boot status=0`、`error status=0x8` 时按原厂读取 `MCU_CTRL1=0x6000` 并写 `0xA8=1` 确认启动。
2. 时钟：写 `CLOCK32K (0x1400) = 0x42`（内部 32 kHz 从 MCLK1 派生并开启）；FLL1 输入 19.2 MHz、输出 **49.152 MHz**（`fll2_mask=0xf04303ff`、`fll2_value=0x80410005`、CONTROL3 `0x00190003`、CONTROL4 `0x21f03001`、REFCLK_SRC MCLK1=0），锁定状态读 **`IRQ1_STS_6 (0x180a4)` bit 0**（不是 `0x1c14`）。`SYSTEM_CLOCK1 (0x1404)` 写 `0x404`（SYSCLK1 98.304 MHz 从 FLL1）再写 `0x444` 使能，状态读回 `0x18930444`。
3. DSP1：SRAM 上电后加载 `cs48l32-dsp1-ctrl.wmfw`（18 个区段、587,132 字节）并启动核心，scratch 为 `0x19c 0 0x19c 0`。
4. Codec ASP1 与模拟输入：
   - SoC 侧 tertiary MI2S 引脚（NORTH TLMM tile `0xd00000`，GPIO132 MCLK / 133 BCLK / 134 FSYNC / 135 SD0）mux function 1。**因为 codec 是时钟主，SoC 的 BCLK/FSYNC/SD0 必须配置为输入（`output=false`）**，不能配成输出。
   - Codec 侧 ASP1：`SAMPLE_RATE1=3`（48 kHz）、`ASP1_CONTROL1=27`（BCLK 1.536 MHz）、`ASP1_CONTROL2=0x10100211`（I2S 格式、BCLK/FSYNC master、16-bit slot width）、TX/RX word length 16、`ASP1_CONTROL3=0`（DOUT 非高阻），`ASP1TX1/ASP1TX2` mixer 输入 `0x10`（`IN1L`）。
   - **关键修复：Codec 芯片自身的 GPIO 复用**。CS48L32 的 `GPIO3_CTRL1`–`GPIO6_CTRL1`（`0xc10/0xc14/0xc18/0xc1c`）默认值低 10 位为 1（普通 GPIO），必须清除低 11 位（`mask=0x7ff, value=0`）切到 `asp1` 功能（原厂 `tacna_mux_funcs` 表中 `asp1=0`、`cs48l32_asp1_pins={2,3,4,5}`）。未切此项时 SoC 侧 BCLK/FSYNC/SD0 全为 0。
   - MICBIAS1：charge pump `0x2000` 配置、`MICBIAS_CTRL1` 2.8 V、`MICBIAS1A` 输出；`IN1L` 差分模拟输入，PGA 18、数字增益 0x80，按原厂 ADC 校准 force -> enable -> 延迟 250 µs -> release -> unmute -> `ASP1_ENABLES1=3` 顺序启动。
5. ADSP 侧：
   - `sound.c` 的 `darwin_audio_dsp_memory()` 补上了 `apps_smmu.phys = darwin_board()->smmu.apps` 的初始化。原先只有 `sound=N` 路径会初始化该地址，导致单独运行 `mic=3/4`（`sound=0`）时 SMMU 地址为 0 卡死。修复后自动占用 SMMU match 5 / context 3，将 96 KB（32 KB 播放 + 64 KB 麦克风）映射给 DSP。
   - ASM 共享内存映射 -> `ASM_STREAM_CMD_OPEN_READ_V3`（session 2，stream 1，端口 `0x201`）-> 设置 16-bit/48 kHz/单声道 PCM 格式 -> ADM `DEVICE_OPEN_V5` 打开 `TERT_MI2S_TX`（AFE port `0x1005`）COPP -> 路由到 session 2。
   - AFE `I2S_CONFIG`（SD0、mono、`ws_src=0` 外部时钟、48 kHz/16-bit）；随后通过 `afe_service_param`（`AFE_SVC_CMD_SET_PARAM 0x100f3`）开启外部位时钟 `Q6AFE_LPASS_CLK_ID_TER_MI2S_EBIT (0x105)` 1.536 MHz（codec 主时钟模式下原厂机器驱动同样开启该项），最后 `AFE_PORT_CMD_DEVICE_START` 启动 `0x1005`。
   - 读接口遵循 Linux `q6asm_read()`：APR token 直接用 period 编号（0..7），`ASM_DATA_EVENT_READ_DONE_V2` 载荷为 **12 字节**（status、buf_addr_lsw、buf_addr_msw），成功读回后大小记为 `MIC_PERIOD_BYTES`（1920 字节）。
   - `listen()` 循环中对 `mic_cs48l32` 跳过 WCD938x 专属的 `dec1_unmute()` / `dec1_settled()`（避免访问不存在的 TX macro 寄存器导致异常），CS48L32 的解除静音已在 codec 侧完成。

#### 排错记录（r2 -> r11）

- **r2**：`fll2_mask` 漏掉参考分频/来源字段，且轮询 `0x1c14` bit 0 判断锁定，报 `FLL1 did not lock, status 0`。修正掩码为 `0xf04303ff` 并改读 `0x180a4` 后锁定通过。
- **r3**：第一次打包漏传 `--firmware firmware-audio.txt`，报 `DSP1 microphone firmware is missing or malformed`；补传后 FLL1、SYSCLK1、DSP1、ASP1 全部通过，但卡在后续 `dsp_path_on()`，原因是 `apps_smmu.phys` 未在 `mic`-only 启动下初始化（r4 修复）。
- **r4**：SMMU 和 DSP 路径全部打通，进入 `LISTENING` 后线程卡死。原因是 `listen()` 在 200/300 ms 调用了 WCD938x 的 `dec1_unmute`/`dec1_settled` 访问无效 TX macro 地址（r5 修复跳过）。
- **r5/r6**：进入监听但 1.5 秒无任何 read 返回。修正了 token（0..7）和 12 字节 read-done 解析，但仍无采样返回。
- **r7/r8**：尝试发送 `AFE_PORT_CMD_SET_PARAM_V2` 和 `0x100fc` 时钟请求，格式不符导致 ADSP 在 `AfeS:0xdb` 异常退出。这也证实排查 ADSP 问题必须看 item 423 的 `THE AUDIO DSP'S LAST WORDS`，不能只看 APR 超时。
- **r9**：用正确的 `0x100f3` 开启 `0x105` EBIT 成功，端口启动成功且 ADSP 不崩溃，但引脚观测 `BCLK 0, FSYNC 0, SD0 0`，定位到 codec 内部 GPIO3–6 和 SoC BCLK/FSYNC 方向未正确切换。
- **r10**：加入 codec `GPIO3–6` 切到 `asp1`、SoC BCLK/FSYNC 改输入、`ASP1_CONTROL3` 去高阻，**10 秒全量采音通过**。
- **r11（正式源码版）**：移除临时引脚观测代码、将 `0x1400=0x42` 改为正式的 `32 kHz clock from MCLK1` 配置，真机复测再次全量通过；`mic=4` 验证 `/dev/darwin-mic` 创建和退出清理正常；`mic_driver_test` 全部 **43 个场景在 ASan/UBSan 下通过**，`boards.py check` 和 `bootargs.py --check` 通过。

#### 真机验证结果

`mic=3 mic_secs=10`（日志 `stage5-cs48l32-mic-r11-live.log`）每秒输出：

```
second 1: 48000 frames (50 periods, 0 empty), level -58.6 dBFS (rms 39), peak 502, mean 13; reads 50, errors 0
second 2: 48000 frames (50 periods, 0 empty), level -58.8 dBFS (rms 38), peak 464, mean 13; reads 100, errors 0
second 3: 48000 frames (50 periods, 0 empty), level -59.2 dBFS (rms 36), peak 745, mean 12; reads 150, errors 0
...
second 7: 48000 frames (50 periods, 0 empty), level -58.1 dBFS (rms 42), peak 992, mean 15; reads 350, errors 0
second 10: 48000 frames (50 periods, 0 empty), level -58.6 dBFS (rms 39), peak 363, mean 15; reads 500, errors 0
mic: listened; last: nothing written
```

10 秒共 500 次周期读取全部回收、0 空周期、0 错误，环境声峰值随外部声音变化（非固定直流）。结束后 stream、COPP、AFE port、0x105 时钟、SMMU context 3、codec ADC/MICBIAS/ASP1 全部关闭恢复，最后 `mic: done`。`mic=4`（日志 `stage5-cs48l32-mic4-r11-live.log`）确认 `THE MICROPHONE IS DARWIN'S (/dev/darwin-mic)` 成功建立并在运行结束时干净回收；Darwin 的 `audio_plugin.c`（`Codec` 输入口）已实现 `open("/dev/darwin-mic")` 读取，默认启动任务不自动调用 `record_test`，后续在系统中运行 `record_test`（或 `rc.jobs.mic`）即可做应用级录音试听。

#### 资产哈希

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `mach.development.bcm2837.cs48l32-mic-r11` | `640f8f60fa1265bdd683df03257666b484904be78594034879356a98914de0d0` | 19,664,576 字节；已上机两轮验证的干净回归内核 |
| 当前源码重构建内核（仅注释更新） | `5254ed5fef1d0b4cd0091cf4914e13e5f531aced06c79d5836dee76db4d27494` | 19,664,608 字节；WSL `<WSL-root>/ref/xnu-12377-darwin-m1971/BUILD/obj/mach.development.bcm2837` |
| `run-payload-stage5-mic-cs48l32-mic3-kernel-kernel-mic-r11.bin` | `ab932cfb069a3cbc4fca7ca059e7fdae796869e1c6d5e785830f87978ba7ce51` | 28,061,472 字节；`mic=3 mic_secs=10 loader_return_after=120`，含 `firmware-audio.txt` |
| `run-payload-stage5-mic-cs48l32-mic4-kernel-mic4-r11.bin` | `5ce094612615901aa7a7e6c0ab6c869d33c6a1977d84ef9a3e632d6e118e7b53` | 28,061,456 字节；`mic=4 loader_return_after=45` |
| `stage5-cs48l32-mic-r11-live.log` | `d74225a04dc2e101fbba11bdd75c54f18ebf604a2c2724087018ca8de29d7c56` | 10 秒全量采音成功真机日志 |
| `stage5-cs48l32-mic4-r11-live.log` | `a8e5975271181797e4d3c1ae01ba23791ca62b24f5f9d7d367f34546fd037aab` | `mic=4` `/dev/darwin-mic` 建立与回收真机日志 |
| `stage5-cs48l32-mic-r3-live.log` | `c6ce7dd5cc937c1a10b5d80f713890a1b99085f006b2d96ecf6959a52b905fc5` | FLL1 `IRQ1_STS_6=1` 锁定与 SYSCLK1 开启首次验证日志 |
| `stage5-cs48l32-mic-r5-live.log` | `e45d5ad445f6877a18e597aaf5ecd0f1977603a100e55a985f43666431080c87` | 完整 ASM/ADM/AFE 路由打通但未有时钟主输出的对照日志 |
| `kernel-cs48l32-mic-r11-build.log` | `22691b58e23b44760dbce51b99db3c8318235f1b087fe7807bf43e35a3b858f2` | r11 构建日志 |
| `drivers/board/cs48l32.c` | `002353b5813385ef4c77f1e3a310b91a08583c71a98060760e7e5edeaf150a49` | FLL1 锁定寄存器修正、MCLK1 32 kHz 正式配置、codec GPIO3–6 ASP1 复用、ASP1/IN1L 采集 |
| `drivers/board/mic.c` | `c751335c99da66eadd4c5c90025eb52a912d6e8cb1302b24c00786a36ae5ee37` | CS48L32 `mic=3/4` 完整路径、EBIT 0x105 时钟、q6asm V2 读协议、跳过 TX macro 时序 |
| `drivers/board/sound.c` | `9f6891d2717a9fd7b43514a732ef34c3f2329fb7f6c69f62a7c99eb670613c27` | `darwin_audio_dsp_memory()` 独立初始化 `apps_smmu.phys`，支持麦克风独立使用 SMMU |
| `workbench/mic_driver_test.c` | `3a4d667ff0a0d8253c4106211973136cba0a00e50c0bd7e154ee5468dbd3d765` | 更新 read-done 载荷/裸 token 测试与 EBIT 时钟命令序列；43 场景 ASan/UBSan 全过 |
| `Documentation/boot-args.md` | `aa3c9788e338d6df1c401c858fa16352bfe14b51007e1889fcf3735a0200afc4` | 已用 `tools/bootargs.py` 同步重新生成 |
| `make_staged_payload.py` | `72b2c1afea8ce0417225c3f6d9e84a07b2dd8b2e52f39a52fc32c8b89a0d8c24` | 新增 `--extra-args` 参数，麦克风测试打包需配合 `--firmware firmware-audio.txt` |

### 阶段 5 补充验证：麦克风真实 WAV 导出与 `sound=4` 系统播放链路

#### 1. 麦克风 11.92 秒真实录音导出（WAV）

`mic=3` 的内核层采音已通过 `rec_sound=12 rec_sound_mic=1` 录成 PCM 数据，内核返回 UEFI 后通过 `adb exec-out out` 导出并转换为标准 WAV：

- 输出文件：`local evidence archive/stage5-mic-recording.wav`（另存副本 `local evidence archive/m1971-cs48l32-mic-test.wav`），大小 **2,287,724 字节**，格式 **48,000 Hz / 16-bit / 立体声**（左右均为 IN1L），共 571,920 帧、时长 **11.915 秒**，2,383 个数据块无截断，时间跨度 11.885 秒连续。
- 电平统计：峰值 **1,962**（-24.5 dBFS），整体 RMS **109.8**（-49.5 dBFS）；每秒日志显示外部声音强度变化明显（第 2–3 秒、5–14 秒 RMS 在 92–177 之间，峰值最高 1,962），录音结束后干净回收。
- `rec_sound` 的 `RWSND001` 文件头为 **24 字节**（`magic[8]` + `rate`/`channels`/`blocks`/`reserved`），其后每块为 16 字节 `rec_block`（`nanoseconds` + `frames` + `reserved`）+ `frames * 2 * 2` 字节样本；转换脚本为 `local evidence archive/rwsnd_to_wav.py`。
- 关于 `AVAudioRecorder`（`record_test`）应用级录音：在内存盘副本的 `etc/rc.jobs` 中拉起 `/hakios/bin/record_test` 后进程启动但停在 `AVAudioSession` 初始化，原因是当前精简 launchd 环境没有运行 `mediaserverd`/`audiomxd`，且 `record_test` 需要 `com.apple.private.tcc.allow=kTCCServiceMicrophone` 的 entitlement 签名（源码 `record_test.entitlements`，本地 `codesign` 为 no-op 包装脚本，无 `ldid`）。内核 `/dev/darwin-mic` 与 `/dev/darwin-audio` 均已通过直接读写验证。

#### 2. `sound=4` 按需启停播放验证（内核 `/dev/darwin-audio` -> 双 CS35L41）

`sound=4` 模式把音频路由给 Darwin，同时由 `sound.c` 的 watcher 监听 `/dev/darwin-audio` 是否有非静音数据，有声音时自动开启功放、静音 3 秒后自动关闭。为避开系统 `AVAudioSession`/`mediaserverd` 依赖，使用 `xnu-clang` 编译了仅使用 POSIX `open("/dev/darwin-audio")` + `write()` 的小型 Mach-O 测试程序（`raw_audio`），放在内存盘副本（`flashboot-sound4.apfs`）的 `/hakios/bin/raw_audio` 中，启动参数：

`sound=4 sound_below=120 adsp=1 battmgr=0 loader_return_after=60`

真机日志（`stage5-sound4-raw-test-live.log`）确认：
- QUAT_MI2S_RX 端口 `0x1006`、BCLK `0x106`、1.536 MHz 启动成功，GPIO137 BCLK（20,000 次采样跳变 6,772 次）和 GPIO138 FSYNC（跳变 604 次）正常。
- 两颗 CS35L41 完成 errata、OTP 校准、boost 和 ASP 输入准备，进入守护监听 `WHAT DARWIN PLAYS GOES TO THE SPEAKERS`。
- 收到 `raw_audio` 的非静音写入后 **14 ms** 自动开启两颗功放（`status1 0x1400000` 即 `PUP_DONE` 置位，无 fault）。
- 结束时 feeder 共写入 **2,628 个 DSP 周期**（`0 could not be sent`），回收 **2,620 个**（`0 with an error`，其余 8 个在关闭时的在途周期内），**`0 underflows`**；来自 Darwin 的 **94,688 帧**全部交给 DSP、**0 帧丢弃**。
- 结束后 watcher、feeder、两颗 CS35L41、ASM stream、ADM COPP、AFE port、1.536 MHz 位时钟、TLMM 引脚和 SMMU context 3 全部停止并恢复原状，内核正常返回 UEFI。
- 注意：本次直接验证了从 `/dev/darwin-audio` 写入内核的播放链路（Darwin `audio_plugin.c` 的扬声器输出正是写入 `/dev/darwin-audio`），未经过 CoreAudio/`AVAudioSession` 守护进程层。

#### 3. CS35L41 保护微码现状与依赖（下一项待办）

当前已验证的 CS35L41 播放使用**直接 ASP 路径**（`DAC_PCM1_SRC = 0x08`，来自 ASP），不加载内部 DSP1 保护微码。原厂 `audio_cs35l41.ko` 的保护模式使用 Halo DSP1（`wm_halo_event`），默认文件名为 `%s-dsp%d-%s.wmfw` 和 `.bin`（即 `cs35l41-dsp1-spk-prot-left.wmfw`、`cs35l41-dsp1-spk-prot-right.wmfw` 及对应 `.bin` 调音系数），并配套 `csplmbox` 命令（`spk-prot` / `Protection Left` / `Protection Right`）和 `DAC_PCM1_SRC = 0x20` 等 DSP 路由切换。这些文件已在手机 FirmwarePack 中（96 文件清单内），后续要接入保护微码需要实现 CS35L41 的 Halo SRAM 上电/内存窗口映射、`.bin` 系数块写入与启动时序，不能沿用 CS48L32 的内存地址；接入后应同时保留当前直放路径作为可回退模式。

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `stage5-mic-recording.wav` | `f651b1aaf270d1530111ce542ececa7071bd29398a74f5522921e9b812ab4de4` | 11.915 秒、48 kHz、16-bit 双声道麦克风录音文件 |
| `stage5-mic-recording.rwsnd` | `cbd2f435b7e7489ee7dad78ce43faf412497c3dd1b3760c0858feb8258ac2c28` | UEFI `out` 导出的原始 `RWSND001` 录音数据（2,325,832 字节） |
| `rwsnd_to_wav.py` | `6de437bf6fef559d3e298bfa750efb6e357d54194358941cfb8d80095348592b` | `RWSND001` 转标准 WAV 脚本 |
| `flashboot-mic-rc.apfs` | `6c43136d371975a0b9b8e78ab0cbad97bb9ccb0b509f4a0af90e33d3bc6c14e8` | 内存盘测试副本（仅 `rc.jobs` 触发 `record_test`，未写入手机分区） |
| `flashboot-sound4.apfs` | `427bf9cbe6d6a277a9d180c3d2809a73bef5fbb93e7cbcd348dd422120663a80` | 内存盘测试副本（含 Mach-O `raw_audio` 测试程序） |
| `stage5-sound4-raw-test-live.log` | `edf048f84abc24907e88742b426b4b96821bc2c087f1fcdb35e2d7f25beb2263` | `sound=4` 按需启停与 2,620 周期回收成功日志 |
| `s4clean-test.bin` | `d328eaeebf7e86cf3a107b0c94a8377ad33a1a573957164ab2608497f7524fec` | `sound=4` 验证载荷（`sound_below=120`、`loader_return_after=60`） |

### 阶段 5 M1971 CS35L41 播放链路（QUAT_MI2S_RX + 直接 ASP）

本阶段在 `work/hackios-kernel`（HAKIOS 仓库）中完成，没有复用 R175/Unixnu 代码。原厂 `local vendor-audio analysis/lib/modules/audio_cs35l41.ko` 与 ROM FDT 只用于提取接线、寄存器、errata、OTP 校准表和上电顺序。

#### 硬件与实测默认值

- 两颗 CS35L41 共享 QUP1 SE0 GENI SPI（`0xa80000`），引脚 GPIO88–91 为功能 2，第二片选 GPIO95 为功能 4，共享低有效复位 GPIO93，中断 GPIO97/125；VA 为 PM8150 S4（RPMh `smpa4`，1800 mV），VP 为 always-on `audio_vsys`。
- 真机实测两颗芯片均为 `DEVID 0x35a40`、`REVID 0xb0`（CS35L41 B0）、`OTPID 0x1`（对应 `otp_map_1`）。
- 上电默认值：`PWR_CTRL1=0x0`、`PWR_CTRL2=0x3321`、`PWR_CTRL3=0x1000010`、`SP_FORMAT=0x18180200`、`SP_FRAME_RX_SLOT=0x100`、`SP_RX_WL=0x18`、`DAC_PCM1_SRC=0x8`、`AMP_DIG_VOL_CTRL=0x8000`、`AMP_GAIN_CTRL=0x273`、`IRQ1_MASK1=0xffffffff`、`BSTCVRT_PEAK_CUR=0x4a`、`BSTCVRT_COEFF=0x2424`、`BSTCVRT_SLOPE_LBST=0x7500`、`BSTCVRT_DCM_CTRL=0x51`。
- 播放路径为 `QUAT_MI2S_RX`：AFE port `0x1006`、clock ID `0x106`、48 kHz、双声道、16-bit、I-bit 1.536 MHz、数据走 SD3；引脚 GPIO137（bit clock）、GPIO138（frame sync）、GPIO139（data in）、GPIO142（data out，SD3），位于 SOUTH tile 偏移 `0x00d00000`。
- Apps SMMU 基址 `0x15000000`，audio stream `0x1b21`，SID mask `0`；播放时使用 context 3，退出时恢复原 SMR/S2CR/SCTLR。
- 原厂 ROM DTS 中两颗芯片的 boost 为 1000 nH / 15 µF / 3500 mA，芯片 0 `audio-channel=8`（ASPRX1）、芯片 1 `audio-channel=9`（ASPRX2）；本阶段在直接 ASP 路径里用槽位交换实现同样的左右声道分配，未加载 CS35L41 DSP 保护微码。

#### 代码修改

1. 新增 `drivers/board/cs35l41_otp.h`：从原厂 `audio_cs35l41.ko` 的 `otp_map_1` / `otp_map_2` 提取 100 项 OTP 校准映射表（`cs35l41_otp_map_1`、`cs35l41_otp_map_2`）。
2. 修改 `drivers/board/cs35l41.c`：
   - 新增 CS35L41 SPI 10 字节写帧、读回校验和读改写辅助函数；GENI 失败时保留 GPIO SPI mode 0 回退。
   - 新增 `cs35l41=2` 初始化诊断：GPIO2 输出/中断 pad（`GPIO2_CTRL1` 清方向位、`GPIO_PAD_CONTROL` 设为功能 4）、`IRQ1_MASK1=0x7ffcfe3f`、REVB0 errata（11 次写入，含 `0x4100`/`0x4310`/`0x4400`、`0x381c=0x51`、`0x2bc20e0/0x2bc2020=0`、`0x4854=0x01010000`）、OTP 解锁/32 字读取/98 项校准/加锁、boost 配置（K1=0x24、K2=0x24、slope=0x75、LBST=0、IPK=0x36）、`PWR_CTRL2` BST_EN=0x20、`DAC_PCM1_SRC=0x8`、`SP_ENABLES=0`、`PWR_CTRL2` bit0=0、`PWR_CTRL1` GLOBAL_EN=0、`AMP_DIG_VOL_CTRL` 写入静音码 `0x400`；完成后恢复引脚、时钟和 `smpa4`。
   - 导出 `darwin_cs35l41_prepare/start/volume/healthy/stop/quiesce/monitor`：`start` 设置 48 kHz FS=3、I2S slave、16-bit、`SP_FORMAT=0x10180200`、左片槽位 `0x100` / 右片槽位 `0x1`、PLL 以 1.536 MHz SCLK 为参考（最终 `0x370`）、`DAC_PCM1_SRC=0x8`、`SP_ENABLES=0x30000`、音量、`PWR_CTRL2` bit0、PU patch（`0x2084=0x2f1aa0`）和 `GLOBAL_EN=1`；`stop` 按静音、清 `GLOBAL_EN`、清 `PWR_CTRL2`/`SP_ENABLES`、PD patch（`0x2084=0x2f1aa3`）顺序退出。
   - 采用直接 ASP 路径（`DAC_PCM1_SRC=0x8`），不依赖 CS35L41 DSP 固件；数字音量直接写 `AMP_DIG_VOL_CTRL`，暂未实现软淡入/淡出；`darwin_cs35l41_monitor()` 目前返回 0，温度/电流监测待后续。
3. 修改 `drivers/board/sound.c`：M1971 的 MI2S 路径在 `sound=3/4` 时通过 `sound_speaker_*` 分发到 CS35L41；跳过 AW88261 的 `aw882xx_acf.bin` 强制要求；在 `sound=2/3` 播放时额外测量 GPIO142（MI2S data out / SD3）跳变；保留 `sound=1/2` 的原有诊断行为。
4. 修改 `include/board/audio.h`：增加 CS35L41 播放接口声明。
5. 同步 `workbench/sound_driver_test.c` 的 CS35L41 桩函数和“无输出路径”日志断言；更新 `tools/boards.py`、`Documentation/features.md`、`Documentation/boot-args.md`。

#### 真机验证记录

- `cs35l41=1`（只读识别）：两颗芯片均返回 `DEVID 0x35a40 / REVID 0xb0`，`OTPID 0x1`；读出上电默认寄存器并正常撤回 `smpa4` vote。日志：`stage5-cs35l41-regs-r1-live.log`。
- `cs35l41=2`（完整初始化，不使能输出）：两颗芯片均完成 `REVB0 errata`（11 writes，DCM `0x51`）、`OTP ID 0x1 (map1)` 的 32 字读取和 98 项校准、boost 配置（`K1 0x24 / K2 0x24 / slope 0x75 / IPK 0x36`）。读回 `PWR_CTRL1=0`、`PWR_CTRL2=0x3320`、`VOL=0xa000`（静音码 `0x400`）、`GPIO2_CTRL1=0x1000001`、`GPIO_PAD_CONTROL=0x4000000`、`IRQ1_MASK1=0x7ffcfe3f`、`BSTCVRT_PEAK_CUR=0x36`，无错误、无崩溃，随后恢复引脚/时钟/供电。日志：`stage5-cs35l41-init-r1-live.log`。
- `sound=2`（DSP/MI2S 数据链路，功放关闭）：109 个周期全部回收，0 写错误、0 underflow；GPIO137（BCLK）7,069 次跳变、GPIO138（FSNC）553 次跳变、GPIO142（DOUT / SD3）3,813 次跳变，确认 AFE/DSP 确实在 SD3 上输出串行数据。日志：`stage5-audio-mi2s-sound2-mi2s-data-r3-live.log`。
- `sound=3`（CS35L41 直接 ASP 播放）：两颗芯片 `start` 读回 `PWR 0x1/0x3321`、`SP_FORMAT 0x10180200`、`slots 0x100/0x1`、`PLL 0x370`、`SP_ENABLES 0x30000`、`DAC 0x8`；`status1=0x1400000`（bit24 `PUP_DONE` 置位，无 fatal fault）、`status4=0x80000003`。数字音量设为 `-7.5 dB`（`sound_below=60`）时 GPIO142 仍有 3,799 次跳变，DSP 102 个周期全部回收、0 underflow、0 错误，最后 `LEVEL DONE` 并正常停止。日志：`stage5-audio-mi2s-sound3-cs35-audible-r3-live.log`。
- `sound=4`（Darwin 持续播放）：真机启动到 SpringBoard，两颗 CS35L41 完成 prepare 并保持 `GLOBAL_EN` off，`/dev/darwin-audio` sink 已连接到扬声器（`sound_below=120`，-15 dB）。120 秒运行期间 Darwin 没有写入音频（结束时 `from Darwin 0 frames came`），因此 watcher 没有启动功放；运行结束时 stream/port/pins/SMMU 和 ADSP 均按顺序正常回收。`sound=3` 的实际听觉输出已由用户确认；`sound=4` 的系统提示音/音乐触发仍待播放系统音验证。日志：`stage5-audio-mi2s-sound4-cs35-darwin-r1-live.log`。
- 结论：软件寄存器、MI2S 时钟/帧同步/数据线、CS35L41 供电/errata/OTP/boost、功放 `GLOBAL_EN` 与 `PUP_DONE` 均已通过真机验证；**`sound=3` 的 1 kHz 测试音已实际出声，用户已确认可听见**。直接 ASP 路径尚未加载 `cs35l41-dsp1-spk-prot-left/right.wmfw` 保护微码，长时间大音量播放前需要补齐保护链路。

阶段 5 MI2S / CS35L41 资产哈希：

内核与构建日志：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `mach.development.bcm2837.mi2s-r1` | `d0cae1ddced23136a6fabc2b5842009b8b39148d110815516a3ab787f68e30bf` | 19,629,400 字节；MI2S/SMMU 首次适配 |
| `mach.development.bcm2837.mi2s-r2` | `f44c661982f7654f17f0f690bd9d1a6ce09fc0fbd5728aba2f5bf74c8a108e77` | 19,629,400 字节；MI2S/SMMU 修正版 |
| `mach.development.bcm2837.cs35l41-sound-r3` | `7d7910c03ac37f31e37a4cea17a833d4554f710f78054aa850bda38389b33da9` | 19,630,776 字节；最终内核，含 CS35L41 初始化/播放与 GPIO142 数据检查 |
| `kernel-stage5-mi2s-r2-build.log` | `853b577c3077a9e904d9d334e8ec8f910901fb08fe25efc43711e0e3f10d6dfa` | 73,007 字节；MI2S 内核构建日志 |
| `kernel-cs35l41-sound-r1-build.log` | `cb0567dfbfe71615e263d23b580327c70e0582b18ef0b489eedd041251883d61` | 72,357 字节；CS35L41 播放首次构建 |
| `kernel-cs35l41-sound-r2-build.log` | `75275c067210aa2766c738d5de5a32de947d6703a387e8be071ffac78ef39834` | 72,057 字节；增加启动寄存器读回 |
| `kernel-cs35l41-sound-r3-build.log` | `617c52dc2f498ca41ff7cfc28957935119a17fe9a44f492c8bcee5323f09ac4e` | 72,081 字节；增加 GPIO142 数据线检查 |
| `kernel-cs35l41-sound-r4-build.log` | `3055a245aa256cc3de60d34750c74ecdc0d24041bbacb8af9d14fdee93d08760` | 71,586 字节；最终源码（注释同步）重构建，产物与 r3 相同 |

真机载荷：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `run-payload-stage5-audio-mi2s-sound1-kernel-sound1-r2.bin` | `a47589b7696c7cb9b864feccdec2ccfaf874746434fbce59b038fabaf16563ac` | 28,026,256 字节；`sound=1` MI2S 端口 |
| `run-payload-stage5-audio-mi2s-sound2-kernel-sound2-r1.bin` | `78fc3617559ea08989493685a1707807c3c9b14a23c2b4bbd44e248e018836d5` | 28,026,256 字节；`sound=2` DSP 数据链路 |
| `run-payload-stage5-speaker-cs35l41-kernel-regs-r1.bin` | `72a1864a51a28a4b4b5ae11f27f45e31bf769593883bbb6e9b417219bf3155ed` | 28,027,600 字节；`cs35l41=1` 只读寄存器调查 |
| `run-payload-stage5-speaker-cs35l41-kernel-init-r1.bin` | `bb12294438f2e0bdd1c78a1e87eebfc23db3a4448e0113308c285a3d9727997d` | 28,027,600 字节；`cs35l41=2` 完整初始化 |
| `run-payload-stage5-audio-mi2s-sound2-kernel-mi2s-data-r3.bin` | `cc56969079ee13d9ea93f9d2f72dce1002c2e0390da716829169a0fcbd5855fe` | 28,027,632 字节；`sound=2` 加 GPIO142 数据线测量 |
| `run-payload-stage5-audio-mi2s-sound3-kernel-cs35-r1.bin` | `0f92515578295c2283cb5ccf0411a971ddfcee891a400e7904b79bb29feb40de` | 28,027,648 字节；`sound=3` CS35L41 首次播放 |
| `run-payload-stage5-audio-mi2s-sound3-kernel-cs35-audible-r1.bin` | `fbeb78a2ce75c50b1e7811b97a4d821c3529dc6adc3426b8ca92a17d225ea8e4` | 28,027,648 字节；`sound=3` `sound_below=120` |
| `run-payload-stage5-audio-mi2s-sound3-kernel-cs35-audible-r2.bin` | `813b93efa765b087b0bd4f18bfd2c940a8a52b86fd033d85850cfbad06b6a1ce` | 28,027,648 字节；增加启动寄存器读回 |
| `run-payload-stage5-audio-mi2s-sound3-kernel-cs35-audible-r3.bin` | `91a2018d654ab5fdea2a12642b959c09437a0fa943fe4d98484e278d81be1741` | 28,027,648 字节；最终 `sound=3`，`sound_below=60`（-7.5 dB） |
| `run-payload-stage5-audio-mi2s-sound4-kernel-cs35-darwin-r1.bin` | `5c8924371fe28fad0d431b1474bc55e0ead239c3d7ced3be8b2023caf90401f9` | 28,027,648 字节；`sound=4` Darwin 播放，启动到 SpringBoard |

真机日志：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `stage5-audio-mi2s-sound1-r2-live.log` | `1207f659088f4eb61f92382c48dfacf4df1f8cbdada1d059e229ba238579a4b4` | 42,920 字节；MI2S BCLK/FSNC 运行 |
| `stage5-audio-mi2s-sound2-r1-live.log` | `c05f09967c1788bb13d78aa8cd51984ddbf36625e398591d9156a3c76cfee044` | 48,574 字节；DSP 109 周期无错误 |
| `stage5-cs35l41-regs-r1-live.log` | `e61ca07c2c7bf11171290a885448e91ae0f3dc7c5ae91f5bd66eb809ed456178` | 45,448 字节；只读寄存器/OTP 默认值 |
| `stage5-cs35l41-init-r1-live.log` | `0cad1e869e11c4ed687a808d84042258808810a085a3aeff218cef62d7cfb556` | 45,452 字节；errata/OTP/boost 初始化成功 |
| `stage5-audio-mi2s-sound2-mi2s-data-r3-live.log` | `f869fc54edcd8ec5277f3fcb52282e48c981d6ed4697a730fb9718c9eb569c36` | 49,692 字节；GPIO142 3,813 次跳变 |
| `stage5-audio-mi2s-sound3-cs35-r1-live.log` | `0d8d7c52edcefbab469beb110e399e7abad0cc4afc9f61464fd8c66307469359` | 52,370 字节；CS35L41 -60 dB 播放路径 |
| `stage5-audio-mi2s-sound3-cs35-audible-r1-live.log` | `e96c079243572ac5a5d21eb212f00a16ab8b56bb418f9322a6def0c39c308877` | 51,492 字节；-15 dB 播放 |
| `stage5-audio-mi2s-sound3-cs35-audible-r2-live.log` | `6c7b55fec3ea56e863c23cf4e44a102edc588e97bac607cde50efbe2fc1f593d` | 51,733 字节；启动寄存器读回 |
| `stage5-audio-mi2s-sound3-cs35-audible-r3-live.log` | `c5c9a479d0adb577ba4776763491b4ca3880be7b3dbaa619cea8e301c2237bad` | 51,973 字节；最终 -7.5 dB + GPIO142 3,799 次跳变 |
| `stage5-audio-mi2s-sound4-cs35-darwin-r1-live.log` | `beb046157488b43f6d623c63dd40a5dffbb824a176ce0802c1ddcffe6c9340a9` | 228,164 字节；`sound=4` 启动 SpringBoard、完成 CS35L41 prepare 并正常结束 120 秒运行 |

源码与文档：

| 资产 | SHA-256 | 说明 |
|---|---|---|
| `drivers/board/cs35l41.c` | `6aae97b13e744b44c42509309d375e7320163ad52a12a7bd068d691f1988969f` | 42,341 字节；CS35L41 初始化、直接 ASP 播放和诊断 |
| `drivers/board/cs35l41_otp.h` | `645b541c92c3ce221adc918a85e14e277017602d3fb4d4be02609f1539b3098a` | 5,947 字节；OTP map1/map2 100 项表 |
| `drivers/board/sound.c` | `37ab7f11ad2a275e0a01fd75d127e0de269e9f103a2f27599c2f99e297c0e391` | 68,907 字节；MI2S 分发、ACF 跳过、GPIO142 检查 |
| `include/board/audio.h` | `c741084d54efa3cc5c59fd99bd5b3b027b27134b23fc91ff71f4803d0100d5b9` | 10,908 字节；CS35L41 接口声明 |
| `workbench/sound_driver_test.c` | `2e4f055bfb5a7d522a89fe851d3eb111517a8d79734c43c7065e9398581066e4` | 38,632 字节；CS35L41 桩和断言同步 |
| `tools/boards.py` | `d81aafedff4eed65631e3f5bbd6726c70aa93485b1e49e03396e902e583ecb11` | 146,391 字节；feature 描述更新 |
| `Documentation/features.md` | `d207b6c464116573f15c834e1ece7d4ce575a2c5f66ea12e2ae8e02ec46a7ad8` | 6,014 字节；生成结果 |
| `Documentation/boot-args.md` | `373deb4f716b75a9919ca7ff5f2bebee593b142a1aaea152108f44281497f163` | 62,134 字节；生成结果 |

### 触摸屏

- 新增 Goodix GT9886 GENI-I2C 驱动和 touch-goodix-geni-i2c 板级 feature。
- 使用 QUP17 GENI-I2C 0x00c80000，SDA 55、SCL 56、IRQ 117、RESET 54、I2C 地址 0x5d。
- 触摸电源为 RPMh ldoa17，电压 3000 mV，坐标范围 1080×2232。
- 配置数据从 loader 的 fw/goodix_cfg_group.bin 读取 Sensor ID 1，驱动不内嵌厂商配置字节。
- 同时创建 /dev/darwin-touch 和旧 userland 需要的 /dev/hakios-touch，避免旧版 backboardd 因节点不存在而停止输入线程。
- 已在真机日志中看到 config accepted、touch ready、touch down、tl: p 和 tl: i。这证明 GT9886 报告已经进入内核队列并被 backboardd 读取。

### root 切换兼容

- 为旧 iOS 27 root image 注册 kern.hakios_switch_root，与 kern.darwin_switch_root 使用同一个 handler。
- root 切换后 launchd.darwin、SpringBoard 和系统服务能够启动到桌面。

### 启动载荷

当前阶段 3 综合正式载荷为 run-payload-pon008-ufs.bin，27,923,056 字节，SHA-256：

    1c3016b0b163ca16666012c64a72ffc35f486c6a4034402ba8608a63e2ab35df

它内嵌 PON 0x008 和 UFS UCD 修复内核，正式启动参数包含 `cpufreq=1 buttons=1 touchscreen=1 battery_fg=1 ufs_native=1`，没有 `loader_return_after`。真机已验证它启动到 SpringBoard，根卷由内核原生 UFS 驱动读取，触摸到达 `touch ready`，电源键和音量键正常。

阶段 2 的 PON 修正正式载荷为 run-payload-pon008.bin，27,922,976 字节，SHA-256：

    941d226f38bd0fae464f7aef3d986941bef7446230efa5c78c2e052eb461aea8

它保留原正式载荷的 iOS 27 ramdisk、resident、本机 identity、M1971 loader board data、本机固件清单和 USB 常驻项，只替换成 PON 0x008 新内核。启动参数包含 `cpufreq=1 buttons=1 touchscreen=1 battery_fg=1`，没有 `loader_return_after`，真机已经启动到 SpringBoard 并验证三类按键。

只启用按键驱动的隔离诊断载荷为 run-payload-stage2-buttons-kernel.bin，SHA-256：

    2cf83fbdee191adb9d2c18c3b4b568e91e42af4821feaad7b85c0e3703b2fc2b

PON 修正前的已知可启动基线载荷为 run-payload.bin，SHA-256：

    c8a999d2845d8c6f346408642bf3cb0904458d672357cc059bf109a788030e7e

该基线内嵌的是 PON 修正前的 19,526,184 字节旧内核，保留用于回退和对照。

`run-payload-pon008-ufs.bin` 和 `run-payload-pon008.bin` 都已经移除 touch_lat=1 和 loader_return_after=600。因此不会再因为触摸延迟测量产生大量日志，也不会按 600 秒自动返回 loader。

另有电池探针载荷 run-payload-battery-probe.bin，SHA-256 为 fa9876bdd911eae7ca27454313f513ef089e01452920c584b65dfa0a95af7361。它增加 battery_fg_probe=2，扫描 PM8150B 的 SPMI fuel-gauge 和 SMB5 通道，整个探针只读，不写 PMIC。

## 真机启动方式

手机进入 UEFI USB 模式后，确认 adb devices -l 能看到 UEFI000001。然后把当前综合正式载荷放入 UEFI 的 RAM 目录并启动：

    adb -s UEFI000001 push local evidence archive/run-payload-pon008-ufs.bin /ram/run-payload.bin
    adb -s UEFI000001 shell start

UEFI 从 boot 分区运行，载荷由 ADB 推入 UEFI 的 RAM 后再启动，不需要再次刷 recovery。若手机当前仍在 recovery，先正常重启进入已刷入 boot 的 M1971 UEFI，再执行上面的 ADB 命令。

## 电源和电池状态

M1971 设备树确认了 PM8150B 的 qcom,fg-gen4 fuel gauge、qcom,qpnp-smb5 charger、ADC 和电池 profile。当前 UEFI 日志没有找到 Qualcomm ChargerEx 或 QcomCharger protocol，因此 loader.uefi_charger 保持为 0。

内核现在通过 SPMI 直接读取 PM8150B FG GEN4。真机日志已经确认 PPID 0x241 的 BATT_INFO、电压约 3723 mV、电流约 -94 mA，PPID 0x240 的 SOC 原始值 0x1d1d、约 11%，电池存在、USB 插入，SMB5 charger state 为 0x3。battery_fg=1 每 5 秒调用现有 DarwinBatteryReport，因此电池百分比、电压、电流、外部电源和充电状态已经接入内核电池服务。正式载荷已经成功启动到 launchd.darwin 和 SpringBoard，日志连续出现 SOC、mV、mA 更新。

PM8150B 温度和完整的 SRAM IMA 电量学习数据还没有接入，当前上报把温度保留为未知。UEFI charger cache 仍然关闭，直接 FG 读取是 M1971 的工作路径。ADSP 常驻实验确认 M1971 的 ADSP 不打开 `PMIC_RTR_ADSP_APPS`，因此 ADSP 电池管理器保持 `battmgr=0`，电池状态仍由 `battery_fg=1` 直接读取。

## 按键状态

实时设备树把 power 和 volume-down 都接到 PM8150 PON 的 KPDPWR/RESIN 输入，PPID 是 0x008。原载荷误读 PM8150L 的 PPID 0x408、channel 9。板级数据已改为 0x008 并完成新内核重建。

PMIC arbiter 表把 PPID 0x008 列在多个系统通道中，分别是 system 1 的 channel 1、system 4 的 channel 19、system 0 且带中断的 channel 249。HAKIOS 驱动选择属于当前系统 system 0 的 channel 249，已经成功识别 PM8150 PON 类型 0x1、subtype 0x4。

新内核的隔离按键载荷和正式载荷都已捕获到电源键、音量加键、音量减键的完整按下与释放事件，SPMI 读取失败为 0。音量加 GPIO6 的 PPID 0x0c5、channel 262 同样保持正常。`run-payload-stage2-buttons-kernel.bin` 用于单独验证按键驱动，`run-payload-pon008-ufs.bin` 是同时包含按键与阶段 3 UFS 修复的当前综合正式载荷。

## Wi-Fi 状态

M1971 的实时设备树同时保留了通用平台节点 `qcom,cnss-qca6390` 与 `qcom,icnss@18800000`，不能仅凭节点名判断实际装配。复核结果如下：

- 原厂 `qca_cld3_wlan.ko` 是 QCA6290/WCN3990 SNOC 驱动，符号表含 `__icnss_register_driver`、`hif_initialize_snoc_ops`、`hif_snoc_bus_configure`、`pld_snoc_probe`，并含 `WCN3990_V1/V2/V2.1` 识别路径；未发现 QCA6390 MHI 驱动路径。
- M1971 的 ICNSS SMMU stream 是 `0x640 / mask 1`，`pil_wlan_fw_region` 为 `0x8bc00000 / 0x180000`，SMMU IOVA 基址为 `0xa0000000`，与原厂 SNOC 设计一致。
- 同 SM8150 的 POCO X3 Pro (`vayu`) 和 Redmi K20 Pro (`raphael`) 真机移植都证实：WCN3990 的固件服务 WLFW（QMI 0x45）运行在 MPSS，modem 启动后通过 RMTFS（0x0e）和 QRTR TFTP（4096）读取 `wlanmdsp.mbn`、M1971 的 MCFG 与 `.jsn` 文件，再由 ath10k SNOC 接 ICNSS。
- 早期 PCIe0/QCA6390 路径始终停在 `LTSSM=0x1`，不能解释 SNOC 符号和 M1971 的 Wi-Fi 服务；因此已将 PCIe0 结论纠正为调查误判。

### 已完成的 Wi-Fi 准备（源码已构建，真机待测）

- `drivers/board/wifi_pcie.c` 已禁用会触发 SMEM/ICNSS MMIO 挂起的 `wifi_icnss=1/2`；`wifi_icnss=3` 只做只读 PAS 查询和 FirmwarePack 检查。
- `drivers/board/mpss.c` 已增加 `modem-sm8150`：从 board 数据取 SMEM/RPMh/IPC，APCS AOP bit0、GLINK bit12、SMP2P bit14；M1971 modem memory 为 `0x8d800000 / 0x09600000`；`modem.mdt` 头支持跨页；RMTFS buffer 默认 `0x98900000`，M1971 默认不把 NAV 拉入共享清单；TFTP/pd-mapper 可从 FirmwarePack 读取 modem、MCFG 和 `.jsn` 文件。
- UEFI 0.8.1 `fwread.c` 已去掉对 `modem` 固件的排除，并补入 `.jsn`、`mbn_hw.dig`、`mbn_sw.dig`、`mcfg_hw.mbn`、`mcfg_sw.mbn`；重建 loader 264,192 字节，SHA-256 `2f2c5356b6a1db50e15fb840b3a66d252ed61f6babe18165c5a5dc216c3c6d67`；重建 UEFI 镜像 SHA-256 `22134e774b3f19e1df8b2e9fbb46c91328bba9820c39facb7612f2f500bd41f9`，位于 `UEFI source checkout/mpss-16s/UEFI-16s-0.8.1-modem.img`。
- 内核已构建，产物 `mach.development.bcm2837.modem-apcs-r1` 19,682,520 字节，SHA-256 `4526ef42c3746e718fa286f544e0f03c7c8439ed57e866733c7e9432100f0391`。
- step 1 真机载荷 `run-payload-stage6-modem-step1-kernel.bin` 28,079,360 字节，SHA-256 `1c723e79194e51afdd193911885acc9abfa92b03e906a4d8d014a1251d2891fe`，启动参数为 `modem_step=1 modem_pause=0 loader_return_after=45`。

下一验收按顺序进行：MPSS step 1（只读 SMEM/APCS）→ step 2（`modem.mdt`/分段与 RMTFS 分区）→ step 7（PAS auth/reset）→ step 9–10（GLINK/QRTR/TFTP）→ 检查 WLFW 0x45 出现 → 再接 WCN3990 ICNSS/ath10k SNOC。

## 蓝牙状态

M1971 的 qca,wcn3990 使用 QUP2 S3（厂商名称 SE13），UART 为 0x00c8c000，引脚为 CTS/RX 43/46、RTS 44、TX 45。GPIO172 只在 bt_en_active 引脚组里声明，蓝牙节点没有引用该组。Recovery 明确报告未提供 bt-reset-gpio。

WCN3990 采用 UART 电源脉冲。Loader 的硬件摘要显示 Bluetooth none found，同时根据 firmware-modem.txt 读取 bluetooth FAT16 分区。固件名按控制器版本选择。

## Adreno 640 GPU 状态

M1971 的 Android FDT 已确认下列 A640 硬件数据。GPU 节点为 `qcom,kgsl-3d0@2c00000`，compatible 为 `qcom,kgsl-3d0`，chipid 为 `0x6040001`，寄存器范围为 `0x2c00000` 长度 `0x40000`，另有 `cx_dbgc` 位于 `0x2c61000`。频率表从低到高为约 257、345、427、499 和 585 MHz。

GMU 位于 `0x2c6a000`，长度 `0x30000`，PDC 寄存器位于 `0xb290000` 和 `0xb490000`，GMU 频率档为关闭和 200 MHz。GPU 的 SMMU 位于 `0x2ca0000`，长度 `0x10000`，compatible 是 `qcom,kgsl-smmu-v2`，带 `gfx3d_user`、`gfx3d_secure`、`gmu_user` 和 `gmu_kernel` 四个上下文。

当前 `drivers/board/adreno.c` 已有独立的 A640 诊断路径 `a640_step=1..18`，并在 M1971 上全部通过。它覆盖 SM8150 的 GCC/GPUCC 时钟、CX/GX GDSC、RPMh RSCC/PDC、GMU firmware/HFI、A640 DCVS 与动态总线表、257–585 MHz 五档 DVFS、TrustZone PAS、zap、核心 SMMU-v2、`a630_sqe.fw`、SQE/CP、退出安全模式、命令写内存和 1080×2232 2D 三色首帧；此外已用 10 轮重复上电/清理验证 SQE 微码启动稳定性，10/10 通过。完整日志和资产哈希见“阶段 4 Adreno 640 GPU 验证”。

UEFI 固件按手机自己的设备树和分区自动收集 A640 文件，不需要手工复制。真机 FirmwarePack 已确认包含 `a630_sqe.fw`（31,816 字节）、`a640_gmu.bin`（103,756 字节）、`a640_zap.mdt`、`a640_zap.b00`、`a640_zap.b01`、`a640_zap.b02` 和 `a640_zap.elf`。`UEFI source checkout/src/arch/arm64/boot/src/fwread.c` 已改为在只有 `qcom,kgsl-3d0` 时读取同节点的 `qcom,chipid`，从高字节推断 GPU 代际，并把 M1971 报为 `Adreno 640`；新 Loader 已编译通过，产物为 `UEFI source checkout/build/loader-16s/loader.efi`（262,656 字节，SHA-256 `9b872fe8693d26fae375ffdadc8d1e799d77460ad92f9f31871aa0303096ed0f`，仅用于编译检查，身份为 placeholder）。手机上现有 boot 分区仍是之前刷入的 0.8.1 UEFI 镜像，尚未用该 Loader 重新打包启动镜像。

## 检查结果

最终内核（`mach.development.bcm2837.cs48l32-dsp-r4`，与当前源码重构建产物一致）构建成功；`boards.py check`、97 项 `boards_test.py`、`tools/bootargs.py --check`、`geni_spi_test` 全部 8 个场景、`sound_driver_test` 的 32 个场景和 `speaker_driver_test` 的全部场景通过。

    3 boards, 3 SoCs: ok
    boards_test: 97 tests, OK
    Documentation/boot-args.md: up to date
    geni_spi_test: 8 scenarios, 0 failed
    sound_driver_test: 32 scenarios, 0 failed
    speaker_driver_test: all scenarios passed

UFS 专项主机测试中，`ufs_whitelist_test` 全部通过，`ufs_native_read_test` 的全部 16 个场景通过。`adreno_driver_test` 已同步 `zap_header()` 新接口和面板查询桩。完整 `workbench/run.sh` 仍有与本次音频修改无关的既有外围失败（FocalTech、MDT、backlight 等）。

按键、UFS、A640 GPU、ADSP 和 CS35L41 阶段已通过真机验证。CS35L41 的两颗芯片已完成 GENI SPI 识别、REVB0 errata、OTP map1 的 98 项校准、boost 配置、直接 ASP 路径播放控制；`sound=2` 已确认 GPIO137/138/142 全部跳变且 DSP 周期 0 错误，`sound=3` 已确认两颗功放 `GLOBAL_EN`/`PUP_DONE` 置位、无 fault、0 underflow，并在 -7.5 dB 测试音下保持 GPIO142 3,799 次跳变。用户已确认实际扬声器可听见该 1 kHz 测试音。CS35L41 DSP 保护微码（`cs35l41-dsp1-spk-prot-left/right.wmfw` 与系数文件）已接入并通过真机 `cs35l41_prot=1/2/3` 验证（默认正式播放路径仍为直接 ASP，可用 `cs35l41_prot=3` 开启保护路径）。

CS48L32 的 GENI SPI 识别 DEVID `0x48a32`、REVID `0xa0`、OTP `0x2`，DSP1 Halo v3 固件（587,132 字节）已在麦克风链路中每次完整加载并运行。ASP1 -> TERT_MI2S_TX -> AFE/ASM 采音链路已在真机通过（详见下方专节），`mic=4` 的 `/dev/darwin-mic` 已可供 Darwin 音频插件打开。CS35L41 保护微码（CSPL Halo v3）已通过真机加载、mailbox 和保护路由播放验证（需 `cs35l41_prot=3` 开启，直放 ASP 仍为默认回退路径）；CS35L41 保护微码在 `sound=3`（测试音）和 `sound=4`（Darwin `/dev/darwin-audio` 实时写入）两种场景均已真机通过（详见文末两节），直放 ASP 路径保留为默认与自动回退；其他待完成项包括保护模式人耳听感复核、A640 常驻 DarwinGPU、PM8150B 温度和 SRAM IMA、WCN3990 Wi-Fi（需先验证 MPSS/APCS 与 WLFW）、WCN3990 蓝牙。Mu-Silicium UEFI packaging 所需 SILICIUM_UEFI.fd、BootShim.bin 和 device-tree.dtb 仍缺失，本目录使用已验证可启动的 custom OpenDuet boot 镜像。

### 阶段 5 补充：CS35L41 扬声器保护微码（CSPL / Halo v3）

#### 1. 目标与参考来源

此前 CS35L41 播放走的是直接 ASP 路径（`DAC_PCM1_SRC = 0x08`），没有经过功放内部的 Halo DSP1 保护算法。本轮按原厂 `audio_cs35l41.ko`（反汇编核对，未复用 R175/Unixnu 代码）把 CSPL 扬声器保护链路接入 HAKIOS 内核，同时保留直接 ASP 路径作为自动回退。所有固件和系数均由 UEFI 的 FirmwarePack 从手机 `/vendor/firmware` 自动读取（`firmware-audio.txt` 中的 `cs35l41*` 通配符匹配），无需手工复制进内核镜像。

#### 2. 文件格式与关键参数（已通过真机读回交叉验证）

- **固件 `.wmfw`**：左声道 `cs35l41-dsp1-spk-prot-left.wmfw`（32,156 字节），右声道 `cs35l41-dsp1-spk-prot-right.wmfw`（32,156 字节）。
  - 头 40 字节：`WMFW`，header_len = 40，core = 4（Halo v3），格式版本字节 `data[11] = 3`。
  - 区头 8 字节（与 `cs48l32.c` 相同，注意第一遍实现曾把 `type` 当成大端字节 0，已修正为 `data[pos+3]` 为 type、`LE32 & 0xffffff` 为字偏移）：本固件共 11 个区，其中需要写内存的是 8 个（6 个 XM packed `0x11`、1 个 YM packed `0x12` 6,132 字节、1 个 PM packed `0x10` 19,480 字节），外加 2 个 `0xf2` 算法元数据区（不直接写内存），合计写入 **57,992 字节**。
  - packed 窗口基址：`XM_PACKED = 0x02000000`（地址步进 3）、`YM_PACKED = 0x02c00000`（步进 3）、`PM_PACKED = 0x03800000`（步进 5）。每个 32-bit 寄存器通过一条 10 字节 SPI 帧发送文件原始 4 字节（CS35L41 的 10 字节帧格式：4 字节大端地址 + 2 字节 0 + 4 字节数据）。
  - 控制寄存器基址 `0x02b80000`，`SYS_ID`（`0x025e0000`）读回 `0x68616c6f`（`"halo"`）。控制核寄存器为 `CCM_CORE_CTRL = 0x02bc1000`、`CORE_SOFT_RESET = 0x02b80010`、`INTPCTL_NMI_CTRL = 0x02bc6008`。
  - 加载后从解包 XM 窗口（`0x02800000`）读回的 10 个头字为 `040000 030000 000002 0400a4 000100 000035 000008 000000 000000 000001`（固件 ID `0x400a4`，版本 `0x100`），XM 字节偏移 `0x28` 处的算法列表为单算法 `id=0xcd, ver=0x110401, xm=0x8c/0x51, ym=0x9/0x7ee`，结束标记 `0xbedead`。
- **系数 `.bin`**：`cs35l41-dsp1-spk-prot-left.bin` / `-right.bin`（各 3,904 字节）。16 字节 `WMDR` 头（len=16，`data[11]=1`），每项 20 字节头（`u16 offset, u16 type, u32 alg_id, u32 version, u32 sample_rate, u32 length`）+ payload，按 `align4(pos + 20 + length)` 前进。
  - `type=0xfe00` 是文件路径注释（68 字节），跳过。
  - `type=0x06`（解包 YM，基址 `0x03000000`，注意不是 `0x03400000`）：`offset=0x198`、`length=4`，写到 `0x03000000 + (alg.ym_base + offset)*4 = 0x03000684`。
  - `type=0x12`（packed YM，基址 `0x02c00000`）：`offset=0x138`、`length=3756`，写到 `(0x02c00000 + (alg.ym_base + offset)*3) & ~3 = 0x02c003c0`。
  - 共写入 **3,760 字节**系数。另外在启动前按固件元数据写入默认校准值 `CAL_R=0`（偏移 `ym_base+7`）和 `CAL_AMBIENT=0x1c`（偏移 `ym_base+8`）。
- **左右固件分配依据**：原厂 `/vendor/etc/mixer_paths_meizu.xml` 的注释和路径（`amp-receiver-prot` 对应 `Protection Left`、`amp-speaker-prot` 对应 `Protection Right`），以及 FDT 中芯片 0 `audio-channel=8`、芯片 1 `audio-channel=9`。因此 **CS0（chip 0）加载 `-left`，CS1（chip 1）加载 `-right`**。

#### 3. 厂商 CSPL mailbox 与启动/停机时序（按 `audio_cs35l41.ko` 反汇编还原，非主线 Linux 版本）

- **CSPL mailbox**：
  - 清 `IRQ2_STATUS2`（`0x00010814`，注意不是 `0x10014`）的 `0x100000` 与 `0x200000` 位；
  - 解除 `IRQ2_MASK2`（`0x00010914`）bit 20 掩码；
  - 写命令到 `DSP_VIRT1_MBOX_1`（`0x00013020`）；
  - 每 1 ms 轮询 `IRQ2_STATUS2` 的 bit 21（`0x200000`），最多 6 次（正常 1–2 ms 内应答，`IRQ2_STATUS2 = 0x301f00` / `0x300000`）；
  - 清中断并恢复掩码，读 `DSP_MBOX_2`（`0x00013004`）作为固件状态。
  - 实测应答：`PAUSE`（cmd 1）→ 状态 `1`（已暂停）；`RESUME`（cmd 2）→ 状态 `0`（运行中）；`SPK_OUT_ENABLE`（cmd 7）→ 状态 `0`。
- **加载与启核时序**：
  1. `prepare_chip`（REVB0 errata、OTP map1 校准、boost）保持 `GLOBAL_EN=0`、静音。
  2. 写 `fs_errata`（`DSP1_RX1..8_RATE` 和 `TX1..8_RATE` 共 16 个寄存器全设为 1）。
  3. 写 DSP 监测源：`DSP1_RX5_SRC (0x4c50) = 0x28`（VPMON）、`RX6_SRC (0x4c54) = 0x29`（VBSTMON）、`RX7_SRC (0x4c58) = 0x3a`（TEMPMON）、`RX8_SRC (0x4c5c) = 0x3b`（RSVD）。普通音频输入在 mixer 中设 `DSP RX1/2 = ASPRX1/ASPRX2`（默认寄存器即 `0x08/0x09`）。
  4. 临时打开 `GLOBAL_EN` 和 `PLL_CLK_CTRL` bit16（DSP 时钟使能），软复位 core，写入全部 WMFW 区、读回算法表、写入系数。
  5. 恢复 PLL 配置并清 `GLOBAL_EN`（纯加载测试时保持不启核），启核测试/播放时写 `CCM_CORE_CTRL=0`、开 `PLL_CLK_CTRL` bit16、关 `NMI`（`0x02bc6008 = 0`）、写 `CCM_CORE_CTRL=1` 启动核心。
- **保护播放路由与回退**：
  - 使用 `cs35l41_prot=3` 时，`darwin_cs35l41_start()` 先配好 I2S 48 kHz/16-bit、PLL、槽位（chip 0 `0x100`、chip 1 `0x1`）和音量，再加载并启动两颗 CSPL DSP。
  - 接着按原厂 `main_amp_event` 执行 PUP patch、`PWR_CTRL1.GLOBAL_EN=1` 并等待 `PUP_DONE`（实测两颗芯片都是 0 ms 即 `status1=0x1c00000`），发送 `RESUME` 和 `SPK_OUT_ENABLE`，最后把 `DAC_PCM1_SRC` 切到 **DSP 模式 `0x32`**。
  - 若任一步失败，自动停机清理并回退到已验证的直接 ASP 路径（`DAC_PCM1_SRC = 0x08`）。
  - 停机时先静音、关 `GLOBAL_EN`、关 `AMP_EN`/`SP_ENABLE_RX`、恢复 `DAC_PCM1_SRC = 0x08` 和 PD patch，再对两颗芯片分别发送 `PAUSE`、清 `CCM_CORE_CTRL`、软复位、关 `PLL_DSP_CLK_EN`。

#### 4. 代码与启动参数改动

1. `drivers/board/cs35l41.c`：
   - 新增 `cs35l41_prot_validate_wmfw` / `cs35l41_prot_load_wmfw`（完整边界与地址范围校验后再写内存）、`cs35l41_write_raw` / `cs35l41_write_block`（支持 GENI SPI 与 GPIO bitbang 回退）。
   - 新增 `cs35l41_prot_load_bin`（解析 `WMDR` 块并写入 `0x03000000` / `0x02c00000` 窗口）、`cs35l41_prot_read_algs`（从 `0x02800028` 读取算法表）、`cs35l41_prot_mbox`、`cs35l41_prot_dsp_status`、`cs35l41_prot_stop_chip`。
   - 新增 `darwin_cs35l41_init()` 对 boot-arg `cs35l41_prot` 的处理，以及 `darwin_cs35l41_start()` 中的保护模式启动与自动 ASP 回退、`darwin_cs35l41_stop()` / `quiesce()` / `cs35l41_power_off()` 中按芯片位掩码 `prot_running_mask` 追踪并彻底停止两颗 DSP 核的逻辑。
2. `tools/boards.py`、`Documentation/boot-args.md`、`Documentation/features.md`：同步 `speaker-cs35l41` 的 `cs35l41_prot` 说明和生成文档。
3. `local evidence archive/make_staged_payload.py`：新增 `--stage 5-cs35l41-prot`、`--cs35l41-prot-mode {1,2,3}`，自动带 `firmware-audio.txt` 固件清单（通过 `--firmware` 传入）。

| 参数 | 作用 |
|---|---|
| `cs35l41_prot=1` | 在芯片 0 和芯片 1 上完整初始化、加载 WMFW + `.bin` 并读回固件头和算法表校验，**不启核**，然后清理并归还供电/引脚/时钟 |
| `cs35l41_prot=2` | 在 `1` 的基础上启动两颗 DSP 核，测试 CSPL `PAUSE`/`RESUME` mailbox，再完整停机回收 |
| `cs35l41_prot=3` | 配合 `sound=3`（测试音）或 `sound=4`（Darwin 写入）让扬声器走 **CSPL 保护 DSP 路径**；失败自动回退直接 ASP |

#### 5. 真机验证结果

- `cs35l41_prot=1`（日志 `stage5-cs35l41-prot-load-r2-live.log`）：两颗芯片 `SYS_ID` 均为 `0x68616c6f`，写入 8 个 WMFW 区共 57,992 字节，读回 unpacked header `040000 ... 0400a4 000100` 与算法 `0xcd`，系数 3,760 字节写入 `0x03000684` 和 `0x02c003c0`，输出 `PASS`。
- `cs35l41_prot=2`（日志 `stage5-cs35l41-prot-run-r1-live.log`）：两颗芯片 `CCM_CORE_CTRL=0x1` 启核成功，随后 `PAUSE` 返回 `status=0x1 (expected 0x1)`，`RESUME` 返回 `status=0 (expected 0)`，全部 `ack=1`，清理后 `PASS`。
- `cs35l41_prot=3`（最终验证日志 `stage5-cs35l41-prot-play-r3-live.log`，启动参数 `cs35l41_prot=3 adsp=1 battmgr=0 sound=3 sound_secs=3 sound_below=60 loader_return_after=35`）：
  - 两颗芯片均 `PUP_DONE`（`status1=0x1c00000`），`RESUME`（cmd 2）与 `SPK_OUT_ENABLE`（cmd 7）均 `ack=1 status=0`，日志确认 `CSPL PROTECTION PLAYBACK ACTIVE on both amplifiers (DSP path)`。
  - 1 kHz 测试音在 DSP 路径下播放约 3.15 s：159 个周期全部回收、**0 写错误、0 underflow**，`LEVEL DONE`（未触发回退，无 SMMU fault）。
  - 停机时两颗芯片的 `PAUSE` 均确认 `status=1`，停机读回 `STOP READBACK c0(CCM=0 PWR1=0 PLL=0x370) c1(CCM=0 PWR1=0 PLL=0x370)`，DSP 核、功放、电源全部干净关闭并返回 UEFI。
- 说明：保护 DSP 链路的路由、固件运行、mailbox 状态和底层数据流均已验证通过。由于播放时环境无人耳试听确认，本轮未把“保护模式音质听感”标为用户已确认，但软件链路和状态机已闭环。

#### 6. 主机侧测试

- `tools/boards.py check`：通过（`3 boards, 3 SoCs: ok`）。
- `tools/bootargs.py --check`：通过（`Documentation/boot-args.md: up to date`）。
- `workbench/boards_test.py`：97 项全部通过。
- `workbench/bootargs_test.py`：7 项全部通过。
- `sound_driver_test`、`speaker_driver_test`、`geni_spi_test`（仓库 `workbench/run.sh` 的 DRIVER_FLAGS 编译并逐场景运行）：全部场景通过，`failed=0`。

#### 7. 资产哈希（SHA-256）

| 文件 | 大小（字节） | SHA-256 |
|---|---:|---|
| `drivers/board/cs35l41.c` | 77,088 | `18df2c5c474ce586b93fffdae6bc07a56b8b8d1e83e12341528a5ba2cf18306c` |
| `tools/boards.py` | 148,757 | `a170b0ad90e3e4421c8750855d364703215359947810ba7fcec1122001fd7716` |
| `Documentation/boot-args.md` | 62,625 | `1ad6e76c370309999bd3454f3dabbbd6528cf0424cc36d4778757ee2475428bd` |
| `Documentation/features.md` | 6,198 | `cdb8ffcf316835ddc38d6798ab5258f689366af7cfad9d92146bbd18c426cdaf` |
| `make_staged_payload.py` | 15,116 | `4c86e38c9bab871a723a08d6235392be4b134c93bfd381579dd03685544739ce` |
| `run_prot_test.sh` | 1,478 | `137a2720a1b64e9f728a08b50c85214de0a538a2b0458b28d5b03af031faf2d3` |
| `mach.development.bcm2837.cs35l41-prot-play-r2` | 19,665,264 | `fd2e65716923804a0e740c92ae80cf5a79b463657980e674296766a58613243d` |
| `kernel-cs35l41-prot-play-r2-build.log` | 72,004 | `14f1acf16b7f7d1f253977bf5188af33ce684ec90bd01393d5377c1d8839ac74` |
| `prot-load-r2-test.bin` | 28,062,112 | `3fb5411b63333498a22f77979595d843828ab5a9fae072ded56146aec3e99442` |
| `prot-run-r1-test.bin` | 28,062,112 | `97aa1f5ef4d9ba6b59f7815fe63282ad11855500b051b54a92842bf76fa76cd2` |
| `prot-play-r3-test.bin` | 28,062,176 | `2d7207771f4d29a67d1412b3e6462ce73c0c06292bf656db44e38c9dc5c1a4fa` |
| `stage5-cs35l41-prot-load-r2-live.log` | 33,687 | `7295a47e15f18dbd8921c9e00878f40124e8f8c57f94cb30bb830c9cdb8bab96` |
| `stage5-cs35l41-prot-run-r1-live.log` | 114,826 | `418e8672607a606cc28c2d63c77c41bb7261b2154456435cf1b6cc1db52143e4` |
| `stage5-cs35l41-prot-play-r3-live.log` | 145,005 | `9f463a196dfbf465bf0f0e7bf04f2b4f98312ec335d7232031b30edf14d0fbf4` |

注：上表 `drivers/board/cs35l41.c` 等源码项相对 `kernel source checkout/`，其余载荷、日志与脚本相对 `local evidence archive/`。


## 阶段 5 保护微码 sound=4 验证与阶段 6 早期 QCA6390 PCIe 调查记录（已纠正）

### 1. CS35L41 CSPL 保护微码在 `sound=4`（Darwin 实时音频写入）下的真机验证

启动参数：`cs35l41_prot=3 adsp=1 battmgr=0 sound=4 sound_below=120 loader_return_after=45`，内存盘副本 `flashboot-sound4-prot.apfs` 的 `/etc/rc.jobs` 在启动 6 秒后运行 `/hakios/bin/raw_audio`（通过 `open("/dev/darwin-audio")` 写入 2 秒 1 kHz 正弦波， amplitude 12000）。

真机日志 `stage5-cs35l41-prot-s4-darwin-live.log` 确认：

- 起初功放关闭；当 watcher 收到第一笔非静音写入时，自动加载两颗芯片的 CSPL 保护固件与系数、启动 DSP1 核（约 880 ms 完成上电，第一笔非静音数据在 160 ms 后经保护 DSP 到达功放）。
- 两颗芯片 `GLOBAL_EN=1` 后 `PUP_DONE` 置位，CSPL `RESUME`（cmd 2）和 `SPK_OUT_ENABLE`（cmd 7）均 `ack=1 status=0`，随后切到 `DAC_PCM1_SRC=0x32`，日志打印 `CSPL PROTECTION PLAYBACK ACTIVE on both amplifiers (DSP path)`（未回退到直放 ASP）。
- 播放与自动关闭统计：feeder 共写入 **1,716 个 DSP 周期**（0 发送失败），回收 **1,708 个**（0 错误、**0 underflows**）；Darwin 写入 **87,968 帧全部送往 DSP、0 帧被丢弃**，输入峰值 11,999（满量程的 36%），`sound.c` 内置 limiter 与 200 Hz 高通工作正常。
- 静音 3 秒后 watcher 自动关闭功放并停 DSP：两颗芯片的 CSPL `PAUSE` 均 `ack=1 status=1`，停机读回 `STOP READBACK c0(CCM=0 PWR1=0 PLL=0x370) c1(CCM=0 PWR1=0 PLL=0x370)`。随后 stream、COPP、周期内存、MI2S 端口、1.536 MHz 位时钟、TLMM 引脚和 SMMU context 3 全部恢复原状。
- 说明：保护路径的加载开销约 0.8 秒，对 `sound=4` 短时通知音会产生可感知的起播延迟，但启停状态机和清理完全稳定。若后续追求即时启停，可改为「DSP 常驻运行、启停时只发 CSPL `PAUSE`/`RESUME` 而不断电卸载固件」。

### 2. 阶段 6 早期 QCA6390 PCIe 调查（已纠正，不是 M1971 Wi-Fi 主线）

本节保留早期把实时设备树中的 `qcom,cnss-qca6390` 当作实物 Wi-Fi 的调查过程。后续复核原厂模块和同 SM8150 真机移植后，已确认 M1971 使用 WCN3990/ICNSS，经 MPSS 的 WLFW 服务启动；PCIe0 链路始终未训练成功，因此本节下述供电尝试和 `wifi_pcie` 结论只作为失败方向记录，不能再作为后续适配路线。

#### 2.1 接线与资源（来自本机实时设备树 `m1971-live.dts`，已核对）

- 早期调查把实时树里的 `qcom,cnss-qca6390` 当成了实物外挂 PCIe Wi-Fi。后续对原厂 `qca_cld3_wlan.ko` 的完整符号表、ICNSS 节点和同 SM8150 真机项目的复核已确认：M1971 实际是 **WCN3990 + ICNSS/SNOC**，本身也不是现有 `wifi.c` 面向的 WCN6750。下面保留 PCIe0 寄存器记录，供解释为什么该方向失败。
- `qcom,cnss-qca6390` 参数：`wlan-en-gpio` = **GPIO169**，`qcom,wlan-rc-num = 0`，SMMU 映射基址 `smmu_iova_base` 区域在 `0xa0000000`。同机还有 `qcom,icnss@18800000` 节点（`reg` 含 `0x18800000` 大小 `0x800000`，`iommus = <0x26 0x640 0x01>`，保留内存 `pil_wlan_fw_region@8bc00000` 地址 `0x8bc00000` 大小 `0x180000`）。
- **PCIe0 控制节点寄存器**：
  - `parf = 0x1c00000`（长 `0x4000`），`phy = 0x1c06000`（长 `0x1000`），`dm_core`（DBI）`0x60000000`，`elbi = 0x60000f20`，`iatu = 0x60001000`，`conf`（ECAM）`0x60100000`（长 1 MiB）。
  - 引脚：`perst-gpio` = **GPIO35**（低有效），`clkreq` = **GPIO36**（mux 功能名 `pci_e0`，拉高上拉），`wake-gpio` = **GPIO37**。
  - GCC 偏移：`GDSCR` = `0x6b004`（初始 `0x222001`，软件 collapse）；BCR 复位 = `0x6b000`（core）与 `0x6c01c`（PHY BCR，另有共享 `0x6f000`）；分支时钟 CBCR：`0x6b010`（slv_q2a）、`0x6b014`（slv_axi）、`0x6b018`（mstr_axi）、`0x6b01c`（cfg_ahb）、`0x6b020`（aux）、`0x6b024`（pipe）、`0x8c00c`（clkref）、`0x6f004`（phy_aux）、`0x6f02c`（refgen）。初始测量中 19.2 MHz `clkref` 与 `refgen` 已由固件开启（CBCR=1），其余 PCIe 时钟关闭（`0x80000000`），上电清 GDSCR bit0 后 GDSCR 变为 `0xf8222000`（但未等到 bit31 硬件就绪，所以清 CBCR 后依然没起振）。
  - PHY 初始化表：设备树 `qcom,phy-sequence` 为 **96 个 `<offset, value, 0>` 三元组**（已完整提取内嵌在 `drivers/board/wifi_pcie.c` 的 `pcie0_phy_seq[]`）。偏移相对于 **PHY 基址 `0x1c06000`**：`0x840` 为 PCS `POWER_DOWN_CONTROL`（值 3 下电），`0x844` 为 `START_CONTROL`（最后一项写 `3` 启动 SERDES+PCS），`0x814` 为 `PCS_STATUS1`（bit 6 `PHYSTATUS` 清 0 表示 PHY 就绪）。
- **QCA6390 与 PCIe0 供电**（全部挂在 RPMh VRM 命名空间，PMIC 侧 `owner = 4`，即 APPS 并非这些 SPMI 通道的属主）：

| 用途 | RPMh 名称 | command DB 地址 | 默认电压（SPMI 实测） | 实测初始使能 |
|---|---|---|---|---|
| QCA6390 CX/MX 核心 | `ldoa1` | `0x00040800` | 752 mV | 关 |
| PCIe0 0.9V 供电 | `ldoa5` | `0x00040b00` | 880 mV | 开（共享常开） |
| QCA6390 1.8V XO | `ldoa7` | `0x00041f00` | 1800 mV | 关 |
| QCA6390 RFA 1.3V | `ldoc2` | `0x00041d00` | 1200 mV（目标 1300） | 开（共享） |
| PCIe0 1.8V 供电 | `ldoc3` | `0x00041e00` | 1808 mV | 关 |
| QCA6390 3.3V 主电 | `ldoc11` | `0x00041a00` | 3312 mV | 关 |

#### 2.2 实测结果与阻塞原因（`wifi_pcie=1/2`，日志 `stage6-wifi-pcie1-*.log` / `stage6-wifi-pcie2-*.log`）

1. `wifi_pcie=1`（纯只读调查）稳定通过：成功读出全部 29 个 PMIC LDO 的 SPMI 电压/模式/使能/owner（owner 均为 4）、RPMh 命令数据库资源和 GCC 时钟/GDSC 状态。
2. `wifi_pcie=2`（上电链路探测）目前**卡在 QCA6390 核心与 PHY 供电开启**：
   - 通过 `smpa4` 已验证的同一套 `tcs_offset = 0xd00` RPMh 发送机制，向 `ldoa1`（`0x40800`）写 `VRM_ENABLE` 或 `VRM_VOLTAGE` 时**间歇性或持续超时（`no answer`）**；超时后的后续 RPMh 事务也常跟着超时。
   - 改用一次 TCS 写入后不等 RPMh 应答中断、改为延时后用 **SPMI 只读读回 `ENABLE` 状态**来验证：结果只有原本就开着的 `ldoa5`/`ldoc2` 为 1，`ldoa7`、`ldoc3`、`ldoc11` 全部仍为 0。写带非零数据的 `VOLTAGE` 命令后甚至出现过 SPMI 直接写非本系统 owner 的 LDO 通道导致 SPMI 控制器挂死的情况（已重启手机恢复；**结论：严禁直接 SPMI 写 `owner != 0` 的 LDO 通道**）。
   - 供电未全部开启时去写 GDSCR/PHY，GDSC 未能达到上电状态，PCIe 分支时钟 CBCR 保持关闭（`0x80000000`），链路自然无法训练。
   - **判断**：这 6 个 LDO 在 M1971 上属于受 AOP/固件或特殊互锁管理的供电轨（例如 GPIO169 `WLAN_EN` 或专用 `xob` 触发链路），需要在调 RPMh VRM 前先正确拉特定 GPIO 或发 AOP 消息，且写电压时 LDO 的编码/模式与设备树 `qcom,supported-modes = <0x02 0x04>` 有关。建议下一步查原厂内核（Meizu M1971 `android_kernel_meizu_msmnile` 或 Linux `drivers/power/supply/qcom` / `icnss` 驱动源码）里 `icnss` 对这几条 LDO 的精确开关序列，以及 `GPIO169`（`wlan-en-gpio`）在 `ldoa1`/`ldoc11` 上电时序中的位置。
3. **固件形态问题也需在供电打通后确认**：
   - UEFI 从本机分区读到的 `FirmwarePack` 包含 `wlanmdsp.mbn`（4,071,144 字节）和 34 份不同 `bdwlan.*`，但没有 upstream ath11k 期待的 `amss.bin`、`m3.bin`、`regdb.bin`。
   - 原厂模块文件名虽然是 `qca_cld3_wlan.ko`，但实际同时支持 QCA6290/WCN3990 的 SNOC 路径；复核符号表未发现把本机当成 QCA6390 MHI 设备的依据。M1971 的 `wlanmdsp.mbn` 由 MPSS 经 TFTP 读取，再暴露 WLFW 服务，而不是 PCIe BMI 下载。后续参考上游 `ath10k` 的 WCN3990 SNOC/QMI 实现，不再继续扩展 `ath11k` PCIe 假设。
   - 同 SoC 的 `hakios-xnu-kernel-vayu` 已在 iOS 16.5 上验证 WCN3990 被动扫描、WPA2 连接和 HTTPS，`hackios-raphael` 记录了 Wi-Fi 搜索、连接、上网以及与蜂窝共存；两者的地址仍需按 M1971 自己的设备树重取。

#### 2.3 新增的 `wifi_pcie` 诊断代码

- 新增 `drivers/board/wifi_pcie.c`（在 `drivers/board/drivers.c` 中由 `darwin_wifi_pcie_init()` 启动，在 `kernel/patches/0001-build.patch` 中注册 `bsd/dev/board/wifi_pcie.c`），boot 参数 `wifi_pcie=1`（只读调查）和 `wifi_pcie=2`（受控上电与清理，已写明失败回退清理逻辑），不影响不带 `wifi_pcie` 参数的正常启动。
- 构建注意：本机 WSL 里默认 `/usr/bin` 的 clang 是 18，而 `xnu-12377` 的 `bits.h` 需要 `__builtin_clzg`（Clang 19+），改 Makefile/patch 触发全量重编时必须显式传 `XNU_CLANG_DIR=/usr/lib/llvm-20/bin` 给 `kernel/build.sh`。

### 3. 本轮新增资产 SHA-256

| 文件（相对路径） | 大小（字节） | SHA-256 |
|---|---:|---|
| `drivers/board/wifi_pcie.c` | 26,905 | `ba5bd1e96b5b5e5e0138ea8c0384dbb83191141f6149e3ed5d2ee560d3c36ce6` |
| `drivers/board/drivers.c` | 7,935 | `b8056f0ba4c8374359555d6322b5bfa7250058b0d72f30d079ea84c11196fa7a` |
| `kernel/patches/0001-build.patch` | 23,072 | `13df5b8fe9e8f2715a4302b8bda1bf275237d5d2cf0431a36e0867379098286b` |
| `Documentation/boot-args.md` | 63,025 | `7b02b3a88a86017dd28d62999c1c1c42d48b0e3dda732419c747dcd5f8fa7fad` |
| `make_staged_payload.py` | 15,536 | `9b61960f4da6318040e154d5361cf848cf2680c278fd76f4a8500b35fb0cab6c` |
| `mach.development.bcm2837.cs35l41-prot-s4` | 19,681,992 | `158648c3433222f03e143941f245ff6cd5a2b2c359ea8cfddce171fa84317b1e` |
| `prot-s4-darwin-test.bin` | 28,078,880 | `04de351b9eb5a05f2e792c1e89561949844fc423e88aaee81b6f7eab3e545eee` |
| `stage5-cs35l41-prot-s4-darwin-live.log` | 151,638 | `8b5992cd056e113d8dd2e02afc5beacb22bc36c7f8bda5cf16e5d3fce68a579e` |
| `flashboot-sound4-prot.apfs` | 4,194,304 | `427bf9cbe6d6a277a9d180c3d2809a73bef5fbb93e7cbcd348dd422120663a80` |
| `stage6-wifi-pcie1-r14-live.log` | 37,646 | `02a9dcc8e2ec43fbd9c9417f1d6850b5aaf00b01d6ebe9b12c151cd2f8e963dc` |
| `stage6-wifi-pcie2-r13-live.log` | 5,821 | `c8735259da0500b59b77ffe0fd59a4e1fb22b664816fdb9eeb766312a7d48ce5` |
| `stage6-wifi-pcie2-r12-live.log` | 53,404 | `adbcda4ca8fcde96f6087e8b84d8d7d4a6cffbeb71916d84967173518af6091e` |
| `kernel-cs35l41-prot-s4-build.log` | 72,006 | `31d530c2a6bbe14498aeb2ff0e6a3a1491e54f86f625f131e006a6ffd158bd2f` |
| `kernel-wifi-pcie-r2-build.log` | 87,191 | `868b0e5379285ffa988d6ff8dfc27249d4c45b592039deea9e1c7d2d88bcf081` |

上表源码项相对 `kernel source checkout/`，其余相对 `local evidence archive/`。

## 阶段 6 重开：同 SM8150 真机参考与 MPSS/ICNSS 修正

### 1. 同处理器参考项目

| 项目 | 机型 | SM8150 相关结论 | 可复用范围 |
|---|---|---|---|
| [`nomorecoolnicknames/hackios-xnu-kernel-vayu`](https://github.com/nomorecoolnicknames/hackios-xnu-kernel-vayu/tree/vayu)（`vayu`，`470f9303349088aeca49bad06106ef6b1f8500ec`） | POCO X3 Pro（SM8150-AC） | 文档记录 WCN3990 经 modem DSP 的 Wi-Fi 已可被动扫描、WPA2 连接和 HTTPS；蜂窝可达 LTE 注册和 IPv4，但 IPA 下行未完整。 | `vayu_pas.c`、`vayu_modem.c`、`vayu_wifi.c` 的启动顺序、APCS/GLINK/SMP2P 约定、RMTFS/TFTP/QMI 交互与排错方法。 |
| [`nomorecoolnicknames/hakios-sm8150`](https://github.com/nomorecoolnicknames/hakios-sm8150/tree/main)（`413cf851a7017e6d9d2d4cca73ff11aef1b076d2`） | POCO X3 Pro 的 SoC/board 数据包 | `soc.dtsi` 给出 SM8150 的 APCS、SMEM、RPMh、SMMU stream `0x640` 与 WCN3990 固件接口。 | 核对形状和寄存器约定；M1971 的 modem 内存和板级引脚仍从本机实时 FDT 取得。 |
| [`yfl520/hackios-raphael`](https://github.com/yfl520/hackios-raphael/tree/56b4ec4368e3cdfc2131592796d379806f52b82d)（`56b4ec4368e3cdfc2131592796d379806f52b82d`） | Redmi K20 Pro / K20 Pro 尊享版（SM8150，iOS 16.5） | README 记录蓝牙音箱播放、重连和 Wi-Fi 共存；main 中现行 BT 源文件又标记 `Not hardware-validated`。源码是 POSIX H4，不能作为 iOS 27 H4BC host 实现依据。 | 只核对 SM8150/WCN3990 UART、GPIO 43–46、SoC ID `0x40010224` 与 `crbtfw21.tlv` / `crnv21.bin` 选择；不移植其 transport、BlueTool stand-in 或 vendor-command shim。 |

两个真机项目采用相同核心顺序：

1. 用 TrustZone PAS image 4 启动 MPSS/modem；M1971 APCS 为 `0x17c0000c`，AOP bit 0、modem GLINK bit 12、modem SMP2P bit 14。
2. MPSS 从 QRTR RMTFS（QMI 14）和 TFTP（QRTR 4096）读取 `wlanmdsp.mbn`、MCFG 与 `.jsn` 保护域表。
3. MPSS 暴露 WLFW（QMI 0x45）和 ICNSS indication/MSA/board-data QMI 服务。
4. 主 AP 侧用 ath10k WCN3990 SNOC 驱动初始化 CE/SMMU（stream `0x640`、mask 1），在 `FW_READY` 后进入扫描/连接。

### 2. 作废改动说明（以下探针改动已全部撤回，手机上的官方 UEFI 0.8.1 未被刷写）

> **更正（阶段 6 正式推进时核对）**：本节原先记录的 `drivers/board/wifi_pcie.c` 的 `wifi_icnss` 段、`drivers/board/mpss.c` 的 SM8150 临时改写、`UEFI fwread.c` 收集 modem 固件的改动，以及 `tools/boards.py` 中缺 `FEATURE_NEEDS` 的旧 `modem-sm8150` 写法，均已**全部撤回**。当前手机 `boot` 分区里运行的仍是官方原版 **UEFI 0.8.1**（手机 ADB `shell info` 正常，未刷入任何自制 Loader 或测试 boot 镜像）。
>
> 下面 2.1–2.3 仅保留当时构建产物的历史哈希供追溯，**不再代表当前源码状态**；当前源码状态以文末“阶段 6 正式推进”节为准。

#### 2.1 历史构建记录（作废，代码已撤回）

- `drivers/board/wifi_pcie.c`：
  - 删除 `wifi_icnss=1/2` 的 SMEM 扫描、ICNSS MMIO 与 RPMh LDO 写路径；这两个模式现在明确拒绝执行，避免再次挂死。
  - 保留 `wifi_icnss=3`，只做只读 TrustZone PAS 查询和 FirmwarePack 中 `wlanmdsp.mbn` 的检查；查询结果只统计 SMC `status==0 && answer!=0` 的项。
- `drivers/board/board.h`、`tools/boards.py`、`Documentation/features.md` 与 `arch/arm64/boot/dts/m1971/board.dts`：
  - （历史作废写法，已撤回并按官方七处规范重做）新增 `DARWIN_HAS_MODEM_SM8150` / `modem-sm8150`。
- `drivers/board/mpss.c`：
  - 新增 SM8150 分支；从本机 SoC 数据读取 AOSS、APCS、SMEM、hwlock、RPMh cmd-db/RSC/TCS offset，不再使用 SM7325 的 `0x80900000` / `0x80860000`。
  - 新增 APCS 模式：AOP bit 0、modem GLINK bit 12、modem SMP2P bit 14；APCS 模式不访问不存在的 per-client `IPCC_RECEIVED/ENABLE` 窗口，改为轮询 SMEM SMP2P。
  - M1971 modem 内存为 `0x8d800000 / 0x09600000`，PAS ID 4，SMEM host 1，item `428/435`，crash item 421。
  - `modem.mdt` 在本机为 9,260 字节；`step_firmware` 允许超过一页的 MDT，`step_header` 按页数分配、复制并刷完整 header。
  - M1971 RMTFS buffer 默认 `0x98900000`（`cdsp_regions@98900000` 内 2.5 MiB），默认不把 NAV VMID 拉入共享清单；仍可用 `modem_buffer=` 或 `modem_no_nav` 覆盖。
  - `servreg_load()` 与 TFTP 读取增加 FirmwarePack 回退；TFTP 按请求路径的 basename 在 pack 中查找。
  - `modem_step=1..11` 驱动入口支持 `modem-sm7325` 或 `modem-sm8150`。SM8150 默认不把旧 SM7325 IPA 固件加载当作 MPSS 启动前提；需要测试 IPA 时显式传 `modem_ipa_fw=1`。
- UEFI `src/arch/arm64/boot/src/fwread.c`：
  - 不再排除 `modem`；自动收集 `modem.mdt`、`modem.b*`、`wlanmdsp.mbn`、`.jsn`、`mbn_hw.dig`、`mbn_sw.dig`、`mcfg_hw.mbn`、`mcfg_sw.mbn`。
  - MCFG 目录深度提高到 8，适配 `image/modem_pr/mcfg/configs/mcfg_sw/generic/...` 的嵌套路径。
  - 以 M1971 的模空间文件估算新增约 31 个 `modem.*`、约 74 MiB；Loader 上限 192 文件、160 MiB，满足需要。
- `make_staged_payload.py` 新增 `6-modem-step1` 至 `6-modem-step11` 诊断阶段参数，自动添加 `modem_step=N modem_pause=0`。

### 3. 构建结果

| 产物 | 大小（字节） | SHA-256 | 状态 |
|---|---:|---|---|
| `kernel source checkout/drivers/board/mpss.c` | 289,780 | `fec6e19da8e86853eff1ebb35359dc5876ae8a6465c6617dc25fd894468c30c4` | 已编入内核 |
| `kernel source checkout/drivers/board/wifi_pcie.c` | 26,154 | `ee422daf85e9d668325723acf4fafd996b5e0cd184668f0e1013664caf182021` | 已编入内核 |
| `UEFI source checkout/src/arch/arm64/boot/src/fwread.c` | 32,869 | `ffd58b21200249d052c9c41cd662776970b87c1cd18171a4544c28d7db3454b9` | 已重建 Loader |
| `UEFI source checkout/mpss-16s/EFI/BOOT/BOOTAA64.EFI` | 264,192 | `2f2c5356b6a1db50e15fb840b3a66d252ed61f6babe18165c5a5dc216c3c6d67` | 仅 placeholder identity；测试 payload 自带上机 identity |
| `UEFI source checkout/mpss-16s/UEFI-16s-0.8.1-modem.img` | 100,663,296 | `22134e774b3f19e1df8b2e9fbb46c91328bba9820c39facb7612f2f500bd41f9` | 可用 `fastboot boot` 从 RAM 启动 |
| `local evidence archive/UEFI-16s-0.8.1-modem.img` | 100,663,296 | `22134e774b3f19e1df8b2e9fbb46c91328bba9820c39facb7612f2f500bd41f9` | 同上，已复制到输出目录 |
| `mach.development.bcm2837.modem-apcs-r1` | 19,682,520 | `4526ef42c3746e718fa286f544e0f03c7c8439ed57e866733c7e9432100f0391` | 内核构建成功 |
| `run-payload-stage6-modem-step1-kernel.bin` | 28,079,360 | `1c723e79194e51afdd193911885acc9abfa92b03e906a4d8d014a1251d2891fe` | 待真机执行 |
| `make_staged_payload.py` | 16,315 | `da802dcbbb0f37c592fd7e9eaf8d38f101dfe49b7298e1a44fb14b8833aad3a1` | 语法检查通过 |

### 4. 当前验证边界与下一步

- 本轮代码和两个镜像构建通过；`tools/boards.py check` 通过（3 boards, 3 SoCs）。
- 真机在本轮构建期间已从 USB ADB 断开，因此 `modem_step=1` 尚未在新内核上重测；不得把本轮源码修改写成“真机已通过”。
- 手机重新进入 UEFI 后，先 `fastboot boot local evidence archive/UEFI-16s-0.8.1-modem.img`，再通过 UEFI ADB 推送 `run-payload-stage6-modem-step1-kernel.bin`，确认：
  - `mpss: 1: APCS shared mailbox ... IPC register ...`；
  - `mpss: 1: our SMP2P item (428)` 与 `read our partition ... (0x86000000)`；
  - `mpss: step 1: done` 且 `mpss: over after step 1`。
- step 1 通过后再依次跑 `modem_step=2`、`modem_step=4`、`modem_step=7`、`modem_step=9..11`；确认 FirmwarePack 中 `modem.mdt/b*`、`wlanmdsp.mbn`、MCFG、`.jsn` 被 Loader 自动装入，再由 MPSS 从 TFTP 读取。
- 只有 WLFW 服务 0x45 真机出现后，才进入 ICNSS/ath10k WCN3990 SNOC 驱动适配；目前 Wi-Fi 扫描、连接和蓝牙仍未验收。

## 阶段 6 正式推进：按官方顺序打通 MPSS → RMTFS/TFTP → `wlanmdsp.mbn` → WLFW（QMI `0x45`）

本轮严格按官方 `porting.md` 第 5、6 步与 `writing-a-driver.zh.md` 的“把写死的常量改成数据”流程推进，不使用自加探针，不刷写任何分区，不修改手机上已刷入的官方 UEFI 0.8.1。所有测试均通过 UEFI 内置 USB ADB 推送 RAM 载荷（`/ram/run-payload.bin` + `start`），测试结束后返回 Loader 或由 Loader 停止清理。

### 1. 为什么阶段 6 先做 MPSS

M1971（SM8150）的实际 Wi-Fi 是 **WCN3990 + ICNSS/SNOC**（`qcom,icnss@18800000`，SMMU stream `0x640`/mask `1`，保留固件区 `pil_wlan_fw_region@8bc00000`/`0x180000`），其 `wlanmdsp.mbn` 作为保护域运行在 **MPSS（modem 子系统，PAS ID 4）** 上，Wi-Fi 控制服务 WLFW（QMI `0x45`）由 MPSS 提供。因此官方路径的依赖链是：

`MPSS 启动（官方 mpss.c） → RMTFS（QMI 14）/ TFTP（QRTR 4096） / servreg（QMI 0x40） → 加载 wlanmdsp.mbn → WLFW 0x45 上线 → ICNSS/SNOC（CE/HTC/WMI）扫描与连接`。

官方仓库目前只带 `wifi-wcn6750`（WPSS/ath11k AHB）驱动，没有 WCN3990 SNOC 驱动；本轮先把前半段（MPSS 与 WLFW 服务上线）在真机打通并验收。

### 2. 代码修改内容（全部按官方规范）

1. **Feature 与板级数据段（按“Adding a kind of data”七处同步）**
   - `drivers/board/board.h`：新增 `DARWIN_HAS_MODEM_SM8150 = 1u << 27`，并在 `struct darwin_board` 中新增 `mpss` 结构（`memory`、`memory_size`、`apcs_glink`、`apcs_smp2p`、`crash_item`、`cx_rail`）。
   - `tools/boards.py`：`BOARD_SCHEMA` 新增 `modem` 段 schema；`FEATURE_NEEDS['modem-sm8150'] = ('rpmh', 'ipc')`；`FEATURE_NEEDS_OF_BOARD` 指向 `modem`；`FEATURE_BOOTARGS` 与 `table_text()` 同步生成 `.mpss` 初始化。
   - `arch/arm64/boot/dts/_template/board.dts` 与 `arch/arm64/boot/dts/README.md`：补充 `modem { }` 段各键说明（官方 `boards_test.py` 要求模板与 README 同步）。
   - `Documentation/features.md`、`Documentation/drivers.md`、`Documentation/boot-args.md`：由官方 `tools/boards.py features` 与 `tools/bootargs.py --write` 重新生成。
   - `arch/arm64/boot/dts/m1971/board.dts`：`features` 加入 `"modem-sm8150"`，并新增：
     ```dts
     modem {
         memory = <0x8d800000>;
         memory-size = <0x09600000>;
         apcs-glink = <12>;
         apcs-smp2p = <14>;
         crash-item = <0x1a5>;
         cx-rail = <1>;
     };
     ```
     数据来源本机实时 FDT：`qcom,mss@4080000`（`pas-id = 4`、`smem-id = 0x1a5`）、`reserved-memory/modem_region@8d800000`（`0x8d800000`/`0x9600000`）、`smp2p-modem`（syscon `0x17c0000c` bit 14，`0x0e`）、`glink/modem`（mbox `<0xb1 12>`，即 APCS bit 12）。

2. **`drivers/board/mpss.c` 的 SoC 通用化与 SM8150 适配**
   - **地址全部取板级表**：`aoss.phys`、`ipcc.phys`、`smem_phys`/`smem_size`、`rsc.phys`、`rsc_tcs_base`（`rpmh.tcs-offset`）、`cmd_db_phys`/`cmd_db_size` 优先从 `darwin_board()->ipc` / `rpmh` 读取；`soc_override()` 显式参数仍可覆盖。`cmd_db` 边界判断由固定 `0x20000 - 0x1000` 改为动态 `cmd_db_size`（修复 M1971 `cmd-db-size = 0x1149` 时误拒 `mss.lvl` 的问题）。
     - 实测发现一次漏改：`ipcc.phys` 最初未从板级表赋值（保持 SM7325 默认 `0x408000`），step 1 读 `0x40800c` 触发总线挂死，补上 `ipcc.phys = b->ipc.ipcc` 后立即通过。
   - **APCS 门铃模式**：当 `soc.ipc.apcs == 1`（如 M1971 `ipc { apcs = <1>; }`）时，所有对 modem/AOP 的 SMP2P 与 GLINK 门铃统一经 `doorbell_ring()` 写 APCS IPC 寄存器（`ipcc.phys + 0x0c`，bit 0 给 AOP，bit 12 给 GLINK，bit 14 给 SMP2P）；APCS 模式不再读写 `IPCC_RECEIVED/ENABLE/DISABLE/CLEAR` 中断寄存器，DSP 状态改由轮询 SMEM 获取（与已在 M1971 验证过的 `adsp.c` 一致）。
   - **跨页 `modem.mdt` 头与 FirmwarePack 回退**：`step_firmware()` 去掉 `size <= PAGE_SIZE` 的单页限制（本机 `modem.mdt` 为 9260 字节）；`step_header()` 按页向上取整分配 header 内存并刷缓存，传给 TrustZone `PAS_INIT_IMAGE` 后立即释放。TFTP 读请求和 `servreg_load()` 在 `root_file()` 找不到文件时回退查 Loader 的 `FirmwarePack`（按 basename 查找，明确区分静态内存不 `kfree`，servreg JSON 复制后使用）。
   - **GLINK 本端队列 item 479**：官方原代码只在 step 6 建 SMP2P item 428，假定 item 479 已由 Android 分配，导致 step 8 `glink_find()` 报 `ours 0 of 0 bytes` 失败。参照已在 M1971 验证的官方 `adsp.c` 写法，在 `step_our_item()` 中若 item 479 不存在则创建 16 KiB（`0x4000`）并清零。
   - **RPMh 供电安全**：M1971 的 `cx.lvl` 与 UEFI、显示、UFS 共享，`cx-rail = <1>` 时释放代理电压请求只撤 `mss.lvl`，绝不把共享的 `cx.lvl` 投票降到 0（TCS 命令数按实际有效条数写入 `TCS_ENABLED`/`TCS_WAIT_FOR_DONE`）。
   - **IPA 固件与 QMI 适配（M1971 MPSS 的硬依赖）**：真机确认 M1971 的 MPSS 内置 IPA/GSI 初始化，若不预先启动 IPA 固件会在 `ipa_hal.c:5890`（`GSI CHID 1`）断言崩溃。
     - IPA 固件名 `soc_ipa_fw` 支持从 Loader `FirmwarePack` 读取 `ipa_fws.mdt` 与 `ipa_fws.bNN`（本机 vendor 分区 `/firmware/` 下，PAS ID `0x0f`，保留区 `pil_ipa_fw_region@98700000` 大小 `0x10000`），支持 `soc_ipa_fw_size` 参数。
     - 新增 `modem_ipa_pas_only=1`：只开 IPA RPMh 时钟并用标准 TrustZone PAS（`INIT_IMAGE`/`MEM_SETUP`/`AUTH_AND_RESET`）启动 `ipa_fws` 到 `0x98700000`，不碰 IPA 的 SMMU 或 MMIO 寄存器（避免越界 SMMU 映射引发硬重启）；结束时同样 `PAS_SHUTDOWN` 并释放时钟投票。
     - 非 SM7325 默认不加载 SM7325 的 `yupik_ipa_fws`，也不预建 SM7325 的 IPA item 497（`modem_ipa_item=0` 为官方参数；另支持 `modem_ipa_item_size`）。
     - 官方 `ipa_init_driver()` 原先给 Q6 的 `modem_mem_info`（TLV `0x16`）写死 `size = 0x800`（2048 字节），导致 modem 报 `hw_mem_total_size <= cfg->q6_mem_size failed: requirement 2048, 3304`。现按本机 IPA 4.11 分区表（从本机内核 `ipa3_init_q6_smem` 常量表核对）在 `modem_ipa_pas_only=1` 下向 modem 下发 `modem_header` `0x688..0x7c7`、处理上下文 `0x7d0..0x9cf`、Q6 内存 `0x13f0` 起 `0x100c`（4108 字节，支持 `modem_ipa_q6_size` 覆盖），并提供 Q6 过滤表 SMEM item 497 大小 `0x2000`（8192 字节，真机中 modem 自己分配 497 时正是 8192 字节）。
   - **服务注册表（pd-mapper / SERVREG）补全**：`servreg_load()` 的 JSON 列表补入 `modemuw.jsn`（已在 Loader FirmwarePack 中）。此前 modem 通过 servreg 询问 `kernel/elf_loader` 位置时我们回答 0 个 domain，modem 因此从不启动 `wlan_pd` 加载 Wi-Fi 固件。补入后 `kernel/elf_loader`、`wlan/fw` 正确映射到 `msm/modem/wlan_pd`（instance 180）。

3. **Loader FirmwarePack 清单（利用现有官方 UEFI 0.8.1 自动读取分区，不改 UEFI）**
   - `local evidence archive/firmware-modem.txt`：在原有触控/蓝牙/GPU 清单上加入 `modem.mdt`、`modem.b*`、`*.jsn`、`wlanmdsp.mbn`、`mbn_*.dig`、`ipa_fws.mdt`、`ipa_fws.b*`。
   - 实测现有官方 UEFI 0.8.1 Loader 自动从本机 `vendor`（ext4）、`modem`（FAT16）、`bluetooth`（FAT16）、`dsp`（ext4）分区收集 **130 个文件、99,568 KiB（约 97.2 MiB）** 的 FirmwarePack，未向手机写入任何固件文件。

### 3. 真机分步验证结果

| 步骤 / 场景 | 启动参数（增量部分） | 真机结果 | 日志 |
| --- | --- | --- | --- |
| MPSS step 1（只读） | `modem_step=1 modem_pause=0` | SMEM `0x86000000` 与 AP/modem 分区（`0x860e9000`，`0x7c000` 字节）读取成功；APCS IPC `0x17c0000c` 读取正常；`step 1: done`、`nothing written` | `stage6-modem-sm8150-step1-r2-live.log` |
| MPSS step 2（只读） | `modem_step=2` | `modem.mdt`（9260 B，31 个加载段，77,251,515 B 分段）完整且落在 `0x8d800000`–`0x96e00000`；4 个 RMTFS 分区（`modemst1`、`modemst2`、`fsc`、`fsg`）全部只读装载成功（4/4）；`.jsn` 解析成功 | `stage6-modem-sm8150-step2-live.log` |
| MPSS step 4 | `modem_step=4` | AOP QMP mailbox 打开（magic `0x4d41494c`）；TrustZone 接受 `modem.mdt` 签名（`PAS_INIT_IMAGE` 0/0）和 `PAS_MEM_SETUP(0x8d800000, 0x9600000)`（0/0） | `stage6-modem-sm8150-step4-live.log` |
| MPSS step 5 | `modem_step=5` | 77,251,515 B 写入 modem 内存、清零 78,560,754 B，回读 **0 差异** | `stage6-modem-sm8150-step5-live.log` |
| MPSS step 7 | `modem_step=7` | TrustZone 启动 modem（0/0），约 46 ms 上报 SMP2P `slave-kernel = 0x6`（UP），自主接管电源；测试结束 23 ms 内应答停止，`PAS_SHUTDOWN` 返回 0 | `stage6-modem-sm8150-step7-live.log` |
| MPSS + IPA 前（未做 IPA/Q6 修复） | `modem_step=10` | GLINK/QRTR 建立（IPCRTR OPEN），但 modem 随后依次报 IPA CHID 1 GSI 初始化失败、item 497 大小不匹配、Q6 内存 2048 < 3304（证实必须依次补齐 IPA 固件与 QMI 配额） | `stage6-modem-sm8150-step10-*-live.log` |
| **MPSS step 10 冷启动完整通过（里程碑）** | `modem_step=10 modem_listen=60 modem_ipa_pas_only=1 modem_ipa_item_size=0x2000` | `ipa_fws` 由 PAS 在 `0x98700000` 启动成功；IPA QMI 握手完成（`INIT_DRIVER` result 0/0、`DRIVER_INIT_COMPLETE`、`0x22` indication、19 条 filter 规则应答）；**modem 全程未崩溃**，报告 43+ 个 QRTR 服务；servreg 回答 `kernel/elf_loader` 位于 `msm/modem/wlan_pd`；**TFTP 读取 `wlanmdsp.mbn` 4,071,144 字节成功**；**WLFW `0x45`（service 69, version 1, instance 0）正式上线**；结束停机后 MPSS 和 IPA 的 `PAS_SHUTDOWN` 均返回 0，电压轨和共享缓冲全部恢复 | `stage6-mpss-wlfw-modemuw-live.log` |

主机侧检查：`python3 tools/boards.py check` → `3 boards, 3 SoCs: ok`；`python3 workbench/boards_test.py` → **97 tests OK**；`mpss_driver_test`（5 场景，ASan/UBSan）与 `board_test`（10 场景）全部通过、零编译警告；`tools/bootargs.py --check` 与 `tools/boards.py features` 一致。

### 4. 当前边界与下一步（严格按官方流程）

1. **非冷启动残留注意事项**：MPSS 在内存中崩溃或强制 `stop` 后，SMEM 中的 QPIM/CF-CM 客户端路由缓存可能残留；紧接着不重开机再次启动时，modem 报过 `cfcm_client.c:785 ... send_status == E_NO_ROUTE`（日志 `stage6-mpss-wlfw-final-live.log`）。冷启动（`adb shell reboot` 回 UEFI 后 SMEM 清零）可稳定复现 `wlanmdsp.mbn` 加载与 WLFW `0x45` 上线。若后续进入 `modem=1` 常驻模式，应按官方机制处理 SSR（subsystem restart）与旧 QRTR 端口清理。
2. **MCFG `.dig` 提示**：日志末尾仍有两条非致命 `mbn_hw.dig` / `mbn_sw.dig` `NOT HERE`（位于 `modem` 分区第 5 层目录，现有官方 Loader 只扫描目录下 2 层）。它不影响 WLFW `0x45` 上线；如后续需要完整蜂窝/运营商 MCFG 配置，可在官方 Loader `fwread.c` 的目录扫描深度上做最小参数化调整（仅针对 payload 显式请求的 `mbn_*.dig` 模式）。
3. **下一步（阶段 6 后半段）**：WLFW `0x45` 已经上线，下一步是参考上游 Linux `ath10k` 的 `snoc.c` 与 `qmi.c`（以及同 SM8150 `vayu`/`raphael` 的实测启动顺序）适配 **ICNSS/SNOC WCN3990**：
   - WLFW QMI 握手（IND_REGISTER → 能力协商 → 板级数据 `bdwlan.*` 选择 → `wlanmdsp` 固件启动与 `FW_READY`）；
   - MSA（`pil_wlan_fw_region@8bc00000`/`0x180000`）与 ICNSS 寄存器（`0x18800000`）/ SMMU stream `0x640` 映射；
   - CE/HTC/WMI 通路接通后做被动扫描验证；
   - 上述阶段 6 完成后，再按顺序进入阶段 7（触觉、闪光灯、相机、蓝牙）。

### 5. 本轮资产 SHA-256

| 文件（路径） | 大小（字节） | SHA-256 |
|---|---:|---|
| `kernel source checkout/drivers/board/mpss.c` | 292,915 | `eaada40568b432d2a5798dda89aaa0d438ae9ebf946ac40d32d80091672eba76` |
| `kernel source checkout/drivers/board/board.h` | 31,400 | `67481b13b0a76184d953cea98800a4a8efaf0ffa95d688ca2964ec69591d46f2` |
| `kernel source checkout/tools/boards.py` | 149,526 | `0b3bdddee99af2fdaa45af1a8cf6741f4290b9eda08de17bfb7e6bc5bd9f59e5` |
| `kernel source checkout/arch/arm64/boot/dts/_template/board.dts` | 30,539 | `ff2e58c61be5f7bcbd54e131f9b6610168c6d5d2a83103588975a70f5de4f87f` |
| `kernel source checkout/arch/arm64/boot/dts/README.md` | 12,581 | `bd1a8b1a72b55b7b6edad6bc3287c3bac9571ed8c2cfed83fcd747095730b3d8` |
| `kernel source checkout/arch/arm64/boot/dts/m1971/board.dts` | 4,093 | `8063dd1c5221ec06c037135da1e8295f3f638fe421fc496d3ad9c39489880efb` |
| `kernel source checkout/Documentation/features.md` | 6,380 | `6987ca551c611541bccd3d716a52f16f2d880eea515ee2c23f1b40e15dda0f49` |
| `kernel source checkout/Documentation/drivers.md` | 30,918 | `42103af588838112e100c2272253da305119f6a0b0b7169d89daf81906bd3f19` |
| `kernel source checkout/Documentation/boot-args.md` | 63,748 | `4e5d60e1ee51f6388782f4663fa68df67407c9e99fe60ef5e7d5f16499e47bd5` |
| `kernel source checkout/workbench/mpss_driver_test.c` | 23,483 | `e8ee503efecb7aacfe714bd53001a226cf911e55d0377812b532ed2a1290cb51` |
| `local evidence archive/mach.development.bcm2837.stage6-wlfw`（当前源码构建内核） | 19,699,288 | `fc7a66ac5ad53fcbbc55c1339ec7e9e0746e4624a247e651760f71375f2ef7f9` |
| `local evidence archive/mach.development.bcm2837.modemuw`（冷启动验证 WLFW 0x45 上线所用内核） | 19,699,288 | `c7d37ad4869a411fe8437d6b92cda1238ddbabe11976a78e902f8b350806c51d` |
| `local evidence archive/firmware-modem.txt` | 140 | `1df024e3d7c2e3563cdcdf07c9425053ec4e5933849e16c1f4b4ebdbfcb33a79` |
| `local evidence archive/make_staged_payload.py` | 15,536 | `9b61960f4da6318040e154d5361cf848cf2680c278fd76f4a8500b35fb0cab6c` |
| `local evidence archive/run-payload-stage1-thermal0-kernel-mpss-wlfw-modemuw.bin` | 28,096,432 | `cf6685307cb55495e703ca59f8c2c534b04887de34599f48bc9a49dd217b1bf0` |
| `local evidence archive/stage6-mpss-wlfw-modemuw-live.log` | 152,735 | `a6985c400afdf4c148087b2789b2f4ce98a06a5cf9a6d49891f840a41d45a213` |
| `local evidence archive/stage6-mpss-wlfw-final-live.log` | 132,906 | `2a4a10d5283ace1ec337b4aa63c4245158cd5e4c1b6bbf525c86d364c5a98340` |
| `local evidence archive/stage6-modem-sm8150-step1-r2-live.log` | 117,579 | `586af548adb6622912925619ab41f7fbc4e92638c7b9ff3fae1d9ca1b2c01bb4` |
| `local evidence archive/stage6-modem-sm8150-step2-live.log` | 90,952 | `1d2b5d8d83ef61eafde73808486bd539fa23d6c64471d38e1b4ef8dec74090d0` |
| `local evidence archive/stage6-modem-sm8150-step4-live.log` | 94,569 | `94caf8be7bd4e3bba9fee549313f5aa8526abd969822340a59e8e60f1424f3ae` |
| `local evidence archive/stage6-modem-sm8150-step5-live.log` | 99,948 | `bc417fc8ea8ef5570985106e4895bb38c1ce602ed17ca8a267244c55efe2695d` |
| `local evidence archive/stage6-modem-sm8150-step7-live.log` | 99,727 | `bd2d377b345b17712e4a0c8d11e8b2ed3d5dc63a4cab4a30fb834751c54e77a8` |
| `local evidence archive/stage6-mpss-step10-q6proto-live.log` | 140,169 | `1505c3ba87f7864e484b0fbb8a1dab387e3c0162fabb0e0044f664ebff96395f` |

## 阶段 6 后半段与 A640 联合启动

### 适配依据与范围

魅族 16s M1971 使用 Boot 中已有的 UEFI 0.8.1。通过 USB ADB 推送到 `/ram/run-payload.bin`，系统根为本机 iOS 27 的 `ufs_darwin`，参数为 `ufs=2 ufs_write=0 var_apfs=0`。ADB 设备名 `UEFI000001` 表示 Loader 的 USB 通道。Wi-Fi 验收依据为射频扫描、Darwin 网络服务、实际关联与取址。

本次复查官方 darwin 分支 `f52ccab49d3ac6e22d2eed7f984e6f76984ef154` 的移植顺序、驱动生命周期与板级依赖。设备继续使用本工作区已有的 XNU 12377 源码和 UEFI 配对。[移植指南](https://github.com/oosexgang/hackios-xnu-kernel/blob/f52ccab49d3ac6e22d2eed7f984e6f76984ef154/Documentation/porting.md) · [编写驱动](https://github.com/oosexgang/hackios-xnu-kernel/blob/f52ccab49d3ac6e22d2eed7f984e6f76984ef154/Documentation/writing-a-driver.md) · [硬件依赖](https://github.com/oosexgang/hackios-xnu-kernel/blob/f52ccab49d3ac6e22d2eed7f984e6f76984ef154/Documentation/features.md)

### WCN3990 与 MPSS

- `drivers/board/wifi_wcn3990.c` 实现本机 WLFW 诊断和常驻入口。先用 `wcn3990=-1` 检查资源，再用 `wcn3990=1 wcn3990_bdf=1` 验证握手。Loader 按 `firmware-modem.txt` 读出 130 个文件，99,568 KiB。手机提供 `wlanmdsp.mbn` 和 26,328 字节 `bdwlan.bin`。板文件分 5 段通过，收到 MSA_READY 与 FW_READY。CAP 给出芯片 `0x30224`、家族 `0x4001`，缺少 board_info 时 ath10k 使用 `0xff`，回退到本机 board.bin。内核的 firmware-5.bin 是 NON_BMI、WMI 4、HTT 3 的元数据。
- WLFW 的状态位为 FW_READY `0x02`、MSA_READY `0x04`。校准条目数为 0 时，CAL_REPORT 仍编码一个计数字节。MSA 的两段为 `0x8bc00000 + 0x4000` 和 `0x8bc04000 + 0x17c000`。校验对齐、边界、重叠和 VMID，记录成功分配的区域，归还失败时保留记录。
- `board.dts` 和 `tools/boards.py` 提供 ICNSS、CE0 的中断号、MSA 和 SMMU 参数。M1971 的 ICNSS 使用 GIC INTID 446–457，stream `0x640`、mask 1。ANOC2 TBU2 GDSCR 的物理地址是 `0x17d048`。对应的板级 GPIO169 属性来自另一个 PCIe 节点，从 r20 起去掉了此项，后续扫描验证了这组供电参数。
- `kernel/lx-ath10k/build.sh` 校验并构建 Linux 7.0.14 ath10k 和 FreeBSD 15.1 LinuxKPI，沿用 HAKIOS 的 lx_base、lx_80211、lx_wpa 及内核站点接口。审查发现早期试验曾引入 UniXNU raphael 的兼容头及补丁。r20 起移除该补丁与重复文件，按原版 Linux 接口重写兼容定义，从校验过的源包重新解压，以 `hakios-snoc.patch` 处理 ACPI、QRTR 和 MPSS 管理的固定 MSA。构建缓存包含补丁哈希，补丁失败即停止。
- `drivers/board/lx.c` 的 GIC 线程负责直接的电平 SPI，`host.c` 按中断调度上游 SNOC 的 NAPI，仅处理 pending CE。关闭时等待在途任务完成。使用 `ATH10K_FLAG_CORE_REGISTERED` 和 45 秒实际截止时间，`wifi_scan=1` 调用 `lx_station_scan()`，成功后再 `lx_station_offer()`。按驱动规范将可睡眠的操作移入正常 stop，关中断后的 quiesce 使用预分配的内存。
- SMMU 选择在共享锁下完成，检查几何、已有 stream、DMA 窗口和 TLB 同步。上下文寄存器地址保持 64 位，退出恢复旧配置。正常退出时依次撤销站点、停 ath10k、释放 QDSS、停 MPSS、归还 MSA 并撤销 WLAN 的 SMMU 路由。

### 真机对照记录

| 版本 | 真机结果 |
|---|---|
| r12 | HTC、HTT 3.61 与 WMI ready status 0 通过。suspend 时 RX ring 释放与轮询发生竞态，内核 data abort。r13 构建中止后沿用了旧代码，排除于验收。 |
| r14–r18 | station 挂接，注册 14 个 2.4 GHz 和 27 个 5 GHz 频道，随后出现异步 SError。r17 记录 ESR `0xbe000411`。频道表仅记录支持范围。 |
| r19 | 暂停高频轮询后运行至 95 秒的定时退出，关中断后执行可睡眠的清理触发 zalloc 断言。该诊断参数已移除。 |
| r20 | 首次启用 SPI/NAPI 时，TBU2 的 4 KiB 解除映射触发 `write_pte_fast` 对齐断言。改用 `ml_io_map_unmappable`，用 XNU 的 PAGE_SIZE 和 PAGE_MASK 处理完整的 16 KiB 页。 |
| r21 | 扫描 14 + 27 个频道，耗时 2135 和 3060 ms。80 帧、50 个接入点，双频各 43 和 7 个。110 秒后返回 Loader，MPSS 5 秒内未应答停机，随后由 TrustZone 关闭。 |
| r22 | 按 `darwin_lx_net_early()` 提前发布 en0，保留 MSA 直到 MPSS 关闭。56 帧、37 个接入点，双频各 31 和 6 个。150 秒定时退出，MPSS 在 203.585 ms 内应答，两段 MSA 均返回 0/0，SMMU 移除，日志正常结束。 |
| r23 | 新增打包入口 `--stage 6-wifi`，启用 `wifi=1`、触控、按键、CPU 调频与温度读取。发现 MPSS step 7 的 SCM 在 100 次续调后退出，QRTR 等待超时，使用 UEFI stop 结束。 |
| r24 | MPSS 及 WLFW 改用 `scm.h` 的共享续调逻辑并保留第四参数，启动失败时清理 IPA 与 RMTFS。MPSS 启动通过。收到 93 帧、59 个接入点，双频各 53 和 6 个。用户态 `net_test wifi` 立即发现 en0，26.0 秒后确认 configd 有对应网络服务。 |

### A640 常驻渲染

- `drivers/board/adreno.c` 为 A640 增加 `gpu=1` 入口，复用已验证的 GMU/HFI、GX、zap、SQE 和 CP 内存写入检查。保留时钟和电源状态，通过 HAKIOS 的 `DarwinGPU` 复用缓冲区分配、SMMU 页表、命令环、提交和 fence。退回 Loader 先等待最后一次提交完成，再执行 A640 的 slumber、复位和时钟恢复。A640 发生挂起后的自动恢复仍待适配。
- `graphics/arcturus` 在 `BOARD=m1971` 构建中选择 A640 `0x06040001`，参考 Mesa 25.0.7 的 FD640/Gen2 设备表设置 1 MiB GMEM、CCU、指令缓存、SP、LPAC 和芯片寄存器常量，按目标区分着色器缓存。已用本机缓存构建 Mesa 的 13 个 arm64e 库和 ArcturusEngine.bundle。
- 原始 payload 的 ramdisk 与 WSL `<WSL-root>/ref/ios27/root26-darwin.apfs` 哈希一致。复制对应运行树，加入 `lib/ArcturusEngine.bundle`，使用 `tools/apfs/mkapfs.py -z` 生成 `root26-m1971-arcturus-a640.apfs`。系统卷已有的链接指向 `/hakios/lib/ArcturusEngine.bundle`。原 resident 仍为 flashboot.apfs。
- r24 确认 backboardd 加载插件。首次联合启动时 GMU 没有返回初次 GX vote 和 OOB 应答，系统回退到软件绘制。

### r36：Wi‑Fi 密码页冻结与 AIR 记录

- 真机日志 `stage6-ath10k-r36-metal-inputui-live.log` 中，Wi‑Fi 扫描读回 2280 字节的网络条目，多个条目的 privacy 位和 RSN/WPA IE 均为 1。该次运行没有 `apple80211` 的 `ASSOCIATE (20)` 请求，也没有 ath10k 的 WPA2 关联、四次握手或加入网络记录。此前 r36 的宿主测试 21 项通过，覆盖 Apple80211 对 WPA2-PSK 请求的解析和提交给 station 层，不能替代真机握手验收。
- `Preferences` 连续三次以 `0x8badf00d` 被 watchdog 结束。可符号化的主线程栈停在 `WiFiSettingsKit` 的 Swift 闭包、`UISheetPresentationController` 转场、SwiftUI `ViewGraph` 更新和 QuartzCore `CALayer layoutSublayers`。当前证据把卡死定位在密码页呈现期间的 UI 布局事务，未指出 HAKIOS 回调或具体阻塞操作，根因仍未确认。
- 现有源码包含 WPA2-PSK 路径：`apple80211.c` 将 SSID、密码和认证类型交给 station 层，`lx_80211.c` 执行关联与 WPA2 四次握手。r36 在该次 UI 冻结之前没有发出关联请求，所以这条实现尚未得到该运行的真机验证。
- r36 的启动参数含 `metal=1 metal_procs=InputUI`。日志没有 `ArcturusEngine[InputUI]` 的设备初始化记录，也没有指出 InputUI 是否向 Metal 请求过设备。Preferences 后续有 ArcturusEngine 设备初始化记录。现有日志不能把密码页冻结归因于 GPU。
- 同一运行中，`RenderBox.framework/default.metallib` 的 `path_edges_vertex` 被 ArcturusEngine 拒绝，提示 AIR module record 20 不支持。iOS 27.2 AIR 中该模块确实含 LLVM `MODULE_CODE_GUIDLIST` 记录 20。此解析失败与 Wi‑Fi 密码页 watchdog 之间没有已证实关联，尚未改解析器。
- 目前可确认的结果是：扫描及安全网络标记正常，Apple80211 到 WPA2-PSK 的 station 路径存在，Wi‑Fi 密码页会卡死。真机 WPA2 关联、握手和取址仍未验收。要区分 UI 呈现与关联阶段，后续日志需要同一次操作中记录密码页是否完成呈现、是否提交密码，以及 `ASSOCIATE`、station join 和 `JOIN_DONE` 是否出现。没有这些阶段记录时，不能据此改动 Wi‑Fi 协议或 UI 等待逻辑。

| r36 资产 | 字节数 | SHA-256 |
|---|---:|---|
| `local evidence archive/run-payload-stage6-wifi-cpu8-thermal2-kernel-wcn3990-ath10k-r36-metal-inputui.bin` | 28,641,152 | `B8915A62CE38CDA902838BB2534F036D628BB444035D4E53ABA07BB7BCC0DE39` |
| `local evidence archive/mach.development.bcm2837.wcn3990-ath10k-r36` | 20,243,992 | `A9AB3C1C0C655FDE0B239A2A0215FB8012B2BD0BAD5E1A2012183F12D013BBCC` |
| `local evidence archive/stage6-ath10k-r36-metal-inputui-live.log` | 1,194,715 | `DCCD249A4733B630324118CD53CB215744CA09FBB4789C53DB4B48BD36733D9D` |
| `local evidence archive/r36-early.log` | 838,498 | `C296E3459BD56463BDDA46401A6CB2EEACEA115379C4B55A8033D691CDFD51E6` |

## M1971 · r37–r39 · Wi-Fi 密码页与 Adreno 640

设备为魅族 16s，SM8150，WCN3990 SNOC，Adreno 640。Boot 分区只读计算的 SHA-256 为 `dce5f447667e083d8fe0e5e4544691603f3bcc060f683b013b2703d3292e2747`，与 `UEFI-16s-0.8.1.img` 匹配。系统卷为 `ufs_darwin`，本地 IPSW 和小根的版本均为 iOS 27.2（24B119）。在 Ubuntu-M1971 中通过 Windows 的 adb.exe 使用 UEFI USB，测试镜像只放在 `/ram/run-payload.bin`。本轮按官方 `phone_metal` 阶段组合验证 Wi-Fi 与 Metal，使用 M1971 已适配的 XNU 12377 树。核对的上游 darwin 分支头为 `f52ccab49d3ac6e22d2eed7f984e6f76984ef154`。[移植流程](https://github.com/oosexgang/hackios-xnu-kernel/blob/f52ccab49d3ac6e22d2eed7f984e6f76984ef154/Documentation/porting.zh.md) · [Metal](https://github.com/oosexgang/hackios-xnu-kernel/blob/f52ccab49d3ac6e22d2eed7f984e6f76984ef154/Documentation/metal-glass.md) · [UEFI ADB](https://github.com/oosexgang/xnu-uefi/blob/main/boot/opencore/Docs/TWRP.md#the-uefi-over-adb)

### r37 真机复现与定位

- `graphics/arcturus/tools/mesa/air/air_module.c` 识别模块记录 19 和 20。`path_edges_vertex` 可编译，r37 真机日志中 `unsupported module record 20` 为 0。用户仍看到网格占位图标和黑块。`iconservicesagent` 报告 5 次 `fully transparent image`，对应系统 `IconServices` 的图标合成检查。
- `stage6-ath10k-r37-after-user-check-live.log` 中的 54 组 `Pixel buffer needs`、`OOB destination` 位于本机 dyld 缓存 .44 的 `VCPHEVC.videocodec`，去 slide 地址分别为 `0x2469d7639` 和 `0x2469d614e`。软件绘制的 r34 也记录了 54 组。主屏黑块与视频解码提示的因果关系待验证。
- 一轮双频扫描返回 22 条 2.4 GHz 和 4 条 5 GHz 记录。受保护条目含 privacy 和 RSN/WPA IE。`wifid` 有手动加入意图，日志里 `sets 20 (ASSOCIATE)` 和 `a join is over` 均为 0。Recovery 的 `logdump` 起始文本仅 2,293 字节，载荷内核大小为 `0x129ab40`，r37 为 `0x134e618`。本次复现证据来自 UEFI USB。
- 使用 `<WSL-root>/ref/ios27/dyld/dyld_shared_cache_arm64e.symbols` 和各次 slide 还原 r36 三次、r37 一次 `Preferences` watchdog。四次主线程均在 `WiFiSettingsKit` → `+[SFPasswordSharingService passwordSharingAvailability] +0x108` → `__dispatch_semaphore_wait_slow` → `__dispatch_sema4_timedwait`。r37 第 8191 行的 slide 为 `0xe898000`，Sharing 返回地址去 slide 为 `0x1aa7ed714`。Sharing 每次查询的超时为 10,000,000,000 ns，超时返回无符号整数 1。WiFiSettingsKit 将非零值作为附近共享不可用处理。`sharingd` 有进程记录，`bluetoothd` 报无设备。IPC 未及时返回的底层原因仍待核实。

### r38 设置页适配

- 新增 `darwin/userland/wifi_sharing.c`，沿用 HAKIOS `cb_barrier.c` 的 Objective-C 镜像加载机制，处理框架延迟加载。`inj26.sh` 与 `root26-darwin.sh` 只为 m1971 / 24B119 在 `Preferences` 启用。运行时核对 `hw.board.name`、类方法和无符号整数签名。每次读取 `kern.darwin.bt_state`，关闭（0）、失败（-1）、仅识别（3）时直接返回共享服务本身的超时值 1。初始化中、可用、未知或读取异常时调用系统原方法。只处理附近共享的可用性，手动密码输入、关联及认证由原系统流程处理。
- WSL 用 GCC 的 Objective-C 运行时模拟进程与板型、框架延迟加载、重复回调和 10 次蓝牙状态查询。全部通过。依据 `workbench/run.sh` 重建并用 ASan、UBSan 跑过 `apple80211_test` 21 项、`station_test` 17 项、`lx_wpa_test` 6 项、`wifi_wcn3990_driver_test` 4 项。`tools/boards.py check` 通过 3 块板、3 个 SoC。
- 已从 Recovery 正常重启到 Boot 的 UEFI，重启主机 ADB 后识别 `UEFI000001`。r38 已推送 28,641,152 字节并 `start`。Loader 自动收集 130 个文件，共 99,568 KiB。触摸 ready，WCN3990 注册站点，en0 出现，configd 在 4.6 秒确认网络服务，SpringBoard 和 backboardd 使用 A640。稍后的日志中图标仍有 5 次全透明提示。两个 60 秒取址检查发生在打开设置之前。

- 真机手动确认密码框及时弹出。r38 的共享能力分支在 bt_state 0 时命中。键盘仍显示黑块，用户无法正常输入，小锁缺失。前 48 个带诊断字段的扫描结果中 45 个含 privacy 和 RSN/WPA，3 个为开放标志。18 次 SCAN_REQ。设置有一次 656 字节的 ASSOCIATE，被按 592 字节旧结构解析为 802.1X 并以 EINVAL (22) 拒绝，未到 station join。此日志不足以判断用户所选网络的认证类型。四次后续 watchdog 均在 BluetoothSettings → CBManager sharedPairingAgent → CBXpcConnection sendSyncMsg:args:。

### r39 A640 适配

- `a6xx.hpp`、`texture.cpp` 根据 Mesa 25.0.7 `freedreno_devices.py` 的 FD640 Gen2 能力，给请求 bicubic 的内联采样器编码双线性过滤，允许硬件支持 cubic 的目标使用原值。`texture_test.cpp` 核对 min、mag 和 CHROMA_LINEAR。双线性为近似方案，尚待确认具体画面使用的采样器。
- `compiler.cpp` 使内存中的 shader stage 命中也复核可写缓存文件的所有者及权限。修复 `chmod` 只改变权限时误用内存旧值的失败用例。主机 Mesa 默认目标全套 325 项通过，单独以 `-DARCTURUS_A640` 编译的采样器测试和缓存权限测试通过。
- A640 独立 sweep 结果为 RenderBox 顶点 24/24、片段 20/58，QuartzCore 顶点 39/39、片段 156/156、计算 8/54。RenderBox 的 38 个拒绝项需要目标附件 35 个、链接函数 2 个、函数常量 1 个。QuartzCore 的 46 个拒绝项涉及 imageblock。IconRendering 在此次 sweep 可独立测试的三个入口类型中均为 0，需通过实际管线验收。

### 复建与对照

在 WSL `Ubuntu-M1971` 下，`IOS=<WSL-root>/ref/ios27`、`XNUDEPS=<WSL-root>/ref/xnu-12377-hakios-deps`、`THEOS=/opt/hackios-build/theos`、`BOARD=m1971`。用户态沿用官方 `darwin/userland/env.sh` 的本机 iPhoneOS16.5.sdk 交叉工具链构建 arm64e。运行库、符号和着色器来自 27.2。用 `darwin/userland/arcturus.sh` 构建 GPU 插件。工作区既有小根的挂载点是 `/hakios`，因此增量打包时使用 `/hakios/lib/libhakios-wifi-sharing.dylib Preferences`。源码的全量构建入口使用它自己的 `/darwin` 挂载点。

以 r37 APFS 为底，r38 新增上述库和 `etc/inject.conf` 中对应的一行。r39 在 r38 上替换 `lib/ArcturusEngine.bundle/ArcturusEngine`。通过 `mkapfs.py -z --plain fw` 生成，`check-image.py` 调用内核的 `apfs-tool` 逐项读回两份镜像，各自的 67 个文件、17 个目录均匹配。WSL 缺少 `apfsck`，只完成内容、目录及权限比对。打包使用 `make_staged_payload.py --stage 6-wifi --cpus 8 --thermal 2 --kernel mach.development.bcm2837.wcn3990-ath10k-r36 --ramdisk IMAGE --firmware firmware-modem.txt --label LABEL --return-after 0 --extra-args "gpu=1 metal=1 adreno_speed=3 metal_procs=InputUI"`。逐个比较 XNUP 条目，r38 与 r39 相对 r37 仅 ramdisk 不同，均为 `ufs=2 ufs_write=0 var_apfs=0`。

真机按顺序检查 `exec: Preferences gets` 加载库、点选 WPA2 网络后 `nearby Wi-Fi sharing unavailable`、密码框和键盘可见、提交后 `sets 20 (ASSOCIATE)`、`lx: ASSOCIATION`、`THE KEYS ARE GIVEN`、`THE NETWORK IS JOINED`、`a join is over, 0`、en0 获取地址及实际联网。图形对照检查图标全透明次数、主屏网格、设置行底色和键盘字符。

### r37–r39 资产校验

下表以当前输出目录为相对路径，源码相对于 `work/hackios-kernel`。

| 资产 | 字节数 | SHA-256 |
|---|---:|---|
| `darwin/userland/wifi_sharing.c` | 2,464 | `ec19d9616485963c01f257f26d18003376799a53e81e739ed50eb5817b14e013` |
| `darwin/userland/inj26.sh` | 13,808 | `975007cf48fe7d967706345e69a493a987a247b1f1a16e4e5ea908cd6b578015` |
| `darwin/userland/root26-darwin.sh` | 48,410 | `763a8d325b5e4c216c93c0b884c9722caf1eda88dc7306f190b9768f9e9e9eac` |
| `graphics/arcturus/tools/mesa/air/air_module.c` | 79,705 | `2e23e65fee8d0539523b58f3ffec3fd003eaa5aacce317adc85463d7f54d299e` |
| `graphics/arcturus/include/arcturus-engine/a6xx.hpp` | 376,572 | `03fdbd972a0681b50d42c7611d2f7c5ad28be4cf955f47161fe44c1359980cc3` |
| `graphics/arcturus/src/texture.cpp` | 104,337 | `92b9d12718f3c9b138bd5a21fde08706df900b2cb202a3efc0cef26f393cc930` |
| `graphics/arcturus/src/compiler.cpp` | 146,602 | `103dbd19ae86bb316788659424699f667d143e0720e552e864e86c1722d9eb12` |
| `graphics/arcturus/validation/texture_test.cpp` | 66,082 | `507ef68e207549a050b2f07a67b68642a70e8a46b7d8a8d8628bc3e9cc7f84a2` |
| `rebuild_air20_ramdisk.py` | 2,742 | `87eec565b4b3196948359eac0ec32b6977816504f6391788ac70d6dae44952ff` |
| `make_staged_payload.py` | 16,424 | `412de147916f8aa9f562608a2258bb0404478f85d29d91036d35f8dd715e29ad` |
| `ArcturusEngine-r37-air20` | 9,201,344 | `f3eb8cef8dc83391ffe33f7690951c6d048e8cbe6050dbd34ce7c6ef5188cf54` |
| `ArcturusEngine-r39-a640` | 9,201,360 | `b85ddd3272f87ada4e018c1b8da4764ad8af9cb6371da7759333c69ad8801624` |
| `libhakios-wifi-sharing-r38.dylib` | 51,216 | `658d6977fa7ff5e96f2de6cd8636f49c65fadf5e6985adf9dce5e4c551616c64` |
| `logdump-before-r38-bbdedc69ef.log` | 2,293 | `bbdedc69efd3a2ee1b27bac2a2169c9bdcb70a37928b33423b1da9c167ccc6a3` |
| `root26-m1971-arcturus-a640-r37-air20.apfs` | 4,194,304 | `72253e11fde15a4ab7d762af5b87d65890f34158501c9fa6d6ee158e212ab4dc` |
| `root26-m1971-arcturus-a640-r38-sharing.apfs` | 4,194,304 | `424fa1d8017a7cd5d245ccff93ba149e4d5de3824587a7d4a90a4434a039fc1b` |
| `root26-m1971-arcturus-a640-r39-a640.apfs` | 4,194,304 | `ec2caadff0050df6e85a2c7cb96650c75245a98f57d1564fe46be38a6e8fd5ad` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r37-air20.bin` | 28,641,152 | `9ee909d7aadeba03a2d2abd773106f0d54301712ba6e34b063b4181364af48fa` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r38-sharing.bin` | 28,641,152 | `c956b8e76d127110c9d2fcd62689e9a346e26bc82e6a0ac2e2127d1afd09852d` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r39-a640.bin` | 28,641,152 | `6a965218818975c3eb4b6775d09d057381bab947d6fcfb7b23525b9efcc5a06a` |
| `stage6-ath10k-r37-after-user-check-live.log` | 941,616 | `0afc07a3a72de06d08a0c9d4e2ba4a435df67c26bbcb491084ce0bc010f49884` |
| `stage6-ath10k-r37-air20-live.log` | 749,414 | `2c69bbc58d9cd03d358bcb41513b73c5cba1e21a1be121bb1afba53057165eee` |
| `stage6-ath10k-r38-end.log` | 1,204,707 | `b1374b8220f3b3410c180d2515d65f1d4a0ee07d90d39cb8c067a82475535f37` |
| `stage6-ath10k-r38-keyboard.log` | 1,122,786 | `9fd70b2f74eaa56188457218bb2ec1eceb84f24996ac040b480e5d4a09bdeb05` |
| `stage6-ath10k-r38-sharing-live.log` | 954,308 | `7543fe3806bc952c5a3a860569b9d95d3d176e9d0df84a786ecf17f62bb637da` |
| `stage6-ath10k-r38-stopped.log` | 1,401,791 | `2fb7a5a7ce69ac32ac2ad2835c526fb7f9e33a5f14a247c5da15b041a4a4afa6` |

## M1971 · r40 · A640 GMEM 基址与 framebuffer fetch

### 真机画面证据

- r39 仍在 `gpu=1 metal=1` 下运行，`stage6-ath10k-r39-a640-live.log` 与 `r39-live-confirm.log` 均显示 A640 已由 `backboardd`、`iconservicesagent`、SpringBoard 等进程加载，MiniIOMobileFramebuffer 在 SpringBoard 主屏约 53 fps。
- 用户截图中的黑块落在白色圆角卡片的透明角、图标透明留白、文字图集透明区域和搜索栏底板上；这些区域应当透出下层内容，而不是变成不透明黑色。r39 日志仍有 5 次 `iconservicesagent` 的 `Flattened representation is seemingly a fully transparent image`。
- Arcturus 的 RenderBox 路径使用 programmable blending 和 framebuffer fetch。`metal_gmem_draws` 默认为 32，达到门槛的 pass 进入 GMEM；fetch 的纹理描述符使用 `TILE6_2`，地址为 GMEM 基址加 attachment 在 bin 内的偏移。Linux `adreno_get_param()` 对 `ADRENO_6XX_GEN3` 之前的 GPU 返回 `MSM_PARAM_GMEM_BASE = 0x100000`，对更新的 GPU 返回 0。

### 根因与修改

- 内核已经按 Linux A640 初始化把 `UCHE_GMEM_RANGE_MIN/MAX` 设为 `0x100000..0x1fffff`，但 `darwin_gpu_parameter(0x06)` 仍返回 0。r40 对 `DARWIN_HAS_GPU_A640` 返回 `0x100000`，其他目标保持 0。
- `a6xx.hpp` 增加与目标一致的 `kGmemBase`，A640 为 1 MiB，A635 为 0。`render.cpp` 只把该基址加到 framebuffer-fetch 的 TP 纹理描述符地址；`RB_MRT_BASE_GMEM`、`RB_DEPTH_BUFFER_BASE_GMEM`、`RB_STENCIL_BUFFER_BASE_GMEM` 和 `RB_BLIT_BASE_GMEM` 仍使用 tile 内相对偏移，避免把硬件语义统一错误加 1 MiB。
- FakeGpu 的 `GET_PARAM` 与 GMEM fetch 检查同步使用 `kGmemBase`，并以相对 GMEM 基址的 offset 核对 CCU 颜色缓存边界。`command_test` 和 `render_test` 增加对应断言，保留 A635 的 0 基址行为。
- 本版只修 GMEM 基址，没有启用 UBWC 寄存器初始化、更改混合状态、修改 Wi-Fi 协议或加入新探针。

### 主机验证

- 默认 A635 目标执行 `make -s -B test -j4`，结果为 324 项测试、0 项失败检查。未安装 Mesa 的压缩纹理用例按官方测试条件跳过。
- 使用 `-DARCTURUS_A640` 编译后定向运行 `gpu_params`、`a_draw_that_reads_its_target_gets_the_target_as_a_texture_and_a_barrier_before_it`、`a_fetch_in_a_corner_reads_bins_of_the_width_its_descriptor_has`，3 项均通过，确认 A640 的 `GMEM_BASE=0x100000`、fetch 描述符和 corner tiling 一致。
- Arcturus 全量测试包含固定 A635 常量的断言，不能作为 A640 全量结果。r40 的 A640 结论仅来自上述目标相关用例和交叉编译成功。

### 复建与载荷校验

- 内核使用 `BOARD=m1971`、`XNU_SRC=<WSL-root>/ref/xnu-12377-darwin-m1971`、`XNUDEPS=<WSL-root>/ref/xnu-12377-hakios-deps`、`XNU_CLANG_DIR=/usr/lib/llvm-20/bin`、`DARWIN_WIFI_OBJECT=<WSL-root>/ref/xnu-12377-hakios-deps/build/ath10k/out/ath10k.o` 重建。
- Arcturus 使用 `BOARD=m1971`、`OBJ=<WSL-root>/ref/ios27/obj-m1971-r40` 经官方 `darwin/userland/arcturus.sh` 重建，产物为 9,201,360 字节的 arm64e bundle。
- 以 r39 APFS 为底替换 `lib/ArcturusEngine.bundle/ArcturusEngine`，用 `mkapfs.py -z --plain fw` 生成 r40。`check-image.py` 在 `APFSCK=` 条件下由内核 `apfs-tool` 读回 84 个条目，全部与输入树一致。r39 与 r40 的 census 仅 `ArcturusEngine` 的 FNV-1a 哈希不同。
- r39 与 r40 载荷均为 28,641,152 字节；逐个比较 XNUP 条目，只有 `kernel` 和 `ramdisk` 改变，`resident`、`identity`、`board`、`firmware`、`cmdline` 和 `usb` 完全一致。启动参数继续为 `gpu=1 metal=1 adreno_speed=3 metal_procs=InputUI`，保持 `ufs=2 ufs_write=0 var_apfs=0`。

### 真机运行结果

- Recovery 电量回升到 8% 后，通过 `adb reboot` 进入 Boot 的 UEFI。推送 r40 到 `/ram/run-payload.bin` 并启动，Loader 日志中的内核条目大小为 `0x134e618`（20,243,992 字节），与 r40 内核文件一致。
- A640 在 427 MHz 启动，CP/SQE 稳定，MiniIOMobileFramebuffer 主屏阶段约 59 至 60 fps。SpringBoard、backboardd、iconservicesagent、WidgetRenderer_Default 和 Preferences 均成功加载 ArcturusEngine 的 Adreno 640 路径。
- 用户通过触摸进入 Preferences 与日历等界面。Preferences 打开后帧率降到约 25 至 40 fps，但进程保持运行，没有发生 watchdog 或 GPU 恢复。
- r39 的 `r39-live-confirm.log` 含 6 条 `fully transparent` 文本；r40 的早期、Preferences 运行后和最终日志均为 0 条 `fully transparent`，`ArcturusEngine` refusal 也为 0。主屏图标和设置界面是否完全无黑块仍需用户视觉确认，日志只能证明图标服务不再报全透明图像并持续使用 A640 渲染。
- 本次未停止内核；手机保持运行以等待用户检查键盘字符、圆角背景、小锁与图标。

### r40 资产校验

下表源码路径相对于 `work/hackios-kernel`，产物路径相对于当前输出目录。

| 资产 | 字节数 | SHA-256 |
|---|---:|---|
| `drivers/board/adreno.c` | 305,725 | `53da827cf1d4105e089da2064bd522d05d89df57e9a21cb9dff5f4bdb0e8d61e` |
| `graphics/arcturus/include/arcturus-engine/a6xx.hpp` | 376,800 | `06ff469f80be35c49da59d8f7e2f0df6155acb8893950546dd178c09462c5f46` |
| `graphics/arcturus/src/render.cpp` | 306,763 | `8a5a0b7ffe069e5bd9ee87e06556089d045ed165b1bb81a44d64fc349e9d78c5` |
| `graphics/arcturus/src/fake_gpu.cpp` | 174,067 | `c6daf08b789f85f9878e10893e596c5665da1406237e5b46550f58bd4a601e80` |
| `graphics/arcturus/validation/command_test.cpp` | 17,361 | `713d244dabc5964a0e5ddd00d214d66d985d4fa53026df005f8eddf59f486022` |
| `graphics/arcturus/validation/render_test.cpp` | 367,131 | `260d146fda3186a6de70b2843a834c29884330ffa0e24a4bae334e9d833f5bf9` |
| `mach.development.bcm2837.a640-gmem-base-r40` | 20,243,992 | `9d124ecc2f3cdd8f0146ea6512688a245145186fabb7523a67181e196702c026` |
| `ArcturusEngine-r40-gmem-base` | 9,201,360 | `a2cc159738022ad7abeeb65da51e739d055c7ab29b43eb53bf0fd8462d1b984f` |
| `root26-m1971-arcturus-a640-r40-gmem-base.apfs` | 4,194,304 | `5cb4b79c19e7a29ae0189cba87841646e1f4394267d8bf4b902a5945efedadc2` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r40-gmem-base.bin` | 28,641,152 | `2a0711a0948d1a6e699325c224c3c384a42bbcff8fb799ce6040bbb5137ebbd7` |
| `r39-live-confirm.log` | 1,211,136 | `67bdd24a182876c270aacd2d5fd7c9f38088067cf64d95a975734b88252a1639` |
| `stage6-ath10k-r40-gmem-base-final-live.log` | 896,607 | `09b34f7b4a2834e18766891687dc89501596427b2d412b2880ed3fa17f935093` |
| `stage6-ath10k-r40-gmem-base-final2-live.log` | 957,597 | `8aae4acfd2f0831c61ec471aa0c5180db95296bb6fe4bb7de4ce82192236c4df` |

## M1971 · r41–r44 · iOS 27 Wi-Fi 关联与 WPA2 四次握手

### 真机定位链

用户确认包图标、设置圆角与键盘字符的主要黑块已经消失，但桌面 Widget 仍显示白色占位。随后输入正确 Wi‑Fi 密码仍无法加入网络。r40 真机日志显示 iOS 27 的 `ASSOCIATE` 为 656 字节，旧解析器按 592 字节读取，将 `auth_upper` 错看成 1 并以 802.1X/EAP 不支持返回 `EINVAL(22)`。密码路径根本没有进入 ath10k。

r41 兼容两种 Apple80211 布局，r42 补齐 WCN3990 管理帧能力，r43 补上 EAPOL 控制帧发送属性，r44 使 ath10k 真正按 HW-ENCAP 的 `DONT_ENCRYPT` 语义发送。四版严格逐项对照，真机结果如下。

| 版本 | 单项改动 | 真机结果 |
|---|---|---|
| r41 | 解析 592 字节 Darwin 16.5 与 656 字节 iOS 27 请求 | `auth 0x1/0x8`、32 字节 PMK 正确传入；AP 认证和关联接受；认证管理帧经 WMI 返回 `-45` |
| r42 | 固件元数据补 `MGMT_TX_BY_REF` 与 `WOWLAN` | AP 认证、关联均接受，msg1/msg2 到达；AP 因未收到有效 msg2 在 5 秒后以 reason 15 断开 |
| r43 | EAPOL 设置 mac80211 的 TID 7 与 `IEEE80211_TX_INTFL_DONT_ENCRYPT` | 握手仍超时，说明仅设置上层标志不足 |
| r44 | ath10k 在 `IEEE80211_TX_CTL_HW_80211_ENCAP` 分支识别 `DONT_ENCRYPT`，设置 `ATH10K_SKB_F_NO_HWCRYPT` | msg1 99 B → msg2；msg3 155 B → msg4；93 ms 安装成对与组密钥，日志出现 `THE NETWORK IS JOINED` |

### 实现细节

- `apple80211.c` 保留 legacy `apple80211_assoc`（592 字节），新增 `apple80211_assoc_v2`（656 字节）。v2 中 `auth_lower/auth_upper` 为 32 位，分别位于 `0x08/0x0c`；SSID、BSSID 与密钥字段整体后移 4 字节，密钥位于 `0x4c`。中间长度请求被拒绝，避免把截断的 v2 当 legacy 解释。
- `apple80211_test.c` 新增 `join_v2`，覆盖 656 字节 WPA2 PSK、SAE 拒绝、截断请求以及日志中 `authentication 0x1/0x8`。`join`、`join_kinds_not_built`、`join_not_darwins` 与 `sets_by_root_alone` 全部通过 ASan/UBSan。
- `wifi_wcn3990.c` 的 `firmware-5.bin` 元数据由仅 `NON_BMI`（bit 19）改为 `WOWLAN | MGMT_TX_BY_REF | NON_BMI`（bits 6、18、19），与 WCN3990 TLV 固件采用 HTT/管理帧引用的要求一致。新增 `firmware_metadata` 主机测试并保留只读与启动参数测试。
- `lx_80211.c` 对 EtherType `0x888e` 的 EAPOL 帧采用 mac80211 的 control-port 策略，设置 TID 7 和 `DONT_ENCRYPT`。
- `hakios-snoc.patch` 在 ath10k `ath10k_mac_tx_h_fill_cb()` 的 `HW_80211_ENCAP` 分支检查 `IEEE80211_TX_INTFL_DONT_ENCRYPT`，为对应 skb 设置 `ATH10K_SKB_F_NO_HWCRYPT`。该补丁从原始 Linux 7.0.14 `mac.c` 重新生成并重新解压验证。

### r44 真机网络结果

- 用户所选网络为 13 字节 SSID；`ASSOCIATE` 被解析为 `authentication 0x1/0x8`、32 字节 PMK、`error 0`。
- AP 接受认证和关联，station number 22。AP 发来 99 字节 msg1，station 回复 msg2；AP 再发 155 字节 msg3，签名校验通过，station 回复 msg4。
- 四次握手在关联后 93 ms 完成；成对密钥与组密钥安装返回 0，日志为 `THE KEYS ARE GIVEN TO THE DRIVER... 0` 与 `THE NETWORK IS JOINED: frames can pass`。
- `net_test waitaddr en0 60` 在 54.6 秒后取得地址：`192.168.2.11`、掩码 `255.255.255.0`，并取得链路本地和两个全局 IPv6 地址。日志可见组密钥解密后的组播/ARP，以及 kernel 向 `192.168.2.1` 发出的 ARP。
- 当前证据验证到 802.11 关联、WPA2 四次握手、密钥安装、DHCP/IPv4/IPv6 与局域网二层流量。尚未在同一日志中完成显式 TLS/HTTP 或 App Store 下载验收。

### Widget 白块的当前证据

- 用户新截图确认图标、文字和设置列表已经正常，只剩桌面 Widget 为白色内容区。
- `WidgetRenderer_Default` 已由 ArcturusEngine 驱动，日志中没有 shader refusal、纹理上传拒绝或 GPU 故障。它创建并交给 backboardd 的 Widget 表面包括 `352x352`、`736x352` 和 `736x768` 的 BGRA IOSurface；backboardd 均找到对应端口。
- `WeatherWidget` 在 r44 联网前被 runningboardd 以 `OS_REASON_WATCHDOG`（namespace 20, code `0x3e9`）结束；r44 联网后没有重新启动。`CalendarWidgetExtension` 仍存活，但日志没有后续内容表面更新。
- MiniIOSurface 目前未实现 selector 17，日志存在 `IOSurfaceClientSetSurfaceNotify failed e00002c7`。没有证据表明现有白块来自普通纹理格式或 fence 超时；需要继续核对 Widget 扩展 watchdog 与 IOSurface 更新通知路径。

### r41–r44 资产校验

源码路径相对于 `work/hackios-kernel`，产物路径相对于当前输出目录。

| 资产 | 字节数 | SHA-256 |
|---|---:|---|
| `drivers/board/apple80211.c` | 49,072 | `13bd78597b3ab13a66434d52064df6a718e6763d1a35ca09c80a1ccc94932070` |
| `workbench/apple80211_test.c` | 39,060 | `560bcad09d572a9f0fb12282411e0d964780126a1e132ae624136f34efbd714c` |
| `drivers/board/wifi_wcn3990.c` | 59,497 | `8988475481519661164a4c2d28594dc279714240ddb1ebfebdb406ffad3557f5` |
| `workbench/wifi_wcn3990_driver_test.c` | 8,021 | `860d08efd3487bf2b9030b7830af7684415ac9b57f945e6faef22143b1288129` |
| `kernel/lx/src/lx_80211.c` | 102,090 | `24621c1d9393972da6e7fa2772c7c9456aabf1bb10504063912f966f12b36aa7` |
| `kernel/lx-ath10k/patches/hakios-snoc.patch` | 2,885 | `c5aa06dbca5434d7835eae68815fe5b58e47e0a4546d14a745f033e83e8c31fa` |
| `mach.development.bcm2837.a640-gmem-base-assoc-v2-r41` | 20,243,944 | `16488e947d2921fc2bde79839bffc3bef9dd5b82fca9b78049ec8a7bd2ec0793` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r41-assoc-v2.bin` | 28,641,104 | `c70f5391fedae6a1ca5c011b1dd64eaf517d4594b4885e98749bc1fb245ce8e2` |
| `mach.development.bcm2837.a640-assoc-v2-mgmttx-r42` | 20,243,944 | `67ea56bd6f71d6f481103404182b979d0828f0b51be9e1bad75ba1985d864a60` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r42-mgmttx.bin` | 28,641,104 | `2ae62e1faea08b30c1a431b943aac28dde15f1447b7cd677ae1078924fc9571a` |
| `mach.development.bcm2837.a640-eapol-tid7-r43` | 20,243,944 | `25d89abb51b78784645059abee55021582fbaa3ef2579b70911ce274fd97c5c3` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r43-eapol-tid7.bin` | 28,641,104 | `a5326e4ecbd6f9a9f469adb6b6b59ef2c4cbc2d9a9d052222e8e2604aabb7ef7` |
| `mach.development.bcm2837.a640-eapol-noencrypt-r44` | 20,243,944 | `ed1c6dc621890b1b7b2a80b3d72623957e3d34fb46213d2fbe4ce8a2dd1e2a54` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r44-eapol-noencrypt.bin` | 28,641,104 | `8283f9cb47cb3a0c18e9c31bffddd50755388e8be8668ba33404ea63d78e23fb` |
| `stage6-ath10k-r41-assoc-v2-join-watch.log` | 818,463 | `c0e943f650509fe0cf2546bc6b4d94efc320fd1211783f7ba321ffe994d4e3df` |
| `stage6-ath10k-r42-mgmttx-join-watch.log` | 773,856 | `0c7c59075bfed00055a9f01dcfd7167e0e597b5d43e072fe6c4eff503140668a` |
| `stage6-ath10k-r43-eapol-tid7-join-watch.log` | 773,044 | `8fb65fd15f2a17949a36c18ac00d4743c45fce665c4cf807b399b7dcc8d4ca9c` |
| `stage6-ath10k-r44-eapol-noencrypt-live2.log` | 798,754 | `cb044ddfdeef672aca31412b16918bba284784bccdc7757d87e00a9293bf0755` |
| `stage6-ath10k-r44-after-network.log` | 1,230,634 | `20e82daec2b26dd94c77092c3236013a00b5844ca5b17ec614de56ecb9868de4` |

## M1971 · r45–r46 · Wi-Fi 回执、充电状态与下滑后转圈

实机使用 Boot 内的 UEFI 0.8.1、iOS 27.2 24B119、M1971 XNU 12377。测试通过 UEFI USB ADB 将 XNUP 推到 `/ram/run-payload.bin` 再运行 `shell start`。内核使用 `ufs_write=0 var_apfs=0`，/var 位于 RAM。切换 Wi-Fi 与整机重启后的配置持久化要分开验证。

- r45 在 `include/board/sta.h` 和 `drivers/board/sta.c` 随关联请求传递回执版本。`drivers/board/apple80211.c` 的 656 字节请求使用 event 9 扩展回执，结构体大小 0x21c，result 和 result_valid 分别在 0x214、0x218。592 字节旧版使用原回执。`kernel/lx/src/lx_80211.c` 按 wiphy slot 初始化频段索引，关联响应缺少速率时保留信标中的速率。ASan/UBSan 主机测试 apple80211 22/22、station 18/18、lx_wpa 6/6、wifi_wcn3990_driver 5/5、plug_watch 6/6。
- r45 Wi-Fi 载荷启用 `battery_fg=1`。PM8150B 直接读取 SOC、电压、原始电流、USB 和 SMB5 状态。r46 末尾 141 次读取、0 失败，USB=1、charger_state=3。电量在负载下从约 17% 降至 11%，回到 Recovery 后显示 13%、Charging、USB 输入上限 500 mA。驱动上报时对原始电流取反，正的原始 I 不能据此解释为有净充电。当前只读上报，充电控制由 PMIC 负责。
- r45 下滑现场在 `stage6-ath10k-r45-swipe-watch-205914.log`。第 10174 行顶部触摸，10178 行 `ogl-context.cpp:1309 push_surface (found != slist->end())`，10179 行 backboardd[36] SIGABRT。10231、10257 行 runningboardd 结束设置和 SpringBoard，10439 行重新拉起桌面，内核继续出帧。用户确认先转圈再按电源。Recovery 导出的 LOGDUMP 与 r15 旧文件完全相同。手动停止 r45 的时间晚于上述异常。
- r45 误用初始 ramdisk（SHA-256 前缀 2a3e4185），虽有 `metal=1`，实际缺失 ArcturusEngine.bundle 与 libhakios-wifi-sharing.dylib。屏幕交换面 GPU 提交为 0，设置会再次等待附近密码共享。r28、r30、r33、r34 同样记录过 push_surface。r46 仅替换 ramdisk，逐字节等于 r44 使用的 r40 A640 小根。与 r44 相比只变更 kernel 与命令行的 battery_fg。打包脚本已设置 Metal 默认镜像及 SHA-256 校验，显式指定旧镜像时拒绝生成，打包后读回比对。独立临时目录已验证默认构建、显式指定 r40、拒绝旧镜像、拒绝损坏默认镜像和非 Metal 旧路径。
- r46 实时日志在本机 21:06 启动的会话中出现 `nearby Wi-Fi sharing unavailable (bt_state 0)`、656 字节 ASSOCIATE 返回 0、`THE NETWORK IS JOINED`、`a join is over, 0`，随后 en0 取得 IPv4 和 IPv6 地址。用户确认 Wi-Fi 正常。39.9 秒是第二次 waitaddr 启动至取址的时间。联网后的 SNOC 逐包输出覆盖了环形日志中段，保留的末次快照只用于后续状态核验。GPU 提交号达到 27702，采集期间未再看到相同断言。特定手势的重复验收仍待确认。
- 另有 Preferences 看门狗 0x8badf00d。最终快照中 PID 653 主线程 slide 0x15054000，经本机 24B119 dyld 符号表解析到 UIApplication _performMemoryWarning 和 UIKeyboardImpl applicationDidReceiveMemoryWarning:。此样本不能确定卡顿根因。

复建 r46 时在当前输出目录运行 `python3 make_staged_payload.py --stage 6-wifi --cpus 8 --thermal 2 --kernel mach.development.bcm2837.a640-eapol-noencrypt-r45-assoc-event-battery-fg --label r46-metal-sharing --return-after 0 --extra-args "gpu=1 metal=1 adreno_speed=3 metal_procs=InputUI"`。

| r45–r46 资产 | 字节 | SHA-256 |
|---|---:|---|
| `drivers/board/apple80211.c` | 50,017 | `a5fcd7d4bbb214b408a4c5d2b800b2dd9c9888666afa03e4454bf9cca38c7aba` |
| `drivers/board/sta.c` | 18,669 | `1d13fcbfef809100a13ee0cd342ad6b5f291a377c2360750f7932b58eb5a2adf` |
| `include/board/sta.h` | 7,972 | `fd1a83d0dc6818ad00e8c08e04595ae806114faa3de1c7277c9dd3ede41bf80c` |
| `workbench/apple80211_test.c` | 40,427 | `7e28ebd3f2ff4946ac77a6bf0f11c7681e8db52e3a36bc8bd4071aeed82d8c4a` |
| `workbench/station_test.c` | 19,170 | `b8f0ed1ec5200dcedb1aeb8e6277ef40c672dc034ce9d5932bb5371566c23bdf` |
| `kernel/lx/src/lx_80211.c` | 102,514 | `43af1aa432bc40c42696eab5ff21211694bf4a2e64679487d4235978ca7fcf3f` |
| `make_staged_payload.py` | 17,413 | `0f5da32187c704adfd9e58476e3bacdbfcdf4ac37c1bf18ee952a400a899e768` |
| `mach.development.bcm2837.a640-eapol-noencrypt-r45-assoc-event-battery-fg` | 20,243,992 | `ce104de079e1bde567fbe11a372f09b3ea1c42c5e54b967df0603b7ba341e961` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r45-assoc-event-battery-fg.bin` | 28,641,152 | `2d81f2ecc8157624e1c837bbf94446667ff777fa02236f5b7986bce55be99a74` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r46-metal-sharing.bin` | 28,641,152 | `bd2e7a9ad798da78cd4ee71d7a3c90f7c175b5651daa864a2753e45b2a085bc4` |
| `root26-m1971-arcturus-a640-r40-gmem-base.apfs` | 4,194,304 | `5cb4b79c19e7a29ae0189cba87841646e1f4394267d8bf4b902a5945efedadc2` |
| `stage6-ath10k-r45-swipe-watch-205914.log` | 1,092,401 | `067323470d278a70803986e9a24acd3200d11daf92fc9b56941fae94df812679` |
| `stage6-ath10k-r45-swipe-watch-205914.returned.log` | 1,322,196 | `c6a16f28e67cedcffac566e22a8edbbe3aed089fd7b8709a36076a12b63ee169` |
| `stage6-ath10k-r46-metal-sharing-210617.log` | 1,360,022 | `e19d513cd2a35c25f7be7b05a3619f2ccc50d50eb3f383d99ed5d34e6ec05368` |
| `stage6-ath10k-r46-metal-sharing-210617.prior.log` | 1,356,482 | `9f8e4e52a1e24e0e39c02a9f8e9c4f1c244393e1eb2ad479315974ca5ed46ba7` |
| `stage6-ath10k-r46-metal-sharing-network.log` | 1,360,808 | `04eb7f3f890450708742b952c0e9051ff66bdaaad8ccd8ce7903e0f62374ff63` |
| `ath10k-r45-build.log` | 1,241 | `d3e2bb7c82c1aa734aa35cbf59589974c0f289543ce2800d3576f19adf8287e9` |
| `kernel-r45-assoc-event-build.log` | 72,314 | `39cfa64abcf1a7afb13ec57fd2df1ef70a150eb6f3b145cb001ead48b077aa53` |

## M1971 · r47–r56 · 蓝牙固件下载、开放网络关联与原版小根兼容

### 蓝牙控制器与固件

- M1971 的 WCN3990 蓝牙控制器接在 QUP2 S3（厂商 SE13），UART 为 `0xc8c000`，wrapper 为 `0xcc0000`，GPIO 为 43–46。r47–r49 已确认 `bt=-1` 只读检查、`bt=1` 上电识别、UART 回环 5/5 通过；r49 的 `EDL_PATCH_GETVER` 返回 product `0x0a`、patch `0x6699`、ROM `0x1001`、SoC `0x40010224`。
- 该版本组合对应 Cherokee 2.1.1：`crbtfw21.tlv`（225,076 字节，927 段，download mode 3，SHA-256 `25419a67fff7d39a52b4ff6ad30610da792a28aeef80bcb65bc58386fdc60310`）与 `crnv21.bin`（4,619 字节，SHA-256 `d54c691b03b6ffb0e4940300c65504ecf09acdb42af269c388e3875d03c9cab5`）。两份文件由 Loader 从手机 Bluetooth FAT16 分区读取，内核在进入用户空间前完成下载。
- r50 首次 `bt=2` 在 `crbtfw21.tlv` 第 926 段超时；r51 按 Qualcomm/Linux `btqca` 的响应定义修正解析器：WCN3990 的 TLV 完成事件是 `04 ff 03 00 04 status`，不是发送请求码 `0x1e`。r51 真机日志确认 927 段补丁、20 段 NVM、`HCI_Reset` 全部成功，控制器完成交接。

### r52–r55 的桌面回退

- r52 在 `kernel/lx/src/lx_80211.c` 增加开放网络关联路径：开放网络不携带 RSN IE，关联能力位不置 privacy，关联后跳过 WPA 四次握手和密钥安装。r53 将重新构建的 BlueTool 插件签名后装入重建小根。
- r52/r53 的日志显示内核、SpringBoard 和 Wi-Fi 扫描仍在运行，但界面停在白苹果，未进入可用桌面。r55 改回已验证的原版 r40 小根后，日志恢复桌面纹理、图标服务和触摸事件，确认问题随重建小根出现。
- r55 原版 BlueTool 读取旧路径 `kern.hakios.bt_state` 并得到 `-2`，因此一直重复 `boot` 请求，蓝牙通道未打开。

### r56 真机结果

- 在 `drivers/board/bt_wcn6750.c` 为现有 M1971 小根注册 `kern.hakios.bt_state` 兼容别名，指向同一个 `bt_state` 变量；原版 r40 小根保持不变。此做法与仓库已有的 `kern.hakios_switch_root` 兼容别名一致。
- r56 真机日志 `stage7-r56-bt-alias.log` 已确认：
  - `hakios: BlueTool: com.apple.BlueTool answers ... (kern.hakios.bt_state 2)`
  - `boot` 与 `init` 均返回 `the kernel's controller is Darwin's: done`
  - `bt: com.apple.uart.sk.bluetooth connected by bluetoothd (pid 202, unit 1)`
  - `bt: the channel opened by pid 202 (0)`
  - SpringBoard 创建桌面纹理，`iconservicesagent` 工作，`gt9886` 收到触摸，Wi-Fi 同时完成 2.4 GHz/5 GHz 扫描
- 尚未验收：在设置中实际扫描/配对蓝牙设备，以及实际加入开放网络并取得地址。r56 当前保留原版 r40 小根，确保桌面可用。

### r49 可用基线与 r56 密码界面问题

- r56 在真机上 Wi-Fi 扫描正常，但选择带密码的 Wi-Fi 后不弹出密码输入界面和键盘。r56 的 `bt_state` 为 2，`libhakios-wifi-sharing.dylib` 会把附近密码共享查询交给原始实现；密码界面不出现与这一路径变化同时出现，具体等待点仍需在 r57 的真机交互日志中确认。
- 因此 r56 只作为蓝牙内核链路的诊断版本，不作为日常可用基线。回退到 r49 后，`bt=1` 保持只识别控制器，原版 r40 小根的附近密码共享超时路径生效；用户真机确认 Wi-Fi 密码输入界面、键盘和连接正常。
- 当前可用基准确认为 r49：`run-payload-stage6-wifi-cpu8-thermal2-kernel-r49-bt-identify.bin`，原版 r40 小根，`bt=1`，`wifi=1`。后续蓝牙推进仍按官方顺序从该基线逐项恢复，避免再次把未完成的蓝牙状态暴露给 Wi-Fi 密码界面。

### r57 官方 bt_trace 验证

- 使用 r56 内核、原版 r40 小根和官方启动参数 `bt=2 bt_trace=100` 生成 r57 诊断载荷。`bt_trace` 仅打印 HCI 包，不改变驱动状态。
- `stage7-r57-bt-trace.log` 已确认：
  - BlueTool 读到 `kern.hakios.bt_state 2`，`boot`/`init` 返回完成；
  - `bluetoothd` 连接 `com.apple.uart.sk.bluetooth` 并打开 Skywalk 通道；
  - HCI Reset、Read Local Version、Read Local Supported Commands、Read Buffer Size、LE 初始化、Set Local Name 等命令收到正常 Command Complete；
  - `bluetoothd` 的 Broadcom 扫描命令 `0xfe37`/`0xfe29` 已转换为 HCI 扩展扫描 `0x2041`/`0x2042`；
  - SpringBoard、图标服务、触摸和桌面交换面正常。
- r57 仍只作为蓝牙诊断版本；`bt_state=2` 时 `libhakios-wifi-sharing.dylib` 会走原始附近密码共享查询，Wi-Fi 密码框是否及时出现还需在 r57 上验证。日常 Wi-Fi 可用版本继续保留 r49。

| r49/r57 资产 | 字节 | SHA-256 |
|---|---:|---|
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r49-bt-identify.bin` | 28,641,376 | `21e023f004e03a5dd4772f97a52b90916a50fb3cb0b250511ccc89de61730dc5` |
| `stage7-r49-live.log` | 670,348 | `1cc934338f6e93757bddb53063d800856c5fac08080a11db2966fd08e51b3a4d` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r57-bt-trace.bin` | 28,641,872 | `2c1f4bb069d14595d64b0a165d7a0aedac25deec95149280496879ec9f296acc` |
| `stage7-r57-bt-trace.log` | 673,119 | `8b4254db58dcaf3981b92f02b946b3f0c440506c854e7c70100c7b0a29476758` |

### r58–r63 官方高速 UART 移植

- 官方 HAKIOS 文档指出 WCN6750 默认在版本读取后切到 3.2 Mbit/s；WCN3990 按 Linux `hci_qca.c` 使用同一组 `0xfc48` 命令、值 `17`，主机切速后在 100 ms 内接收并消费对应的 vendor event。SM8150 的 QUP 频率表支持 `102.4 MHz = GPLL0 even 300 MHz * 128/375`，32 倍采样时分频为 1。
- r58/r61 首次换速未收到事件；r62 修正了手动 RFR 寄存器后仍未收到事件，因为原来的 RX 停止/清空顺序和 100 ms 固定等待组合不足。r63 采用“115200 先停 RX → 手动 RFR not-ready → 发设速命令 → 10 ms → 3.2 Mbit/s/102.4 MHz/分频 1 → 重启 RX、释放 RFR → 等 vendor event；若 100 ms 未见则用新速率重读版本作为校验”的官方顺序。
- r63 真机日志 `stage7-r63-bt-fast.log` 已确认：
  - `after speed change: RCG cfg 0x2601 m 0x80 n 0xff08 d 0xfe88`，即 102.4 MHz；
  - 收到换速 vendor event `04 ff 02 92 01`；
  - 在 3.2 Mbit/s 下完整下载 `crbtfw21.tlv` 927 段、`crnv21.bin` 20 段并完成 `HCI_Reset`；
  - BlueTool `boot/init` 成功，`bluetoothd` 打开蓝牙通道；
  - HCI LE 初始化后 Broadcom `0xfe37/0xfe29` 转为 `0x2041/0x2042`，日志中出现持续扩展广播报告 `04 3e .. 0d`；
  - SpringBoard、图标、触摸和 Preferences 正常。
- 尚待验收：音频耳机是否能出现在设置列表并完成配对。r63 前 300 个包的跟踪中只看到 LE 扩展扫描及 LE 广播报告，尚未看到经典蓝牙 HCI Inquiry；下一步若耳机仍不出现，按官方蓝牙文档检查 BR/EDR Inquiry 与设备配对流程。

| r63 资产 | 字节 | SHA-256 |
|---|---:|---|
| `mach.development.bcm2837.a640-wcn3990-r63-bt-fast` | 20,244,864 | `db821b685c264d07447a4ffbae01ef926d3ae9aa78a5b25e2f453dfb9d8bf38b` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r63-bt-fast.bin` | 28,642,032 | `586b497087ee73211fdfcf7499c327e28dd252b30d4fa9a600b7938c308322b7` |
| `stage7-r63-bt-fast.log` | 673,510 | `2425d06d1daaf8c2f524427695cb3de356ce296999101e51e1366edf6dbb8605` |
| `drivers/board/bt_uart.c` | 40,432 | `576d415a2c8102eb05b569c03cdbcc1e097535e7dddd2a2f94b966c8a89dbbad` |
| `drivers/board/bt_qca.h` | 10,156 | `6a9b0c2c3bbd3445cd577bb30aebbfe08c0df77a39be318db69765d7efab4b97` |
| `workbench/bt_qca_test.c` | 10,262 | `b4f3971004056fe2537768234c36dce9c1e4301390d706d99a6a11c2f3c119aa` |

### r64 配对链路与扫描边界

- r64 与 r63 使用同一内核，仅将官方 `bt_trace` 上限提高到 2000，用来记录在设置页搜索、点击和配对时的 HCI 流量。
- `stage7-r64-bt-trace2000.log` 已确认控制器同时执行 LE 扩展扫描和经典 `HCI_Inquiry (0x0401)`，返回 LE Extended Advertising Report（`04 3e .. 0d`）及 Extended Inquiry Result（`04 2f`）；桥接统计为 `dropped 0 bytes to it, 0 packets from it`，事件已交给 `bluetoothd`。
- `stage7-r64-pair-fail-2.log` 捕获了用户点击 OPPO 设备后的完整 HCI 链路：
  - OPPO 地址为 `[redacted-peer-bt-mac]`；`HCI_Create_Connection` 后，`Connection Complete` 在事件 #711 返回 status `0x00`、handle `0x0002`。
  - 远端支持特性、版本、扩展特性和 L2CAP 服务发现均有正常响应；`HCI_Read_Remote_Name_Request` 返回 OPPO 名称。
  - Link Key Request 后完成 IO Capability Request/Response、User Confirmation Request、IO Capability Reply；`Simple Pairing Complete`（#921）status `0x00`，收到 Link Key Notification。
  - `Authentication Complete`（#923）status `0x00`，`Encryption Change`（#927）status `0x00` 且加密开启；后续 Encryption Key Refresh 也返回 `0x00`。
  - 采集区间没有 Disconnection Complete。用户随后也确认“现在连接正常了”。因此此前界面弹窗对应的失败点不在 HCI 建链、SSP 配对、链路密钥或认证加密；当前没有新的配对失败现场，不能把该问题继续归到控制器固件。
- `stage7-r64-scan.log` 覆盖更长扫描：控制器收到 134 条 LE 扩展广播报告，来自 10 个不同的 BLE 地址；经典扫描收到 9 条 Extended Inquiry Result，来自 2 个不同的 BR/EDR 地址。OPPO 耳机、电脑和电视没有出现在控制器收到的原始报告里，因此不是先收到再被 `bluetoothd` 丢弃。
- 经典 Inquiry 每次长度 5.12 秒、最多 64 个响应，并持续重复；LE 扫描是 1M PHY、active scan、连续执行。当前日志不能证明目标设备当时处于可发现状态：OPPO 耳机若仍连接 OPPO 手机，通常不会向新主机广播可配对状态；电脑和电视也必须显式进入可发现/配对模式。后续需在目标设备进入配对模式后复测，不能仅凭它们被另一台 OPPO 手机列出就判定本机扫描漏报。
- 扫描慢本身仍需继续核对。当前 `bluetoothd` 按 Broadcom 多核扫描发出 `0xfe37/0xfe29`，桥接层将其翻译为 HCI 扩展扫描，日志只看到 `phys=1`（1M PHY）和控制器收到的少量唯一地址；尚未验收 2M/coded PHY、重复过滤策略或设置页刷新延迟。此项保留为待修项。

| r64 资产 | 字节 | SHA-256 |
|---|---:|---|
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r64-bt-trace2000.bin` | 28,642,032 | `d414955d958ada249935c01f5c63089b776fc94eabaaadd61e55868353b4671c` |
| `stage7-r64-bt-trace2000.log` | 939,663 | `58f59456826109ec3db98d22b3b5c2986f12ac916eba66074e2edaeacbe29237` |
| `stage7-r64-pair-fail-2.log` | 899,802 | `2ce4dfdea5215e34f48824e10b0f09f1b4a8a5a15c3a9d88bce3722160653b03` |
| `stage7-r64-scan.log` | 1,000,904 | `1b26fa18781e445ec13e7721b4d243bdf545c763090e318aa3fc0c15c3199b78` |

### r65–r66 充电控制与电保护

- r64 运行期间 `battery-fg=1` 连续读数为 `SOC=0%`、`V=3195→3006 mV`、`I≈700–1400 mA`，USB 与 charger state 正常。用户报告即使使用 5V/2A 和 100W 充电头仍很慢。日志只能证明 PMIC 当前在充电，不能把负数电流当成净充入；高负载下电压持续下降，必须先卸掉桌面负载。
- 为保护电池，确认电压降到 3.006 V 后通过 UEFI ADB 执行 `shell stop`，停止内核和 SpringBoard，保留 PMIC 自主充电。该操作不写充电寄存器，设备可从 UEFI 重新启动。
- r66 在 `drivers/board/battery.c` 增加 opt-in 的 PM8150B SMB5 控制。默认不写任何寄存器；仅当 `battery_chg=1` 时，在确认 CHGR（PPID `0x210`，peripheral `0x10`）、USBIN（`0x213`，`0x13`）和 MISC（`0x216`，`0x16`）均由当前执行环境拥有并成功映射写通道后执行：
  - 关闭 SMB5 watchdog（`MISC 0x53`、`MISC 0x51`）；
  - 启用 AICL、输入塌陷保护和 12 秒周期重测（`USBIN 0x80=0x94`、`MISC 0x61=0x01`）；
  - 写快速充电电流 `CHGR 0x61`，SMB5 步进 50 mA；默认上限 4.15 A，与 M1971 Android FDT 的 `qcom,fcc-max-ua = <0x3f52f0>` 一致；
  - 写 USB 输入限流 `USBIN 0x70`，默认 3 A，与 M1971 Android FDT 的 `qcom,usb-icl-ua = <0x2dc6c0>` 一致；可用 `usb_icl_ua` 和 `fcc_ua` 只降低上限。
- 以上寄存器序列和单位来自上游 Linux `qcom_smbx` 的 SMB5 支持；没有修改充电电压、JEITA 温度门限、电池 profile 或 USB PD 识别路径。100W 充电头并不代表手机能直接取得 100W；本机没有 PD/魅族私有快充协商驱动，当前目标是先用 Type-C 默认 5V 输入额度加速，AICL 会在电源能力不足时回退。
- r66 启动参数为 `gpu=1 metal=1 adreno_speed=3 metal_procs=InputUI bt=2 battery_chg=1`，仍使用 Wi-Fi 正常的原版 r40 小根。内核完整编译成功，字符串与产物哈希已核对；因设备已停止且当时没有 UEFI ADB，r66 还没有真机充电验收。验收项是日志出现 `battery-chg: PM8150B SMB5 configured, USB input limit 3000000 uA, fast-charge limit 4150000 uA, AICL on`，并在相同屏幕负载下观察 `current_ma`、`charger_state` 和电压趋势。

| r66 资产 | 字节 | SHA-256 |
|---|---:|---|
| `drivers/board/battery.c` | 38,830 | `d02fffc74cc983b1b32673e2900a2206525c8b8a3b949437aa846e6704be8dd1` |
| `Documentation/boot-args.md` | 65,817 | `0255a36e9781ec9336a866329ce7175f48ad9906a955963529270d5e39ccadaf` |
| `Documentation/drivers.md` | 31,257 | `e3793e621023c874709b704671d4d464231c1b661985a419efd42d8862d3e46e` |
| `mach.development.bcm2837.a640-wcn3990-r66-smb5-chg` | 20,245,048 | `cd9c5904abf09a83e5c2b9df99674e597a3fe140ebb71f3ce1a50ff1584e2e05` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r66-smb5-chg.bin` | 28,642,224 | `10c4120e1a2db541226f84dd2ad964550a615e129b92fe432d31e449489712bc` |
| `deploy-r66.sh` | 876 | `10df1b446f1df2937ce64cf0ad81c7d6c4830df0be7df39420bc7bce916c4878` |

### r67 USB PD 固定档位快充

- r66 只配置 SMB5 的电流上限，不能让 100W USB PD 充电头自动从 5V 升压，因此不能算快充适配完成。M1971 的 Android FDT 同时给出 PM8150B PD PHY（`qcom,usb-pdphy@1700`）和本机 Sink 能力：`5 V/3 A`、`9 V/3 A`、`12 V/2.25 A`；魅族 16s 的 mCharge 规格对应最高 24W 档。
- r67 在 `drivers/board/battery.c` 增加 opt-in 的 PM8150B USB PD Sink，启动参数为 `battery_chg=1 usb_pd=1`。驱动从 SPMI 识别 Type-C（PPID `0x215`，peripheral `0x15`）与 PD PHY（PPID `0x217`，peripheral `0x17`），只有两者均归当前执行环境所有且写通道映射成功时才启动。
- PD 实现按上游 Linux `qcom_pmic_typec_pdphy.c` 的寄存器路径工作：
  - 读取 Type-C `0x15:0x0b` 的 attach/VBUS/当前角色和 `0x15:0x06` 的 Rp 电流档；只在充电器作为 Source、VBUS 存在时协商；
  - 将 PD PHY `0x17` 配置为 PD 2.0、Sink、UFP，写入 `MSG_CONFIG 0x40`、enable `0x46`、帧过滤 `0x4c=0x21`、RX acknowledge `0x4b`；
  - 发送 `Get_Source_Cap`，从 `RX 0x80` 读取 Source_Capabilities；
  - 只接受固定 PDO（Fixed Supply），并且只匹配 M1971 的 5V/3A、8V/3A、9V/3A、12V/2.25A 能力；8V 是魅族传统 mCharge 档，9V/12V 是用户 100W PD 充电头可用档位；
  - 按功率选择可用的最高档，并受 Type-C Rp 电流和手机 Sink 上限约束；9V/3A 与 12V/2.25A 同为 27W 时优先较低电压，降低发热；
  - 发送 `Request`，只在收到 `Accept` 和 `PS_RDY` 后更新 SMB5 输入限流并记录合同。`Reject` 会尝试下一档；超时、Hard Reset 或无响应都保持/退回 5V，不会请求 PPS、AVS、EPR 或超过本机表内的电压。
- 该实现不驱动 USB 数据角色切换、不改变 UEFI ADB，也不依赖 Android 重启。升压和限流由 PM8150B 硬件完成，r67 只负责 Type-C/PD 协议与 SMB5 限流同步。
- r67 已通过完整内核编译，并检查了二进制中的参数和日志字符串。尚未完成真机 PD 验收，因为当时手机电量过低且 UEFI ADB 离线；不能把“已编译”写成“已快充”。
- `workbench/battery_driver_test.c` 补上假内核没有的 SPMI lock/unlock 空桩后，电池驱动的 36 个主机场景全部通过；测试覆盖 UEFI 缓存、电量估算、异常电流、续航时间和 DSP/loader 切换。
- r67 已通过 UEFI ADB 在真机启动到 SpringBoard。`stage7-r67-usb-pd-pc.log` 第 147–153 行确认：
  - `battery-chg: PM8150B SMB5 configured, USB input limit 3000000 uA, fast-charge limit 4150000 uA, AICL on`；
  - `battery-pd: PM8150B USB PD sink started`；
  - 电脑 USB-C 口的 Type-C Rp 为 500mA，PD PHY 启用了 Sink 并发送 `Get_Source_Cap`，但电脑没有返回 Source_Capabilities；驱动按设计发送 Hard Reset 后仍无响应，记录 `keeping 5 V` 并安全回退；
  - 系统运行期间 SMB5 读数恢复为 `SOC=13–14%`、`V=3617–3688 mV`、`I=1248–1391 mA`、`charger_state=3`，读数为 0 失败。
- 当前已验收的是 SMB5 配置、PD PHY 启用、电脑源回退路径和系统稳定性。100W 充电头的 Source_Capabilities、升压合同和电流提升仍需在保持 r67 系统运行的情况下拔掉电脑线、接入充电头后抓日志确认。
- 真机验收步骤：在 UEFI ADB 在线时推送 r67 并 `shell start`，从日志确认 `battery-pd: sink enabled...`、`requested PDO ...`、`contract ready, 9000 mV at 3000 mA`（具体档位以充电头 PDO 为准）和 `PM8150B input limit`；随后应看到 SMB5 `current_ma` 明显上升、电池电压不再持续下降。若日志显示 `keeping 5 V`，说明 PD PHY 初始化、Type-C 状态或充电头 PDO 之一未满足，继续保持安全回退。

| r67 资产 | 字节 | SHA-256 |
|---|---:|---|
| `drivers/board/battery.c` | 57,624 | `b50777f69940d7b77d1daf9af78e14f9fca6a7faa50e941c837a533feb793ef4` |
| `Documentation/boot-args.md` | 66,061 | `899d6593b1621589eafd113adbc4b121ea06b012285919f575945b32a6d08716` |
| `Documentation/drivers.md` | 31,303 | `62f6e356c4acf076de966e24d46ec0534192dfb330dd35aa6b115cee3b000113` |
| `mach.development.bcm2837.a640-wcn3990-r67-usb-pd` | 20,278,400 | `cf800be424637d6591dabc19d7aeb46fb4b8a31aca19db124852c808a1ccc65f` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r67-usb-pd.bin` | 28,675,584 | `271b347e57728932261e10b135fb8ff3e58708670e3fd83c49cd9f835ff9fc76` |
| `deploy-r67.sh` | 874 | `be86559fb9d66534470d4279c276511c931af57a902b379b355708e5f2bad912` |
| `kernel-r67-pd-build.log` | 72,221 | `4edf7d0adfac9941b82857ad7086754754d186d5b466fbbb348ab38c6b6cc54c` |
| `workbench/battery_driver_test.c` | 55,704 | `2604046de0fbd50944a9958ad2acb7c038d11ff91d6c74eb1b9b804b67125855` |
| `stage7-r67-usb-pd-pc.log` | 225,587 | `615529865743fa77a972f307514e85d47640aea501b732adfac1186216e7ac98` |

### r68 vdd-pdphy 供电修复

- 核对 M1971 Android FDT：`qcom,usb-pdphy@1700` 的 `vdd-pdphy-supply` 指向 `regulator-pm8150-l2`，电压为 `0x2ee000`（3072mV），要求 HPM。r67 只配置 PD PHY 寄存器，没有打开 PM8150 L2，因此即使寄存器可访问，模拟 PD 收发器也可能不上电。
- r68 在 `battery_usb_pd_init()` 中先通过 HAKIOS 已有的 `board/qcom_vreg.h` / RPMh 命令接口查找 `ldoa2`，以 `VREG_PMIC5_PLDO` 范围校验后请求 3072mV、`PMIC5_LDO_MODE_HPM` 和 enable。只有该 vote 成功才启动 PD Sink；失败则明确记录并保留 5V。
- r68 真机日志 `stage7-r68-pd-power-pc.log` 第 149–156 行确认：
  - `battery-pd: PM8150 L2 (vdd-pdphy) enabled at 3072 mV in HPM`；
  - `battery-pd: PM8150B USB PD sink started`；
  - SMB5 3A 输入限流、4.15A 电池快充上限和 AICL 均配置成功；
  - 电脑 USB-C 源仍报告 Type-C Rp 500mA，不返回 `Source_Capabilities`，PD 线程发送 Hard Reset 后仍按设计保持 5V。
- 该日志验证了 L2 供电和电脑源回退路径。100W 充电头是否返回 Source_Capabilities、是否接受 9V/3A 或 12V/2.25A、PS_RDY 后 SMB5 电流是否上升，仍需在 r68 保持运行时切换到 100W 充电头后验证。
- `battery_driver_test.c` 增加假内核的 RPMh/命令数据库空桩后，36 个电池场景全部重新执行通过。

| r68 资产 | 字节 | SHA-256 |
|---|---:|---|
| `drivers/board/battery.c` | 59,504 | `46328f80b88c54f81e1cfa3a95272c2e1e4d0d2329e2988dec187307cbec78f9` |
| `Documentation/boot-args.md` | 66,068 | `034edf7468d652c0eb4ecaf5b271056765abd9f53ca35abee4ae2a38735763ff` |
| `Documentation/drivers.md` | 31,303 | `62f6e356c4acf076de966e24d46ec0534192dfb330dd35aa6b115cee3b000113` |
| `mach.development.bcm2837.a640-wcn3990-r68-pd-power` | 20,278,504 | `92c8bdee7ccd0767442df95c948aad3d1998955f1f3952e794dbf079b5f9711e` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r68-pd-power.bin` | 28,675,696 | `18cb19be63156c886d6e70b2c0696af54997c21a968dbbda7bc7ec5ea9ddae64` |
| `deploy-r68.sh` | 876 | `5cbaaca8292659a7b4f495cbcd3bf52b4c6739f28c0a6f18e5f6df562baa4f79` |
| `kernel-r68-pd-power-build.log` | 72,221 | `82c7b38398c5d09a9bb2ee67ab4da78a1d1d689286956832255a79efe6a94de4` |
| `stage7-r68-pd-power-pc.log` | 170,113 | `c4939dec6a2c461fe8271a5f894f9240ad5efb8ab717cde4facdcf0c77cd4b95` |
| `workbench/battery_driver_test.c` | 55,862 | `04b7ec95996e0b32206e9d5ab8cc8fc1cf8010ec52e7d8d2d71474449d9354cc` |

### r69 PD 原始状态与一加 USB-A 充电器结论

- r69 增加 Type-C、APSD 预留状态和 PD PHY 回读日志；已部署的 r69 载荷记录 Type-C 原始值、PD PHY 配置和 PD RX 状态。
- 电脑 USB-C 口：`Type-C misc=0x2b snk=0x08`，即已连接、VBUS 正常、当前为 Sink，Rp 为默认 500mA；PD PHY 回读 `config=0x1 enable=0x1 filter=0x21 rx_ack=0`，随后 2 秒内无 RX，发送 Hard Reset 后仍无 Source_Capabilities，按设计保持 5V。
- 用户将线切换到一加 100W 充电器后：`Type-C misc=0x29 snk=0x08`，Rp 仍为默认 500mA；`rx_ack=0 rx_size=0 rx_status=0`，没有任何 PD 消息。切换瞬间 SMB5 读到约 `-1.9 A` 电池电流（充电方向）和约 `3.9 V` 电池电压，属于 5V/2A 级别的普通输入，不是 100W 快充。
- 用户确认该充电器是“一加手机充电器”，线为 USB-A→USB-C。一加 100W Warp/SuperVOOC 使用 USB-A 端私有握手和专用线材，非一加设备不会得到 100W；它也不走 USB PD。因此 `snk=0x08`、无 Source_Capabilities 是充电器/线材的物理协议边界，不是 r68 的 `vdd-pdphy` 或 SMB5 驱动失败。
- 当前 HAKIOS 的 PD 路径适用于标准 USB-C→USB-C PD 充电器；要触发 9V/3A 或 12V/2.25A，需要标准 PD 源，或使用魅族 16s 原装 mCharge 充电器。未实现一加私有 Warp/SuperVOOC 协议，也没有通过私有协议绕过其设备认证。

| r69 资产 | 字节 | SHA-256 |
|---|---:|---|
| `mach.development.bcm2837.a640-wcn3990-r69-pd-trace` | 20,278,504 | `ed5834ebd14a2f0e997401dfb4f6661df59e5e9fc678ac3ef67be4d7c254ead2` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r69-pd-trace.bin` | 28,675,696 | `4f929c7b1bac4f63308defa74e1e70e870e44e0ab3efa51a26ef59c92aaa163c` |
| `kernel-r69-pd-trace-build.log` | 72,221 | `260dde9f5fa92563422c17ffe3338dcc4b18d82dc9d6c2b20d0928eaae1a1577` |
| `stage7-r69-pd-trace-pc.log` | 404,700 | `7251532932d01a0ecb2ef80b244286948ca65b71cc5feeccedf80c35eea2453d` |
| `stage7-r69-pd-trace-100w.log` | 1,001,501 | `fa66caaa05cb924110bf4086bc9e79b17a71fd93c0f74adbce53d3a259eefd45` |

### r71 固定身份与蓝牙地址漂移修复

- r67 日志显示 `bluetoothd` 重启时本机地址从 `[redacted-mac]` 变为 `[redacted-mac]`，并出现 `FindLocalMacAddress Deleting local address from plist`。BLE 配对链路密钥绑定本机地址，地址漂移会使已配对手机反复连接失败；这与此前“多次失败、偶尔成功”的现象一致。
- 按 HAKIOS 官方 `tools/identity.py m1971` 为这台 M1971 生成固定 64 位身份种子，保存在 WSL 的 `<WSL-root>/.config/darwin/identity/m1971`（官方要求位于仓库外）。由该种子派生固定序列号 `[redacted-device-identity]`、ECID `0x[redacted-device-identity]`、Wi‑Fi 地址 `[redacted-mac]` 和蓝牙地址 `[redacted-local-bt-mac]`；种子不写入文档或仓库。
- r71 启动参数增加 `identity=<该机固定种子>` 与官方诊断参数 `bt_trace=4000`，内核和 r40 小根不变。Loader 日志第 69–70 行确认 `identity: serial number [redacted-device-identity], ECID [redacted-device-identity]`、`identity: from the payload`，不再显示随机身份。
- r71 真机启动后，`bluetooth: Got local-mac-address: [redacted-local-bt-mac]` 与固定身份一致；BlueTool `boot/init` 成功，`bluetoothd` PID 171 打开 `com.apple.uart.sk.bluetooth`，HCI 跟踪中持续出现 LE 扫描、广播报告和经典扫描。
- 该修复保证同一次启动中 `bluetoothd` 重启以及后续启动时本机蓝牙地址稳定。当前仍为 `ufs_write=0 var_apfs=0`，`/private/var` 在 RAM 中，因此整机重启后的配对数据库持久化仍未完成；下一步是在 r71 上重复连接 OPPO 手机，对比失败与成功的 HCI 记录，再按官方数据卷流程推进持久化。

| r71 资产 | 字节 | SHA-256 |
|---|---:|---|
| `mach.development.bcm2837.a640-wcn3990-r71-stable-identity` | 20,278,504 | `58c87fe5d2744c630a388265837488eaaa769fe86e7a0fb815982d08e7775238` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r71-stable-identity-bt-trace.bin` | 28,675,728 | `0b2543e432ceb2188ee1902d2c52088f135161f62ded8200613b212d167be8d7` |
| `stage7-r71-stable-identity-boot.log` | 232,964 | `90df7511d61e5c5b18415446f3329ce30768c60edc6cc278542d62067ddecc17` |
| `stage7-r71-stable-identity-ready.log` | 677,253 | `5471ae31763e9f20342e2357a26ba5044627b092ed6508fc932993ecb57488b1` |

### r72–r73 SSP 配对确认桥接与高速 UART 恢复

- `stage7-r71-pairing-scan.log` 捕获了用户多次连接 OPPO Find X10 Ultra 的完整 HCI：
  - `Connection Complete` 全部 status `0x00`，说明建链成功；
  - 控制器持续发出 `User Confirmation Request (0x33)`，但绝大多数尝试中 `bluetoothd` 没有发出 `User Confirmation Request Reply (0x042C)`；
  - 对端随后返回 `Simple Pairing Complete status=0x13`（Remote User Terminated Connection），随后断开 reason `0x13`；
  - 唯一一次本机发出 `0x042C` 后，对端返回 `Simple Pairing Complete status=0x05`（Authentication Failure），随后断开。
- 因此界面上的 `Pairing Unsuccessful` 不是建链、固件或本地 MAC 问题，而是 HAKIOS 当前缺少蓝牙配对确认框，`bluetoothd` 等待用户确认，OPPO 端最终终止 SSP。
- r72 在 `drivers/board/bt_host.c` 与 `bt_hci.h` 增加显式 opt-in 的 `bt_pair_confirm=1`：
  - 控制器发来 `HCI_User_Confirmation_Request` 时，桥接按事件中的 BD_ADDR 组装并发送 `HCI_User_Confirmation_Request_Reply (0x042C)`；
  - 该确认事件不再交给 `bluetoothd`，避免它继续等待不存在的确认界面；
  - 控制器对桥接 `0x042C` 的 Command Status/Complete 也由桥接吸收；
  - 默认关闭；有数字比较界面的端口应由用户确认。`bt_hci_test` 新增 `pair_confirmation` 场景并通过。
- r72 真机首次验证时，WCN3990 两次在切到 3.2 Mbit/s 后既未收到 vendor event，也未能在新速率重读版本，导致蓝牙整体未启动。r73 在 `bt_uart.c` 增加高速失败恢复：把主机 RCG 恢复为 7.3728 MHz/115200，重新给 WCN3990 上电并读取版本，再重试一次 3.2 Mbit/s；第二次仍失败则保留 115200 继续固件下载，而不是终止蓝牙。
- `stage7-r73-bt-retry-live.log` 确认两次切速均失败后执行 `continuing at 115200`，随后 `bt-uart: done`、固定地址 `[redacted-local-bt-mac]`、BlueTool `boot/init`、`bluetoothd` 通道和 LE/经典扫描均正常。`bt_uart_test` 与 `bt_hci_test` 全部场景通过。
- 当前 r73 在 115200 下蓝牙可用，配对自动确认已启用；等待用户再次点击 OPPO Find X10 Ultra，检查是否出现 Link Key Notification、Authentication Complete status 0 和 Encryption Change。115200 下扫描吞吐低于 3.2 Mbit/s，后续仍需定位切速失败原因并恢复高速 UART。

| r73 资产 | 字节 | SHA-256 |
|---|---:|---|
| `drivers/board/bt_host.c` | 32,825 | `ed77685d4367a2b71bdad54e8fb35a00dca25929174669f78677d33ee59b08f5` |
| `drivers/board/bt_hci.h` | 21,918 | `e3c51425c7eda73b112f99e3b45eba682a5ed3be99e84e5cee11238f48670fd0` |
| `drivers/board/bt_uart.c` | 42,021 | `2d52569559a53b9f33265e29f7c108aabb5a6d83174cbd972f0a4e918bbf8f7c` |
| `workbench/bt_hci_test.c` | 11,367 | `42bfb921162dd0ef0983778af098334467736ecdef0cbcdd22e03659e3c8cb18` |
| `Documentation/bluetooth.md` | 19,890 | `d390072fa394e08ecf3941ba904d4ff9e6e162dd82960364f860b7da3f0250bb` |
| `Documentation/boot-args.md` | 66,336 | `ced8419d791f795b7b349ec216ee05f7089bbdc310005ffb9bcb155a26d2db4b` |
| `mach.development.bcm2837.a640-wcn3990-r73-bt-retry` | 20,278,784 | `4a2656d73c01d6d53b3e8951d15152ba0a34f679bfe44d533342079c913c301f` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r73-bt-retry-pair-confirm.bin` | 28,676,016 | `73686c6ef13eb2385d6358a0d4b940c42f74c5aa698bcb30c8529a0ef964bdfe` |
| `stage7-r71-pairing-scan.log` | 1,075,805 | `c3e722c178b823f77ee6b0371ce22714f3db8a6b158fe261edecdde50338f0d2` |
| `stage7-r73-bt-retry-live.log` | 633,209 | `a8c6963009bcb9bb3ef095502aa02836c81025bc2120a4f56cbc410bb76c0b46` |

### r74 配对验收与持续 LE 扫描

- `stage7-r73-pair-and-scan.log` 完成 SSP 配对验收：
  - 桥接两次收到 OPPO `[redacted-peer-bt-mac]` 的 User Confirmation Request，并自动发送 `0x042C`，日志分别为 `bt: ~#864 ... 01 2c 04 06 [redacted peer HCI address bytes]` 和 `bt: ~#1999 ...`；
  - 两次 `Simple Pairing Complete` 均为 status `0x00`，随后均有 Link Key Notification、`Authentication Complete` status `0x00`、`Encryption Change` 0x02；
  - 后续重连使用已存链路密钥，handle 4 的 `Authentication Complete` status `0x00`；`Disconnection Complete reason 0x16` 是本地主动断开；
  - 配对成功后，用户仍反馈扫描慢、耳机等设备找不到，问题与配对链路已分离。
- 同一份 r73 扫描日志显示：控制器收到 11 个不同 BLE 地址和 1 个经典蓝牙地址（OPPO）；LE `0xfe29` 在日志中反复 Enable→Disable，控制器每次只工作很短时间，这是扫描慢的主要驱动侧原因。
- r74 在 `bt_host.c` 增加显式 `bt_scan_hold=1`：Broadcom 多核切换产生的短 Disable 由桥接本地回 Command Complete，不向控制器发送 HCI Disable；100ms 内没有再次 Enable 才真正停扫，遇到 HCI Create Connection 会立即冲刷待停止的扫描。
- `stage7-r74-scan-hold-live.log` 已确认：
  - `fe29 disable` 在桥接本地得到 `=#1561 ... 01 29 fe 00`，控制器未收到真正的 `0x2042 disable`；
  - 空闲后记录 `bt: scan held across core switches; stopping after the idle period`，随后才发送 `~#1589 ... 01 42 20 06 00 01 00 00 00 00`；
  - r74 本次启动的 3.2 Mbit/s 切速一次成功，收到 vendor event `04 ff 02 92 01`，固定 MAC、BlueTool、`bluetoothd` 通道和配对桥接均正常。
- 下一步在 r74 蓝牙设置页保持打开，比较相同环境下广播数量/结果出现时间；若控制器仍收不到耳机、电脑或电视，则要求目标设备进入配对/可发现模式后再判断，不能把私有广播或未可发现状态当作漏报。

| r74 资产 | 字节 | SHA-256 |
|---|---:|---|
| `mach.development.bcm2837.a640-wcn3990-r74-scan-hold` | 20,278,864 | `fd6f520c77323098326b08a273739be2ec4863077ec53134952f225448390cf8` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r74-scan-hold.bin` | 28,676,112 | `af459a7d2928ea871b726cd1c1058b6c455de3e88612787418c0c91ee88ccf0f` |
| `stage7-r73-pair-and-scan.log` | 994,653 | `cb075e89ecff7e9940dd710bdb1f1423cfc7c7e9d63ae9dff04ae7ec26764697` |
| `stage7-r74-scan-hold-ready.log` | 568,394 | `1888402468130dacf8a1e3f2bde4c0f2a763dacdb06d80520122a8d899171d34` |
| `stage7-r74-scan-hold-live.log` | 793,653 | `048c9638b3babe746a6412ef2ec39027ead54a3c0d67c8590808ee7956da6f7e` |
| `drivers/board/bt_host.c` | 34,184 | `dc84853bfbe0beef1bf4e05887eaedc87f99b8fe663046803289371df1f78b26` |
| `Documentation/bluetooth.md` | 20,505 | `b3cbd70e2609bdc7da471c3d607a17947b8af9606fbeef65df05b4af273054e8` |
| `Documentation/boot-args.md` | 66,547 | `475abf2c18c0899df393be2004451e6f3660d7f131a529daf744573548657b8b` |

### r75 扫描保持与新参数冲突修复

- 用户反馈 r74 “蓝牙打不开”。`stage7-r74-scan-hold-live.log` 末尾给出了直接原因：扫描保持期间控制器仍在扫描，`bluetoothd` 随后发送新的 `0xfe37` 扫描参数；桥接直接把它翻成 HCI `0x2041 LE Set Extended Scan Parameters`，控制器按规范返回 status `0x0c Command Disallowed`，随后 `bluetoothd` 退出并关闭蓝牙通道。
- r75 在 `bt_host.c` 中增加扫描状态冲刷：当 `scan_enabled` 为真而 `bluetoothd` 发来新的 `0xfe37` 时，先发送真正的 HCI `0x2042 LE Set Extended Scan Enable(disable)`，再转发新的 `0x2041` 参数命令。HCI 命令顺序保证控制器先停扫再改参数。
- 桥接自己发出的 disable 会产生 Command Status/Complete；`bt_hci.h` 新增 `bt_scan_disable_answer()`，`bt_host.c` 用计数吸收该响应，避免把 bluetoothd 没有发送过的命令结果交给它。`bt_hci_test` 新增 `scan_disable_answer` 场景，全部 10 个场景通过，内核完整编译成功。
- r75 已在真机部署到 SpringBoard。`stage7-r75-scan-flush-live.log` 确认蓝牙通道由 `bluetoothd` 打开后持续保持，`0x2041 status=0x0C` 出现次数为 0，未再出现 `bluetoothd terminated` 或通道关闭；r75 只修复扫描状态机，不改变固定 MAC、SSP 自动确认、UART 重试/回退或 SMB5/PD 行为。
- 本次 r75 启动的 3.2 Mbit/s 切速失败一次，自动恢复后第二次成功，日志继续完成 `crbtfw21.tlv`、`crnv21.bin`、HCI Reset 和 BlueTool 交接；固定 MAC 仍为 `[redacted-local-bt-mac]`。
- r75 当前日志尚未包含用户打开蓝牙设置页后的扫描流量（LE/经典唯一地址均为 0），因此扫描覆盖仍需在设置页保持打开后抓取。

| r75 资产 | 字节 | SHA-256 |
|---|---:|---|
| `drivers/board/bt_host.c` | 34,508 | `f0f8454c353126a2f448396a08a827623ba2f1d0a9e3092439bd299641aea2b9` |
| `drivers/board/bt_hci.h` | 22,308 | `8d62ba1480ff5dc72b293914f921283e73dcf3563716420e935bb1ab90f49067` |
| `workbench/bt_hci_test.c` | 11,943 | `c6d0c495bdb46dd5eb32d49de3203547902456bce6aacbda7c46c11d0d715015` |
| `Documentation/bluetooth.md` | 20,648 | `91464dc8d93acec7184c3101bb7e1fc2a3425de29b241e72b8be971a083d0f5e` |
| `Documentation/boot-args.md` | 66,569 | `4e07334399369a297973e1945aab4d7a30c032c7827bb8329e941a2faeaa696e` |
| `mach.development.bcm2837.a640-wcn3990-r75-scan-flush` | 20,278,896 | `a6d4e1fb4d0bc9281acfe0ed3c7040c318d82292c33a03d7e49cdb8d2b9570dd` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r75-scan-flush.bin` | 28,676,144 | `770740d4333e754c31ab6654a11831dea130fe1db45f00e5262d9e8930c4bdc2` |
| `stage7-r75-scan-flush-ready.log` | 565,329 | `6c95b75b229375a4b1d14f830c735b930b2973292fa8086941617a752997b43c` |
| `stage7-r75-scan-flush-live.log` | 680,848 | `7be2aed224c9dba82b4376c01a1becdbd88dee3c6b37754566920a886032f710` |

### r76 只缓存控制器已接受的扫描参数

- 本轮重新核对 HAKIOS 官方 `darwin` 分支当前头 `f52ccab49d3ac6e22d2eed7f984e6f76984ef154` 的 `Documentation/bluetooth.md`、`drivers/bluetooth/bt_host.c` 和 `drivers/bluetooth/bt_hci.h`。上游仍由 HCI 桥把 Broadcom 多核命令 `0xfe37/0xfe29` 翻译为 HCI 扩展扫描 `0x2041/0x2042`，尚未包含本机所需的 `bt_scan_hold` 扫描保持策略；r76/r77 属于在官方桥接路径上补充 M1971 端口状态机，不引入 Unixnu/R175 实现。
- r76 把每个已翻译 `0xfe37` 的 HCI 参数随对应 pending 命令保存。只有控制器对 `0x2041` 返回 Command Complete、status 0 后才把参数记为已生效；拒绝、截断或仅 Command Status 的响应不进入缓存。新的参数请求会递增 generation，防止旧响应覆盖新请求；HCI Reset 会清空缓存。
- 首次完整链接暴露了可复现构建配置缺口：本机 Wi‑Fi 使用 `ath10k.o`，但 `work/build_kernel_m1971.sh` 没有导出 `DARWIN_WIFI_OBJECT`，构建脚本错误地链接了缺少 `lx_station_country` 的旧 `ath11k.o`。已在构建脚本固定导出 `$XNUDEPS/build/ath10k/out/ath10k.o`，随后完整内核链接成功。这是 M1971 构建配置修复，不是蓝牙运行时改动。
- `bt_hci_test` 新增 `scan_parameters_result`；`bt_host_test` 新增 `scan_parameters_cache`，模拟控制器拒绝、接受、重新配置和复用，在 AddressSanitizer/UndefinedBehaviorSanitizer 下通过。
- `stage7-r76-scan-cache-live.log` 真机验证了缓存路径：`identical scan parameters kept the controller scanning` 出现 3 次，通道打开后统计为 `0xfe37` 请求 21 次、真正下发 `0x2041` 18 次、本地确认 3 次、真正 disable 9 次；`0x2041 status=0x0C`、通道关闭和 `bluetoothd` 退出均为 0。
- r76 同时证明单组精确缓存仍不够：日志中 `bluetoothd` 每轮先发窗口 48 的参数，再发同一间隔/类型但窗口 43 的另一核参数。两者交替使单槽缓存不断失效，所以继续做 r77。

| r76 资产 | 字节 | SHA-256 |
|---|---:|---|
| `mach.development.bcm2837.a640-wcn3990-r76-scan-cache` | 20,279,056 | `f7b874a555b2058beb055b290d701d0b014252b9e4879415e9d390e5378f1e29` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r76-scan-cache.bin` | 28,676,304 | `c1e6308a714256af6f95969131cf706429e605ef33ee78c44fad45b3ea11884b` |
| `kernel-r76-scan-cache-build.log` | 72,146 | `fa6274948d07ae6930f22fa35a3af4aecd6052f0c7c5e6520d84aea1136140fc` |
| `stage7-r76-scan-cache-ready.log` | 564,808 | `c54ea4b5315d79e70024f0db295bd63caae40244af6b31092ea561541b1ba4a3` |
| `stage7-r76-scan-cache-live.log` | 682,155 | `4471ef10ca9dd69341dc13dacce41d2191b56b0381b9827f8cb0938acdb53d22` |

### r77 双核扫描窗口覆盖

- r77 从真机原始命令确认两组 `0xfe37` 的 own address、filter、PHY、扫描类型和 interval 相同，仅双核选择字节与扫描窗口不同；翻译后的 HCI 窗口分别为 48 和 43。`bt_hci.h` 新增 `bt_scan_parameters_same_family()` 和 `bt_scan_parameters_better()`：同一配置族内保留较宽窗口，较窄窗口由活动扫描覆盖。
- `bt_host.c` 在已接受参数仍有效时，对完全相同参数和同族较窄窗口本地返回 `0xfe37` Command Complete，不再停扫重配；扫描类型、interval、filter、PHY 改变时仍先发送真实 HCI disable，再下发新的 `0x2041`。缓存仍只接受 status 0 的完成响应，HCI Reset 仍清除缓存。
- 最终主机验证：`bt_hci_test` 12 个场景、`bt_host_test` 3 个场景全部通过（ASan/UBSan）。完整内核构建成功，r77 内核 20,279,088 字节。
- `stage7-r77-scan-cores-live.log` 与 `stage7-r77-scan-cores-soak.log` 已在真机验收。累计日志中通道打开后：`0xfe37` 请求 20 次，真正下发 `0x2041` 仅 3 次，本地确认 17 次，其中 `identical scan parameters kept the controller scanning` 4 次、`another scan-core window is covered by the active scan` 4 次；真正的 HCI disable 6 次，HCI enable 12 次。
- 同一份 r77 日志中 `0x2041 status=0x0C` 为 0，蓝牙通道关闭 0 次，`bluetoothd` 退出/崩溃 0 次。收到 23 条 LE 扩展广播报告，共 6 个唯一 BLE 地址。
- r77 还发送了经典蓝牙 HCI Inquiry `0x0401`，控制器返回 Command Status status 0；随后收到 Extended Inquiry Result `0x2f`，其中地址 `[redacted-peer-bt-mac]`、名称 `OPPO ...`，证明经典设备发现链路工作。r77 未由自动日志完成新的配对点击；配对桥接沿用 r73 已在真机两次成功的实现，本轮回归测试覆盖其纯逻辑且未改动该路径。
- r77 当前已加载在手机 RAM 中运行；Boot 分区的 UEFI 未被修改。整机重启后 `/var` 仍在 RAM，配对数据库持久化仍属于后续数据卷任务。

| r77 资产 | 字节 | SHA-256 |
|---|---:|---|
| `drivers/board/bt_host.c` | 36,627 | `c1076ece08414185834d7e5ab11b6295892cbb42983c1d35c68a009d4852bfc4` |
| `drivers/board/bt_hci.h` | 23,727 | `4fd6921c772da74ceecef18bb5a7300045b543d717274d5ec6fdc6ba350dbed4` |
| `workbench/bt_hci_test.c` | 13,915 | `e55530d0ba1d8d687dfa636de7f388a5c0954a0abf7acb5615ca42ee902a146a` |
| `workbench/bt_host_test.c` | 13,094 | `e93ad9e46712e4dce2d194bff179e92607fccaf1c2dc6af26a7bbde2a1ea8525` |
| `Documentation/bluetooth.md` | 21,353 | `2563832e521c9e1e0c70c6aeb2d3a5f6e277afd58c06fb79d2e6efe9f9d042d1` |
| `Documentation/boot-args.md` | 66,763 | `1e7071c8d584f23e6ee7a392a7cf5bb6066d6659c88cd8ba7559bc8d8c5e1058` |
| `work/build_kernel_m1971.sh` | 409 | `856bbfb30d3c152b15ec99b15850bb24aac2074edd22ff5c0712981859eea6a9` |
| `mach.development.bcm2837.a640-wcn3990-r77-scan-cores` | 20,279,088 | `9f5f3433046c50fc2d7a97080d3096d1500b3d6690e68a2cd0f6de63d96fc20f` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r77-scan-cores.bin` | 28,676,336 | `9b23c7aaa7297977ad722a9682a001c5e7131c672ae9dd9f2bc9d8e3d96df318` |
| `kernel-r77-scan-cores-build.log` | 72,276 | `c78e469899aad445e1540c526c9cc01c07167a01bd5515506ee5cbfe7f753a22` |
| `stage7-r77-scan-cores-live.log` | 612,616 | `57df02e5bcfdd03377e13c6c7775bdaf48dba8af512610606c778d2b3c8574e8` |
| `stage7-r77-scan-cores-soak.log` | 712,767 | `040cb358f684723b96250681f29a0f42b9a6fbdb8d79365d9d7be492b7f67f07` |

| r56 资产 | 字节 | SHA-256 |
|---|---:|---|
| `mach.development.bcm2837.a640-wcn3990-r56-bt-alias` | 20,244,696 | `8ad9082fa89e9ee8ea8b8bf7292b53bc7ec7188a2c6e10be3ca250943acfd746` |
| `run-payload-stage6-wifi-cpu8-thermal2-kernel-r56-bt-alias.bin` | 28,641,856 | `42620a7d8503dd713365d940f7aa8230fe87a0913386daeaee9dc1947f36b1b0` |
| `root26-m1971-arcturus-a640-r40-gmem-base.apfs` | 4,194,304 | `5cb4b79c19e7a29ae0189cba87841646e1f4394267d8bf4b902a5945efedadc2` |
| `drivers/board/bt_qca.h` | 9,904 | `f869e93cdda31f917dbc9c1846e820548c49d8b432e84276aa3da800b9922b43` |
| `drivers/board/bt_uart.c` | 37,119 | `86eac372cd56a0bb7c012ee2b3219f9f1b48958c159aa31f539b581ca2e0b6ba` |
| `drivers/board/bt_wcn6750.c` | 56,247 | `e51165be7315a967116cb04068e8967c8896fb8d5ad4ca179d1343d7b2c98b6a` |
| `kernel/lx/src/lx_80211.c` | 102,710 | `ab5563c4ff2f564f5d84448fe2e94947602ee3cd4ae3ef45412094d8485c58b7` |
| `stage7-r56-bt-alias.log` | 678,272 | `06cdbe1fb67a3c2e0491538c03ac68305c8cdfda7c69fc7dc83b822969433ee0` |


## 2026-12-30 上传前状态补充

### r78：蓝牙扫描参数缓存

- r77 的“双核扫描窗口互相覆盖”推断已撤回；官方文档和同平台项目都没有证明这种替代语义。
- r78 只缓存控制器以 `Command Complete status=0` 确认过的完全相同扫描参数；generation 防止旧响应覆盖新配置，HCI Reset 清空缓存。
- `bt_hci_test` 11 个场景、`bt_host_test` 3 个场景通过，ASan/UBSan 通过。
- 真机启动后 BlueTool、`com.apple.uart.sk.bluetooth` 和 H4BC 通道正常，日志出现 `identical scan parameters kept the controller scanning`。尚未完成目标耳机、电脑和电视的最终配对/发现验收。

### r79：NAS 与 modem 状态

- r79 使用 r78 内核，只把 modem 参数改为 `modem_step=11`。
- MPSS step 10 完成；step 11 将 DMS 设为 online，modem 返回 result 0。
- UIM 两个槽报卡状态错误 2、error 3、0 个应用；NAS 自动注册返回 result 1、error 37；GSM/WCDMA/LTE service 均为 0。
- TFTP 请求 `mbn_hw.dig`、`mbn_sw.dig` 时 FirmwarePack 返回 `NOT HERE`。因此蜂窝/NAS 尚未完成。

### 振动器硬件证据

- 实时 FDT 确认 `qcom,haptics@c000` 位于 `qcom,pm8150b@3`，为 LRA，vmax 3400 mV，play rate 6667 us，包含 6 组波形。
- 该硬件尚未接入 HAKIOS 驱动；后续应实现 PM8150B haptics 驱动并在真机完成一次短脉冲与 Darwin 反馈验收。HAKIOS 现有 AW86927 I2C 驱动不适用于该节点。

### 最终设备状态

- 2026-12-30 按用户要求恢复了原始 GPT、2026-11-21 的 Boot/Recovery 备份，并重新格式化完整 117,780,983,808 字节的 `userdata`。
- 手机当前已回到原 LineageOS 17.1，不再运行 HAKIOS；重新上机前需要备份分区、重新建立安全 `darwin` 布局并烧入配对的 UEFI/内核。
