#!/bin/bash
# USB CDC NCM Gadget 配置脚本（板子 Gadget 侧）
# 用法: ./setup_cdc_ncm.sh <UDC_NAME> [GADGET_IP]
# 示例: ./setup_cdc_ncm.sh "ls-vhub:p1"
#       ./setup_cdc_ncm.sh "ls-vhub:p1" 172.20.1.1

set -euo pipefail

if [ $# -lt 1 ]; then
    echo "用法: $0 <UDC_NAME> [GADGET_IP]"
    echo "示例: $0 'ls-vhub:p1'"
    echo "      $0 'ls-vhub:p1' 172.20.1.1"
    echo ""
    echo "可用 UDC 列表："
    ls /sys/class/udc/ 2>/dev/null || true
    exit 1
fi

UDC_NAME="$1"

# ---------------------------------------------------------
# 1. 动态提取端口号 (如从 "ls-vhub:p1" 中提取数字 "1")
# ---------------------------------------------------------
PORT_NUM=$(echo "${UDC_NAME}" | grep -o '[0-9]\+$' || echo "0")

# 如果用户输入了自定义 IP 则使用用户 IP，否则根据端口号自动计算网段
# p0 -> 172.20.0.1, p1 -> 172.20.1.1, p2 -> 172.20.2.1 ...
DEFAULT_IP="172.20.${PORT_NUM}.1"
GADGET_IP="${2:-${DEFAULT_IP}}"

CONFIGFS_HOME="/sys/kernel/config/usb_gadget"
GADGET_NAME="g_ncm_p${PORT_NUM}"

# ---------------------------------------------------------
# 2. 核心修复：根据端口号生成【唯一网卡名】与【唯一 MAC 地址】
#    解决多端口冲突、IP 绑定错误与 PC 侧 MAC 混淆问题
# ---------------------------------------------------------
IFNAME="usb${PORT_NUM}"

# MAC 后两位根据端口号动态生成 (例如 p1 -> c3/c4, p2 -> d3/d4)
HOST_MAC_HEX=$(printf "%02x" $((0xc3 + PORT_NUM)))
DEV_MAC_HEX=$(printf "%02x" $((0xc4 + PORT_NUM)))
HOST_MAC="42:67:89:a1:b2:${HOST_MAC_HEX}"
DEV_MAC="42:67:89:a1:b2:${DEV_MAC_HEX}"

# 动态计算子网与广播地址 (假设 24 位掩码)
SUBNET_PREFIX="${GADGET_IP%.*}"
BROADCAST_IP="${SUBNET_PREFIX}.255"

echo "--- 开始配置 USB CDC NCM Gadget ---"
echo "UDC:            ${UDC_NAME}"
echo "Port Num:       ${PORT_NUM}"
echo "Gadget name:    ${GADGET_NAME}"
echo "Gadget IP:      ${GADGET_IP}"
echo "Interface:      ${IFNAME}"
echo "Host MAC:       ${HOST_MAC}"
echo "Dev MAC:        ${DEV_MAC}"

# --------------------------
# 清理当前 Gadget 节点
# --------------------------
if [ -d "${CONFIGFS_HOME}/${GADGET_NAME}" ]; then
    echo "发现已存在的节点 [${GADGET_NAME}]，正在清理旧状态..."
    cd "${CONFIGFS_HOME}/${GADGET_NAME}"
    
    # 清空 UDC 绑定，触发 USB Link Disconnect
    [ -f "UDC" ] && echo "" > UDC 2>/dev/null || true
    sleep 0.2

    # 解绑软链接与删除目录
    rm -f  "configs/c.1/ncm.${IFNAME}" 2>/dev/null || true
    rm -f  configs/c.1/ncm.* 2>/dev/null || true
    rmdir configs/c.1/strings/0x409 2>/dev/null || true
    rmdir configs/c.1 2>/dev/null || true
    rmdir "functions/ncm.${IFNAME}" 2>/dev/null || true
    rmdir functions/ncm.* 2>/dev/null || true
    rmdir strings/0x409 2>/dev/null || true
    cd "${CONFIGFS_HOME}"
    rmdir "${GADGET_NAME}" 2>/dev/null || true
    sleep 0.3
fi

# --------------------------
# 创建 Gadget
# --------------------------
cd "${CONFIGFS_HOME}"
mkdir -p "${GADGET_NAME}"
cd "${GADGET_NAME}"

echo 0x1d6b > idVendor
echo 0x0104 > idProduct
echo 0x0100 > bcdDevice
echo 0x0200 > bcdUSB

mkdir -p strings/0x409
echo "66666${PORT_NUM}"   > strings/0x409/serialnumber
echo "linkedsemi"          > strings/0x409/manufacturer
echo "CDC NCM NIC p${PORT_NUM}" > strings/0x409/product

# --------------------------
# NCM Function & MAC 设定
# --------------------------
mkdir -p "functions/ncm.${IFNAME}"

# 写入固定的 MAC 地址
echo "${HOST_MAC}" > "functions/ncm.${IFNAME}/host_addr"
echo "${DEV_MAC}"  > "functions/ncm.${IFNAME}/dev_addr"

echo 1500 > "functions/ncm.${IFNAME}/max_segment_size" 2>/dev/null || true
echo 1 > "functions/ncm.${IFNAME}/qmult" 2>/dev/null || true

# --------------------------
# Config
# --------------------------
mkdir -p configs/c.1/strings/0x409
echo "Config 1: CDC NCM Port ${PORT_NUM}" > configs/c.1/strings/0x409/configuration
echo 0xC0 > configs/c.1/bmAttributes
echo 0 > configs/c.1/MaxPower

ln -sfn "$(pwd)/functions/ncm.${IFNAME}" "configs/c.1/ncm.${IFNAME}"

# --------------------------
# 绑定 UDC
# --------------------------
if [ ! -e "/sys/class/udc/${UDC_NAME}" ]; then
    echo "错误：找不到 UDC [${UDC_NAME}]" >&2
    ls /sys/class/udc/ >&2 || true
    exit 1
fi

echo "${UDC_NAME}" > UDC

# --------------------------
# 配置板子网卡 IP 与内核参数
# --------------------------
echo "等待网卡 ${IFNAME} 就绪..."
for i in $(seq 1 30); do
    if ip link show "${IFNAME}" >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done

if ! ip link show "${IFNAME}" >/dev/null 2>&1; then
    echo "错误：网卡 ${IFNAME} 未出现，请检查 dmesg" >&2
    exit 1
fi

# 1. 关闭 IPv6 DAD 避免握手初期阻塞，放行内核 ARP 包
sysctl -w "net.ipv6.conf.${IFNAME}.accept_dad=0" 2>/dev/null || true
sysctl -w "net.ipv4.conf.${IFNAME}.rp_filter=0" 2>/dev/null || true

# 2. 刷新清理接口旧 IP
ip addr flush dev "${IFNAME}" 2>/dev/null || true

# 3. 分配 IP、设置动态广播地址并拉起网卡
ip addr add "${GADGET_IP}/24" broadcast "${BROADCAST_IP}" dev "${IFNAME}" 2>/dev/null || true
ip link set "${IFNAME}" mtu 1500 up

echo "✅ NCM 网卡已上线: ${IFNAME}  IP: ${GADGET_IP}/24 (Broadcast: ${BROADCAST_IP})"

# --------------------------
# 启动 BusyBox udhcpd 为 PC 分配 IP
# --------------------------
if command -v udhcpd >/dev/null 2>&1 || command -v busybox >/dev/null 2>&1; then
    echo "启动 udhcpd 服务..."
    
    mkdir -p /var/lib/misc /tmp
    touch /var/lib/misc/udhcpd.leases

    UDHCPD_CONF="/tmp/udhcpd_${IFNAME}.conf"
    cat <<EOF > "${UDHCPD_CONF}"
start      ${SUBNET_PREFIX}.50
end        ${SUBNET_PREFIX}.150
interface  ${IFNAME}
max_leases 10
option     subnet    255.255.255.0
option     router    ${GADGET_IP}
option     lease     86400
EOF

    # 仅清理绑定了当前 UDHCPD_CONF 配置文件/接口的旧进程，不误杀其他端口的 DHCP
    if command -v pkill >/dev/null 2>&1; then
        pkill -f "udhcpd.*${UDHCPD_CONF}" 2>/dev/null || true
    else
        killall udhcpd 2>/dev/null || true
    fi

    # 启动 DHCP 服务
    if command -v udhcpd >/dev/null 2>&1; then
        udhcpd -S "${UDHCPD_CONF}" 2>/dev/null || true
    else
        busybox udhcpd -S "${UDHCPD_CONF}" 2>/dev/null || true
    fi
    
    echo "✅ DHCP 服务已后台运行 (网卡: ${IFNAME}, 范围: ${SUBNET_PREFIX}.50 - ${SUBNET_PREFIX}.150)"
else
    echo "⚠️ 提示：板子上未找到 udhcpd 命令，请在 PC 端手动配置静态 IP"
fi

echo "✅ 配置完成，USB CDC NCM [${UDC_NAME}] 已成功拉起！"