/*
 * fml_fat32 的 host 侧单测：读真镜像（MBR 分区 / 超级软盘 / 断链 / 非 FAT），
 * 走的是固件里同一份 fml_fat32.c（不做任何桩替换）。
 *
 * 用法：
 *   python3 make_fat32.py            && gcc -O2 -Wall -Wextra -o t test_fat32.c ../../fml/fml_fat32.c && ./t card.img
 *   python3 make_fat32.py floppy     && ./t floppy.img
 *   断链：把镜像里某簇的 FAT 项改成 0，再 ./t broke.img broken
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "fml_fat32.h"

static FILE *g_img;
static uint32_t g_secs;
static int g_fails;

#define CHECK(cond, ...)                                     \
    do {                                                     \
        if (!(cond)) {                                       \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);      \
            printf(__VA_ARGS__);                             \
            printf("\n");                                    \
            g_fails++;                                       \
        }                                                    \
    } while (0)

static int img_read(uint32_t lba, void *buf)
{
    if ((lba >= g_secs) || (fseek(g_img, (long)lba * 512L, SEEK_SET) != 0)) {
        return -1;
    }
    return (fread(buf, 1, 512, g_img) == 512U) ? 0 : -1;
}

static int open_img(const char *path)
{
    g_img = fopen(path, "rb");
    if (g_img == NULL) {
        printf("cannot open %s\n", path);
        return 0;
    }
    fseek(g_img, 0, SEEK_END);
    g_secs = (uint32_t)(ftell(g_img) / 512L);
    fseek(g_img, 0, SEEK_SET);
    return 1;
}

static const char k_update[11] = { 'U','P','D','A','T','E',' ',' ','B','I','N' };
static const char k_boot[11]   = { 'B','O','O','T',' ',' ',' ',' ','B','I','N' };

/* 512 B 逐块读整文件，模拟固件里 src_read_block 的用法 */
static void test_blockwise(fml_fat_t *fs, const char *name11, const char *tag, uint32_t bytes)
{
    fml_fat_file_t f;
    int rc = fml_fat_open(fs, name11, &f);
    CHECK(rc == FML_FAT_OK, "%s open rc=%d", tag, rc);
    if (rc != FML_FAT_OK) {
        return;
    }
    CHECK(f.bytes == bytes, "%s size %u != %u", tag, f.bytes, bytes);

    uint8_t got[512];
    uint32_t blk = 0;
    uint32_t off = 0;
    while (off < f.bytes) {
        const uint32_t n = (f.bytes - off < 512U) ? (f.bytes - off) : 512U;
        memset(got, 0, sizeof(got));
        rc = fml_fat_read(fs, &f, off, got, n);
        CHECK(rc == FML_FAT_OK, "%s read blk %u rc=%d", tag, blk, rc);
        off += n;
        blk++;
    }
    printf("  %-11s size=%u blocks=%u\n", tag, f.bytes, blk);

    rc = fml_fat_read(fs, &f, f.bytes - 100U, got, 200U);
    CHECK(rc == FML_FAT_ERR_IO, "%s overrun must fail, rc=%d", tag, rc);
    rc = fml_fat_read(fs, &f, f.bytes, got, 1);
    CHECK(rc == FML_FAT_ERR_IO, "%s read at EOF must fail, rc=%d", tag, rc);
}

/* 乱序/跨簇/非对齐读：读到的字节必须与顺序读完全一致 */
static void test_unaligned(fml_fat_t *fs)
{
    fml_fat_file_t f;
    if (fml_fat_open(fs, k_update, &f) != FML_FAT_OK) {
        CHECK(0, "unaligned: open failed");
        return;
    }
    uint8_t *whole = malloc(f.bytes);
    uint8_t *piece = malloc(f.bytes);
    CHECK(fml_fat_read(fs, &f, 0, whole, f.bytes) == FML_FAT_OK, "whole read");
    memset(piece, 0, f.bytes);

    static const uint32_t offs[] = { 0, 777, 4095, 12288, 12345, 4096, 1 };
    static const uint32_t lens[] = { 1, 777, 1, 999, 1000, 4096, 17 };
    uint32_t mismatch = 0;
    for (uint32_t i = 0; i < 7U; i++) {
        if ((offs[i] + lens[i]) > f.bytes) {
            continue;
        }
        const int rc = fml_fat_read(fs, &f, offs[i], piece + offs[i], lens[i]);
        CHECK(rc == FML_FAT_OK, "unaligned off=%u len=%u rc=%d", offs[i], lens[i], rc);
        if (memcmp(whole + offs[i], piece + offs[i], lens[i]) != 0) {
            mismatch++;
        }
    }
    CHECK(mismatch == 0, "%u unaligned reads differ from sequential", mismatch);
    printf("  unaligned reads: 7 cases, mismatch=%u\n", mismatch);
    free(whole);
    free(piece);
}

/* 把整文件读出来落盘，交给 shell 用 sha256 和 python 的期望值比对 */
static void dump_file(fml_fat_t *fs, const char *name11, const char *out)
{
    fml_fat_file_t f;
    if (fml_fat_open(fs, name11, &f) != FML_FAT_OK) {
        CHECK(0, "dump open %s", out);
        return;
    }
    uint8_t *buf = malloc(f.bytes);
    const int rc = fml_fat_read(fs, &f, 0, buf, f.bytes);
    CHECK(rc == FML_FAT_OK, "dump read %s rc=%d", out, rc);
    FILE *o = fopen(out, "wb");
    CHECK(o != NULL, "open %s", out);
    if (o != NULL) {
        fwrite(buf, 1, f.bytes, o);
        fclose(o);
    }
    free(buf);
}

/* 断链必须报错：静默短读会让上层 CRC 兜住，但错误码应当指向真因 */
static void test_broken_chain(fml_fat_t *fs)
{
    fml_fat_file_t f;
    if (fml_fat_open(fs, k_update, &f) != FML_FAT_OK) {
        CHECK(0, "broken: open failed");
        return;
    }
    uint8_t *buf = malloc(f.bytes);
    const int rc = fml_fat_read(fs, &f, 0, buf, f.bytes);
    CHECK(rc == FML_FAT_ERR_CORRUPT, "broken chain rc=%d (%s)", rc, fml_fat_strerror(rc));
    printf("  broken chain: rc=%d (%s)\n", rc, fml_fat_strerror(rc));
    free(buf);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: %s <image> [broken]\n", argv[0]);
        return 2;
    }
    if (!open_img(argv[1])) {
        return 2;
    }

    fml_fat_t fs;
    memset(&fs, 0, sizeof(fs));
    int rc = fml_fat_mount(&fs, img_read);
    printf("%s: mount rc=%d (%s)\n", argv[1], rc, fml_fat_strerror(rc));
    if (rc != FML_FAT_OK) {
        printf("ALL TESTS FAILED (mount)\n");
        return 1;
    }
    printf("  part_lba=%u fat_lba=%u data_lba=%u root=%u max_cluster=%u spc=%u\n",
           fs.part_lba, fs.fat_lba, fs.data_lba, fs.root_cluster, fs.max_cluster,
           fs.sec_per_clust);

    /* 断链用例必须独占一次进程：FAT 扇区有缓存，先读过同一扇区就测不出重读 */
    if ((argc > 2) && (strcmp(argv[2], "broken") == 0)) {
        test_broken_chain(&fs);
        goto report;
    }

    test_blockwise(&fs, k_update, "UPDATE.BIN", 24572U);
    test_blockwise(&fs, k_boot, "BOOT.BIN", 23884U);
    test_unaligned(&fs);
    dump_file(&fs, k_update, "dump-update.bin");
    dump_file(&fs, k_boot, "dump-boot.bin");

    static const char k_none[11]  = { 'N','O','P','E',' ',' ',' ',' ','B','I','N' };
    static const char k_lower[11] = { 'u','p','d','a','t','e',' ',' ','b','i','n' };
    fml_fat_file_t f;
    rc = fml_fat_open(&fs, k_none, &f);
    CHECK(rc == FML_FAT_ERR_NOFILE, "missing file rc=%d", rc);
    printf("  missing file: rc=%d (%s)\n", rc, fml_fat_strerror(rc));

    /* 小写查询也要命中：卡上存大写、调用方传小写是常见组合 */
    rc = fml_fat_open(&fs, k_lower, &f);
    CHECK(rc == FML_FAT_OK, "lowercase lookup should match, rc=%d", rc);
    printf("  lowercase lookup: rc=%d\n", rc);

report:
    if (g_fails == 0) {
        printf("ALL TESTS PASSED\n");
        return 0;
    }
    printf("FAILED: %d check(s)\n", g_fails);
    return 1;
}
