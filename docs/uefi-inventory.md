# zeus UEFI 拆解结果（Phase 2）

> 数据来源：`backup/partitions/uefi_a.img`（5 MiB，`BOOT.MXF.2.0-01018.3-WAIPIO-1`）
> 全部由 `dd` 只读导出，未写回设备。

## 一、镜像结构

`uefi_a` 是 **ELF64** 包着一个 Qualcomm Firmware Volume：

```
ELF Header
  PT_LOAD  off=0x001000  vaddr=0xa7000000  filesz=0x2a0000
    FV (FFS2)  off=0x1000  len=0x2a0000  hdr=72
      FILE 9E21FD93-9C72-4C15-8C4B-E77F1DB2D792   (FV_IMAGE 容器)
        SECTION GUIDED EE4E5898-3914-4259-9D6E-DC7BD79403CF  (LZMA)
          FV  →  94 个 FFS 模块
```

两个易踩的坑：

1. **`FileSystemGuid` 在 FV 头部偏移 +16**，不是 +0（前 16 字节是 ZeroVector）。
2. Qualcomm 量产时把 `ZeroVector` 改写成构建 ID（本机是 `2e380014`），**破坏了 FV 自带的
   16 位校验和**，所以 `cksum != 0` 是正常的，不能用它做校验。

## 二、DXE 模块清单

94 个 PE32+ 模块，全部按 GUID 落盘到 `out/uefi/modules/<GUID>/pe32.efi`。

模块内部**没有 UI 名段**（Qualcomm 剥掉了），名字只能靠 `FILE_GUID` 反查 INF。
反查结果：**94 / 94 全部命中**，见 `out/uefi/guid-names.json`。

关键驱动：

| 类别 | 驱动 |
|---|---|
| 显示 | `DisplayDxe`、`CPRDxe`、`DALSYSDxe`、`DDRInfoDxe` |
| 存储 | `UFSDxe`、`SdccDxe`、`Fat`、`PartitionDxe`、`DiskIoDxe` |
| USB | `UsbConfigDxe`、`UsbMsdDxe`、`UsbfnDwc3Dxe`、`XhciDxe`、`UsbInitDxe` |
| 电源 | `PmicDxeLa`、`SPMIDxe`、`RpmhDxe`、`VcsDxe`、`QcomChargerDxeLA` |
| 时钟/总线 | `ClockDxe`、`TLMMDxe`、`I2CDxe`、`SPIDxe`、`GpiDxe` |
| 安全 | `TzDxeLA`、`ScmDxeLA`、`ShmBridgeDxeLA`、`VerifiedBootDxe` |
| 引导 | `QcomBds`、`QcomWDogDxe`、`FvUtilsDxe` |

## 三、与 ingres（Redmi K50 电竞版）的对比 —— 决定性结论

`ingres` 是 Project Silicium 已支持的 **Xiaomi / SM8450 / Waipio** 机型。

| 项 | 结果 |
|---|---|
| GUID 匹配 | **94 / 94** |
| 二进制**逐字节相同** | **90 / 94** |
| 不同的 | 4 个，全部与硬件绑定 |

不同的 4 个（同名同大小，内容不同）：

| 驱动 | 原因 |
|---|---|
| `DisplayDxe` | 面板配置（zeus 1440×3200 LTPO vs ingres 1080×2400） |
| `ProjectInfoDxe` | 机型 ID / 项目代号 |
| `PmicDxeLa` | PMIC 配置 |
| `ExLEDDxe` | LED 配置 |

**结论：这不是"从三星 r0q 移植"，而是"同厂同 SoC 换 4 个驱动"。**
难度和风险都比原计划低一个数量级，而且 ingres 的 `.patch.efi` 变体可以直接套用
（因为 90 个二进制完全一致，补丁字节偏移必然相同）。

## 四、面板配置

从 LZMA 解压后的 FV 里共提取 **41 份面板 XML**（`out/uefi/panels/`）。
XML 没有根节点，是片段，按 `<?xml version=` 切分。

zeus 用的两份（dtbo 里 `qcom,mdss_dsi_l1_38_0c_0a_dsc_cmd` / `l2_...` 都在，
运行时按 panel ID 选一）：

| Panel | 分辨率 | FILE GUID | 参考实现的文件名 |
|---|---|---|---|
| L2 38 0c 0a LTPO Cmd | 1440×3200 | `1DAAE311-3216-4A2F-BB8E-F571356FCFF7` | `Panel_L2_38_0c_0a_ltpo_dsc_cmd.xml` |
| L1 38 0c 0a LTPO Cmd | 1440×3200 | `1DEAE31F-3216-4A2F-BC8E-F571356FCFF9` | `Panel_L1_38_0c_0a_ltpo_dsc_cmd.xml` |

**GUID 与 iOSPlus10 的 `RAW.inc` 完全一致** —— 说明 Silicium 用的就是同一套面板文件命名，
zeusPkg 的 RAW.inc 可以直接照抄这两条。

## 五、移植方案（已落地）

`zeusPkg` 由 `ingresPkg` 派生，全部由 `scripts/gen_zeus_pkg.py` 生成，可重跑复现。

### 生成物

| 位置 | 内容 |
|---|---|
| `Platforms/Xiaomi/zeusPkg/` | `zeus.dsc` / `zeus.fdf` / `DeviceBuild.py` / `Include/*.inc` / `Library/*` |
| `Binaries/zeus/` | 94 INF + 94 EFI + 73 depex + 48 RawFiles |
| `Silicium-ACPI/Platforms/Xiaomi/zeus/` | AcpiTables.inf + SSDT |
| `Resources/Configs/zeus.toml` | FD 基址 `0xA7100000` / 大小 `0x300000` |

### 94 个模块的处理方式

| 处理 | 数量 | 说明 |
|---|---|---|
| 直接复用参考 | 84 | 二进制逐字节相同，直接拷 |
| 套用参考的现成补丁 | 6 | `ClockDxe` `SPMIDxe` `TzDxeLA` `UFSDxe` `UsbConfigDxe` `ButtonsDxe` |
| zeus 专有 + 自己打补丁 | 2 | `DisplayDxe`(17 处) `PmicDxeLa`(3 处) |
| zeus 专有不打补丁 | 2 | `ProjectInfoDxe` `ExLEDDxe` |

补丁的施加方式：拿参考的 `X.efi` 与 `X.patched.efi` 做逐字节 diff，得到
`(偏移, 原字节, 新字节)`；**在写入 zeus 的二进制之前，先校验该偏移处的原字节与参考完全一致**，
不一致就整体拒绝并在日志里报出。这是「按上下文校验后搬字节」，不是盲目覆盖。

两个 zeus 专有驱动的补丁站点全部校验通过（17 处 + 3 处，无一例外）。

### 面板

`RAW.inc` 里 44 条面板引用中，40 条被替换成**从本机固件原样取出**的内容，
4 条（本机固件里没有同名文件的）沿用参考，0 缺失。

L1 / L2 两份 1440×3200 LTPO 配置的 DSI 初始化序列**逐字节相同**，只有描述行不同——
说明是两个供应商的同参数面板，不是配置抄错。FFS 文件头里自带
`Panel_L2_38_0c_0a_ltpo_dsc_cmd.xml` 这样的文件名，交叉验证了 GUID↔文件名映射。

### 待办

- 编译产出 `Mu-zeus.img`（Android boot image，含 BootShim + UEFI payload）
- `MemoryMapLib` 的 Kernel RAM 窗口对齐留到 Phase 3 —— Gate 2 只要 UEFI 起来，不加载内核

