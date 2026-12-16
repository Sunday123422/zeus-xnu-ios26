# Device facts — zeus (Xiaomi 12 Pro)

> 状态：**已实测**（2026-11-01，KernelSU root，HyperOS 4.0 / Android 17）
> 原始文件：`device/`、`backup/partitions/`。本表是 Phase 2/3 参数的唯一来源。

## 身份

| 项 | 值 |
|---|---|
| 型号 | `2201122C` |
| 代号 | **`zeus`** |
| SoC | **`SM8450`**（QTI） |
| 平台 | **`taro`**（boot 层）/ **`WAIPIO`**（UEFI 层） |
| 构建 | `CP2A.260605.016` / `OS4.0.0.9.XPCCNXM`（HyperOS 4.0，Android 17） |
| 内核 | `5.10.237-android12-9-g742c8c529c4b` |
| 槽位 | `_a`（当前） |
| verifiedboot | `orange` |
| flash.locked | `0`（已解锁） |
| vbmeta.state | `unlocked` |
| veritymode | `enforcing` |

## CPU

| 项 | 值 |
|---|---|
| 核心 | 8×（4×A510 + 3×A710 + 1×Cortex-X2） |
| features | `fp asimd ... flagm sb ` **`paca pacg`** ` dcpodp flagm2 frint i8mm ` **`bti`** |
| PAC / BTI | ✅ **全部具备 → arm64e iOS 26 可原生运行** |

> 这是整个项目的关键前提。骁龙 888 没有 PAC，必须剥离共享缓存里 2960 万个指针签名；
> SM8450 不需要，直接走 arm64e。

## 内存（实测 `/proc/iomem`）

| Bank | Base | Size |
|---|---|---|
| 低地址（多段碎片） | `0x80640000` … `0xf4600000` | — |
| 高 bank 1 | `0x800000000` | `0x039A00000`（919 MiB） |
| 高 bank 2 | **`0x840000000`** | **`0x140000000`（5 GiB）** |

- `MemTotal` = 7,359,580 kB ≈ **7.02 GiB → 8 GB 版本**
- 高 bank 2 与一加 10 Pro（8GB 版）**完全一致**：`0x840000000 + 5 GiB`

> **规划**：iOS 16（16K 页）用 `mkadt.py --dram 840000000:C0000000`（3 GiB），
> 落在 5 GiB 区间内。Mu 的 "Kernel RAM" 默认 `0x840000000+0x140000000` 也正好落在里面。
> **不需要改 MemoryMapLib** —— 参考实现踩过的那个坑，我们恰好躲开了。

## 存储

| 项 | 值 |
|---|---|
| 类型 | UFS，6 个 LUN（`sda` … `sdf`） |
| 分区总数 | **143** |
| `userdata` | `sda38` |
| `super` | `sda28` |
| `persist` | `sda21`（另有 `persistbak` `sda22`） |
| `modemst1/2` | `sdf3` / `sdf4` |
| `fsg` / `fsc` | `sdf5` / `sdf6` |

## 引导链（关键）

| 分区 | 设备节点 | 大小 | 说明 |
|---|---|---|---|
| **`uefi_a`** | `sde1` | 5,242,880 (5 MiB) | **UEFI 固件本体，ELF64 AArch64** ← Phase 2 原料 |
| `uefi_b` | `sde30` | 同上 | |
| `xbl_a` / `xbl_b` | `sdb1` / `sdc1` | 8 MiB | 引导链根，**只读不写** |
| `xbl_config_a` | `sdb2` | 512 KiB | |
| `abl_a` / `abl_b` | `sde11` / `sde40` | 8 MiB | **只读不写** |
| `uefisecapp_a` | `sde19` | 2 MiB | **只读不写** |
| `uefivarstore` | `sde68` | — | |
| `boot_a` | `sde14` | — | 可写（有备份） |
| `dtbo_a` | `sde18` | — | 可写（有备份） |
| `vbmeta_a` | `sde17` | — | 可写（有备份） |
| `vendor_boot_a` | `sde25` | — | 可写（有备份） |
| `vm-bootsys_a` | `sde22` | — | Gunyah 虚拟机引导 |

### XBL / UEFI 版本（决定 Phase 2 难度）

```
BOOT.MXF.2.0-01018.3-WAIPIO-1
Build/WaipioLAA/Core/RELEASE_CLANG120LINUX/
```

| 对比项 | zeus（实测） | negroni 参考 |
|---|---|---|
| 分支 | `BOOT.MXF.2.0` | `BOOT.MXF.2.0` |
| 构建号 | **`01018.3`** | `00925.2` |
| 平台 | `WAIPIO` | `WAIPIO` |
| 构建配置 | `WaipioLAA/RELEASE_CLANG120LINUX` | 同 |

> **结论：同平台、同分支、构建号不同。**
> Mu 的 DXE 二进制补丁点是按构建号硬编码的，所以 `portpatch2.py` 的锚点**不能直接套用**，
> 需要在 zeus 的 DXE 里重新定位。但有 negroni 做对照，是可 diff、可定位的工作，不是重新逆向。

## 显示 / 输入

| 项 | 值 |
|---|---|
| 物理分辨率 | **1440×3200**（当前被覆盖为 1080×2400） |
| 密度 | 物理 560 / 覆盖 420 |
| 面板 | **Visionox AMOLED**（dtbo 内见 `visionox_amoled_video`、`visionox_r66451_fhd_plus_*` 多套配置，实际激活项待 DT 确认） |
| 显示框架 | Xiaomi `mi_disp` + `msm_drm` + `dsi_display` |
| 触控 IC | **STMicroelectronics FingerTipS (FTS)，走 SPI**，驱动 `fts_touch_spi`（主触控固件 `st_fts_l2.ftb`） |
| 触控 DT 节点 | 合并 FDT `/soc/spi@990000/fts@0`（`compatible = "st,spi"`，`fragment@31`；dtbo 条目 35–37「Zeus」） |

> **更正（2026-12-17）**：此前据模块列表 `focaltech_fts` 误判为 FocalTech/`focaltech@0`；本机合并 FDT `work/zeus.fdt` 与 [zeus-hardware.md](zeus-hardware.md) §2 证实为 ST FTS（`st,spi`），无 `focaltech@0`/`trusted-touch` 节点。

> ⚠️ **与一加 10 Pro 的实质差异**：negroni 是 Synaptics S3908 走 **I²C**。
> zeus 是 FocalTech 走 **SPI**。触控驱动必须重写或移植，不能照抄。
> 另外 FocalTech 的 `trusted-touch` 意味着它跑在 TEE 里，需要额外处理。

## 备份状态（Gate 1）

`backup/partitions/`，23 个分区 + uefi_a/uefi_b，共约 85 MiB，已生成 SHA256SUMS。

- [x] `persist` / `modemst1` / `modemst2` / `fsg` / `fsc`
- [x] `boot_a` / `boot_b` / `dtbo_a` / `dtbo_b` / `vbmeta_a` / `vbmeta_b` / `vbmeta_system_a`
- [x] `vendor_boot_a` / `abl_a` / `abl_b` / `xbl_a` / `xbl_b` / `xbl_config_a` / `uefisecapp_a/b`
- [x] `uefi_a` / `uefi_b`（Phase 2 原料）
- [x] GPT（`gpt-sda.img.gz`）
- [ ] **复制到离机位置（U 盘 / 网盘）← 待办，务必做**
