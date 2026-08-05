#!/bin/bash
# USB Mass Storage (U盘) Host 侧测试脚本
# 用法: ./msc_test.sh <BLOCK_DEV>
# 示例: ./msc_test.sh /dev/sdb
#       ./msc_test.sh sdb

set -euo pipefail

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

PASS=0
FAIL=0

pass() {
    echo -e "${GREEN}[PASS]${NC} $*"
    PASS=$((PASS + 1))
}

fail() {
    echo -e "${RED}[FAIL]${NC} $*"
    FAIL=$((FAIL + 1))
}

info()  { echo -e "${BLUE}[INFO]${NC} $*"; }
warn()  { echo -e "${YELLOW}[WARN]${NC} $*"; }

banner() {
    echo ""
    echo "============================================"
    echo "  $*"
    echo "============================================"
}

file_md5() { md5sum "$1" | awk '{print $1}'; }

# 检查是否为 root
check_root() {
    if [ "$(id -u)" -ne 0 ]; then
        warn "部分测试需要 root 权限，建议使用 sudo 运行"
        return 1
    fi
    return 0
}

# 解析为完整设备路径
resolve_dev() {
    local dev="$1"
    case "${dev}" in
        /dev/*) echo "${dev}" ;;
        *)      echo "/dev/${dev}" ;;
    esac
}

# ------------------------------------------------------------------
# 主测试流程
# ------------------------------------------------------------------
main() {
    if [ $# -lt 1 ]; then
        echo "用法: $0 <BLOCK_DEV>"
        echo "示例: $0 /dev/sdb"
        echo ""
        echo "当前可用块设备:"
        lsblk -d -o NAME,SIZE,TRAN,MODEL 2>/dev/null | head -20 || true
        exit 1
    fi

    local block_dev
    block_dev=$(resolve_dev "$1")

    banner "USB MSC (U盘) Host 侧测试"
    info "目标设备: ${block_dev}"

    check_root

    # ---- 1. 检查设备是否存在 ----
    if [ ! -b "${block_dev}" ]; then
        fail "块设备不存在: ${block_dev}"
        echo ""
        info "当前可用块设备:"
        lsblk -d -o NAME,SIZE,TRAN,MODEL 2>/dev/null | head -20 || true
        exit 1
    fi
    pass "块设备存在: ${block_dev}"

    # ---- 2. 设备信息 ----
    info "设备详情:"
    lsblk "${block_dev}" -o NAME,SIZE,TYPE,MOUNTPOINT,LABEL,MODEL 2>/dev/null || true
    echo ""

    local dev_size
    dev_size=$(lsblk -b -d -o SIZE "${block_dev}" 2>/dev/null | tail -1)
    local dev_size_mb=$((dev_size / 1024 / 1024))
    info "设备容量: ${dev_size_mb}MB"

    if [ "${dev_size_mb}" -lt 1 ]; then
        fail "设备容量异常: ${dev_size_mb}MB"
        exit 1
    fi
    pass "设备容量正常: ${dev_size_mb}MB"

    # ---- 3. 分区检测 ----
    info "检测分区..."
    local test_dev="${block_dev}"
    for p in $(ls "${block_dev}"* 2>/dev/null || true); do
        [ "${p}" = "${block_dev}" ] && continue
        local p_size
        p_size=$(lsblk -b -d -o SIZE "${p}" 2>/dev/null | tail -1)
        info "  分区: ${p} ($((p_size / 1024 / 1024))MB)"
        test_dev="${p}"
    done
    info "测试目标: ${test_dev}"

    # ---- 4. 原始读取测试 ----
    banner "读取测试"
    local read_file="/tmp/msc_test_read_$$.bin"
    if dd if="${test_dev}" of="${read_file}" bs=1M count=4 status=none 2>/dev/null; then
        local actual_size
        actual_size=$(stat -c%s "${read_file}" 2>/dev/null || echo "0")
        if [ "${actual_size}" -ge 4194304 ]; then
            pass "原始读取成功: ${actual_size} bytes"
        else
            fail "读取数据量不足: ${actual_size} bytes"
        fi
    else
        fail "原始读取失败"
    fi
    rm -f "${read_file}"

    # ---- 5. 检测已有挂载 ----
    banner "挂载/卸载测试"

    # 检测设备是否已被挂载（记录原始挂载点，测试结束后恢复）
    local orig_mnt=""
    orig_mnt=$(findmnt -n -o TARGET "${test_dev}" 2>/dev/null || true)
    if [ -n "${orig_mnt}" ]; then
        info "设备已挂载于: ${orig_mnt}，先卸载..."
        umount "${test_dev}" 2>/dev/null || true
    fi

    # 检测文件系统类型
    local fstype=""
    fstype=$(blkid -s TYPE -o value "${test_dev}" 2>/dev/null || true)
    if [ -z "${fstype}" ]; then
        # 回退：假设 vfat
        fstype="vfat"
    fi
    info "文件系统类型: ${fstype}"

    local mnt="/tmp/msc_test_mnt_$$"
    mkdir -p "${mnt}"

    # 只读挂载
    local mount_err
    mount_err=$(mount -t "${fstype}" -o ro "${test_dev}" "${mnt}" 2>&1) || true
    if ! mountpoint -q "${mnt}" 2>/dev/null; then
        warn "只读挂载失败: ${mount_err}"
        warn "尝试 fsck 检测..."
        fsck.vfat -n "${test_dev}" 2>/dev/null || dosfsck -n "${test_dev}" 2>/dev/null || true
        fail "挂载失败: ${test_dev}"
        rmdir "${mnt}" 2>/dev/null || true
        # 恢复原始挂载
        [ -n "${orig_mnt}" ] && mount -t "${fstype}" "${test_dev}" "${orig_mnt}" 2>/dev/null || true
        banner "测试汇总"
        echo "通过: ${PASS}  失败: ${FAIL}"
        exit 1
    fi
    pass "只读挂载成功"

    info "挂载点内容:"
    ls -la "${mnt}" 2>/dev/null | head -20
    umount "${mnt}" 2>/dev/null || true

    # 可写挂载
    mount_err=$(mount -t "${fstype}" "${test_dev}" "${mnt}" 2>&1) || true
    if ! mountpoint -q "${mnt}" 2>/dev/null; then
        warn "可写挂载失败: ${mount_err}，仅完成只读测试"
        rmdir "${mnt}" 2>/dev/null || true
        # 恢复原始挂载
        [ -n "${orig_mnt}" ] && mount -t "${fstype}" "${test_dev}" "${orig_mnt}" 2>/dev/null || true
        banner "测试汇总"
        echo "通过: ${PASS}  失败: ${FAIL}"
        exit $(( FAIL > 0 ? 1 : 0 ))
    fi
    pass "可写挂载成功"

    # ---- 6. 写入测试 ----
    banner "写入测试"
    local test_file="${mnt}/.msc_test_$$.bin"

    if dd if=/dev/urandom of="${test_file}" bs=1M count=8 status=none 2>/dev/null \
        && [ -f "${test_file}" ] \
        && [ "$(stat -c%s "${test_file}" 2>/dev/null || echo 0)" -eq 8388608 ]; then
        pass "测试文件写入成功 (8MB)"
    else
        fail "测试文件写入失败"
    fi

    # ---- 7. 数据完整性测试 (umount → remount → 校验) ----
    banner "数据完整性测试"

    if [ -f "${test_file}" ]; then
        # 保存本地副本
        cp "${test_file}" "/tmp/msc_test_orig_$$.bin" 2>/dev/null || true
        local orig_md5
        orig_md5=$(file_md5 "/tmp/msc_test_orig_$$.bin" 2>/dev/null || echo "")

        # sync → umount → remount
        sync
        umount "${mnt}" 2>/dev/null || true
        sleep 1
        mount "${test_dev}" "${mnt}" 2>/dev/null || true

        local remount_file="${mnt}/.msc_test_$$.bin"
        if [ -f "${remount_file}" ]; then
            cp "${remount_file}" "/tmp/msc_test_verify_$$.bin" 2>/dev/null || true
            local verify_md5
            verify_md5=$(file_md5 "/tmp/msc_test_verify_$$.bin" 2>/dev/null || echo "")

            if [ -n "${orig_md5}" ] && [ "${orig_md5}" = "${verify_md5}" ]; then
                pass "数据完整性校验通过 (MD5: ${orig_md5})"
            else
                fail "数据完整性校验失败 (orig: ${orig_md5} != verify: ${verify_md5})"
            fi
            rm -f "/tmp/msc_test_verify_$$.bin"
        else
            fail "remount 后找不到测试文件"
        fi
        rm -f "/tmp/msc_test_orig_$$.bin"
    else
        warn "跳过数据完整性测试（无测试文件）"
    fi

    # 清理测试文件
    rm -f "${mnt}/.msc_test_$$.bin" 2>/dev/null || true

    # ---- 8. 性能测试 ----
    banner "性能测试"

    # 先清理测试文件（保留挂载）
    rm -f "${mnt}/.msc_test_$$.bin" 2>/dev/null || true

    local perf_log="/tmp/msc_perf_$$.log"

    # 辅助函数：运行 fio，同时把输出存入 $perf_log 供结尾汇总
    perf_run() {
        local label="$1"; shift
        echo "PERF:${label}" >> "${perf_log}"
        fio "$@" 2>&1 | tee -a "${perf_log}"
        echo "" | tee -a "${perf_log}"
    }

    if command -v fio >/dev/null 2>&1; then

        # --- fio 裸设备读取（direct=1，完全绕过缓存）---
        info "卸载设备以进行裸设备读取测试..."
        umount "${mnt}" 2>/dev/null || true

        perf_run "seq-read (raw,direct=1)" \
            --name=seq-read --filename="${test_dev}" \
            --rw=read --direct=1 --bs=1M --size=8M \
            --iodepth=1 --ioengine=psync --group_reporting

        perf_run "rand-read (raw,direct=1)" \
            --name=rand-read --filename="${test_dev}" \
            --rw=randread --direct=1 --bs=4k --size=4M \
            --iodepth=1 --ioengine=psync --group_reporting

        # 重新挂载，做文件级写入测试
        mount -t "${fstype}" "${test_dev}" "${mnt}" 2>/dev/null || true

        if mountpoint -q "${mnt}" 2>/dev/null; then
            perf_run "seq-write (file,end_fsync)" \
                --name=seq-write --filename="${mnt}/.fio_test" \
                --rw=write --end_fsync=1 --bs=1M --size=8M \
                --iodepth=1 --ioengine=psync --group_reporting

            perf_run "rand-write (file,end_fsync)" \
                --name=rand-write --filename="${mnt}/.fio_test" \
                --rw=randwrite --end_fsync=1 --bs=4k --size=4M \
                --iodepth=1 --ioengine=psync --group_reporting

            rm -f "${mnt}/.fio_test"
        fi

        # ---- 汇总 ----
        banner "性能汇总"
        echo "----------------------------------------"
        local label="" line
        while IFS= read -r line; do
            case "${line}" in
                PERF:*) label="${line#PERF:}" ;;
                *)
                    if [ -n "${label}" ]; then
                        # 兼容新旧 fio：BW=/bw=  IOPS=/iops=（大小写无关）
                        local bw iops
                        bw=$(echo "${line}" | sed -n 's/.*[Bb][Ww]=\([0-9.]*[kMGT]*i*[Bb]\/s\).*/\1/p')
                        iops=$(echo "${line}" | sed -n 's/.*[Ii][Oo][Pp][Ss]=\([0-9.]*[kK]*\).*/\1/p')
                        if [ -n "${bw}" ] || [ -n "${iops}" ]; then
                            printf "  %-32s  BW=%-10s  IOPS=%s\n" \
                                "${label}" "${bw:-N/A}" "${iops:-N/A}"
                            label=""
                        fi
                    fi
                    ;;
            esac
        done < "${perf_log}"
        echo "----------------------------------------"

        pass "性能测试完成 (fio)"

    else
        # --- dd 回退（仅供参考）---
        warn "fio 未安装，回退到 dd（结果仅供参考，建议 apt install fio）"

        local perf_src="/tmp/msc_perf_src_$$.bin"
        dd if=/dev/urandom of="${perf_src}" bs=1M count=10 status=none 2>/dev/null || true

        local dd_write_bw dd_read_bw

        info "写入速度 (10MB, fdatasync)..."
        dd_write_out=$(dd if="${perf_src}" of="${mnt}/.perf_test.bin" bs=1M count=10 conv=fdatasync 2>&1)
        echo "${dd_write_out}"
        dd_write_bw=$(echo "${dd_write_out}" | grep -oP '[\d.]+ ?[GMk]?B/s' || echo "N/A")

        info "读取速度 (10MB, drop_caches)..."
        echo 3 > /proc/sys/vm/drop_caches 2>/dev/null || true
        dd_read_out=$(dd if="${mnt}/.perf_test.bin" of=/dev/null bs=1M count=10 2>&1)
        echo "${dd_read_out}"
        dd_read_bw=$(echo "${dd_read_out}" | grep -oP '[\d.]+ ?[GMk]?B/s' || echo "N/A")

        rm -f "${mnt}/.perf_test.bin" "${perf_src}"

        # ---- 汇总 ----
        banner "性能汇总 (dd, 仅供参考)"
        echo "----------------------------------------"
        printf "  %-32s  %s\n" "写入 (fdatasync)" "${dd_write_bw}"
        printf "  %-32s  %s\n" "读取 (drop_caches)" "${dd_read_bw}"
        echo "----------------------------------------"

        pass "性能测试完成 (dd)"
    fi

    rm -f "${perf_log}"

    # 清理挂载
    umount "${mnt}" 2>/dev/null || true
    rmdir "${mnt}" 2>/dev/null || true

    # 恢复原始挂载
    if [ -n "${orig_mnt}" ]; then
        info "恢复原始挂载: ${test_dev} -> ${orig_mnt}"
        mount -t "${fstype}" "${test_dev}" "${orig_mnt}" 2>/dev/null || true
    fi

    # ---- 9. 汇总 ----
    banner "测试汇总"
    echo "通过: ${PASS}  失败: ${FAIL}"
    if [ "${FAIL}" -eq 0 ]; then
        echo -e "${GREEN}所有测试通过！${NC}"
    else
        echo -e "${RED}存在 ${FAIL} 项失败${NC}"
    fi
    exit $(( FAIL > 0 ? 1 : 0 ))
}

main "$@"
