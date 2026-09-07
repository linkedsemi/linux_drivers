#!/bin/bash

# --------------------------
# 单 UDC 上的 USB HID 复合设备
#   一个 port 同时挂载鼠标 + 键盘
# --------------------------

# 用法: ./setup_hid_composite.sh <UDC_NAME>
# 示例: ./setup_hid_composite.sh pcie-vhub:p1
if [ -z "$1" ]; then
    echo "用法: $0 <UDC_NAME>"
    echo "示例: $0 pcie-vhub:p1"
    echo
    echo "可用 UDC 列表："
    ls /sys/class/udc/ 2>/dev/null || true
    exit 1
fi

UDC_NAME="$1"
CONFIGFS_HOME="/sys/kernel/config/usb_gadget"
GADGET_NAME="g_${UDC_NAME##*:}"

# 这里先创建 mouse，再创建 keyboard。
# f_hid 会按实例创建顺序分配 /dev/hidg0、/dev/hidg1：
#   /dev/hidg0 -> mouse
#   /dev/hidg1 -> keyboard
MOUSE_FUNC="hid.usb0"
KEYBOARD_FUNC="hid.usb1"

MOUSE_REPORT_DESC='\x05\x01\x09\x02\xa1\x01\x09\x01\xa1\x00\x05\x09\x19\x01\x29\x03\x15\x00\x25\x01\x95\x03\x75\x01\x81\x02\x95\x01\x75\x05\x81\x03\x05\x01\x09\x30\x09\x31\x15\x81\x25\x7f\x75\x08\x95\x02\x81\x06\xc0\xc0'
KEYBOARD_REPORT_DESC='\x05\x01\x09\x06\xa1\x01\x05\x07\x19\xe0\x29\xe7\x15\x00\x25\x01\x75\x01\x95\x08\x81\x02\x95\x01\x75\x08\x81\x03\x95\x05\x75\x01\x05\x08\x19\x01\x29\x05\x91\x02\x95\x01\x75\x03\x91\x03\x95\x06\x75\x08\x15\x00\x25\x65\x05\x07\x19\x00\x29\x65\x81\x00\xc0'

echo "--- 开始配置 USB HID 复合设备 ---"
echo "UDC: ${UDC_NAME}, Gadget Name: ${GADGET_NAME}"

cd "${CONFIGFS_HOME}" || exit 1

# 1. 清理旧 Gadget
if [ -d "${GADGET_NAME}" ]; then
    echo "发现旧 Gadget，正在清理..."
    echo "" > "${GADGET_NAME}/UDC" 2>/dev/null || true

    rm -f "${GADGET_NAME}/configs/c.1/${MOUSE_FUNC}" 2>/dev/null || true
    rm -f "${GADGET_NAME}/configs/c.1/${KEYBOARD_FUNC}" 2>/dev/null || true
    rmdir "${GADGET_NAME}/configs/c.1/strings/0x409" 2>/dev/null || true
    rmdir "${GADGET_NAME}/configs/c.1" 2>/dev/null || true
    rmdir "${GADGET_NAME}/functions/${MOUSE_FUNC}" 2>/dev/null || true
    rmdir "${GADGET_NAME}/functions/${KEYBOARD_FUNC}" 2>/dev/null || true
    rmdir "${GADGET_NAME}/strings/0x409" 2>/dev/null || true
    rmdir "${GADGET_NAME}" 2>/dev/null || true
fi

# 2. 创建 Gadget
mkdir -p "${GADGET_NAME}"
cd "${GADGET_NAME}" || exit 1

echo "0x1d6b" > idVendor
echo "0x0104" > idProduct
echo "0x0100" > bcdDevice
echo "0x0200" > bcdUSB

mkdir -p strings/0x409
echo "666666" > strings/0x409/serialnumber
echo "linkedsemi" > strings/0x409/manufacturer
echo "pcie vhub HID composite" > strings/0x409/product

# 3. Mouse HID Function
mkdir -p "functions/${MOUSE_FUNC}"
echo 2 > "functions/${MOUSE_FUNC}/protocol"
echo 1 > "functions/${MOUSE_FUNC}/subclass"
echo 8 > "functions/${MOUSE_FUNC}/report_length"
echo 1 > "functions/${MOUSE_FUNC}/no_out_endpoint"
printf '%b' "${MOUSE_REPORT_DESC}" > "functions/${MOUSE_FUNC}/report_desc"

# 4. Keyboard HID Function
mkdir -p "functions/${KEYBOARD_FUNC}"
echo 1 > "functions/${KEYBOARD_FUNC}/protocol"
echo 1 > "functions/${KEYBOARD_FUNC}/subclass"
echo 8 > "functions/${KEYBOARD_FUNC}/report_length"
echo 0 > "functions/${KEYBOARD_FUNC}/no_out_endpoint"
printf '%b' "${KEYBOARD_REPORT_DESC}" > "functions/${KEYBOARD_FUNC}/report_desc"

# 5. 创建配置，并把两个 function 挂到同一个 configuration
mkdir -p configs/c.1/strings/0x409
echo "Config 1: HID Mouse + Keyboard" > configs/c.1/strings/0x409/configuration
echo 250 > configs/c.1/MaxPower

ln -s "functions/${MOUSE_FUNC}" "configs/c.1/${MOUSE_FUNC}"
ln -s "functions/${KEYBOARD_FUNC}" "configs/c.1/${KEYBOARD_FUNC}"

# 6. 绑定到 UDC
echo "尝试绑定到 UDC: ${UDC_NAME}..."
if [ -e "/sys/class/udc/${UDC_NAME}" ]; then
    echo "${UDC_NAME}" > UDC
    if [ $? -eq 0 ]; then
        sleep 1
        echo "成功！复合 HID 设备已上线。"
        echo
        echo "设备节点映射（按创建顺序）："
        echo "  /dev/hidg0 -> Mouse"
        echo "  /dev/hidg1 -> Keyboard"
        echo
        echo "当前 HID 设备："
        ls -l /dev/hidg* 2>/dev/null || true
    else
        echo "错误：绑定 UDC 失败，请检查 dmesg。"
        exit 1
    fi
else
    echo "错误：找不到 UDC [${UDC_NAME}]"
    echo "可用 UDC 列表："
    ls /sys/class/udc/ 2>/dev/null || true
    exit 1
fi
