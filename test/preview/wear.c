// Every face with something on his head, as pictures: the firmware's own routine.c, for test/preview/wear.sh.
//   wear FACES.bin WHAT|none W H SCALE BODY FACING N FACE...    N moments of each face, evenly over its round; "all": every one
//   RGB565 pictures of W x H to stdout; to stderr their names, and how far the drawing reaches above its picture
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "routine.h"

void *heap_caps_malloc(size_t n, uint32_t caps) { (void)caps; return malloc(n); }
void heap_caps_free(void *p) { free(p); }

#define BG 0x10a3
static routine_t r;
static int W, H, N, worn;
static float scale;

static void show(int body, int face, float facing) {
    static uint16_t px[1024 * 600];
    static routine_part_t parts[4 * ROUTINE_SHAPES];
    static routine_shape_t s[4 * ROUTINE_SHAPES];
    for (int k = 0; k < N; k++) {
        uint32_t ms = (uint32_t)((uint64_t)routine_ms(&r, face) * (2 * k + 1) / (2 * N));
        routine_pose_t pose = {.x = W / 2.0f, .y = H - 12, .scale = scale, .facing = facing};
        routine_mount_t m = {face, ms, 1};
        int n = routine_eval(&r, body, ms, &pose, &m, 1, worn, s, 4 * ROUTINE_SHAPES);
        routine_canvas_t c = {px, W, H, parts, 4 * ROUTINE_SHAPES};
        routine_fill(&c, (routine_box_t){0, 0, W, H}, BG, s, n);
        fwrite(px, 2, W * H, stdout);
        fprintf(stderr, "%s %u %d\n", routine_name(&r, face), (unsigned)ms, n);
    }
}

int main(int argc, char **argv) {
    static uint8_t data[1 << 20];
    FILE *f = argc > 9 ? fopen(argv[1], "rb") : NULL;
    if (!f) return 2;
    const char *why = routine_open(&r, data, fread(data, 1, sizeof(data), f));
    if (why) { fprintf(stderr, "%s\n", why); return 1; }
    worn = routine_find(&r, argv[2]);
    W = atoi(argv[3]); H = atoi(argv[4]); scale = atof(argv[5]); N = atoi(argv[8]);
    int body = routine_find(&r, argv[6]), walk = routine_find(&r, "walk");
    float facing = atof(argv[7]);
    if (body < 0 || W * H > 1024 * 600) return 2;
    for (int i = 9; i < argc; i++) {
        if (strcmp(argv[i], "all")) { int k = routine_find(&r, argv[i]); if (k < 0) return 2; show(body, k, facing); continue; }
        for (int k = 0; k < r.n_names; k++) {
            const char *n = routine_name(&r, k);
            bool is_wear = false;
            for (int j = 0, a, b; j < r.n_wear; j++) is_wear |= routine_wear(&r, j, &a, &b) == k;
            if (!is_wear && k != walk && strcmp(n, "stand") && strcmp(n, "foot_tap") && strcmp(n, "stamp")) show(body, k, facing);
        }
    }
    return 0;
}
