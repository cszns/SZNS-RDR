// SEASONS RDR [engine] (SZNSxAtlas): the launch parameter of a program restart (dm/host/launch_param.h, used by hle_oe.c's oe::RestartProgram and
// oe::TryPopLaunchParameter): written whole or not at all, popped once, an empty parameter leaves none, a buffer smaller than the parameter gets its first bytes and
// the true size, a failed write keeps the old file, and a temp file left by a killed write is not taken for the parameter.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../launch_param.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    char dir[] = "/tmp/t_android_restart.XXXXXX"; if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    char path[256]; snprintf(path, sizeof path, "%s/01007820196A6000.param", dir);
    unsigned char p[300], b[300]; for (int i = 0; i < 300; i++) p[i] = (unsigned char)(i * 7 + 3);
    size_t k; long t;

    CHECK(!launch_param_pop(path, b, sizeof b, &k, &t), "no file: no parameter");
    CHECK(launch_param_write(path, p, 200), "write 200 bytes");
    struct stat st; CHECK(!stat(path, &st) && st.st_size == 200, "the file holds 200 bytes");
    char tmp[300]; snprintf(tmp, sizeof tmp, "%s.tmp", path); CHECK(stat(tmp, &st), "no temp file left after a write");
    memset(b, 0, sizeof b);
    CHECK(launch_param_pop(path, b, sizeof b, &k, &t) && k == 200 && t == 200 && !memcmp(b, p, 200), "popped whole");
    CHECK(!launch_param_pop(path, b, sizeof b, &k, &t) && k == 0, "popped once: the second pop finds none");

    CHECK(launch_param_write(path, p, 300) && launch_param_pop(path, b, 64, &k, &t) && k == 64 && t == 300 && !memcmp(b, p, 64), "a small buffer gets the first bytes and the true size");
    CHECK(launch_param_write(path, p, 10) && launch_param_write(path, NULL, 0) && !launch_param_pop(path, b, sizeof b, &k, &t), "an empty parameter removes the old one");
    CHECK(launch_param_write(path, NULL, 0), "an empty parameter with no file is fine");

    // a write killed before its rename leaves only the temp file: no parameter, and the next write replaces it
    { FILE *f = fopen(tmp, "wb"); fwrite(p, 1, 5, f); fclose(f); }
    CHECK(!launch_param_pop(path, b, sizeof b, &k, &t), "a stray temp file is no parameter");
    CHECK(launch_param_write(path, p, 50) && launch_param_pop(path, b, sizeof b, &k, &t) && k == 50, "the next write goes through");

    // a write that cannot finish (its folder read-only) keeps the parameter already there
    CHECK(launch_param_write(path, p, 20), "a parameter in place");
    if (getuid() != 0) {   // (root ignores the mode)
        chmod(dir, 0500);
        CHECK(!launch_param_write(path, p + 1, 30), "a write into a read-only folder fails");
        chmod(dir, 0700);
        CHECK(launch_param_pop(path, b, sizeof b, &k, &t) && k == 20 && !memcmp(b, p, 20), "the old parameter is intact after the failed write");
    }
    CHECK(!launch_param_write(NULL, p, 1) && !launch_param_write("", p, 1), "no path: nothing written");

    unlink(path); unlink(tmp); rmdir(dir);
    if (fails) { printf("t_android_restart: %d failures\n", fails); return 1; }
    printf("t_android_restart: all checks passed\n");
    return 0;
}
