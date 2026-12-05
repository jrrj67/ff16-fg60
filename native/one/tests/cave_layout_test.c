/* Host test for cave_layout.h (v0.6): where frame generation's three pieces go in the game's text padding.
 *   bash native/one/tests/run_cave_layout_test.sh */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../cave_layout.h"

static int g_fail;
#define CHECK(c, ...)                                                                                                   \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            g_fail++;                                                                                                  \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

static uint8_t area[CL_HI - CL_LO];
#define REGHOOK_LEN 3877u
#define THREAD_LEN 2068u
#define STUBS_LEN 53u

static void fill(uint32_t va, uint32_t len, uint8_t v) {
    for (uint32_t x = va; x < va + len; x++)
        if (x >= CL_LO && x < CL_HI) /* writes outside the area are ignored */
            area[x - CL_LO] = v;
}
/* FF16 (PPSA10665 01.003.004): the usual places, as cave.inc and ps5fg.c set them */
#define VA_REG 0x1556000u
#define VA_THR 0x1557000u
#define VA_STB 0x1556f80u
static void pieces(struct cl_piece *p) {
    p[0] = (struct cl_piece){"reghook", VA_REG, REGHOOK_LEN, 0};
    p[1] = (struct cl_piece){"threadblob", VA_THR, THREAD_LEN, 0};
    p[2] = (struct cl_piece){"stubs", VA_STB, STUBS_LEN, 0};
}
static int overlaps(uint32_t a, uint32_t al, uint32_t b, uint32_t bl) { return a < b + bl && b < a + al; }
/* every piece inside the area, clear of the others, clear of [va, va+len) by the margin */
static void check_clear(const struct cl_piece *p, uint32_t va, uint32_t len, const char *what) {
    for (int k = 0; k < 3; k++) {
        CHECK(p[k].va >= CL_LO && p[k].va + p[k].len <= CL_HI, "%s inside the area (%#x)", p[k].name, p[k].va);
        CHECK(!overlaps(p[k].va, p[k].len, va - CL_MARGIN, len + 2 * CL_MARGIN), "%s at %#x clear of %s",
              p[k].name, p[k].va, what);
        for (int q = 0; q < k; q++)
            CHECK(!overlaps(p[k].va, p[k].len, p[q].va, p[q].len), "%s and %s do not overlap", p[k].name, p[q].name);
    }
}
int main(void) {
    struct cl_piece p[3];
    struct cl_range extra[CL_MAX_EXTRA];
    const char *who[CL_NKNOWN];

    /* 1. a fresh game: everything at its usual place */
    memset(area, 0, sizeof(area));
    pieces(p);
    CHECK(cl_pad_byte(area) == 0, "fresh padding is zero");
    CHECK(cl_place(area, 0, extra, 0, p, 3) < 0, "fresh: all placed");
    CHECK(p[0].va == VA_REG && p[1].va == VA_THR && p[2].va == VA_STB, "fresh: usual places %#x %#x %#x", p[0].va,
          p[1].va, p[2].va);

    /* 2. CL_KNOWN lists the original game's VI-Patch pieces, which lie outside FF16's padding: none is found
     *    even in a fully written area, and nothing reads past the area */
    memset(area, 0x48, sizeof(area));
    int nk = cl_known_present(area, 0, extra, (int)CL_NKNOWN, who);
    CHECK(nk == 0, "no VI-Patch piece inside FF16's area (%d)", nk);

    /* 3. FF16's padding is small (8.4 KB): a patch below the launch hook keeps everything at its usual place,
     *    one inside the launch hook's place moves the pieces around it */
    memset(area, 0, sizeof(area));
    fill(CL_LO, 0x80u, 0x48);
    struct cl_range below = {CL_LO, 0x80u};
    pieces(p);
    CHECK(cl_place(area, 0, &below, 1, p, 3) < 0 && p[0].va == VA_REG && p[1].va == VA_THR && p[2].va == VA_STB,
          "a patch below the launch hook: usual places (%#x %#x %#x)", p[0].va, p[1].va, p[2].va);
    check_clear(p, below.va, below.len, "the patch below");
    memset(area, 0, sizeof(area));
    fill(VA_REG + 0x400u, 440u, 0x48);
    struct cl_range other = {VA_REG + 0x400u, 506u};
    pieces(p);
    CHECK(cl_place(area, 0, &other, 1, p, 3) < 0, "a patch at the launch hook's place: all placed elsewhere");
    check_clear(p, other.va, other.len, "the other patch");

    /* 4. XML code across most of the area: the module loader fits nowhere - told, not forced */
    {
        static const struct cl_range xml[] = {{VA_REG + 0x100u, 0x300u}, {VA_REG + 0x800u, 0x300u}, {VA_THR + 0x400u, 0x300u}};
        for (size_t i = 0; i < sizeof(xml) / sizeof(xml[0]); i++) {
            fill(xml[i].va, xml[i].len, 0x55);
            extra[i] = xml[i];
        }
        pieces(p);
        const int bad = cl_place(area, 0, extra, 3, p, 3);
        CHECK(bad >= 0, "XML across the area: a piece is reported as not placed (bad %d)", bad);
    }

    /* 5. a full area: the first piece has no room */
    memset(area, 0x77, sizeof(area));
    fill(CL_LO, 64, 0); /* a little padding, so 0x77 is not mistaken for it */
    memset(area + 64, 0x77, sizeof(area) - 64);
    pieces(p);
    CHECK(cl_place(area, 0, extra, 0, p, 3) == 0, "full: no room for the first piece");

    /* 6. a repack padded with 0xcc: the padding byte is found, everything at its usual place */
    memset(area, 0xcc, sizeof(area));
    pieces(p);
    CHECK(cl_pad_byte(area) == 0xcc, "0xcc padding found");
    CHECK(cl_place(area, 0xcc, extra, 0, p, 3) < 0 && p[0].va == VA_REG, "0xcc padding: usual places");

    /* 7. zero data inside a written XML entry: kept clear through its line range, not just its non-zero bytes */
    memset(area, 0, sizeof(area));
    fill(VA_REG, 16u, 0x11); /* an entry at the usual place of the launch hook: 16 code bytes ... */
    struct cl_range one = {VA_REG, 400u}; /* ... and a 384-byte zero table after them, all one line */
    pieces(p);
    CHECK(cl_place(area, 0, &one, 1, p, 3) < 0, "XML with zero data: all placed");
    check_clear(p, one.va, one.len, "the XML entry's whole line");

    printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
