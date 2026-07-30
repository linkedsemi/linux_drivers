#!/bin/bash

# --------------------------
# 参数化 USB CDC ACM Gadget 脚本
# --------------------------

# 使用方法检查
if [ -z "$1" ]; then
    echo "用法: $0 <UDC_NAME>"
    echo "可用 UDC 列表："
    ls /sys/class/udc/
    exit 1
fi

UDC_NAME="$1"
CONFIGFS_HOME="/sys/kernel/config/usb_gadget"
GADGET_NAME="g_${UDC_NAME##*:}"

echo "--- 开始配置 USB CDC ACM Gadget ---"
echo "UDC: ${UDC_NAME}, Gadget Name: ${GADGET_NAME}"

# 1. 清理旧 Gadget
cd ${CONFIGFS_HOME}
if [ -d "${GADGET_NAME}" ]; then
    echo "发现旧 Gadget，正在清理..."
    echo "" > ${GADGET_NAME}/UDC 2>/dev/null

    rm -f ${GADGET_NAME}/configs/c.1/acm.usb0 2>/dev/null

    rmdir ${GADGET_NAME}/configs/c.1/strings/0x409 2>/dev/null
    rmdir ${GADGET_NAME}/configs/c.1 2>/dev/null
    rmdir ${GADGET_NAME}/functions/acm.usb0 2>/dev/null
    rmdir ${GADGET_NAME}/strings/0x409 2>/dev/null
    rmdir ${GADGET_NAME} 2>/dev/null
fi

# 2. 创建 Gadget 根目录
mkdir -p ${GADGET_NAME}
cd ${GADGET_NAME}

# 3. 设备描述符
echo "0x1d6b" > idVendor          # Linux Foundation
echo "0x0104" > idProduct         # CDC ACM
echo "0x0100" > bcdDevice
echo "0x0200" > bcdUSB

mkdir -p strings/0x409
echo "666666"       > strings/0x409/serialnumber
echo "linkedsemi"   > strings/0x409/manufacturer
echo "CDC ACM Demo" > strings/0x409/product

# 4. 创建 CDC ACM 功能
mkdir -p functions/acm.usb0

# 5. 创建配置
mkdir -p configs/c.1/strings/0x409
echo "Config 1: CDC ACM" > configs/c.1/strings/0x409/configuration
echo 0xc0 > configs/c.1/bmAttributes
echo 0 > configs/c.1/MaxPower

ln -s functions/acm.usb0 configs/c.1/

# 6. 绑定 UDC
echo "尝试绑定到 UDC: ${UDC_NAME}..."
if [ -e "/sys/class/udc/${UDC_NAME}" ]; then
    echo "${UDC_NAME}" > UDC
    if [ $? -eq 0 ]; then
        echo "成功！CDC ACM 设备已上线 (/dev/ttyGS0)"
    else
        echo "错误：绑定 UDC 失败，请检查 dmesg"
    fi
else
    echo "错误：找不到 UDC [${UDC_NAME}]"
    echo "可用 UDC 列表："
    ls /sys/class/udc/
fi