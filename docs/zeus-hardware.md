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
| 固件名（主触控） | `st_fts_l2.ftb`（`st_fts_l2_thp.ftb`），limits `stm_fts_production_limits.csv` | `[DT]` zeus 条目 35–37 `fragment@31 fts@0` |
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
| 控制器 | **QUPV3 SE4 → `/soc/spi@990000`**，DT 节点 `/soc/spi@990000/fts@0`（compatible `st,spi`） | `[DT]` 合并 FDT `work/zeus.fdt` / zeus 条目 35–37 `fragment@31` |
| 基址 / 长度 | `0x00990000` / `0x4000` | `[DT]` `reg = <0x990000 0x4000>` |
| compatible | `qcom,spi-geni` | `[DT]` |
| 中断 | `interrupts = <0 0x25d 4>` → GIC **SPI 605 = INTID 637**，level-high | `[DT]` |
| 时钟名 | `se-clk` / `m-ahb` / `s-ahb` | `[DT]` |
| 最大频率 | 控制器 `0x2faf080` 50 MHz；fts 节点 `spi-max-frequency = 0xb71b00` = **12 MHz** | `[DT]` |
| 驱动侧配置 | `SPI_MODE_0`，`bits_per_word = 8`，`SPI_CLOCK_FREQ` | `[SRC]` fts.c:8433-8438 |
| 副触控 | Zizhan 条目有 `fts-sec@0`；zeus 合并 FDT 未启用副触控 | `[DT]` |

SE 编号 → 地址对照（`[DT]` `__symbols__`）：`se4 = 0x990000`、`se19 = 0x890000`、
`se8 = 0xa80000`、`se15 = 0x880000`。三个 QUPV3 块：`0x880000/0x980000/0xa80000`。

### 2.3 引脚（TLMM）

| 信号 | GPIO | 说明 | 出处 |
|---|---|---|---|
| SPI MISO/MOSI/CLK/CS | **16 / 17 / 18 / 19**（16/17 谁为 MISO 运行时探测） | function `qup4`，drive-strength 6，bias-disable | `[DT]` `qupv3_se4_spi_active` |
| RESET | **20** | active low，`fts,reset-gpio = <&tlmm 20 0>`；`mi_ts_active` 配 GPIO+pull-up | `[DT]` |
| IRQ | **21** | active low，`fts,irq-gpio = <&tlmm 21 0x2008>`，`interrupts = <21 0x2008>` | `[DT]` |
| AVDD 使能 | **97**（0x61） | fixed regulator `touch_avdd_vreg`，`enable-active-high`，`gpio = <&tlmm 0x61 0>` | `[DT]` `/soc/touch_avdd_vreg` |

### 2.4 坐标空间

| 项 | 值 | 出处 |
|---|---|---|
| `fts,x-max` | `14400`（0x3840，10× = 1440 px） | `[DT]` 合并 FDT `fts@0`（19140/21600 是 Zizhan 条目 40–42） |
| `fts,y-max` | `32000`（0x7d00，10× = 3200 px） | `[DT]` 合并 FDT `fts@0` |
| `fts,support-super-resolution` | `1`（坐标 10× 上报，过滤参数用 `max/10`） | `[DT]` + `[SRC]` fts.c:6091-6114 |
| 供电 | AVDD=`touch_avdd_vreg`（GPIO97 高有效）；DVDD=`L2C`=`pm8350c_l2`（`rpmh-regulator-ldoc2`，1800 mV，mode 4/HPM） | `[DT]` 合并 FDT `/soc/touch_avdd_vreg`、`rpmh-regulator-ldoc2` |
| 驱动默认（无 DT 时） | `X_AXIS_MAX 1080` / `Y_AXIS_MAX 2340` | `[SRC]` fts.h:112-115 |
| 用法 | 直接写 `ABS_MT_POSITION_X/Y` 的 max，由 Android InputReader 缩放到显示 | `[SRC]` fts.c:8588-8594 |

> 19140/21600 与 1440×3200 不是同一坐标系，Android 侧做缩放，所以**不能**直接当像素用。
> XNU 侧的驱动应把原始坐标映射到 framebuffer 尺寸，见 §5。

### 2.5 协议要点（写 XNU 驱动所需）

| 项 | 值 | 出处 |
|---|---|---|
| 事件记录大小 | `FIFO_EVENT_SIZE = 8` 字节 | `[SRC]` ftsHardware.h:128 |
| 读全部事件 | SPI 分支 `FIFO_CMD_READALL = 0x87`（I²C 为 0x86）；`DUMMY_FIFO = 1`（读首字节丢弃） | `[SRC]` ftsHardware.h SPI 分支（GitHub zeus-s-oss 已核） |
| 设扫描模式 | `FTS_CMD_SCAN_MODE = 0xA0`，参数 `SCAN_MODE_ACTIVE = 0x00` | `[SRC]` ftsSoftware.h:56 |
| 设特性 | `FTS_CMD_FEATURE = 0xA2` | `[SRC]` ftsSoftware.h:64 |
| 系统命令 | `FTS_CMD_SYSTEM = 0xA4`，`LOAD_SYS_INFO = 0x01` | `[SRC]` |
| 读 HW 寄存器 | SPI 分支 `FTS_CMD_HW_REG_R = 0xFB`，`FTS_CMD_HW_REG_W = 0xFA`，4 字节地址（`ADDR_SIZE_HW_REG=BITS_32`），读也带 1 dummy 字节 | `[SRC]` ftsHardware.h / ftsCore.h |
| 芯片 ID 地址 | `ADDR_DCHIP_ID = 0x20000000`，读 2 字节 | `[SRC]` ftsHardware.h:204 |
| 芯片 ID 合法值 | `0x36` + `0x39` / `0x40` / `0x48` / `0x50` | `[SRC]` ftsHardware.h:28-38 |
| FIFO 首字节 | SPI 分支 `DUMMY_FIFO = 1`，`DUMMY_FRAMEBUFFER = 1` | `[SRC]` ftsHardware.h SPI 分支 |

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
| DSI0 ctrl | `0x0AE94000` +0x400（`mdp_intf_base` `0x0AE36000`） | `[DT]` |
| DSI0 phy | **`0x0AE94400`** +0xA00（`pll_base` `0x0AE94900`，`dyn_refresh` `0x0AE94200`） | `[DT]` |
| DSI1 ctrl | `0x0AE96000` +0x400（`mdp_intf_base` `0x0AE37000`） | `[DT]` |
| DSI1 phy | **`0x0AE96400`** +0xA00（`pll_base` `0x0AE96900`，`dyn_refresh` `0x0AE96200`） | `[DT]` |

> **更正 3**：早先把 DSI PHY 基址记成 `0x0AE94900`（DSI1 记成 `0x0AE96900`），
> 错的。`qcom,dsi-phy-v4.3` 的 `reg-names` 是 `dsi_phy` / `pll_base` /
> `dyn_refresh_base`，`dsi_phy` 才是基址 `0x0AE94400`；`0x0AE94900` 是 `pll_base`。
> 节点名 `qcom,mdss_dsi_phy0@ae94900` 用的**是 pll_base 当 unit-address**，
> 这就是看名字被带偏的原因。校验脚本 `scripts/check-mmio.py` 现在把三者都单列。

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

## 5. 无线（WiFi / 蓝牙）

两颗无线功能**都挂在 QCA6490 上**（WCN685x 家族），但走**两条完全不同的总线**：
WiFi 走 PCIe，蓝牙走 QUP UART。这一点和 negroni（WCN685x + MHI 内联）不是一回事。

### 5.1 WiFi：QCA6490 over PCIe0

| 项 | 值 | 出处 |
|---|---|---|
| 节点 | `/soc/qcom,cnss-qca6490@b0000000` | `[DT]` |
| `reg` / `reg-names` | `0xB0000000` +0x10000 / **`smmu_iova_ipa`** | `[DT]` |
| 含义 | 这是 **IPA 的 IOMMU 虚拟窗口**，不是芯片寄存器块 | `[DT]` 语义 |
| WiFi 寄存器怎么访问 | 经 **PCIe0 BAR**，不是 MMIO 直映射 | `[DT]` `pcie0_rp/cnss_pci` |
| `wlan-en-gpio` | `<&tlmm 80 0>`（0x50），active-high | `[DT]` |
| `qcom,bt-en-gpio` | `<&tlmm 81 0>` | `[DT]` |
| 供电 | `vdd-wlan-io` 1.8 V、`aon`/`dig` 0.966 V、`rfa1` 1.9–2.1 V、`rfa2` 1.35 V | `[DT]` `*-config` |
| 保留内存 | `cnss_wlan_region`，32 MiB，`shared-dma-pool` + `reusable` | `[DT]` |
| **注意** | 该保留区 `alloc-ranges = <0 0 0 0xffffffff>`，**物理基址运行时才定** | `[DT]` |
| 引脚状态 | `cnss_wlan_en_active` = output-high + pull-up + 16 mA；`sleep` = output-low + pull-down + 2 mA | `[DT]` |

**PCIe0**（`/soc/qcom,pcie@1c00000`，`compatible = "qcom,pci-msm"`）：

| `reg-names` | 基址 | 大小 |
|---|---|---|
| `parf` | `0x01C00000` | 0x3000 |
| `phy` | `0x01C06000` | 0x2000 |
| `dm_core` | `0x60000000` | 0xF1D |
| `elbi` | `0x60000F20` | 0xA8 |
| `iatu` | `0x60100000` | 0x1000 |
| `conf` | `0x60100000` | 0x100000 |

`ranges` 定义两个窗口：I/O `0x60200000`+1 MiB，MEM32 `0x60300000`+0x3D00000（61 MiB）。
`perst-gpio = <&tlmm 94 0>`、`wake-gpio = <&tlmm 96 0>`；
电压轨 `gdsc-vdd` / `vreg-1p8`(1.8 V) / `vreg-0p9`(0.9 V) / `vreg-cx` / `vreg-mx`；
`qcom,smmu-sid-base = 0x1c00`；`qcom,aux-clk-freq = 20 MHz`；`drv-l1ss-timeout-us = 5000`。

`[IO]` 实测印证：`60200000-63ffffff : qcom,pcie@1c00000`，其下 `60200000-603fffff : cnss`。

### 5.2 蓝牙：QCA6490 over QUP UART (SE20)

| 项 | 值 | 出处 |
|---|---|---|
| 电源/复位节点 | `/soc/bt_qca6490`，`compatible = "qcom,qca6490"` | `[DT]` |
| 传输节点 | `/soc/qcom,qup_uart@894000`，`compatible = "qcom,msm-geni-serial-hs"`，`status = "ok"` | `[DT]` |
| 基址 | **`0x00894000`** +0x4000，`reg-names = "se_phys"` | `[DT]` |
| 引脚 | GPIO **76**(CTS) / **77**(RTS) / **78**(TX) / **79**(RX)，function `qup20` | `[DT]` |
| 唤醒 | `qcom,wakeup-byte = 0xFD`（QCA H4 唤醒字节） | `[DT]` |
| 中断 | `interrupts-extended = <&intc 587 4>, <&tlmm 79 4>` —— GENI IRQ + RX 引脚作 GPIO 中断 | `[DT]` |
| `bt-reset-gpio` | `<&tlmm 81 0>` | `[DT]` |
| `wl-reset-gpio` | `<&tlmm 80 0>` | `[DT]` |
| `bt-sw-ctrl-gpio` | `<&tlmm 82 0>` | `[DT]` |
| `xo-clk-gpio` | `<&tlmm 204 0>`（0xCC） | `[DT]` |
| 时钟 | `ref3_clk` | `[DT]` |
| 供电 | `aon`/`dig` 0.966 V、`rfa1` 1.9–2.1 V、`rfa2` 1.35 V、`asd` 2.8 V；`vreg_ipa = "s3e"` | `[DT]` |
| 固件分区 | `bluetooth_a` / `bluetooth_b`，**FAT16** 文件系统，4 MiB | `[BK]` 本地解包 |

控制台 UART 是另一个：`/soc/qcom,qup_uart@99c000`（`qcom,msm-geni-console`，SE7，GPIO26/27）。

> 整簇引脚是连着的：**GPIO 76–79（BT UART）+ 80（WL_EN）+ 81（BT_EN）+ 82（SW_CTRL）**，
> 外加 204（XO_CLK）和 PCIe 的 94/96。写引脚驱动时这一整段都要避开。

### 5.3 一个必须记住的 DT 形态

同一个 SE 地址上**同时存在 i2c / spi / uart 三个节点**（例如 `0x00990000` 上
既有 `i2c@990000` 也有 `spi@990000`），靠各自的 `status` 决定哪个活。
zeus 的触控 SE4：基础 DTB 里 `spi@990000` 是 `status = "disabled"`，
由 **dtbo overlay 打开**；而 overlay 用标签引用（`target = <&spi4>`）产生匿名
`__overlay__` 节点，所以**在 dtbo 里按节点名搜索是搜不到的**——别据此判断
「DT 里没有这个设备」。

---

## 6. 对现有参考代码的复用结论

| 模块 | 结论 |
|---|---|
| **TLMM 引脚控制** | ✅ **原样可用**。见下方推导。 |
| **触控传输层** | ⚠️ 参考用 `gpio_i2c.h`（TLMM 位翻转 I²C）。zeus 是 SPI，需新写 `gpio_spi.h`，但**沿用同一套函数指针式设计**。 |
| **触控协议层** | ❌ 参考是 Synaptics TouchComm（`syna_tcm.h`）。zeus 是 ST FTS，协议完全不同，必须重写。 |
| **显示** | ❌ 1125×2436 常数 → 1440×3200，hack 逻辑要重做。 |
| **GPU** | ✅ 同型号，Adreno 730 路径可复用，只需核对频率表。 |
| **WiFi** | ❌ **不可复用**。negroni 是 WCN685x 内联 + MHI；zeus 是 QCA6490 走 PCIe。总线层都不一样。 |
| **蓝牙** | ⚠️ 传输层形态相近（H4 over UART），但 negroni 的 UART 实例/引脚/上电时序全不同。 |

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

## 7. 触控驱动的落地

按上面的事实写的第一版驱动在 `build/zeus-xnu-ios26/patches/zeus-touch/`：
TLMM 引脚控制、位翻转 SPI 传输、FTS 协议解码、驱动主体、主机单元测试。
设计取舍、集成步骤、上机前必须确认的三件事都写在那个目录的 `README.md` 里。

已验证的部分：`tlmm.h` 的地址公式与参考实现等价（§5 推导）；
`gpio_spi.h` 的帧时序与 `fts_proto.h` 的解码有主机单元测试，
`gcc -std=c99 -Wall -Wextra -Werror` 全过。
未验证的部分：`zeus_touch.c` 只过了语法检查，没进 XNU 编译，没上机。

## 8. 尚未确定 / 需上机确认

1. **`HCR_EL2.APK/API`**：Gunyah 是否 trap EL1 写 PAC 密钥寄存器 —— 仍然只能上机证伪。
2. ~~FTS 的 FTI 变体~~（已从 GitHub `zeus-s-oss` 源码核实）：SPI 分支 `HW_REG_R=0xFB`、`HW_REG_W=0xFA`、`FIFO_CMD_READALL=0x87`、`DUMMY_FIFO=1`、`DUMMY_FRAMEBUFFER=1`、`ADDR_SIZE_HW_REG=4`、`SPI_CLOCK_FREQ=12000000`；`SALIXP` 芯片 ID `0x36 0x40`。
3. ~~`fts,x-max=19140 / y-max=21600`~~（Zizhan 的数值）：zeus 合并 FDT 为 `x-max=14400 / y-max=32000`，即 10× super-resolution 的 1440×3200 面板坐标。
4. **面板是 l1 还是 l2**（两个供应商，timing 可能不同）—— 需读面板 ID。
5. 备份尚未离机（`backup/partitions/` 还没复制到 U 盘/网盘）。
