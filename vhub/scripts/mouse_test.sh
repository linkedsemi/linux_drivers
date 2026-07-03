#!/bin/bash

# 1. 检查参数：如果没有输入参数，显示用法并退出
if [ -z "$1" ]; then
    echo "--------------------------------------------"
    echo "错误: 请指定 HID 设备名！"
    echo "用法: $0 <设备名>  (例如: $0 hidg0)"
    echo "--------------------------------------------"
    exit 1
fi

HID_DEV="/dev/$1"

# 2. 检查设备：判断字符设备是否存在
if [ ! -c "$HID_DEV" ]; then
    echo "错误: 设备 $HID_DEV 不存在或权限不足。"
    echo "请检查设备名是否正确，或者尝试使用 sudo 运行。"
    exit 1
fi

# -----------------------------------
# 发送 HID report (核心转换函数)
# -----------------------------------
send_report() {
    local btn=$1
    local dx=$2
    local dy=$3
    
    # 巧妙处理负数：通过与 0xff 做位与运算，将负数转为 8 位补码十六进制
    local hex_btn=$(printf "%02x" $((btn & 0xff)))
    local hex_dx=$(printf "%02x" $((dx & 0xff)))
    local hex_dy=$(printf "%02x" $((dy & 0xff)))

    /usr/bin/printf "\x$hex_btn\x$hex_dx\x$hex_dy" > "$HID_DEV"
}

# -----------------------------------
# 动作函数库
# -----------------------------------

# 向右滑动
slide_right() {
    echo ">>> 向右滑动"
    for ((i=0; i<20; i++)); do
        send_report 0 10 0
        usleep 10000
    done
}

# 向左滑动
slide_left() {
    echo ">>> 向左滑动"
    for ((i=0; i<20; i++)); do
        send_report 0 -10 0
        usleep 10000
    done
}

# 画圆动作
draw_circle() {
    echo ">>> 开始画圆"
    # 预设的 X/Y 位移序列，模拟 16 个点构成的圆轨迹
    local dx_arr=(0 3 7 10 10 10 7 3 0 -3 -7 -10 -10 -10 -7 -3)
    local dy_arr=(10 10 7 3 0 -3 -7 -10 -10 -10 -7 -3 0 3 7 10)

    for ((i=0; i<16; i++)); do
        send_report 0 ${dx_arr[i]} ${dy_arr[i]}
        usleep 20000
    done
}

# -----------------------------------
# 主程序流程
# -----------------------------------
echo "已指定设备: $HID_DEV"
echo "测试将在 3 秒后开始，请注意 Host 端的鼠标光标..."
sleep 3

# 1. 右移
slide_right
sleep 1

# 2. 左移
slide_left
sleep 1

# 3. 画圆
draw_circle

# 4. 归零（结束时发送空包，防止光标漂移）
send_report 0 0 0

echo "所有测试动作已完成！"


