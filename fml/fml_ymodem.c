/**
 * @file    fml_ymodem.c
 * @brief   YMODEM-1K 传输层 + 块层实现。
 *
 * 与"字节从哪来"解耦：串口和 USB 只差三件事——收一个字节、发一个字节、
 * 进传输前清残留。日志（[ota] ...）永远走控制台口 USART1：数据链路上只有握手字节，
 * 混进日志会把上位机解析搞乱。串口链路的数据口是 USART3（bsl_uart_up_*），
 * 日志另走控制台 USART1（bsl_uart_*），两根口互不干扰。
 */
#include "fml_ymodem.h"

#include "bsl_uart.h"
#include "bsl_usb.h"

static uint8_t s_link;

void fml_ymd_set_link(int link)
{
    s_link = (uint8_t)((link == FML_YMD_LINK_USB) ? FML_YMD_LINK_USB : FML_YMD_LINK_UART);
}

int fml_ymd_link(void)
{
    return (int)s_link;
}

int fml_ymd_getc(uint32_t timeout_ms)
{
    return (s_link == FML_YMD_LINK_USB) ? bsl_usb_getc(timeout_ms)
                                        : bsl_uart_up_getc(timeout_ms);
}

void fml_ymd_putc(uint8_t c)
{
    if (s_link == FML_YMD_LINK_USB) {
        bsl_usb_putc((char)c);
    } else {
        bsl_uart_up_putc((char)c);
    }
}

void fml_ymd_flush(void)
{
    if (s_link == FML_YMD_LINK_USB) {
        bsl_usb_rx_flush();
    } else {
        bsl_uart_up_rx_flush();
    }
}

void fml_ymd_send(uint8_t c)
{
    fml_ymd_putc(c);
}

void fml_ymd_send_crc_request(void)
{
    fml_ymd_send(FML_YMD_CRC);
}

uint16_t fml_ymd_crc16(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0U;      /* XMODEM 用 init 0，不是 CCITT 的 0xFFFF */

    for (uint32_t i = 0U; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (uint32_t b = 0U; b < 8U; b++) {
            crc = ((crc & 0x8000U) != 0U)
                      ? (uint16_t)((uint16_t)(crc << 1) ^ 0x1021U)
                      : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

int fml_ymd_recv_block(uint8_t type, uint8_t *buf, uint32_t *len, uint8_t *seq)
{
    const uint32_t n = (type == FML_YMD_STX) ? FML_YMD_DATA_MAX : 128U;

    const int sn  = fml_ymd_getc(FML_YMD_BYTE_MS);
    const int nsn = fml_ymd_getc(FML_YMD_BYTE_MS);
    if ((sn < 0) || (nsn < 0)) {
        fml_ymd_flush();       /* 半帧残字节必须丢掉，否则后续块全部错位 */
        return -1;
    }

    for (uint32_t i = 0U; i < n; i++) {
        const int c = fml_ymd_getc(FML_YMD_BYTE_MS);
        if (c < 0) {
            fml_ymd_flush();
            return -1;
        }
        buf[i] = (uint8_t)c;
    }

    const int ch = fml_ymd_getc(FML_YMD_BYTE_MS);
    const int cl = fml_ymd_getc(FML_YMD_BYTE_MS);
    if ((ch < 0) || (cl < 0)) {
        fml_ymd_flush();
        return -1;
    }

    const uint16_t got = (uint16_t)(((uint16_t)ch << 8) | (uint16_t)cl);
    if (got != fml_ymd_crc16(buf, n)) {
        return -2;
    }
    if ((uint8_t)sn != (uint8_t)(~(uint8_t)nsn)) {
        return -2;
    }

    *len = n;
    *seq = (uint8_t)sn;
    return 0;
}
