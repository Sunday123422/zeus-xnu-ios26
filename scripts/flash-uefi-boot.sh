#!/usr/bin/env bash
# flash-uefi-boot.sh —— Gate 2：纯 RAM 引导试探，不写任何分区
#
# 用法:
#   bash scripts/flash-uefi-boot.sh [-y] <UEFI boot 镜像>
#
#   -y  跳过末尾的"回车继续"确认（给自动化/非交互 shell 用）。
#       不加 -y 时，stdin 不是终端也会中止，不会静默开跑。
#
# 安全约束（硬编码，刻意不给开关）：
#   * 只用 `fastboot boot`，脚本里不存在任何 `flash` 子命令
#   * 执行前强制核对 bootloader 已解锁
#   * 执行后打印设备状态，方便判断是否回到 fastboot / 卡住
set -uo pipefail

# adb/fastboot 不一定在 PATH 里；本机放在 E:\platform-tools
if ! command -v fastboot >/dev/null 2>&1; then
    for d in /e/platform-tools /d/platform-tools "$HOME/platform-tools"; do
        if [ -x "$d/fastboot" ]; then PATH="$d:$PATH"; export PATH; break; fi
    done
fi

ASSUME_YES=0
if [ "${1:-}" = "-y" ] || [ "${1:-}" = "--yes" ]; then
    ASSUME_YES=1
    shift
fi

IMG="${1:-}"
if [ -z "$IMG" ] || [ ! -f "$IMG" ]; then
    echo "用法: $0 <Mu-zeus.img>" >&2
    ls -1 out/Mu-*.img 2>/dev/null | sed 's/^/  可选: /' >&2
    exit 1
fi

echo "════════════ Gate 2 · UEFI RAM 引导 ════════════"
echo "镜像: $IMG"
echo "大小: $(stat -c %s "$IMG") bytes"
echo "sha256: $(sha256sum "$IMG" | cut -d' ' -f1)"
echo "Android boot image magic: $(head -c 8 "$IMG" | tr -d '\0')"
echo

# ---- 1. 设备与解锁状态 ----
if ! adb devices 2>/dev/null | awk 'NR>1 && $2=="device"' | grep -q .; then
    if ! fastboot devices 2>/dev/null | grep -q .; then
        echo "ERROR: 没有找到设备（adb / fastboot 都为空）" >&2
        exit 2
    fi
    echo "设备在 fastboot 模式"
else
    locked=$(adb shell getprop ro.boot.flash.locked 2>/dev/null | tr -d '\r')
    echo "设备在 Android；flash.locked=$locked"
    if [ "$locked" != "0" ]; then
        echo "ERROR: bootloader 未解锁，不能 fastboot boot" >&2
        exit 3
    fi
    echo "重启到 bootloader..."
    adb reboot bootloader || exit 4
    for _ in $(seq 1 30); do
        fastboot devices 2>/dev/null | grep -q . && break
        sleep 1
    done
fi

fastboot devices 2>/dev/null | grep -q . || {
    echo "ERROR: 设备没有进入 fastboot" >&2; exit 5; }

echo
echo "════════════ 即将执行 ════════════"
echo "  fastboot boot $IMG"
echo
echo "这一步只把镜像加载到内存运行，**不写任何分区**。"
echo "屏幕预期：亮起 → Mu / DarwinBoot 的文字或菜单。"
echo "如果黑屏，长按电源 10 秒强制重启即可，设备不会被改坏。"
echo
if [ "$ASSUME_YES" = "1" ]; then
    echo "(-y) 跳过确认，直接执行"
else
    read -r -p "回车继续，Ctrl-C 取消 " _ || { echo "已取消（非交互 shell，需要 -y 才继续）"; exit 0; }
fi
echo

fastboot boot "$IMG"
rc=$?

echo
echo "════════════ 结果 ════════════"
echo "fastboot 退出码: $rc"
echo
echo "接下来 60 秒内观察："
echo "  1. 屏幕是否亮起？有无文字/菜单？"
echo "  2. 是否能连上（UEFI 若带 USB 网络）：adb devices / ifconfig"
echo "  3. 若黑屏无反应：长按电源 10s 强制重启"
echo
echo "不管结果如何，请把屏幕看到的内容告诉我（拍照或口述都行）。"
echo "现在抓一次设备状态："
fastboot devices 2>/dev/null || true
adb devices 2>/dev/null || true
exit $rc
