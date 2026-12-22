// Drawings that move, described as data: a graph of shapes, tracks and groups evaluated at a point in time. Made from
// JSON by tools/pack_faces.py (the format is described there). Pure C, no LVGL, tested on the host.
//
// A pack is checked once by routine_open: afterwards nothing in it can index outside the pack, recurse deeper than
// ROUTINE_DEPTH, visit more than ROUTINE_WORK nodes for one scene or emit more than ROUTINE_SHAPES shapes for it.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ROUTINE_NODES 6000
#define ROUTINE_KEYS 16000
#define ROUTINE_DEPTH 40
#define ROUTINE_WORK 900
#define ROUTINE_SHAPES 128     // in one scene
#define ROUTINE_COLORS 160
#define ROUTINE_NAME 16
#define ROUTINE_MAX_MS 600000

#define ROUTINE_WEAR_SHAPES 64 // in something to wear

typedef struct {
    const uint8_t *names, *wear, *colors, *nodes, *keys;
    int n_names, n_wear, n_colors, n_nodes, n_keys;
} routine_t;

typedef enum { SHAPE_ELLIPSE, SHAPE_RECT, SHAPE_CLIP_ELLIPSE, SHAPE_CLIP_RECT, SHAPE_CLIP_OFF } routine_kind_t;
// In pixels. A clip draws nothing itself: until the next one, only what is inside it shows.
typedef struct { float x, y, rx, ry, cs, sn, corner; uint16_t color; uint8_t kind, alpha, moves, zero[3]; } routine_shape_t;

// Where the origin of a scene (the ground under the character) is, pixels per unit, and which way it faces: -1 left, 0
// to the viewer, 1 right.
typedef struct { float x, y, scale, facing; } routine_pose_t;
// What a scene carries at its "mount": a face on a body. alpha 0..1: two of them, one turning into the other. What both
// mark as "morph" (the eyes, brows and mouth, made of the same parts in every face) moves from one to the other; the
// rest fades.
typedef struct { int scene; uint32_t ms; float alpha; } routine_mount_t;

const char *routine_open(routine_t *r, const uint8_t *data, size_t len);   // NULL: fine; otherwise what is wrong
int routine_find(const routine_t *r, const char *name);                    // -1: none
const char *routine_name(const routine_t *r, int i);
bool routine_listed(const routine_t *r, int i);                            // one to choose by name (AGENT FACE)
bool routine_bare(const routine_t *r, int i);                              // it has a hat of its own: shows nothing worn
uint32_t routine_ms(const routine_t *r, int i);                            // how long one round of it takes
// What the character can wear on its head ("wear" in the pack): scene 0..n_wear-1 of them, and the days it is for, as month *
// 100 + day, both included; from > to goes over the new year. from 0: no days of its own.
int routine_wear(const routine_t *r, int i, int *from, int *to);
// The shapes of scene i at a moment, at most `max` of them. Returns how many. `worn`: a scene from routine_wear, or -1. It
// sits where the face says ("head" in the pack), under the eyes and over the ball, and turns with the face.
int routine_eval(const routine_t *r, int i, uint32_t ms, const routine_pose_t *pose, const routine_mount_t *mounts, int n_mounts,
                 int worn, routine_shape_t *out, int max);

// The picture: shapes in order, with smooth edges, into RGB565.
typedef struct {
    int16_t y0, y1, shape, clip;
    int16_t x0, x1, s0, s1, hit;   // in one row: from..to, of it covered all over, and how many of its lines it is in
    float lo[4], hi[4];
} routine_part_t;
typedef struct { uint16_t *px; int w, h; routine_part_t *parts; int n_parts; } routine_canvas_t;   // parts: room for as many as shapes
typedef struct { int x0, y0, x1, y1; } routine_box_t;   // x1, y1 not included; empty when x1 <= x0
// What is different between two pictures.
routine_box_t routine_changed(const routine_shape_t *a, int na, const routine_shape_t *b, int nb, int w, int h);
// Draws the part of a picture inside `b`, on `bg`.
void routine_fill(routine_canvas_t *c, routine_box_t b, uint16_t bg, const routine_shape_t *s, int n);
uint16_t routine_mix(uint16_t a, uint16_t b, float t);
