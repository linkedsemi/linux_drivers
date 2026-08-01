#!/bin/bash

if [ -z "$1" ]; then
    echo "用法: $0 <UDC_NAME>"
    ls /sys/class/udc/
    exit 1
fi

UDC_NAME="$1"
CONFIGFS_HOME="/sys/kernel/config/usb_gadget"
GADGET_NAME="g_${UDC_NAME##*:}"

echo "--- 配置 USB HID Keyboard Gadget ---"
echo "UDC: ${UDC_NAME}, Gadget: ${GADGET_NAME}"

cd ${CONFIGFS_HOME}

# 清理旧 Gadget
if [ -d "${GADGET_NAME}" ]; then
    echo "" > ${GADGET_NAME}/UDC 2>/dev/null
    rm -f ${GADGET_NAME}/configs/c.1/hid.usb0
    rmdir ${GADGET_NAME}/configs/c.1/strings/0x409 2>/dev/null
    rmdir ${GADGET_NAME}/configs/c.1 2>/dev/null
    rmdir ${GADGET_NAME}/functions/hid.usb0 2>/dev/null
    rmdir ${GADGET_NAME}/strings/0x409 2>/dev/null
    rmdir ${GADGET_NAME} 2>/dev/null
fi

# 创建 Gadget
mkdir -p ${GADGET_NAME}
cd ${GADGET_NAME}

echo 0x1d6b > idVendor
echo 0x0104 > idProduct
echo 0x0100 > bcdDevice
echo 0x0200 > bcdUSB

mkdir -p strings/0x409
echo "666666" > strings/0x409/serialnumber
echo "linkedsemi" > strings/0x409/manufacturer
echo "pcie vhub keyboard" > strings/0x409/product

# HID Keyboard Function
mkdir -p functions/hid.usb0
echo 1 > functions/hid.usb0/protocol     # Keyboard
echo 1 > functions/hid.usb0/subclass     # Boot
echo 8 > functions/hid.usb0/report_length
echo 0 > functions/hid.usb0/no_out_endpoint

# HID Report Descriptor
echo -ne \
'\x05\x01\x09\x06\xa1\x01\x05\x07\x19\xe0\x29\xe7\x15\x00\x25\x01\x75\x01\x95\x08\x81\x02'\
'\x95\x01\x75\x08\x81\x03\x95\x05\x75\x01\x05\x08\x19\x01\x29\x05\x91\x02'\
'\x95\x01\x75\x03\x91\x03\x95\x06\x75\x08\x15\x00\x25\x65\x05\x07\x19\x00\x29\x65\x81\x00\xc0' \
> functions/hid.usb0/report_desc

# 配置
mkdir -p configs/c.1/strings/0x409
echo "Config 1: HID Keyboard" > configs/c.1/strings/0x409/configuration
ln -s functions/hid.usb0 configs/c.1/

# 绑定
echo "${UDC_NAME}" > UDC
echo "HID 键盘已上线：/dev/hidg0"
