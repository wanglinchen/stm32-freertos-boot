/**
 * @file    fml_ota.h
 * @brief   YMODEM 串口升级接收端：把收到的**整包**（128 B 头 + payload）写进目标区。
 *
 * 传整包而不是裸 .bin（v1.5 起的变化）：
 *   签名必须由上位机在打包时产生，boot 自己算签名等于自己给自己开证明。
 *   所以串口传的字节流就是 mkupdate.py 打出来的 update.bin，
 *   boot 只负责落盘 + 校验（CRC32 + HMAC-SHA256），不再自行构造镜像头。
 *
 * 上位机包头约定（本工程自定义，见 scripts/ota-send.ps1）：
 *   块 0 数据 = "<文件名>\0<size> <img_ver> <build_id>\0"
 *   其中 size 必须等于整包字节数；标准 sz 发的 "<name>\0<size> <mtime>" 也能解析。
 *
 * 同一套接收逻辑服务三个目标（app A / app B / boot 非活动副本），
 * 差异只在"写哪儿、擦哪几个扇区、Reset 向量允许落在哪段"。
 */
#ifndef FML_OTA_H
#define FML_OTA_H

#include <stdint.h>

/** 写进度回调（done/total 字节），可为 NULL。 */
typedef void (*fml_ota_progress_t)(uint32_t done, uint32_t total);

/** 接收目标（地址 / 容量 / 扇区区间 / 向量范围）。 */typedef struct {
    uint32_t base;
    uint32_t size;
    uint8_t  first_sector;
    uint8_t  last_sector;
    uint32_t vec_lo;      /* Reset 允许范围 [vec_lo, vec_hi) */
    uint32_t vec_hi;
    /**
     * 拒绝区间：Reset 落在 [reject_lo, reject_hi) 说明这个包是给**当前正在运行的
     * 那份镜像**链接的，收下来只会毁掉另一份。两者相等（0/0）= 不做这项预检。
     * boot 副本把它设成活动副本区间；app 槽暂未使用。
     */
    uint32_t reject_lo;
    uint32_t reject_hi;
    /**
     * 1 = 收包前按 floor 预检版本（app 槽必须为 1）。
     * boot 副本为 0：boot 包和 app 是两套版本号，拿 app 的下限去卡 boot 包会误拒。
     */
    uint8_t  check_floor;
    const char *name;
} fml_ota_target_t;

/** 由槽号 0/1 生成目标描述（越界返回 -1）。 */
int fml_ota_target_from_slot(uint8_t slot, fml_ota_target_t *tgt);

/* ---------------------------------------------------------------- 链路选择
 * v1.7 起 YMODEM 可以在两条链路上跑：日志串口（USART1/3）与 USB CDC-ACM。
 * 差别只在"字节从哪来"，校验、擦写、灯语完全同一套。
 * 日志始终走串口——USB 链路上只有 YMODEM 握手字节，掺日志会把上位机搞乱。
 */
#define FML_OTA_LINK_UART 0
#define FML_OTA_LINK_USB  1

/** 切链路（默认 UART）。传非法值按 UART 处理。 */
void fml_ota_set_link(int link);

/** 当前链路（FML_OTA_LINK_*）。 */
int fml_ota_link(void);

/**
 * @brief 进入 YMODEM 接收，把整包写进 tgt。
 *
 * 阻塞执行：擦除 -> 发 'C' -> 收块 -> 写 Flash -> 整体校验（含验签）。
 * 期间蓝灯常亮（调用方负责）。
 *
 * @return 0 成功（区内已是校验通过的镜像，但元数据尚未切换，由调用方决定）；
 *         -1 参数错；-2 擦除失败；-3 超时/对端取消；-4 写 Flash 失败；
 *         -5 整包校验失败（含未签名/签名不符）；
 *         -6 版本低于 floor 下限（**未擦除**，目标区原样保留；上位机加 force 可绕过预检，
 *            但 boot 启动时的 floor 判定仍是最终闸门）；
 *         -7 包链接在**当前正在运行的**那份镜像上（Reset 落在 reject 区间，
 *            在擦除前用首块数据判出，**目标区一个字节都没动**）；
 *         -8 包的 Reset 既不落在目标区、也不落在运行区（多半拿错了包，同样未擦除）。
 */
int fml_ota_receive(const fml_ota_target_t *tgt, fml_ota_progress_t progress);

/** 兼容旧调用：按槽号接收 app 整包。 */
int fml_ota_receive_slot(uint8_t slot, fml_ota_progress_t progress);

#endif /* FML_OTA_H */
