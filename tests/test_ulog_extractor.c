// Tests for the web build's ULog extractor, which decodes a whole log into an event
// timeline up front instead of streaming it like ulog_replay.c.

#include "wasm/ulog_extractor.h"
#include "wasm/ulog_timeline.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#define FW_LOG FIXTURES_DIR "/6dfd8372-8bb9-4827-8c43-8895f3fe7e7a.ulg"

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    assert(f);
    assert(fseek(f, 0, SEEK_END) == 0);
    long size = ftell(f);
    assert(size > 0);
    assert(fseek(f, 0, SEEK_SET) == 0);
    uint8_t *buf = malloc((size_t)size);
    assert(buf);
    assert(fread(buf, 1, (size_t)size, f) == (size_t)size);
    fclose(f);
    *len = (size_t)size;
    return buf;
}

// Same log and limit as test_airspeed_never_wraps in test_ulog_replay.c: readings
// slightly below zero must not wrap to about 655 m/s in the timeline either.
static void test_airspeed_never_wraps(void) {
    size_t len;
    uint8_t *buf = read_file(FW_LOG, &len);
    ulog_timeline_t tl;
    ulog_timeline_init(&tl);
    ulog_extract_result_t *res = calloc(1, sizeof(*res));
    assert(res);
    res->timeline = &tl;
    assert(ulog_extract(buf, len, res) == 0);

    assert(tl.aspd_count > 0);
    unsigned max_ias = 0, max_tas = 0;
    for (int i = 0; i < tl.aspd_count; i++) {
        if (tl.aspd[i].ias_cms > max_ias) max_ias = tl.aspd[i].ias_cms;
        if (tl.aspd[i].tas_cms > max_tas) max_tas = tl.aspd[i].tas_cms;
    }
    printf("  airspeed_never_wraps: %d events, max ias=%u tas=%u cm/s\n",
           tl.aspd_count, max_ias, max_tas);
    assert(max_ias > 0);
    assert(max_ias < 5000);
    assert(max_tas < 5000);

    ulog_timeline_free(&tl);
    free(res);
    free(buf);
    printf("  PASS airspeed_never_wraps\n");
}

int main(void) {
    printf("test_ulog_extractor:\n");
    test_airspeed_never_wraps();
    printf("All ulog_extractor tests passed.\n");
    return 0;
}
