#!/bin/bash

# 检查是否输入了参数
if [ -z "$1" ]; then
    echo "用法: $0 <设备名>"
    echo "示例: $0 hidg0"
    exit 1
fi

HID_DEV="/dev/$1"

# 检查设备是否存在
if [ ! -c "$HID_DEV" ]; then
    echo "错误: 设备 $HID_DEV 不存在或无访问权限。"
    exit 1
fi

echo "使用设备: $HID_DEV"
echo "3 秒后开始输入..."
sleep 3

send_report() {
    /usr/bin/printf "\\x$1\\x00\\x$2\\x00\\x00\\x00\\x00\\x00" > "$HID_DEV"
}

send_key() {
    send_report 00 "$1"
    usleep 20000
    send_report 00 00
    usleep 20000
}

# 示例输入: hello world
for key in 0b 08 0f 0f 12 2c 1a 12 15 0f 07; do
    send_key $key
done

echo "完成"
