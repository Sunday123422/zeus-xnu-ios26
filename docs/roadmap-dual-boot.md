# 路线图：从当前内核 bring-up 到 Android + iOS 双系统

> 2026-11-30。截至今日的实测状态与后续路线。参考项目全部为公开工程。
> 本文回答两个问题：**下一步怎么修**（借鉴已成功的移植）、**双系统怎么落**。

## 一、已知成功运行的参考项目（证据）

| 项目 | 设备 / SoC | 状态 | 对本项目的价值 |
|---|---|---|---|
| [iOSPlus10](https://github.com/akshaynexus/iOSPlus10) | 一加 10 Pro（negroni）/ **SM8450（与 zeus 同 SoC）** | **iOS 16.7.16 已引导至用户态**（backboardd/SpringBoard 启动，2026-10-24）；iOS 26 内核可构建、未上机 | 同一 SoC 的完整 boot chain、补丁集、驱动移植；本项目的直接母本 |
| [UniXNU](https://github.com/UniXNU/UniXNU) / [DarwinBoot](https://github.com/UniXNU/DarwinBoot) | 小米平板 6S Pro（SM8550）等 | 运行 iPadOS（项目 README） | UEFI 引导层、DarwinBoot、多设备方案；本项目使用的 UniXNU 驱动来源 |
| Project Silicium / Mu-Silicium | ingres（Redmi K50 电竞版，SM8450）等 | UEFI 固件在多机型可用 | zeus 的 UEFI 94 个 DXE 模块 90/94 与 ingres 逐字节相同 |

**关键结论**：同一 SoC（SM8450）上 iOS 已有人跑通到用户态（negroni）。zeus 的差异面
（面板、触控、PMIC、显示 DXE）已在 Phase 2 清点，属于"换驱动"级差异，不是"重新逆向"。

## 二、当前状态（2026-11-30 实机验证）

内核已越过历史上所有已知障碍，当前最后一个 panic 有现成解：

| 里程碑 | 状态 |
|---|---|
| UEFI → 内核跳转 | ✅ band4/band5 探针实机确认 |
| `start_first_cpu` → `arm_vm_init` → 页表/VM 映射 | ✅ 全部通过（NEGRONI EARLY 1–7、vm map dump 可见） |
| `sched_init` | ✅（"timeslicing quantum is 10000 us"） |
| **PRNG 初始化** | ❌ **当前死点**：`read_random` 在 corecrypto kext 注册 PRNG 之前被调用，函数指针为 NULL（pc=0 取指 abort，lr=0xFFFFFE00075A2D0C） |
| 修复 | slop 0013/0014（negroni 无 corecrypto kext 的 PRNG 注册，HMAC-SHA256 DRBG）在 12377 上被 skip，需移植（进行中） |

## 三、下一阶段工作（按参照 negroni 的 T 序）

negroni 的 iOS 26 启动计划（iOSPlus10 `docs/ios26-boot-plan.md`）就是本合同构机的路线图：

1. **T1 首光**：PRNG 修复后，内核应打印版本行并走到 `bsd_init`；预期下一个障碍在
   IOKit/platform expert 或 root mount（无 UFS/HFS 驱动）。
2. **T2–T3**：USB 日志（`negroniusb=2` 等价物）、SMP（cpus=8）、GIC/timer 逐项点亮。
3. **T4**：UFS + HFS+ + crypto + AMFI 移植 → 挂载 iOS root。
4. **T5–T6**：arm64e（stage 2）+ iOS 26 用户态（ramdisk 起步）。
5. **T7**：iOS root 落盘 → SpringBoard。

zeus 特有的驱动差异（相对 negroni）：面板 Visionox 1440×3200（DisplayDxe 配置不同）、
ST FTS 触控（SPI 位翻转，`src/zeus_touch/` 已有实现）、充电/PMIC 配置。这些在 T4 之后逐项接。

### 3.1 存储路线的具体参照（negroni 的实现，同 SoC）

negroni 的 iOS 16 根文件系统模型（iOSPlus10 `docs/notes.md` 1767-1768、1544 行，[V] 实机）：

- `negroni_ufs.c` 把 **UFS LUN 0 上 GPT 分区名由启动参数 `ufsroot` 指定的分区**
  （默认 `userdata`）暴露为 `ufsroot0`；offset 0 = 分区首 LBA，nblocks = 末-首+1。
- `rd=ufsroot0` 挂载 HFS+ root；`negroni_hfs` 是配套的 HFS+ 驱动（含 16K 页的
  clonefile 修正 0204、`DKIOCISSOLIDSTATE` 回复）。
- root 镜像 16 GiB，放在 userdata；userdata 尾部留给固件区域（ADSP/WLAN），互不重叠。

zeus 移植要点：同为 SM8450，UFS 控制器/GPT/PHY 与 negroni 高度相似（补充证据：
zeus 的 `device/ufs_version.txt`、`device/partitions.txt`；UFS LUN 与 143 个分区已记录）；
需换的是 PMIC 时钟/电压投票（PM8350 系）、分区名（zeus 为 `userdata` = sda38）。
双系统场景下把 `ufsroot` 指向**新建分区或划区**即可让 Android 的 userdata 不被触碰。

## 四、双系统方案

### 4.1 阶段 1：RAM 引导（现在就能用，零风险）

`fastboot boot Mu-zeus.img` 直接把 UEFI+内核+ADT 加载进 RAM：
- **Android 全部分区原封不动**；
- 重启（或断电）即回到 Android；
- 每次测试前用 `adb reboot bootloader`，测试后长按电源。

这是整个 bring-up 阶段的工作模式，已持续使用 45+ 次，无任何分区写入。
**在 iOS 能完整启动之前，不要做任何持久化改造。**

### 4.2 阶段 2：双槽持久引导（iOS 能启动后）

zeus 是 A/B 机型（当前 active=_a）：

| 槽位 | 内容 | 说明 |
|---|---|---|
| `boot_a` | Android（Magisk/KernelSU 补丁内核） | **保持不动**，日常系统 |
| `boot_b` | Mu-Silicium UEFI 引导镜像（BootShim+FD+payload 容器内嵌 iOS 内核/ADT） | 覆盖掉的是"Android 回退槽"——需先备份（已有 `backup/partitions/boot_b.img.gz`） |
| 切换 | `fastboot --set-active=a|b` 或 fastbootd | A/B 切换是原厂机制，无需改 GPT |

限制：boot 分区容量有限（zeus boot 分区可从备份确认大小），iOS 内核+ADT 打包后
~10 MB 可行，但 **iOS root 文件系统必须另找存储**（见 4.3）。

### 4.3 阶段 3：iOS root 的存放（三选一，按风险排序）

1. **userdata 划区（negroni 路线）**：把 userdata 尾部划出一段给 iOS HFS+ root。
   需要重分区/重格式化 → **Android 数据清空**（先全盘备份）。成熟、有先例。
2. **新建专用分区（改 GPT）**：GPT 已有完整备份（`backup/partitions/gpt-sda.img.gz`），
   风险可控但比 1 更依赖手工操作；对 Android 无损，空间来自 userdata 缩小。
3. **纯 RAM root（mockfs）**：root 镜像压缩后放 boot_b 的 ramdisk 槽位或 ESP，
   启动时解压进内存。容量受 boot 分区限制，只适合测试与演示，不适合日常。

**推荐**：T7 之前不碰存储；T7 时按 1 或 2 与 Owner 一起定，先做全分区备份校验。

补充（2026-11-30 调研）：UniXNU 生态里有一个 **RamBlock**（RAM-backed block storage with a
persistent overlay）组件，以及 **VerifiedRoot / XnuPrelink** 工具；如果 negroni 式
`rd=ufsroot0` 方案在 zeus 上受限，可作为备选。UniXNU 的 ShengUfs 只支持 SM8550，
本项目应移植 negroni 的 `negroni_ufs.c`（同为 SM8450，见下）。

### 4.4 恢复路径（任何阶段）

- 现有备份：23 个分区 + GPT + SHA256SUMS（`backup/partitions/`，**待复制到离机介质**）。
- fastboot 热键：音量上+下+电源 进 fastboot（UEFI 卡死时可用）。
- 槽位回退：`fastboot --set-active=a` 即回 Android。
- 最坏情况：`fastboot flash boot_a backup/partitions/boot_a.img.gz` 解压后的镜像。

## 五、风险与红线

- 永不写：slot B 的 xbl/abl/uefisecapp、GPT、modemst/fsg/fsc/persist。
- 每次分区写入前：核对备份存在且 SHA256 匹配。
- iOS 侧永远先 `fastboot boot` 验证，再考虑持久化。
