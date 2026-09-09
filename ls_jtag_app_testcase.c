/*
 * ls_jtag_test.c — userspace test for LS JTAG master driver
 *
 * Compile:
 *   source ~/zynq_linux/sdk_arm/environment-setup-cortexa9t2hf-neon-amd-linux-gnueabi
 *   eval "$CC \
 *     -I/home/tzy/zynq_linux/ext_source/linux-xlnx/include/uapi \
 *     -I/home/tzy/zynq_linux/ext_source/linux-xlnx/include \
 *     -Wno-cpp \
 *     -o ls_jtag_test ls_jtag_test.c"
 *
 * Usage:
 *   ./ls_jtag_test /dev/jtag0
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <errno.h>

#include <linux/jtag.h>

static const char *tap_state_name[] = {
    [JTAG_STATE_TLRESET]   = "TLRESET",
    [JTAG_STATE_IDLE]      = "IDLE",
    [JTAG_STATE_SELECTDR]  = "SELECT_DR",
    [JTAG_STATE_CAPTUREDR] = "CAPTURE_DR",
    [JTAG_STATE_SHIFTDR]   = "SHIFT_DR",
    [JTAG_STATE_EXIT1DR]   = "EXIT1_DR",
    [JTAG_STATE_PAUSEDR]   = "PAUSE_DR",
    [JTAG_STATE_EXIT2DR]   = "EXIT2_DR",
    [JTAG_STATE_UPDATEDR]  = "UPDATE_DR",
    [JTAG_STATE_SELECTIR]  = "SELECT_IR",
    [JTAG_STATE_CAPTUREIR] = "CAPTURE_IR",
    [JTAG_STATE_SHIFTIR]   = "SHIFT_IR",
    [JTAG_STATE_EXIT1IR]   = "EXIT1_IR",
    [JTAG_STATE_PAUSEIR]   = "PAUSE_IR",
    [JTAG_STATE_EXIT2IR]   = "EXIT2_IR",
    [JTAG_STATE_UPDATEIR]  = "UPDATE_IR",
    [JTAG_STATE_CURRENT]   = "CURRENT",
};

static const char *pass(int ret)
{
    return ret ? "[FAIL]" : "[PASS]";
}

/* ================================================================
 *  Test 1: status_get
 * ================================================================ */
static int test_status_get(int fd)
{
    unsigned int state;
    int ret = ioctl(fd, JTAG_GIOCSTATUS, &state);
    printf("%s GIOCSTATUS: state = %s\n", pass(ret), tap_state_name[state]);
    return ret;
}

/* ================================================================
 *  Test 2: status_set (navigate TAP)
 * ================================================================ */
static int test_tap_navigate(int fd)
{
    struct jtag_tap_state ts;
    int ret;

    memset(&ts, 0, sizeof(ts));
    ts.reset    = JTAG_FORCE_RESET;
    ts.from     = JTAG_STATE_CURRENT;
    ts.endstate = JTAG_STATE_TLRESET;
    ret = ioctl(fd, JTAG_SIOCSTATE, &ts);
    printf("%s SIOCSTATE: force reset → TLRESET\n", pass(ret));
    if (ret) return ret;

    memset(&ts, 0, sizeof(ts));
    ts.reset    = JTAG_NO_RESET;
    ts.from     = JTAG_STATE_CURRENT;
    ts.endstate = JTAG_STATE_IDLE;
    ret = ioctl(fd, JTAG_SIOCSTATE, &ts);
    printf("%s SIOCSTATE: → IDLE\n", pass(ret));
    test_status_get(fd);
    return ret;
}

/* ================================================================
 *  Test 3: freq_get / freq_set
 * ================================================================ */
static int test_freq(int fd)
{
    unsigned int freq;
    int ret;

    ret = ioctl(fd, JTAG_GIOCFREQ, &freq);
    printf("%s GIOCFREQ: %u Hz\n", pass(ret), freq);
    if (ret) return ret;

    freq = 5000000;
    ret = ioctl(fd, JTAG_SIOCFREQ, &freq);
    printf("%s SIOCFREQ: set %u Hz\n", pass(ret), freq);

    ret = ioctl(fd, JTAG_GIOCFREQ, &freq);
    printf("%s GIOCFREQ verify: %u Hz\n", pass(ret), freq);
    return ret;
}

/* ================================================================
 *  Test 4: xfer (IR scan + DR scan)
 * ================================================================ */
static int test_xfer(int fd)
{
    struct jtag_xfer xf;
    unsigned int buf[2];
    int ret;

    /* 4a. IR write — load IDCODE (e.g. 5-bit IR, val=0x01) */
    memset(&xf, 0, sizeof(xf));
    xf.from      = JTAG_STATE_CURRENT;
    xf.type      = JTAG_SIR_XFER;
    xf.direction = JTAG_WRITE_XFER;
    xf.endstate  = JTAG_STATE_IDLE;
    xf.length    = 5;
    buf[0]       = 0x01;
    xf.tdio      = (unsigned long long)(uintptr_t)buf;
    ret = ioctl(fd, JTAG_IOCXFER, &xf);
    printf("%s IOCXFER IR write: len=%u val=0x%x\n", pass(ret), xf.length, buf[0]);
    if (ret) return ret;

    /* 4b. DR read — read 32-bit IDCODE */
    memset(&xf, 0, sizeof(xf));
    xf.from      = JTAG_STATE_CURRENT;
    xf.type      = JTAG_SDR_XFER;
    xf.direction = JTAG_READ_XFER;
    xf.endstate  = JTAG_STATE_IDLE;
    xf.length    = 32;
    buf[0]       = 0;
    xf.tdio      = (unsigned long long)(uintptr_t)buf;
    ret = ioctl(fd, JTAG_IOCXFER, &xf);
    printf("%s IOCXFER DR read: IDCODE = 0x%08X\n", pass(ret), buf[0]);
    if (ret) return ret;

    /* 4c. DR read-write */
    memset(&xf, 0, sizeof(xf));
    xf.from      = JTAG_STATE_CURRENT;
    xf.type      = JTAG_SDR_XFER;
    xf.direction = JTAG_READ_WRITE_XFER;
    xf.endstate  = JTAG_STATE_IDLE;
    xf.length    = 32;
    buf[0]       = 0xA5A5A5A5;
    xf.tdio      = (unsigned long long)(uintptr_t)buf;
    ret = ioctl(fd, JTAG_IOCXFER, &xf);
    printf("%s IOCXFER DR rw: wrote=0x%x read=0x%x\n", pass(ret), 0xA5A5A5A5, buf[0]);
    return ret;
}

/* ================================================================
 *  Test 5: mode_set
 * ================================================================ */
static int test_mode(int fd)
{
    struct jtag_mode mode;
    int ret;

    mode.feature = 1;  /* JTAG_CONTROL_MODE */
    mode.mode    = 1;  /* enable */
    ret = ioctl(fd, JTAG_SIOCMODE, &mode);
    printf("%s SIOCMODE: enable\n", pass(ret));
    if (ret) return ret;

    mode.mode = 0;  /* disable */
    ret = ioctl(fd, JTAG_SIOCMODE, &mode);
    printf("%s SIOCMODE: disable\n", pass(ret));
    return ret;
}

/* ================================================================
 *  Test 6: trst_set
 * ================================================================ */
static int test_trst(int fd)
{
    unsigned int active;
    int ret;

    active = 1;
    ret = ioctl(fd, JTAG_SIOCTRST, &active);
    printf("%s SIOCTRST: assert (active=%u)\n", pass(ret), active);
    if (ret) return ret;

    active = 0;
    ret = ioctl(fd, JTAG_SIOCTRST, &active);
    printf("%s SIOCTRST: deassert (active=%u)\n", pass(ret), active);
    return ret;
}

/* ================================================================
 *  Test 7: bitbang
 * ================================================================ */
static int test_bitbang(int fd)
{
    struct bitbang_packet bb;
    struct tck_bitbang data[8];
    int i, ret;

    for (i = 0; i < 8; i++) {
        data[i].tms = (i < 5) ? 1 : 0;  /* 5x TMS=1 → TLRESET, then TMS=0 */
        data[i].tdi = 0;
        data[i].tdo = 0;
    }
    bb.length = 8;
    bb.data   = data;

    ret = ioctl(fd, JTAG_IOCBITBANG, &bb);
    printf("%s IOCBITBANG: 8 cycles\n", pass(ret));
    for (i = 0; i < 8; i++)
        printf("  [%d] tms=%u tdi=%u → tdo=%u\n",
               i, data[i].tms, data[i].tdi, data[i].tdo);
    return ret;
}

/* ================================================================ */

int main(int argc, char *argv[])
{
    const char *device = "/dev/jtag0";
    int fd;

    if (argc > 1)
        device = argv[1];

    printf("LS JTAG Test — device: %s\n\n", device);

    fd = open(device, O_RDWR);
    if (fd < 0) {
        perror("open");
        fprintf(stderr, "Hint: driver loaded? ls /dev/jtag*\n");
        return 1;
    }

    printf("=== Test 1: JTAG_GIOCSTATUS ===\n");
    test_status_get(fd);

    printf("\n=== Test 2: JTAG_SIOCSTATE ===\n");
    test_tap_navigate(fd);

    printf("\n=== Test 3: JTAG_GIOCFREQ / JTAG_SIOCFREQ ===\n");
    test_freq(fd);

    printf("\n=== Test 4: JTAG_IOCXFER ===\n");
    test_xfer(fd);

    printf("\n=== Test 5: JTAG_SIOCMODE ===\n");
    test_mode(fd);

    printf("\n=== Test 6: JTAG_SIOCTRST ===\n");
    test_trst(fd);

    printf("\n=== Test 7: JTAG_IOCBITBANG ===\n");
    test_bitbang(fd);

    close(fd);
    printf("\nDone.\n");
    return 0;
}
