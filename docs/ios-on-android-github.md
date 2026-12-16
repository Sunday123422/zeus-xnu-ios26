# GitHub 上「把 iOS 搬到安卓硬件」的工具与技巧（2026-12-10 核实）

> 星数、描述、最近提交时间均通过 GitHub API 于 2026-12-10 实际查询，不是凭记忆。
> 排序按「对 zeus（小米 12 Pro / SM8450 / iOS 26 / Mu-Silicium UEFI + UniXNU/DarwinBoot）的相关度」。

## 一、直接对标：安卓手机原生跑 iOS/macOS（XNU on UEFI）

| 仓库 | ★ | 作用 | 可借鉴的技巧 |
|---|---|---|---|
| [UniXNU/UniXNU](https://github.com/UniXNU/UniXNU) | 3.4k | 通过 UEFI 在非苹果 ARM64 硬件上跑 iOS/macOS；公共构建工具、ARM64 支持、OS profile、组件目录 | 分层模型（通用层 / SoC common / device 仓库）、boot args 工作流、green-bar 诊断、文档站 unixnu.com 的 porting 章节 |
| [UniXNU/DarwinBoot](https://github.com/UniXNU/DarwinBoot) | 3 | UEFI 下的 XNU 加载器（arm64/arm64e MH_EXECUTE、chained fixups、packed ramdisk） | `/chosen/darwinboot-memory-size` 单窗口或 `darwinboot-memory-excluded` 跨 DRAM bank；`boot_args.memSize/memSizeActual`；`kernel.macho.vroot` RootPolicies sidecar；ExitBootServices 前刷数据缓存 |
| [akshaynexus/iOSPlus10](https://github.com/akshaynexus/iOSPlus10) | 11 | OnePlus 10 Pro（negroni，**SM8450，与 zeus 同 SoC**）原生跑 iOS 16→26 的完整工程 | 整套脚本：Mu UEFI 构建、ipsw 取内核、ADT 取/改、root simg、flash/restore；`tools/op10tool`（img2simg / ipsw-get / uefi-unpack / uefi-portpatch / im4p）；docs/notes.md 是踩坑清单 |
| [akshaynexus/slop](https://github.com/akshaynexus/slop) | 0 | negroni 的 XNU 补丁基线（约 128 个 xnu-8796 补丁）+ UEFI 工具 + A730 bring-up | 把「内核补丁集」当独立子模块管理的做法，zeus 可对照自己的 102 个 edit |
| [samuelfzormeister/DarwinBoot](https://github.com/samuelfzormeister/DarwinBoot) | 13 | DarwinBoot 的上游原型 | Mach-O 解析、跳转前 MMU/缓存处理的干净实现 |
| [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro) | 103 | 小米平板 8 Pro（SM8750）原生 macOS 27，XNU 跑 EL1、**Gunyah 留在 EL2** | Gunyah 共存方式、boot_a 启动选择器、120Hz/GPU 驱动、双系统安装 |
| [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng) | 131 | 小米平板 6S Pro（SM8550）设备仓库 | 同厂商设备的 UEFI/ADT/显示配置模板 |
| [UniXNU/UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) | 2 | 骁龙 8 Gen 2 公共平台层 | 「SoC common + device」拆分方式，SM8450 可照此建 zeus-common |
| [Droid-VM/macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM) | 54 | crosvm on Gunyah 跑 macOS 27 guest | 内核补丁清单：union root volume、4K kernel 的签名页、24MHz timebase、realtime/mmap 修复 |
| [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) | 653 | 骁龙手机的 Project Mu UEFI 移植（zeus 现用基座） | DXE 驱动替换、locate 协议 patch、FD 打包（正好对应 M1R packer 的 FV/FFS 校验问题） |
| [UniXNU/AdrenoMetal](https://github.com/UniXNU/AdrenoMetal) | 35 | Metal API 前端 + metal2vulkan 转译 | 无苹果 GPU 时跑 Metal 的路线（Adreno + Turnip） |
| [edk2-porting/edk2-msm](https://github.com/edk2-porting/edk2-msm) | 2.6k | Renegade Project：骁龙平台 EDK2/UEFI | ACPI/DXE/显示/UFS 的 UEFI 驱动写法，Windows-on-ARM 侧积累最多 |
| [msm8916-mainline/lk2nd](https://github.com/msm8916-mainline/lk2nd) | 653 | 高通二级 bootloader（chainload 到 extlinux） | 不动原厂分区做双系统；fastboot 之外的启动链兜底 |

## 二、方法论源头：XNU 在非苹果硬件 / 反向案例

| 仓库 | ★ | 作用 | 可借鉴的技巧 |
|---|---|---|---|
| [alephsecurity/xnu-qemu-arm64](https://github.com/alephsecurity/xnu-qemu-arm64) | 1.5k | 把 XNU 跑在 QEMU ARM64 virt 上 | 最早的系统性 bring-up 参考：设备树、UART、GIC、定时器、根文件系统最小集 |
| [sickcodes/Docker-eyeOS](https://github.com/sickcodes/Docker-eyeOS) | 1.1k | 容器里跑 xnu-arm64 + KVM + GDB | 内核级调试环境一键化，改内核前先在这里验证 |
| [lshan99q/iosvm](https://github.com/lshan99q/iosvm) | 5 | Linux QEMU 启动 iOS 16.5 用户态并可浏览器操作 | 用户态/框架依赖的最小闭包（对 launchd 之前的环境很有参考） |
| [touchHLE/touchHLE](https://github.com/touchHLE/touchHLE) | 4.1k | 早期 iOS 应用的高层模拟器（含 Android 版） | HLE 系统 API 的边界划分：哪些必须真内核、哪些可 shim |
| [Leviidev/Husk](https://github.com/Leviidev/Husk) | 3.7k | 在 iOS 上跑 Android（原生或模拟） | 反方向的驱动/容器复用思路 |
| [imxieyi/Kernarium](https://github.com/imxieyi/Kernarium) | 3.6k | iOS 上原生跑真 Linux 内核（UML） | UML/半虚拟化让「外来内核」跑在宿主上的取巧路径 |
| [Aisamo-fi/iDroidik](https://github.com/Aisamo-fi/iDroidik) | 49 | iPhone 7 上跑真 Android 16（checkm8 + Sandcastle） | 2026 年最新的双向移植实例，pongoOS 链 + 分区布局 |
| [corellium/projectsandcastle](https://github.com/corellium/projectsandcastle) | 2.1k | 官方 Sandcastle 工具（Android/Linux on iPhone） | 设备树/内存布局注入、boot 参数传递 |
| [Catrious/Project-Graveltower](https://github.com/Catrious/Project-Graveltower) | 1 | 自称 Sandcastle 的反向：iOS on Android | 实验性，可看其启动链假设是否成立 |
| [iDroid-Project/openiBoot](https://github.com/iDroid-Project/openiBoot) | 427 | 早期 iPhone Linux/Android bootloader | 裸机 bring-up 教科书：时钟、电源、UART、NAND |

## 三、固件 / 内核 / 镜像工具

| 仓库 | ★ | 作用 | 技巧点 |
|---|---|---|---|
| [blacktop/ipsw](https://github.com/blacktop/ipsw) | 4k | iOS/macOS 研究瑞士军刀 | `ipsw diff` 做跨版本内核/符号差异，定位需要 patch 的函数；dyld 共享缓存、class-dump、符号化 |
| [tihmstar/img4tool](https://github.com/tihmstar/img4tool) | 341 | IMG4/IM4M/IM4P 解析与重打包 | personalization manifest、ticket、nonce 处理 |
| [saelo/ios-kern-utils](https://github.com/saelo/ios-kern-utils) | 165 | iOS 内核研究小工具集 | kernel 读写、kext 注入的实验脚手架 |
| [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu) | 4k | XNU 源码 | 对照 12377.121.6 找 negroni 补丁的准确落点 |
| [apple-oss-distributions/launchd](https://github.com/apple-oss-distributions/launchd) | 49 | 开源 launchd | 正好对照 zeus 现在卡的 special reply port / lsd 超时 |
| [apple-oss-distributions/dyld](https://github.com/apple-oss-distributions/dyld) | 734 | dyld 源码 | dyld pager、共享缓存、fixup 与签名路径 |
| [apple-oss-distributions/libdispatch](https://github.com/apple-oss-distributions/libdispatch) | 152 | libdispatch | 用户态早期启动的队列/线程依赖 |
| [DarlingHQ/darling](https://github.com/darlinghq/darling) | 14k | Linux 上的 Darwin 兼容层 | syscall/框架 shim 的工程化做法 |
| [PureDarwin/PureDarwin](https://github.com/PureDarwin/PureDarwin) | 3k | 把 Darwin 做成完整可用系统 | 非苹果硬件的用户态最小集合 |
| [sgan81/apfs-fuse](https://github.com/sgan81/apfs-fuse) | 2.2k | Linux 侧 APFS 读写 | 造根镜像、从 Linux 检查/修根卷 |
| [libyal/libfsapfs](https://github.com/libyal/libfsapfs) | 439 | APFS 解析库 | 取证级只读访问 |
| [quic/gunyah-hypervisor](https://github.com/quic/gunyah-hypervisor) | 535 | Gunyah EL2 源码 | zeus 的 watchdog/SMC 行为可直接查实现 |
| [bkerler/edl](https://github.com/bkerler/edl) | 2.8k | 高通 EDL（Firehose/Sahara）工具 | 刷机前整机分区备份/救砖（遵守项目红线） |
| [qualcomm/qdl](https://github.com/qualcomm/qdl) | 483 | 官方 QDL 刷写工具 | EDL 恢复链的参考实现 |

## 四、设备通信 / 用户态构建 / 越狱注入

| 仓库 | ★ | 作用 |
|---|---|---|
| [libimobiledevice/libimobiledevice](https://github.com/libimobiledevice/libimobiledevice) | 8.4k | 跨平台 iOS 设备协议库 |
| [doronz88/pymobiledevice3](https://github.com/doronz88/pymobiledevice3) | 3.2k | 纯 Python 设备协议栈（含 DVT、syslog、崩溃报告） |
| [libimobiledevice/idevicerestore](https://github.com/libimobiledevice/idevicerestore) | 2k | 固件恢复/升级 |
| [libimobiledevice/usbmuxd](https://github.com/libimobiledevice/usbmuxd) | 1.8k | usbmux 守护进程 |
| [theos/theos](https://github.com/theos/theos) | 5k | iOS 交叉构建套件 |
| [theos/sdks](https://github.com/theos/sdks) | 701 | 带私有 framework tbd 的 SDK |
| [tpoechtrager/cctools-port](https://github.com/tpoechtrager/cctools-port) | 819 | Linux 上的 Apple 链接器/工具链 |
| [ProcursusTeam/ldid](https://github.com/ProcursusTeam/ldid) | 305 | Mach-O 签名（真实/伪造） |
| [ProcursusTeam/Procursus](https://github.com/ProcursusTeam/Procursus) | 1k | 现代 *OS bootstrap（交叉编译整套用户态） |
| [palera1n/palera1n](https://github.com/palera1n/palera1n) | 6.7k | checkm8 越狱（A8–A11） |
| [checkra1n/PongoOS](https://github.com/checkra1n/PongoOS) | 2.8k | 裸机 pre-boot 环境，可加载自定义内核 |
| [opa334/Dopamine](https://github.com/opa334/Dopamine) | 7.6k | iOS 15–26 半不完美越狱，trustcache/AMFI 实战参考 |
| [NationalSecurityAgency/ghidra](https://github.com/NationalSecurityAgency/ghidra) | 102k | 反汇编/反编译 |
| [lief-project/LIEF](https://github.com/lief-project/LIEF) | 5.7k | Mach-O/ELF 解析与改写（批量改 fixup/段） |
| [qilingframework/qiling](https://github.com/qilingframework/qiling) | 6.2k | 可插桩二进制模拟（含 Darwin） |
| [AsahiLinux/m1n1](https://github.com/AsahiLinux/m1n1) | 4.3k | Apple Silicon 裸机 bring-up + 调试代理 |
| [utmapp/UTM](https://github.com/utmapp/UTM) | 37k | iOS 上的虚拟机（反方向） |
| [ish-app/ish](https://github.com/ish-app/ish) | 20.9k | iOS 上的 Linux shell（反方向） |

## 五、SM8450 同平台 Linux 移植（硬件事实来源）

| 仓库 | ★ | 作用 |
|---|---|---|
| [ArthurAris/xiaomi12-cupid-linux](https://github.com/ArthurAris/xiaomi12-cupid-linux) | 2 | 小米 12（cupid，SM8450）主线 Linux 移植文档/补丁 |
| [aaronsb/sm-x800-linux](https://github.com/aaronsb/sm-x800-linux) | 30 | Galaxy Tab S8+（SM8450）主线 Linux，显示/GPU/桌面可用 |
| [omnipha/linux-qualcomm-sm8450](https://github.com/omnipha/linux-qualcomm-sm8450) | 0 | SM8450 主线 bring-up 记录 |

## 六、可直接套用的 12 条技巧

1. **分层移植模型**：通用 UEFI 层 + SoC common + device 仓库（UniXNU），不要把所有东西塞进一个仓库。
2. **内核补丁集独立管理**（slop 的 128 patch）：便于随 XNU 版本升级 rebase。
3. **DarwinBoot 内存窗口而非整段 RAM**：用 `/chosen/darwinboot-memory-size` 限定窗口，跨 bank 用 excluded ranges 表，避免与 UEFI/固件保留区打架。
4. **boot_args 全量打印**：DarwinBoot 先打印 `DARWINBOOT: command line:`，失败时先看这行有没有到。
5. **ADT/设备树补参数**（random-seed、boot-args），而不是改内核里写死。
6. **有 PAC 的核直接跑 arm64e**：X2/A710/A510 支持 `paca/pacg`，不必重写共享缓存（zeus 与 negroni 同代）。
7. **Gunyah 留在 EL2、XNU 跑 EL1**，watchdog 用 SMC 喂（zeus 的 0x86000007/8 就是这条）。
8. **EFI 打包要过 EDK2 自检**：FV 头校验和、FFS 头 `sum8(header)-State-File==0`、FV_IMAGE 段长度——M1R 三次结构错误就是踩在这里。
9. **root 用 raw/稀疏镜像 + FILL 零块**，避免 DONT_CARE 残留旧字节。
10. **跨版本内核 diff**（`ipsw diff`）定位补丁点，再写 patch，不靠猜。
11. **GPU 走 Metal→Vulkan**（AdrenoMetal + Turnip），这是无苹果 GPU 的唯一现实路线。
12. **双系统靠二级 bootloader / boot_a 选择器**（lk2nd、UniXNU-piano），原厂分区不动。
