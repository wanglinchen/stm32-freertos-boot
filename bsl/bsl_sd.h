/**
 * @file    bsl_sd.h
 * @brief   SD 卡（SDIO 1 位）总线驱动：认卡 + 单块读。
 *
 * 板级事实（原理图 Page 8 / J28）：CLK = PC12、CMD = PD2、D0 = PC8、D1 = PC9，AF12。
 * D2 = PC10 / D3 = PC11 与 USART3 同脚，所以板上只走 **1 位模式**——
 * 好处是 boot 可以"SD 卡升级 + USART3 日志"同时用，两者不冲突。
 *
 * 本层只做认卡与读块，不做文件系统、不写卡：
 *   CMD0 → CMD8 → CMD55/ACMD41 → CMD2 → CMD3 → CMD9 → CMD7（SDSC 再补 CMD16）。
 * 文件系统/包格式属于 fml，不属于总线。
 *
 * 时钟：SDIO 的内核时钟固定是 PLL48CK，所以本驱动会先把 PLL 跑起来
 * （只开 PLL、不改 SW，系统仍跑 HSI 16 MHz），详见 bsl_board_pll48_init()。
 *
 * 本层不 include fml / apl。
 */
#ifndef BSL_SD_H
#define BSL_SD_H

#include <stdint.h>

#define BSL_SD_BLOCK_BYTES  512U

/** 错误码（全部 < 0）。 */
#define BSL_SD_OK           0
#define BSL_SD_ERR_NOCARD  (-1)   /* 卡不在位 / 不上电应答 */
#define BSL_SD_ERR_BUS     (-2)   /* 命令超时 / CRC 错 */
#define BSL_SD_ERR_DATA    (-3)   /* 数据块超时或 CRC 错 */
#define BSL_SD_ERR_PARAM   (-4)

/**
 * @brief 上电并认卡（幂等：已认到卡直接返回 0）。
 * @return 0 成功；BSL_SD_ERR_* 负值
 * @note  卡不在位不是启动故障，调用方按"没有卡"处理即可。
 */
int bsl_sd_init(void);

/**
 * @brief 关时钟 + 断电，并清掉"已认卡"缓存，让下一次 bsl_sd_init() 从头认。
 *
 * 两个用途：
 *   1. 拔插卡之后必须能重新认卡——认卡状态是静态缓存的，不主动作废就会一直
 *      拿旧状态去发 CMD17，表现成"换了张卡还是读失败"；
 *   2. 跳转到 runtime 之前必须收手——SDIO 的时钟来自 PLL48，PLL 留在开着的
 *      状态跳走，会改变 app 看到的复位默认时钟状态。
 */
void bsl_sd_deinit(void);

/** 1 = 已认到卡；0 = 没有。 */
int bsl_sd_present(void);

/** 0 = 无卡，1 = SDSC（字节寻址），2 = SDHC/SDXC（块寻址）。 */
uint8_t bsl_sd_card_type(void);

/** 可寻址的 512 B 块数；无卡返回 0。SDSC 卡返回 0（不承诺容量）。 */
uint32_t bsl_sd_blocks(void);

/** 读一个块（512 B，buf 需 4 字节对齐）。 */
int bsl_sd_read_block(uint32_t lba, void *buf);

/**
 * @brief 单块写（CMD24），512 B。
 * @return 0 成功；BSL_SD_ERR_* 负值
 * @note  只服务于"把升级整包预置到卡上固定块号"（scripts/sdput.ps1）；
 *        不是通用文件系统写，会直接覆盖该块的内容。
 */
int bsl_sd_write_block(uint32_t lba, const void *buf);

/** 连续写 blocks 个块（逐块 CMD24）。 */
int bsl_sd_write(uint32_t lba, const void *buf, uint32_t blocks);

/**
 * @brief 连续读若干块（逐块 CMD17，不依赖多块模式的 CMD12 收尾）。
 * @param blocks 块数；0 直接返回 0
 * @note  逐块读比 CMD18 慢一点，但省掉 DATAEND/CMD12 的状态机，
 *        boot 里几百 KB 的包用这个速度已经够（12 MHz 下约 0.6 ms/块）。
 */
int bsl_sd_read(uint32_t lba, void *buf, uint32_t blocks);

/**
 * @brief 选择总线宽度（下一次 bsl_sd_init() 生效）。
 * @param width4 0 = 1 位（默认，只用 CLK/CMD/D0）；1 = 4 位
 * @note  4 位会占用 PC9/PC10/PC11（D1/D2/D3），其中 PC10/PC11 是 USART3 的
 *        TX/RX，两者不能同时用：想用 4 位就得放弃 USART3 升级口。
 */
void bsl_sd_set_width4(int width4);

/**
 * @brief 读卡登记在 CSD 里的写保护位（认卡时顺带取，不用再发命令）。
 * @return bit0 = TMP_WRITE_PROTECT（CMD42 可清），bit1 = PERM_WRITE_PROTECT
 */
int bsl_sd_write_protect(void);

/**
 * @brief 传输阶段固定在 400 kHz（认卡时钟），用于判断写通路失败是不是
 *        高速下的信号完整性问题。下一次 bsl_sd_init() 生效。
 */
void bsl_sd_set_slow(int slow);

/**
 * @brief 写一块再读回比对的通路自测（不依赖上位机）。
 * @param lba 测试块号，会覆盖该块内容
 * @param width4 0 = 1 位总线，1 = 4 位总线
 * @return 0 一致；-1 认卡失败，-2 写失败，-3 回读失败，-4 内容不一致
 */
int bsl_sd_self_test(uint32_t lba, int width4);

#endif /* BSL_SD_H */
