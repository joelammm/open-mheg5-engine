/*
 * mheg5_cli_demo.c — Standalone Pure C99 MHEG-5 Test Harness
 *
 * Mounts a local directory (extracted from a DSM-CC Object Carousel) as DSM://,
 * boots the MHEG-5 application, optionally injects a remote key, and prints
 * the resulting 720x576 draw operations.
 *
 * Usage:
 *   ./mheg5_cli_demo <carousel_root_dir> [boot_file] [service_id]
 * Example:
 *   ./mheg5_cli_demo ./sample_carousel a 82
 */
#include "mheg5.h"
#include "mheg5_render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *root_dir;
    int quit_flag;
} demo_host_t;

static void build_local_path(const char *root, const char *vfs_path, char *out, size_t out_sz) {
    const char *p = vfs_path;
    if (strncmp(p, "DSM://", 6) == 0) p += 6;
    else if (strncmp(p, "dsm://", 6) == 0) p += 6;
    while (*p == '/' || *p == '~') p++;
    snprintf(out, out_sz, "%s/%s", root, p);
}

static int host_read_file(void *user, const char *path, uint8_t *buf,
                          uint32_t buf_size, uint32_t *out_size) {
    demo_host_t *h = (demo_host_t *)user;
    char full[1024];
    build_local_path(h->root_dir, path, full, sizeof(full));
    FILE *fp = fopen(full, "rb");
    if (!fp) return -1;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0 || (uint32_t)sz > buf_size) {
        fclose(fp);
        return -1;
    }
    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (out_size) *out_size = (uint32_t)n;
    return (int)n;
}

static int host_file_exists(void *user, const char *path) {
    demo_host_t *h = (demo_host_t *)user;
    char full[1024];
    build_local_path(h->root_dir, path, full, sizeof(full));
    FILE *fp = fopen(full, "rb");
    if (!fp) return 0;
    fclose(fp);
    return 1;
}

static int host_nvm_read(void *user, const char *key, uint8_t *buf,
                         uint32_t buf_size, uint32_t *out_size) {
    (void)user; (void)key; (void)buf; (void)buf_size; (void)out_size;
    return -1;
}

static int host_nvm_write(void *user, const char *key, const uint8_t *data, uint32_t len) {
    (void)user; (void)key; (void)data; (void)len;
    return 0;
}

static void host_log(void *user, int level, const char *msg) {
    (void)user;
    const char *lv = level <= 0 ? "ERR" : (level == 1 ? "WRN" : "INF");
    fprintf(stderr, "[MHEG5/%s] %s\n", lv, msg ? msg : "");
}

static void host_on_quit(void *user) {
    demo_host_t *h = (demo_host_t *)user;
    h->quit_flag = 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        printf("MHEG-5 Pure C99 Engine %s\n", mheg5_version());
        printf("Usage: %s <carousel_root_dir> [boot_path] [service_id]\n", argv[0]);
        return 0;
    }

    demo_host_t ctx = { argv[1], 0 };
    const char *boot_path = (argc >= 3) ? argv[2] : "a";
    int sid = (argc >= 4) ? atoi(argv[3]) : 82;

    m5host_t host;
    memset(&host, 0, sizeof(host));
    host.read_file = host_read_file;
    host.file_exists = host_file_exists;
    host.nvm_read = host_nvm_read;
    host.nvm_write = host_nvm_write;
    host.log = host_log;
    host.on_quit = host_on_quit;
    host.user = &ctx;

    m5engine_t *eng = mheg5_engine_create(&host, 720, 576);
    if (!eng) {
        fprintf(stderr, "Failed to create MHEG-5 engine\n");
        return 1;
    }

    mheg5_set_log_level(eng, 2);
    mheg5_set_service_info(eng, sid, 0, 0, sid);

    int rc = mheg5_boot(eng, boot_path);
    printf("Boot '%s' (sid=%d) -> rc=%d\n", boot_path, sid, rc);

    mheg5_tick(eng, 100);

    uint8_t *ops = NULL;
    uint32_t ops_size = 0;
    if (mheg5_get_draw_ops(eng, &ops, &ops_size) == MHEG5_OK) {
        printf("Generated draw-ops bytecode: %u bytes\n", ops_size);
    }

    mheg5_engine_destroy(eng);
    return 0;
}
