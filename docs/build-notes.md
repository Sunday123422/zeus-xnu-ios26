# 构建环境笔记（Mu-Silicium / zeus）

> 2026-11-01 在 `156.225.28.3` 上实际编译 zeus UEFI 时踩到的坑与解法。
> 本地 Windows 到 github.com 不稳定，因此构建全部放在服务器上跑。

## 0. 环境

| 项 | 值 |
|---|---|
| 构建机 | `156.225.28.3`（Ubuntu 24.04，Python 3.12） |
| 工作目录 | `/www/zeus-ios/`（`build/Mu-Silicium` 为仓库，`build.log` 为日志） |
| 入口脚本 | `scripts/server-setup-build.sh`（幂等，可反复重跑） |
| SSH key | `~/.ssh/zeus_build_ed25519` |

## 1. pip 在 Debian 系上装不动 `rich`

**现象**

```
ERROR: Cannot uninstall rich 13.7.1, RECORD file not found.
       Hint: The package was installed by debian.
```

**原因**：系统 `rich 13.7.1` 由 apt 安装，没有 pip 的 `RECORD` 文件，
pip 既不能卸载也不能覆盖，`edk2-pytool-library` 又硬性要求 `rich>=14`。

**解法**（已写进 `setup_env.sh` 之后的补救步骤）：

```bash
python3 -m pip install --break-system-packages --ignore-installed rich
```

`--ignore-installed` 是关键：跳过卸载这一步，直接覆盖安装。

## 2. ★ openssl fork 带着 11 个纯测试子模块（最坑的一个）

**现象**

`stuart_update` 永远停在：

```
PROGRESS - ## Resolving Git Submodule: Silicon/Silicium/OpensslPkg/Library/OpensslLib/openssl
```

一停就是 50 分钟以上，仓库从 2.1G 涨到 3.6G，网络速度只有 ~300 KB/s。

**原因**

edk2toolext 的 `SubmoduleResolver` 对子模块固定使用 `--recursive`。
而 openssl fork 的 `.gitmodules` 里挂着 **11 个跟固件编译毫无关系**的测试依赖：

| 子模块 | 体积 | 用途 |
|---|---|---|
| `pyca-cryptography` | 92 M | Python 绑定测试 |
| `krb5` | 86 M | Kerberos 互操作测试 |
| `wycheproof` | 81 M | Google 测试向量 |
| `cloudflare-quiche` | 185 M | QUIC 测试 |
| `fuzz/corpora` | 16 M | 模糊测试语料 |
| `tlsfuzzer` / `tlslite-ng` | 11 M | TLS 测试框架 |
| `python-ecdsa` / `gost-engine` / `oqs-provider` / `pkcs11-provider` | 9 M | 第三方 provider |

更要命的是 `cloudflare-quiche` 自己还套一层 `quiche/deps/boringssl`
（google/boringssl 全量历史），这一层能单独爬半小时以上。

**EDK2 实际只需要什么**

`OpensslLib` 编译时只读 openssl 自身的 `crypto/`（166 个文件）、
`include/openssl/`（114 个头文件）和 `providers/`，**一个子模块都不需要**。

**解法**：在 openssl 仓库的 config 里把这 11 个标成 `none`，git 递归时会直接跳过。

```bash
O=/www/zeus-ios/build/Mu-Silicium/Silicon/Silicium/OpensslPkg/Library/OpensslLib/openssl
cd "$O"
for p in pyca-cryptography krb5 gost-engine wycheproof tlsfuzzer python-ecdsa \
         tlslite-ng oqs-provider cloudflare-quiche fuzz/corpora pkcs11-provider; do
  git config submodule."$p".update none
done

# 清掉下载到一半的 boringssl
rm -rf "$O/cloudflare-quiche/quiche/deps/boringssl"
rm -rf "../.git/modules/.../openssl/modules/cloudflare-quiche/modules/boringssl"
```

**验证**

```bash
cd /www/zeus-ios/build/Mu-Silicium
time git submodule update --init --recursive Silicon/Silicium/OpensslPkg/Library/OpensslLib/openssl
# 预期：输出一串 "Skipping submodule ..."，0.9 秒返回
```

从 50 分钟不结束 → 0.97 秒。

## 3. 中断过一次后，`stuart_update` 不会自动补跑

**现象**

```
ERROR - Dependency 'onecrypto-bin' is not met!
ERROR - Dependency 'mu_nasm' is not met!
ERROR - Dependency 'Mu-Basetools' is not met!
RuntimeError: External Dependencies in the environment are out of date.
```

**原因**

`build_uefi.py` 的 `prepare_uefi_environment()` 里有一句：

```python
if not update and os.path.isdir (BUILD_PATH):
    return True          # 直接跳过 setup + update
```

上一轮被 kill 时 `Build/` 目录已经建出来了，于是这一轮以为什么都准备好了，
直接进 `stuart` 编译，而工具链根本没下载。

**解法**：手动补跑这两步，再重新构建。

```bash
cd /www/zeus-ios/build/Mu-Silicium
python3 Platforms/Xiaomi/zeusPkg/DeviceBuild.py --setup  -t DEBUG
python3 Platforms/Xiaomi/zeusPkg/DeviceBuild.py --update -t DEBUG
```

## 4. 顺带：`pkill -f` 会杀掉自己的 SSH 会话

在远程执行 `pkill -9 -f "build_uefi.py -d zeus"` 时，
**当前这条 SSH 的命令行本身也包含这个字符串**，于是 `pkill` 把执行者一起杀了，
命令在半途静默中断。

```bash
# 会自杀
pkill -9 -f "build_uefi.py -d zeus"

# 安全：用正则字符类打断字面匹配
pkill -9 -f 'build_uefi[.]py'
```

或者干脆先 `ps aux` 拿 PID，再 `kill -9 <pid>`。

## 5. 产物命名与路径

```
build/Mu-Silicium/
  Build/Mu_zeus/DEBUG_*/AARCH64/Mu-Silicium/DEBUG/   ← stuart 构建树
  Mu-zeus.img                                        ← 最终 Android boot image
  Build/BootShim/boot_shim/BootShim.bin              ← 引导垫片
```

`Mu-zeus.img` 的组成：`BootShim.bin`（跳到 `FD_BASE=0xa7100000`）
+ UEFI FD（`FD_SIZE=0x300000`，3 MiB）+ 标准 Android boot header（v4）。

完整结构验证见 [`../out/uefi/build-report.md`](../out/uefi/build-report.md)。

## 6. 验证产物时又踩了三个坑

### 6.1 boot image v4 的页大小是 4096，不是 2048

按 `header_size=1584` 或按 2048 对齐去读 kernel，都会读到一片全 0。
Android **boot image v3/v4 的 page_size 固定为 4096**：

```
0x0000  boot header v4 (1584 字节) + 填充
0x1000  kernel（才是真正的数据）
```

### 6.2 FFS 遍历遇到 GUID 全 `FF` 不能直接 break

`FF FF … FF` 的 16 字节 GUID 有两种可能：

| GUID | Type | 含义 |
|---|---|---|
| 全 `FF` | `0xF0` | **FFS_PAD 文件** —— 是真实文件，要跳过它的 size 继续 |
| 全 `FF` | `0xFF` | 真正的空闲区 —— 这里才能停 |

只判断 GUID 会在第一个 PAD 处就停下，把 143 个文件读成 0 个。

### 6.3 EDK2 的 LZMA 解压后比 FV 长度多 8 字节

`lzma.decompress(data, format=lzma.FORMAT_ALONE)` 解出来的长度是 `FV 长度 + 8`，
**FV 起点在 `raw[8]`**，不是 `raw[0]`。用 `raw[0]` 去读 FileSystemGuid 会得到全 0。

（另外：FV 头的 `ZeroVector` 是 `UINT8[16]` 而不是 `EFI_GUID[2]`，
`Signature "_FVH"` 在 offset **40**，`FvLength` 在 offset **32**。）
