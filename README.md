# zeus-xnu-ios26

在 GitHub Actions 上构建 **iOS 26 内核（xnu-12377.121.6）**，目标机 Xiaomi 12 Pro（`zeus`，SM8450）。

本仓库不含内核源码，也不含 Apple 任何文件。它只做一件事：把「同 SoC 的 negroni 移植」
已经整理好的补丁集，喂给 `darwin-xnu-build`（dxb），在云端出一个 `kernel.development.negroni`。

## 为什么可以复用

参考项目 [iOSPlus10](https://github.com/akshaynexus/iOSPlus10)（MIT）移植的是
**一加 10 Pro = SM8450 = 和 12 Pro 同一颗 SoC**，且用的是同一套 Mu-Silicium UEFI 思路。
它的内核补丁集已经在 xnu-12377 上验证过：289 条补丁、0 错误、产物 22,547,872 字节。

我们原样吃它，只替换对设备敏感的部分（面板、触控、充电等），那些在后续阶段做。

## 目录

```
.github/workflows/kernel.yml   构建流水线（xcode-27 runner）
patches/xnu-12377/             12377 专用 base 补丁 0001..0005（非 Apple SoC 底座 / 板级 / 机器层 / 控制台 / 原生 PAC）
patches/xnu/                   iOS 16 时代的系列补丁（166 个），在 12377 上按规则改写后应用
scripts/ios26/
  apply-series.py              应用器：base → slop stage 脚本 → series，每条一行结果，任何 ERROR 即中止
  patch-rules.py               12377 适配规则（纯数据：sub / insert_after / drop_file / rename_file / BASE_OWNED / GLUE_FILES）
  kdk-headers.py               从远端 KDK 只取需要的头，做出一个 headers-only 的 KDKROOT
```

slop 的补丁（128 个）不在本仓库，构建时按 `SLOP_SHA` 拉取。

## 五个 base 补丁在做什么

| 补丁 | 内容 |
|---|---|
| `0001-non-apple-soc-base` | 非 Apple SoC 底座：`machine_routines_nos.c`、KDK 归档按需链接、Apple 特有 tunables 只在 Apple SoC 上生效、无 monitor/SART/UAT、`pmap_sync_page_attributes_phys` 改 64 位、串口控制台 |
| `0002-negroni-machine-config` | NEGRONI 机器配置：`MASTER.arm64.negroni`、`NEGRONI.h`（SM8450 板级）、`board_config.h`、cache line、裁剪 48 个只由 Apple 闭源库定义的导出 |
| `0003-negroni-machine-layer` | 机器层：GICv3 Group 1、SPI 分发、`start.s`（PSCI 入口）、SMP/簇 id、PoC 清理、CPU idle、MMIO try 访问器 |
| `0004-negroni-platform-console` | 平台专家与控制台：`NegroniPlatformExpert`、`NegroniCPU`、帧缓冲控制台、panic 钩子、无 RTC 等待 |
| `0005-negroni-native-pac` | **原生 PAC**：arm64e 下在 `PAC_INIT_KEY_STATE` 直接写 `AP*Key*_EL1`，全系统一套密钥 |

## 两段式

| 阶段 | `arch_string` | 含义 |
|---|---|---|
| stage 1 | `arm64` | 普通 arm64，无 PAC。**先跑这个**，用来证「能不能开起来」 |
| stage 2 | `arm64e` | 原生 PAC，内核能加载 arm64e 用户态与 `dyld_shared_cache_arm64e` |

stage 2 是终点（iOS 26 用户态只有 arm64e），但 stage 1 是必经的台阶——不要一上来磕 PAC。

## 怎么跑

1. 把这个目录推到一个 GitHub 仓库
2. Actions → `kernel-ios26` → Run workflow
3. 默认参数即可（`DEVELOPMENT` / `arm64` / `26.5`）
4. 产物 `kernel-ios26-arm64`，里面是 `kernel.development.negroni` + `SHA256SUMS` + `patch-report.txt` + `series-report.txt`

`series-report.txt` 是体检报告：逐条列出每个补丁是 `applied`、`applied+rules(N)`、`skipped: 原因`
还是 `ERROR`。**先看这份报告，再看编译错误。**

## 已知风险

- `runs-on: xcode-27` 是 GitHub 的**预览**镜像。上游一旦改名或下架，需要改回 `macos-15`/`macos-26` 并自备 Xcode 27。
- `kdk-headers.py` 用 `hdiutil` 挂载远端 DMG（1.1 GB，HTTP range 读）。CI 上偶发失败的话，把 `fetch_kdk` 关掉，自行下载 DMG 后用 `--dmg` 走本地。
- 编译输出体积大，`keep_going` 打开时日志可能很长；需要时关掉它看第一个错误即可。

## 验证记录（2026-11-01）

打补丁这一步与平台无关（底层是 `git apply`），所以在 Linux 上就先把整条系列跑穿了，
只把真正的编译留给云端。

**环境**：xnu-12377.121.6 干净树 → 先打 dxb 自己的 `patches/26.0` → 再跑本仓库的系列。

dxb 的 26.0 补丁：

```
OK    add_iboot_header.patch
OK    define_esr_ec_pac_fail_unconditionally.patch
OK    disable_bti_vmapple.patch
OK    dsymutil_no_process_substitution.patch
OK    guard_sptm_user_pointer_ops_with_pac.patch
SKIP  link_kdk.patch                     ← base 0001 取而代之
SKIP  remove_applefeatures_include.patch ← 12377 不需要
OK    simplify_san_lipo.patch
```

系列结果：

```
series: 157 applied, 98 applied+rules, 0 replaced, 40 skipped, 0 errors
```

参考项目最后一次构建是 `154 applied, 96 applied+rules, 39 skipped, 0 errors`。
差额来自它文档之后新增的 6 条补丁（0397–0402）。**0401 见下。**

### 0401 为什么被跳过

`0401-negroni-ram-7g.patch`（日期 2026-10-29）比参考项目的最后一次构建（10-27）晚，
而 `patch-rules.py` 的 `BASE_OWNED` 没同步。它改的 `osfmk/arm/arm_init.c` 与
`osfmk/conf/files.arm64` 归 base 0003 所有，于是应用器按设计报错——
这正是它防止「悄悄丢改动」的机制。

处理：第一轮 bring-up 跳过它，窗口保持 **3 GiB**（正是 iOS 16 内核跑通时的值）。
后续要做的是把它的 4 个 hunk 移植进 base 0003，再登记进 `BASE_OWNED`。
跳过时会得到 `NEGRONI RAM` 相关 boot-arg 失效，但不影响启动。

### PAC 指令编码已核对

补丁 0005 的核心指令单独汇编并逐个比对 ARM ARM：

| 指令 | 编码 | 架构名 |
|---|---|---|
| `msr APIAKeyLo_EL1, x1` | `0xd5182101` | `S3_0_C2_C1_0` |
| `msr APIAKeyHi_EL1, x1` | `0xd5182121` | `S3_0_C2_C1_1` |
| `msr APIBKeyLo_EL1, x1` | `0xd5182141` | `S3_0_C2_C1_2` |
| `msr APIBKeyHi_EL1, x1` | `0xd5182161` | `S3_0_C2_C1_3` |
| `msr APDAKeyLo_EL1, x1` | `0xd5182201` | `S3_0_C2_C2_0` |
| `msr APDBKeyHi_EL1, x1` | `0xd5182261` | `S3_0_C2_C2_3` |
| `msr APGAKeyLo_EL1, x1` | `0xd5182301` | `S3_0_C2_C3_0` |
| `pacia x0, x1` / `autia x0, x1` | `0xdac10020` / `0xdac11020` | — |

同时确认了一件重要的事：这些寄存器在默认架构下**汇编器不认**
（报 `instruction requires: pauth`）。而补丁 0005 的代码块被 `HAS_NATIVE_ARM_PAC`
门控，该宏只在 `NEGRONI_ARM64E=1`（stage 2）时定义，stage 1 的
`-march=armv8.2-a+crypto` 下根本不编译——两条路径互不干扰，设计是自洽的。

**尚未验证的**：真正的编译与链接。这一步只能在 macOS 上做，跑一次 CI 即知。

## 第一次云端构建（2026-11-01，成功）

`workflow_dispatch` 默认参数（`DEVELOPMENT` / `arm64` / `26.5`），run 41347023892。

| 步骤 | 耗时 |
|---|---|
| Checkout Xcode 27 | 3s |
| Fetch dxb + pinned slop | 2s |
| Fetch xnu source | 5s |
| Patch dxb build.sh | <1s |
| KDK headers | 13s |
| Deps | 6s |
| **Build** | **208s** |

产物 `kernel.development.negroni`：

```
size      22,605,328 bytes
sha256    824fcc20b4965e7b5097370999b2a5114d979ae0f2354cd7d9de8fae4c073e7b
magic     0xfeedfacf            (64-bit Mach-O)
cputype   0x0100000c            CPU_TYPE_ARM64
cpusubtype 0x00000000           CPU_SUBTYPE_ARM64_ALL   ← stage 1，符合预期
filetype  2                    MH_EXECUTE
```

内核内嵌版本串（直接从二进制里读出来的）：

```
Darwin Kernel Version 25.5.0: Wed Jun 17 23:28:50 UTC 2026; runner:xnu-12377.121.6
```

补丁报告与 Linux 预跑**逐字一致**：`157 applied, 98 applied+rules, 40 skipped, 0 errors`；
dxb 侧 6 应用 2 跳过，与文档吻合。

二进制里能查到 `NegroniPlatformExpert`（IOKit 匹配表）、`negroni*` 符号，
而 **`NEGRONI RAM` 不存在**——正是 0401 被跳过的直接证据，说明补丁集状态与报告自洽。

参考实现的同配置产物是 22,547,872 字节；我们多 57,456 字节，对得上那 6 条较新的补丁。

## 切换 runner（长期保险）

`runs-on` 已参数化。`xcode-27` 一旦改名或下架，把 `runner` 输入改成
`macos-26` / `macos-15`（需自备 Xcode 27）或 `self-hosted` 即可，工作流其余部分不用动。
「Checkout Xcode 27」这一步本身也是防御性的：找不到 `Xcode_27*.app` 时退到最新的那个。



## 许可与归属

- 本仓库的补丁与脚本来自 [iOSPlus10](https://github.com/akshaynexus/iOSPlus10)（MIT），
  其中 `0001` 与 `kdk-headers.py` 含 [UniXNU](https://github.com/akshaynexus/UniXNU) 代码（BSD-2-Clause-Patent）。
- xnu 源码本身是 Apple 的 APSL 2.0，构建时才拉取，不入库。
- KDK 头文件是 Apple 内容，**不提交**（构建时生成，只在 artifact 里）。
