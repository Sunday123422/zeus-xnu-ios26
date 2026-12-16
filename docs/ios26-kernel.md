# iOS 26 内核路线（xnu-12377.121.6）

> 2026-11-01 决定：跳过 iOS 16，直接做 iOS 26。
> 标记：**[V]** 已验证（有命令输出/文件/构建日志）/ **[I]** 推断 / **[U]** 未知。
>
> 本文在读完同 SoC 参考实现（`external/iOSPlus10`，一加 10 Pro / SM8450，
> MIT 许可）的源码与补丁后重写。**上一版有两处判断是错的，已在文中标注更正。**

---

## 一、结论先行

同 SoC 参考项目已经把这条路走到「iOS 26 内核**编译链接成功**」：

| 项 | 值 | 标记 |
|---|---|---|
| 源码 | `xnu-12377.121.6` | [V] |
| 补丁集 | 289 个（154 原样 + 96 带规则 + 39 跳过 + 0 错误） | [V] |
| 产物（stage 1, arm64） | `kernel.development.negroni`，22,547,872 字节 | [V] |
| 版本串 | `Darwin Kernel Version 25.5.0 ... xnu-12377.121.6` | [V] |
| 产物（stage 2, arm64e） | 22,274,768 字节（仅 base 补丁，未带全套） | [V] |
| **真机运行** | **从未上机** | [V] |

也就是说：**编译层面已经不是问题，卡点在「第一次上机」。**

## 二、更正一：PAC 不是最大拦路虎

上一版把 PAC 密钥列为「核心障碍」。实测读码后要下调它的权重。

### 事实 [V]

`APIAKeyLo_EL1` 这类寄存器名在**整套 XNU 源码里一次都没出现**。
原因在 `osfmk/arm64/cswitch.s`：

```c
#define CSWITCH_ROP_KEYS	(HAS_APPLE_PAC && HAS_PARAVIRTUALIZED_PAC)
#define CSWITCH_JOP_KEYS	(HAS_APPLE_PAC && HAS_PARAVIRTUALIZED_PAC)
```

**真机上 XNU 根本不做按进程切换 PAC 密钥。** 那套代码在 `HAS_PARAVIRTUALIZED_PAC=0`
时全被编译掉。真机的密钥由 iBoot 写入，XNU 从不碰。

所以整个 PAC 依赖收敛在 `osfmk/arm64/pac_asm.h` 的 **3 个宏**里：

| 宏 | para 路径 | 非 para 路径 |
|---|---|---|
| `SET_JOP_KEY_REGISTERS` | `hvc` + `VMAPPLE_PAC_SET_EL0_DIVERSIFIER` | 空 |
| `SET_ROP_KEY_REGISTERS` | `hvc` + `VMAPPLE_PAC_SET_B_KEYS` | 空 |
| `PAC_INIT_KEY_STATE` | `hvc` + `VMAPPLE_PAC_SET_INITIAL_STATE` | 空 ← **只有这里要补** |

非 para 路径下前两个宏本来就是空的，唯一缺的是「开机时把密钥写进去」。
`PAC_INIT_KEY_STATE` 在 `start.s:747` 被调用**一次**，位置在开 MMU 之前，
签名是 `tmp=x0, tmp2=x1`——改造点非常干净。

全库 `hvc` 指令共 8 处，分布 [V]：

```
pac_asm.h × 3                  ← 上表三个宏
machine_routines_asm.s × 2     ← ml_enable/disable_user_jop_key，由 HAS_PARAVIRTUALIZED_PAC 门控
machine_routines_apple.c × 1   ← vmapple_pac_get_default_keys
arm64_hypercall.c × 2          ← 整个文件在 #if APPLEVIRTUALPLATFORM 内，且无人调用
```

### 参考实现的做法（`patches/xnu-12377/0005-negroni-native-pac.patch`）[V]

在 `PAC_INIT_KEY_STATE` 里加一个 `#elif HAS_NATIVE_ARM_PAC` 分支：

- 启动核用 `mrs CNTVCT_EL0` 取种子，异或常数、`orr #1` 保证非零，存进 `negroni_pac_seed`
- 存取时 **MMU 和 D-cache 都还没开**，所以是物理地址；用 `dc ivac` / `dc cvac` 维护
- 五个密钥各用「种子 × 一个奇常数」派生，高位用 `ror` 得到，凑满 128 bit
- 依次写 `APIA/APIB/APDA/APDB/APGA Key{Lo,Hi}_EL1`
- 从核（secondary）在同样位置读回同一个种子 → **所有核密钥一致**
- 最后 `isb sy`

全系统共用一套密钥（EL0 = EL1），不做进程隔离。参考实现明确写这是第一阶段策略。

**`HAS_APPLE_PAC` 怎么来的** [V]：`apple_arm64_common.h` 的判据是
`defined(CPU_HAS_APPLE_PAC) && defined(__arm64e__)`；而 `__arm64e__` 由
编译器 `-arch arm64e` 自动定义。所以板级配置里只要给 `CPU_HAS_APPLE_PAC 1`，
用 arm64e 编译时 PAC 路径就真参与编译，`SCTLR_EL1_DEFAULT` 也会带上
`EnIA/EnIB/EnDA/EnDB`。

### 真正的未知 [U]

不是「怎么写密钥」，而是**骁龙会不会拦住**：

- `HCR_EL2.APK` —— EL2 是否 trap EL1 对 `AP*Key*_EL1` 的写入
- `HCR_EL2.API` —— EL2 是否 trap PAC 指令本身

两个位默认都是 0（不 trap）。旁证：Android 在 SM8450 上 `/proc/cpuinfo`
有 `paca pacg`，且 Android 内核在 EL1 直接写这些寄存器 [I]。

**这是唯一一个必须靠上机证伪的点。**

## 三、更正二：A13 与 A14 是两件事

上一版说「必须用 A13 机型的 IPSW」，说法不精确。要分成内核和用户态两层：

### 内核层 [V]

`xnu-12377.121.6` 的板级配置只到 A14 起：

```
SUPPORTED: T8101(A14) T8103 T6000 T6020 T8112 T6030 T6031
           T6041 T6050 T8122 T8132 T8142 VMAPPLE
不存在:   T8030(A13)  T8020(A12)
```

所以**不可能**用 Apple 的 A13 板配置。但这不重要——我们本来就要写自己的
板级配置（Qualcomm 平台），A13/A14 的板配置一个都用不上。

### 用户态层 [V]

参考实现选的 donor 是 **`iPhone12,3`（iPhone 11 Pro，A13），iOS 26.5.2 / 23F84**。
这是合理的：iOS 26 支持 A13，其 arm64e 用户态二进制在任何具备 PAC 的
ARMv9 核上都能跑；机型身份靠内核补丁 `0059-negroni-iphone-identity` 伪装。

`dyld_shared_cache_arm64e` 是 slide info v5，**要求 arm64e 内核**才能正确
rebase 认证指针 [V]——这是「stage 2 必须做」的技术原因，不是可选项。

## 四、板级配置：不要改造 VMAPPLE

上一版计划「以 VMAPPLE 为底适配」。实测参考实现走的是另一条更干净的路。

`NEGRONI.h`（87 行）把 SM8450 当成**通用 ARM 平台**，类似树莓派 BCM2837：

- **不** include `apple_arm64_common.h`
- **不**定义 `APPLE_ARM64_ARCH_FAMILY` → Apple 的私有系统寄存器全部不碰
- 自己定义 `ARM_ARCH_TIMER`、`__ARM_ARCH__ 8`、`__ARM_VMSA__ 8`、
  `__ARM_VFP__ 4`、`__ARM_COHERENT_CACHE__`、`__ARM_DEBUG__ 7`、
  `__ARM_V8_CRYPTO_EXTENSIONS__`、`__ARM_PAN_AVAILABLE__`、`__ARM_16K_PG__`

好处：`APPLEVIRTUALPLATFORM`、`HAS_PARAVIRTUALIZED_PAC`、
`HAS_PARAVIRTUALIZED_CTRR`、`HAS_ARM_FEAT_SME/SME2/PAN3` **一个都不用定义**，
不用「先打开再关掉」。

### 只有踩过坑才知道的四条 [V]

| 项 | 值 | 为什么 |
|---|---|---|
| `MAX_CPU_CLUSTERS` | **1**（不是 3） | 8 核当同构单簇，不做 AMP 簇划分 |
| `MAX_CPUS` | 8 | |
| `MAX_L2_CLINE` | 6（VMAPPLE 是 7） | |
| 虚拟定时器 INTID | **19** | 高通把架构定时器 PPI 编成 1/2/3/0，不是 ARM 标准的 13/14/11/10 → CNYTV = 16+3 = 19 |
| `ICC_CTLR_EOIMODE` | **0x2** | GIC 两个安全态，Group 0 归 TrustZone，所有中断（含定时器）走 Group 1 / `sleh_irq()` |
| `NEGRONI_IPI_SGI` | 1 | 核间中断用的 SGI |
| `CORE_NCTRS` | 8 | 占位，KPC 不开 |

### 构建参数要分两段

```make
# stage 1（默认）：普通 arm64，无 PAC
MACHINE_FLAGS_ARM64_NEGRONI = -DARM64_BOARD_CONFIG_NEGRONI -march=armv8.2-a+crypto
# stage 2：arm64e，原生 PAC
MACHINE_FLAGS_ARM64_NEGRONI = -DARM64_BOARD_CONFIG_NEGRONI -DNEGRONI_ARM64E=1
```

还要在 `makedefs/MakeInc.def` 加一条特例，否则 `ARCH_STRING` 会被自动改成
`arm64e`：`ifneq ($(CURRENT_MACHINE_CONFIG)$(NEGRONI_ARM64E),NEGRONI)`。

**这个两段式很关键**：先用 arm64 把「能不能开起来」证掉，再切 arm64e。
不要一上来就磕 PAC。

## 五、构建在哪跑

**没有 Mac 也能做** [V]：参考实现的内核是在 **GitHub Actions** 上构建的
（`config/negroni-ne2211.toml` 里写着 `repo = MellysInformejtik/slop`，
`workflow = negroni-ios`，`artifact = negroni-ios-kernel`）。

本机（Windows）和 Linux 服务器都装不了 Xcode，所以这条路是唯一可行解。

需要的工具链 [V]：

- Xcode 27.1 + MacOSX27.0 SDK
- `darwin-xnu-build`（dxb），pin `663906528d1c`，`MACOS_VERSION=26.5`
- **KDK 26.5.2 头文件**：12377 需要 CoreEntitlements V2 / TrustCache /
  CodeSignature / TrustedExecutionMonitor 的头，只在 Kernel Debug Kit 里；
  参考实现写了个 `kdk-headers.py` 从远端 KDK 磁盘镜像里只取需要的 28 个头

### 我们已经在云端编出来了 [V]

`github.com/Sunday123422/zeus-xnu-ios26`（私有）→ Actions → `kernel-ios26`。
默认参数（`DEVELOPMENT` / `arm64` / `26.5`）一次通过，run 41347023892。

| 项 | 值 |
|---|---|
| 耗时 | 全程约 4 分钟，其中 Build **208 秒** |
| 产物 | `kernel.development.negroni`，**22,605,328 字节** |
| sha256 | `824fcc20b4965e7b5097370999b2a5114d979ae0f2354cd7d9de8fae4c073e7b` |
| Mach-O | `0xfeedfacf` / `CPU_TYPE_ARM64` / `CPU_SUBTYPE_ARM64_ALL` / `MH_EXECUTE` |
| 版本串 | `Darwin Kernel Version 25.5.0: ... runner:xnu-12377.121.6` |
| 补丁 | `157 applied, 98 applied+rules, 40 skipped, 0 errors` |

参考实现同配置是 22,547,872 字节，我们多 57,456 字节——对得上多应用的 6 条新补丁。

二进制里 `NegroniPlatformExpert`、`negroni*` 符号都在，而 `NEGRONI RAM` 不存在
（0401 已跳过），说明产物与补丁报告自洽，不是「绿灯但东西不对」。

**至此「能不能编出 iOS 26 内核」已经不是问题了。** 剩下的全部风险都上机之后才暴露。

### stage 2（arm64e / 原生 PAC）也编过了 [V]

run 41347701354，`arch_string=arm64e`，同样一次通过。

| | stage 1 arm64 | stage 2 arm64e |
|---|---|---|
| 体积 | 22,605,328 | 24,113,176 |
| cpusubtype | `0x00000000` ARM64_ALL | `0xc0000002` ARM64E |
| `pacibsp` | 0 | **32,784** |
| `autibsp` | 0 | **6,915** |
| pac\* 族指令 | 13（数据噪声） | **25,321** |

`APIAKeyLo_EL1` 等密钥寄存器指令在 arm64e 产物中各命中 1 处 → 补丁 0005 真的生效了。

**`cpusubtype = 0xc0000002` 不是缺陷。** `ml_grade_binary` 比的不是 Mach-O 头，
而是运行时 `cpu_subtype()`，它来自 `do_cpuid()`：

```c
#if defined(HAS_APPLE_PAC)
	cpuid_cpu_info.arm_info.arm_arch = CPU_ARCH_ARMv8E;   /* → cpu_subtype = ARM64E */
#else
	cpuid_cpu_info.arm_info.arm_arch = CPU_ARCH_ARMv8;    /* → 会拒绝 arm64e 用户态 */
#endif
```

补丁 0005 恰好在 `NEGRONI_ARM64E && __arm64e__` 时定义 `HAS_APPLE_PAC`，
所以 arm64e 构建会报 ARMv8E、从而接受 arm64e 用户态二进制。这条链自洽。

`0xc0000002` 里的高位是链接器给 `-arch arm64e` 打的，XNU 源码里没有这个常量，
不影响加载判定。



## 六、真正的阻塞点（按严重度）

参考实现自己列的清单，全部是上机前必须解决的 [V]：

1. **Cortex 上跑 arm64e（Gunyah 之下）** —— patch 0005 只编译过，从没运行过 [U]
2. **CoreEntitlements V2 实现** —— 12377 的 `ubc_subr.c` 和 PPL `pmap.c` 会调
   `libCoreEntitlements->...`；Apple 的实现闭源在 AMFI kext 里。要么自己写个
   DER 权限解析器，要么把这些路径砍掉 [I]
3. **crypto / pthread** —— iOS 16 的 BearSSL 和 libpthread-514 补丁对 12377 不适用；
   需要 UniXNU-ios26 的源码版 corecrypto 和 libpthread-539 [I]
4. **用户态 client ABI**（IOSurface 393.5.7、IOMobileGraphicsFamily 343.0.0、
   AKS、Sandbox）—— 要对着 23F84 的共享缓存重新 trace [U]
5. **磁盘** —— 参考机只有 12–13 GiB 可用，拉不下 7.4 GB 的 OS 镜像 [V]

## 七、还有什么没解

- **[U] iOS 26 的 QuartzCore 在没有 Metal 设备时能否渲染。**
  不行的话就得先打通 GPU（Adreno 730 → Turnip → metal2vulkan）。
  这是硬阻塞，不是优化项。
- **[U] `hw.cpufamily`。** 12377 的 `osfmk/arm/cpuid.c` 对没收录的 ARM Ltd. 部件
  返回 `CPUFAMILY_UNKNOWN`（X2/A710/A510 都不在表里）。Accelerate 会不会因此
  选错 AMX 代码路径，未知。

## 八、我们的实施顺序（按此修订）

原则：**同 SoC 同 UEFI，能复用的一律复用，不重写。**

1. **先过 Gate 2**：`Mu-zeus.img` 上机启动，屏幕出字。
   这是所有下游工作的前提，目前还没做。
2. 以 NEGRONI 为模板落我们自己的板级配置（SM8450，设备差异后置）
3. 两段式构建：先 stage 1（arm64）编译通过 → 再 stage 2（arm64e）
4. 首次上机验证 **PAC 是否被 hypervisor 拦截**（唯一必须证伪的点）
5. 再逐族推进：crypto/pthread → AMFI/CoreEntitlements → 用户态 ABI → GPU

## 九、参考

- `external/iOSPlus10`（MIT）—— 同 SoC 完整实现
  - `docs/ios26-port-status.md` 移植状态（最重要）
  - `docs/ios26-boot-plan.md` 上机测试顺序
  - `config/negroni-ne2211.toml` 整条启动链配置
  - `patches/xnu-12377/0001..0005` base 补丁（已抄到 `ref/`）
  - `scripts/ios26/` 应用补丁 + 构建脚本
- 本地已提取：`ref/0001..0005*.patch`、`ref/README-xnu-12377.md`
- 源码：服务器 `156.225.28.3:/www/zeus-ios/xnu/xnu-xnu-12377.121.6/`
