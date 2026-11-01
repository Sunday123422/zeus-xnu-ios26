# WiFi / 蓝牙：可行性结论

> 这份文档的作用是**阻止继续投入**。硬件已经查清（见 `zeus-hardware.md` §5），
> 结论是这两项在本项目里做不成"能用"的状态，原因不在难度，而在天花板。

## 结论

| 项 | 结论 | 一句话理由 |
|---|---|---|
| **WiFi** | ❌ 不做 | 三层障碍叠在一起，第三层是死路：iOS 用户态没有面向第三方 WiFi 芯片的接口。 |
| **蓝牙传输** | ⚠️ 技术上无阻塞 | H4 over UART，我们已经有位翻转总线的手艺；但固件下载链路要完整实现。 |
| **蓝牙可用** | ❌ 不做 | 同样的天花板：`IOBluetoothFamily` 闭源，HCI 通了也没有"蓝牙开关能开"。 |

**不要**因为"再努力一点就行"而回头啃这两块。下面是拆解。

---

## 1. WiFi：三层障碍

### 第一层：PCIe 主机控制器

zeus 的 WiFi 芯片**没有 MMIO 直映射**，全部寄存器都在 PCIe BAR 后面。
要访问它，得先把 `qcom,pci-msm`（`/soc/qcom,pcie@1c00000`）跑起来：

| 要做的事 | 涉及 |
|---|---|
| PHY 初始化 / 链路训练 | `phy` 窗口 `0x01C06000`+0x2000，14 个时钟（`pcie_0_pipe_clk` 等） |
| PERST / 唤醒 | `perst-gpio` = GPIO 94，`wake-gpio` = GPIO 96 |
| 五路电压轨 | `gdsc-vdd`、`vreg-1p8` 1.8 V、`vreg-0p9` 0.9 V、`vreg-cx`、`vreg-mx` |
| 配置空间访问 | `dm_core` `0x60000000`+0xF1D、`elbi` `0x60000F20`、`iatu`、`conf` `0x60100000`+1 MiB |
| SMMU / SID | `qcom,smmu-sid-base = 0x1c00`，`iommu-map` |
| 复位 | `pcie_0_core_reset`、`pcie_0_phy_reset` |

XNU 里没有这些。Linux 的 `pci-msm` 驱动约 4000 行，且强依赖 clock framework /
regulator framework / genpd —— XNU 一个都没有对应物。这是**数人月**量级。

### 第二层：QCA6490 固件加载与控制通道

链路通了之后，芯片还是块砖。要：

1. 通过 **BHI**（Boot Host Interface）把固件泵进去；
2. 走 **QMI over PCIe** 做上电协商、下载 BDF（board data file）；
3. 再建立数据面 ring buffer。

而且唤醒字节、固件名、BDF 文件名都要从 runtime 取，不是常数。

> 顺带说明一个容易搞错的点：`/soc/qcom,cnss-qca6490@b0000000` 的 `reg` 配
> `reg-names = "smmu_iova_ipa"`，那是 **IPA 的 IOMMU 虚拟窗口**，不是芯片寄存器块。
> 别拿它当 WiFi 的 MMIO 基址去 ioremap —— 那个地址在物理上甚至可能不对应任何设备。

### 第三层：天花板

**iOS 的 WiFi 栈是 `IO80211Family`，Apple 闭源。** UniXNU 生态里没有它。
Apple 自家的 WiFi 驱动是 Apple-signed kext，也没有对外开放的"第三方 WiFi 芯片"
注册路径。

也就是说：即使前两层全做完，MAC 能收发帧，iOS 的"设置 → 无线局域网"仍然不会亮，
因为**没有任何一层软件接口能让它亮**。前两层的工作量换不来任何用户可见的结果。

这一层是决定性的。第一、二层不是"很难"，是"做完了也没用"。

---

## 2. 蓝牙：差一点，但也差在同一个地方

### 传输层：这一层是通的

| 项 | 值 |
|---|---|
| 传输 | `/soc/qcom,qup_uart@894000`，`qcom,msm-geni-serial-hs` |
| 基址 | `0x00894000` +0x4000 |
| 引脚 | GPIO 76 CTS / 77 RTS / 78 TX / 79 RX（function `qup20`） |
| 唤醒 | `qcom,wakeup-byte = 0xFD` |
| 中断 | GENI IRQ 587 + GPIO 79 |

协议是 **H4**（标准 UART HCI 分组），加 QCA 的 vendor 命令做 patch 下载。
我们已经练过位翻转 SPI，位翻转 UART 只会更简单（单向时钟由波特率定时器给）。

### 但固件链路要做完整

从 `bluetooth_a` 分区（FAT16，4 MiB）解出来的真实文件是：

| 文件 | 大小 | 作用 |
|---|---|---|
| `image/hpbtfw20.tlv` | 201,560 B | **H4 固件补丁本体**（TLV 格式，逐段下发） |
| `image/hpbtfw21.tlv` | 146,068 B | 新一代补丁 |
| `image/hpbtfw20.ver` | 33 B | 版本串 `BTFW.HSP.2.0.1-00252-HSP_PATCH-1` |
| `image/hpnv*.bXX` | 6.3 KB × ~110 | **NVM 变体，按 BD 地址/板型选一个** |

`HSP` 就对应 WCN685x / QCA6490 这一支，与 WiFi 侧 `qca6490` 模块互相印证。

要真正跑起来，需要实现：五路供电时序（`aon`/`dig` 0.966 V、`rfa1` 1.9–2.1 V、
`rfa2` 1.35 V、`asd` 2.8 V）→ XO_CLK（GPIO 204）→ `sw_ctrl`（GPIO 82）握手 →
`bt_en`（GPIO 81）→ 等芯片吐 H4 event → 下发 200 KB patch → 选并下发 NVM →
进入正常 HCI 模式。任何一步顺序错，芯片就静默不响应。

### 天花板还是同一个

`IOBluetoothFamily` 同样闭源。HCI 链路通了，iOS 也不会有蓝牙。

**唯一有点意思的例外**：HCI 在 BSD 层是标准分组格式，理论上可以在 XNU 上挂一个
自制的 `bthci` 字符设备，把 HCI 流量导到用户态看。这能换来的结果是
"能 dump 到 HCI 事件"，**不是"蓝牙能用"**。投入产出比很差，除非目的就是研究芯片。

---

## 3. 那"修复 wifi 等驱动"实际做了什么

不是写驱动，而是把这件事**变成可核验的结论**，并从工程上把坑封住：

1. **硬件事实表**：`zeus-hardware.md` §5，PCIe 六个窗口、供电轨、
   引脚、保留内存、LPC 全部带 `[DT]` 出处。
2. **机械校验**：`scripts/check-mmio.py` 把我们代码里手抄的 16 个物理基址
   逐个对 DT 的 `reg` 核验，全部 FOUND，0 项需要关注。
3. **固件实证**：`scripts/extract-fwfat.py` 解出 113 个文件，把
   "芯片要什么固件"从猜测变成事实。
4. **避让清单**（见下）。

### 避让清单：这些资源谁都不许碰

写 SPDX 驱动时最容易犯的错是"顺手把某个引脚也配了"或者"mmap 了一大片"。
以下必须避开：

| 资源 | 范围 | 归属 |
|---|---|---|
| GPIO 76–79 | BT UART |
| GPIO 80 | `wlan-en` |
| GPIO 81 | `bt-reset` / `bt_en` |
| GPIO 82 | `bt-sw-ctrl` |
| GPIO 94 / 96 | PCIe PERST / WAKE |
| GPIO 204 | XO_CLK |
| `0x01C00000`–`0x01C08000` | PCIe0 parf + phy |
| `0x60000000`–`0x64000000` | PCIe0 dm_core / elbi / iatu / conf + I/O + MEM32 |
| `0x00894000` | BT UART SE20 |
| `0x001C0000` 附近 | 同上 PCIe（注意别和 `0x990000` 混） |

触控用的 GPIO 16–21 与之完全不重叠，所以现有的 `zeus_touch` 没有冲突。

### 一个必须记住的保留内存陷阱

`cnss_wlan_region` 是 32 MiB 的 `shared-dma-pool` + `reusable`，
且 `alloc-ranges = <0 0 0 0xffffffff>` —— **物理基址是运行时才分配的**。
任何手写内存映射都不能假设它在哪里，正确做法是把它整个排除在"可用 RAM"之外，
或者从 DT 动态读。

---

## 4. 如果将来真要碰，顺序是什么

只在"目的是研究，不是要功能"时才做。顺序不能颠倒：

1. 先让 PCIe0 能读到一个 vendor/device ID —— 能读到就证明 PHY 训练和配置空间都通了。
   这是**唯一的早期里程碑**，做不到就没有后续。
2. 再看 `lspci` 等价的 BAR 空间里能不能读出 QCA 的 chip ID。
3. 才谈 BHI 固件下载。
4. 蓝牙那条线可以并行，因为不依赖 PCIe —— 但也就到 "HCI 能收发包" 为止。

第 1 步如果上机试都不通，后面全部不用谈。
