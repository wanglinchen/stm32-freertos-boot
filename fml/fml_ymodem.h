/**
 * @file    fml_ymodem.h
 * @brief   YMODEM-1K 的传输层与块层：链路选择、CRC16、块收发。
 *
 * 只关心"字节怎么进出、一块怎么算对"，不认识槽、不认识镜像头。
 * 会话层（块 0 解析 / 擦除 / 写 Flash / EOT 收尾 / 整包校验）在 fml_ota.c。
 */
#ifndef FML_YMODEM_H
#define FML_YMODEM_H

#include <stdint.h>

/* ---- 控制字节（YMODEM / XMODEM-CRC 标准值） ---- */
#define FML_YMD_SOH         0x01U
#define FML_YMD_STX         0x02U
#define FML_YMD_EOT         0x04U
#define FML_YMD_ACK         0x06U
#define FML_YMD_NAK         0x15U
#define FML_YMD_CAN         0x18U
#define FML_YMD_CRC         0x43U   /* 'C'：请求 CRC16 模式 */

/* ---- 时序与重试 ---- */
#ifndef FML_YMD_DATA_MAX
#define FML_YMD_DATA_MAX    1024U   /* 1K 包的数据段长度 */
#endif
#define FML_YMD_BYTE_MS     3000U   /* 块内单字节超时 */
#define FML_YMD_START_MS    60000U  /* 等上位机发起传输：给人留足时间点脚本 */
#define FML_YMD_IDLE_MS     1000U   /* 等块 0 期间每隔这么久重发一次 'C'（上位机可能晚到） */
#ifndef FML_YMD_RETRY_MAX
#define FML_YMD_RETRY_MAX   10U
#endif

/* ---- 链路标识（与 fml_ota_link() 的返回值一致） ---- */
#define FML_YMD_LINK_UART   0
#define FML_YMD_LINK_USB    1

/** 选链路：串口（默认）或 USB CDC。 */
void fml_ymd_set_link(int link);

/** 当前链路。 */
int fml_ymd_link(void);

/** 带超时读一个字节；<0 = 超时。 */
int fml_ymd_getc(uint32_t timeout_ms);

/** 写一个字节。 */
void fml_ymd_putc(uint8_t c);

/** 丢掉接收侧残留（半帧、握手噪声）。 */
void fml_ymd_flush(void);

/** 发一个控制字节。 */
void fml_ymd_send(uint8_t c);

/** 发 'C'，请求上位机按 CRC16 模式开始/继续。 */
void fml_ymd_send_crc_request(void);

/** XMODEM CRC16（init = 0，多项式 0x1021）。 */
uint16_t fml_ymd_crc16(const uint8_t *data, uint32_t len);

/**
 * @brief 收一个数据块（首字节 type 已由调用方读走）。
 * @param len 输出数据段长度（SOH=128，STX=1024）
 * @param seq 输出块序号
 * @return 0 成功；-1 超时/断流（已 flush）；-2 CRC 或序号取反不匹配
 */
int fml_ymd_recv_block(uint8_t type, uint8_t *buf, uint32_t *len, uint8_t *seq);

#endif /* FML_YMODEM_H */
