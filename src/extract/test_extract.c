// Unit and integration tests for the Starflight 1 data extractors.
//
// Build & run: make test-extract
//
// Always runs offline unit tests (signed 16-bit flaredate decoding, C string
// escaping, ExtractString bounds checks, and src/extract/data.h layout).
// When starflt1-in/STARA.COM and starflt1-in/STARB.COM are present, also
// verifies the extracted PLANET, VESSEL, STARSYSTEM, and STRING records
// against the game files.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../disasOV/global.h"
#include "../disasOV/extract.h"
#include "data.h"
#include "../../starflt1-out/data/instance.h"

extern unsigned char STARB[362496];
extern unsigned char *ExtractRecord(int fileidx, int recordidx);
extern void WriteCString(FILE *fp, const unsigned char *buf, int size);
extern void ExtractPlanets(FILE *fp, int idx);
extern void ExtractVessels(FILE *fp, int idx);

static int tests_run = 0;
static int tests_failed = 0;

#define CHECK(cond, msg) do { \
    tests_run++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, msg); \
        tests_failed++; \
    } \
} while (0)

static int decode_flaredate(unsigned char lo, unsigned char hi)
{
    return (short)(lo | (hi << 8));
}

// Verify little-endian signed 16-bit flaredate decoding, especially values
// with lo >= 0x80 that the old (signed char)lo + ((signed char)hi << 8)
// formula miscomputed by -256.
static void test_flaredate_decode(void)
{
    CHECK(decode_flaredate(0x00, 0x00) == 0, "flaredate 0x0000 == 0");
    CHECK(decode_flaredate(0x7f, 0x00) == 127, "flaredate 0x007f == 127");
    CHECK(decode_flaredate(0x80, 0x00) == 128, "flaredate 0x0080 == +128 (not -128)");
    CHECK(decode_flaredate(0x80, 0x01) == 384, "flaredate 0x0180 == +384 (not +128)");
    CHECK(decode_flaredate(0xff, 0x7f) == 32767, "flaredate 0x7fff == +32767");
    CHECK(decode_flaredate(0x00, 0x80) == -32768, "flaredate 0x8000 == -32768");
    CHECK(decode_flaredate(0xff, 0xff) == -1, "flaredate 0xffff == -1");
    CHECK(decode_flaredate(0xfe, 0xff) == -2, "flaredate 0xfffe == -2");
}

// Verify WriteCString emits valid C literals for quotes, backslashes,
// question marks (trigraph avoidance), printable ASCII, and control bytes.
static void test_write_cstring(void)
{
    const unsigned char sample[] = { 'A', '"', '\\', '?', '\n', 0x00, 0xff, 'Z' };
    const char *expected = "\"A\\\"\\\\\\?\\012\\000\\377Z\"";
    char buf[128];

    FILE *fp = tmpfile();
    CHECK(fp != NULL, "tmpfile() for WriteCString");
    if (!fp) return;

    WriteCString(fp, sample, (int)sizeof(sample));
    rewind(fp);
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    buf[n] = '\0';
    fclose(fp);

    CHECK(strcmp(buf, expected) == 0, "WriteCString escapes quotes, slashes, trigraphs, control bytes");
}

// Verify ExtractString validates STARB offsets, class byte (0x30), and
// length before copying out of STARB.
static void test_extract_string_bounds(void)
{
    const int starb_size = (int)sizeof(STARB);
    memset(STARB, 0, sizeof(STARB));

    // Reject offsets below 0x1000 or too close to the end of STARB.
    CHECK(ExtractString(0x0000, 0) == NULL, "ExtractString rejects offset 0");
    CHECK(ExtractString(0x0fff, 0) == NULL, "ExtractString rejects offset < 0x1000");
    CHECK(ExtractString(starb_size - 11, 0) == NULL, "ExtractString rejects offset > sizeof(STARB)-12");
    CHECK(ExtractString(starb_size, 0) == NULL, "ExtractString rejects offset == sizeof(STARB)");

    // Reject a STRING header whose payload overflows past sizeof(STARB).
    int near_end = starb_size - 16;
    STARB[near_end + 9] = 0x30;
    STARB[near_end + 11] = 10; // needs 22 bytes, only 16 remain
    CHECK(ExtractString(near_end, 0) == NULL, "ExtractString rejects payload overflow past STARB");

    // Reject a non-STRING class (class != 0x30).
    int off = 0x2000;
    STARB[off + 9] = 0x20;
    STARB[off + 11] = 4;
    memcpy(&STARB[off + 12], "ARTH", 4);
    CHECK(ExtractString(off, 0) == NULL, "ExtractString rejects class != 0x30");

    // Accept a valid STRING instance (class 0x30).
    STARB[off + 9] = 0x30;
    STARB[off + 11] = 4;
    char *s = ExtractString(off, 0);
    CHECK(s != NULL && strcmp(s, "ARTH") == 0, "ExtractString decodes valid STRING instance");
}

// Verify the embedded Starflight 1 PLANETTYPEENTRY table in src/extract/data.h.
static void test_planettypes_table(void)
{
    int count = (int)(sizeof(planettypes) / sizeof(planettypes[0]));
    CHECK(count == 61, "src/extract/data.h has 61 planettypes records");
    for (int i = 0; i < count; i++)
    {
        CHECK(planettypes[i].idx == i, "planettypes[i].idx == i");
    }
    // Species 18 is Earth (100 = 1.00 Earth masses, fixed tseed 0x03b8).
    CHECK(planettypes[18].mass == 100, "Earth (species 18) mass == 100");
    CHECK(planettypes[18].tseed == 0x03b8, "Earth (species 18) tseed == 0x03b8");
}

static int file_exists(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    fclose(fp);
    return 1;
}

static int count_substr_in_file(FILE *fp, const char *needle)
{
    rewind(fp);
    int count = 0;
    char line[4096];
    while (fgets(line, sizeof(line), fp) != NULL)
    {
        if (strstr(line, needle) != NULL) count++;
    }
    return count;
}

// When local game files are present, verify extracted PLANET, VESSEL,
// STARSYSTEM, and STRING records directly against STARA.COM and STARB.COM.
static void test_live_game_data(void)
{
    if (!file_exists(FILESTARA) || !file_exists(FILESTARB))
    {
        printf("SKIP live game checks (%s / %s not found)\n", FILESTARA, FILESTARB);
        return;
    }

    InitExtract();
    LoadDir(NULL);

    // 1. All 61 PLANET records (file 0x20, 22 bytes) match src/extract/data.h.
    DIRENTRY *pde = GetDirByIdx(0x20);
    CHECK(pde != NULL && pde->nblocks == 61 && pde->blocksize == 22,
          "PLANET directory entry is 61 records of 22 bytes");
    if (pde && pde->nblocks == 61 && pde->blocksize == 22)
    {
        int matched = 0;
        for (int i = 0; i < 61; i++)
        {
            unsigned char *b = ExtractRecord(0x20, i);
            const PLANETTYPEENTRY *p = &planettypes[i];
            int ok =
                p->massclass    == b[0x00] &&
                p->surftype     == b[0x01] &&
                p->mass         == (b[0x02] | (b[0x03] << 8)) &&
                p->lseed        == b[0x04] &&
                p->bioseed      == (b[0x05] | (b[0x06] << 8)) &&
                p->tseed        == (b[0x07] | (b[0x08] << 8)) &&
                p->min          == b[0x09] &&
                p->ancientruins == b[0x0a] &&
                p->recentruins  == b[0x0b] &&
                p->element1     == b[0x0c] &&
                p->element2     == b[0x0d] &&
                p->element3     == b[0x0e] &&
                p->warmest      == b[0x0f] &&
                p->coldest      == b[0x10] &&
                p->atmoactivity == (b[0x11] | (b[0x12] << 8)) &&
                p->atmodensity  == b[0x13] &&
                p->narrowest    == b[0x14] &&
                p->flattest     == b[0x15];
            if (ok) matched++;
        }
        CHECK(matched == 61, "all 61 PLANET records match src/extract/data.h across all 18 fields");
    }

    // 2. ExtractPlanets() and ExtractVessels() emit all records with expected fields.
    FILE *pfp = tmpfile();
    CHECK(pfp != NULL, "tmpfile() for ExtractPlanets");
    if (pfp)
    {
        ExtractPlanets(pfp, 0x20);
        CHECK(count_substr_in_file(pfp, "{.idx=") == 61, "ExtractPlanets emits 61 rows");
        CHECK(count_substr_in_file(pfp, ".atmoactivity=") == 61, "ExtractPlanets emits .atmoactivity");
        CHECK(count_substr_in_file(pfp, ".flattest=") == 61, "ExtractPlanets emits .flattest");
        fclose(pfp);
    }

    DIRENTRY *vde = GetDirByIdx(0x19);
    CHECK(vde != NULL && vde->nblocks == 26 && vde->blocksize == 73,
          "VESSEL directory entry is 26 records of 73 bytes");
    FILE *vfp = tmpfile();
    CHECK(vfp != NULL, "tmpfile() for ExtractVessels");
    if (vfp)
    {
        ExtractVessels(vfp, 0x19);
        CHECK(count_substr_in_file(vfp, "{.idx=") == 26, "ExtractVessels emits 26 rows");
        CHECK(count_substr_in_file(vfp, ".scan={") == 26, "ExtractVessels emits .scan tables");
        fclose(vfp);
    }

    // 3. STARSYSTEM instances in STARB have valid signed 16-bit flaredates,
    //    and STRING instances (class 0x30) decode cleanly via ExtractString().
    int systems = 0, neg_flares = 0, pos_flares = 0;
    int strings_ok = 0, strings_total = 0;
    for (int i = 0; instance[i].instanceoffset != -1; i++)
    {
        int off = instance[i].instanceoffset;
        if (instance[i].class == 0x17)
        {
            int fd = decode_flaredate(STARB[off + 0x0b], STARB[off + 0x0c]);
            systems++;
            if (fd < 0) neg_flares++;
            else if (fd > 0) pos_flares++;
        } else if (instance[i].class == 0x30 && off >= 0x1000)
        {
            strings_total++;
            if (ExtractString(off, 0) != NULL) strings_ok++;
        }
    }
    CHECK(systems == 270, "270 STARSYSTEM instances found in STARB");
    CHECK(neg_flares == 36 && pos_flares == 234, "STARSYSTEM flaredates: 36 negative, 234 positive");
    CHECK(strings_total > 0 && strings_ok == strings_total, "all STARB STRING instances decode via ExtractString");
}

int main(void)
{
    test_flaredate_decode();
    test_write_cstring();
    test_extract_string_bounds();
    test_planettypes_table();
    test_live_game_data();

    if (tests_failed > 0)
    {
        fprintf(stderr, "FAILED: %d/%d checks failed\n", tests_failed, tests_run);
        return 1;
    }
    printf("OK: all %d extractor checks passed\n", tests_run);
    return 0;
}
