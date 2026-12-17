#ifndef RR_SIDEPANEL_H
#define RR_SIDEPANEL_H
#include <stdint.h>
#include "../core/game.h"

#define RR_PROTO_LINES 48
#define RR_PROTO_COLS 40
typedef struct {
    char text[RR_PROTO_LINES][RR_PROTO_COLS];
    uint8_t side[RR_PROTO_LINES];
    uint8_t round[RR_PROTO_LINES];
    int head, count;
    unsigned generation;
    int primed, last_turn, last_current, last_viewer;
    int last_conquest_seq;
    int side_stacks[REALMRUN_GAME_MAX_SIDES];
} rr_protocol;

void rr_protocol_reset(rr_protocol *);
void rr_protocol_add(rr_protocol *, int side, const char *fmt, ...);
void rr_protocol_observe(rr_protocol *, const realmrun_game *, const char *const *side_names,
                         int viewer_side);

typedef struct { int x,y,w,h; } rr_rect;
#define RR_CRT_CURVATURE 0.06f
#define RR_CRT_MESH_COLS 32
#define RR_CRT_MESH_ROWS 24
#define RR_CRT_MESH_MAX_COLS (RR_CRT_MESH_COLS + 2)
#define RR_CRT_MESH_MAX_ROWS (RR_CRT_MESH_ROWS + 2)
void rr_curved_project(float u, float v, const rr_rect *frame,
                       float *out_x, float *out_y, uint8_t *out_shade);
typedef struct {
    rr_rect frame;
    rr_rect split;
    int cols, rows;
    int split_c0, split_c1;
    int split_r0, split_r1;
    double u[RR_CRT_MESH_MAX_COLS + 1];
    double v[RR_CRT_MESH_MAX_ROWS + 1];
    float x[RR_CRT_MESH_MAX_ROWS + 1][RR_CRT_MESH_MAX_COLS + 1];
    float y[RR_CRT_MESH_MAX_ROWS + 1][RR_CRT_MESH_MAX_COLS + 1];
    float row_min_y[RR_CRT_MESH_MAX_ROWS + 1];
    float row_max_y[RR_CRT_MESH_MAX_ROWS + 1];
    uint8_t shade[RR_CRT_MESH_MAX_ROWS + 1][RR_CRT_MESH_MAX_COLS + 1];
} rr_curved_mesh;

int rr_curved_mesh_init(rr_curved_mesh *mesh, const rr_rect *frame);
int rr_curved_mesh_init_split(rr_curved_mesh *mesh, const rr_rect *frame, const rr_rect *split);
int rr_curved_unproject_mesh(const rr_curved_mesh *mesh, int x, int y,
                             float *out_u, float *out_v);
int rr_curved_unproject(int x, int y, const rr_rect *frame, float *out_u, float *out_v);
int rr_curved_unproject_exact(int x, int y, const rr_rect *frame, float *out_u, float *out_v);

int rr_sidepanel_layout(int out_w, int out_h, int dst_x, int dst_y, int dst_w, int dst_h,
                        rr_rect *left, rr_rect *right, int *scale);
void rr_sidepanel_draw_protocol(uint32_t *, int, int, const rr_protocol *, const uint8_t [][3]);
typedef const char *(*rr_unit_name_fn)(uint8_t kind, void *user);
typedef struct {
    int has_side_counts;
    int side_cities;
    int side_stacks;
    int unit_count;
    int strength[REALMRUN_STACK_MAX_UNITS];
    int hits[REALMRUN_STACK_MAX_UNITS];
} rr_units_stats;
void rr_sidepanel_draw_units(uint32_t *, int, int, const realmrun_game *, int stack_index,
                             int viewer_side, const char *side_name, rr_unit_name_fn,
                             void *, const uint8_t [][3]);
void rr_sidepanel_draw_units_ex(uint32_t *, int, int, const realmrun_game *, int stack_index,
                                int viewer_side, const char *side_name, rr_unit_name_fn,
                                void *, const uint8_t [][3], const rr_units_stats *precomputed);
void rr_sidepanel_draw_setup(uint32_t *rgba, int w, int h, int is_right,
                             const char *display_name, const char *version_str);
#endif
