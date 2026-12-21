/**
 * @file    main.c
 * @brief   跳板（S0）：读 EEPROM 记录 -> 验两份 boot 副本 -> 选一份 -> 跳。
 *
 * 为什么单独编译、不并进 boot：
 *   跳板的全部价值在于"boot 坏掉时它还能跑"。它不能 include boot 的任何头/源
 *   （bsl/fml/apl 一行都不用），串口输出、EEPROM 读、CRC 校验全部裸寄存器重写。
 *   代价是重复代码，收益是"boot 编译挂了，跳板仍然编得出来、仍然能验"。
 *
 * 构建与产物：
 *   .\scripts\build.ps1 -Slot s0   ->  build\boot-s0.bin（首 8 字节 = MSP + Reset）
 *   本文件虽与 boot 源码同在 apl\ 下，但不在 scripts\build.ps1 的 $Sources 列表里，
 *   不参与副本 A/B 的编译；它只由 -Slot s0 单独编译、按 project\stm32f429_s0.ld 链接。
 *   烧写走 scripts\flash.ps1（-Mode jumper 或 -Mode migrate），写入后由 WRP 冻结。
 *
 * 原型形态（JUMPER_PROTO=1，跑 RAM、副本用 S4/S11）只作历史保留，构建链不再产出：
 * 六种决策场景已在真板验完，正式版已进 S0 冻结。
 * 真跳由 JUMPER_JUMP 控制：正式版恒为 1（选了副本却不跳就是一块砖）。
 *
 * 依赖：无。不用 HAL、不用 boot 的 bsl 层，全部裸寄存器（HSI 16 MHz 直跑）。
 */
#include <stdint.h>

/* ------------------------------------------------------------ 编译开关 */
#ifndef JUMPER_PROTO
#define JUMPER_PROTO   0        /* 0 = 正式（S1-S3/S4）；1 = 原型（S4/S11，历史保留） */
#endif
#ifndef JUMPER_JUMP
#define JUMPER_JUMP    1        /* 1 = 决策后真跳，0 = 只打印 */
#endif

#if JUMPER_PROTO
#define BASE_A      0x08010000UL    /* 原型：S4，64 KB */
#define SIZE_A      0x00010000UL
#define BASE_B      0x080E0000UL    /* 原型：S11，128 KB（B 槽尾部，当前空闲） */
#define SIZE_B      0x00020000UL
#else
#define BASE_A      0x08004000UL    /* 正式：S1-S3，48 KB */
#define SIZE_A      0x0000C000UL
#define BASE_B      0x08010000UL    /* 正式：S4，64 KB */
#define SIZE_B      0x00010000UL
#endif

#define HDR_SIZE        0x80UL
#define HDR_MAGIC       0x544F4F42UL    /* 'BOOT' */
#define HDR_VER_EXPECT  2U

#define TRY_MAX         3U

/* boot 槽记录：与 app 元数据同构，放 0x10 / 0x90 */
#define REC_COPY0       0x10U
#define REC_COPY1       0x90U
#define REC_SIZE        12U
#define REC_MAGIC       0x4C535442UL    /* 'B''T''S''L' */
#define REC_CRC_SPAN    8U              /* magic+seq+slot+btry，与 fml_meta 一致 */

#define EEPROM_ADDR     0x50U
#define EEPROM_PAGE     8U

#define DBG_ADDR        0x2001F000UL    /* 决策结果，供 SWD 读；距栈顶 4 KB 以上 */

/* ------------------------------------------------------------ 寄存器 */
#define REG(a)      (*(volatile uint32_t *)(uintptr_t)(a))

#define RCC_BASE        0x40023800UL
#define RCC_AHB1ENR     REG(RCC_BASE + 0x30UL)
#define RCC_APB2ENR     REG(RCC_BASE + 0x44UL)
#define AHB1_GPIOA      (1UL << 0)
#define AHB1_GPIOB      (1UL << 1)
#define AHB1_GPIOH      (1UL << 7)
#define APB2_USART1     (1UL << 4)

#define GPIOA_BASE      0x40020000UL
#define GPIOB_BASE      0x40020400UL
#define GPIOH_BASE      0x40021C00UL

#define MODER(p)        REG((p) + 0x00UL)
#define OTYPER(p)       REG((p) + 0x04UL)
#define OSPEEDR(p)      REG((p) + 0x08UL)
#define PUPDR(p)        REG((p) + 0x0CUL)
#define IDR(p)          REG((p) + 0x10UL)
#define BSRR(p)         REG((p) + 0x18UL)
#define AFR(p)          REG((p) + 0x20UL)

#define USART1_BASE     0x40011000UL
#define US_SR           REG(USART1_BASE + 0x00UL)
#define US_DR           REG(USART1_BASE + 0x04UL)
#define US_BRR          REG(USART1_BASE + 0x08UL)
#define US_CR1          REG(USART1_BASE + 0x0CUL)
#define US_SR_TXE       (1UL << 7)
#define US_SR_RXNE      (1UL << 5)
#define US_CR1_RE       (1UL << 2)
#define US_CR1_TE       (1UL << 3)
#define US_CR1_UE       (1UL << 13)

#define SYSCLK_HZ       16000000UL
#define UART_BAUD       115200UL

/* flash 里裸指针读：16 MHz 下 0 等待周期，可直接读 */
#define FLASH32(a)      (*(const volatile uint32_t *)(uintptr_t)(a))
#define FLASH8(a)       (*(const volatile uint8_t  *)(uintptr_t)(a))

/* ------------------------------------------------------------ 小工具 */
static void dly(void)
{
    for (volatile uint32_t i = 0U; i < 12U; i++) {
    }
}

static void dly_ms(uint32_t ms)
{
    /* 16 MHz + volatile 空转约 5 周期/圈，20000 圈 ≈ 6 ms，取整不追求精确 */
    while (ms-- != 0U) {
        for (volatile uint32_t j = 0U; j < 20000U; j++) {
        }
    }
}

static void mem_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0U; i < n; i++) {
        b[i] = 0U;
    }
}

static int mem_eq(const void *a, const void *b, uint32_t n)
{
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    for (uint32_t i = 0U; i < n; i++) {
        if (x[i] != y[i]) {
            return 0;
        }
    }
    return 1;
}

/* ------------------------------------------------------------ 串口 */
static void uart_init(void)
{
    RCC_AHB1ENR |= AHB1_GPIOA;
    RCC_APB2ENR |= APB2_USART1;

    /* PA9 = TX, PA10 = RX, AF7 */
    MODER(GPIOA_BASE) = (MODER(GPIOA_BASE) & ~((3UL << 18) | (3UL << 20)))
                      | (2UL << 18) | (2UL << 20);
    AFR(GPIOA_BASE + 0x04UL) &= ~((0xFUL << 4) | (0xFUL << 8));
    AFR(GPIOA_BASE + 0x04UL) |= (7UL << 4) | (7UL << 8);

    US_CR1 = 0U;
    US_BRR = (SYSCLK_HZ + (UART_BAUD / 2U)) / UART_BAUD;
    US_CR1 = US_CR1_TE | US_CR1_RE | US_CR1_UE;
}

static void uart_putc(char c)
{
    uint32_t guard = 200000UL;
    while (((US_SR & US_SR_TXE) == 0U) && (--guard != 0U)) {
    }
    US_DR = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s)
{
    while (*s != '\0') {
        uart_putc(*s++);
    }
}

static void uart_puthex(uint32_t v, uint32_t digits)
{
    static const char hex[] = "0123456789ABCDEF";
    for (uint32_t i = 0U; i < digits; i++) {
        uart_putc(hex[(v >> ((digits - 1U - i) * 4U)) & 0xFUL]);
    }
}

static void uart_putu(uint32_t v)
{
    char buf[11];
    uint32_t n = 0U;
    if (v == 0U) {
        uart_putc('0');
        return;
    }
    while ((v != 0U) && (n < sizeof(buf))) {
        buf[n++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    while (n != 0U) {
        uart_putc(buf[--n]);
    }
}

#if JUMPER_PROTO
/** 非阻塞读一个字节；timeout 圈数内没数据返回 -1。只有原型命令要用。 */
static int uart_getc(uint32_t timeout)
{
    while (timeout-- != 0U) {
        if ((US_SR & US_SR_RXNE) != 0U) {
            return (int)(US_DR & 0xFFUL);
        }
    }
    return -1;
}
#endif

/* ------------------------------------------------------------ LED（PH10 蓝，低电平亮） */
static void led_init(void)
{
    RCC_AHB1ENR |= AHB1_GPIOH;
    MODER(GPIOH_BASE) = (MODER(GPIOH_BASE) & ~(3UL << 20)) | (1UL << 20);
    BSRR(GPIOH_BASE) = (1UL << 10);          /* 灭：ODR=1 */
}

static void led_blue(int on)
{
    BSRR(GPIOH_BASE) = on ? (1UL << (10U + 16U)) : (1UL << 10);
}

/* ------------------------------------------------------------ I2C（位操作，抄 bsl_eeprom 时序） */
static void eeprom_pin_setup(void)
{
    RCC_AHB1ENR |= AHB1_GPIOB;
    for (uint32_t pin = 6U; pin <= 7U; pin++) {
        const uint32_t sh = pin * 2U;
        OTYPER(GPIOB_BASE) |= (1UL << pin);                 /* 开漏 */
        OSPEEDR(GPIOB_BASE) |= (3UL << sh);
        PUPDR(GPIOB_BASE) &= ~(3UL << sh);                  /* 板上有 4.7K 上拉 */
        MODER(GPIOB_BASE) = (MODER(GPIOB_BASE) & ~(3UL << sh)) | (1UL << sh);
        BSRR(GPIOB_BASE) = (1UL << pin);
    }
}

static void scl_write(uint32_t level)
{
    BSRR(GPIOB_BASE) = level ? (1UL << 6) : (1UL << (6U + 16U));
}

static void sda_write(uint32_t level)
{
    BSRR(GPIOB_BASE) = level ? (1UL << 7) : (1UL << (7U + 16U));
}

static uint32_t sda_read(void)
{
    const uint32_t moder = MODER(GPIOB_BASE);
    MODER(GPIOB_BASE) = moder & ~(3UL << 14);               /* PB7 输入 */
    dly();
    const uint32_t v = (IDR(GPIOB_BASE) >> 7) & 1UL;
    MODER(GPIOB_BASE) = (moder & ~(3UL << 14)) | (1UL << 14);
    return v;
}

static void i2c_start(void)
{
    sda_write(1U);
    scl_write(1U);
    dly();
    sda_write(0U);
    dly();
    scl_write(0U);
    dly();
}

static void i2c_stop(void)
{
    sda_write(0U);
    dly();
    scl_write(1U);
    dly();
    sda_write(1U);
    dly();
}

static int i2c_write_byte(uint8_t byte)
{
    for (uint32_t i = 0U; i < 8U; i++) {
        sda_write(((uint32_t)byte >> (7U - i)) & 1UL);
        dly();
        scl_write(1U);
        dly();
        scl_write(0U);
    }
    sda_write(1U);
    dly();
    scl_write(1U);
    dly();
    const uint32_t ack = sda_read();
    scl_write(0U);
    dly();
    return (ack == 0UL) ? 0 : -1;
}

static uint8_t i2c_read_byte(int send_ack)
{
    uint8_t byte = 0U;
    sda_write(1U);
    for (uint32_t i = 0U; i < 8U; i++) {
        dly();
        scl_write(1U);
        dly();
        byte = (uint8_t)((byte << 1) | (uint8_t)sda_read());
        scl_write(0U);
    }
    sda_write(send_ack ? 0U : 1U);
    dly();
    scl_write(1U);
    dly();
    scl_write(0U);
    sda_write(1U);
    dly();
    return byte;
}

static void eeprom_init(void)
{
    eeprom_pin_setup();
    /* 解卡：从机若在传输中途掉电，可能把 SDA 拉死 */
    for (uint32_t i = 0U; i < 9U; i++) {
        scl_write(0U);
        dly();
        scl_write(1U);
        dly();
    }
    i2c_stop();
}

static int eeprom_read(uint8_t addr, uint8_t *buf, uint32_t len)
{
    i2c_start();
    if (i2c_write_byte((uint8_t)(EEPROM_ADDR << 1)) != 0) {
        i2c_stop();
        return -2;
    }
    if (i2c_write_byte(addr) != 0) {
        i2c_stop();
        return -2;
    }
    i2c_start();
    if (i2c_write_byte((uint8_t)((EEPROM_ADDR << 1) | 1U)) != 0) {
        i2c_stop();
        return -2;
    }
    for (uint32_t i = 0U; i < len; i++) {
        buf[i] = i2c_read_byte((i + 1U) < len);
    }
    i2c_stop();
    return 0;
}

static int eeprom_write_page(uint8_t mem, const uint8_t *buf, uint32_t len)
{
    i2c_start();
    if (i2c_write_byte((uint8_t)(EEPROM_ADDR << 1)) != 0) {
        i2c_stop();
        return -2;
    }
    if (i2c_write_byte(mem) != 0) {
        i2c_stop();
        return -2;
    }
    for (uint32_t i = 0U; i < len; i++) {
        if (i2c_write_byte(buf[i]) != 0) {
            i2c_stop();
            return -2;
        }
    }
    i2c_stop();
    return 0;
}

static int eeprom_write(uint8_t addr, const uint8_t *buf, uint32_t len)
{
    uint8_t mem = addr;
    const uint8_t *p = buf;
    uint32_t left = len;

    while (left != 0U) {
        const uint32_t page_left = EEPROM_PAGE - (mem % EEPROM_PAGE);
        const uint32_t chunk = (left < page_left) ? left : page_left;
        if (eeprom_write_page(mem, p, chunk) != 0) {
            return -2;
        }
        dly_ms(6U);                       /* 等内部写周期，否则下一帧 NACK */
        mem  = (uint8_t)(mem + chunk);
        p   += chunk;
        left -= chunk;
    }
    return 0;
}

/* ------------------------------------------------------------ 校验 */
static uint16_t crc16_calc(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0xFFFFU;
    for (uint32_t i = 0U; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (uint32_t b = 0U; b < 8U; b++) {
            if ((crc & 0x8000U) != 0U) {
                crc = (uint16_t)((uint16_t)(crc << 1) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

static uint32_t crc32_calc(uint32_t base, uint32_t len)
{
    uint32_t c = 0xFFFFFFFFUL;
    for (uint32_t i = 0U; i < len; i++) {
        c ^= FLASH8(base + i);
        for (uint32_t k = 0U; k < 8U; k++) {
            c = (c >> 1) ^ (0xEDB88320UL & (0UL - (c & 1UL)));
        }
    }
    return c ^ 0xFFFFFFFFUL;
}

/* ------------------------------------------------------------ 副本探测 */
typedef struct {
    int      ok;
    uint32_t ver;
    uint32_t size;
    uint32_t crc;
    uint32_t reset;      /* payload 的 Reset 向量 */
    const char *why;     /* 失败原因 */
} img_t;

static int probe(uint32_t base, uint32_t region, img_t *out)
{
    mem_zero(out, sizeof(*out));

    if (FLASH32(base) != HDR_MAGIC) {
        out->why = "magic";
        return -1;
    }
    if ((uint32_t)(FLASH32(base + 4U) & 0xFFFFUL) != HDR_VER_EXPECT) {
        out->why = "hdr_ver";
        return -1;
    }

    const uint32_t size = FLASH32(base + 8U);
    const uint32_t crc  = FLASH32(base + 12U);

    if ((size == 0U) || (size > (region - HDR_SIZE))) {
        out->why = "size";
        return -1;
    }
    if (crc32_calc(base + HDR_SIZE, size) != crc) {
        out->why = "crc32";
        return -1;
    }

    const uint32_t msp   = FLASH32(base + HDR_SIZE);
    const uint32_t reset = FLASH32(base + HDR_SIZE + 4U);
    if ((msp < 0x20000000UL) || (msp > 0x20020000UL)) {
        out->why = "msp";
        return -1;
    }
#if JUMPER_PROTO
    /* 原型里的假副本是用"编给运行区 0x08000000"的 boot.bin 打的，向量不会落在
     * 测试区自身范围内。原型不真跳，所以只要求落在片内 Flash 即可。 */
    if ((reset < 0x08000000UL) || (reset >= 0x08100000UL)) {
        out->why = "reset";
        return -1;
    }
#else
    /* 正式版：向量必须落在本副本自己的区间内，否则跳进去必然跑飞 */
    if ((reset < (base + HDR_SIZE)) || (reset >= (base + region))) {
        out->why = "reset";
        return -1;
    }
#endif

    out->ok    = 1;
    out->ver   = (uint32_t)(FLASH32(base + 4U) >> 16);
    out->size  = size;
    out->crc   = crc;
    out->reset = reset;
    out->why   = "ok";
    return 0;
}

/* ------------------------------------------------------------ boot 槽记录 */
typedef struct {
    uint32_t magic;
    uint16_t seq;
    uint8_t  slot;
    uint8_t  btry;
    uint16_t crc16;
    uint16_t rsvd;
} rec_t;

typedef struct {
    uint8_t  slot;
    uint8_t  btry;
    uint16_t seq;
} rec_view_t;

static int rec_ok(const rec_t *r)
{
    if (r->magic != REC_MAGIC) {
        return 0;
    }
    if (r->slot >= 2U) {
        return 0;
    }
    return (crc16_calc((const uint8_t *)r, REC_CRC_SPAN) == r->crc16) ? 1 : 0;
}

static int rec_read_copy(uint8_t addr, rec_t *out)
{
    if (eeprom_read(addr, (uint8_t *)out, REC_SIZE) != 0) {
        return -1;
    }
    return rec_ok(out) ? 0 : -2;
}

static int seq_newer(uint16_t a, uint16_t b)
{
    return (int16_t)(a - b) > 0;
}

/** @return 1 = 有有效记录，0 = 无（*out 置默认值） */
static int rec_load(rec_t *out)
{
    rec_t r0;
    rec_t r1;
    const int ok0 = (rec_read_copy(REC_COPY0, &r0) == 0);
    const int ok1 = (rec_read_copy(REC_COPY1, &r1) == 0);

    const rec_t *pick;
    if (ok0 != 0 && ok1 != 0) {
        pick = seq_newer(r0.seq, r1.seq) ? &r0 : &r1;
    } else if (ok0 != 0) {
        pick = &r0;
    } else if (ok1 != 0) {
        pick = &r1;
    } else {
        mem_zero(out, sizeof(*out));
        return 0;
    }
    *out = *pick;
    return 1;
}

static int rec_commit(const rec_view_t *v)
{
    rec_t r0;
    rec_t r1;
    const int ok0 = (rec_read_copy(REC_COPY0, &r0) == 0);
    const int ok1 = (rec_read_copy(REC_COPY1, &r1) == 0);

    /* 只覆盖较旧（或损坏）的那一份 */
    uint8_t target = REC_COPY0;
    if (ok0 != 0 && ok1 != 0) {
        target = seq_newer(r0.seq, r1.seq) ? REC_COPY1 : REC_COPY0;
    } else if (ok0 != 0) {
        target = REC_COPY1;
    }

    rec_t rec;
    mem_zero(&rec, sizeof(rec));
    rec.magic = REC_MAGIC;
    rec.seq   = v->seq;
    rec.slot  = v->slot;
    rec.btry  = v->btry;
    rec.crc16 = crc16_calc((const uint8_t *)&rec, REC_CRC_SPAN);

    if (eeprom_write(target, (const uint8_t *)&rec, REC_SIZE) != 0) {
        return -2;
    }

    rec_t back;
    if (eeprom_read(target, (uint8_t *)&back, REC_SIZE) != 0) {
        return -3;
    }
    return mem_eq(&rec, &back, REC_SIZE) ? 0 : -4;
}

#if JUMPER_PROTO
static int rec_clear(void)
{
    uint8_t zero[REC_SIZE];
    mem_zero(zero, sizeof(zero));
    if (eeprom_write(REC_COPY0, zero, REC_SIZE) != 0) {
        return -1;
    }
    return (eeprom_write(REC_COPY1, zero, REC_SIZE) == 0) ? 0 : -2;
}
#endif

/* ------------------------------------------------------------ 调试区（SWD 读这里） */
typedef struct {
    uint32_t chosen;     /* 0 = A，1 = B，0xFFFFFFFF = 停机 */
    uint32_t reason;     /* 1=record 2=fallback 3=higher-ver 4=only-A 5=only-B 6=none 7=switch */
    uint32_t ok[2];
    uint32_t ver[2];
    uint32_t btry;
    uint32_t seq;
    uint32_t jumps;      /* 心跳，证明还活着 */
} dbg_t;

static dbg_t *const dbg = (dbg_t *)(uintptr_t)DBG_ADDR;

/* ------------------------------------------------------------ 决策 */
static void print_img(const char *name, uint32_t base, const img_t *im)
{
    uart_puts("[jumper] ");
    uart_puts(name);
    uart_puts(" base=0x");
    uart_puthex(base, 8U);
    if (im->ok != 0) {
        uart_puts(" v");
        uart_putu(im->ver);
        uart_puts(" ok size=");
        uart_putu(im->size);
        uart_puts(" reset=0x");
        uart_puthex(im->reset, 8U);
        uart_puts("\r\n");
    } else {
        uart_puts(" invalid (");
        uart_puts(im->why);
        uart_puts(")\r\n");
    }
}

static void decide(void)
{
    img_t a;
    img_t b;
    (void)probe(BASE_A, SIZE_A, &a);
    (void)probe(BASE_B, SIZE_B, &b);
    print_img("A", BASE_A, &a);
    print_img("B", BASE_B, &b);

    rec_t rec;
    const int have = rec_load(&rec);

    dbg->ok[0] = (uint32_t)a.ok;
    dbg->ok[1] = (uint32_t)b.ok;
    dbg->ver[0] = a.ver;
    dbg->ver[1] = b.ver;

    if (have != 0) {
        uart_puts("[jumper] rec slot=");
        uart_putc((rec.slot == 0U) ? 'A' : 'B');
        uart_puts(" btry=");
        uart_putu(rec.btry);
        uart_puts(" seq=");
        uart_putu(rec.seq);
        uart_puts("\r\n");
    } else {
        uart_puts("[jumper] rec none\r\n");
    }

    int slot = -1;
    uint32_t reason = 0U;
    uint16_t seq = (have != 0) ? rec.seq : 0U;
    uint8_t btry = 0U;

    if (have != 0) {
        if (rec.btry < TRY_MAX) {
            slot = rec.slot;
            btry = (uint8_t)(rec.btry + 1U);
            reason = 1U;
        } else {
            slot = 1 - rec.slot;
            btry = 1U;
            reason = 2U;
        }
    } else {
        if (a.ok != 0 && b.ok != 0) {
            slot = (a.ver >= b.ver) ? 0 : 1;
            btry = 1U;
            reason = 3U;
        } else if (a.ok != 0) {
            slot = 0;
            btry = 1U;
            reason = 4U;
        } else if (b.ok != 0) {
            slot = 1;
            btry = 1U;
            reason = 5U;
        } else {
            reason = 6U;
        }
    }

    /* 选中的副本无效就退到另一个 */
    if (slot >= 0) {
        const int target_ok = (slot == 0) ? a.ok : b.ok;
        const int other = 1 - slot;
        const int other_ok = (other == 0) ? a.ok : b.ok;
        if (target_ok == 0) {
            if (other_ok != 0) {
                slot = other;
                reason = 7U;
            } else {
                reason = 6U;
                slot = -1;
            }
        }
    }

    if (slot < 0) {
        uart_puts("[jumper] STOP: both copies invalid, need ROM DFU / SWD\r\n");
        dbg->chosen = 0xFFFFFFFFUL;
        dbg->reason = reason;
        dbg->btry = 0U;
        dbg->seq = seq;
        for (;;) {
            dbg->jumps++;
            led_blue(1);
            dly_ms(250U);
            led_blue(0);
            dly_ms(250U);
        }
    }

    /* 跳前必须落盘：先加计数再跳，新副本起不来时才有据可依 */
    rec_view_t nv;
    nv.slot = (uint8_t)slot;
    nv.btry = btry;
    nv.seq  = (uint16_t)(seq + 1U);
    const int rc = rec_commit(&nv);

    uart_puts("[jumper] pick ");
    uart_putc((slot == 0) ? 'A' : 'B');
    uart_puts(" reason=");
    uart_putu(reason);
    uart_puts(" btry->");
    uart_putu(btry);
    uart_puts(" seq->");
    uart_putu(nv.seq);
    uart_puts((rc == 0) ? " rec=ok\r\n" : " rec=WRITE-FAIL\r\n");

    dbg->chosen = (uint32_t)slot;
    dbg->reason = reason;
    dbg->btry   = btry;
    dbg->seq    = nv.seq;

#if JUMPER_JUMP
    {
        const uint32_t base = (slot == 0) ? BASE_A : BASE_B;
        const uint32_t entry = base + HDR_SIZE;
        const uint32_t sp  = FLASH32(entry);
        const uint32_t pc  = FLASH32(entry + 4U);
        uart_puts("[jumper] jump 0x");
        uart_puthex(pc, 8U);
        uart_puts("\r\n");
        *(volatile uint32_t *)0xE000ED08UL = entry;    /* SCB->VTOR */
        __asm volatile ("msr msp, %0" : : "r" (sp));
        __asm volatile ("dsb");
        __asm volatile ("isb");
        __asm volatile ("bx %0" : : "r" (pc));
    }
#else
    uart_puts("[jumper] jump disabled (debug build, JUMPER_JUMP=0), halting\r\n");
#endif

    for (;;) {
        dbg->jumps++;
        led_blue(1);
        dly_ms(100U);
        led_blue(0);
        dly_ms(900U);
    }
}

/* ------------------------------------------------------------ 原型命令 */
#if JUMPER_PROTO
static void proto_shell(void)
{
    uart_puts("[jumper] proto commands: W<slot><btry> | C(clear) | I(info) | G(decide)\r\n");
    for (;;) {
        const int c = uart_getc(6000000UL);      /* 约 3 s 无输入就继续决策 */
        if (c < 0) {
            return;
        }
        if ((c == 'W') || (c == 'w')) {
            const int s = uart_getc(6000000UL);
            const int b = uart_getc(6000000UL);
            if ((s < '0') || (s > '1') || (b < '0') || (b > '9')) {
                uart_puts("[jumper] bad args, want W<0|1><0-9>\r\n");
                continue;
            }
            rec_t cur;
            uint16_t seq = 1U;
            if (rec_load(&cur) != 0) {
                seq = (uint16_t)(cur.seq + 1U);
            }
            rec_view_t nv;
            nv.slot = (uint8_t)(s - '0');
            nv.btry = (uint8_t)(b - '0');
            nv.seq  = seq;
            uart_puts("[jumper] write rec ");
            uart_puts((rec_commit(&nv) == 0) ? "ok\r\n" : "FAIL\r\n");
        } else if ((c == 'C') || (c == 'c')) {
            uart_puts("[jumper] clear rec ");
            uart_puts((rec_clear() == 0) ? "ok\r\n" : "FAIL\r\n");
        } else if ((c == 'I') || (c == 'i')) {
            rec_t r;
            if (rec_load(&r) != 0) {
                uart_puts("[jumper] rec slot=");
                uart_putc((r.slot == 0U) ? 'A' : 'B');
                uart_puts(" btry=");
                uart_putu(r.btry);
                uart_puts(" seq=");
                uart_putu(r.seq);
                uart_puts("\r\n");
            } else {
                uart_puts("[jumper] rec none\r\n");
            }
        } else if ((c == 'G') || (c == 'g')) {
            return;
        }
    }
}
#endif

/* ------------------------------------------------------------ 入口 */
void reset_handler(void);

#if !JUMPER_PROTO
/*
 * Cortex-M 复位时从 0x08000000 取 MSP、+4 取 Reset——正式版进 S0 就必须带这张表，
 * 否则 CPU 拿到的"栈顶"是 reset_handler 的第一条指令，永远起不来。
 * 原型版（RAM）由 OpenOCD load 后指定 PC，不经过向量表，所以不生成它。
 *
 * 除 Reset 外的异常全部指向 reset_handler：跳板只跑几十行，异常几乎只可能来自
 * 硬件毛刺，重新决策一次比停在死循环更符合"自恢复"的定位。
 * 7-10、12-13 是体系结构保留项，填 0；真的跳 0 会再触发 HardFault，落回本表。
 */
__attribute__((section(".isr_vector"), used))
const unsigned long g_isr_vector[16] = {
    0x20020000UL,                       /* 0  MSP：SRAM 顶部（boot 也用这个值） */
    (unsigned long)reset_handler,       /* 1  Reset */
    (unsigned long)reset_handler,       /* 2  NMI */
    (unsigned long)reset_handler,       /* 3  HardFault */
    (unsigned long)reset_handler,       /* 4  MemManage */
    (unsigned long)reset_handler,       /* 5  BusFault */
    (unsigned long)reset_handler,       /* 6  UsageFault */
    0UL, 0UL, 0UL, 0UL,                 /* 7-10 保留 */
    (unsigned long)reset_handler,       /* 11 SVCall */
    0UL,                                /* 12 DebugMon */
    0UL,                                /* 13 保留 */
    (unsigned long)reset_handler,       /* 14 PendSV */
    (unsigned long)reset_handler        /* 15 SysTick */
};
#endif

void c_start(void)
{
    extern uint32_t _sbss;
    extern uint32_t _ebss;
    for (uint32_t *p = &_sbss; p < &_ebss; p++) {
        *p = 0U;
    }

    led_init();
    uart_init();
    eeprom_init();

    mem_zero((void *)dbg, sizeof(*dbg));

#if JUMPER_PROTO
    uart_puts("\r\n[jumper] proto build (RAM), HSI 16 MHz\r\n");
#else
    uart_puts("\r\n[jumper] S0 resident, HSI 16 MHz\r\n");
#endif

#if JUMPER_PROTO
    proto_shell();
#endif
    decide();
}

__attribute__((naked, section(".text.reset"))) void reset_handler(void)
{
    __asm volatile (
        "ldr r0, =0x20020000\n"
        "mov sp, r0\n"
        "bl  c_start\n"
        "1: b  1b\n"
    );
}
