/**
 * @file    boot_main.c
 * @brief   Bootloader 主流程：自检 -> 触发窗口 -> 选槽 -> 记录尝试次数 -> 跳转 / 回滚 / 恢复。
 *
 * 本文件只保留"启动顺序与选槽策略"，其余按职责拆到同层模块：
 *   - boot_ind.c       灯语（颜色/节奏只在那里定义）
 *   - boot_log.c       启动日志与升级进度格式
 *   - boot_update.c    四条升级通道的驻留段（串口 / USB / SD / boot 自更新）
 *   - boot_recovery.c  恢复模式命令行与故障蜂鸣
 *   - boot_cli.c       命令行解析，只回报动作
 *
 * 指示灯约定（REQ-LED-001，绑定野火 F429 挑战者 V2 的实际接线）：
 *   一颗 RGB 灯：R=PH10、G=PH11、B=PH12，共阳低电平点亮。
 *   - 蓝灯 1 Hz 闪烁     bootloader 正常运行（展示窗口 FML_BOOT_BLINK_MS）
 *   - 绿灯常亮 300 ms    镜像校验通过、即将跳转 runtime
 *   - 红灯常亮 + 蜂鸣     无可用镜像 / 两槽均失败，驻留恢复模式
 *
 * A/B 选槽（REQ-OTA-001 R-AB-2~6）：
 *   1. 元数据里的 slot 是"上次成功/正在尝试"的槽，优先选它；
 *   2. 该槽镜像校验失败 -> 直接换成另一槽（不消耗 btry）；
 *   3. 该槽校验通过但 btry >= FML_TRY_MAX -> 说明 app 连续 3 次没能跑到清零点
 *      （HardFault/看门狗/卡死），换到另一槽（回滚）；另一槽也坏就留在原槽并清零，
 *      避免"两槽互相踢皮球"的无限重启；
 *   4. 跳转前 btry+1 并落盘——必须先落盘再跳，否则跳进坏镜像后这次尝试不会被记住。
 *
 * 启动安全约定（REQ-SAFE-001）：
 *   - boot 自己不写选项字节：S0-S4 写保护由 scripts/secure.py protect 经调试口设置；
 *   - boot 正常运行路径不启用 IWDG（一旦启动无法关闭）；只有故障驻留环才启动，见 bsl_wdt.c；
 *   - 先读 RCC_CSR 复位标志并打印、随后清除。
 */
#include "boot_ind.h"
#include "boot_log.h"
#include "boot_recovery.h"
#include "boot_update.h"
#include "boot_version.h"

#include "boot_cli.h"
#include "bsl_board.h"
#include "bsl_flash.h"
#include "bsl_led.h"
#include "bsl_pvd.h"
#include "bsl_reset.h"
#include "bsl_time.h"
#include "bsl_uart.h"
#include "fml_bootota.h"
#include "fml_bootslot.h"
#include "fml_floor.h"
#include "fml_image.h"
#include "fml_jump.h"
#include "fml_meta.h"
#include "fml_recov.h"

#define FML_BOOT_BLINK_MS   1000U  /* boot 运行态：1 Hz 闪烁的最小展示窗口 */
#define FML_GREEN_SHOW_MS   300U   /* 跳转前让绿灯亮一下，肉眼可见 */
#define FML_OTA_TRIGGER_MS  400U   /* 上电后这 400 ms 内收到 'Y' 进升级模式（R-OTA-1） */

/* 选槽结果 */
#define SLOT_NONE           0xFFU

/* ---------------------------------------------------------------- 启动自检 */

/** 复位源：先读、打印，再清（让 app 读到干净标志）。 */
static void report_reset_cause(void)
{
    const uint32_t rst = bsl_reset_flags();

    bsl_uart_puts("[boot] reset cause: ");
    bsl_uart_puts(bsl_reset_flags_str(rst));
    bsl_uart_puts("\r\n");
    if (bsl_reset_is_watchdog(rst) != 0) {
        bsl_uart_puts("[boot] note: watchdog reset\r\n");
    }
    bsl_reset_flags_clear();
}

/** 写保护与掉电闸门状态：只做可见化，不阻止启动。 */
static void report_protection(void)
{
    const uint32_t nwrp = bsl_flash_wrp_boot_nwrp();
    if (nwrp == 0U) {
        /* 量产加固态：S0-S4 全保护，boot OTA 收不了包（要升级先 -Action jumper）。 */
        bsl_uart_puts("[boot] wrp: S0-S4 fully write-protected (boot OTA disabled)\r\n");
    } else if (nwrp == 0x1EU) {
        /* 量产推荐档：跳板冻结、两个副本仍可 OTA。这是正常态，不该报 warn。 */
        bsl_uart_puts("[boot] wrp: jumper S0 frozen, copies A/B writable\r\n");
    } else {
        /* 开发态（nWRP=0x1F）以及任何半保护组合：提示，但不阻止启动，
         * 否则一上电就卡住反而更难救。 */
        bsl_uart_puts("[boot] warn: boot region S0-S4 not fully write-protected\r\n");
    }

    bsl_uart_puts("[boot] pvd: ");
    bsl_uart_putu(bsl_pvd_mv());
    bsl_uart_puts(" mV, ");
    bsl_uart_puts((bsl_pvd_ok() != 0) ? "ok" : "LOW");
    bsl_uart_puts("\r\n");
}

/* ---------------------------------------------------------------- 触发窗口
 * 1 s 蓝灯展示（尾部 400 ms 可按键）+ 上电按住 KEY1 走 SD 升级。
 *
 * 两根口分工（见 bsl_board.h "串口分工"）：
 *   升级口 USART3：'Y' = app 整包 OTA，'B' = boot 自更新
 *   控制台 USART1：'R' = 恢复命令行（只是进 shell，不搬升级数据）
 * 两个口每轮各探 2 ms，400 ms 内两个都能撞上，谁也不挤谁。
 */
static void input_window(void)
{
    bsl_uart_puts("[boot] run\r\n");
    bsl_uart_puts("[boot] 400ms window: up(USART3) Y=ota B=boot-ota | con(USART1) R=recovery\r\n");
    boot_ind_blink(FML_BOOT_BLINK_MS);

    /* 展示窗口结束就开始等，超时就用剩余时间做阻塞读，不额外空转 */
    const uint32_t start = bsl_time_ms();
    for (;;) {
        const uint32_t elapsed = bsl_time_ms() - start;
        if (elapsed >= FML_OTA_TRIGGER_MS) {
            break;
        }

        const int u = bsl_uart_up_getc(2U);
        if ((u == (int)'Y') || (u == (int)'y')) {
            boot_update_slot_uart_auto();
        }
        if ((u == (int)'B') || (u == (int)'b')) {
            boot_update_boot_uart();
        }

        const int c = bsl_uart_getc(2U);
        /* 'R'：主动进恢复命令行。没有它，两槽都健康时 usbup / sdupdate / sig
         * 这些命令就只在"已经砖了"的时候才用得上。 */
        if ((c == (int)'R') || (c == (int)'r')) {
            boot_recovery_enter(0);
        }
    }

    /* 上电时按住 KEY1 = 试一次 SD 卡自动升级。放在 'Y' 窗口之后：串口触发是
     * 毫秒级的事，让它先跑，免得按键抖动把一次正常的串口升级挡掉。
     * 默认"插卡就刷"是被刻意否掉的：产线每次上电都刷一遍，会毁掉调试节奏。 */
    if (bsl_board_key1_pressed() != 0) {
        bsl_uart_puts("[boot] KEY1 held: sd card upgrade\r\n");
        boot_update_slot_sd(boot_update_target_slot());
    }
}

/* ---------------------------------------------------------------- 选槽策略 */

/** 读元数据；EEPROM 不在时退化：只用 A 槽、不做回滚，但必须能启动。 */
static void load_meta(fml_meta_t *meta)
{
    if (fml_meta_load(meta) == 0) {
        bsl_uart_puts("[boot] meta: slot=");
        bsl_uart_puts(fml_slot_get(meta->slot)->name);
        bsl_uart_puts(" btry=");
        bsl_uart_putu(meta->btry);
        bsl_uart_puts(" seq=");
        bsl_uart_putu(meta->seq);
        bsl_uart_puts("\r\n");
        return;
    }

    bsl_uart_puts("[boot] meta: none (EEPROM missing or blank), default to slot A\r\n");
    meta->slot  = FML_SLOT_A;
    meta->btry  = 0U;
    meta->seq   = 0U;
    meta->valid = 0;
}

/** 防降级下限（REQ-BOOT-012）：低于它的镜像一律视为不可用。
 *  下限只在恢复模式手工提升，绝不自动跟随"跑过的最高版本"——
 *  自动提升会锁死"新版本起不来就回滚到旧槽"这条路。 */
static uint16_t load_floor(void)
{
    uint16_t floor_ver = 0U;
    const int frc = fml_floor_load(&floor_ver);

    bsl_uart_puts("[boot] floor: v");
    bsl_uart_putu(floor_ver);
    if (frc == 0) {
        bsl_uart_puts(" (anti-rollback)\r\n");
    } else if (frc == -1) {
        bsl_uart_puts(" (unset)\r\n");
    } else {
        bsl_uart_puts(" (eeprom unreadable)\r\n");
    }
    return floor_ver;
}

/** 逐槽校验，低于下限的直接判为不可用，并打印判定理由。 */
static void check_slots(uint16_t floor_ver, int *ok, fml_image_info_t *info)
{
    for (uint8_t s = 0U; s < FML_SLOT_COUNT; s++) {
        const fml_slot_t *slot = fml_slot_get(s);

        ok[s] = (fml_image_check(slot->base, slot->size, &info[s]) == 0) ? 1 : 0;
        if (ok[s] == 0) {
            bsl_uart_puts("[boot] slot ");
            bsl_uart_puts(slot->name);
            bsl_uart_puts(": invalid\r\n");
            continue;
        }

        boot_log_slot_image(s, &info[s]);
        if (info[s].img_ver < floor_ver) {
            bsl_uart_puts("[boot] slot ");
            bsl_uart_puts(slot->name);
            bsl_uart_puts(": v");
            bsl_uart_putu(info[s].img_ver);
            bsl_uart_puts(" below floor v");
            bsl_uart_putu(floor_ver);
            bsl_uart_puts(", rejected\r\n");
            ok[s] = 0;
        }
    }
}

/**
 * @brief 按元数据与两槽健康度决定启动目标，并给出本次的尝试次数。
 * @param btry 输入当前计数，输出本次要落盘的计数（已 +1）。
 * @return 目标槽号；SLOT_NONE 表示无路可走。
 */
static uint8_t select_slot(const fml_meta_t *meta, const int *ok, uint8_t *btry)
{
    const uint8_t cur      = meta->slot;
    const uint8_t other    = (uint8_t)(1U - cur);
    const int     cur_ok   = ok[cur];
    const int     other_ok = ok[other];

    *btry = meta->valid ? meta->btry : 0U;

    if ((cur_ok != 0) && (*btry >= FML_TRY_MAX)) {
        if (other_ok != 0) {
            *btry = 0U;
            bsl_uart_puts("[boot] rollback: slot ");
            bsl_uart_puts(fml_slot_get(cur)->name);
            bsl_uart_puts(" tried ");
            bsl_uart_putu(FML_TRY_MAX);
            bsl_uart_puts(" times without clearing btry\r\n");
            return other;
        }
        /* 无路可退：留在原槽，清零重新计数，避免两槽互踢 */
        *btry = 0U;
        bsl_uart_puts("[boot] warn: slot ");
        bsl_uart_puts(fml_slot_get(cur)->name);
        bsl_uart_puts(" keeps failing and no fallback, reset btry\r\n");
        return cur;
    }

    if (cur_ok != 0) {
        return cur;
    }

    *btry = 0U;
    bsl_uart_puts("[boot] switch: slot ");
    bsl_uart_puts(fml_slot_get(cur)->name);
    bsl_uart_puts(" invalid, use slot ");
    bsl_uart_puts(fml_slot_get(other)->name);
    bsl_uart_puts("\r\n");
    return other;
}

/* ---------------------------------------------------------------- 主流程 */
int main(void)
{
    bsl_board_init();
    boot_ind_off();

    /* 1) bootloader 起来了：蓝灯 1 Hz 闪烁 */
    bsl_led_set(BSL_LED_BLUE, 1);
    bsl_uart_puts("\r\n===== stm32f429 bootloader v" BOOT_VERSION_STR " =====\r\n");

    /* 1.1~1.2c) 复位源 / 写保护 / PVD / 上次崩溃现场 */
    report_reset_cause();
    report_protection();
    boot_log_panic();

    /* 1.2d) 报到（REQ-BOOT-015）：**不在这里**清 boot 槽记录的 btry。
     * 跳板每次跳转前把 btry 加一；清零点必须在"这份副本真的跑完"的地方——
     * 跳转 runtime 前（第 6 步）与进恢复模式时（boot_recovery_enter 内）。
     * v1.11 版本在 main 第一屏就清，导致"副本进得来但跑不完"（初始化到一半挂、
     * 选槽/写元数据时挂）永远累积不了计数，跳板也就换不掉坏副本；v1.13 修正。
     * v1.11 的"暂存区 -> RAM 拷贝器 -> 擦运行区"已删除：boot 升级改由跳板选副本，
     * boot 自己不再擦写任何正在执行的扇区。 */

    /* 1.3~1.4) 触发窗口：Y/B/R 与 KEY1 */
    input_window();

    /* 2~2b) 元数据与防降级下限 */
    fml_meta_t meta;
    load_meta(&meta);
    const uint16_t floor_ver = load_floor();

    /* 3) 两槽逐一校验 */
    fml_image_info_t info[FML_SLOT_COUNT];
    int ok[FML_SLOT_COUNT];
    check_slots(floor_ver, ok, info);

    if ((ok[0] == 0) && (ok[1] == 0)) {
        boot_recovery_enter(1);
    }

    /* 4) 选槽 */
    uint8_t btry = 0U;
    uint8_t target = select_slot(&meta, ok, &btry);
    if (target == SLOT_NONE) {
        boot_recovery_enter(1);
    }

    /* 5) btry+1 必须先落盘，再跳转 */
    if (btry < FML_TRY_MAX) {
        btry++;
    }
    meta.slot  = target;
    meta.btry  = btry;
    meta.seq   = meta.valid ? (uint16_t)(meta.seq + 1U) : 1U;
    meta.valid = 1;

    const int mrc = fml_meta_commit(&meta);
    if (mrc != 0) {
        /* 写不进元数据只影响回滚能力，不该阻止启动 */
        boot_log_err("[boot] warn: meta commit failed", mrc);
    } else {
        bsl_uart_puts("[boot] boot slot ");
        bsl_uart_puts(fml_slot_get(target)->name);
        bsl_uart_puts(" attempt ");
        bsl_uart_putu(btry);
        bsl_uart_puts("/");
        bsl_uart_putu(FML_TRY_MAX);
        bsl_uart_puts("\r\n");
    }

    /* 6) 跳转 */
    bsl_uart_puts("[boot] jumping to slot ");
    bsl_uart_puts(fml_slot_get(target)->name);
    bsl_uart_puts("\r\n");

    /* 走到这里说明这份 boot 副本跑完了：选槽有结论、元数据已落盘。
     * 两个计数都在这里清——
     *   fml_recov_clear：恢复模式重试计数，避免把隔了很久的几次故障累加成"放弃"；
     *   fml_bootslot_clear_btry：跳板记的副本重试计数（v1.13 从 main 第一屏挪来），
     *     只有真正跑到跳转点才算这一份副本健康，跑不完就留给跳板去换副本。 */
    (void)fml_recov_clear();
    (void)fml_bootslot_clear_btry();

    boot_ind_green(FML_GREEN_SHOW_MS);

    bsl_board_release_all();
    fml_jump_to_image(fml_slot_get(target)->base);
}
