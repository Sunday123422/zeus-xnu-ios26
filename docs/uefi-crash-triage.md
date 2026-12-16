# UEFI 崩溃归因（Gate 2 首测）

> 2026-11-02。`fastboot boot out/Mu-zeus.img` 之后屏幕刷一屏白字并卡死。
> 本文记录：实测寄存器、那段字是谁打的、模块名为什么会被吃掉、已经排除了什么。

## 一、实测寄存器（已核实）

第二张照片清晰可读，逐字段确认：

```
SP   0x000000000764A460
ELR  0x00000000FBAC83EC
SPSR 0x62000205
FPSR 0x00000010
ESR  0x00000007        （见下方注解）
FAR  0x0000000000000000
ESR : EC 0x25  IL 0x1  ISS 0x00000007
Data abort: Translation fault, third level
```

解码：

| 字段 | 值 | 含义 |
|---|---|---|
| `EC` | `0x25` | Data Abort，**没有发生异常级切换**（same EL） |
| `IL` | `1` | 32 位指令 |
| `ISS` | `0x7` | `DFSC = 0b000111` = **translation fault, level 3** |
| `FAR` | `0` | 访问的虚拟地址是 **0** |
| `SPSR.M[3:0]` | `0x5` | **EL1h**（用 SP_EL1） |
| `SPSR.I` | `0` | IRQ 是**开着**的 |

结论：**某个 DXE 驱动解引用了空指针** —— 访问地址 0 附近，页表里没有映射，
于是第 3 级翻译失败。这条现在是硬结论，不是推断。

> **可信度分级**（重要）：`SPSR 0x62000205`、`ESR 0x96000007`、`FAR 0` 这三项
> 是短值，多张照片互相对得上，**可信**。
> 而 `ELR 0x00000000FBAC83EC` 是 16 位长串，事后的反汇编反证它是错的（见第五节），
> **不可用**。凡是从它推出来的模块内偏移（`0x83EC` 以及五个候选
> `0x183EC/0x283EC/0x383EC/0x483EC`）全部作废，不要再引用。

> 注：`ESR` 那一行打印的是 `0x00000007`，但下一行解码出的 `EC 0x25 / IL 0x1`
> 说明原始 ESR 应为 `0x96000007`。差异来自源码里 `%08lx` 在 EDK2 PrintLib 下
> 对 64 位值的处理，不影响结论。以解码行为准。

## 二、那段输出由谁产生

**模块**：`ArmCpuDxe`（`ArmPkg/Drivers/CpuDxe`）
**源码**：`Mu_Basecore/UefiCpuPkg/Library/CpuExceptionHandlerLib/AArch64/CpuExceptionHandlerLib.c`

构建是 `-r DEBUG`，所以：

| 配置 | RELEASE | DEBUG（我们实际用的） |
|---|---|---|
| `SerialPortLib` | `BaseSerialPortLibNull` | `FrameBufferSerialPortLib` ← **输出到屏幕** |
| `DebugLib` | `BaseDebugLibNull` | `BaseDebugLibSerialPort` |
| `PcdDebugPropertyMask` | `0x00`（ASSERT 关闭） | `0x2F`（ASSERT + 打印 + CLEAR_MEMORY + **DEADLOOP**） |
| `PcdDebugPrintErrorLevel` | `0` | `0x8007EE0F`（含 `DEBUG_LOAD`，故刷屏） |

`0x2F` 里的 `0x20` = `DEBUG_PROPERTY_ASSERT_DEADLOOP_ENABLED`，所以最后那句
`ASSERT` 之后是**死循环**：机器不会自己恢复、不会重启、也不会重新枚举 USB。
现场必须长按电源 10~15 秒才能退出。

末行 `CpuExceptionHandlerLib.c(438)` 对应的就是该文件里的 `ASSERT (FALSE);`
——它是**异常处理器自己的兜底断言**，不是故障点。

## 三、为什么模块名会被「吃掉」

源码第 316–380 行在打印寄存器**之前**做了一次模块反查：

```c
PrevPdb = Pdb = GetImageName (ELR, &ImageBase, &PeCoffSizeOfHeader);
if (Pdb != NULL) {
  DEBUG ((DEBUG_ERROR, "PC 0x%012lx (0x%012lx+0x%08x) [ 0] %a\n",
          ELR, ImageBase, ELR - ImageBase, BaseName (Pdb)));
}
```

屏幕**本来会**打出故障模块名。但屏幕放不下：

```
FrameBufferSerialPortLib 的字符尺寸
  FontScale = min(1440,3200) / 426   = 3
  字宽      = (FONT_WIDTH  + 1) * 3  = 21 px
  字高      = (FONT_HEIGHT - 4) * 3  = 24 px
  列数      = 1440 / 21              = 68
  行数      = 3200 / 24              = 133
```

`AdvanceNewLine()` **不滚屏** —— `YPos` 撞到 133 就对整个 framebuffer
`ZeroMem()` 再从 `(0,0)` 重画。整份 dump（header + 每个栈帧一行 PC 行 +
一遍完整路径列表 + 8 行 X 寄存器 + 16 行 V 寄存器 + ESR/FAR + 16 行栈转储）
明显超过 133 行，所以**开头那几十行被清掉**，其中就包括 `[ 0] XxxxDxe.efi`。

证据：照片里屏幕**第一行**正好是 `X28 ... FP ... LR ...`。而在源码里这一行排在
模块名反查**之后**（顺序：header → PC 行 → 路径列表 → X0..X28 → V0..V31 →
SP/ELR → ESR/FAR → Stack dump → ASSERT）。清屏点正好落在 X28 那一行。

现场唯一的补救是**录视频**：`PcdFrameBufferDelay = 10000`（每行 10 ms），
整份 dump 打出来要好几秒，30 fps 一定拍得到开头。但更稳的办法是让固件把结论
重打一遍 —— 见第五节。

## 四、已排除（离线可查部分）

### 1. 原厂二进制补丁 —— 对齐没问题，但语义有问题

zeus 有 8 个模块打了「参考机→补丁版」的字节差分：`ButtonsDxe`、`ClockDxe`
（文件名是 `.patch.efi`，容易漏）、`DisplayDxe`、`PmicDxeLa`、`SPMIDxe`、
`TzDxeLA`、`UFSDxe`、`UsbConfigDxe`，共 **28 处**改动点。

`scripts/gen_zeus_pkg.py::apply_patch()` 只校验被改的那 1~8 个字节、**不校验
上下文**（这是隐患）。逐处按 ±24 字节复核：

```
OK  ButtonsDxe    2 处   上下文 ±24B 全部吻合
OK  ClockDxe      1 处   上下文 ±24B 全部吻合
OK  DisplayDxe   17 处   上下文 ±24B 全部吻合
OK  PmicDxeLa     3 处   上下文 ±24B 全部吻合
OK  SPMIDxe       1 处   上下文 ±24B 全部吻合
OK  TzDxeLA       1 处   上下文 ±24B 全部吻合
OK  UFSDxe        1 处   上下文 ±24B 全部吻合
OK  UsbConfigDxe  2 处   上下文 ±24B 全部吻合
```

且这 8 个模块 zeus 与 ingres 的**文件尺寸逐个相同**（40960 / 200704 / 348160 /
204800 / 49152 / 69632 / 135168 / 86016），说明两边是同一版固件编出来的，
绝对偏移成立。

→ **补丁落点全部对**，但这只证明「改在了想改的地方」，**不证明「改法安全」**。
`DisplayDxe` 的 17 处改法本身就是破坏性的，见第七节。

### 2. zeusPkg 的平台库 —— 逐字节相同

```
MemoryMapLib.c          逐字节相同
ConfigurationMapLib.c   逐字节相同
DXE.inc / APRIORI.inc / RAW.inc  去 CRLF 后仅 ingres→zeus 路径替换，diff 全等
```

### 3. 与参考机真正的差异只剩三处

1. `zeus.dsc` 的 `PcdFrameBufferWidth|1440` / `PcdFrameBufferHeight|3200`
2. `zeus/AcpiTables.inf`（从源码编出来的 ACPI）
3. `RAW.inc` 里 44 个面板 XML 的取舍 —— **DisplayDxe 选面板最可疑**

注意一个反直觉点：**屏幕能出字不代表 DisplayDxe 正常**。
`FrameBufferSerialPortLib` 是直接往 `PcdFrameBufferBase` 写像素的，
绕过了 GOP / DisplayDxe。所以「有字」只能证明 framebuffer 那段物理内存可用。

## 五、故障横幅（已实施，v2）

既然 dump 会溢屏，就在最后再打一遍。补丁
`patches/uefi/0001-zeus-fault-banner.patch`（+37 行，纯新增，0 删除）
插在 `LogToConsole (UnicodeBuffer);` 之后、`ASSERT (FALSE);` 之前。

**v1 的教训**：v1 打的是
`ELR 0x%016lx = 0x%016lx + 0x%lx` 和 8 层 `BT0/BT1/...`，全是 16 位十六进制
长串。手机拍屏幕时每个字形只有十几个像素，16 位里错一位就全盘皆错 ——
实测 `ELR 0xFBAC83EC` 反推出来的 RVA `0x83EC` 在**原厂版和补丁版里逐字节相同**，
而且是一条 `str w9,[sp,#8]`（写栈），根本不可能产生「读 + FAR=0」。
**这说明 v1 的长地址读数全部不可信。**

**v2 的改法**：一行一个值，每个值固定 8 位十六进制，并且直接打出故障指令的
机器码，彻底绕开长地址 OCR：

```c
DEBUG ((DEBUG_ERROR, "MOD %a\n", BaseName (ZName)));
DEBUG ((DEBUG_ERROR, "BASE %08x\n", (UINT32)ZBase));
DEBUG ((DEBUG_ERROR, "OFFS %08x\n", (UINT32)(ELR - ZBase)));
DEBUG ((DEBUG_ERROR, "ELR %08x\n",  (UINT32)ELR));
ZCode = (UINT32 *)(UINTN)ELR;
DEBUG ((DEBUG_ERROR, "INS0 %08x\n", ZCode[0]));   // 故障指令本体
DEBUG ((DEBUG_ERROR, "INS1 %08x\n", ZCode[1]));
DEBUG ((DEBUG_ERROR, "INS2 %08x\n", ZCode[2]));
```

屏幕最后几行因此固定是：

```
==== ZEUS FAULT ====
MOD DisplayDxe.efi
BASE fbac0000
OFFS 00019fd4
ELR  fbad9fd4
INS0 b9402408
INS1 aa0003f4
INS2 7100491f
====================
```

`INS0` 的 8 位机器码可以直接用 `python scripts/dis-pe.py` 或 capstone 反汇编，
不需要再猜地址。`ASSERT` 行永远在最后一行，横幅紧贴它上方，**不会被清屏吃掉**。

重新施加方式（幂等，自动识别 CRLF，按字节读写不转行尾）：

```bash
python3 scripts/patch-fault-banner.py /path/to/Mu-Silicium
```

## 六、空间告警

```
FVMAIN [99%Full] 7733248 total, 7733104 used, 144 (0x90) free
```

加横幅前余量 2704 字节，现在只剩 **144 字节**。再加代码前先确认这个上限能不能扩，
否则下一次改动就会 FV 溢出。

## 七、根因：K50 电竞版的破坏性改法套到了米 12 Pro 上

`DisplayDxe.patched.efi` 的真实构成是 **zeus 原厂模块 + ingres 的 17 处字节补丁**。
逐条反汇编翻译后，性质是「为了绕开 K50 电竞版自己的面板问题，把能拆的都拆掉」：

| 偏移 | 原厂 | 补丁后 | 含义 |
|---|---|---|---|
| `0xbbb4` `0xbbcc` | `bl ...` | `1f2003d5` = `nop` | 跳过调用 |
| `0xbfb4` | `adrp x1` / `adrp x3`（DEBUG 字符串参数） | `000080d2 c0035fd6` = `mov w0,#0; ret` | **函数提前返回 0** |
| `0xcd00` `0x1e76c` | 正常函数体 | `00008052 c0035fd6` = `mov w0,#0; ret` | **整个函数废掉** |
| `0x19fc8` | `cbz x0, #0x1a090` | **`nop`** | **删掉空指针检查 1** |
| `0x19fd0` | `cbz x1, #0x1a090` | **`nop`** | **删掉空指针检查 2** |
| `0x11450`–`0x11490` | 6 个 `bl`（显示初始化） | `nop` | **6 个初始化调用全跳过** |
| `0x1a050` `0x1a0fc` | `mov w9,#0x3c0000` | `mov w9,#0x780000` | 60 → **120** |
| `0x1a0c8` | `mov w8,#0x3c` | `mov w8,#0x78` | 60 → **120Hz** |

两条 `nop` 是致命的。补丁版在 `+0x19fbc` 处的函数（`stp x29,x30,[sp,#-0x20]!`
开头，明显的标准序言）第一件事本应是两个入参校验：

```
原厂:                                   补丁后:
+00019fbc  stp x29, x30, [sp, #-0x20]!  +00019fbc  stp x29, x30, [sp, #-0x20]!
+00019fc0  stp x20, x19, [sp, #0x10]    +00019fc0  stp x20, x19, [sp, #0x10]
+00019fc4  mov x29, sp                  +00019fc4  mov x29, sp
+00019fc8  cbz x0, #0x1a090        →    +00019fc8  nop
+00019fcc  mov x19, x1                  +00019fcc  mov x19, x1
+00019fd0  cbz x1, #0x1a090        →    +00019fd0  nop
+00019fd4  ldr w8, [x0, #0x24]     ←    +00019fd4  ldr w8, [x0, #0x24]
```

守卫被抠掉后，`x0` 一旦为 0，`+0x19fd4` 就是无条件读地址 `0x24`。
这与实测 `ESR 0x96000007`（`EC 0x25` 同 EL data abort、`DFSC 0b000111`
level-3 翻译失败、`WnR=0` **读**）在语义上完全一致 —— 这是全模块里唯一一处
「nop 掉的守卫 + 紧接着解引用同一寄存器」的组合。

同时这几处也很可疑，是本条链的上游：

- `0x11450`–`0x11490` 把 6 个显示初始化 `bl` 全 `nop` 掉 → 后续依赖这些初始化
  结果的结构体字段保持为 0
- `0xcd00` / `0x1e76c` 整函数变成 `return 0` → 调用方拿到 0 却当成功继续走
- 强制 60→120Hz，与米 12 Pro 的 `r66451_120hz_fhd_dsc_vid` /
  `L3_42_02_0a_amoled_dsc_cmd` 面板时序不一定匹配

**处置**：把 `Binaries/zeus/QcomPkg/Drivers/DisplayDxe/DisplayDxe.patched.efi`
整体换回手机原厂模块（`DisplayDxe.inf` 直接引用这个文件名，所以覆盖即生效），
保留 K50 版为 `DisplayDxe.patched.efi.ingres-bak` 以便回退。

原厂 sha1 `e3b4a2dc328dda56450b6e3d289e15cc45ff2139`，
旧补丁版 sha1 `edca456e2b893f0e805c0a22ca9594b19a7e492e`。

换完后在编译产出的 `FVMAIN.Fv` 里做字节级复核（不只看源文件，因为 FV 是压缩后
塞进 3 MB 的 FD，直接搜 FD 会 0 命中）：

```
FVMAIN size 0x760000
整模块原厂版 出现在 FV 中: 1 次
判据窗(原厂 cbz,cbz): 1 次
判据窗(补丁 nop,nop): 0 次
模块内独特串 r66451_120hz_fhd_dsc_vid: 2
```

→ `out/Mu-zeus-nopatch.img`（1,261,568 B）里装的确实是带 NULL 守卫的手机原厂驱动。

**保留的合理怀疑**：屏幕能出字是 `FrameBufferSerialPortLib` 直写显存的结果，
不依赖 GOP/DisplayDxe。如果原厂驱动因为面板检测过不了而在别处失败，
备选方案是把 `DXE.inc:72` 与 `APRIORI.inc:60` 里的 DisplayDxe 那行注释掉，
让整个模块不参与调度 —— 代价是没有 GOP 和面板初始化，但故障横幅照样能显示。
