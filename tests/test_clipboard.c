/* Tests for the clipboard encoding (src/clipboard.c). The system clipboard
 * itself is not touched. */
#include "clipboard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int checks, failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(cond)) {                                                                             \
            failures++;                                                                            \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);               \
        }                                                                                          \
    } while (0)

static bool b64_is(const char *in, const char *want) {
    Str out = {};
    str_append(&out, "", 0);
    base64_encode((const unsigned char *)in, strlen(in), &out);
    bool ok = strcmp(out.data, want) == 0;
    if (!ok) fprintf(stderr, "  base64(\"%s\") = \"%s\", want \"%s\"\n", in, out.data, want);
    str_free(&out);
    return ok;
}

#ifndef __APPLE__ /* on macOS pbcopy is always tried first: leave the real clipboard alone */
/* Put a fake `xclip` first in PATH: it keeps the clipboard in a file. */
static void test_local_tool(void) {
    char dir[] = "/tmp/ted-clip-test-XXXXXX";
    if (!mkdtemp(dir)) {
        CHECK(0);
        return;
    }
    char path[4096], store[512], tool[512];
    snprintf(store, sizeof store, "%s/clip", dir);
    snprintf(tool, sizeof tool, "%s/xclip", dir);
    FILE *f = fopen(tool, "w");
    if (!f) {
        CHECK(0);
        return;
    }
    fprintf(f,
            "#!/bin/sh\n"
            "[ -n \"$TED_FAKE_HANG\" ] && exec sleep 5\n"
            "if [ \"$3\" = -in ]; then cat > '%s'; else cat '%s'; fi\n",
            store, store);
    fclose(f);
    chmod(tool, 0755);
    const char *old_path = getenv("PATH");
    snprintf(path, sizeof path, "%s:%s", dir, old_path ? old_path : "/usr/bin:/bin");
    setenv("PATH", path, 1);
    setenv("DISPLAY", ":fake", 1);
    unsetenv("WAYLAND_DISPLAY");

    const char *text = "через xclip";
    Str osc = {}, got = {};
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    clipboard_copy(text, strlen(text), &osc);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long long ms = (t1.tv_sec - t0.tv_sec) * 1000LL + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    CHECK(ms < 500);    /* the tool sees end of input at once, no timeout */
    CHECK(osc.len > 0); /* OSC 52 is produced as well */
    CHECK(clipboard_paste(&got) && got.len == strlen(text) && memcmp(got.data, text, got.len) == 0);

    /* A tool that hangs is killed after the timeout instead of freezing the editor. */
    setenv("TED_FAKE_HANG", "1", 1);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK(!clipboard_paste(&got));
    clock_gettime(CLOCK_MONOTONIC, &t1);
    ms = (t1.tv_sec - t0.tv_sec) * 1000LL + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    CHECK(ms < 4000);
    unsetenv("TED_FAKE_HANG");

    str_free(&osc);
    str_free(&got);
    unlink(store);
    unlink(tool);
    rmdir(dir);
}
#endif

int main(void) {
    /* RFC 4648 test vectors */
    CHECK(b64_is("", ""));
    CHECK(b64_is("f", "Zg=="));
    CHECK(b64_is("fo", "Zm8="));
    CHECK(b64_is("foo", "Zm9v"));
    CHECK(b64_is("foob", "Zm9vYg=="));
    CHECK(b64_is("fooba", "Zm9vYmE="));
    CHECK(b64_is("foobar", "Zm9vYmFy"));
    CHECK(b64_is("привет", "0L/RgNC40LLQtdGC"));

    Str out = {};
    clipboard_osc52("hi\n", 3, &out);
    CHECK(strcmp(out.data, "\x1b]52;c;aGkK\x07") == 0);
    str_free(&out);

#ifndef __APPLE__
    test_local_tool();
#endif

    printf("test_clipboard: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
