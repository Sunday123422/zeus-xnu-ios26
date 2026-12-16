# zeus 触控驱动（ST FTS over 位翻转 SPI）

小米 12 Pro（`zeus` / SM8450 / `taro`）的触控驱动。**这不是补丁，是待集成的源码**：
文件放到 `bsd/dev/zeus_touch/` 与 `bsd/dev/zeus_touch.c`，然后按 §集成 接线。

硬件依据全部来自机器自己的 `dtbo_a` / `vendor_boot_a` 与 `/proc/iomem`，
不是猜的；逐条出处见 `docs/zeus-hardware.md`。

---

## 为什么是这套组合

| 事实 | 影响 |
|---|---|
| 触控 IC 是 **STMicro FingerTipS**（`fts_spi/fts.c`，驱动名 `fts` v5.2.4.1） | 参考实现的 Synaptics TouchComm 协议层**完全不能用**，要重写 |
| 挂在 **QUPV3 SE4**（`spi@990000`），不是 I²C | 参考的 `gpio_i2c.h` 不能直接用 |
| SE4 是 GENI 块，DMA 被安全锁 | 参考项目对同一问题选择了「不用 QUP，位翻转」；这里同理，做**位翻转 SPI** |
| `st,spi-pri` 的引脚组是无序列表 `gpio16..19` | 哪个是 MISO 哪个是 MOSI 未知 → 驱动**两种顺序都试** |
| `fts,support-super-resolution = 1` | 坐标走 **16 bit** 分支，不是 12 bit 紧凑分支 |

## 文件

| 文件 | 作用 | 验证状态 |
|---|---|---|
| `tlmm.h` | TLMM 引脚控制（MMIO） | 与参考实现同一套公式，已用 `pinctrl-waipio.h` 的 `REG_BASE`/`REG_SIZE` 证明等价 |
| `gpio_spi.h` | 位翻转 SPI，模式 0，一次 CS 内「先发命令再读数据」 | ✅ 主机单元测试覆盖帧时序与 MSB-first |
| `fts_proto.h` | FTS 命令/事件常量 + 8 字节事件解码 + 坐标缩放 | ✅ 主机单元测试覆盖 16 bit 与 12 bit 两种编码 |
| `zeus_touch.c` | 驱动主体：复位、读芯片 ID、设扫描模式、轮询 ATTN、上报 | ⚠️ 过了 `-fsyntax-only`（带 `-DZT_HOST_BUILD`），**未进 XNU 编译，未上机** |
| `fts_proto_test.c` | 主机单元测试 | ✅ `gcc -std=c99 -Wall -Wextra -Werror` 全过 |

## 校验（两条都要跑）

本机没有编译器，这两条是在 `156.225.28.3` 上跑的；目录布局必须是
`<root>/zeus_touch/*.h`，因为源码用的是 `#include "zeus_touch/tlmm.h"`。

```sh
# 1) 协议层单元测试：7 组用例，含帧时序、两处坐标编码、缩放边界
gcc -std=c99 -Wall -Wextra -Werror -O2 -o fts_proto_test fts_proto_test.c && ./fts_proto_test

# 2) 驱动本体语法检查：需要一个最小的 mach/vm_types.h 占位头
gcc -std=c99 -Wall -Wextra -Werror -fsyntax-only -DZT_HOST_BUILD -I. -Istub zeus_touch/zeus_touch.c
```

`-DZT_HOST_BUILD` 只对主机检查有意义，作用见 `zeus_touch.c` 顶部关于 `printf`
的注释：XNU 内核的 `printf` 由 pexpert 声明，而 gcc 把 `printf` 当返回 `int`
的内建函数，自己声明一个 `void printf(...)` 会直接触发
`-Werror=builtin-declaration-mismatch`。所以主机侧包含 `<stdio.h>`、
内核侧不声明，两边都不打架。

## 集成

1. 把 `tlmm.h` / `gpio_spi.h` / `fts_proto.h` 放到 `bsd/dev/zeus_touch/`，
   `zeus_touch.c` 放到 `bsd/dev/`。
2. `bsd/conf/files` 增加一行：

   ```
   bsd/dev/zeus_touch.c			standard
   ```

3. 在启动后期（调度器已就绪、`ml_io_map` 可用、`negroni_hid_touch` 已注册）
   调用一次 `zeus_touch_start()`。参考实现是在 `negroni_touch.c` 里自建线程；
   这里函数带死循环，**必须放在自己的线程里**，不要在内核初始化路径直接调。
4. `negroni_hid_touch(id, down, x, y)` 由 HID 层提供（slop 的
   `iokit/Kernel/arm/hid/NegroniHID.cpp`）。若更名为 `zeus_hid_touch`，
   改文件顶部的 `extern` 一行即可。

## 启动参数

| 参数 | 默认 | 说明 |
|---|---|---|
| `zeustouchlog` | 0 | 打印每次按下/抬起与原始坐标 |
| `zeusspihalfus` | 1 | 半周期微秒数，1 ≈ 500 kHz；链路通了再往下降 |
| `zeustouchsuperres` | 1 | 0 则按 12 bit 紧凑坐标解码 |

## 上机时要先确认的三件事

1. **MISO/MOSI 到底哪个是 16**。驱动会依次尝试并与 `0x36 0x39/0x40/0x48/0x50`
   比对芯片 ID，日志里能看到每次尝试的结果。两组都读不到就是别的问题。
2. **FTI 变体**。`FTS_CMD_HW_REG_R` 可能是 `0xFA` 也可能是 `0xFB`，
   `FIFO_CMD_READALL` 可能是 `0x86` 也可能是 `0x87`，`DUMMY_FIFO` 可能是 0 或 1
   —— 这几个由 `ftsHardware.h` 的 `#ifdef` 决定，从源码读不出来，
   要从手机的 `fts_touch_spi.ko` 里反查，或者靠试。当前按 `0xFA/0x86/0` 写。
3. **半周期能不能更快**。9 字节一帧在 500 kHz 下约 144 µs，
   60 Hz 下每帧 16.7 ms 完全够用；120 Hz 下也够。真要提速再说。

## 没做的事

- 中断没接（走 10 ms 轮询）。要接得先有 GPIO→GIC 的路由，本项目里还没有。
- 没有固件加载/升级、没有 FOD（屏下指纹）区域、没有手势/手套/笔。
- 没有功耗管理（休眠时驱动不会停）。
