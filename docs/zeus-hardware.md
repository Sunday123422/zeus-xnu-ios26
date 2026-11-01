# zeus 硬件事实表（iOS 26 移植基线）

小米 12 Pro / `zeus` / `2201122C` / SM8450 `taro` / waipio 平台 / 已解锁 BL。
本文所有数值都带出处，`[DT]` = 从本机 `dtbo_a` + `vendor_boot_a` 解析得到，
`[IO]` = 本机 `/proc/iomem` 实测，`[SRC]` = 小米开源内核 `zeus-s-oss` 源码，
`[DM]` = 本机 dmesg 实测，`[WM]` = `wm size` 输出。

复现方式见 `scripts/`：`parse-dtbo.py` / `scan-dtbo.py` / `dump-dtbo-node.py` /
`dump-fdt.py` / `list-dtbs.py`，公共解析库 `scripts/fdtlib.py`。

---

## 1. 平台标识

| 项 | 值 | 出处 |
|---|---|---|
| SoC | SM8450，平台名 `taro`（= waipio） | `[DM]` getprop `ro.board.platform` |
| 机型 | `zeus`，model `2201122C`，marketname Xiaomi 12 Pro | getprop |
| 构建 | `CP2A.260605.016`，Android 17 / MIUI OS4.0.0.9.XPCCNXM | getprop |
| Bootloader | unlocked，`vbmeta.state=unlocked`，当前 slot `_a` | getprop |

`vendor_boot` 里共 **14 个基础 DTB**，全是 QCOM 参考板，**都不含触控节点**；
按 root 的 `qcom,msm-id` 区分：

| DTB | model | msm-id | pinctrl compatible |
|---|---|---|---|
| 00 | Cape LTE Only | 540 | qcom,cape-pinctrl |
| 01 | Cape SoC | 530 | qcom,cape-pinctrl |
| 02 | CapeP SoC | 531 | qcom,cape-pinctrl |
| 03–06 | Diwali 系列 | 506/564/547 | qcom,diwali-pinctrl |
| 07 | Ukee SoC | 591 | qcom,cape-pinctrl |
| **08–13** | **Waipio 系列** | **457 / 482 / 552** | **qcom,waipio-pinctrl** |

zeus 落在 **08–13** 这一段（waipio）。触控、面板等设备节点全部由 `dtbo` 的
overlay 打补丁进来，不在基础 DTB 里。

---

## 2. 触控（ST FingerTipS，走 SPI）

### 2.1 IC 与驱动

| 项 | 值 | 出处 |
|---|---|---|
| IC | **STMicroelectronics FingerTipS (FTS)** | `[SRC]` |
| 驱动源码 | `drivers/input/touchscreen/fts_spi/`（`fts.c` 265 KB + `fts_lib/`） | `[SRC]` |
| 驱动名 / 版本 | `fts` / `5.2.4.1`（`FTS_TS_DRV_VER 0x05020401`） | `[SRC]` fts.h:49-51 |
| 模块名 | `fts_touch_spi`（`CONFIG_TOUCHSCREEN_ST_FTS_V521_SPI`） | `[SRC]` Makefile |
| 运行时模块 | `fts_touch_spi(O)` **已加载并绑定** | `[DM]` |
| 固件名（副屏） | `st_fts_l18_sec.ftb`，limits `stm_fts_production_limits_sec.csv` | `[DT]` |
| tp-vendor | `0x38` | `[DT]` |

> **更正 1（相对原计划）**：最初按模块列表里的 `focaltech_fts` 判定为 FocalTech，
> 是错的。判据：dmesg 里的 `fts_mode_handler` / `fts_enableInterrupt` /
> `fts_set_cur_value` / `fts_drm_panel_notifier_callback` / `fts_status_event_handler`
> 在 `fts_spi/fts.c` 中全部存在，在 `focaltech_touch/focaltech_core.c` 中**一个都没有**。
> `focaltech_fts`、`nt36xxx_spi`、`goodix_core`、`synaptics_dsx`、`atmel_mxt_ts`
> 都是同一份内核为多供应商编译进去的，只有一个会 probe 成功。

### 2.2 总线

| 项 | 值 | 出处 |
|---|---|---|
| 控制器 | **QUPV3 **SE4** → `/soc/spi@990000`** | `[DT]` `__fixups__`: `qupv3_se4_spi = /fragment@32:target:0` |
| 基址 / 长度 | `0x00990000` / `0x4000` | `[DT]` `reg = <0x990000 0x4000>` |
| compatible | `qcom,spi-geni` | `[DT]` |
| 中断 | `interrupts = <0 0x25d 4>` → GIC **SPI 605 = INTID 637**，level-high | `[DT]` |
| 时钟名 | `se-clk` / `m-ahb` / `s-ahb` | `[DT]` |
| DT 最大频率 | `spi-max-frequency = 0x2faf080` = **50 MHz** | `[DT]` |
| 驱动侧配置 | `SPI_MODE_0`，`bits_per_word = 8`，`SPI_CLOCK_FREQ` | `[SRC]` fts.c:8433-8438 |
| 副触控 | `fts-sec@0` 挂在 `qupv3_se19_spi` = `/soc/i2c@890000` | `[DT]` |

SE 编号 → 地址对照（`[DT]` `__symbols__`）：`se4 = 0x990000`、`se19 = 0x890000`、
`se8 = 0xa80000`、`se15 = 0x880000`。三个 QUPV3 块：`0x880000/0x980000/0xa80000`。

### 2.3 引脚（TLMM）

| 信号 | GPIO | 说明 | 出处 |
|---|---|---|---|
| SPI MISO/MOSI/CLK/CS | **16 / 17 / 18 / 19** | function `qup4`，drive-strength 6，bias-disable | `[DT]` `qupv3_se4_spi_active` |
| RESET | **20** | active low，`fts,reset-gpio = <&tlmm 20 0>` | `[DT]` |
| IRQ | **21** | `fts,irq-gpio = <&tlmm 21 0x2008>`，`interrupts = <21 0x2008>` | `[DT]` |

### 2.4 坐标空间

| 项 | 值 | 出处 |
|---|---|---|
| `fts,x-max` | `19140` | `[DT]` |
| `fts,y-max` | `21600` | `[DT]` |
| `fts,support-super-resolution` | `1`（坐标 10× 上报，过滤参数用 `max/10`） | `[DT]` + `[SRC]` fts.c:6091-6114 |
| 驱动默认（无 DT 时） | `X_AXIS_MAX 1080` / `Y_AXIS_MAX 2340` | `[SRC]` fts.h:112-115 |
| 用法 | 直接写 `ABS_MT_POSITION_X/Y` 的 max，由 Android InputReader 缩放到显示 | `[SRC]` fts.c:8588-8594 |

> 19140/21600 与 1440×3200 不是同一坐标系，Android 侧做缩放，所以**不能**直接当像素用。
> XNU 侧的驱动应把原始坐标映射到 framebuffer 尺寸，见 §5。

### 2.5 协议要点（写 XNU 驱动所需）

| 项 | 值 | 出处 |
|---|---|---|
| 事件记录大小 | `FIFO_EVENT_SIZE = 8` 字节 | `[SRC]` ftsHardware.h:128 |
| 读全部事件 | `FIFO_CMD_READALL = 0x86`（另有 `0x87` 变体，随 FTI 配置） | `[SRC]` ftsHardware.h:132-134 |
| 设扫描模式 | `FTS_CMD_SCAN_MODE = 0xA0`，参数 `SCAN_MODE_ACTIVE = 0x00` | `[SRC]` ftsSoftware.h:56 |
| 设特性 | `FTS_CMD_FEATURE = 0xA2` | `[SRC]` ftsSoftware.h:64 |
| 系统命令 | `FTS_CMD_SYSTEM = 0xA4`，`LOAD_SYS_INFO = 0x01` | `[SRC]` |
| 读 HW 寄存器 | `FTS_CMD_HW_REG_R = 0xFA`/`0xFB`（随 FTI 变体），16-bit 地址 | `[SRC]` ftsHardware.h:140-153 |
| 芯片 ID 地址 | `ADDR_DCHIP_ID = 0x20000000`，读 2 字节 | `[SRC]` ftsHardware.h:204 |
| 芯片 ID 合法值 | `0x36` + `0x39` / `0x40` / `0x48` / `0x50` | `[SRC]` ftsHardware.h:28-38 |
| FIFO 首字节 | `DUMMY_FIFO = 0` 或 `1`（随变体） | `[SRC]` ftsHardware.h:171-176 |

**SPI 帧格式**（`[SRC]` ftsIO.c `fts_writeRead`）：一次 CS 拉低之内，
先发命令字节（`tx`），随后连续钟出读数据（`rx`），最后拉高 CS。
`fts_read` 是不带命令的纯读，地址由上一次写决定。

---

## 3. 显示

| 项 | 值 | 出处 |
|---|---|---|
| 物理分辨率 | **1440 × 3200**，密度 560 | `[WM]` |
| Android 覆盖 | 1080 × 2400，密度 420 | `[WM]` |
| 面板节点 | `qcom,mdss_dsi_l1_38_0c_0a_dsc_cmd`、`..._l2_38_0c_0a_dsc_cmd` | `[DT]` `fragment@97/98` |
| 模式 | **DSC + command mode**（不是 video mode） | `[DT]` 节点名 |
| 支持帧率 | 24 / 30 / 40 / 60 / 90 / 120 Hz | `[DT]` `timing@N` |
| 实际运行 | 120 Hz，`mi_disp` + `msm_drm`，关机走 `DSI_CMD_SET_OFF` | `[DM]` |
| MDP/DPU | `/soc/qcom,mdss_mdp@ae00000` → **0x0AE00000** | `[DT]` |
| DSI0 ctrl / PHY | `0x0AE94000` / `0x0AE94900` | `[DT]` |
| DSI1 ctrl / PHY | `0x0AE96000` / `0x0AE96900` | `[DT]` |

### 版式时序（l1 供应商，120 Hz）

`fragment@97/.../timing@wqhd_120hz_index_01`，`[DT]`：

| 参数 | 值 |
|---|---|
| hdisplay × vdisplay | 1440 × 3200 |
| h-front-porch / h-back-porch / h-pulse-width | 32 / 32 / 16 |
| v-front-porch / v-back-porch / v-pulse-width | 24 / 24 / 8 |
| 面板时钟（`panel-clockrate`） | 1,360,000,000 Hz |

由此推得 `htotal = 1520`、`vtotal = 3256`、像素率 `≈ 593.9 Mpx/s`（120 Hz）。
另有两个同分辨率的变体 `timing@wqhd_10hz_index_06`（`h-sync-skew = 10`）与
`timing@wqhd_1hz_index_07`（skew = 1），是可变刷新率的低帧率档。

> **更正 2**：参考实现（negroni，一加 10 Pro）的显示层是围绕 **iPhone X 的
> 1125×2436** 写的像素级 hack —— `negronifb_clockshift=100` 把状态栏时钟右移、
> 只改 panel rows 34..80、notch 区域补列。zeus 是 1440×3200 中置挖孔，
> 这些常数**全部要换**，不是调参能解决的。此外 zeus 面板是 **DSC + command
> mode**，参考的 panel 路径未必按 DSC 走，这条要先对上。

---

## 4. GPU

| 项 | 值 | 出处 |
|---|---|---|
| 节点 | `/soc/qcom,kgsl-3d0@3d00000` → **0x03D00000** | `[DT]` |
| 型号 | Adreno 730（Redwood），**与 negroni 同型号** | 平台一致 |
| 最高频 | `qcom,gpu-freq = 0x35a4e900` = **900 MHz**（pwrlevel 0） | `[DT]` |
| 次高 | `0x33611380` = 862 MHz（pwrlevel 1） | `[DT]` |
| 第三 | `0x3093e9c0` = 819 MHz（pwrlevel 2） | `[DT]` |
| 有 zap-shader | `memory-region` 指向 reserved region | `[DT]` |

GPU 是三者里**复用度最高**的一项：同一颗 Adreno 730，频率表量级也一致。

---

## 5. 对现有参考代码的复用结论

| 模块 | 结论 |
|---|---|
| **TLMM 引脚控制** | ✅ **原样可用**。见下方推导。 |
| **触控传输层** | ⚠️ 参考用 `gpio_i2c.h`（TLMM 位翻转 I²C）。zeus 是 SPI，需新写 `gpio_spi.h`，但**沿用同一套函数指针式设计**。 |
| **触控协议层** | ❌ 参考是 Synaptics TouchComm（`syna_tcm.h`）。zeus 是 ST FTS，协议完全不同，必须重写。 |
| **显示** | ❌ 1125×2436 常数 → 1440×3200，hack 逻辑要重做。 |
| **GPU** | ✅ 同型号，Adreno 730 路径可复用，只需核对频率表。 |

### TLMM 基址的推导（结论：不用改）

参考代码写死 `TLMM_BASE 0x0F100000`，而 zeus 的 DT 是 `pinctrl@f000000`、
`reg = <0x0f000000 0x1000000>`，`[IO]` 实测 `0f000000-0fffffff : f000000.pinctrl`。
看起来差 0x10000（= 16 个引脚），但 `[SRC]` `pinctrl-waipio.h` 给了答案：

```c
#define REG_BASE 0x100000
#define REG_SIZE 0x1000
    .ctl_reg = REG_BASE + REG_SIZE * id,
    .io_reg  = REG_BASE + REG_SIZE * id + 4,
```

所以 zeus 的 gpio n = `0x0F000000 + 0x100000 + 0x1000·n` = **`0x0F100000 + 0x1000·n`**，
与参考的公式**逐字相同**。参考的 `tlmm.h` 可以直接搬到 zeus。

---

## 6. 触控驱动的落地

按上面的事实写的第一版驱动在 `build/zeus-xnu-ios26/patches/zeus-touch/`：
TLMM 引脚控制、位翻转 SPI 传输、FTS 协议解码、驱动主体、主机单元测试。
设计取舍、集成步骤、上机前必须确认的三件事都写在那个目录的 `README.md` 里。

已验证的部分：`tlmm.h` 的地址公式与参考实现等价（§5 推导）；
`gpio_spi.h` 的帧时序与 `fts_proto.h` 的解码有主机单元测试，
`gcc -std=c99 -Wall -Wextra -Werror` 全过。
未验证的部分：`zeus_touch.c` 只过了语法检查，没进 XNU 编译，没上机。

## 7. 尚未确定 / 需上机确认

1. **`HCR_EL2.APK/API`**：Gunyah 是否 trap EL1 写 PAC 密钥寄存器 —— 仍然只能上机证伪。
2. **FTS 的 FTI 变体**（`FTS_CMD_HW_REG_R` 是 0xFA 还是 0xFB、`DUMMY_FIFO` 是 0 还是 1、
   `FIFO_CMD_READALL` 是 0x86 还是 0x87、`SPI_CLOCK_FREQ` 具体值）—— 由
   `ftsHardware.h` 的 `#ifdef` 决定，需从编译产物或上机读取。
3. **`fts,x-max=19140 / y-max=21600` 的真实含义** —— 与 1440×3200 不同坐标系，
   上机后应读 IC 自身分辨率而不是依赖 DT。
4. **面板是 l1 还是 l2**（两个供应商，timing 可能不同）—— 需读面板 ID。
5. 备份尚未离机（`backup/partitions/` 还没复制到 U 盘/网盘）。
