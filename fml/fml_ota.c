/**
 * @file    fml_ota.c
 * @brief   YMODEM-1K 会话层：块 0 解析 -> 收首块判归属 -> 擦除 -> 写 Flash -> EOT 收尾 -> 整包校验。
 *          传输层（链路选择 / CRC16 / 块收发）在 fml_ymodem.c。
 *
 * 为什么接收端在 boot 侧、而不是在 app 侧：
 *   升级时正在运行的镜像随时可能被自己覆盖，只有 boot 才知道"别擦自己"。
 *   而且两槽都坏时也必须能收——那种状态下根本没有 app。
 *
 * 实测坑（参考工程踩过，这里逐条规避）：
 *   1. 擦除不能早于"知道包属于谁"：块 0 只有文件名和长度，Reset 要到首块数据才出现。
 *      先擦再判，错包会先毁掉备份副本，然后在整包校验里报 reset out of range。
 *      现在擦除落在"上位机等首块 ACK"的窗口里（擦 4 个扇区几百 ms，上位机超时 15 s）。
 *   2. 每块写完立刻 ACK，别等整包——上位机 5 s 内收不到 ACK 就重发。
 *   3. 末块长度按头部给出的 size 截断，不能把 YMODEM 的填充字节写进 Flash，
 *      否则镜像尾部多出 0x1A/0x00，CRC32 对不上。
 *   4. CRC32 必须按 Flash 回读的数据算，而不是按接收缓冲算：
 *      写失败/越界只有回读才算得出来。
 */
#include "fml_ota.h"
#include "fml_ymodem.h"
#include "bsl_flash.h"
#include "bsl_time.h"
#include "bsl_uart.h"
#include "bsl_usb.h"
#include "fml_image.h"
#include "fml_floor.h"

/* 收包缓冲：1 KB 数据 + 头 3 B + CRC 2 B，留点余量 */
static uint8_t s_pkt[FML_YMD_DATA_MAX + 8U];

/* 链路选择保留 fml_ota 的名字，调用方（boot_update）不用改；实现在 fml_ymodem.c */
void fml_ota_set_link(int link)
{
    fml_ymd_set_link(link);
}

int fml_ota_link(void)
{
    return fml_ymd_link();
}

/** 解析块 0：文件名 + "size ver build [force]"；缺字段时给缺省值。 */
static void parse_header(const uint8_t *buf, uint32_t len,
                         uint32_t *size, uint16_t *ver, uint32_t *build_id,
                         int *force)
{
    *size     = 0U;
    *ver      = 1U;
    *build_id = 0U;
    *force    = 0;

    /* 第一个 NUL 之前是文件名，之后是参数串 */
    uint32_t i = 0U;
    while ((i < len) && (buf[i] != 0U)) {
        i++;
    }
    if (i >= len) {
        return;
    }
    i++;   /* 跳过 NUL */

    uint32_t field = 0U;
    uint32_t val   = 0U;
    int      have  = 0;

    for (; i < len; i++) {
        const uint8_t c = buf[i];

        if ((c >= (uint8_t)'0') && (c <= (uint8_t)'9')) {
            val = (val * 10U) + (uint32_t)(c - (uint8_t)'0');
            have = 1;
            continue;
        }
        if (have != 0) {
            if (field == 0U) {
                *size = val;
            } else if (field == 1U) {
                *ver = (uint16_t)val;
            } else if (field == 2U) {
                *build_id = val;
            } else if (field == 3U) {
                *force = (val != 0U) ? 1 : 0;
            }
            field++;
            val  = 0U;
            have = 0;
        }
        if (c == 0U) {
            break;
        }
    }
}

static int erase_target(const fml_ota_target_t *tgt)
{
    for (uint8_t s = tgt->first_sector; s <= tgt->last_sector; s++) {
        const int rc = bsl_flash_erase_sector(s);
        if (rc != 0) {
            return rc;      /* -3 = 电压不足，交给上层报明确原因 */
        }
    }
    return 0;
}

int fml_ota_target_from_slot(uint8_t slot, fml_ota_target_t *tgt)
{
    const fml_slot_t *s = fml_slot_get(slot);

    if (s == 0 || tgt == 0) {
        return -1;
    }
    tgt->base         = s->base;
    tgt->size         = s->size;
    tgt->first_sector = s->first_sector;
    tgt->last_sector  = s->last_sector;
    tgt->vec_lo       = s->base + FML_IMG_HDR_SIZE;
    tgt->vec_hi       = s->base + s->size;
    tgt->reject_lo    = 0U;                 /* app 槽不做"错副本"预检 */
    tgt->reject_hi    = 0U;
    tgt->check_floor  = 1U;                 /* app 槽：收包前按 floor 预检版本 */
    tgt->name         = s->name;
    return 0;
}

int fml_ota_receive_slot(uint8_t slot, fml_ota_progress_t progress)
{
    fml_ota_target_t tgt;

    if (fml_ota_target_from_slot(slot, &tgt) != 0) {
        return -1;
    }
    return fml_ota_receive(&tgt, progress);
}

static int ota_receive_body(const fml_ota_target_t *tgt, fml_ota_progress_t progress);

/**
 * @brief 对外入口：先把 Flash 解锁，收完（无论成功失败）再上锁。
 *
 * 这一层包装是必须的：bsl_flash_erase_sector / bsl_flash_write 只写 CR、不管 LOCK，
 * 若调用方没解锁，硬件会**静默忽略**擦写并让流程"成功"走完（v1.10 前串口/USB 通道
 * 就是这样报成功却一个字节都没落盘的）。解锁/加锁集中在这里，避免十几个 return 路径漏掉。
 */
int fml_ota_receive(const fml_ota_target_t *tgt, fml_ota_progress_t progress)
{
    bsl_flash_unlock();
    const int rc = ota_receive_body(tgt, progress);
    bsl_flash_lock();
    return rc;
}

static int ota_receive_body(const fml_ota_target_t *tgt, fml_ota_progress_t progress)
{
    if (tgt == 0 || tgt->name == 0) {
        return -1;
    }

    fml_ymd_flush();

    /* 擦除不再放在这里：要先从块 0 拿到包大小与版本，判过 floor 才允许动 Flash。
     * 顺序变成 "收块 0 -> 校验/预检 -> 擦除 -> ACK 块 0 -> 逐块写"，
     * 擦除落在"上位机等块 0 的 ACK"这个窗口里（约 1~4 s，上位机超时 15 s）。 */
    bsl_uart_puts("[ota] waiting for package header ...\r\n");

    /* ---- 块 0：文件名 + 长度 ---- */
    uint32_t img_size = 0U;
    uint16_t img_ver  = 1U;
    uint32_t build_id = 0U;
    int      force    = 0;
    int      got_header = 0;

    uint32_t deadline = bsl_time_ms();
    while (got_header == 0) {
        /* 每轮都发一次 'C'：上位机可能在触发后才打开串口（那一次 'C' 已经丢了），
         * 只有周期性重发，晚到的发送方才能接上。 */
        fml_ymd_send_crc_request();

        const int c = fml_ymd_getc(FML_YMD_IDLE_MS);
        if (c < 0) {
            /* 上位机开关串口时的 DTR/线路抖动会让 getc 立即返回错误，
             * 这不是"没人来"，按整体窗口判，别一次抖动就直接放弃。 */
            if ((uint32_t)(bsl_time_ms() - deadline) < FML_YMD_START_MS) {
                continue;
            }
            bsl_uart_puts("[ota] timeout waiting for sender\r\n");
            return -3;
        }
        if ((c != FML_YMD_SOH) && (c != FML_YMD_STX)) {
            if (c == FML_YMD_CAN) {
                return -3;
            }
            continue;                    /* 乱字节：再发一次 'C' */
        }

        uint32_t blen = 0U;
        uint8_t  seq  = 0U;
        const int rc = fml_ymd_recv_block((uint8_t)c, s_pkt, &blen, &seq);
        if (rc != 0) {
            fml_ymd_send(FML_YMD_NAK);
            if ((uint32_t)(bsl_time_ms() - deadline) > (FML_YMD_START_MS * 3U)) {
                return -3;
            }
            continue;
        }
        if (seq != 0U) {
            fml_ymd_send(FML_YMD_NAK);
            continue;
        }

        parse_header(s_pkt, blen, &img_size, &img_ver, &build_id, &force);
        /* 收的是整包：头 128 B 之外还要有内容，且"头 + payload"不能越过目标区。
         * 上界必须是 size <= 区容量 - 头长：写成 size <= 区容量会让恰好等于容量
         * 的包把尾巴写进下一个槽的头里（槽 A 尾部就是槽 B 的起始扇区）。 */
        if ((tgt->size <= FML_IMG_HDR_SIZE) || (img_size < 8U) ||
            (img_size > (tgt->size - FML_IMG_HDR_SIZE))) {
            bsl_uart_puts("[ota] bad size in header\r\n");
            fml_ymd_send(FML_YMD_CAN);
            fml_ymd_send(FML_YMD_CAN);
            return -3;
        }

        bsl_uart_puts("[ota] package size=");
        bsl_uart_putu(img_size);
        bsl_uart_puts(" pkg-ver=");
        bsl_uart_putu(img_ver);
        bsl_uart_puts(" pkg-build=");
        bsl_uart_puthex(build_id);
        if (force != 0) {
            bsl_uart_puts(" force=1");
        }
        bsl_uart_puts("\r\n");

        /* 防降级预检：必须放在擦除之前，否则"拒绝"也把目标槽擦空了。
         * 比的是块 0 的声明版本（上位机从包头读出来发的），权威版本仍在包头里：
         * 收完由 fml_image_check_vec 校验，boot 启动时的 floor 判定是最终闸门。 */
        if (tgt->check_floor != 0U) {
            uint16_t floor_ver = 0U;

            (void)fml_floor_load(&floor_ver);
            if ((force == 0) && (img_ver < floor_ver)) {
                bsl_uart_puts("[ota] reject: pkg v");
                bsl_uart_putu(img_ver);
                bsl_uart_puts(" < floor v");
                bsl_uart_putu(floor_ver);
                bsl_uart_puts(", slot untouched\r\n");
                bsl_uart_puts("[ota] hint: resend with -Force, or clear the floor");
                bsl_uart_puts(" (`floor 0` in the recovery shell)\r\n");
                fml_ymd_send(FML_YMD_CAN);
                fml_ymd_send(FML_YMD_CAN);
                return -6;
            }
            if (force != 0) {
                bsl_uart_puts("[ota] warning: force=1, floor precheck skipped\r\n");
            }
        }

        /* 这里不再擦除：擦除推迟到"首块数据到手"之后。
         * 原因：包头 128 B 里没有 Reset，Reset 在整包偏移 0x84，只存在于数据块里。
         * 若在这里就先擦，一个"给当前运行副本链接的包"会先毁掉另一份副本、再在整包
         * 校验里报 reset out of range——那时备份已经没了（2026-12-20 上板踩到）。
         * 现在：收块 0 -> 校验/预检 -> ACK -> 收首块 -> 按 Reset 判归属 -> 擦 -> 写。 */

        fml_ymd_send(FML_YMD_ACK);                    /* 只回 ACK，不再补 'C'：多一个字节会让
                                           * 上位机把 'C' 当成"重发本块"，块号错位 */
        got_header = 1;
    }

    /* ---- 数据块：整包从 tgt->base 开始落 ---- */
    uint32_t written = 0U;
    uint8_t  expect  = 1U;
    uint32_t retry   = 0U;
    int      erased  = 0;

    while (written < img_size) {
        const int c = fml_ymd_getc(FML_YMD_START_MS);
        if (c < 0) {
            bsl_uart_puts("[ota] stalled\r\n");
            return -3;
        }

        if (c == FML_YMD_CAN) {
            bsl_uart_puts("[ota] cancelled by sender\r\n");
            return -3;
        }
        if (c == FML_YMD_EOT) {
            break;                        /* 提前结束：按实际收到的算，下面会判不足 */
        }
        if ((c != FML_YMD_SOH) && (c != FML_YMD_STX)) {
            continue;
        }

        uint32_t blen = 0U;
        uint8_t  seq  = 0U;
        const int rc = fml_ymd_recv_block((uint8_t)c, s_pkt, &blen, &seq);

        if (rc != 0) {
            fml_ymd_send(FML_YMD_NAK);
            if (++retry > FML_YMD_RETRY_MAX) {
                bsl_uart_puts("[ota] too many bad blocks\r\n");
                return -3;
            }
            continue;
        }
        if (seq == (uint8_t)(expect - 1U)) {
            fml_ymd_send(FML_YMD_ACK);                /* 重传的旧块：已写过，只回 ACK */
            continue;
        }
        if (seq != expect) {
            fml_ymd_send(FML_YMD_NAK);
            if (++retry > FML_YMD_RETRY_MAX) {
                bsl_uart_puts("[ota] sequence lost\r\n");
                return -3;
            }
            continue;
        }

        /* 末块按剩余长度截断，绝不把 YMODEM 填充写进 Flash */
        const uint32_t remain = img_size - written;
        const uint32_t n = (blen < remain) ? blen : remain;

        /* 首次动 Flash 前：按首块里的 Reset 判断"这个包到底给谁链接的"。
         * 1 KB 块必然覆盖整包偏移 0x84；发送端若用 128 B 块，首块覆盖不到，
         * 这时只能退化成事后校验（老行为），不阻断。 */
        if (erased == 0) {
            if ((written == 0U) && (n >= (FML_IMG_HDR_SIZE + 8U))) {
                /* payload 前 8 B 就是 Cortex-M 的初始 MSP 与 Reset，Reset 在 payload+4
                 * 即整包偏移 0x84；比区间前先清 Thumb 位，和 fml_image 的判定一致 */
                const uint8_t *p = &s_pkt[FML_IMG_HDR_SIZE + 4U];
                const uint32_t reset = ((uint32_t)p[0] |
                                        ((uint32_t)p[1] << 8) |
                                        ((uint32_t)p[2] << 16) |
                                        ((uint32_t)p[3] << 24)) & ~1UL;

                if ((tgt->reject_hi > tgt->reject_lo) &&
                    (reset >= tgt->reject_lo) && (reset < tgt->reject_hi)) {
                    bsl_uart_puts("[ota] reject: package is linked for the RUNNING image (reset ");
                    bsl_uart_puthex(reset);
                    bsl_uart_puts("), target untouched\r\n");
                    bsl_uart_puts("[ota] hint: send the other copy's package\r\n");
                    fml_ymd_send(FML_YMD_CAN);
                    fml_ymd_send(FML_YMD_CAN);
                    return -7;
                }
                if ((reset < tgt->vec_lo) || (reset >= tgt->vec_hi)) {
                    bsl_uart_puts("[ota] reject: reset ");
                    bsl_uart_puthex(reset);
                    bsl_uart_puts(" fits neither the running nor the target region, target untouched\r\n");
                    fml_ymd_send(FML_YMD_CAN);
                    fml_ymd_send(FML_YMD_CAN);
                    return -8;
                }
            }

            bsl_uart_puts("[ota] erasing ");
            bsl_uart_puts(tgt->name);
            bsl_uart_puts(" ...\r\n");
            const int erc = erase_target(tgt);
            if (erc != 0) {
                if (erc == -3) {
                    bsl_uart_puts("[ota] abort: VDD below PVD threshold\r\n");
                } else {
                    bsl_uart_puts("[ota] erase failed\r\n");
                }
                return -2;
            }
            bsl_uart_puts("[ota] erase done\r\n");
            erased = 1;
        }

        const int wrc = bsl_flash_write(tgt->base + written, s_pkt, n);
        if (wrc != 0) {
            if (wrc == -3) {
                bsl_uart_puts("[ota] abort: VDD below PVD threshold at offset ");
            } else {
                bsl_uart_puts("[ota] flash write failed at offset ");
            }
            bsl_uart_putu(written);
            bsl_uart_puts("\r\n");
            return -4;
        }

        written += n;
        expect++;
        retry = 0;
        fml_ymd_send(FML_YMD_ACK);

        if (progress != 0) {
            progress(written, img_size);
        }
    }

    if (written != img_size) {
        bsl_uart_puts("[ota] short image: got ");
        bsl_uart_putu(written);
        bsl_uart_puts(" of ");
        bsl_uart_putu(img_size);
        bsl_uart_puts("\r\n");
        return -4;
    }

    /* ---- EOT 握手：先 NAK 探一次，真的 EOT 再 ACK ---- */
    fml_ymd_send(FML_YMD_NAK);
    const int eot = fml_ymd_getc(FML_YMD_BYTE_MS);
    if (eot != (int)FML_YMD_EOT) {
        bsl_uart_puts("[ota] eot handshake failed\r\n");
        return -3;
    }
    fml_ymd_send(FML_YMD_ACK);
    fml_ymd_send_crc_request();                   /* 请求下一个文件的块 0（空包） */

    /* 空包（全 0 的块 0）= 结束，ACK 后完成 */
    const int c2 = fml_ymd_getc(FML_YMD_START_MS);
    if ((c2 == (int)FML_YMD_SOH) || (c2 == (int)FML_YMD_STX)) {
        uint32_t blen = 0U;
        uint8_t  seq  = 0U;
        (void)fml_ymd_recv_block((uint8_t)c2, s_pkt, &blen, &seq);
        fml_ymd_send(FML_YMD_ACK);
    }

    /* ---- 整包校验：头/CRC32/签名都由包自己带，boot 不重建头 ---- */
    fml_image_info_t info;
    const int vrc = fml_image_check_vec(tgt->base, tgt->size, &info,
                                        tgt->vec_lo, tgt->vec_hi);
    if (vrc != 0) {
        bsl_uart_puts("[ota] verify failed after write: ");
        bsl_uart_puts(fml_image_strerror(vrc));
        bsl_uart_puts("\r\n");
        return -5;
    }

    bsl_uart_puts("[ota] done: v");
    bsl_uart_putu(info.img_ver);
    bsl_uart_puts(" payload=");
    bsl_uart_putu(info.size);
    bsl_uart_puts(" crc=");
    bsl_uart_puthex(info.crc32);
    bsl_uart_puts(" sig=");
    bsl_uart_puts((info.signed_ok != 0U) ? "ok" : "none");
    bsl_uart_puts("\r\n");
    return 0;
}
