# zeus-ios：小米 12 Pro 原生运行 iOS 施工计划

> 目标设备：Xiaomi 12 Pro，代号 **zeus**，Qualcomm **SM8450**（Snapdragon 8 Gen 1），
> UEFI 平台代号 **waipio**。Bootloader 已解锁的备用机。
>
> 目标系统：优先 iOS 16.x 打通，再上 iOS 26（arm64e）。
>
> 参考实现：`akshaynexus/iOSPlus10`（一加 10 Pro，同为 SM8450），
> `dipa-studio/ios-sweet`（红米 Note 10 Pro，shim 方案），`UniXNU/UniXNU`（引导框架）。

---

## 0. 先把预期钉死

这不是刷机，是**给一个新主板做移植**。参考实现的作者在一加 10 Pro 上花了两个多月、写了几百个内核补丁，
才达到"能进桌面、GPU 可用、蓝牙可用、Wi-Fi 不通"的状态，然后因为机器卖掉而暂停。

对 zeus 的合理预期：

| 里程碑 | 达成含义 | 我的把握 |
|---|---|---|
| M1 内核进得去 | 屏幕出现 DarwinBoot 绿条 + 内核日志 | 中等 |
| M2 iOS 上桌面 | 锁屏、桌面、能滑动 | 中等偏低 |
| M3 触屏可用 | 能点、能解锁 | 中等 |
| M4 GPU 出图 | 从 CPU 软渲染 20fps 变成 60fps+ | 低 |
| M5 无线/音频 | Wi-Fi / 蓝牙 / 声音 | 很低 |
| M6 蜂窝 | 能打电话 | 基本别想 |

**目标先定在 M1。** 屏幕上有第一行内核日志，这件事就算成功了一半——因为它证明了整条启动链对得上。

---

## 1. 关键判断：为什么 zeus 是可做的

三条，按重要性：

1. **SM8450 的 UEFI 平台是 waipio，不是 zeus 独有。**
   Mu-Silicium 里 negroni（一加 10 Pro）就是 waipio 平台下的一个 board 包。
   所以给 zeus 做 UEFI ≠ 从零写固件，而是 **在 waipio 平台下加一个 zeusPkg**，
   把小米自己的显示/触控/UFS 的 DXE 二进制塞进去 + 自己的 DTB。
   这是"配置"级别的工作量，不是"固件工程"级别。

2. **SM8450 有 ARMv8.3 PAC。**
   Cortex-X2 / A710 / A510 支持 `paca pacg bti`（一加 10 Pro 已实测确认）。
   意味着 iOS 26 的 arm64e 用户态可以**原生**运行，不需要像骁龙 888 那样剥离 2960 万个指针签名。
   这也是为什么值得直奔 iOS 26，而不是停在 16.5。

3. **有 128 个现成的 xnu-8796 内核补丁可以参考。**
   `iOSPlus10/external/slop` 里的 negroni 补丁序列覆盖了 SM8450 的：GICv3、PSCI、UFS、DPU 显示、
   RPMh 电源、PMIC、甚至 Adreno 730 GPU。同一颗 SoC，绝大部分可复用。

**唯一的真空**：`uefi-zeus` 和 `zeus` 的 board 包不存在。这是我们唯一必须自己造的东西。

---

## 2. 五个阶段与验收闸门

每个阶段都有明确的 **Gate**——不通过不进入下一阶段。这是防止把机器刷成砖的唯一办法。

### Phase 0 · 环境（现在，手机还没连）

**实测结论：这台 Windows 不能当构建机。**

- adb / fastboot 36.0.2（`E:\platform-tools`）✅
- git 2.55 / Python 3.13 ✅
- ❌ **WSL2 装不了**：DISM 完整功能清单里没有 `VirtualMachinePlatform`，也没有 `Hyper-V`。
  这两个是 WSL2 的前置条件。镜像被精简过（build 26300 却标 Windows 10 Pro）。
  WSL 主功能已启用，但只能到 WSL1，没有真内核 → 无法 loop mount、无法跑 Docker。
- ❌ **虚拟机路线也不通**：15.2 GB 内存，实测可用仅 0.7 GB（VALORANT 占 3.85 GB）。
- ❌ 没有 winget，没有 VirtualBox / VMware / QEMU。

**因此改用 CI-first 架构：所有编译搬上 GitHub Actions，本地只负责刷机与看日志。**

| 任务 | 在哪跑 | 为什么可行 |
|---|---|---|
| XNU 内核编译 | GitHub Actions **macOS** runner | `blacktop/darwin-xnu-build`；参考实现就是这么干的 |
| Mu UEFI 编译 | GitHub Actions **Ubuntu** runner | edk2 + gcc，无需 loop mount |
| ADT / payload / boot.img 打包 | 本地 Python 即可 | 纯文件操作 |
| 刷机、日志解析 | 本地 adb / fastboot | 不需要 Linux |
| iOS HFS+ 根镜像（16 GiB） | **待定**，见下 | 需要 loop mount + 大磁盘 |

> **关键点：把 fork 的仓库设为 public，GitHub Actions 分钟数免费且不限量。**
> 这是绕开坏 Windows 的唯一干净办法。

**iOS 根镜像怎么办**（Phase 4，还很远，先记着三条备选）：
1. 用 U 盘 Live Ubuntu，构建完直接写手机（最省事，不装系统）
2. 按量付费的云 Linux（4C8G，几块钱一天），构建完只拉回镜像
3. GitHub 付费大磁盘 runner（ubuntu-latest 默认只有 14 GB SSD，装不下 16 GiB 镜像）

**Gate 0**：GitHub 仓库可触发一次 Actions 并成功产出 `kernel.macho`。

> 补充：WSL 功能已启用但**需要重启才生效**。因为反正不走本地 Linux，这个重启可以等你方便时再做，
> 不影响 Phase 1（纯 adb）。

### Phase 1 · 指纹与备份（手机连上后，只读，零风险）

跑 `scripts/01-fingerprint.sh`，产出 `device/*.txt`，填进 `docs/device-facts.md`。
这一步决定后面所有移植参数的取值：

| 要拿到的东西 | 来源 | 用途 |
|---|---|---|
| CPU MIDR + features | `/proc/cpuinfo` | 确认 PAC / BTI，决定能否 arm64e |
| ABL 内存映射 | `/proc/iomem` + dt `memory/reg` | `mkadt.py --dram`、Mu `MemoryMapLib` |
| 分区表全量 | `/dev/block/by-name` | 写哪个分区、哪个不能碰 |
| UFS LUN 数与扇区 | `/proc/partitions` | 内核 UFS 驱动参数 |
| 面板型号/分辨率/时序 | `dmesg`（需 root） | 显示驱动 |
| 触控 IC 型号/I2C 地址 | `/proc/bus/input/devices` + dmesg | 触控驱动 |
| XBL/UEFI 版本 | `getprop` / 分区 | **决定 Mu 补丁能不能对得上** |
| ARB 索引 | `getprop ro.boot.*` | 防回滚熔断风险 |

**Gate 1**：`persist`、`modemst1/2`、`fsg`、`fsc` 四个分区已成功 dump 且校验和一致，
并且有一份**离机备份**（U 盘 / 网盘）。做不到就别往下走。

> 这四个分区是每机唯一的校准数据（射频、传感器、DRM）。丢了没有第二份，
> 官方售后也修不回来。它们的价值高于整台手机。

### Phase 2 · UEFI 移植（最大的工程，也是唯一的真空）

> **2026-11-01 实测修正 —— 比原计划简单得多。**
> `uefi_a` 拆开后 94 个 DXE 模块**全部**在 `ingresPkg`（Xiaomi Redmi K50 电竞版，
> 同为 SM8450/Waipio）里找到对应 INF，**GUID 94/94 匹配**；其中 **90 个二进制逐字节相同**，
> 只有 `DisplayDxe` / `ProjectInfoDxe` / `PmicDxeLa` / `ExLEDDxe` 四个与硬件绑定。
> 所以路线从"从三星 r0q 移植补丁"改为"**派生 ingresPkg、换 4 个驱动**"。
> 详见 [`uefi-inventory.md`](uefi-inventory.md)。

- [x] 拆出 `uefi_a` 的结构：ELF64 → FV(FFS2) → LZMA GUIDed section → 94 个 FFS
- [x] 94 个 PE32 模块全部导出并反查命名（`out/uefi/modules/`、`out/uefi/guid-names.json`）
- [x] 提取 41 份面板 XML，定位 zeus 的 L1/L2 1440×3200 LTPO 配置
- [x] 以 `Platforms/Xiaomi/ingresPkg` 为模板生成 `zeusPkg`
      （SMBIOS、1440×3200、MemoryMapLib / ConfigurationMapLib 已改）
- [x] 生成 `Binaries/zeus`：94 个 INF + 94 个 efi + 73 个 depex + 48 个 RawFiles
      （84 个直接复用参考、6 个套用现成补丁、2 个 zeus 专有且自己打补丁、2 个 zeus 专有）
- [x] `RAW.inc` 填入面板 XML —— 44 条引用中 40 条换成 zeus 自己的内容，4 条沿用参考
- [x] `Resources/Configs/zeus.toml`、`Silicium-ACPI/Platforms/Xiaomi/zeus`
- [x] 在 Ubuntu 构建机编译出 `Mu-zeus.img`
      1.20 MiB，返回码 0x0，48 个 PE 镜像验证通过；结构验证见
      [`../out/uefi/build-report.md`](../out/uefi/build-report.md)
      （构建环境与踩坑记录见 [`build-notes.md`](build-notes.md)：
       pip 的 rich 冲突、openssl fork 拖 11 个测试子模块、`Build/` 残留导致跳过 stuart_update）
      - 94 个 INF 中 75 个编入 FV；其余 19 个只出现在 `APRIORI DXE{}`（只声明顺序、不含模块），
        与上游 ingresPkg 模板一致，由 EDK2 标准件替代
      - ⚠️ `FVMAIN` 已占 99.97%（仅剩 2704 字节），后续加驱动必须先扩容量
- [ ] 修 `MemoryMapLib` 的 "Kernel RAM" 窗口对齐（参考实现踩过的坑：给 iOS 16 的 16K 页内核
  必须用 `0x841000000 + 0x13F000000`，写错就卡在绿条后黑屏）—— **这一步等到 Phase 3 再加，
      因为 Gate 2 只要 UEFI 起来，不加载内核**

**Gate 2**：`fastboot boot` 一个只含 UEFI 的镜像，**屏幕上出现 Mu 的菜单/文字**。
到这一步为止全程不写任何分区，纯 RAM 引导，刷不坏。
试探脚本：`scripts/flash-uefi-boot.sh`（硬编码只用 `fastboot boot`，脚本里没有任何 `flash`）。

### Phase 3 · 内核 bring-up

> **2026-11-01 路线调整（用户决定）：跳过 iOS 16，直接做 iOS 26（arm64e）。**
>
> 理由：iOS 16 是 `xnu-8796`，iOS 26 是 `xnu-12377`，中间跨了 10 个大版本，
> 参考实现那 128 个 `xnu-8796` 补丁在 26 上**基本无法复用**（内核 API、结构体、
> 调度器、VM 子系统都改过）。先做 16 再迁移，等于把补丁集重写两遍。
>
> 代价：26 没有现成的真机参考，遇到问题没得抄，调试周期会更长。

- 先 QEMU：`tools/qemu-*.py` 用 virt 平台跑同一个内核，验证补丁集本身自洽
- 再用 waipio 真实硬件：GICv3、PSCI、19.2MHz timer、UFS
- 目标内核：**`xnu-12377.121.6`（iOS 26）**，arm64e 用户态
- 与 16 路线相比必须额外解决的两件事：
  1. **PAC 密钥**：VMAPPLE 版 XNU 靠 `hvc` 陷入 hypervisor 来装载 APIA/APIB/APDA/APDB 密钥，
     真机上没有 hypervisor，要改成直接写 `TPIDR_EL1` 体系寄存器（`msr` + `isb`）
  2. **清掉虚拟化残留**：SME/SME2、PAN3、paravirt CTRR —— 这些是 Apple 虚拟化平台专有的，
     真机 silicon 上不存在，留着会导致启动早期异常
- 硬件侧已确认可行：`paca` / `pacg` / `bti` 在 Cortex-X2 / A710 / A510 上齐全，
  arm64e 的 iOS 26 用户态可原生运行（不必像骁龙 888 那样剥离 2960 万个指针签名）
- **详细技术路线见 [`ios26-kernel.md`](ios26-kernel.md)**（参考一加 10 Pro 同平台调研）

**Gate 3**：内核打出一行日志到屏幕或 USB 串口。**M1 达成。**

### Phase 4 · iOS 用户态

- 下载 IPSW —— **必须用 A13 机型**：`iPhone12,1`（iPhone 11）或 `iPhone12,5`（11 Pro Max）。
  iPhone X（`iPhone10,3`）最高只到 iOS 16，不能用于 26。
  选 A13 是因为它是 iOS 26 支持的**最低 ISA 基线**，且没有 SPTM / TXM / exclaves
- `mkiosroot.sh` 把 OS + SystemOS + AppOS 合成一个 HFS+ 卷，约 16 GiB
- 用 `sweet-root-tweaks.py` 的同思路脚本跳过 Setup、seed 激活态、摘掉 baseband 守护进程
- 写 `userdata` 分区

**Gate 4**：出现 Apple logo → 锁屏。**M2 达成。**
注意：写 `userdata` 会清空安卓数据，且 `fastboot` 刷大镜像在小米上容易卡住——要预留重进 fastboot 的操作。

### Phase 5 · 逐驱动（无底洞，按价值排序）

显示 → 触控 → 电源/电池 → GPU（Adreno 730，走 metal2vulkan → Turnip）→ 蓝牙 → Wi-Fi → 音频 → 相机 → 蜂窝

每一项都是独立的小工程，参考实现里有对应的 README 和补丁编号可以直接抄。

---

## 3. 分工：我做什么，你做什么

| 环节 | 我做 | 你做 |
|---|---|---|
| 环境搭建 | 检测、写脚本、装依赖、调度 Docker/WSL | 需要管理员权限时装一下、重启 |
| 指纹采集 | 跑脚本、解析日志、填 device-facts | 插线、点"允许 USB 调试" |
| 分区备份 | dump、校验、比对 | **把备份拷到另一台设备上**；确认 root 方案 |
| 代码移植 | 读参考实现、改 board 配置、写补丁、编 | 无 |
| 编译 | 调度 CI、拉产物、算 hash | 给我一个 GitHub 账号用于 fork |
| 刷机 | 生成命令、逐条执行、读回显 | **每一条写分区的命令，我给你看完整命令后你点头** |
| 排错 | 抓日志、符号化、定位、改补丁 | 眼睛看屏幕（我看不到手机屏幕） |

**有一条我不会越线**：任何 `fastboot flash` 写分区的命令，我都会先把完整命令和它要写的分区
贴给你，等你明确说"刷"才执行。`fastboot boot`（只进 RAM）我会直接跑，因为它不改任何东西。

---

## 4. 风险与回滚

| 风险 | 触发点 | 回滚 |
|---|---|---|
| 刷错 boot / vbmeta → 不进系统 | Phase 4 写分区 | 备份的 `boot_a.img` 用 fastboot 刷回 |
| `userdata` 被写坏 | Phase 4 | 格式化即可，安卓重刷 |
| ARB 熔断（不可逆） | 刷了低版本 XBL | **无解**。所以绝不碰 `xbl_a/b`，只读备份 |
| 彻底砖（黑砖） | 极端情况 | EDL 9008 模式 + 官方 firehose（小米有签名，需账号） |
| TEE 熔断 | 反复刷写 | 不可逆，但备用机不在乎 |

红线：**不写 `xbl_*`、`xbl_config_*`、`abl_*`、`uefisecapp_*`、GPT**。这些是引导链根，动了就是黑砖。

---

## 5. 手机连上后，我立刻做的事（按顺序）

1. `adb devices` 确认在线，读型号/代号/SoC —— 先确认"这台真的是 zeus"
2. `scripts/01-fingerprint.sh` 全量只读抓取
3. 解析 `/proc/iomem`，算出 zeus 的 DRAM bank 布局
4. 从 `/proc/cpuinfo` 确认 `paca pacg` —— 决定 iOS 26 路线的可行性
5. 读出 XBL/UEFI 版本号，跟 negroni 的 `BOOT.MXF.2.0-00925.2-WAIPIO-1.81484.5` 对比
6. 确认 root 状况：没有 root 就先用 Magisk 补丁 `boot_a`（备用机，可接受）
7. `scripts/02-backup-partitions.sh` 备份关键分区
8. 拉取官方 fastboot ROM，从里面提取 zeus 的 UEFI DXE —— 这是 Phase 2 的原料

到第 8 步做完，我们就有了一张完整的"这块板子长什么样"的图，可以判断 Phase 2 到底要写多少东西。

---

## 6. 目录约定

```
E:\zeus-ios\
  docs\        PLAN.md, device-facts.md, notes.md
  scripts\     00-env-check.sh 01-fingerprint.sh 02-backup-partitions.sh
  device\      指纹抓取结果（不含敏感序列号，加 .gitignore）
  backup\      分区备份（绝不上传，绝不进 git）
  external\    克隆的参考仓库（iOSPlus10 / UniXNU / slop / Mu-Silicium）
  out\         构建产物
  logs\        每次运行的日志
```
