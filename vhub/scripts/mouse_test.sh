#!/bin/sh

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
    btn=$1
    dx=$2
    dy=$3
    
    # BusyBox 的 printf 支持 $(( )) 算术运算和 & 0xff 位运算
    hex_btn=$(printf "%02x" $((btn & 0xff)))
    hex_dx=$(printf "%02x" $((dx & 0xff)))
    hex_dy=$(printf "%02x" $((dy & 0xff)))

    printf "\\x$hex_btn\\x$hex_dx\\x$hex_dy" > "$HID_DEV"
}

# -----------------------------------
# 动作函数库
# -----------------------------------

# 向右滑动
slide_right() {
    echo ">>> 向右滑动"
    i=0
    while [ $i -lt 20 ]; do
        send_report 0 10 0
        # BusyBox 的 sleep 通常支持小数（如 0.01），如果报错请改为 sleep 1
        sleep 0.01
        i=$((i + 1))
    done
}

# 向左滑动
slide_left() {
    echo ">>> 向左滑动"
    i=0
    while [ $i -lt 20 ]; do
        send_report 0 -10 0
        sleep 0.01
        i=$((i + 1))
    done
}

# 画圆动作
draw_circle() {
    echo ">>> 开始画圆"
    
    # 用空格分隔的字符串代替 Bash 数组
    dx_list="0 3 7 10 10 10 7 3 0 -3 -7 -10 -10 -10 -7 -3"
    dy_list="10 10 7 3 0 -3 -7 -10 -10 -10 -7 -3 0 3 7 10"

    # 在 BusyBox 中通过循环和 awk 模拟数组遍历
    idx=1
    while [ $idx -le 16 ]; do
        # 巧妙利用 awk 提取字符串中第 idx 个位置的数字
        curr_dx=$(echo $dx_list | awk "{print \$$idx}")
        curr_dy=$(echo $dy_list | awk "{print \$$idx}")

        send_report 0 $curr_dx $curr_dy
        sleep 0.02
        idx=$((idx + 1))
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