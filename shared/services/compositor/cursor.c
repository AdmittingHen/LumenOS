// SPDX-License-Identifier: MIT
// Software cursor: shapes drawn procedurally into small ARGB images, shown on the output's system layer.
// (Cursor themes arrive with the theming system in S9.)
#include "comp.h"

#include <stdlib.h>
#include <string.h>

#define CUR 24
#define NSHAPES 16

static lv_draw_buf_t *shapes[NSHAPES];
static lv_point_t hotspot[NSHAPES];

static void put(lv_draw_buf_t *b, int x, int y, uint32_t argb)
{
    if (x < 0 || y < 0 || x >= CUR || y >= CUR)
        return;
    ((uint32_t *)(b->data + (size_t)y * b->header.stride))[x] = argb;
}

static void outlined_dot(lv_draw_buf_t *b, int x, int y)
{
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            if (((uint32_t *)(b->data + (size_t)(y + dy < 0 ? 0 : y + dy) * b->header.stride))[x + dx < 0 ? 0 : x + dx] == 0)
                put(b, x + dx, y + dy, 0xFF101010);
    put(b, x, y, 0xFFFFFFFF);
}

static void line(lv_draw_buf_t *b, int x0, int y0, int x1, int y1)
{
    int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for (;;) {
        outlined_dot(b, x0, y0);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

static lv_draw_buf_t *blank(void)
{
    lv_draw_buf_t *b = lv_draw_buf_create(CUR, CUR, LV_COLOR_FORMAT_ARGB8888, 0);
    memset(b->data, 0, (size_t)b->header.stride * CUR);
    return b;
}

static void arrow(lv_draw_buf_t *b)
{
    // A classic arrow: filled white body with a dark outline.
    for (int y = 0; y < 18; y++) {
        int width = y < 13 ? y * 2 / 3 + 1 : 9 - (y - 13);
        for (int x = 0; x <= width; x++)
            put(b, x, y, (x == 0 || x == width || y == 17) ? 0xFF101010 : 0xFFFFFFFF);
    }
    for (int y = 12; y < 22; y++) { // tail
        int x0 = 4 + (y - 12) / 2;
        put(b, x0, y, 0xFF101010);
        put(b, x0 + 1, y, 0xFFFFFFFF);
        put(b, x0 + 2, y, 0xFFFFFFFF);
        put(b, x0 + 3, y, 0xFF101010);
    }
}

static void double_arrow(lv_draw_buf_t *b, int x0, int y0, int x1, int y1)
{
    line(b, x0, y0, x1, y1);
    // arrow heads: short perpendicular-ish strokes at both ends
    int dx = x1 - x0, dy = y1 - y0;
    int px = -dy / 4, py = dx / 4;
    line(b, x0, y0, x0 + dx / 4 + px, y0 + dy / 4 + py);
    line(b, x0, y0, x0 + dx / 4 - px, y0 + dy / 4 - py);
    line(b, x1, y1, x1 - dx / 4 + px, y1 - dy / 4 + py);
    line(b, x1, y1, x1 - dx / 4 - px, y1 - dy / 4 - py);
}

void cursor_init(void)
{
    for (int i = 0; i < NSHAPES; i++) {
        shapes[i] = blank();
        hotspot[i] = (lv_point_t){ CUR / 2, CUR / 2 };
    }
    arrow(shapes[0]);
    hotspot[0] = (lv_point_t){ 0, 0 };
    line(shapes[1], 12, 4, 12, 19); // text I-beam
    line(shapes[1], 9, 3, 15, 3);
    line(shapes[1], 9, 20, 15, 20);
    arrow(shapes[2]); // hand: arrow until cursor themes land
    hotspot[2] = (lv_point_t){ 0, 0 };
    arrow(shapes[3]); // wait
    hotspot[3] = (lv_point_t){ 0, 0 };
    line(shapes[4], 12, 2, 12, 21); // crosshair
    line(shapes[4], 2, 12, 21, 12);
    double_arrow(shapes[5], 12, 2, 12, 21); // move
    double_arrow(shapes[5], 2, 12, 21, 12);
    double_arrow(shapes[6], 12, 2, 12, 21); // resize n
    double_arrow(shapes[7], 12, 2, 12, 21); // resize s
    double_arrow(shapes[8], 2, 12, 21, 12); // resize e
    double_arrow(shapes[9], 2, 12, 21, 12); // resize w
    double_arrow(shapes[10], 4, 19, 19, 4); // ne
    double_arrow(shapes[11], 4, 4, 19, 19); // nw
    double_arrow(shapes[12], 4, 4, 19, 19); // se
    double_arrow(shapes[13], 4, 19, 19, 4); // sw
    line(shapes[14], 5, 5, 18, 18);           // not allowed
    line(shapes[14], 5, 18, 18, 5);
    for (int i = 0; i < C.noutputs; i++) {
        comp_output *o = &C.outputs[i];
        o->cursor = lv_image_create(lv_display_get_layer_sys(o->disp));
        lv_obj_remove_flag(o->cursor, LV_OBJ_FLAG_CLICKABLE);
        lv_image_set_src(o->cursor, shapes[0]);
        lv_obj_add_flag(o->cursor, LV_OBJ_FLAG_HIDDEN);
    }
    C.cursor_shape = 0;
}

void cursor_set_shape(uint32_t shape)
{
    if (shape >= NSHAPES)
        shape = 0;
    if (shape == C.cursor_shape)
        return;
    C.cursor_shape = shape;
    for (int i = 0; i < C.noutputs; i++) {
        comp_output *o = &C.outputs[i];
        if (shape == 15) {
            lv_obj_add_flag(o->cursor, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_image_set_src(o->cursor, shapes[shape]);
    }
    cursor_move(C.px, C.py);
}

void cursor_move(int32_t gx, int32_t gy)
{
    comp_output *here = output_at(gx, gy);
    for (int i = 0; i < C.noutputs; i++) {
        comp_output *o = &C.outputs[i];
        if (o != here || C.cursor_shape == 15) {
            lv_obj_add_flag(o->cursor, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(o->cursor, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(o->cursor, gx - o->info.x - hotspot[C.cursor_shape].x, gy - o->info.y - hotspot[C.cursor_shape].y);
    }
}
