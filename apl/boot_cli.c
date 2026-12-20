/**
 * @file    boot_cli.c
 *
 * 命令表（全部在恢复模式下可用）：
 *   help      列出命令
 *   info      boot 版本、PVD 阈值与当前电压、两槽校验结果、元数据
 *   slot a|b  强制把元数据指向指定槽并清零 btry（不立即跳，需 reboot）
 *   clear     清除 OTA 元数据（回到"按 A 槽启动、无回滚计数"的初态）
 *   panic     打印 EEPROM 里的 panic 记录
 *   pclear    清除 panic 记录
 *   upgrade   进 YMODEM 接收 app 整包（等价于上电 400 ms 内发 'Y'）
 *   bootup    进 YMODEM 接收 **boot** 整包到暂存区，下次启动自动搬运
 *   bootinfo  打印暂存区包信息与待应用记录
 *   bootclear 丢弃待应用的 boot 升级（清 pending，暂存区内容不管）
 *   floor     打印当前防降级下限
 *   floor N   把下限提到 N（只允许 <= 当前有效槽的最高版本）
 *   floor 0   清除下限
 *   sig       打印两槽 + 暂存区的验签结论
 *   sd        打印 SD 卡状态与卡上包的信息（只读）
 *   sdupdate a|b|boot  从 SD 卡把整包写进 A 槽 / B 槽 / boot 暂存区
 *   usb       打印 USB 设备状态（不启动）
 *   usbup a|b|boot  起 USB 虚拟串口，用它收整包写进 A 槽 / B 槽 / boot 暂存区
 *   reboot    软复位
 *
 * 故意不提供任何"擦某个扇区/写某段 Flash"的裸命令：恢复模式已经是最后一道
 * 防线，命令行里放破坏性操作只会让救砖变成变砖。
 */
#include "boot_cli.h"

#include "bsl_eeprom.h"
#include "bsl_flash.h"
#include "bsl_pvd.h"
#include "bsl_reset.h"
#include "bsl_sd.h"
#include "bsl_time.h"
#include "bsl_uart.h"
#include "bsl_usb.h"
#include "fml_bootota.h"
#include "fml_floor.h"
#include "fml_image.h"
#include "fml_meta.h"
#include "fml_panic.h"
#include "fml_sdupdate.h"

#define CLI_LINE_MAX 48U

static char s_line[CLI_LINE_MAX];
static uint32_t s_len;
static const char *s_version = "?";

/* 不引 libc 的 strcmp：boot 只有几 KB，没必要为几个命令拉进 string 库 */
static int str_eq(const char *a, const char *b)
{
    while ((*a != '\0') && (*b != '\0')) {
        if (*a != *b) {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == *b) ? 1 : 0;
}

/**
 * @brief 把一行拆成"命令名 + 参数"。
 * @param s     输入的整行（以 '\0' 结尾）
 * @param name  命令名
 * @param arg   输出参数起点；没有参数写 0
 * @return 1 = 命中该命令，0 = 不是该命令
 *
 * 一定要走这个函数，别用 s_line[5] / &s_line[9] 这种下标：用户只敲 "slot"
 * 就回车时下标 5 已经越过字符串结尾，读到的是上一行留下的残字符，
 * 于是 "slot" + 回车 会被派发成 "slot <某个旧字符>"。
 */
static int cmd_split(const char *s, const char *name, const char **arg)
{
    while (*name != '\0') {
        if (*s != *name) {
            return 0;
        }
        s++;
        name++;
    }
    if (*s == '\0') {                 /* 光有命令名，没有参数 */
        *arg = 0;
        return 1;
    }
    if (*s != ' ' && *s != '\t') {    /* 只是前缀相同，命令名更长 */
        return 0;
    }
    while ((*s == ' ') || (*s == '\t')) {
        s++;
    }
    *arg = (*s == '\0') ? 0 : s;      /* "slot " 结尾带空格也算没有参数 */
    return 1;
}

/** 参数是否完全等于 a/b（大小写不敏感，必须整串一致）。 */
static int arg_is(const char *arg, char lower)
{
    if (arg == 0) {
        return 0;
    }
    const char a0 = arg[0];
    const int  hit = ((a0 == lower) || (a0 == (char)(lower - 32))) && (arg[1] == '\0');
    return hit;
}

static void print_slot_line(uint8_t slot)
{
    const fml_slot_t *info = fml_slot_get(slot);
    fml_image_info_t img;

    bsl_uart_puts("  slot ");
    bsl_uart_puts(info->name);
    bsl_uart_puts(" @");
    bsl_uart_puthex(info->base);
    bsl_uart_puts(" ");

    if (fml_image_check(info->base, info->size, &img) != 0) {
        bsl_uart_puts("invalid\r\n");
        return;
    }
    bsl_uart_puts("ok v");
    bsl_uart_putu(img.img_ver);
    bsl_uart_puts(" build=");
    bsl_uart_puthex(img.build_id);
    bsl_uart_puts(" size=");
    bsl_uart_putu(img.size);
    bsl_uart_puts(" crc=");
    bsl_uart_puthex(img.crc32);
    bsl_uart_puts(" sig=");
    bsl_uart_puts((img.signed_ok != 0U) ? "ok" : "none");
    bsl_uart_puts("\r\n");
}

static void print_panic(void)
{
    fml_panic_rec_t rec;

    if (fml_panic_load(&rec) != 0) {
        bsl_uart_puts("  panic: none\r\n");
        return;
    }
    bsl_uart_puts("  panic: ");
    bsl_uart_puts(fml_panic_kind_str(rec.kind));
    bsl_uart_puts(" count=");
    bsl_uart_putu(rec.count);
    bsl_uart_puts(" slot=");
    bsl_uart_puts((rec.slot < FML_SLOT_COUNT) ? fml_slot_get(rec.slot)->name : "?");
    bsl_uart_puts("\r\n    pc=");
    bsl_uart_puthex(rec.pc);
    bsl_uart_puts(" lr=");
    bsl_uart_puthex(rec.lr);
    bsl_uart_puts(" cfsr=");
    bsl_uart_puthex(rec.cfsr);
    bsl_uart_puts(" hfsr=");
    bsl_uart_puthex(rec.hfsr);
    bsl_uart_puts("\r\n");
}

/* ------------------------------------------------- 防降级 / 签名 / boot 自更新 */

/** 十进制解析（只接受纯数字，0 不算成功）。 */
static int parse_u16(const char *s, uint16_t *out)
{
    uint32_t v = 0U;

    if ((s == 0) || (*s == '\0')) {
        return 0;
    }
    for (; *s != '\0'; s++) {
        if ((*s < '0') || (*s > '9')) {
            return 0;
        }
        v = (v * 10U) + (uint32_t)(*s - '0');
        if (v > 65535U) {
            return 0;
        }
    }
    *out = (uint16_t)v;
    return 1;
}

/** 当前两个槽里最高的 img_ver（没有任何有效槽时返回 0）。 */
static uint16_t max_slot_version(void)
{
    uint16_t best = 0U;

    for (uint8_t s = 0U; s < FML_SLOT_COUNT; s++) {
        const fml_slot_t *slot = fml_slot_get(s);
        fml_image_info_t img;

        if ((fml_image_check(slot->base, slot->size, &img) == 0) &&
            (img.img_ver > best)) {
            best = img.img_ver;
        }
    }
    return best;
}

static void cmd_floor(const char *arg)
{
    uint16_t cur = 0U;

    (void)fml_floor_load(&cur);

    if ((arg == 0) || (*arg == '\0')) {
        bsl_uart_puts("  floor   : ");
        bsl_uart_putu(cur);
        bsl_uart_puts(" (images below this version are rejected)\r\n");
        bsl_uart_puts("  usage   : floor <n> to raise, floor 0 to clear\r\n");
        return;
    }

    uint16_t want = 0U;
    if (parse_u16(arg, &want) == 0) {
        bsl_uart_puts("  floor: need a decimal number\r\n");
        return;
    }

    if (want == 0U) {
        bsl_uart_puts((fml_floor_clear() == 0) ? "  floor: cleared\r\n"
                                               : "  floor: write failed\r\n");
        return;
    }

    /* 不允许把下限抬到"现有最高版本"之上：
     * 那样下一次启动就没有任何镜像能用，等于亲手把板子送进恢复模式。 */
    const uint16_t best = max_slot_version();
    if (want > best) {
        bsl_uart_puts("  floor: refuse, no slot has v");
        bsl_uart_putu(want);
        bsl_uart_puts(" (best v");
        bsl_uart_putu(best);
        bsl_uart_puts(")\r\n");
        return;
    }

    const int rc = fml_floor_set(want);
    if (rc != 0) {
        bsl_uart_puts("  floor: write failed, rc=");
        bsl_uart_puthex((uint32_t)rc);
        bsl_uart_puts("\r\n");
        return;
    }
    bsl_uart_puts("  floor: v");
    bsl_uart_putu(want);
    bsl_uart_puts(" and above only\r\n");
}

static void print_sig_result(const char *name, uint32_t base, uint32_t size,
                             uint32_t vec_lo, uint32_t vec_hi)
{
    fml_image_info_t img;
    const int rc = fml_image_check_vec(base, size, &img, vec_lo, vec_hi);

    bsl_uart_puts("  ");
    bsl_uart_puts(name);
    bsl_uart_puts(": ");
    if (rc != 0) {
        bsl_uart_puts(fml_image_strerror(rc));
        bsl_uart_puts("\r\n");
        return;
    }
    bsl_uart_puts((img.signed_ok != 0U) ? "signature ok" : "UNSIGNED");
    bsl_uart_puts(" (v");
    bsl_uart_putu(img.img_ver);
    bsl_uart_puts(")\r\n");
}

static void cmd_sig(void)
{
    for (uint8_t s = 0U; s < FML_SLOT_COUNT; s++) {
        const fml_slot_t *slot = fml_slot_get(s);
        print_sig_result(slot->name, slot->base, slot->size,
                         slot->base + FML_IMG_HDR_SIZE, slot->base + slot->size);
    }
    print_sig_result("stage", FML_BOOT_STAGE_BASE, FML_BOOT_STAGE_SIZE,
                     FML_BOOT_BASE, FML_BOOT_BASE + FML_BOOT_RUN_SIZE);
}

static void cmd_bootinfo(void)
{
    fml_image_info_t img;
    uint16_t pend = 0U;
    const int src = fml_bootota_stage_check(&img);

    bsl_uart_puts("  stage   : ");
    if (src != 0) {
        bsl_uart_puts(fml_image_strerror(src));
        bsl_uart_puts("\r\n");
    } else {
        bsl_uart_puts("ok v");
        bsl_uart_putu(img.img_ver);
        bsl_uart_puts(" payload=");
        bsl_uart_putu(img.size);
        bsl_uart_puts(" crc=");
        bsl_uart_puthex(img.crc32);
        bsl_uart_puts("\r\n");
    }

    bsl_uart_puts("  pending : ");
    if (fml_bootota_pending(&pend) == 0) {
        bsl_uart_puts("v");
        bsl_uart_putu(pend);
        bsl_uart_puts(" (applied on next boot)\r\n");
    } else {
        bsl_uart_puts("none\r\n");
    }
}

static void cmd_info(void)
{
    fml_meta_t meta;

    bsl_uart_puts("  version : ");
    bsl_uart_puts(s_version);
    bsl_uart_puts("\r\n");

    {
        uint16_t floor_v = 0U;
        (void)fml_floor_load(&floor_v);
        bsl_uart_puts("  floor   : v");
        bsl_uart_putu(floor_v);
        bsl_uart_puts("\r\n");
    }

    bsl_uart_puts("  pvd     : ");
    if (bsl_pvd_enabled() != 0) {
        bsl_uart_puts(bsl_pvd_ok() ? "ok" : "LOW");
        bsl_uart_puts(" @");
        bsl_uart_putu(bsl_pvd_mv());
        bsl_uart_puts(" mV\r\n");
    } else {
        bsl_uart_puts("disabled\r\n");
    }

    bsl_uart_puts("  eeprom  : ");
    bsl_uart_puts((bsl_eeprom_present() == 0) ? "present" : "absent");
    bsl_uart_puts("\r\n");

    if (fml_meta_load(&meta) == 0) {
        bsl_uart_puts("  meta    : slot=");
        bsl_uart_puts(fml_slot_get(meta.slot)->name);
        bsl_uart_puts(" btry=");
        bsl_uart_putu(meta.btry);
        bsl_uart_puts(" seq=");
        bsl_uart_putu(meta.seq);
        bsl_uart_puts("\r\n");
    } else {
        bsl_uart_puts("  meta    : none\r\n");
    }

    print_slot_line(FML_SLOT_A);
    print_slot_line(FML_SLOT_B);
    print_panic();
}

static void cmd_slot(char which)
{
    const uint8_t slot = (which == 'b' || which == 'B') ? FML_SLOT_B : FML_SLOT_A;

    if (fml_meta_switch_slot(slot) != 0) {
        bsl_uart_puts("  slot: write failed (EEPROM absent?)\r\n");
        return;
    }
    bsl_uart_puts("  slot: meta -> ");
    bsl_uart_puts(fml_slot_get(slot)->name);
    bsl_uart_puts(", btry=0; type reboot to apply\r\n");
}

static void cmd_clear(void)
{
    const int rc = fml_meta_clear();
    bsl_uart_puts((rc == 0) ? "  clear: done\r\n" : "  clear: failed\r\n");
}

/* ------------------------------------------------------------ SD 卡通道 */

/* 写通路自测：不经过上位机，直接写一块再读回比对。
 * 只用于定位"写卡到底通不通、1 位和 4 位差在哪"，不参与正常升级流程。 */
static void cmd_sdtest(const char *arg, int width4)
{
    uint16_t lba = (uint16_t)FML_SD_PKG_LBA;
    uint16_t v = 0U;
    int rc;

    if ((arg != 0) && (parse_u16(arg, &v) != 0)) {
        lba = v;
    }
    rc = bsl_sd_self_test((uint32_t)lba, width4);
    bsl_uart_puts("  sdtest  : lba=");
    bsl_uart_putu((uint32_t)lba);
    bsl_uart_puts(" rc=");
    bsl_uart_puts((rc == 0) ? "ok" : "fail");
    bsl_uart_puts(" wp=");
    bsl_uart_putu((uint32_t)bsl_sd_write_protect());
    bsl_uart_puts("\r\n");
    if (width4 != 0) {
        bsl_uart_puts("  note    : 4-bit steals PC10/PC11 from USART3, reboot to restore\r\n");
    }
}

static void cmd_sd(void)
{
    fml_sd_info_t info;
    const int rc = fml_sd_info(&info);

    bsl_uart_puts("  card    : ");
    if ((rc != 0) || (info.present == 0U)) {
        bsl_uart_puts("absent\r\n");
        return;
    }
    bsl_uart_puts((info.card_type == 2U) ? "sdhc/sdxc" : "sdsc");
    bsl_uart_puts(" blocks=");
    bsl_uart_putu(info.blocks);
    bsl_uart_puts(" (~");
    bsl_uart_putu(info.blocks / 2048U);          /* 512 B 块 -> MB */
    bsl_uart_puts(" MB, 1-bit mode)\r\n");

    bsl_uart_puts("  source  : ");
    if (info.source == FML_SD_SRC_FILE) {
        bsl_uart_puts("file ");
        bsl_uart_puts(fml_sd_source_name());
        bsl_uart_puts(" ");
        bsl_uart_putu(info.file_bytes);
        bsl_uart_puts(" B\r\n");
    } else {
        bsl_uart_puts("raw block LBA ");
        bsl_uart_putu(FML_SD_PKG_LBA);
        bsl_uart_puts("\r\n");
    }

    bsl_uart_puts("  package : ");
    if (info.pkg_rc != FML_SD_OK) {
        bsl_uart_puts(fml_sd_strerror(info.pkg_rc));
        bsl_uart_puts("\r\n");
        (void)fml_sd_diag();                     /* 认不到包时直接把卡上的东西列出来 */
        return;
    }
    bsl_uart_puts("ok v");
    bsl_uart_putu(info.img_ver);
    bsl_uart_puts(" payload=");
    bsl_uart_putu(info.payload_size);
    bsl_uart_puts(" crc=");
    bsl_uart_puthex(info.crc32);
    bsl_uart_puts(" build=");
    bsl_uart_puthex(info.build_id);
    bsl_uart_puts("\r\n");
    bsl_uart_puts("  note    : sdupdate a|b to flash app, sdupdate boot for boot stage\r\n");
}

/* 把包从串口收下来写到卡上：板子上没有读卡器时，这是唯一的"装卡"路径。
 * 只写 FML_SD_PKG_LBA 起的连续块，不动文件系统。 */
static void cmd_sdput(void)
{
    const int rc = fml_sd_put();

    bsl_uart_puts("  sdput   : ");
    bsl_uart_puts(fml_sd_strerror(rc));
    bsl_uart_puts("\r\n");
    if (rc == FML_SD_OK) {
        bsl_uart_puts("  note    : now run 'sd' to check, 'sdupdate a|b|boot' to flash\r\n");
    }
}

/* USB 状态：只读。不在这里启动设备——启动会改 PLL 源（HSE），
 * 而 SD 卡通道正靠 HSI 推的 PLL48 活着，两个一起开会互相拆台。 */
static void cmd_usb(void)
{
    bsl_uart_puts("  state   : ");
    bsl_uart_puts(bsl_usb_state_text());
    bsl_uart_puts("\r\n");
    bsl_uart_puts("  bitrate : ");
    bsl_uart_putu(bsl_usb_bitrate());
    bsl_uart_puts("\r\n");
    bsl_uart_puts("  rx/tx   : ");
    bsl_uart_putu(bsl_usb_rx_bytes());
    bsl_uart_puts(" / ");
    bsl_uart_putu(bsl_usb_tx_bytes());
    bsl_uart_puts(" B\r\n");
    bsl_uart_puts("  note    : usbup a|b|boot starts it; USB and SD cannot be on at once\r\n");
}

static void cmd_help(void)
{
    bsl_uart_puts("  help      this list\r\n");
    bsl_uart_puts("  info      version / floor / pvd / meta / slots / panic\r\n");
    bsl_uart_puts("  slot a|b  point meta at slot a or b, then reboot\r\n");
    bsl_uart_puts("  clear     clear ota meta\r\n");
    bsl_uart_puts("  panic     show last panic record\r\n");
    bsl_uart_puts("  pclear    clear panic record\r\n");
    bsl_uart_puts("  floor [n] show anti-rollback floor, or raise it to n (0 = clear)\r\n");
    bsl_uart_puts("  sig       show crc/signature verdict of slot A/B and boot stage\r\n");
    bsl_uart_puts("  upgrade   receive app package by ymodem (same as 'Y')\r\n");
    bsl_uart_puts("  bootup    receive boot package into stage, apply on next boot\r\n");
    bsl_uart_puts("  bootinfo  show boot stage package and pending record\r\n");
    bsl_uart_puts("  bootclear drop pending boot upgrade\r\n");
    bsl_uart_puts("  bootpend  stage package -> pending -> reboot (apply it)\r\n");
    bsl_uart_puts("  sd        show sd card status and package block\r\n");
    bsl_uart_puts("  sdupdate a|b|boot   flash package from sd card (file or raw block)\r\n");
    bsl_uart_puts("  sdput     receive package over uart(USART3) and write it to sd raw block\r\n");
    bsl_uart_puts("  sdtest [lba]        write+readback self test (sdtest4 = 4-bit, sdtestlow = 400 kHz)\r\n");
    bsl_uart_puts("  usb       show usb device state (does not start it)\r\n");
    bsl_uart_puts("  usbup a|b|boot     receive package over usb cdc (COM port)\r\n");
    bsl_uart_puts("  faulttest simulate fault: 1Hz beep until wdt reset\r\n");
    bsl_uart_puts("  reboot    soft reset\r\n");
}

void boot_cli_prompt(void)
{
    bsl_uart_puts("boot> ");
}

void boot_cli_begin(const char *version)
{
    s_version = (version != 0) ? version : "?";
    s_len = 0U;

    bsl_uart_puts("[boot] recovery shell v");
    bsl_uart_puts(s_version);
    bsl_uart_puts("\r\n");
    bsl_uart_puts("[boot] type 'help' for commands, 'upgrade' (or 'Y') to receive\r\n");
    boot_cli_prompt();
}

int boot_cli_feed(int c)
{
    if ((c == '\r') || (c == '\n')) {
        bsl_uart_puts("\r\n");
        s_line[s_len] = '\0';

        if (s_len > 0U) {
            const char *carg = 0;

            s_len = 0U;

            if (str_eq(s_line, "help")) {
                cmd_help();
            } else if (str_eq(s_line, "info")) {
                cmd_info();
            } else if (cmd_split(s_line, "slot", &carg)) {
                if (arg_is(carg, 'a') != 0 || arg_is(carg, 'b') != 0) {
                    cmd_slot(carg[0]);
                } else {
                    bsl_uart_puts("  usage: slot a|b\r\n");
                }
            } else if (str_eq(s_line, "clear")) {
                cmd_clear();
            } else if (str_eq(s_line, "panic")) {
                print_panic();
            } else if (str_eq(s_line, "pclear")) {
                bsl_uart_puts((fml_panic_clear() == 0) ? "  pclear: done\r\n"
                                                       : "  pclear: failed\r\n");
            } else if (str_eq(s_line, "upgrade")) {
                bsl_uart_puts("  upgrade: entering ymodem\r\n");
                return BOOT_CLI_ACT_UPGRADE;
            } else if (str_eq(s_line, "bootup")) {
                bsl_uart_puts("  bootup: receiving boot package into stage\r\n");
                return BOOT_CLI_ACT_BOOTUP;
            } else if (str_eq(s_line, "bootinfo")) {
                cmd_bootinfo();
            } else if (str_eq(s_line, "bootclear")) {
                bsl_uart_puts((fml_bootota_clear_pending() == 0)
                                  ? "  bootclear: pending dropped\r\n"
                                  : "  bootclear: write failed\r\n");
            } else if (str_eq(s_line, "bootpend")) {
                /* 暂存区已经有一份（被 SWD/SD/串口写进去的）合法 boot 包时，
                 * 直接把"待应用"记录置上再复位，让启动闸门去搬运。
                 * 存在的理由：串口 YMODEM 的接收态只有几百毫秒的握手窗口，
                 * 上位机来不及接力时，可以直接把包烧进 S4 用这条命令收尾。 */
                fml_image_info_t bi;
                if (fml_bootota_stage_check(&bi) == 0) {
                    bsl_uart_puts("  bootpend: stage v");
                    bsl_uart_putu(bi.img_ver);
                    bsl_uart_puts(" ok, pending set, rebooting\r\n");
                    if (fml_bootota_set_pending(bi.img_ver) == 0) {
                        boot_cli_prompt();
                        bsl_time_delay_ms(50U);
                        bsl_reset_system();
                    }
                    bsl_uart_puts("  bootpend: pending write failed\r\n");
                } else {
                    bsl_uart_puts("  bootpend: stage package invalid\r\n");
                }
            } else if (cmd_split(s_line, "floor", &carg)) {
                cmd_floor(carg);
            } else if (str_eq(s_line, "sig")) {
                cmd_sig();
            } else if (str_eq(s_line, "sd")) {
                cmd_sd();
            } else if (cmd_split(s_line, "sdtestlow", &carg)) {
                bsl_sd_set_slow(1);
                cmd_sdtest(carg, 0);
            } else if (cmd_split(s_line, "sdtest4", &carg)) {
                bsl_sd_set_slow(0);
                cmd_sdtest(carg, 1);
            } else if (cmd_split(s_line, "sdtest", &carg)) {
                bsl_sd_set_slow(0);
                cmd_sdtest(carg, 0);
            } else if (str_eq(s_line, "sdput")) {
                cmd_sdput();
            } else if (str_eq(s_line, "usb")) {
                cmd_usb();
            } else if (cmd_split(s_line, "usbup", &carg)) {
                if (arg_is(carg, 'a') != 0) {
                    return BOOT_CLI_ACT_USB_A;
                }
                if (arg_is(carg, 'b') != 0) {
                    return BOOT_CLI_ACT_USB_B;
                }
                if ((carg != 0) &&
                    ((carg[0] == 'b') || (carg[0] == 'B')) &&
                    ((carg[1] == 'o') || (carg[1] == 'O')) &&
                    ((carg[2] == 'o') || (carg[2] == 'O')) &&
                    ((carg[3] == 't') || (carg[3] == 'T')) &&
                    (carg[4] == '\0')) {
                    return BOOT_CLI_ACT_USB_BOOT;
                }
                bsl_uart_puts("  usage: usbup a|b|boot\r\n");
            } else if (cmd_split(s_line, "sdupdate", &carg)) {
                if (arg_is(carg, 'a') != 0) {
                    return BOOT_CLI_ACT_SD_A;
                }
                if (arg_is(carg, 'b') != 0) {
                    return BOOT_CLI_ACT_SD_B;
                }
                /* "boot" 要走整串匹配：只判首字母会把 "bogus" 当成 boot 升级 */
                if ((carg != 0) &&
                    ((carg[0] == 'b') || (carg[0] == 'B')) &&
                    ((carg[1] == 'o') || (carg[1] == 'O')) &&
                    ((carg[2] == 'o') || (carg[2] == 'O')) &&
                    ((carg[3] == 't') || (carg[3] == 'T')) &&
                    (carg[4] == '\0')) {
                    return BOOT_CLI_ACT_SD_BOOT;
                }
                bsl_uart_puts("  usage: sdupdate a|b|boot\r\n");
            } else if (str_eq(s_line, "faulttest")) {
                bsl_uart_puts("  fault test: beep 1Hz until watchdog reset\r\n");
                return BOOT_CLI_ACT_FAULT_TEST;
            } else if (str_eq(s_line, "reboot")) {
                bsl_uart_puts("  reboot ...\r\n");
                bsl_reset_system();
            } else if (str_eq(s_line, "Y") || str_eq(s_line, "y")) {
                return BOOT_CLI_ACT_UPGRADE;
            } else {
                bsl_uart_puts("  unknown command, type 'help'\r\n");
            }
        }

        boot_cli_prompt();
        return BOOT_CLI_ACT_NONE;
    }

    if ((c == 0x08) || (c == 0x7F)) {          /* 退格 */
        if (s_len > 0U) {
            s_len--;
            bsl_uart_puts("\b \b");
        }
        return BOOT_CLI_ACT_NONE;
    }

    if ((c < 0x20) || (c > 0x7E)) {
        return BOOT_CLI_ACT_NONE;              /* 控制字符一律丢弃 */
    }

    if (s_len + 1U < CLI_LINE_MAX) {
        s_line[s_len++] = (char)c;
        bsl_uart_putc((char)c);                /* 回显 */
    }
    return BOOT_CLI_ACT_NONE;
}
