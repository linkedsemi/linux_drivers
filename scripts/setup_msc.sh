#!/bin/bash
# 参数化 USB MSC Gadget（configfs）
# 用法: ./setup_msc.sh <UDC_NAME> <BACKING_FILE>
# 示例: ./setup_msc.sh "pcie-vhub:p1" /home/root/udisk.img

set -euo pipefail

if [ $# -lt 2 ]; then
    echo "用法: $0 <UDC_NAME> <BACKING_FILE>"
    echo "示例: $0 36100000.usb /root/udisk.img"
    echo "示例: $0 'pcie-vhub:p1' /home/root/udisk.img"
    echo
    echo "可用 UDC 列表："
    ls /sys/class/udc/ 2>/dev/null || true
    exit 1
fi

UDC_NAME="$1"
# 相对路径按「路径里目录分量」解析为绝对路径，避免工作目录与预期不一致时内核打不开 file
case "$2" in
/*) BACKING_FILE="$2" ;;
*) BACKING_FILE="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")" ;;
esac

CONFIGFS_HOME="/sys/kernel/config/usb_gadget"
GADGET_NAME="g_msc_${UDC_NAME##*:}"

echo "--- 开始配置 USB MSC Gadget ---"
echo "UDC: ${UDC_NAME}"
echo "Backing file (resolved): ${BACKING_FILE}"
echo "Gadget name: ${GADGET_NAME}"

if [ ! -f "${BACKING_FILE}" ]; then
    echo "Backing file 不存在，创建 64MB 镜像..."
    mkdir -p "$(dirname "${BACKING_FILE}")"
    dd if=/dev/zero of="${BACKING_FILE}" bs=1M count=64
    mkfs.vfat -I -F 32 "${BACKING_FILE}"
fi

if [ ! -r "${BACKING_FILE}" ]; then
    echo "错误：无法读取 backing file: ${BACKING_FILE}" >&2
    exit 1
fi

cd "${CONFIGFS_HOME}"

if [ -d "${GADGET_NAME}" ]; then
    echo "发现旧 Gadget，正在清理..."
    if [ -f "${GADGET_NAME}/UDC" ]; then
        echo "" > "${GADGET_NAME}/UDC" 2>/dev/null || true
    fi
    rm -f "${GADGET_NAME}/configs/c.1/mass_storage.usb0" 2>/dev/null || true
    rmdir "${GADGET_NAME}/configs/c.1/strings/0x409" 2>/dev/null || true
    rmdir "${GADGET_NAME}/configs/c.1" 2>/dev/null || true
    rmdir "${GADGET_NAME}/functions/mass_storage.usb0" 2>/dev/null || true
    rmdir "${GADGET_NAME}/strings/0x409" 2>/dev/null || true
    rmdir "${GADGET_NAME}" 2>/dev/null || true
fi

mkdir -p "${GADGET_NAME}"
cd "${GADGET_NAME}"

echo 0x1d6b > idVendor
echo 0x0104 > idProduct
echo 0x0100 > bcdDevice
echo 0x0200 > bcdUSB

mkdir -p strings/0x409
echo "12345678" > strings/0x409/serialnumber
echo "linkedsemi" > strings/0x409/manufacturer
echo "USB Mass Storage" > strings/0x409/product

mkdir -p functions/mass_storage.usb0

echo 1 > functions/mass_storage.usb0/stall
echo 0 > functions/mass_storage.usb0/lun.0/cdrom
echo 0 > functions/mass_storage.usb0/lun.0/ro
echo 1 > functions/mass_storage.usb0/lun.0/removable
echo "${BACKING_FILE}" > functions/mass_storage.usb0/lun.0/file

mkdir -p configs/c.1/strings/0x409
echo "Config 1: Mass Storage" > configs/c.1/strings/0x409/configuration
echo 250 > configs/c.1/MaxPower

ln -sfn "$(pwd)/functions/mass_storage.usb0" configs/c.1/mass_storage.usb0

echo "尝试绑定到 UDC: ${UDC_NAME}..."
if [ ! -e "/sys/class/udc/${UDC_NAME}" ]; then
    echo "错误：找不到 UDC [${UDC_NAME}]" >&2
    echo "可用 UDC 列表："
    ls /sys/class/udc/ >&2 || true
    exit 1
fi

if [ ! -w UDC ]; then
    echo "错误：当前目录下没有可写的 UDC 属性（是否仍在 ${CONFIGFS_HOME}/${GADGET_NAME}？）" >&2
    exit 1
fi

echo "${UDC_NAME}" > UDC
echo "成功！USB U 盘设备已上线。"
