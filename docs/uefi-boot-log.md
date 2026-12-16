# Zeus UEFI 启动日志（首次完整抓取）

> 2026-11-02 19:45。诊断镜像 `out/Mu-zeus-freeze.img`：DisplayDxe 入口被改成
> `mov x0,#0; ret`（不提供 GOP），`PlatformBootManagerUnableToBoot()` 里的
> `ResetSystem` 被注释掉，于是走到函数末尾的 `CpuDeadLoop()`，画面永久冻结，
> 可以慢慢拍照。
>
> `PcdDebugPrintErrorLevel` 已从 `0x8007EE0F` 降为 `0x8007EE0B`
> （去掉 `DEBUG_LOAD`），否则 148 个模块的加载日志会把控制台顶到 133 行
> 触发 `AdvanceNewLine` 的 `ZeroMem` 清屏。

## 一、关键结论

**UEFI 已经完整跑通：SEC → PEI → DXE → BDS → BootPolicy，走到了「没有可启动目标」
这一步，然后停在等 USB 设备。**

日志最后一行：

```
USB boot desired, but no USB devices found on first attempt
```

这不是崩溃，是**正常的「无 OS 可引导」终态**。

## 二、日志原文（按屏幕顺序）

```
Select Silicium For Xiaomi Xiaomi 12 P...
firmware Version 4.0 Build at 10:31:51  Nov 1 2026

Successfully Enabled UFS Cache Coherency
ERROR: CPU Vectors Region not present in cfg Fil...
QDSS Sink Init Failed
QseResponse->result = 0xFFFFFFFF
Status = 0x7
   (以上两行重复 4 次)
Overriding PIL cfg by caller
Installed Fat filesystem on FEE0318
PIL-SPS Failed to get MDT size
PIL-SPS Failed to load metadata
SPSDxe: SPSDxe:LoadSPSProcessPilImageExt = Load Error
Error: Image at 000FBF9000 start failed: Load Error
InitializeRealTimeClock: using default timezone/allent settings
PDC done - hw 00532, percent: 21.15
ADC done = hw 17408352, percent: 15.7351
Platform: 457, projectId adc within range 1545 to 2534, hwId adc within range 55? to 38857
jectType:1 ProductName:zeus HwLevel:MP HwCountry:CN HwVersion:1.0, HwId:0x9?
ChargerDxe: ChargerPlatformInit Enabled
ChargerLib: ChargerLibGetBatteryID: BATT_ID_2 = 99294
ChargerLib: ChargerLibGetBatteryID: BATT_ID_1 = 99294
ConnectsTs: Attach Data Role = UFP (DEVICE Mode), Lane = CC1, CoreNum = 0
ButtonsTest: Keystrokes: SIM1 data payload 0
Successfully Mapped RAM Range: 0x80B80000 - 0x80B81000
Successfully Mapped RAM Range: 0x80B82000 - 0x85F00000
Successfully Mapped RAM Range: 0x85F01000 - 0x8A7D0000
Successfully Mapped RAM Range: 0x8A7D1000 - 0x8A7D2000
Successfully Mapped RAM Range: 0x8B000000 - 0x8BB00000
Successfully Mapped RAM Range: 0x8E570000 - 0x8EA40000
Successfully Mapped RAM Range: 0x8F460000 - 0x8FB00000
Successfully Mapped RAM Range: 0x9FF00000 - 0xA0000000
Successfully Mapped RAM Range: 0x80000000 - 0x83800000
Error: Image at 000FBF9000 start failed: 0000000?
GetMemoryRegionInfos: Failed to locate 'MSS_EFS' Memory Region! Status = Not Found
GetMemoryRegionInfos: Failed to locate 'ADSP_EFS' Memory Region! Status = Not Found
GetMemoryRegionInfos: Failed to locate 'TZCH' Memory Region! Status = Not Found
PlatformBootSetup: Failed to Locate GOP Protocol! Status = Not Found
DisplayBootGraphic: Failed to find GOP on ConsoleHandle. Unsupported
DisplayBootGraphic: Failed to find GOP globally. Not Found
PlatformBootManagerAfterConsole: Failed to Display Boot Logo! Status = Not Found
SecurityLock::LockType: SOFTWARE_LOCK, Module: C3DCE44E-70G9-4FF5-B462-9822BA0B0?0,
  Function: LockVariablePolicy, Output: VariablePolicy Lock
Installed Fat filesystem on FE13E18
Installed Fat filesystem on FEC0E998
Installed Fat filesystem on FECE9998
Installed Fat filesystem on FD1F9988
BootPolicyIdentify unable to set console mode - Unsupported
BootPolicyIdentify unable to set console mode - Unsupported
Error: Image at 000FBF8A000 start failed: Not Found
BootPolicyIdentify unable to set console mode - Unsupported
BootPolicyIdentify unable to set console mode - Unsupported
ConsoleMode: 0? handles survived filtering
USB boot desired, but no USB devices found on first attempt
```

## 三、逐条解读

### 1. 硬件识别 —— 完全正确 ✅

```
Platform: 457, projectId adc within range 1545 to 2534, hwId adc within range 55? to 38857
jectType:1 ProductName:zeus HwLevel:MP HwCountry:CN HwVersion:1.0, HwId:0x9?
```

ADC 分压识别出 `projectId = 457`、`ProductName = zeus`、`HwLevel = MP`（量产版）。
说明 **ProjectInfoDxe / 平台识别这条链是对的**，不是「猜的机型」。

### 2. 内存映射 —— 8 段全部成功 ✅

```
Successfully Mapped RAM Range: 0x80000000 - 0x83800000   （56 MB）
Successfully Mapped RAM Range: 0x80B82000 - 0x85F00000
Successfully Mapped RAM Range: 0x85F01000 - 0x8A7D0000
Successfully Mapped RAM Range: 0x8B000000 - 0x8BB00000
Successfully Mapped RAM Range: 0x8E570000 - 0x8EA40000
Successfully Mapped RAM Range: 0x8F460000 - 0x8FB00000
Successfully Mapped RAM Range: 0x9FF00000 - 0xA0000000
```

但有三段**没找到**：

```
Failed to locate 'MSS_EFS'  Memory Region!
Failed to locate 'ADSP_EFS' Memory Region!
Failed to locate 'TZCH'     Memory Region!
```

`MSS_EFS` / `ADSP_EFS` 是调制解调器和 ADSP 的 EFS 分区，`TZCH` 是 TrustZone 通道。
这些是**按 Android 的 DTB 布局去查、但我们的设备树里没有这些节点**。
对「启动自己的内核」暂时不致命，但说明 `MemoryMapLib` 的表还没有补齐 ——
后续要跑 iOS 内核时，内存布局这一块需要认真做一遍。

### 3. PIL / SPS 固件加载失败 —— 预期内 ⚠️

```
PIL-SPS Failed to get MDT size
PIL-SPS Failed to load metadata
SPSDxe: LoadSPSProcessPilImageExt = Load Error
Error: Image at 000FBF9000 start failed: Load Error
```

PIL（Peripheral Image Loader）负责把 `adsp`/`cdsp`/`modem`/`venus` 等子系统的固件
从 Android 的 `vendor` 分区读出来加载。失败原因是它依赖 Android 的
QMI/EFS 文件系统路径，而不是我们的 UEFI 能直接读的东西。

**不影响主 CPU 引导**，但这些子系统（音频 DSP、摄像头、调制解调器）不会起来。
WiFi/蓝牙之前已经定过「不做」，这里也印证了同一件事。

### 4. QSEE 通信失败 ⚠️

```
QseResponse->result = 0xFFFFFFFF
Status = 0x7
```

重复 4 次。`0x7` = `EFI_DEVICE_ERROR`。QSEE 是 TrustZone 的 TEE 操作系统，
这条链断了意味着**安全世界没起来**。对 iOS 来说这是后话（iOS 有自己的 SEP 模型，
本来就不指望高通 TEE），但现在能确认：TEE 没工作。

### 5. GOP 缺失 —— 这是我自己造的 ❌（诊断用的）

```
PlatformBootSetup: Failed to Locate GOP Protocol! Status = Not Found
DisplayBootGraphic: Failed to find GOP on ConsoleHandle. Unsupported
PlatformBootManagerAfterConsole: Failed to Display Boot Logo! Status = Not Found
```

因为诊断镜像把 DisplayDxe 入口掐掉了，这是**预期结果**，不是 bug。
但它顺带证明了一件重要的事：

> **BDS 在完全没有显示设备的情况下依然跑完了**
> （`PlatformBootManagerAfterConsole` 被调用、BootPolicy 执行了 4 次）。

也就是说，机器不会因为没屏幕而卡死 —— 这让「无显示调试」这条路成立。

### 6. 文件系统 —— 4 个 FAT 分区可用 ✅

```
Installed Fat filesystem on FE13E18 / FEC0E998 / FECE9998 / FD1F9988
```

这 4 个是手机上以 vfat 格式存在的分区（`modem` / `persist` / `firmware` 之类）。
**意味着我们后续可以往里放 EFI 可执行文件，让 BDS 去引导它。**

### 7. 启动策略 —— 在等 USB ✅

```
ConsoleMode: 0? handles survived filtering
USB boot desired, but no USB devices found on first attempt
```

`PlatformBootManagerLib` 用的是 `MsBootPolicy`（Windows Phone 的策略），
**优先从 USB 引导**。而 USB 当前是 UFP（设备模式）：

```
ConnectsTs: Attach Data Role = UFP (DEVICE Mode), Lane = CC1, CoreNum = 0
```

手机在以「设备」身份接电脑，不是「主机」，所以找不到 USB 启动盘是必然的。

## 四、这份日志证明了什么

| 待验证项 | 结果 |
|---|---|
| UEFI 能不能在 zeus 上完整启动 | ✅ 能，直到 BDS 结束 |
| 机型识别对不对 | ✅ `ProductName: zeus`、`HwLevel: MP` |
| 内存映射能不能用 | ✅ 8 段 RAM 全部映射成功 |
| 有没有崩溃 | ✅ 没有，这是干净的「无 OS」终态 |
| 能不能读文件系统 | ✅ 4 个 FAT 分区 |
| 显示能不能用 | ❓ 未验证（诊断镜像故意关了 DisplayDxe） |
| TEE / DSP 子系 | ❌ 都没起来（预期内，不影响主 CPU） |

## 五、复现方式

服务器 `156.225.28.3:/www/zeus-ios/build/Mu-Silicium` 当前的诊断态：

| 位置 | 改动 |
|---|---|
| `Binaries/zeus/QcomPkg/Drivers/DisplayDxe/DisplayDxe.patched.efi` | 入口改 `mov x0,#0; ret`（备份 `.orig-bak` / `.ingres-bak`） |
| `Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/BootManager.c` | `ResetSystem` 注释掉（备份 `.bak-shutdown`） |
| `Silicon/Silicium/SiliciumPkg/SiliciumPkg.dsc.inc:71` | `PcdDebugPrintErrorLevel` = `0x8007EE0B`（备份 `.bak-logspam`） |

产物：`out/Mu-zeus-freeze.img`（1,257,472 B）

```bash
fastboot boot out/Mu-zeus-freeze.img
# 约 30 秒后屏幕冻结，可从容拍照
```

## 六、顺带查明的两件事

### 1. 黑屏是 DisplayDxe 入口干的

- 原厂驱动 → 白字约 2 秒后变黑（面板被驱动改掉）
- 入口掐掉 → 白字一直可见，直到冻结

→ 所以「黑屏」= DisplayDxe 真的去初始化了面板，并且初始化结果对这块屏幕
   不是「正常显示」。这是下一个要解决的问题，不是玄学。

### 2. K50 补丁版崩在 `MDPPlatformConfigure`

带 K50 补丁的版本稳定崩在同一处：

```
BASE 0xFBAB5000  OFFS 0x000103EC  ELR 0xFBAC53EC
ESR 0x96000007   FAR 0x0
+000103EC  ldr  w8, [x2], #0x18     ← 后变址读，x2 = 0
```

所在函数是那个会打印 `DixplayDxe: MDPPlatformConfigure(MDPPLATFORM_CONFIG_RESETPANEL) failed`
的函数（注意原厂固件里的拼写错误 `DixplayDxe`）。
往上是 `madd x2, x23, x9, x24`（`x9 = 0x38`，即 56 字节表项）。

而**原厂驱动完全不崩**。结论：K50 的 17 处补丁在 zeus 上不可用，
不是「补丁落点错了」，而是「改法本身是 K50 专有的破坏性 hack」。

## 七、显示问题：穷举后的结论

### 试过什么

| 变体 | 改动 | 面板 | GOP | 崩溃 |
|---|---|---|---|---|
| 原厂 | 无 | **黑** | 无 | 不崩 |
| `nopinit` | 原厂 + nop 6 个面板初始化 `bl` | 黑 | 无 | 不崩 |
| `abortinit` | 原厂 + `0xBBB4/0xBBCC` nop + `0xBFB4` 提前返回 | 黑 | 无 | 不崩 |
| `noreset` | 原厂 + `cset w1,eq` → `mov w1,wzr`（永不传复位标志） | 黑 | 无 | 不崩 |
| `hybrid` | K50 17 处 + 还原 2 个 NULL 守卫 | 亮 | 无 | **崩 0x103EC** |
| `k50` | K50 全 17 处 | 亮 | 无 | **崩 0x103EC** |
| `noentry` | 入口改 `mov x0,#0; ret` | **亮** | 无 | 不崩 |

外加把 40 个面板 XML（本来就全在）和 `logo1/logo2.bmp`（确实缺）都补进 FV
—— **对面板无任何影响**。

### 盲测信道（重要工具）

屏幕不可见时怎么拿数据？把结果编码进「重启耗时」：

`out/Mu-zeus-telemetry.img` 里的 `ZeusTest` 会探测 GOP / ConOut，然后
`Stall(code * 30s)` 再 `ResetSystem(EfiResetWarm)`。host 侧测
`fastboot boot` 到 `adb devices` 回来的秒数即可反推 code。

实测：

```
基线（原厂驱动，无停顿）     61 s
本次（含 2 s 宣告停顿）      65 s   → code = 0
```

**code = 0 表示 GOP 和 ConOut 都不存在**，即整个显示栈在 DXE 结束时是空的。

### 结论

**1. 小米这套 DisplayDxe 在 zeus 上是「挂死」，不是「返回失败」。**

决定性证据是标定实验：把探针改成**无条件停顿 30 秒**再复位。
- 若探针能执行 → 总耗时约 95 秒
- 实测 **63 秒**，与不停顿时完全一样

→ **用原厂 DisplayDxe 时，探针驱动根本没被调度到**。DXE 分发在到达它之前就终止了。

拼起来的完整行为：

```
1. 开始初始化面板 → 先把面板断电/复位（屏幕 ~2 秒处变黑）
2. 卡在面板 bring-up 某处死等（大概率等 DSI 应答 / panel-ready）
3. 后续 DXE 模块全部得不到调度 → 永远没有 GOP，BDS 也跑不到
4. ~60 秒后 UEFI 看门狗超时 → 复位 → 回到 Android
```

那个「总是 ~63 秒自己回系统」的现象，**是看门狗，不是我们的代码**。
之前用耗时信道读出的「code = 0」也因此不可信 —— 那次停顿被看门狗吃掉了。

**2. 只要不执行它的入口，面板就保持 ABL 点亮的状态**，显存直写完全可用。
`noentry` 配置下探针实测：`code = 2`，`gop = 0`，`conout = 1`（空壳），
`conin = 1 handle`，`fatfs = 1 handle`。

注意 `conout = 1` 是**假象**：EDK2 的 ConSplitter 无论有没有输出设备都会
发布 ConOut，底下没有设备时所有写入被丢弃。日志里那句
`No handles survived filtering` 就是这个状态。`ZEUSTEST-CONOUT` 因此永远
不可能显示，不能用它来判断显示通不通 —— **只有 `gop` 位才是真的**。

**3. 要修显示，得重写 zeus 面板的 DSI 初始化序列。**

好消息是这份序列在原厂 ABL 里是好的（它能点亮屏幕显示小米 logo），
可以从中提取。但这是独立的一大块工作，不影响「先让 UEFI 引导一个内核」
这条主线 —— 引导界面自己画到显存上即可。

### 一个反直觉的坑

`FVMAIN [99%Full] ... 144 free` 看着像快满了，其实 `NumBlocks = 0` 表示
**FV 按内容自动定尺寸**。实测加一个 `ZeusTest` 模块后 FV 自己从
`7733248` 长到 `7749632`，模块数 `0048 → 0049`，不需要手动扩容。
真正的上限是压缩后要装进 3 MB 的 FD（压缩后只有 1.2 MB，余量很大）。

---

## 八、A1 里程碑：引导链打通（2026-11-03 15:02）

### 结果

屏幕被刷成八条彩色横带，持续不变。这证明整条链成立：

```
UEFI → ZeusTest 驱动 → ExitBootServices → 我们的裸机代码 → 直接写显存
```

产物 `out/Mu-zeus-handoff.img`。代码在
`zeusPkg/Application/ZeusTest/ZeusTest.c`（`ZEUS_DO_HANDOFF = 1`）。

### 关键参数

| 项 | 值 | 来源 |
|---|---|---|
| 显存基址 | `0xB8000000` | `MemoryMapLib.c` 的 `"Display Reserved"` 区域 |
| 显存长度 | `0x02B00000`（45 MB） | 同上 |
| 分辨率 | 1440 × 3200 | `zeus.dsc` 的 `PcdFrameBufferWidth/Height` |
| 像素格式 | **`0x00RRGGBB`**（小端 32bpp） | 实测：常量 `0x00FF0000` 显示为**红** |
| 实际用到的显存 | 1440×3200×4 ≈ 18.4 MB | 小于 45 MB，安全 |

> 像素格式这条是实测纠正的：我原先按 BGR 理解，把 `0x00FF0000` 标成「蓝」，
> 屏幕上却是红。画 UI 前务必按 `0x00RRGGBB` 来。

### 实现要点（踩过的坑）

1. **`ExitBootServices` 之前必须关看门狗**，否则 60 秒后复位。
2. `ExitBootServices` 可能因为内存映射被别的驱动改动而失败一次，
   要重新 `GetMemoryMap` 拿新 key 再重试（代码里重试 4 次）。
3. 退出之后**不能再碰 `gBS` / `gRT` / `DEBUG()`**。缓存维护是 CPU 指令
   （`WriteBackInvalidateDataCacheRange`），仍然可用，写显存后必须刷。
4. 画完进 `CpuDeadLoop()`：机器不会自己回来，需要长按电源断电。

### 面板物理瑕疵

照片里能看到竖直的白色/绿色条纹。这个在之前拍白字日志时也存在，
是**面板本身的物理问题**（或相机摩尔纹），不是我们画的，也不影响判读。

---

## 九、A2 里程碑：加载独立 payload 并跳转（2026-11-03 15:16）

### 结果

整屏纯洋红（`0x00FF00FF`），由 payload 自己画出，持续不变。证明：

```
FV 取二进制 → 校验魔数 → ExitBootServices → 跳转 → 独立二进制接管
```

产物 `out/Mu-zeus-fvpayload.img`。payload 源码 `payload/zeus-payload.S`
（88 字节纯汇编），放 `zeusPkg/Payload/zeus-payload.bin`，
经 `RAW.inc` 以 `FILE FREEFORM = 5E05A5B0-...` 打进 FV，
驱动用 `GetSectionFromAnyFv()` 按 GUID 取。

### 两次失败记录（都很有价值）

**失败一：假设 boot image 在内存里连续 —— 不成立**

最初的思路是：`fastboot boot` 把 payload 放在 ramdisk 槽位，
整个 boot image 连续驻留内存，于是

```
image_base + align(0x1000 + kernel_size, 4096) = payload
```

只要扫到 `ANDROID!` 就能算出位置。屏幕结果是八条彩带（兜底代码），
说明没找到。**ABL 会把 kernel 和 ramdisk 分别加载到各自地址，header 随后被丢弃**，
所以这套算术不可用。

**失败二：手工扫描内存 —— 会触发外部中止**

改成直接扫内存找 payload 魔数后，屏幕变成了崩溃 dump：

```
ZEUS FAULT  MOD ZeusTest.efi
BASE F8157000  OFFS 000010F8  ELR F81580F8
ESR 0x96000010   ISS 0x0000010
Data abort: Synchronous external abort
```

`ISS 0x10` = **同步外部中止**，即该地址根本没有物理内存支撑。
UEFI 内存映射里有些描述符**名义上可读、实际未背书**，
按图遍历照样会挂。

→ **在 UEFI 里不要扫描内存**。要么用确定地址，要么通过协议/固件卷拿。

### 最终方案：payload 放固件卷

FD 是 3 MB，压缩后的 FV 只占 ~1.2 MB，**还有约 1.8 MB 富余**，
放 payload 绰绰有余，且地址完全确定。这也顺便回答了「FV 满了怎么办」——
根本没满。

### 关键结论

| 能力 | 状态 |
|---|---|
| 自己的代码在 UEFI 里执行 | ✅ |
| 接管机器（ExitBootServices） | ✅ |
| 直接驱动面板（写显存） | ✅ |
| 加载并跳转独立二进制 | ✅ |
| 加载 MB 级内核 | ⏳ 需要存储通道（FV 装不下 30 MB） |

payload 入口约定：**前 8 字节是魔数 `ZEUSPLD1`，偏移 8 处是 `b payload_main`**，
所以跳转目标是 `按基址 + 8`。

---

## 十、A2+ 里程碑：容器随镜像搬运（2026-11-03 15:27）

### 参考项目

调研发现两个已跑通的项目，走了两条不同的路：

| 项目 | 做法 | 对我们的适用性 |
|---|---|---|
| **HackiOS**（POCO X5 Pro，iOS 16.5） | 内核打包成 **XNUP 容器跟在 UEFI 镜像后面**，BootShim 搬到 `PAYLOAD_BASE`（`0xF0000000`，≤64 MB）；**全程不写存储** | ✅ 直接可借鉴 |
| **UniXNU**（小米平板 5 / 6S Pro） | 依赖**真实 FAT 分区**承载 payload | ❌ 安卓分区都是 ext4/f2fs，UEFI 枚举不到 |

→ 走 HackiOS 那条。

### 实现

`build_uefi.py` 原本就是 `combined = BootShim.bin + FD`，再整体 gzip。
现在改成 `shim + FD + container`，容器只有 112 字节（16 字节头 + 88 字节 payload）。

BootShim（`patches/bootshim/BootShim.S`）在原有「把 FD 拷到 `FD_BASE`」之后，
多了「把 FD 后面的容器拷到 `PAYLOAD_BASE`」：

```asm
_PayloadCopy:
  mov   x7, x1
  ldr   x8, =FD_SIZE
  add   x7, x7, x8          /* 容器就在 FD 之后 */
  ... 校验 "ZEUS"/"PAY1" 魔数 ...
  ldr   w10, [x7, #8]       /* size */
  ldr   x5, =PAYLOAD_BASE
  ... 按 size 拷贝 ...
```

容器格式（`scripts/make-payload-container.py`）：

```
+0x00 u32 "ZEUS"  +0x04 u32 "PAY1"  +0x08 u32 size  +0x0c u32 entry_off
+0x10 ... payload，按 16 字节对齐补零
```

内存表从 `"Kernel"` 区（`0xA8000000`，256 MB）切出 64 MB：

```c
{"Payload Reserved",  0xA8000000, 0x04000000, ... Reserv, WRITE_BACK},      // 可执行
{"Kernel",            0xAC000000, 0x0C000000, ... Reserv, WRITE_BACK_XN},
```

### 踩的坑：字面量池压住了 `_Payload`

第一次改完是**黑屏后直接重启回 Android**。反汇编发现：

```
 74: ldr  w9, c0 <_Payload>     ← 编译器把字面量池正好放在 _Payload 上
```

`adr x1, _Payload` 拿到 `0xc0`，但 shim 二进制实际是 `0xc8` 字节，
**FD 被整体错位 8 字节拷贝**，固件映像损坏 → 黑屏 → 看门狗复位。

原版 shim 没这问题，是因为它的 `ldr =FD_BASE` 被优化成了 `movz`，**根本没有字面量池**。
我新加的两个魔数常量（`0x5355455A` / `0x31594150`）装不进单条 movz，才触发了池。

修法：改成 `movz` + `movk` 手工拼。修完 `_Payload = 0xd0 = 208`，正好等于文件大小。

**教训：在 BootShim 这种「代码尾部紧跟数据」的位置，任何 `ldr =imm` 都会破坏边界。**

### 结果

整屏纯洋红。镜像自检也对得上：

```
decompressed 0x300140 = 0xd0 (shim) + 0x300000 (FD) + 0x70 (container)
容器头 @0x3000d0: 5a455553 50415931 70000000 08000000
```

产物 `out/Mu-zeus-cont2.img`。

### 现在能做什么

| 能力 | 状态 |
|---|---|
| 自己的代码在 UEFI 里执行 | ✅ |
| 接管机器 | ✅ |
| 直接驱动面板 | ✅ |
| 加载并跳转独立二进制 | ✅ |
| **承载 MB 级 payload（不写存储）** | ✅ 容器区 64 MB |
| 跑真正的内核 | ⏳ 下一步 |

---

## 十一、A3 准备：内核产物已就位（2026-11-03 15:30）

### 产物

GitHub Actions 上两次构建都成功，产物未过期：

| artifact id | 名称 | 大小 |
|---|---|---|
| 13100092476 | `kernel-ios26-arm64e` | 82,308,844（压缩包） |
| 13099214978 | `kernel-ios26-arm64` | 80,934,476 |

解压后内核本体：**`kernel.development.negroni`，24,113,176 字节**，
在服务器 `/www/zeus-ios/kernel/arm64e/`。

### 内核格式（`file` + Mach-O 解析）

```
Mach-O 64-bit arm64e (caps: PAK00) executable
flags: NOUNDEFS|WEAK_DEFINES|BINDS_TO_WEAK|PIE
```

19 个段，主要几个：

| 段 | vmaddr | vmsize |
|---|---|---|
| `__TEXT` | `0xfffffe0007004000` | 0x1c0000 |
| `__DATA_CONST` | `0xfffffe00071c4000` | 0x1d0000 |
| `__TEXT_EXEC` | `0xfffffe0007394000` | 0xac4000 |
| `__DATA` | `0xfffffe0007e68000` | 0x638000 |
| `__BOOTDATA` | `0xfffffe00084a0000` | 0xd8000 |

`LC_UNIXTHREAD` 给出的入口：

```
pc = 0xfffffe00075ed488   (在 __TEXT_EXEC 内)
sp = 0x0                  ← loader 必须自己摆栈
cpsr = 0x0
```

### 这意味着什么

**不能像现在这样「跳到 payload+8」就完事。** XNU 需要的是一个真正的 loader：

1. 按段表把 23 MB 映像映射到 `0xfffffe0007xxxxxx` 这片内核虚拟地址
2. 建立页表（内核链接在高地址，MMU 必须已按预期配置）
3. 构造 Apple 的 `boot_args` 结构并放到约定位置
4. 设置栈（`sp` 现在是 0）
5. 配置 GIC / 定时器 / 异常级别（UEFI 可能跑在 EL2，XNU 要 EL1）
6. 才能跳到 `__TEXT_EXEC` 的入口

这就是 HackiOS 里 `xnuloader` 干的事，也是 UniXNU 里那个 payload 层干的事。
它不是一个「胶水脚本」，是实打实的平台移植代码。

### 下一步

复用 HackiOS 的 loader 作为起点改造（它是开源 MIT），针对 waipio/zeus 写平台描述：
`io_base`、`core_shift`（高通是 8）、`psci_hvc`（真机走 SMC）等。
容器通道（64 MB）已经验证，内核 23 MB 装得下，剩下的就是 loader 本身。

---

## 十二、A3 架构确认：用 Mu 生态自带的 DarwinBoot（2026-11-03 15:45）

### 不需要移植 xnuloader

调研 iOSPlus10（**一加 10 Pro，SM8450，和 zeus 同一颗 SoC**）后发现，
其引导链是 Mu 生态里现成的三件套，**不用自己写 loader**：

```
Mu-Silicium (UEFI)
  + package/UniXNUPkg        引导管理器       （UniXNU）
  + drivers/DarwinBoot       真正加载 XNU     （UniXNU / akshaynexus/DarwinBoot）
  + slop 的 mkadt.py         生成 Apple 设备树 ADT
  + slop 的 mkdarwinboot.py  打包 64 MiB ESP 卷（内核 + ADT）
```

`DarwinBoot` 是个 `UEFI_DRIVER`：产出 `gUniXNULoaderProtocolGuid`，
消费 `SimpleFileSystem` + `GOP` + `LoadedImage`。
依赖极轻（只要 `MdePkg` + `UniXNUPkg.dec`）。

### 已完成

把 `UniXNUPkg` 和 `DarwinBootPkg` 拷进 Mu 树 `UniXNU/` 下，
在 `DeviceBuild.py` 的 `PackagesPath` 加了两个路径，
在 `zeus.dsc [Components]` 和 `Include/DXE.inc` 挂上 `DarwinBoot.inf`。

**编译通过，镜像数 `0049 → 0050`，零错误。** DarwinBoot 已经在固件里了。

### negroni 的板级配置（`config/negroni-ne2211.toml`，可直接参照）

```toml
[board]
soc = "SM8450"            # 和 zeus 同一颗

[adt]
args = ["--board","negroni","--ufs","--dram","840000000:1C0000000","--darwinboot"]

[ram]
bank     = "840000000:240000000"   # 9 GiB 连续
gpu      = "A20000000:60000000"    # GPU pool 在 XNU 窗口之外
uefi_headroom = "10000000"

[payload]
volume = "NEGRONIESP"     # 64 MiB ESP 卷，DarwinBoot 按卷名找
size_mib = 64
kernel_args = ["debug=0xc","serial=3","cpus=8","keepsyms=1","rd=ufsroot0","ufsrw=1", ...]
```

### 还差的三个环节

1. **ADT 生成**：需要 `slop` 仓库的 `negroni-ios/tools/mkadt.py`。
   zeus 要一份自己的 board 描述（RAM bank / UFS / 中断）。好消息是同 SoC，
   negroni 的参数可以作为起点。
2. **ESP 卷**：`mkdarwinboot.py` 打出 64 MiB FAT 镜像，内含
   `kernel.development.negroni` + ADT。
3. **让 UEFI 看见这个 ESP**：DarwinBoot 消费 `SimpleFileSystem`。
   我们已经有 RAM 容器（`0xA8000000`，64 MiB），
   **写一个薄 DXE 驱动把这个区域发布成 `EFI_BLOCK_IO` 块设备**，
   FAT 驱动就会挂出 SimpleFileSystem，DarwinBoot 就能按卷名找到它。
   这是最后一块，约 200 行，纯标准协议。

### 当前能力

| 能力 | 状态 |
|---|---|
| UEFI 完整启动（zeus） | ✅ |
| 自有代码执行 / 接管机器 | ✅ |
| 直接驱动面板 | ✅ |
| 64 MiB payload 容器（不写存储） | ✅ |
| DarwinBoot 编入固件 | ✅ 0050 images |
| ADT + ESP + 块设备桥接 | ⏳ 三步 |

---

## 十三、ESP 暴露方案：复用 EDK2 的 RamDiskDxe（2026-11-03 15:50）

### 先查现成方案，没有自己写

用户要求「写之前先查有没有已跑通的项目」。查证结果：

- **EDK2 自带 `MdeModulePkg/Universal/Disk/RamDiskDxe`**，就在我们的 `Mu_Basecore` 里
- 它 `PRODUCES gEfiRamDiskProtocolGuid`，调用 `Register(base, size, type, NULL, &DevicePath)`
  之后，EDK2 会自动产出 `BlockIo → DiskIo → SimpleFileSystem`（FAT 驱动挂上）

**所以块设备、分区、文件系统这三层完全不用自己写**，只需要一段调用 `Register()` 的胶水。

### 集成（`zeusPkg/Application/ZeusTest`）

- 从容器头读到 ESP 的基址/长度（`ZEUS_PAYLOAD_BASE + 16`，长度 `size - 16`）
- `LocateProtocol(gEfiRamDiskProtocolGuid)` → `Register(...)`，类型用
  `gEfiVirtualDiskGuid`（区域里已经是文件系统，不是分区表）
- 然后 stall 1.5 秒让驱动模型绑定，统计 `SimpleFileSystem` 句柄数变化，全部打到日志里

依赖改动：`zeus.dsc` 加 `RamDiskDxe.inf` 和 `FileExplorerLib`（RamDiskDxe 的 HII 需要），
`Include/DXE.inc` 加 `INF ...RamDiskDxe.inf`。

### 踩的三个坑

1. **`FileExplorerLib` 缺库映射** → `error 4000: Instance of library class is not found`
2. **`iasl` 没装** → RamDiskDxe 带 `RamDisk.asl`，需要 ACPI 编译器
   （`apt-get install acpica-tools`）。也顺便装了 `mtools`（制 FAT 镜像用）
3. **`gEfiRamDiskProtocolGuid` 未解析** → 要在 INF 的 `[Protocols]` 里声明；
   `gEfiVirtualDiskGuid` 的头在 `Protocol/DevicePath.h`，不在 `Guid/VirtualDisk.h`

### 还有一个逻辑坑（已修）

第一次实测日志是 `ramdsk : Not Found`、`result : Not Found`。

原因：`DXE.inc` 里 `RamDiskDxe` 追加在 `ZeusTest` 之后，**分发顺序导致我们跑的时候
协议还没安装**。修法不是在 FDF 里调顺序，而是给 `ZeusTest.inf` 加依赖表达式：

```
[Depex]
  gEfiRamDiskProtocolGuid
```

让固件自己保证「协议装好之后才调度我们」。这比依赖文件顺序健壮得多。

### 编译状态

`0051 Images Verified`（`0049 → 0050` 是 DarwinBoot，`0050 → 0051` 是 RamDiskDxe + 新驱动）。

### 实测结果（16:00）

```
ZEUSPAY  container 0x0A8000000
  magic  : 5355455a  31594150
  size   : 0x800010  entry_off 0x8
  disk   : 0x0A800010 + 0x800000
  ramdsk : Success
  fatfs  : 1 -> 2
  result : Success
```

日志末尾同时出现 `Installed Fat filesystem on FD0E9098`。

**ESP 通路成立：**

```
BootShim 搬容器 → ZeusTest 注册 RAM 磁盘 → RamDiskDxe → BlockIo/DiskIo
              → FAT 驱动 → SimpleFileSystem（多出 1 个句柄）
```

`[Depex] gEfiRamDiskProtocolGuid` 的修法验证有效。

### 剩余：最后一步

把容器内容换成真正的 ESP（卷标 `NEGRONIESP`），里面放：

1. `kernel.development.negroni`（23 MB，已下载）
2. 该内核对应的 **ADT**（Apple 设备树）

ADT 由 `slop` 仓库的 `negroni-ios/tools/mkadt.py` 生成，
参数参照 `config/negroni-ne2211.toml`：

```
--board negroni --ufs --dram 840000000:1C0000000 --darwinboot
```

zeus 与 negroni 同为 SM8450，这套参数是合理起点；RAM bank（`840000000:240000000`）
和 UFS 布局需要按 zeus 实测核对。

ESP 用 `mtools` 造（`mformat -i esp.img -v NEGRONIESP ::`），
容器区 64 MiB，内核 23 MB + ADT 完全装得下。

---

## 十四、A3 里程碑：XNU 内核在 zeus 上执行（2026-11-04 09:25）

### 结果

```
DARWINBOOT: hand-off to the kernel
  kernel   va 0xFFFFFE0007004000   pa 0x840040000
  entry    pa 0x8405DC488   (VA 0xFFFFFE00075CC488 = _start = b _start_first_cpu)
  args     pa 0x841A34000   window 0x10000000 bytes
  video    base 0xB8000000  1440x3200  row 5760 bytes  32 bpp
  entry words 14000719 00000000 00000000 00000000     ← b _start_first_cpu
CurrentEL 1  SCTLR_EL1 0x30d01838  TCR_EL1 0x22b0a318
ID_AA64MMFR0_EL1 0x122200011022
ID_AA64PFR0_EL1  0x12011000101111
```

**内核被加载、映射并真正开始执行。** 这是整条链第一次穿过 `ExitBootServices`
进入 XNU。

### 关键修正：内核必须是纯 arm64

之前一直装 `kernel-ios26-arm64e`，`ParseKernel` 直接返回 `EFI_UNSUPPORTED`：

| 内核 | cpusubtype | ParseKernel |
|---|---|---|
| `kernel-ios26-arm64e`（stage 2） | `0xC0000002` | ❌ 拒绝 |
| `kernel-ios26-arm64`（stage 1） | `0x00000000` | ✅ 通过 |

DarwinBoot 要求 `cpusubtype == 0`。参考项目的 CI 注释写得很直接：

```
# libfirehose_kernel is built arm64e-only; the NEGRONI kernel is plain arm64
```

iOSPlus10 的 `docs/ios26-port-status.md` 也把 arm64 叫 stage 1、arm64e 叫 stage 2
（stage 2 需要 `0005-negroni-native-pac` 补丁）。**先在 stage 1 上把平台跑通是对的。**

### 另一个坑：TOML 的转义

`unixnu.toml` 里内核路径必须用**单引号字面量**：

```toml
path = '\Payloads\kernel.macho'    ✅ 单引号，反斜杠不转义
path = "\Payloads\kernel.macho"    ❌ \P 是非法转义，整份配置被拒
```

写成双引号时，解析失败 → UniXNU 静默回落到内置 action 列表 →
`booting default 0 / entry 'exit'`。这个现象看起来像"配置没读到"，
其实是"读到了但被解析器丢掉"。修完配置后日志变成：

```
UNIXNU: menu: attach 1 entries, default 0 'ios26'
UNIXNU: boot: entry 'ios26' (iOS 26 (zeus / SM8450))
```

### 内核为什么"没输出"

`negroni_early.c` 是这个移植自带的**早期帧缓冲控制台**，在
`arm_init`、`pmap_bootstrap`、`kprintf startup complete` 等 20 个点位
往显存写阶段标记块和文本。但它的几何是**一加 10 Pro 的 1080×2412**：

```c
#define EARLY_WIDTH  1080u
#define EARLY_HEIGHT 2412u
#define EARLY_STRIDE (4320u / 4)
```

zeus 是 **1440×3200 / stride 1440**，所以文字全部落到错误扫描线，
阶段块被拉成屏幕下部的几条短横 —— **照片里那四个白块就是它**。

结论：内核不但活着，而且已经打到标记。修好常量即可看到可读的早期日志。

### 已做的改动

`scripts/zeus/early-console.py` 把三个常量改成 zeus 的几何，
CI 通过 `ZEUS_XNU` 钩子在 negroni 补丁系列之后、编译之前执行它。
产物仍是 `kernel.development.negroni`（机器配置还是 NEGRONI，
真正的 zeus machine layer 是下一阶段的事）。

### 内核确实在执行：stage 0 白带

`start.s` 的 `_start_first_cpu` 在任何栈/页表建立之前，先往**物理显存**
写一条白色带：

```asm
MOV64   x0, (0xb8000000 + 2380 * 4320)   /* negroni 的几何 */
mov     w1, #-1
mov     x2, #32
mov     x4, #4320
```

这条带的常量还是 negroni 的（1080×2412 / stride 4320），落到 zeus 的
1440×3200 屏上就被拉成**屏幕下部那四个白色短横** —— 之前一直误以为是
"内核画的神秘图形"。

**它就是内核执行过的铁证**：`_start_first_cpu` 跑到第一条 `str` 就说明
CPU 已经在执行内核代码，而不是卡在跳转之前。

但此后没有任何 `NEGRONI EARLY nn` 输出，说明内核死在
**stage 0 之后、`arm_vm_init` 的第一处标记之前** —— 也就是 `start.s`
的页表建立 / MMU 打开那一段。

### 二分探针（已提交，构建 #4）

这一段的距离太大，加两个坐标点把它切开：

| 探针 | 位置 | 现象 |
|---|---|---|
| stage 0 白带 | `_start_first_cpu` 开头 | 已存在，改成 zeus 的 `0xB8000000 + 3168*5760`、stride 5760 |
| stage 4 文本 | `arm_vm_init()` 入口 | 新增 `negroni_early_mark(4, "arm_vm_init entered")` |

判读：只看到白带 → 死在 `start.s`；看到 `NEGRONI EARLY 04` → 已进入 VM 初始化，
问题在 `pmap_bootstrap` 或更后面。

### 已知的 negroni 硬编码清单（后续要逐个改成 zeus）

| 位置 | 内容 |
|---|---|
| `start.s` stage 0 白带 | `0xB8000000 + 2380*4320`、stride `4320` |
| `negroni_early.c` | `1080×2412`、stride `4320`（已改） |
| 机器配置 | `MACHINE_CONFIG=NEGRONI`，`negroni_secondary_entry`、`negroni_early_map_final` |
| ADT | `mkadt.py --board negroni` |

### 二分结果（构建 #4，10:09）

屏幕上**四个白色短横消失**（stage 0 白带已按 zeus 几何落到屏幕底部），
但顶部仍然没有任何 `NEGRONI EARLY 04`。

结论：**内核死在 `_start_first_cpu` 之后、`arm_vm_init` 入口之前**，
也就是 `start.s` 里建立 bootstrap 页表 / 设置栈 / 打开 MMU 这一小段。

### 已排除与待验证

从 `arm_vm_init` 反汇编得到的字段语义（可作为裁决）：

```
75c0ac4: ldp  x8, x9, [x28, #0x8]   ← 连续读 boot_args+8 / +16
75c0acc: str  x8, [x25, #0x118]     ← gVirtBase = [args+8]
75c0ad4: str  x9, [x23, #0x108]     ← gPhysBase = [args+16]
```

即 `+8 = virtBase`(VA)、`+16 = physBase`(PA)，与 DarwinBoot 的
`BootArgs.h`（`Video` 固定在 0x28、`DeviceTree` 在 0x60）完全一致。
**字段顺序不是 bug。**

而 `_start_first_cpu` 里栈指针的算法是：

```
75ce164: adrp x0, _excepstack_top
75ce16c: add  x0, x0, x22      ; x22 = [args+8]  = virtBase (VA)
75ce170: sub  x0, x0, x23      ; x23 = [args+16] = physBase (PA)
```

= `栈VA + virtBase − physBase`。而 VA→PA 的正确换算是
`VA − virtBase + physBase`，符号相反。**这是当前最可疑的一点**，
但同一条 `+virtBase −physBase` 也被用来换算 LR（源码注释写的是
"Convert lr to KVA"），说明这段代码的约定与我们假设的不同，需要实测裁决。

### 下一步（二选一，都很快）

1. **继续二分**：在 `b common_start` 之前、页表建好之后、MMU 打开前后
   各插一条白色带探针，把死点压到几十条汇编内。（确定性最高）
2. **验证符号假说**：让 DarwinBoot 交换 `VirtualBase`/`PhysicalBase`
   一次性试（UEFI 侧 4 分钟），若出现 `NEGRONI EARLY 04` 即说明栈换算
   是死因；代价是 `arm_vm_init` 的 gVirtBase/gPhysBase 语义会反过来，
   后续要改成在 start.s 里修正符号。

### 探针结果（11:02）：死在打开 MMU 的那一刻

屏幕中下部（日志区以下）出现了一个白色方块 + 三条白色短线：

| 探针 | 位置 | 结果 |
|---|---|---|
| stage 0 带 | `_start_first_cpu` 开头 | ✅ 出现（白色方块） |
| ZEUS_BAND 0 | stage 0 之后 | ✅ 出现（第 1 条短线） |
| ZEUS_BAND 1 | `common_start` 入口 | ✅ 出现（第 2 条短线） |
| ZEUS_BAND 2 | `MOV64 x0, SCTLR_EL1_DEFAULT` 之前 | ✅ 出现（第 3 条短线） |

**结论：bootstrap 页表建立、TTBR0/TTBR1/TCR/MAIR 写入全部成功，
内核死在 `MSR_SCTLR_EL1_X0`（打开 MMU）或紧随其后的第一条取值。**

这一段意味着：MMU 一开，当前 PC 通过新页表无法翻译成原来的物理地址，
或者新页表里某个必需属性缺失，立刻触发异常；而异常向量此时也是 VA，
于是二次异常 → 静默挂死。

### 为什么之前那条「交换 virtBase/physBase」的试验无效

已实测：交换后画面完全一致。说明死因不在栈指针换算，
而在页表映射本身 —— 与 `boot_args` 的字段顺序无关。

### 下一步

1. **确认死点**：把第 3 个探针移到 `isb sy` 之后（MMU 已开），
   若不再出现即 100% 确认是 MMU 打开瞬间。
2. **查映射**：重点看 bootstrap 页表把 `[virtBase, virtBase+memSize)` 映射到
   `[physBase, physBase+memSize)` 时，`physBase` 是否真的等于 DarwinBoot 的 `Address`。
   我们的窗口是 `0x840000000 + 256MB`，需要确认这段是否落在 T0SZ/T1SZ 允许的
   地址范围内（`ID_AA64MMFR0_EL1 = 0x122200011022`，PARange=2 → 40 位物理地址）。
3. 若地址范围没问题，则看 `TCR_EL1_BOOT` 的 IPS/颗粒度是否与本机
   `ID_AA64MMFR0_EL1` 匹配。

### 为什么把范围收窄到「页表映射」而不是「地址换算」

`negroni` 系列把 `start.s` 里原本从 `BootCpuData` 读栈/向量的代码改成了用
`boot_args` 现算：

```asm
	add	x0, x0, x22     ; x22 = [args+8]  = virtBase (VA)
	sub	x0, x0, x23     ; x23 = [args+16] = physBase (PA)
```

`arm_vm_init` 的反汇编裁决了字段语义（`[args+8] → gVirtBase`、
`[args+16] → gPhysBase`），所以这条式子是 `VA + virtBase − physBase`，
与标准换算 `VA − virtBase + physBase` 符号相反。

**但它不是当前死因**：栈和 VBAR 只影响「压栈」和「异常发生之后」，
而第三个探针（MMU 使能之前）已经亮了，说明
`bl set_nex_pg` / `bl set_mmu_ttb` / TCR / TTBR / MAIR **全部正常返回**。
换句话说：内核在开 MMU 之前的所有代码都跑完了。

### 真正的死因范围

`MSR_SCTLR_EL1_X0` 打开 MMU 后，PC 仍是一个**物理地址**（如 `0x8400E2xx`），
它必须被 TTBR0 的 V=P 表翻译到同一个物理地址。开 MMU 瞬间挂死，说明：

1. bootstrap 页表的 V=P 映射**没有覆盖内核实际所在的物理范围**，或
2. `TCR_EL1_BOOT` 的 `IPS` / 颗粒度 / `T0SZ` 与本机 `ID_AA64MMFR0_EL1`
   （`PARange=2`，40 位物理地址）不匹配，或
3. 页表里用到的 `MAIR` 属性索引未被设置。

我们的窗口是 `0x840000000 + 256MB`（33 GB 处）。**negroni 的窗口在
`0x840000000` 也是同一起点**，所以更可能是第 1 条的"范围大小"问题：
`boot_args->memSize` 传的是 256 MB，如果 V=P 表只按 `memSize` 覆盖
`[physBase, physBase+memSize)`，而 `PC` 恰好在其中，则应该没问题；
若它覆盖的是 `[0, memSize)`，则 33 GB 处的 PC 必然无映射。

### 下一步（按成本排序）

1. **读 `set_nex_pg` / 建表循环**（`start.s` 的 `create_l1_table_entry` /
   `create_l2_block_entries` 调用处），确认 V=P 表的物理起点和长度取自哪个字段。
   纯静态分析，零成本。
2. 若确认只覆盖 `[0, memSize)`：把 DarwinBoot 的窗口挪到低地址，或把
   `memSize` 改大，让它覆盖 `physBase`。
3. 若确认覆盖 `[physBase, physBase+memSize)`：查 TCR/MAIR，把
   `TCR_EL1_BOOT` 与本机 `ID_AA64MMFR0_EL1` 对照。

### 决定性线索：这个移植假设「bring-up RAM 在 4GB 以下」

`start.s` 里 NEGRONI 分支自带一段注释：

```
 * Splash framebuffer: one 32MB Normal-NC block in the EXISTING V=P
 * L2 table. Both framebuffer and RAM use L1 index 0; another call to
 * create_bootstrap_mapping would replace the RAM L2 table.
 * NEGRONI uses 16K pages and all bring-up RAM is below 4GB, so the first
 * V=P L2 page is bootstrap_pagetables + 2*PGBYTES.
```

**"all bring-up RAM is below 4GB"** —— 一加 10 Pro 的加载器把内核放在 4GB 以下，
所以这段 hack 只处理 L1 index 0 的那一张 L2 表。

而 zeus 上 DarwinBoot 把内核放在了 **`0x840000000`（33 GB）**：
UEFI 的低地址内存全被占用，`AllocatePages` 顺着内存描述符找到的第一块
足够大的 ConventionalMemory 就在 33 GB 处。

这就解释了两件事：
1. 为什么 V=P 映射/页表设置看起来都"成功"（写进去了，只是写到错误的 L2 表）；
2. 为什么 MMU 一开就死 —— 当前 PC 在 33 GB，而 V=P 表实际覆盖的是低地址区间。

### 三条可选修法

| 方案 | 做法 | 代价 |
|---|---|---|
| **A（最直接）** | 让 DarwinBoot 把内核窗口放到 **4GB 以下**（限制候选地址范围，或在低内存里预留） | UEFI 侧改动小；低地址可能没有 256MB 连续空闲，需要实测 |
| **B** | 改 `start.s` 的 V=P 建表，让它不假设 L1 index 0（按实际 `physBase` 建表） | 内核侧改动，但一次到位、不依赖内存布局 |
| **C** | 把窗口缩小到 64MB 并在低地址寻找 | 同 A，成功率略高 |

我倾向 **B**：它从根上解除"必须在 4GB 以下"的假设，而且改的是我们已经在
CI 里定制的那份 `start.s`，不需要和 UEFI 的内存布局博弈。
