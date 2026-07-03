#!/bin/bash

# --------------------------
# 参数化 USB HID Gadget 脚本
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
# 自动生成 Gadget 名，保证唯一
GADGET_NAME="g_${UDC_NAME##*:}"   # p1 -> g_p1, p2 -> g_p2

echo "--- 开始配置 USB HID Gadget ---"
echo "UDC: ${UDC_NAME}, Gadget Name: ${GADGET_NAME}"

# 1. 清理旧 Gadget
cd ${CONFIGFS_HOME}
if [ -d "${GADGET_NAME}" ]; then
    echo "发现旧 Gadget，正在清理..."
    echo "" > ${GADGET_NAME}/UDC 2>/dev/null
    rm -f ${GADGET_NAME}/configs/c.1/hid.usb0 2>/dev/null
    rmdir ${GADGET_NAME}/configs/c.1/strings/0x409 2>/dev/null
    rmdir ${GADGET_NAME}/configs/c.1 2>/dev/null
    rmdir ${GADGET_NAME}/functions/hid.usb0 2>/dev/null
    rmdir ${GADGET_NAME}/strings/0x409 2>/dev/null
    rmdir ${GADGET_NAME} 2>/dev/null
fi

# 2. 创建 Gadget 根目录
mkdir -p ${GADGET_NAME}
cd ${GADGET_NAME}

# 3. 设置设备身份信息
echo "0x1d6b" > idVendor
echo "0x0104" > idProduct
echo "0x0100" > bcdDevice
echo "0x0200" > bcdUSB
mkdir -p strings/0x409
echo "666666" > strings/0x409/serialnumber
echo "linkedsemi"   > strings/0x409/manufacturer
echo "pcie vhub" > strings/0x409/product

# 4. 创建 HID 功能
mkdir -p functions/hid.usb0
echo 2 > functions/hid.usb0/protocol
echo 1 > functions/hid.usb0/subclass
echo 8 > functions/hid.usb0/report_length
echo 1 > functions/hid.usb0/no_out_endpoint
echo -ne \\x05\\x01\\x09\\x02\\xa1\\x01\\x09\\x01\\xa1\\x00\\x05\\x09\\x19\\x01\\x29\\x03\\x15\\x00\\x25\\x01\\x95\\x03\\x75\\x01\\x81\\x02\\x95\\x01\\x75\\x05\\x81\\x03\\x05\\x01\\x09\\x30\\x09\\x31\\x15\\x81\\x25\\x7f\\x75\\x08\\x95\\x02\\x81\\x06\\xc0\\xc0 > functions/hid.usb0/report_desc

# 5. 创建配置
mkdir -p configs/c.1/strings/0x409
echo "Config 1: HID Mouse" > configs/c.1/strings/0x409/configuration
echo 0xC0 > configs/c.1/bmAttributes
echo 0 > configs/c.1/MaxPower
ln -s functions/hid.usb0 configs/c.1/

# 6. 绑定到 UDC
echo "尝试绑定到 UDC: ${UDC_NAME}..."
if [ -e "/sys/class/udc/${UDC_NAME}" ]; then
    echo "${UDC_NAME}" > UDC
    if [ $? -eq 0 ]; then
        echo "成功！HID 设备已上线 (/dev/hidg0)。"
    else
        echo "错误：绑定 UDC 失败，请检查 dmesg。"
    fi
else
    echo "错误：找不到 UDC [${UDC_NAME}]"
    echo "可用 UDC 列表："
    ls /sys/class/udc/
fi
