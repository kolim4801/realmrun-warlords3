/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "game.h"
#include "codepatch_misc.h" /* realmrun_codepatch_min_production_time (F-20) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "combat_effects.h" /* P3-EFFECT-TOKEN-ATTACH: effect-code -> token */
#include "movement.h" /* REALMRUN_MOVE_LAND */
#include "map_render.h"
#include "scn_ini.h"  /* optional CITY.INI override over CITY.DAT@169 */

/* ------------------------------------------------------------------ */
/* Helpers                                                              */
/* ------------------------------------------------------------------ */

static int32_t sat_add_i32(int32_t cur, int64_t delta, int32_t floor_val)
{
    if (delta > (int64_t)INT32_MAX - cur) return INT32_MAX;
    if (delta < (int64_t)floor_val - cur) return floor_val;
    return (int32_t)((int64_t)cur + delta);
}

/* Copies the config's sight model into `g`: the raw shared override (0 = none)
 * plus the per-move-type table (neutral (?) placeholders when cfg passes NULL,
 * P1-FOW-SIGHT, fog.h). */
static void attach_sight(realmrun_game *g, const realmrun_game_config *cfg)
{
    g->sight = cfg ? cfg->sight : 0u;
    g->sights_explicit = (cfg && cfg->sights) ? 1 : 0;
    if (cfg && cfg->sights)
        g->sights = *cfg->sights;
    else
        realmrun_fog_sight_table_neutral(&g->sights);
}

unsigned realmrun_game_city_sight(const realmrun_game *g)
{
    if (!g) return REALMRUN_FOG_SIGHT;
    if (g->sight) return g->sight;
    if (g->arms != NULL || g->her_records != NULL)
        return 3u; /* W3DLR city vision */
    return REALMRUN_FOG_SIGHT;
}

unsigned realmrun_game_sight_for(const realmrun_game *g, int move_type)
{
    if (!g) return REALMRUN_FOG_SIGHT;
    if (g->sight) return g->sight; /* explicit shared override wins */
    return realmrun_fog_sight_radius(&g->sights, move_type);
}

const realmrun_side_unit_bonus *realmrun_game_side_bonus(const realmrun_game *g,
                                                         int side)
{
    static const realmrun_side_unit_bonus zero;
    if (!g || side <= 0 || side >= g->side_count || side >= REALMRUN_GAME_MAX_SIDES) return &zero;
    return &g->sides[side].unit_bonus;
}

/* P2-CAMPAIGN-REWARD-APPLY: the side's banked production bonus (editor -1)
 * shortens a freshly loaded build timer, floored at one turn (city.h clamps
 * build_turns >= 1; the floor keeps a 1-turn build from finishing before its
 * first tick). Callers: production select + the post-delivery restart. */
static void apply_side_production_bonus(const realmrun_game *g, realmrun_city *c)
{
    if (!g || !c || c->turns_left <= 0) return;
    int t = c->turns_left + realmrun_game_side_bonus(g, c->side)->production;
    /* The W3CP F-20 minimum production time is a POST-bonus clamp: the
     * campaign reward may not undercut the configured floor. */
    int floor = realmrun_codepatch_min_production_time(g->codepatch);
    if (t < floor) t = floor;
    if (t < 1) t = 1;
    c->turns_left = t;
}

/* P2-CAMPAIGN-REWARD-APPLY: a unit's effective per-turn move allowance is its
 * move_max plus the side's banked move bonus, so every refill/cap site (turn
 * start, Teleport, the Dispel move-points cap) honours the reward layer. */
static uint16_t moves_with_bonus(uint16_t move_max, int8_t bonus)
{
    int m = (int)move_max + (int)bonus;
    return m < 0 ? 0 : (m > 0xFFFF ? 0xFFFF : (uint16_t)m);
}

static uint16_t side_unit_move_allowance(const realmrun_game *g, int side,
                                         uint16_t move_max)
{
    return moves_with_bonus(move_max, realmrun_game_side_bonus(g, side)->move);
}

uint16_t realmrun_game_unit_move_allowance(const realmrun_game *g, int side, uint16_t base_move)
{
    if (!g || side < 0 || side >= g->side_count || side >= REALMRUN_GAME_MAX_SIDES) return base_move;
    return side_unit_move_allowance(g, side, base_move);
}

static uint16_t effective_unit_moves(const realmrun_game *g, int side, uint16_t move_max, uint32_t ench_mask)
{
    return realmrun_ench_apply_move(side_unit_move_allowance(g, side, move_max), ench_mask);
}

static void spend_game_stack_mp(const realmrun_game *g, realmrun_stack *s, uint16_t cost)
{
    if (!s || cost == 0u) return;
    realmrun_stack_spend_with_bonus(s, cost, realmrun_game_side_bonus(g, s->side)->move);
}

static void apply_unit_cap_drop(realmrun_stack *s, int u, uint16_t old_cap, uint16_t new_cap, int clamp_excess)
{
    uint8_t bit = (uint8_t)(1u << u);
    uint16_t mp = s->units[u].move_points;
    int was_unspent = (old_cap > 0u) ? (mp >= old_cap) : !(s->spent_zero_cap & bit);
    if (old_cap > new_cap && mp > 0u) {
        unsigned drop = (unsigned)(old_cap - new_cap);
        mp = mp > drop ? (uint16_t)(mp - drop) : 0u;
    }
    if ((clamp_excess || new_cap == 0u) && mp > new_cap) mp = new_cap;
    s->units[u].move_points = mp;
    if (new_cap == 0u && !was_unspent) s->spent_zero_cap |= bit;
    else if (new_cap > 0u || was_unspent) s->spent_zero_cap &= (uint8_t)~bit;
}

void realmrun_game_refresh_side_derived(realmrun_game *g)
{
    if (!g || g->current < 1 || g->current >= g->side_count || g->current >= REALMRUN_GAME_MAX_SIDES) return;
    int side = g->current;
    int8_t old_bonus = g->sides[side].applied_move_bonus;
    int8_t new_bonus = g->sides[side].unit_bonus.move;
    if (old_bonus != new_bonus) {
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
	    realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
	    if (!s || s->side != side || s->count <= 0) continue;
	    for (int u = 0; u < s->count; u++) {
		uint16_t old_cap = realmrun_ench_apply_move(moves_with_bonus(s->units[u].move_max, old_bonus), s->ench_mask);
		uint16_t new_cap = realmrun_ench_apply_move(moves_with_bonus(s->units[u].move_max, new_bonus), s->ench_mask);
		uint8_t bit = (uint8_t)(1u << u);
		if (new_cap > old_cap) {
		    if (s->units[u].move_points >= old_cap &&
		        (old_cap > 0u || !(s->spent_zero_cap & bit))) {
		        uint32_t raised = (uint32_t)s->units[u].move_points + (uint32_t)(new_cap - old_cap);
		        s->units[u].move_points = raised > UINT16_MAX ? UINT16_MAX : (uint16_t)raised;
		    }
		    s->spent_zero_cap &= (uint8_t)~bit;
		} else if (new_cap < old_cap) {
		    apply_unit_cap_drop(s, u, old_cap, new_cap, 0);
		}
	    }
        }
        g->sides[side].applied_move_bonus = new_bonus;
    }
    realmrun_game_refresh_side_fog(g, side);
}

static void spread_ally_vis(realmrun_fog *f, int side, size_t off, uint8_t b)
{
    if (!f->bits || !f->ally_matrix) return;
    size_t sides = (size_t)f->side_count;
    uint8_t *vis = f->bits + sides * f->stride;
    for (int dst = 0; dst < f->side_count; dst++) {
        if (dst == side || !f->ally_matrix[(size_t)dst * sides + (size_t)side]) continue;
        size_t pos = (size_t)dst * f->stride + off;
        f->bits[pos] |= b;
        vis[pos] |= b;
    }
}

static void reveal_side_own_sight(realmrun_game *g, int side)
{
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (!c->razed && c->side == side)
            realmrun_fog_reveal(&g->fog, side, c->x, c->y,
                                realmrun_game_city_sight(g));
    }
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->side == side && s->count > 0)
            realmrun_fog_reveal(&g->fog, side, s->x, s->y,
                                realmrun_game_stack_sight(g, s));
    }
}

static void fog_begin_turn_preserving_allied_legacy(realmrun_game *g, int side)
{
    realmrun_fog *f = &g->fog;
    if (!g->legacy_vis || !f->bits || !f->ally_matrix || side < 0 || side >= f->side_count) {
        realmrun_fog_begin_turn(f, side);
        return;
    }

    size_t ns = (size_t)f->side_count;
    size_t st = f->stride;
    uint8_t *vis = f->bits + ns * st;
    for (int dst = 1; dst < g->side_count && dst < f->side_count; dst++) {
        size_t row = (size_t)dst;
        if (dst == side || !g->sides[dst].active || !f->ally_matrix[row * ns + (size_t)side])
            continue;
        for (size_t i = row * st; i < (row + 1u) * st; i++)
            g->legacy_vis[i] &= vis[i];
    }

    realmrun_fog_begin_turn(f, side);

    for (int dst = 1; dst < g->side_count && dst < f->side_count; dst++) {
        size_t row = (size_t)dst;
        if (dst == side || !g->sides[dst].active || !f->ally_matrix[row * ns + (size_t)side])
            continue;
        for (size_t i = row * st; i < (row + 1u) * st; i++)
            vis[i] |= g->legacy_vis[i];
    }
    f->gen++;
}

void realmrun_game_refresh_side_fog(realmrun_game *g, int side)
{
    if (!g || !g->fog.bits || side < 1 || side >= g->side_count || side >= REALMRUN_GAME_MAX_SIDES || !g->sides[side].active)
        return;

    realmrun_fog *f = &g->fog;
    if (side >= f->side_count) return;
    size_t st = f->stride;
    size_t side_off = (size_t)side * st;
    size_t vis_off = (size_t)f->side_count * st + side_off;
    uint8_t *sp = g->spell_vis ? g->spell_vis + side_off : NULL;
    uint8_t *leg = g->legacy_vis ? g->legacy_vis + side_off : NULL;
    uint8_t *exp_side = f->bits + side_off;
    uint8_t *vis_side = f->bits + vis_off;
    uint8_t *own_vis = f->own_bits ? f->own_bits + vis_off : NULL;
    if (sp)
        for (size_t i = 0; i < st; i++) sp[i] &= vis_side[i];
    if (leg)
        for (size_t i = 0; i < st; i++) leg[i] &= vis_side[i];
    fog_begin_turn_preserving_allied_legacy(g, side);
    reveal_side_own_sight(g, side);
    if (sp) {
        for (size_t i = 0; i < st; i++) {
            uint8_t b = sp[i];
            if (!b) continue;
            exp_side[i] |= b;
            vis_side[i] |= b;
            if (own_vis) own_vis[i] |= b;
            spread_ally_vis(f, side, i, b);
        }
    }
    if (leg) {
        for (size_t i = 0; i < st; i++) {
            exp_side[i] |= leg[i];
            vis_side[i] |= leg[i];
        }
    }
    f->gen++;
}

static int fog_box_clamped(unsigned cx, unsigned cy, unsigned r, unsigned width, unsigned height,
    unsigned *lo_x, unsigned *lo_y,
    unsigned *hi_x, unsigned *hi_y)
{
    if (width == 0u || height == 0u) return 0;
    unsigned lx = (cx > r) ? (cx - r) : 0u;
    unsigned ly = (cy > r) ? (cy - r) : 0u;
    if (lx >= width || ly >= height) return 0;
    unsigned mx = width - 1u, my = height - 1u;
    *lo_x = lx;
    *lo_y = ly;
    *hi_x = (r >= mx || cx >= mx - r) ? mx : (cx + r);
    *hi_y = (r >= my || cy >= my - r) ? my : (cy + r);
    return 1;
}

static void set_fog_plane_box(uint8_t *plane, unsigned w, unsigned h,
                             unsigned cx, unsigned cy, unsigned r)
{
    unsigned lo_x = 0, lo_y = 0, hi_x = 0, hi_y = 0;
    if (!fog_box_clamped(cx, cy, r, w, h, &lo_x, &lo_y, &hi_x, &hi_y))
        return;
    for (unsigned y = lo_y; y <= hi_y; y++) {
        for (unsigned x = lo_x; x <= hi_x; x++) {
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            plane[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
        }
    }
}

static void fill_side_own_sight_allowed(const realmrun_game *g, int side, uint8_t *allowed)
{
    size_t stride = g->fog.stride;
    memset(allowed, 0, stride);
    unsigned cr = realmrun_game_city_sight(g);
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (!c->razed && c->side == side)
            set_fog_plane_box(allowed, g->fog.width, g->fog.height, c->x, c->y, cr);
    }
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->side == side && s->count > 0)
            set_fog_plane_box(allowed, g->fog.width, g->fog.height, s->x, s->y,
                              realmrun_game_stack_sight(g, s));
    }
    if (g->spell_vis) {
        const uint8_t *sp = g->spell_vis + (size_t)side * stride;
        for (size_t i = 0; i < stride; i++) allowed[i] |= sp[i];
    }
}

static void mark_side_spell_vis(realmrun_game *g, int side, unsigned cx, unsigned cy, unsigned r)
{
    if (!g || !g->spell_vis || !g->fog.bits || side < 1 || side >= g->side_count || side >= g->fog.side_count || !g->sides[side].active)
        return;
    set_fog_plane_box(g->spell_vis + (size_t)side * g->fog.stride,
                      g->fog.width, g->fog.height, cx, cy, r);
}

static void clear_side_spell_vis(realmrun_game *g, int side)
{
    if (!g || side < 0 || side >= g->side_count || side >= g->fog.side_count || g->fog.stride == 0)
        return;
    size_t off = (size_t)side * g->fog.stride;
    if (g->spell_vis)
        memset(g->spell_vis + off, 0, g->fog.stride);
    if (g->legacy_vis)
        memset(g->legacy_vis + off, 0, g->fog.stride);
}

static int ally_own_bit_set(const realmrun_fog *f, const uint8_t *own, int dst, int skip, size_t byte, uint8_t mask)
{
    const uint8_t *row = f->ally_matrix + (size_t)dst * (size_t)f->side_count;
    for (int s = 0; s < f->side_count; s++) {
        if (s != dst && s != skip && row[s] && (own[(size_t)s * f->stride + byte] & mask))
	    return 1;
    }
    return 0;
}

static void reveal_if_box_overlaps(realmrun_fog *f, int side, unsigned x, unsigned y, unsigned r, unsigned lo_x,
    unsigned lo_y, unsigned hi_x, unsigned hi_y)
{
    unsigned lx, ly, hx, hy;
    if (fog_box_clamped(x, y, r, f->width, f->height, &lx, &ly, &hx, &hy) && lx <= hi_x && hx >= lo_x && ly <= hi_y && hy >= lo_y)
        realmrun_fog_reveal(f, side, x, y, r);
}

static void refresh_fog_square(realmrun_game *g, int side, unsigned cx, unsigned cy, unsigned r)
{
    if (!g || !g->fog.bits || side < 1 || side >= g->side_count || side >= g->fog.side_count || !g->sides[side].active) return;
    realmrun_fog *f = &g->fog;
    unsigned x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (!fog_box_clamped(cx, cy, r, f->width, f->height, &x0, &y0, &x1, &y1)) return;
    f->gen++;

    size_t ns = (size_t)f->side_count, st = f->stride;
    uint8_t *vis = f->bits + ns * st;
    uint8_t *own = f->own_bits ? (f->own_bits + ns * st) : NULL;
    uint8_t *sv = vis + (size_t)side * st;
    uint8_t *so = own ? (own + (size_t)side * st) : NULL;
    uint8_t *sp = (g->spell_vis && side < f->side_count) ? (g->spell_vis + (size_t)side * st) : NULL;
    const uint8_t *lg = g->legacy_vis ? g->legacy_vis + (size_t)side * st : NULL;

    for (unsigned y = y0; y <= y1; y++) {
        for (unsigned x = x0; x <= x1; x++) {
	    size_t i = (size_t)y * (size_t)f->width + (size_t)x, b = i >> 3;
	    uint8_t m = (uint8_t)(1u << (i & 7u));
	    if (sp && (sp[b] & m)) {
		if (sv[b] & m) {
			if (so) so[b] |= m;
			sv[b] |= m;
			spread_ally_vis(f, side, b, m);
			continue;
		}
		sp[b] &= (uint8_t)~m;
	    }
	    if (so) so[b] &= (uint8_t)~m;

	    int keep = (lg && (lg[b] & sv[b] & m)) ||
	               (f->ally_matrix && own && ally_own_bit_set(f, own, side, side, b, m));
	    if (keep) sv[b] |= m;
	    else sv[b] &= (uint8_t)~m;

	    if (f->ally_matrix && own) {
		for (int dst = 0; dst < f->side_count; dst++) {
		    if (dst == side || !f->ally_matrix[(size_t)dst * ns + (size_t)side]) continue;
		    size_t off = (size_t)dst * st + b;
		    if (g->spell_vis && (g->spell_vis[off] & m) && !(vis[off] & m))
			g->spell_vis[off] &= (uint8_t)~m;
		    int keep = (own[off] & m) != 0u ||
		               (g->spell_vis && (g->spell_vis[off] & vis[off] & m) != 0u) ||
		               (g->legacy_vis && (g->legacy_vis[off] & vis[off] & m) != 0u) ||
		               ally_own_bit_set(f, own, dst, side, b, m);
		    if (!keep) vis[off] &= (uint8_t)~m;
		}
	    }
        }
    }

    unsigned cr = realmrun_game_city_sight(g);
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (c->razed || c->side != side) continue;
        reveal_if_box_overlaps(f, side, c->x, c->y, cr, x0, y0, x1, y1);
    }
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, i);
        if (!st || st->side != side || st->count <= 0) continue;
        unsigned sr = realmrun_game_stack_sight(g, st);
        reveal_if_box_overlaps(f, side, st->x, st->y, sr, x0, y0, x1, y1);
    }
}

static void move_stack_fog(realmrun_game *g, int side, unsigned ox, unsigned oy, unsigned os, const realmrun_stack *s)
{
    if (!g->fog.bits) return;
    refresh_fog_square(g, side, ox, oy, os);
    if (s && s->used && s->count > 0)
        realmrun_fog_reveal(&g->fog, side, s->x, s->y, realmrun_game_stack_sight(g, s));
}

unsigned realmrun_game_stack_sight(const realmrun_game *g,
                                   const realmrun_stack *s)
{
    if (!g || !s) return realmrun_game_city_sight(g);
    unsigned r = realmrun_game_sight_for(g, s->move_type);
    if (g->sight == 0) {
        if (s->move_type == REALMRUN_MOVE_FLYING && !g->sights_explicit && g->arms != NULL && r < 3u)
	    r = 3u;
        if (g->heroes && g->her_records) {
	    for (int u = 0; u < s->count; u++) {
		int hid = realmrun_game_unit_hero_id(g, s->units[u].kind);
		if (hid >= 0 && g->heroes[hid].has_class) {
		    int hidx = g->heroes[hid].her_index;
		    if (hidx >= 0 && (size_t)hidx < g->her_count && g->her_records[hidx].raw_len > 0xdf) {
			unsigned hs = (unsigned)g->her_records[hidx].raw[0xdf];
			if (hs >= 1u && hs <= 8u && hs > r)
			    r = hs;
		    }
		}
	    }
        }
    }
    /* P2-CAMPAIGN-REWARD-APPLY: the side's banked view bonus widens (or
     * narrows, for a hypothetical negative layer) the reveal square. */
    int64_t wide = (int64_t)r + realmrun_game_side_bonus(g, s->side)->view;
    return wide < 0 ? 0u : (wide > UINT32_MAX ? UINT32_MAX : (unsigned)wide);
}

int realmrun_game_stack_visible_to(const realmrun_game *g, const realmrun_stack *s, int viewer_side, int allied)
{
    if (!g || !s || !s->used || s->count <= 0 ||
        viewer_side < 0 || viewer_side >= g->side_count || viewer_side >= REALMRUN_GAME_MAX_SIDES)
        return 0;
    if (s->side == viewer_side) return 1;
    if (g->fog.bits && !realmrun_fog_visible(&g->fog, viewer_side, s->x, s->y))
        return 0;
    if (allied) return 1;
    if ((s->ench_mask & REALMRUN_ENCH_INVISIBLE) == 0u) return 1;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *os = realmrun_stack_at_const(&g->stacks, i);
        if (!os || os->count <= 0 || os->side != viewer_side) continue;
        unsigned dx = os->x >= s->x ? os->x - s->x : s->x - os->x;
        unsigned dy = os->y >= s->y ? os->y - s->y : s->y - os->y;
        if (dx <= 1u && dy <= 1u) return 1;
    }
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (c->razed || c->side != viewer_side) continue;
        if (s->x + 1u >= c->x && s->x <= c->x + 2u && s->y + 1u >= c->y && s->y <= c->y + 2u)
	    return 1;
    }
    return 0;
}

int realmrun_game_sides_allied(const realmrun_game *g, int viewer_side, int other_side)
{
    if (!g || !g->fog.ally_matrix || viewer_side < 0 || viewer_side >= g->fog.side_count ||
        other_side < 0 || other_side >= g->fog.side_count)
        return 0;
    return g->fog.ally_matrix[(size_t)viewer_side * (size_t)g->fog.side_count + (size_t)other_side] != 0u;
}

static int game_ci_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    for (;; a++, b++) {
        unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        if (ca == 0) return 1;
    }
}

/* Case-insensitive substring test: does `hay` contain `needle`? An empty
 * needle never matches (a bare "s" tag must not hit every stem). */
static int game_ci_contains(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle) return 0;
    for (const char *h = hay; *h; h++) {
        size_t k = 0;
        for (;; k++) {
            unsigned char a = (unsigned char)h[k], b = (unsigned char)needle[k];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
            if (b == 0) return 1;
            if (a != b) break;
        }
    }
    return 0;
}

/* P2-RANDOMMAP-PLAY: synthetic random maps emit generic production tags
 * ("Infantry", "Knights", ...) that no real .ARM carries verbatim. Before the
 * arbitrary slot-hint fallback kicks in, try the tag — and its singular forms
 * (trailing 's' dropped, trailing "men" -> "man") — as a case-insensitive
 * substring of an ARM display name or stem id ("Infantry" -> "Light
 * Infantry" / stem "ltinf"). First table match wins, which stays
 * deterministic for a given data set; exact matches above always win. */
static int find_arm_stem_substring(const realmrun_game *g, const char *tag)
{
    char v[REALMRUN_CITY_TAG_MAX + 1];
    size_t n = strlen(tag);
    if (n == 0 || n > REALMRUN_CITY_TAG_MAX) return -1;

    for (size_t i = 0; i < g->arm_count; i++) {
        if (game_ci_contains(g->arms[i].name, tag) ||
            game_ci_contains(g->arms[i].id, tag))
            return (int)i;
    }
    if (n > 1 && (tag[n - 1] == 's' || tag[n - 1] == 'S')) { /* "Knights" -> "Knight" */
        memcpy(v, tag, n - 1);
        v[n - 1] = '\0';
        for (size_t i = 0; i < g->arm_count; i++) {
            if (game_ci_contains(g->arms[i].name, v) ||
                game_ci_contains(g->arms[i].id, v))
                return (int)i;
        }
    }
    if (n > 3 && game_ci_eq(tag + n - 3, "men")) { /* "Pikemen" -> "Pikeman" */
        memcpy(v, tag, n - 3);
        v[n - 3] = '\0';
        strcat(v, "man");
        for (size_t i = 0; i < g->arm_count; i++) {
            if (game_ci_contains(g->arms[i].name, v) ||
                game_ci_contains(g->arms[i].id, v))
                return (int)i;
        }
    }
    return -1;
}

static int find_arm_index_for_tag(const realmrun_game *g,
                                  const char *tag, int slot_hint)
{
    if (!g || !g->arms || g->arm_count == 0) return -1;
    if (tag && tag[0] != '\0') {
        for (size_t i = 0; i < g->arm_count; i++) {
            if (game_ci_eq(g->arms[i].id, tag) ||
                game_ci_eq(g->arms[i].name, tag)) {
                return (int)i;
            }
        }
        int sub = find_arm_stem_substring(g, tag);
        if (sub >= 0) return sub;
    }
    if (slot_hint >= 0 && (size_t)slot_hint < g->arm_count)
        return slot_hint;
    return slot_hint < 0 ? -1 : 0;
}

static const realmrun_arm *find_arm_for_tag(const realmrun_game *g,
                                            const char *tag, int slot_hint)
{
    int idx = find_arm_index_for_tag(g, tag, slot_hint);
    return idx >= 0 ? &g->arms[idx] : NULL;
}

/* Resolve the unit `kind` stored on a live stack unit produced from `c`'s
 * slot `slot`: when `g->arms` is attached (and no custom `g->lookup` overrides
 * `.ARM` resolution), stores the resolved `g->arms` index (`< 0x80`) so combat
 * (`realmrun_game_combat_unit_for_kind`) indexes the matching `.ARM` record;
 * when `g->arms` is NULL (vanilla), stores the city slot index `0..3`
 * unchanged. */
static uint8_t resolve_unit_kind_for_city_slot(const realmrun_game *g,
                                               const realmrun_city *c,
                                               int slot)
{
    if (g && !g->lookup && g->arms && g->arm_count > 0 && c &&
        slot >= 0 && slot < c->prod_count) {
        int idx = find_arm_index_for_tag(g, c->prod[slot], slot);
        if (idx >= 0 && (unsigned)idx < REALMRUN_GAME_HERO_KIND_BASE)
            return (uint8_t)idx;
    }
    return (uint8_t)(slot >= 0 ? slot : 0);
}

typedef struct {
    const realmrun_game *g;
    int                  slot_hint;
} game_arm_lookup_ctx;

static void game_arm_lookup_cb(const char *tag, realmrun_unit_spec *out, void *user)
{
    const game_arm_lookup_ctx *ctx = (const game_arm_lookup_ctx *)user;
    if (!ctx || !ctx->g) {
        realmrun_unit_spec_neutral(tag, out, NULL);
        return;
    }
    const realmrun_arm *arm = find_arm_for_tag(ctx->g, tag, ctx->slot_hint);
    if (arm) realmrun_unit_spec_from_arm(arm, ctx->g->codepatch, out);
    else     realmrun_unit_spec_neutral(tag, out, NULL);
}

static void resolve_game_lookup(const realmrun_game *g, int slot_hint,
                                game_arm_lookup_ctx *ctx_out,
                                realmrun_unit_lookup *lookup_out,
                                void **user_out)
{
    ctx_out->g = g;
    ctx_out->slot_hint = slot_hint;
    if (g && g->lookup) {
        *lookup_out = g->lookup;
        *user_out = g->lookup_user;
    } else if (g && g->arms && g->arm_count > 0) {
        *lookup_out = game_arm_lookup_cb;
        *user_out = ctx_out;
    } else {
        *lookup_out = NULL;
        *user_out = g ? g->lookup_user : NULL;
    }
}

void realmrun_game_unit_spec(const realmrun_game *g, const char *army_tag,
                             int slot_hint, realmrun_unit_spec *out)
{
    if (!out) return;
    game_arm_lookup_ctx lctx;
    realmrun_unit_lookup eff_lookup = NULL;
    void *eff_user = NULL;
    resolve_game_lookup(g, slot_hint, &lctx, &eff_lookup, &eff_user);
    if (eff_lookup) eff_lookup(army_tag, out, eff_user);
    else            realmrun_unit_spec_neutral(army_tag, out, eff_user);
    if (out->build_turns < 1) out->build_turns = 1;
}

typedef struct {
    const realmrun_game *g;
    const realmrun_city *c;
} neutral_slot_ctx;

static int default_neutral_slot_strength(int slot, void *user)
{
    const neutral_slot_ctx *ctx = (const neutral_slot_ctx *)user;
    if (ctx && ctx->g && ctx->g->arms && ctx->g->arm_count > 0) {
        const char *tag = (ctx->c && slot >= 0 && slot < ctx->c->prod_count)
                              ? ctx->c->prod[slot]
                              : NULL;
        const realmrun_arm *arm = find_arm_for_tag(ctx->g, tag, slot);
        if (arm && arm->stats[REALMRUN_ARM_STAT_STRENGTH] > 0)
            return (int)arm->stats[REALMRUN_ARM_STAT_STRENGTH];
    }
    return REALMRUN_GAME_UNIT_STRENGTH;
}

static int spawn_unit_on_tile(realmrun_stack_pool *pool, int side,
                              unsigned x, unsigned y, int move_type,
                              realmrun_unit u, int mark_summoned)
{
    if (u.kind >= REALMRUN_GAME_HERO_KIND_BASE && move_type == REALMRUN_MOVE_NAVAL) return -1;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        realmrun_stack *s = realmrun_stack_at(pool, i);
        if (!s) continue;
        if (s->side == side && s->x == x && s->y == y &&
            s->move_type == move_type && s->count < REALMRUN_STACK_MAX_UNITS &&
            (move_type != REALMRUN_MOVE_NAVAL ||
             (s->count > 0 && realmrun_stack_naval_kind(s) == 1))) {
	    if (realmrun_stack_add_unit_typed(s, u, move_type, mark_summoned) ==
                REALMRUN_OK) {
                return i;
            }
        }
    }
    int idx = realmrun_stack_spawn(pool, side, x, y, move_type);
    if (idx < 0) return -1;
    realmrun_stack *s = realmrun_stack_at(pool, idx);
    s->summoned = mark_summoned ? 1 : 0;
    if (realmrun_stack_add_unit_typed(s, u, move_type, mark_summoned) != REALMRUN_OK) {
        realmrun_stack_free(pool, idx);
        return -1;
    }
    return idx;
}

/* ------------------------------------------------------------------ */
/* W3CP F-14 upkeep / F-18 site income (pure helpers; gated by cfg)     */
/* ------------------------------------------------------------------ */

uint16_t realmrun_upkeep_neutral(uint8_t kind, void *user)
{
    (void)kind;
    (void)user;
    return REALMRUN_UPKEEP_GOLD;
}

/* Measured @0x9e range (FORMATS §ARM, S-M1-02b): 1..16. Values outside carry
 * no data -- fall back to the neutral placeholder, never an invented number. */
#define REALMRUN_UPKEEP_ARM_MIN 1u
#define REALMRUN_UPKEEP_ARM_MAX 16u

uint16_t realmrun_upkeep_from_arm(const realmrun_arm *arm)
{
    if (!arm || arm->raw_len < REALMRUN_ARM_SIZE)
        return REALMRUN_UPKEEP_GOLD;
    uint16_t v = arm->stats[REALMRUN_ARM_STAT_UPKEEP];
    if (v < REALMRUN_UPKEEP_ARM_MIN || v > REALMRUN_UPKEEP_ARM_MAX)
        return REALMRUN_UPKEEP_GOLD;
    return v;
}

uint16_t realmrun_upkeep_for_kind(const realmrun_game *g, uint8_t kind)
{
    /* An injected realmrun_upkeep_lookup overrides everything (incl. heroes). */
    if (g && g->upkeep)
        return g->upkeep(kind, g->upkeep_user);
    /* Kinds index g->arms only under the resolve_unit_kind_for_city_slot
     * provenance rule: .ARM records attached and no custom lookup re-mapping
     * kinds (a custom g->lookup leaves kinds as opaque city slot tags). */
    if (g && !g->lookup && g->arms && g->arm_count > 0 &&
        kind < REALMRUN_GAME_HERO_KIND_BASE && (size_t)kind < g->arm_count)
        return realmrun_upkeep_from_arm(&g->arms[kind]);
    return realmrun_upkeep_neutral(kind, g ? g->upkeep_user : NULL);
}

/* Garrison discount: 1/3 of a stack's per-army upkeep sum, rounded to nearest
 * ((n + 1) / 3 -- a third never ties at .5). The original rounding is (?)
 * (S-M4-01d); this exact form is a documented realmrun engine choice. */
int32_t realmrun_upkeep_garrison_third(int32_t stack_upkeep_total)
{
    if (stack_upkeep_total <= 0) return 0;
    return (int32_t)(((uint32_t)stack_upkeep_total + 1u) /
                     REALMRUN_UPKEEP_GARRISON_DENOM);
}

/* A stack is "garrisoned" (manual: garrisoned armies cost 1/3) while it
 * stands on a city tile owned by its own side; enemy or neutral cities and
 * open ground do not discount. */
static int city_contains_tile(const realmrun_city *c, unsigned x, unsigned y)
{
    return !c->razed && x >= c->x && x <= c->x + 1u &&
           y >= c->y && y <= c->y + 1u;
}

static int stack_garrisoned_on_own_city(const realmrun_game *g,
                                        const realmrun_stack *s, int side)
{
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (c->side == side && city_contains_tile(c, s->x, s->y))
            return 1;
    }
    return 0;
}

/* W3CP F-14 ("Warlords III Code Patch by trixy", FORMATS §S-M5-W3CP-b Q5):
 * exact unsigned integer right-shift `base_upkeep + ((base_upkeep * cities_owned) >> 4)`
 * (`base_upkeep + floor((base_upkeep * cities_owned) / 16)`). */
static int32_t upkeep_city_scale(int32_t base, int city_count)
{
    if (city_count < 0) city_count = 0;
    if (base <= 0) return base;
    return base + (int32_t)(((uint32_t)base * (uint32_t)city_count) >> 4);
}

int32_t realmrun_game_upkeep_scaled(int32_t base_upkeep, int city_count,
                                    const realmrun_codepatch *cfg)
{
    if (!cfg || !realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F14))
        return base_upkeep; /* vanilla: unscaled per-army upkeep */
    return upkeep_city_scale(base_upkeep, city_count);
}

int32_t realmrun_site_income(realmrun_site_type type, const realmrun_codepatch *cfg)
{
    if (type < 0 || type >= REALMRUN_SITE_TYPE_COUNT) return 0;
    if (!cfg || !realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F18))
        return REALMRUN_SITE_VANILLA_GOLD; /* placeholder: vanilla income is (?) */
    /* Reimplemented W3CP gold-site income (FORMATS §S-M5-W3CP F-18). */
    static const int32_t W3CP[REALMRUN_SITE_TYPE_COUNT] = {
        [REALMRUN_SITE_PORT]  = 10,
        [REALMRUN_SITE_TROVE] = 20,
        [REALMRUN_SITE_FIELD] = 30,
        [REALMRUN_SITE_MINE]  = 50,
    };
    return W3CP[type];
}

uint16_t realmrun_stables_move_bonus(const realmrun_codepatch *cfg)
{
    if (cfg && realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F18))
        return REALMRUN_STABLES_MOVE_W3CP;
    return REALMRUN_STABLES_MOVE_VANILLA;
}

/* Default victory: last player standing. Returns the sole active player id
 * (>=1), or -1 while more than one (or none) remain. */
static int default_victory(const realmrun_game *g, void *user)
{
    (void)user;
    int alive = 0, who = -1;
    for (int s = 1; s < g->side_count; s++)
        if (g->sides[s].active) { alive++; who = s; }
    return alive == 1 ? who : -1;
}

int32_t realmrun_game_side_points(const realmrun_game *g, int side)
{
    if (!g) return 0;
    int32_t pts = 0;
    for (int i = 0; i < g->cities.count; i++)
        if (g->cities.cities[i].side == side)
            pts += (int32_t)g->cities.cities[i].income;
    return pts;
}

/* TURN_LIMIT ranking: most cities, then treasury, then the lowest side id.
 * realmrun-own tie-break order (original: (?) in S-M4-01d). */
static int turn_limit_leader(const realmrun_game *g)
{
    int best = -1;
    for (int s = 1; s < g->side_count; s++) {
        if (!g->sides[s].active) continue;
        if (best < 0) { best = s; continue; }
        int ca = realmrun_game_side_city_count(g, s);
        int cb = realmrun_game_side_city_count(g, best);
        if (ca != cb) { if (ca > cb) best = s; continue; }
        if (g->sides[s].treasury != g->sides[best].treasury &&
            g->sides[s].treasury > g->sides[best].treasury)
            best = s;
        /* full tie: keep the lower id (iteration order guarantees it) */
    }
    return best;
}

/* Built-in victory_cond evaluator (P1-VICTORY). `user` is &g->victory_cond
 * (NULL tolerated: falls back to the game's own copy). */
static int builtin_victory(const realmrun_game *g, void *user)
{
    const realmrun_victory_cond *c = user ? (const realmrun_victory_cond *)user
                                          : &g->victory_cond;
    switch (c->type) {
    case REALMRUN_VICTORY_TURN_LIMIT:
        if (c->turn_limit > 0 && g->turn > c->turn_limit)
            return turn_limit_leader(g);
        return -1;
    case REALMRUN_VICTORY_GOLD:
        if (c->gold_amount > 0)
            for (int s = 1; s < g->side_count; s++)
                if (g->sides[s].active && g->sides[s].treasury >= c->gold_amount)
                    return s;
        return -1;
    case REALMRUN_VICTORY_CITIES_PCT: {
        int live = 0;
        for (int i = 0; i < g->cities.count; i++)
            if (!g->cities.cities[i].razed) live++;
        if (c->cities_pct > 0 && live > 0) {
            int need = (int)(((long long)live * c->cities_pct + 99) / 100);
            for (int s = 1; s < g->side_count; s++)
                if (g->sides[s].active &&
                    realmrun_game_side_city_count(g, s) >= need)
                    return s;
        }
        return -1;
    }
    case REALMRUN_VICTORY_POINTS:
        if (c->points_amount > 0)
            for (int s = 1; s < g->side_count; s++)
                if (g->sides[s].active &&
                    realmrun_game_side_points(g, s) >= c->points_amount)
                    return s;
        return -1;
    case REALMRUN_VICTORY_LAST_SIDE:
    default:
        return default_victory(g, NULL);
    }
}

int realmrun_victory_builtin(const realmrun_game *g, void *user)
{
    return builtin_victory(g, user);
}

int realmrun_game_side_city_count(const realmrun_game *g, int side)
{
    if (!g) return 0;
    int n = 0;
    for (int i = 0; i < g->cities.count; i++)
        if (!g->cities.cities[i].razed && g->cities.cities[i].side == side) n++;
    return n;
}

int realmrun_game_side_stack_count(const realmrun_game *g, int side)
{
    if (!g) return 0;
    int n = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->side == side) n++;
    }
    return n;
}

/* Lowest-id active player, or -1. */
static int first_player(const realmrun_game *g)
{
    for (int s = 1; s < g->side_count; s++)
        if (g->sides[s].active) return s;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Init / free                                                          */
/* ------------------------------------------------------------------ */

static void game_place_mapped_armies(realmrun_game *g, const realmrun_scenario *scn,
                                     const int slot_to_gs[REALMRUN_SIDES_COUNT])
{
    size_t len = 0;
    const uint8_t *raw = realmrun_scenario_blob(scn, REALMRUN_SCN_ARMY_INI, &len);
    realmrun_ini_army_table armies;
    if (realmrun_ini_armies_parse(raw, len, &armies) != REALMRUN_OK) return;

    for (uint16_t i = 0; i < armies.count; i++) {
        realmrun_ini_army a;
        if (realmrun_ini_armies_get(&armies, i, &a) != REALMRUN_OK ||
            !realmrun_map_in_map(g->map, a.x, a.y))
            continue;
        int side = a.side == REALMRUN_SIDES_NEUTRAL_SLOT ? REALMRUN_SIDE_NEUTRAL :
                   a.side < REALMRUN_SIDES_COUNT ? slot_to_gs[a.side] : -1;
        if (side < 0 || a.chance == 0 ||
            (a.chance < 100 && realmrun_rng_uniform(&g->rng, 1, 100) > a.chance))
            continue;

        realmrun_unit_spec spec;
        realmrun_game_unit_spec(g, a.tag, 0, &spec);
        int index = g->lookup ? -1 : find_arm_index_for_tag(g, a.tag, 0);
        uint8_t kind = index >= 0 && (unsigned)index < REALMRUN_GAME_HERO_KIND_BASE
                           ? (uint8_t)index : 0;
        uint16_t move = spec.move_max ? spec.move_max : 12;
        realmrun_unit unit = {move, move, kind, 0, 0, 0, 0, 0};
        unsigned count = a.count ? a.count : 1;
        for (unsigned n = 0; n < count; n++) {
            if (spawn_unit_on_tile(&g->stacks, side, a.x, a.y,
                                   spec.move_type, unit, 0) < 0)
                break;
        }
    }
}

realmrun_err realmrun_game_init_mapped(
    realmrun_game *g, const realmrun_scenario *scn, const realmrun_game_config *cfg,
    const int slot_to_gs[REALMRUN_SIDES_COUNT])
{
    if (!g || !scn || !cfg) return REALMRUN_E_INVALID;

    const realmrun_map *map = realmrun_scenario_map(scn);
    const realmrun_placement_table *cities = realmrun_scenario_cities(scn);
    const realmrun_sides *sides = realmrun_scenario_sides(scn);
    if (!map || !cities || (!sides && !slot_to_gs)) return REALMRUN_E_INVALID;

    realmrun_city_table tbl;
    realmrun_err e = realmrun_city_table_build(&tbl, cities);
    if (e != REALMRUN_OK) return e;

    memset(g, 0, sizeof(*g));
    g->side_count = REALMRUN_GAME_MAX_SIDES;
    unsigned mapped = 0;
    if (slot_to_gs) {
        g->side_count = 1;
        for (int slot = 0; slot < REALMRUN_SIDES_COUNT; slot++) {
            int side = slot_to_gs[slot];
            if (side == -1) continue;
            if (side < 1 || side >= REALMRUN_GAME_MAX_SIDES || (mapped & (1u << side)))
                return REALMRUN_E_INVALID;
            mapped |= 1u << side;
            g->side_count++;
        }
        if (mapped != (1u << g->side_count) - 2u) return REALMRUN_E_INVALID;
        /* CITY.DAT uses 0 for neutral. CITY.INI uses raw scenario slots. */
        for (int i = 0; i < tbl.count; i++) {
            int slot = tbl.cities[i].side;
            tbl.cities[i].side = slot > 0 && slot < REALMRUN_SIDES_COUNT &&
                                 slot_to_gs[slot] > 0
                                     ? slot_to_gs[slot] : REALMRUN_SIDE_NEUTRAL;
        }
    }
    int any_player = 0;
    for (int s = 0; s < g->side_count; s++) {
        int active = s != REALMRUN_SIDE_NEUTRAL &&
                     (slot_to_gs || realmrun_sides_active(sides, s));
        g->sides[s].active = active;
        g->sides[s].treasury = active ? cfg->start_treasury : 0;
        g->sides[s].mana = active ? cfg->start_mana : 0;
        realmrun_quest_side_init(&g->quests[s]);
        if (active) any_player = 1;
    }
    if (!any_player) return REALMRUN_E_INVALID;

    e = realmrun_fog_init(&g->fog, g->side_count, map->width, map->height);
    if (e != REALMRUN_OK) { memset(g, 0, sizeof(*g)); return e; }
    g->spell_vis = calloc((size_t)g->side_count, g->fog.stride);
    if (!g->spell_vis) { realmrun_game_free(g); return REALMRUN_E_NOMEM; }

    g->cities = tbl;
    realmrun_stack_pool_init(&g->stacks);
    realmrun_rng_seed(&g->rng, cfg->seed);
    g->map = map;
    realmrun_move_cost_table tmct;
    if (cfg->terrain_len > 0) {
        if (!cfg->terrain_blob || cfg->terrain_len > REALMRUN_TERRAIN_SIZE ||
            !realmrun_move_cost_table_from_terrain(&tmct, cfg->terrain_blob, cfg->terrain_len)) {
            realmrun_game_free(g);
            return REALMRUN_E_INVALID;
        }
        memcpy(g->terrain_blob, cfg->terrain_blob, cfg->terrain_len);
        g->terrain_len = cfg->terrain_len;
    } else {
        size_t tlen = 0;
        const uint8_t *terrain = realmrun_scenario_blob(scn, REALMRUN_SCN_TERRAIN, &tlen);
        size_t len = tlen <= REALMRUN_TERRAIN_SIZE ? tlen : REALMRUN_TERRAIN_SIZE;
        if (terrain && len > 0 && realmrun_move_cost_table_from_terrain(&tmct, terrain, len)) {
            memcpy(g->terrain_blob, terrain, len);
            g->terrain_len = len;
        }
    }
    g->lookup = cfg->lookup;
    g->lookup_user = cfg->lookup_user;
    attach_sight(g, cfg);
    g->victory_cond = cfg->victory_cond;
    g->victory = cfg->victory ? cfg->victory : realmrun_victory_builtin;
    /* NULL user: builtin_victory falls back to the LIVE &g->victory_cond at
     * call time. A self-pointer stored here would dangle after the struct
     * copies games ride through (realmrun_session_init's `*s = tmp` commit),
     * silently reading a dead stack frame — the sanitizer build surfaced it
     * as the GOLD winner never resolving (P2-GUILOOP-SAN-RACE). Same pattern
     * as the savegame-load commit below. */
    g->victory_user = cfg->victory ? cfg->victory_user : NULL;
    g->codepatch = cfg->codepatch;
    g->upkeep = cfg->upkeep;
    g->upkeep_user = cfg->upkeep_user;
    g->sites = cfg->sites;
    g->site_count = cfg->site_count;
    g->rules = cfg->rules;
    g->arms = cfg->arms;
    g->arm_count = cfg->arm_count;
    g->her_records = cfg->her_records;
    g->her_count = cfg->her_count;
    g->itm_records = cfg->itm_records;
    g->itm_count = cfg->itm_count;
    g->combat_lookup = cfg->combat_lookup;
    g->combat_lookup_user = cfg->combat_lookup_user;
    g->strong_neutrals = cfg->strong_neutrals;
    g->neutral_strength = cfg->neutral_strength;
    g->neutral_strength_user = cfg->neutral_strength_user;
    g->heroes = cfg->heroes;
    g->hero_count = cfg->heroes ? cfg->hero_count : 0;
    g->hero_sides = cfg->hero_sides;
    g->hero_moves = cfg->hero_moves;
    g->hero_warding_bits = cfg->hero_warding_bits;
    g->ai_skill_min_weight = cfg->ai_skill_min_weight;
    g->spells = cfg->spells;
    g->spell_stems = cfg->spell_stems;
    g->spell_count = cfg->spells ? cfg->spell_count : 0;
    g->turn = 1;
    g->current = first_player(g);
    e = realmrun_scn_ini_apply_cities_mapped(g, scn, &g->rng, slot_to_gs,
                                            NULL, NULL, NULL);
    if (e != REALMRUN_OK) {
        realmrun_game_free(g);
        return e;
    }
    if (g->strong_neutrals)
        (void)realmrun_game_fill_strong_neutrals(g);
    if (slot_to_gs)
        game_place_mapped_armies(g, scn, slot_to_gs);
    return REALMRUN_OK;
}

realmrun_err realmrun_game_init(realmrun_game *g, const realmrun_scenario *scn,
                                const realmrun_game_config *cfg)
{
    return realmrun_game_init_mapped(g, scn, cfg, NULL);
}

int realmrun_game_fill_strong_neutrals(realmrun_game *g)
{
    if (!g || !g->strong_neutrals) return 0;
    int total_spawned = 0;
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (c->side != REALMRUN_SIDE_NEUTRAL || c->prod_count <= 0) continue;
        int target = realmrun_codepatch_strong_neutral_target(
            g->codepatch, (int)c->level, g->strong_neutrals);
        if (target <= 0) continue;

        neutral_slot_ctx nctx = {g, c};
        realmrun_codepatch_strength_fn sfn =
            g->neutral_strength ? g->neutral_strength : default_neutral_slot_strength;
        void *suser =
            g->neutral_strength ? g->neutral_strength_user : (void *)&nctx;

        int producible[REALMRUN_CITY_PROD_SLOTS];
        realmrun_unit_spec specs[REALMRUN_CITY_PROD_SLOTS] = {0};
        int np = 0;
        for (int p = 0; p < c->prod_count && p < REALMRUN_CITY_PROD_SLOTS; p++) {
            realmrun_game_unit_spec(g, c->prod[p], p, &specs[p]);
            if (specs[p].move_type != REALMRUN_MOVE_NAVAL) producible[np++] = p;
        }
        if (np == 0) continue;
        int slots[REALMRUN_STACK_MAX_UNITS];
        size_t n = realmrun_codepatch_strong_neutral_fill(
            g->codepatch, (int)c->level, g->strong_neutrals,
            producible, (size_t)np,
            sfn, suser, &g->rng, slots, REALMRUN_STACK_MAX_UNITS);
        for (size_t k = 0; k < n; k++) {
            int slot = slots[k];
            if (slot < 0 || slot >= REALMRUN_CITY_PROD_SLOTS) continue;
            realmrun_unit_spec spec = specs[slot];

            uint16_t move_bonus = 0;
            realmrun_city_prod_bonus(c->level, g->codepatch, &move_bonus, NULL);
            uint16_t mv = (uint16_t)(spec.move_max + move_bonus);
            uint8_t kind = resolve_unit_kind_for_city_slot(g, c, slot);
            realmrun_unit u = {mv, mv, kind, 0, 0, 0, 0, 0};
            if (spawn_unit_on_tile(&g->stacks, REALMRUN_SIDE_NEUTRAL,
                                   c->x, c->y, spec.move_type, u, 0) >= 0) {
                total_spawned++;
            }
        }
    }
    return total_spawned;
}

void realmrun_game_free(realmrun_game *g)
{
    if (!g) return;
    free(g->spell_vis);
    free(g->legacy_vis);
    realmrun_fog_free(&g->fog);
    memset(g, 0, sizeof(*g));
}

/* ------------------------------------------------------------------ */
/* Turn loop                                                            */
/* ------------------------------------------------------------------ */

static int find_live_hero_stack(const realmrun_game *g, int side, size_t hero_idx)
{
    if (hero_idx >= 256u - REALMRUN_GAME_HERO_KIND_BASE) return -1;

    uint8_t kind = (uint8_t)(REALMRUN_GAME_HERO_KIND_BASE + hero_idx);
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (!s || s->side != side) continue;
        for (int u = 0; u < s->count; u++) {
	    if (s->units[u].kind == kind) return i;
        }
    }
    return -1;
}

static void compact_vector_queue(realmrun_game *g)
{
    if (!g) return;
    int w = 0;
    for (int q = 0; q < REALMRUN_VECTOR_QUEUE_MAX; q++) {
        if (!g->vector_queue[q].active) continue;
        if (w != q) g->vector_queue[w] = g->vector_queue[q];
        w++;
    }
    while (w < REALMRUN_VECTOR_QUEUE_MAX) {
        memset(&g->vector_queue[w], 0, sizeof(g->vector_queue[w]));
        w++;
    }
}

static void clear_side_vector_queue(realmrun_game *g, int side)
{
    if (!g || side < 1 || side >= g->side_count) return;
    for (int q = 0; q < REALMRUN_VECTOR_QUEUE_MAX; q++) {
        if (g->vector_queue[q].active && g->vector_queue[q].side == (uint8_t)side)
	    memset(&g->vector_queue[q], 0, sizeof(g->vector_queue[q]));
    }
    compact_vector_queue(g);
}

static int city_index_at_tile(const realmrun_game *g, unsigned x, unsigned y);
static int foreign_stack_at(const realmrun_game *g, int side, unsigned x, unsigned y);
static int visible_foreign_stack_at(const realmrun_game *g, int side, unsigned x, unsigned y);
static uint8_t game_stack_valid_mask(int count)
{
    if (count <= 0) return 0u;
    if (count >= REALMRUN_STACK_MAX_UNITS) return 0xFFu;
    return (uint8_t)((1u << count) - 1u);
}

static int hero_pool_has_innate_flight(const realmrun_hero *heroes, size_t hero_count,
                                       const realmrun_codepatch *cp, uint8_t kind)
{
    if (!heroes || kind < REALMRUN_GAME_HERO_KIND_BASE) return 0;
    size_t hidx = (size_t)(kind - REALMRUN_GAME_HERO_KIND_BASE);
    if (hidx >= hero_count) return 0;
    const realmrun_hero *h = &heroes[hidx];
    /* Hero overland flight comes from class skills or equipped items; stack-wide
       overland flight uses REALMRUN_ENCH_FLY, and combat group flight applies in
       build_combat_stack. */
    for (int k = 0; k < REALMRUN_ITEM_SLOTS; k++) {
        const realmrun_item *item = &h->items.slots[k];
        if (!item->occupied) continue;
        realmrun_effect_slot islots[REALMRUN_ITM_EFFECT_SLOTS];
        size_t ni = realmrun_item_active_effects(item, islots, REALMRUN_ITM_EFFECT_SLOTS);
        if (ni > REALMRUN_ITM_EFFECT_SLOTS) ni = REALMRUN_ITM_EFFECT_SLOTS;
        for (size_t i = 0; i < ni; i++)
            if (islots[i].effect_code == REALMRUN_EFFECT_PERSONAL_FLIGHT ||
                islots[i].effect_code == REALMRUN_EFFECT_GROUP_FLIGHT)
                return 1;
    }
    if (h->has_class) {
        realmrun_effect_slot slots[REALMRUN_HERO_LEVELS];
        size_t n = realmrun_hero_active_effects(h, cp, slots, REALMRUN_HERO_LEVELS);
        if (n > REALMRUN_HERO_LEVELS) n = REALMRUN_HERO_LEVELS;
        for (size_t i = 0; i < n; i++)
            if (slots[i].effect_code == REALMRUN_EFFECT_PERSONAL_FLIGHT ||
                slots[i].effect_code == REALMRUN_EFFECT_GROUP_FLIGHT)
                return 1;
    }
    return 0;
}

static int resolve_game_unit_move_type(const realmrun_game *g,
                                       const realmrun_stack *s, int i,
                                       realmrun_move_type *out_mt)
{
    if (!s || !out_mt || i < 0 || i >= REALMRUN_STACK_MAX_UNITS) return 0;
    uint8_t k = s->units[i].kind;
    /* Live hero pool data overrides cached move types for both flight gain and loss. */
    if (k >= REALMRUN_GAME_HERO_KIND_BASE && g && g->heroes) {
        size_t hidx = (size_t)(k - REALMRUN_GAME_HERO_KIND_BASE);
        if (hidx < g->hero_count) {
            *out_mt = hero_pool_has_innate_flight(g->heroes, g->hero_count,
                                                  g->codepatch, k)
                ? REALMRUN_MOVE_FLYING : REALMRUN_MOVE_LAND;
            return 1;
        }
    }
    if ((s->unit_move_types_valid & (uint8_t)(1u << i)) != 0u) {
        if (s->unit_move_types[i] >= REALMRUN_MOVE_TYPE_COUNT) return 0;
        *out_mt = (realmrun_move_type)s->unit_move_types[i];
        return 1;
    }
    if (k >= REALMRUN_GAME_HERO_KIND_BASE) {
        if (s->move_type == REALMRUN_MOVE_NAVAL) {
            *out_mt = REALMRUN_MOVE_LAND;
            return 1;
        }
    } else if (g && !g->lookup && g->arms && (size_t)k < g->arm_count) {
        realmrun_unit_spec sp;
        realmrun_unit_spec_from_arm(&g->arms[k], g->codepatch, &sp);
        if (s->move_type == REALMRUN_MOVE_NAVAL) {
            *out_mt = sp.move_type;
            return 1;
        }
        *out_mt = (sp.move_type == REALMRUN_MOVE_NAVAL) ? REALMRUN_MOVE_LAND : sp.move_type;
        return 1;
    }
    if (s->move_type == REALMRUN_MOVE_NAVAL)
        return 0;
    if (s->move_type == REALMRUN_MOVE_FLYING && (s->ench_mask & REALMRUN_ENCH_FLY) != 0u) {
        *out_mt = REALMRUN_MOVE_LAND;
        return 1;
    }
    *out_mt = (s->move_type >= REALMRUN_MOVE_LAND && s->move_type < REALMRUN_MOVE_TYPE_COUNT)
        ? (realmrun_move_type)s->move_type : REALMRUN_MOVE_LAND;
    return 1;
}

static int relocate_stranded(realmrun_game *g, int stack_idx);
static uint16_t game_move_cost(const realmrun_game *g, const realmrun_move_cost_table *t, int slot0,
    realmrun_move_type mt, unsigned x, unsigned y);
static uint16_t game_move_cost_with_city(const realmrun_game *g, const realmrun_move_cost_table *t, int slot0,
    realmrun_move_type mt, unsigned x, unsigned y, int ci);

static int init_move_costs(const realmrun_game *g, realmrun_move_cost_table *mct)
{
    if (g && g->terrain_len > 0 && realmrun_move_cost_table_from_terrain(mct, g->terrain_blob, g->terrain_len)) return 1;
    realmrun_move_cost_table_neutral(mct);
    return 0;
}

static int game_tile_passable(const realmrun_game *g, const realmrun_move_cost_table *t,
                              int slot0, realmrun_move_type mt, unsigned x, unsigned y)
{
    uint16_t cost = game_move_cost(g, t, slot0, mt, x, y);
    return cost != REALMRUN_COST_IMPASSABLE && (mt != REALMRUN_MOVE_NAVAL || cost != 0u);
}

static int city_record_at_tile(const realmrun_game *g, unsigned x, unsigned y)
{
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (x >= c->x && x <= c->x + 1u && y >= c->y && y <= c->y + 1u) return i;
    }
    return -1;
}

static int friendly_stack_on_tile(const realmrun_game *g, int side, unsigned x, unsigned y)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *es = realmrun_stack_at_const(&g->stacks, i);
        if (es && es->count > 0 && es->side == side && es->x == x && es->y == y) return 1;
    }
    return 0;
}

static int tile_allows_move(const realmrun_game *g, const realmrun_move_cost_table *t, int slot0, int side, unsigned x,
    unsigned y, int mt, int visible_only)
{
    int tci = city_index_at_tile(g, x, y);
    int own_city = (tci >= 0 && g->cities.cities[tci].side == side);
    int vis = !visible_only || !g->fog.bits || realmrun_fog_visible(&g->fog, side, x, y);
    int neutral_ally = (tci >= 0 && g->cities.cities[tci].side == REALMRUN_SIDE_NEUTRAL &&
        friendly_stack_on_tile(g, side, x, y));
    int city_ok = own_city || neutral_ally;
    if ((visible_only ? visible_foreign_stack_at(g, side, x, y)
                      : foreign_stack_at(g, side, x, y)) >= 0 || (tci >= 0 && !city_ok && vis))
        return 0;
    if (own_city && mt != REALMRUN_MOVE_NAVAL) return 1;
    if (tci >= 0 && (city_ok || vis) && mt == REALMRUN_MOVE_NAVAL && !slot0) return 0;
    if (visible_only && !vis && !city_ok) {
        /* Intentional fog-privacy contract: on a fogged g->cities footprint, ignore c->razed
         * (ci = any_ci >= 0) so live-vs-razed state cannot leak via free E_INVALID vs paid
         * fizzle (matching fogged enemy cities in test_spell.c); static non-city map ruins
         * (any_ci < 0) still apply underlying terrain cost identically under fog. */
        int any_ci = city_record_at_tile(g, x, y);
        uint16_t c = game_move_cost_with_city(g, t, slot0, (realmrun_move_type)mt, x, y, any_ci);
        return c != REALMRUN_COST_IMPASSABLE && (mt != REALMRUN_MOVE_NAVAL || c != 0u);
    }
    return game_tile_passable(g, t, slot0, (realmrun_move_type)mt, x, y);
}

static int city_has_naval_water(const realmrun_game *g, const realmrun_move_cost_table *t,
                                int slot0, int side, const realmrun_city *c)
{
    (void)side;
    if (!g || !g->map || !t || !c || c->razed) return 0;
    unsigned y0 = c->y > 0u ? c->y - 1u : 0u;
    unsigned x0 = c->x > 0u ? c->x - 1u : 0u;
    for (unsigned ty = y0; ty <= c->y + 2u && ty < g->map->height; ty++) {
        for (unsigned tx = x0; tx <= c->x + 2u && tx < g->map->width; tx++) {
            if (city_index_at_tile(g, tx, ty) >= 0) continue;
            if (game_tile_passable(g, t, slot0, REALMRUN_MOVE_NAVAL, tx, ty)) return 1;
        }
    }
    return 0;
}

static int friendly_naval_tile_blocked(const realmrun_stack_pool *pool, int side,
                                       unsigned x, unsigned y, int incoming_nk,
                                       int add_count, int except_idx)
{
    if (incoming_nk < 0 || add_count <= 0 || add_count > REALMRUN_STACK_MAX_UNITS) return 1;
    int total = add_count;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        if (i == except_idx) continue;
        const realmrun_stack *es = realmrun_stack_at_const(pool, i);
        if (!es || es->count <= 0 || es->side != side || es->x != x || es->y != y) continue;
        if (es->move_type != REALMRUN_MOVE_NAVAL) return 1;
        int ek = realmrun_stack_naval_kind(es);
        if (ek != 1 || incoming_nk != 1) return 1;
        if (es->count > REALMRUN_STACK_MAX_UNITS - total) return 1;
        total += es->count;
    }
    return 0;
}

static int has_friendly_naval_at(const realmrun_stack_pool *pool, int side,
                                 unsigned x, unsigned y, int except_idx)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        if (i == except_idx) continue;
        const realmrun_stack *es = realmrun_stack_at_const(pool, i);
        if (es && es->count > 0 && es->side == side && es->x == x && es->y == y &&
            es->move_type == REALMRUN_MOVE_NAVAL)
            return 1;
    }
    return 0;
}

static int deliver_vector(realmrun_game *g, int side, const realmrun_city *c, const realmrun_vector_transit *vt)
{
    if (!g || !c || !vt || c->razed || c->side != side) return -1;
    realmrun_unit du = {vt->move_max, vt->move_max, vt->kind, vt->hits_bonus, vt->blessed ? 1u : 0u, vt->medal_rank > 4u ? 4u : vt->medal_rank,
			vt->strength_delta, vt->hits_delta};
    realmrun_move_cost_table mct;
    int use_slot0 = init_move_costs(g, &mct);
    if (vt->move_type == REALMRUN_MOVE_NAVAL && (!g->map || !use_slot0)) return -1;
    /* Vector delivery checks true occupancy (visible_only = 0 or foreign_stack_at)
     * to uphold single ownership per tile. Skip blocked tiles and retry next turn. */
    if (vt->move_type != REALMRUN_MOVE_NAVAL) {
        for (unsigned ty = c->y; ty <= c->y + 1u; ty++) {
            if (ty > UINT16_MAX || (g->map && ty >= g->map->height)) continue;
            for (unsigned tx = c->x; tx <= c->x + 1u; tx++) {
                if (tx > UINT16_MAX || (g->map && tx >= g->map->width)) continue;
                if (g->map ? !tile_allows_move(g, &mct, use_slot0, side, tx, ty, vt->move_type, 0)
                           : foreign_stack_at(g, side, tx, ty) >= 0)
                    continue;
                if (has_friendly_naval_at(&g->stacks, side, tx, ty, -1)) continue;
                int sidx = spawn_unit_on_tile(&g->stacks, side, tx, ty, (int)vt->move_type, du, 0);
                if (sidx >= 0) return sidx;
            }
        }
    }
    if (vt->move_type == REALMRUN_MOVE_NAVAL && g->map) {
        unsigned y0 = c->y > 0u ? c->y - 1u : 0u;
        unsigned x0 = c->x > 0u ? c->x - 1u : 0u;
        for (unsigned ty = y0; ty <= c->y + 2u && ty < g->map->height; ty++) {
	    if (ty > UINT16_MAX) continue;
	    for (unsigned tx = x0; tx <= c->x + 2u && tx < g->map->width; tx++) {
		if (tx > UINT16_MAX) continue;
		if (city_index_at_tile(g, tx, ty) >= 0) continue;
		if (!tile_allows_move(g, &mct, use_slot0, side, tx, ty, REALMRUN_MOVE_NAVAL, 0))
		    continue;
		if (friendly_naval_tile_blocked(&g->stacks, side, tx, ty, 1, 1, -1)) continue;
		int sidx = spawn_unit_on_tile(&g->stacks, side, tx, ty, REALMRUN_MOVE_NAVAL, du, 0);
		if (sidx >= 0) return sidx;
	    }
        }
    }
    return -1;
}

void realmrun_game_begin_turn(realmrun_game *g)
{
    if (!g || g->current < 0 || g->current >= g->side_count) return;
    int side = g->current;
    realmrun_side_state *st = &g->sides[side];
    const realmrun_codepatch *cp = g->codepatch;
    int64_t tr = st->treasury;

    /* Income over this side's cities (F-13: scaled by city level). */
    int city_count = 0;
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (c->razed || c->side != side) continue;
        city_count++;
        tr += realmrun_city_income_scaled(c, cp);
    }

    if (g->arms != NULL || g->her_records != NULL || g->spells != NULL) {
        st->mana = sat_add_i32(st->mana, city_count, 0);
        if (g->heroes && g->hero_count > 0) {
	    for (size_t h = 0; h < g->hero_count; h++) {
		if ((g->hero_sides ? g->hero_sides[h] : 1) == side && g->heroes[h].has_class && find_live_hero_stack(g, side, h) >= 0 &&
		    (g->heroes[h].spell_count > 0 || g->heroes[h].starting_ap >= 4))
		    st->mana = sat_add_i32(st->mana, 2, 0);
	    }
        }
    }

    /* Upkeep on the armies the side already holds at turn start -- before this
     * turn's production delivers (F-14: +1/16 of the base per city owned).
     * Manual-stated garrison rule: a stack on its OWN city tile pays 1/3 of
     * its per-army upkeep sum (the thirds fold into base_upkeep before F-14
     * scaling, so the discount composes with the fix). */
    int32_t base_upkeep = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (!s || s->side != side) continue;
        int32_t stack_upkeep = 0;
        for (int u = 0; u < s->count; u++)
            stack_upkeep += (int32_t)realmrun_upkeep_for_kind(g, s->units[u].kind);
        if (stack_garrisoned_on_own_city(g, s, side))
            stack_upkeep = realmrun_upkeep_garrison_third(stack_upkeep);
        base_upkeep += stack_upkeep;
    }
    tr -= realmrun_game_upkeep_scaled(base_upkeep, city_count, cp);

    /* Special-site income (F-18). */
    for (int i = 0; i < g->site_count; i++) {
        if (g->sites[i].side == side)
	    tr += realmrun_site_income(g->sites[i].type, cp);
    }

    /* Hero active-effect income (12-wire2: W3CP F-06 `spells` level
     * amplification on learned `.HER` `REALMRUN_EFFECT_INCOME` slots). */
    if (g->heroes && g->hero_count > 0) {
        for (size_t h = 0; h < g->hero_count; h++) {
            int hside = g->hero_sides ? g->hero_sides[h] : 1;
            if (hside != side || !g->heroes[h].has_class) continue;
            realmrun_effect_slot effs[REALMRUN_HERO_LEVELS];
            size_t neff = realmrun_hero_active_effects(
                &g->heroes[h], cp, effs, REALMRUN_HERO_LEVELS);
            if (neff > REALMRUN_HERO_LEVELS) neff = REALMRUN_HERO_LEVELS;
            for (size_t e = 0; e < neff; e++) {
                if (effs[e].effect_code == REALMRUN_EFFECT_INCOME)
		    tr += (int32_t)effs[e].param1;
            }
        }
    }

    if (tr < 0) tr = 0;
    if (tr > INT32_MAX) tr = INT32_MAX;
    st->treasury = (int32_t)tr;

    for (int q = 0; q < REALMRUN_VECTOR_QUEUE_MAX; q++) {
        realmrun_vector_transit *vt = &g->vector_queue[q];
        if (!vt->active) continue;
        if (vt->side < 1 || vt->side >= g->side_count || !g->sides[vt->side].active) {
	    memset(vt, 0, sizeof(*vt));
	    continue;
        }
        if (vt->side != (uint8_t)side) continue;
        if (vt->turns_left > 1u) {
	    vt->turns_left--;
	    continue;
        }

        int has_own_city = 0;
        for (int i = 0; i < g->cities.count; i++) {
	    const realmrun_city *c = &g->cities.cities[i];
	    if (!c->razed && c->side == side) {
		has_own_city = 1;
		break;
	    }
        }
        if (!has_own_city) {
	    memset(vt, 0, sizeof(*vt));
	    continue;
        }
        const realmrun_city *dst = realmrun_city_at_const(&g->cities, vt->dst_city);
        int dst_valid = dst && !dst->razed && dst->side == side;
        int sidx = dst_valid ? deliver_vector(g, side, dst, vt) : -1;
        /* Only divert to source/other owned cities if destination was lost/razed
         * or remained blocked past REALMRUN_VECTOR_RETRY_MAX retries. */
        if (sidx < 0 && (!dst_valid || vt->retry_turns >= REALMRUN_VECTOR_RETRY_MAX)) {
            if (vt->src_city != vt->dst_city) {
                sidx = deliver_vector(g, side, realmrun_city_at_const(&g->cities, vt->src_city), vt);
            }
            for (int i = 0; i < g->cities.count && sidx < 0; i++) {
                if (i == vt->dst_city || i == vt->src_city) continue;
                sidx = deliver_vector(g, side, &g->cities.cities[i], vt);
            }
        }
        if (sidx < 0) {
	    if (vt->retry_turns >= REALMRUN_VECTOR_RETRY_MAX) {
		memset(vt, 0, sizeof(*vt));
	    } else {
		vt->retry_turns++;
		vt->turns_left = 1u;
	    }
	    continue;
        }
        realmrun_stack *dst_st = realmrun_stack_at(&g->stacks, sidx);
        realmrun_game_recompute_stack_move_type(g, dst_st);
        if (dst_st && g->fog.bits)
	    realmrun_fog_reveal(&g->fog, side, dst_st->x, dst_st->y, realmrun_game_stack_sight(g, dst_st));
        memset(vt, 0, sizeof(*vt));
    }
    compact_vector_queue(g);

    realmrun_move_cost_table pmct;
    int have_trn = g->map && init_move_costs(g, &pmct);
    /* Production over this side's cities (F-13: level move bonus on delivery). */
    unsigned prod_start = g->cities.count > 0
        ? ((g->turn > 0 ? (unsigned)(g->turn - 1) : 0u) % (unsigned)g->cities.count)
        : 0u;
    for (int step = 0; step < g->cities.count; step++) {
        int i = (int)(((unsigned)step + prod_start) % (unsigned)g->cities.count);
        realmrun_city *c = &g->cities.cities[i];
        if (c->razed || c->side != side) continue;

        if (!realmrun_city_tick(c)) continue; /* not ready to deliver */
        int prod_slot = c->selected;
        if (prod_slot < 0 || prod_slot >= c->prod_count || prod_slot >= REALMRUN_CITY_PROD_SLOTS)
            continue;
        game_arm_lookup_ctx lctx;
        realmrun_unit_lookup eff_lookup = NULL;
        void *eff_user = NULL;
        resolve_game_lookup(g, prod_slot, &lctx, &eff_lookup, &eff_user);
        realmrun_unit_spec spec;
        realmrun_game_unit_spec(g, c->prod[prod_slot], prod_slot, &spec);
        if (st->treasury < (int32_t)spec.gold_cost) continue; /* hold, retry next turn */
        /* P1-CITY-OPS vectoring: deliver on the routed destination city's tile
         * when its route is still valid (same owner), else the home tile. */
        const realmrun_city *vdest = realmrun_city_at_const(&g->cities, c->vector_to);
        if (vdest && (c->vector_to == i || vdest->razed || vdest->side != side)) vdest = NULL;
        /* When terrain metadata is attached (have_trn), naval production and
         * vectoring enforce adjacent navigable water at source and destination
         * ports (falling back to home port c if vdest is inland). Without
         * terrain metadata (!have_trn), no water mask exists to distinguish
         * ports from inland tiles, so queued naval transit is skipped and
         * naval production preserves pre-v14 immediate city-footprint delivery
         * on vdest ? vdest : c (test_naval_production_without_terrain). */
        if (spec.move_type == REALMRUN_MOVE_NAVAL && have_trn) {
            if (!city_has_naval_water(g, &pmct, have_trn, side, c)) continue;
            if (vdest && !city_has_naval_water(g, &pmct, have_trn, side, vdest)) vdest = NULL;
        }
        int can_queue = vdest && (g->arms || g->her_records) &&
                        (spec.move_type != REALMRUN_MOVE_NAVAL || have_trn);
        if (can_queue || spec.move_type == REALMRUN_MOVE_NAVAL) {
	    uint16_t move_bonus, hits_bonus;
	    realmrun_city_prod_bonus(c->level, cp, &move_bonus, &hits_bonus);
	    uint32_t raw_moves = (uint32_t)spec.move_max + (uint32_t)move_bonus;
	    uint16_t moves = raw_moves > UINT16_MAX ? UINT16_MAX : (uint16_t)raw_moves;
	    uint8_t hb = hits_bonus > UINT8_MAX ? UINT8_MAX : (uint8_t)hits_bonus;
	    uint8_t kind = resolve_unit_kind_for_city_slot(g, c, prod_slot);
	    if (can_queue) {
		realmrun_unit vu = {moves, moves, kind, hb, 0, 0, 0, 0};
		if (realmrun_game_enqueue_vector(g, i, c->vector_to, vu, spec.move_type, 2u) != REALMRUN_OK) continue;
	    } else if (have_trn) {
		realmrun_vector_transit lv = {.kind = kind, .move_type = REALMRUN_MOVE_NAVAL, .move_max = moves, .hits_bonus = hb};
		int sidx = deliver_vector(g, side, vdest ? vdest : c, &lv);
		if (sidx < 0) continue;
		realmrun_stack *spst = realmrun_stack_at(&g->stacks, sidx);
		realmrun_game_recompute_stack_move_type(g, spst);
	    } else {
		/* Without a validated terrain blob (!have_trn), no water mask exists;
		 * preserve pre-v14 immediate city-footprint delivery on target_c
		 * (vdest if routed, else c) without mixing native ships into non-naval
		 * or embarked passenger stacks. */
		const realmrun_city *target_c = vdest ? vdest : c;
		realmrun_unit nu = {moves, moves, kind, hb, 0, 0, 0, 0};
		int sidx = -1;
		/* Production uses true occupancy (foreign_stack_at) to keep opposing
		 * stacks on separate tiles. Skip blocked tiles and retry next turn. */
		for (unsigned tile = 0; tile < 4u && sidx < 0; tile++) {
		    unsigned sx = target_c->x + (tile & 1u), sy = target_c->y + (tile >> 1);
		    if (sx > UINT16_MAX || sy > UINT16_MAX ||
		        (g->map && (sx >= g->map->width || sy >= g->map->height)) ||
		        foreign_stack_at(g, side, sx, sy) >= 0) continue;
		    if (friendly_naval_tile_blocked(&g->stacks, side, sx, sy, 1, 1, -1)) continue;
		    sidx = spawn_unit_on_tile(&g->stacks, side, sx, sy, REALMRUN_MOVE_NAVAL, nu, 0);
		}
		if (sidx < 0) continue;
		realmrun_stack *spst = realmrun_stack_at(&g->stacks, sidx);
		realmrun_game_recompute_stack_move_type(g, spst);
	    }
	    st->treasury -= (int32_t)spec.gold_cost;
	    realmrun_city_restart_timed(c, eff_lookup, eff_user, cp);
	    apply_side_production_bonus(g, c);
	    continue;
        }
        const realmrun_city *target_c = vdest ? vdest : c;
        int idx = -1;
        /* Production checks true occupancy (visible_only = 0 or foreign_stack_at)
         * to keep opposing stacks on separate tiles. Skip blocked tiles and retry next turn. */
        for (unsigned tile = 0; tile < 4u; tile++) {
            unsigned sx = target_c->x + (tile & 1u), sy = target_c->y + (tile >> 1);
            if (sx > UINT16_MAX || sy > UINT16_MAX ||
                (g->map ? (sx >= g->map->width || sy >= g->map->height ||
                           !tile_allows_move(g, &pmct, have_trn, side, sx, sy, spec.move_type, 0))
                        : foreign_stack_at(g, side, sx, sy) >= 0)) continue;
            if (has_friendly_naval_at(&g->stacks, side, sx, sy, -1)) continue;
            if (!vdest && tile == 0) {
                idx = realmrun_city_spawn_boosted(c, &g->stacks, eff_lookup, eff_user, cp);
            } else {
                realmrun_city target_tile = *target_c;
                target_tile.x = (uint16_t)sx;
                target_tile.y = (uint16_t)sy;
                idx = realmrun_city_spawn_vectored(c, &target_tile, &g->stacks, eff_lookup, eff_user, cp);
            }
            if (idx >= 0) break;
        }
        if (idx < 0) continue;
        realmrun_stack *spawned = realmrun_stack_at(&g->stacks, idx);
        if (spawned && spawned->count > 0 && spawned->count <= REALMRUN_STACK_MAX_UNITS) {
            int last = spawned->count - 1;
            spawned->units[last].kind =
                resolve_unit_kind_for_city_slot(g, c, prod_slot);
            spawned->unit_move_types[last] = (uint8_t)spec.move_type;
            spawned->unit_move_types_valid |= (uint8_t)(1u << last);
            realmrun_game_recompute_stack_move_type(g, spawned);
        }
        st->treasury -= (int32_t)spec.gold_cost;
        realmrun_city_restart_timed(c, eff_lookup, eff_user, cp); /* F-20 min prod time */
        apply_side_production_bonus(g, c); /* P2-CAMPAIGN-REWARD-APPLY */
    }

    /* Refresh move points for every stack this side owns. */
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
        if (s && s->side == side) {
            realmrun_stack_refresh(s);
            /* P2-CAMPAIGN-REWARD-APPLY: refill up to the bonus-inclusive
             * allowance (editor +2), not the bare per-unit move_max. */
	    for (int u = 0; u < s->count; u++) {
		s->units[u].move_points = effective_unit_moves(g, side, s->units[u].move_max, s->ench_mask);
	    }
        }
    }

    st->applied_move_bonus = st->unit_bonus.move;
    clear_side_spell_vis(g, side);
    realmrun_game_refresh_side_fog(g, side);
}

/* Eliminate players holding no cities and no stacks. */
static void update_elimination(realmrun_game *g)
{
    for (int s = 1; s < g->side_count; s++) {
        if (!g->sides[s].active) continue;
        if (realmrun_game_side_city_count(g, s) == 0 &&
            realmrun_game_side_stack_count(g, s) == 0) {
            g->sides[s].active = 0;
            clear_side_spell_vis(g, s);
            uint8_t was_ally[REALMRUN_GAME_MAX_SIDES] = {0};
            if (g->fog.ally_matrix && s < g->fog.side_count) {
                size_t ns = (size_t)g->fog.side_count;
                memset(g->fog.ally_matrix + (size_t)s * ns, 0, ns);
                for (int k = 0; k < g->fog.side_count; k++) {
                    size_t off = (size_t)k * ns + (size_t)s;
                    if (k >= 1 && k < REALMRUN_GAME_MAX_SIDES && g->fog.ally_matrix[off])
                        was_ally[k] = 1u;
                    g->fog.ally_matrix[off] = 0u;
                }
                g->fog.gen++;
            }
            realmrun_fog_begin_turn(&g->fog, s);
            for (int k = 1; k < g->side_count && k < REALMRUN_GAME_MAX_SIDES; k++) {
                if (was_ally[k] && g->sides[k].active) {
                    realmrun_game_refresh_side_fog(g, k);
                }
            }
            clear_side_vector_queue(g, s);
        }
    }
}

int realmrun_game_winner(const realmrun_game *g)
{
    if (!g || !g->victory) return -1;
    return g->victory(g, g->victory_user);
}

int realmrun_game_end_turn(realmrun_game *g)
{
    if (!g) return -1;
    update_elimination(g);

    int winner = realmrun_game_winner(g);
    if (winner >= 0) {
        if (g->current < 1 || g->current >= g->side_count ||
            !g->sides[g->current].active) {
            if (winner >= 1 && winner < g->side_count && g->sides[winner].active)
                g->current = winner;
            else
                g->current = first_player(g);
        }
        return winner;
    }

    /* Advance to the next active player (ids 1..7), wrapping the round. */
    int players = g->side_count - 1; /* ids 1..side_count-1 */
    int cur_idx = g->current - 1;    /* 0-based over the player ids */
    int next = -1;
    for (int step = 1; step <= players; step++) {
        int idx = (cur_idx + step) % players;
        if (g->sides[idx + 1].active) { next = idx + 1; break; }
    }
    if (next < 0) { g->current = -1; return -1; } /* no player left */
    if (next <= g->current) g->turn++;            /* wrapped past the top */
    g->current = next;
    return -1;
}

int realmrun_game_advance(realmrun_game *g)
{
    int w = realmrun_game_end_turn(g);
    if (w < 0 && g && g->current >= 0) realmrun_game_begin_turn(g);
    return w;
}

/* W3CP F-08 feed ("Warlords III Code Patch by trixy"): journal one conquest
 * before the ownership transfer so the Victory view can state the previous
 * owner. Shared by realmrun_game_capture_city and the P1-CITY-OPS
 * disposition variant. */
static void journal_conquest(realmrun_game *g, int city_index,
                             const realmrun_city *c, int new_side)
{
    realmrun_conquest *slot = &g->conquests[g->conquest_head];
    memset(slot, 0, sizeof(*slot));
    slot->seq        = ++g->conquest_seq;
    slot->city_index = city_index;
    slot->prev_owner = c->side;
    slot->new_owner  = new_side;
    slot->level      = c->level;
    slot->turn       = g->turn;
    slot->by_side    = g->current;
    g->conquest_head = (g->conquest_head + 1) % REALMRUN_GAME_CONQUESTS_MAX;
}

static void refresh_city_ownership_fog(realmrun_game *g, int old_side, int new_side, unsigned cx, unsigned cy, int razed)
{
    if (!g || !g->fog.bits) return;
    unsigned cr = realmrun_game_city_sight(g);
    if (old_side >= 1 && old_side < g->side_count && old_side != new_side)
        refresh_fog_square(g, old_side, cx, cy, cr);
    if (!razed && new_side >= 1 && new_side < g->side_count && g->sides[new_side].active)
        realmrun_fog_reveal(&g->fog, new_side, cx, cy, cr);
}

/* Live city and razing evacuation uses adjacent tiles (test_capture_evacuation_fog).
 * Load-time migration uses lossless relocate_stack_on_load. */
static void relocate_city_stacks(realmrun_game *g, const realmrun_city *area)
{
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *rs = realmrun_stack_at_const(&g->stacks, si);
        if (!rs || !rs->count || !city_contains_tile(area, rs->x, rs->y)) continue;
        int side = rs->side;
        unsigned x = rs->x, y = rs->y, sight = realmrun_game_stack_sight(g, rs);
        (void)relocate_stranded(g, si);
        rs = realmrun_stack_at_const(&g->stacks, si);
        if (g->fog.bits && (!rs || rs->x != x || rs->y != y || realmrun_game_stack_sight(g, rs) != sight))
            move_stack_fog(g, side, x, y, sight, rs);
    }
}

realmrun_err realmrun_game_capture_city(realmrun_game *g, int city_index, int new_side)
{
    if (!g) return REALMRUN_E_INVALID;
    if (new_side < 0 || new_side >= g->side_count || new_side >= REALMRUN_GAME_MAX_SIDES ||
        (new_side > 0 && !g->sides[new_side].active))
        return REALMRUN_E_INVALID;
    realmrun_city *c = realmrun_city_at(&g->cities, city_index);
    if (!c || c->razed) return REALMRUN_E_INVALID;
    journal_conquest(g, city_index, c, new_side);
    int old_side = c->side;
    const realmrun_city before = *c;
    realmrun_city_capture(c, new_side);
    if (old_side != new_side) {
        relocate_city_stacks(g, &before);
        refresh_city_ownership_fog(g, old_side, new_side, c->x, c->y, 0);
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_game_capture_city_disposition(realmrun_game *g, int city_index,
                                                    int new_side,
                                                    realmrun_capture_disposition disp,
                                                    int32_t *out_windfall)
{
    if (out_windfall) *out_windfall = 0;
    if (!g) return REALMRUN_E_INVALID;
    if (new_side < 0 || new_side >= g->side_count || new_side >= REALMRUN_GAME_MAX_SIDES ||
        (new_side > 0 && !g->sides[new_side].active))
        return REALMRUN_E_INVALID;
    if (disp != REALMRUN_CAPTURE_OCCUPY &&
        disp != REALMRUN_CAPTURE_PILLAGE &&
        disp != REALMRUN_CAPTURE_SACK &&
        disp != REALMRUN_CAPTURE_RAZE)
        return REALMRUN_E_INVALID;
    realmrun_city *c = realmrun_city_at(&g->cities, city_index);
    if (!c || c->razed) return REALMRUN_E_INVALID;
    if (new_side == c->side) return REALMRUN_E_INVALID; /* no ownership change:
                                                            no conquest, no sack */

    int old_side = c->side;
    int32_t gold = 0;
    const realmrun_city before = *c;
    if (disp == REALMRUN_CAPTURE_PILLAGE) {
        realmrun_city_pillage(c);
        journal_conquest(g, city_index, c, new_side);
        realmrun_city_capture(c, new_side);
    } else if (disp == REALMRUN_CAPTURE_SACK) {
        realmrun_city_sack(c, &gold);
        journal_conquest(g, city_index, c, new_side);
        realmrun_city_capture(c, new_side);
    } else if (disp == REALMRUN_CAPTURE_RAZE) {
        realmrun_city_sack(c, &gold);
        journal_conquest(g, city_index, c, new_side);
        realmrun_city_raze(c);
        for (int i = 0; i < g->cities.count; i++) {
            if (g->cities.cities[i].vector_to == city_index)
                g->cities.cities[i].vector_to = -1;
        }
    } else {
        journal_conquest(g, city_index, c, new_side);
        realmrun_city_capture(c, new_side);
    }
    relocate_city_stacks(g, &before);
    refresh_city_ownership_fog(g, old_side, new_side, c->x, c->y, disp == REALMRUN_CAPTURE_RAZE);

    /* Saturate instead of overflowing a treasury already near INT32_MAX;
     * out_windfall reports what was actually credited. */
    if (gold > 0 && new_side >= 1 && new_side < g->side_count) {
        int64_t t = (int64_t)g->sides[new_side].treasury + gold;
        if (t > INT32_MAX) t = INT32_MAX;
        int32_t credited = (int32_t)t - g->sides[new_side].treasury;
        g->sides[new_side].treasury = (int32_t)t;
        gold = credited;
    } else if (gold > 0) {
        gold = 0; /* invalid side: nothing is credited */
    }
    if (out_windfall) *out_windfall = gold;
    return REALMRUN_OK;
}

int realmrun_game_last_conquest(const realmrun_game *g, realmrun_conquest *out)
{
    if (!g || !out || g->conquest_seq < 1)
        return 0;
    int last = (g->conquest_head + REALMRUN_GAME_CONQUESTS_MAX - 1) %
               REALMRUN_GAME_CONQUESTS_MAX;
    *out = g->conquests[last];
    return 1;
}

realmrun_err realmrun_game_select_production(realmrun_game *g, int city_index, int slot)
{
    if (!g) return REALMRUN_E_INVALID;
    realmrun_city *c = realmrun_city_at(&g->cities, city_index);
    if (!c) return REALMRUN_E_INVALID;
    game_arm_lookup_ctx lctx;
    realmrun_unit_lookup eff_lookup = NULL;
    void *eff_user = NULL;
    resolve_game_lookup(g, slot, &lctx, &eff_lookup, &eff_user);
    realmrun_err e = realmrun_city_select_cfg(c, slot, eff_lookup, eff_user,
                                              g->codepatch);
    /* P2-CAMPAIGN-REWARD-APPLY: the owning side's banked production bonus
     * (editor -1) shortens the freshly loaded build timer. */
    if (e == REALMRUN_OK && slot >= 0) apply_side_production_bonus(g, c);
    return e;
}

/* P1-CITY-OPS: the [BUILDING] upgrade gold for the next tier, from the
 * attached .rul when the key loaded OK, else the documented invented
 * fallback (game.h REALMRUN_GAME_UPGRADE_COST_FALLBACK). Rule values are
 * clamped to a sane non-negative band before the int32_t narrowing (a
 * negative or absurd .rul integer must never mint gold or overflow the
 * treasury subtraction). */
#define REALMRUN_GAME_UPGRADE_COST_MAX 100000000L
static int32_t city_upgrade_cost(const realmrun_game *g, const realmrun_city *c)
{
    long raw = -1;
    if (g->rules && c->level == 1 &&
        g->rules->building.buildlevel2.status == REALMRUN_RULE_OK)
        raw = g->rules->building.buildlevel2.v.integer;
    else if (g->rules && c->level == 2 &&
             g->rules->building.buildlevel3.status == REALMRUN_RULE_OK)
        raw = g->rules->building.buildlevel3.v.integer;
    if (raw < 0 || raw > REALMRUN_GAME_UPGRADE_COST_MAX)
        return REALMRUN_GAME_UPGRADE_COST_FALLBACK;
    return (int32_t)raw;
}

realmrun_err realmrun_game_upgrade_city(realmrun_game *g, int city_index)
{
    if (!g) return REALMRUN_E_INVALID;
    realmrun_city *c = realmrun_city_at(&g->cities, city_index);
    if (!c || c->razed || g->current < 1 || g->current >= g->side_count ||
        c->side != g->current || !g->sides[g->current].active)
        return REALMRUN_E_INVALID;
    if (c->level < 1 || c->level >= 3) return REALMRUN_E_INVALID;

    int32_t cost = city_upgrade_cost(g, c);
    if (g->sides[c->side].treasury < cost) return REALMRUN_E_INVALID;
    g->sides[c->side].treasury -= cost;
    realmrun_city_upgrade(c);
    return REALMRUN_OK;
}

realmrun_err realmrun_game_buy_prod_slot(realmrun_game *g, int city_index,
                                         const char *army_tag)
{
    if (!g) return REALMRUN_E_INVALID;
    realmrun_city *c = realmrun_city_at(&g->cities, city_index);
    if (!c || c->razed || g->current < 1 || g->current >= g->side_count ||
        c->side != g->current || !g->sides[g->current].active)
        return REALMRUN_E_INVALID;
    if (g->sides[c->side].treasury < REALMRUN_GAME_PROD_SLOT_COST)
        return REALMRUN_E_INVALID;
    realmrun_err e = realmrun_city_buy_prod_slot(c, army_tag);
    if (e != REALMRUN_OK) return e; /* rejected: nothing charged */
    g->sides[c->side].treasury -= REALMRUN_GAME_PROD_SLOT_COST;
    return REALMRUN_OK;
}

realmrun_err realmrun_game_set_vector(realmrun_game *g, int city_index, int dest_index)
{
    if (!g) return REALMRUN_E_INVALID;
    realmrun_city *c = realmrun_city_at(&g->cities, city_index);
    if (!c || c->razed || g->current < 1 || g->current >= g->side_count ||
        c->side != g->current || !g->sides[g->current].active)
        return REALMRUN_E_INVALID;
    if (dest_index >= 0) {
        const realmrun_city *d = realmrun_city_at_const(&g->cities, dest_index);
        if (dest_index == city_index || !d || d->razed || d->side != c->side) return REALMRUN_E_INVALID;
    }
    return realmrun_city_set_vector(&g->cities, city_index, dest_index);
}

realmrun_err realmrun_game_rebuild_city(realmrun_game *g, int city_index, int side)
{
    if (!g || side < 1 || side >= g->side_count || side != g->current || !g->sides[side].active)
        return REALMRUN_E_INVALID;
    realmrun_city *c = realmrun_city_at(&g->cities, city_index);
    if (!c || !c->razed || g->sides[side].treasury < REALMRUN_GAME_REBUILD_COST)
        return REALMRUN_E_INVALID;

    int has_friendly = 0, has_vis_blocker = 0, has_hidden_blocker = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->count > 0 && s->x >= c->x && s->x <= c->x + 1u && s->y >= c->y && s->y <= c->y + 1u) {
            if (s->side != side) {
                int allied = realmrun_game_sides_allied(g, side, s->side);
                if (realmrun_game_stack_visible_to(g, s, side, allied))
                    has_vis_blocker = 1;
                else
                    has_hidden_blocker = 1;
            } else if (s->move_type == REALMRUN_MOVE_NAVAL) {
                has_vis_blocker = 1;
            } else {
                has_friendly = 1;
            }
        }
    }
    if (!has_friendly || has_vis_blocker) return REALMRUN_E_INVALID;
    /* Intentional paid-fizzle contract (matching cast_spell_rng and embark/debark):
     * unseen foreign stacks on fogged footprint tiles cannot be probed for free,
     * nor rebuilt over; spend the rebuild cost and leave the ruin razed. */
    if (has_hidden_blocker) {
        g->sides[side].treasury -= REALMRUN_GAME_REBUILD_COST;
        return REALMRUN_OK;
    }

    const char *fallback = "Light Inf";
    for (size_t i = 0; g->arms && i < g->arm_count; i++) {
        realmrun_unit_spec sp;
        realmrun_unit_spec_from_arm(&g->arms[i], g->codepatch, &sp);
        if (sp.move_type == REALMRUN_MOVE_NAVAL) continue;
        const char *cand = g->arms[i].id[0] ? g->arms[i].id : g->arms[i].name;
        if (cand[0] && strlen(cand) < REALMRUN_CITY_TAG_MAX) {
	    fallback = cand;
	    break;
        }
    }
    realmrun_err e = realmrun_city_rebuild(c, side, fallback);
    if (e != REALMRUN_OK) return e;
    g->sides[side].treasury -= REALMRUN_GAME_REBUILD_COST;
    realmrun_fog_reveal(&g->fog, side, c->x, c->y, realmrun_game_city_sight(g));
    return REALMRUN_OK;
}

realmrun_err realmrun_game_upgrade_walls(realmrun_game *g, int city_index)
{
    if (!g) return REALMRUN_E_INVALID;
    realmrun_city *c = realmrun_city_at(&g->cities, city_index);
    if (!c || c->razed || g->current < 1 || g->current >= g->side_count ||
        c->side != g->current || !g->sides[g->current].active || c->defence == 255u)
        return REALMRUN_E_INVALID;
    if (g->sides[c->side].treasury < REALMRUN_GAME_WALL_UPGRADE_COST)
        return REALMRUN_E_INVALID;

    g->sides[c->side].treasury -= REALMRUN_GAME_WALL_UPGRADE_COST;
    realmrun_city_upgrade_walls(c);
    return REALMRUN_OK;
}

static int8_t clamp_unit_delta(int d)
{
    if (d < REALMRUN_GAME_UNIT_DELTA_FLOOR) d = REALMRUN_GAME_UNIT_DELTA_FLOOR;
    return d > 0 ? 0 : (int8_t)d;
}

static int vector_side_cap(const realmrun_game *g)
{
    int n = 0;
    for (int s = 1; s < g->side_count; s++)
        if (g->sides[s].active) n++;
    int cap = REALMRUN_VECTOR_QUEUE_MAX / (n > 0 ? n : 1);
    return cap > 0 ? cap : 1;
}

/* Low-level transit-queue primitive used by realmrun_game_begin_turn and
 * exercised directly by test_save_vector_queue and test_vector_transit.
 * It accepts caller-supplied (u, turns) for distinct, unrazed src_city and
 * dst_city with the same active player owner. The caller handles g->current,
 * production timers, and gold deduction. Queued naval transit requires terrain
 * metadata and navigable adjacent water at both ports. With no lookup override,
 * the queued move type must match the unit's g->arms record when available. */
realmrun_err realmrun_game_enqueue_vector(realmrun_game *g, int src_city, int dst_city,
    realmrun_unit u, int move_type, uint8_t turns)
{
    if (!g || src_city == dst_city || u.kind >= REALMRUN_GAME_HERO_KIND_BASE ||
        move_type < 0 || move_type >= REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_E_INVALID;
    const realmrun_city *src = realmrun_city_at_const(&g->cities, src_city);
    const realmrun_city *dst = realmrun_city_at_const(&g->cities, dst_city);
    if (!src || !dst || src->razed || dst->razed || src->side < 1 || src->side >= g->side_count || src->side != dst->side ||
        !g->sides[src->side].active)
        return REALMRUN_E_INVALID;
    /* Intentional port-to-port rule (game.h, test_save_vector_queue): queued naval transit always requires terrain metadata and navigable adjacent water at both source and destination ports. */
    if (move_type == REALMRUN_MOVE_NAVAL) {
        realmrun_move_cost_table mct;
        if (!g->map || !init_move_costs(g, &mct) ||
            !city_has_naval_water(g, &mct, 1, src->side, src) ||
            !city_has_naval_water(g, &mct, 1, src->side, dst))
            return REALMRUN_E_INVALID;
    }
    if (!g->lookup && g->arms && u.kind < REALMRUN_GAME_HERO_KIND_BASE && (size_t)u.kind < g->arm_count) {
        realmrun_unit_spec sp;
        realmrun_unit_spec_from_arm(&g->arms[u.kind], g->codepatch, &sp);
        if (move_type != (int)sp.move_type)
	    return REALMRUN_E_INVALID;
    }

    compact_vector_queue(g);
    int remaining = vector_side_cap(g);
    for (int k = 0; k < REALMRUN_VECTOR_QUEUE_MAX; k++)
        if (g->vector_queue[k].active && g->vector_queue[k].side == (uint8_t)src->side && --remaining == 0)
	    return REALMRUN_E_OVERRUN;
    for (int k = 0; k < REALMRUN_VECTOR_QUEUE_MAX; k++) {
        realmrun_vector_transit *vt = &g->vector_queue[k];
        if (vt->active) continue;
        *vt = (realmrun_vector_transit){
	    .active = 1, .side = (uint8_t)src->side, .kind = u.kind, .hits_bonus = u.hits_bonus, .move_type = (uint8_t)move_type,
	    .turns_left = turns ? turns : 1u, .move_max = u.move_max, .src_city = (uint16_t)src_city, .dst_city = (uint16_t)dst_city,
	    .blessed = u.blessed ? 1u : 0u, .medal_rank = u.medal_rank > 4u ? 4u : u.medal_rank, .strength_delta = clamp_unit_delta(u.strength_delta),
	    .hits_delta = clamp_unit_delta(u.hits_delta), };
        return REALMRUN_OK;
    }
    return REALMRUN_E_OVERRUN;
}

realmrun_err realmrun_game_sage_reveal(realmrun_game *g, int side,
                                       unsigned x, unsigned y,
                                       unsigned *out_radius)
{
    if (out_radius) *out_radius = 0u;
    if (!g || !g->map) return REALMRUN_E_INVALID;
    if (side < 1 || side >= g->side_count) return REALMRUN_E_INVALID;
    if (x >= g->map->width || y >= g->map->height) return REALMRUN_E_INVALID;

    unsigned rad = realmrun_ruin_sage_radius(g->rules, g->codepatch);
    if (rad > 0u) {
        realmrun_fog_reveal(&g->fog, side, x, y, rad);
        mark_side_spell_vis(g, side, x, y, rad);
    }
    if (out_radius) *out_radius = rad;
    return REALMRUN_OK;
}

int realmrun_game_spawn_reward_allies(realmrun_game *g, int side,
                                      unsigned x, unsigned y,
                                      int difficulty, int reward_col,
                                      int unit_point_cost)
{
    if (!g || !g->map) return -1;
    if (side < 0 || side >= g->side_count) return -1;
    if (x >= g->map->width || y >= g->map->height) return -1;
    if (unit_point_cost <= 0) return -1;
    if (realmrun_codepatch_reward_points(g->codepatch, difficulty, reward_col) < 0) return -1;

    int count = realmrun_ruin_allies_for_budget(
        g->codepatch, difficulty, reward_col, unit_point_cost);
    if (count > REALMRUN_STACK_MAX_UNITS)
        count = REALMRUN_STACK_MAX_UNITS;
    /* Internal ruin-resolution helper at the searching hero's tile (not a player fog probe). */
    if (count <= 0 || foreign_stack_at(g, side, x, y) >= 0 ||
        has_friendly_naval_at(&g->stacks, side, x, y, -1))
        return 0;
    int cidx = city_index_at_tile(g, x, y);
    int neutral_ally = (cidx >= 0 && g->cities.cities[cidx].side == REALMRUN_SIDE_NEUTRAL &&
        friendly_stack_on_tile(g, side, x, y));
    if (cidx >= 0 && g->cities.cities[cidx].side != side && !neutral_ally) return 0;

    realmrun_move_cost_table mct;
    int use_slot0 = init_move_costs(g, &mct);
    int in_city = (cidx >= 0 && g->cities.cities[cidx].side == side);

    int spawned = 0;
    uint8_t ally_kind = 0;
    int ally_mt = REALMRUN_MOVE_LAND;
    uint16_t ally_move = REALMRUN_PROD_MOVE;
    if (g->arms && g->arm_count > 0) {
        size_t limit = g->arm_count < REALMRUN_GAME_HERO_KIND_BASE
	    ? g->arm_count : REALMRUN_GAME_HERO_KIND_BASE;
        int found = 0;
        for (int pass = 0; pass < 2 && !found; pass++) {
	    for (size_t a = 0; a < limit; a++) {
		realmrun_unit_spec sp;
		realmrun_unit_spec_from_arm(&g->arms[a], g->codepatch, &sp);
		if ((pass == 0 ? sp.move_type == REALMRUN_MOVE_LAND
			       : sp.move_type != REALMRUN_MOVE_NAVAL) && (in_city || game_move_cost(g, &mct, use_slot0, sp.move_type, x, y) != REALMRUN_COST_IMPASSABLE)) {
		    ally_kind = (uint8_t)a;
		    ally_mt = (int)sp.move_type;
		    ally_move = sp.move_max > 0 ? sp.move_max : REALMRUN_PROD_MOVE;
		    found = 1;
		    break;
		}
	    }
        }
        if (!found) return 0;
    } else if (!in_city && game_move_cost(g, &mct, use_slot0, REALMRUN_MOVE_LAND, x, y) == REALMRUN_COST_IMPASSABLE) {
        return 0;
    }
    for (int k = 0; k < count; k++) {
        realmrun_unit u = {ally_move, ally_move, ally_kind, 0, 0, 0, 0, 0};
        int sidx = spawn_unit_on_tile(&g->stacks, side, x, y, ally_mt, u, 0);
        if (sidx >= 0) {
	    realmrun_stack *st = realmrun_stack_at(&g->stacks, sidx);
	    if (st && st->count > 0) {
		st->units[st->count - 1].move_points = effective_unit_moves(g, side, ally_move, st->ench_mask);
		realmrun_game_recompute_stack_move_type(g, st);
		if (g->fog.bits)
		    realmrun_fog_reveal(&g->fog, side, st->x, st->y, realmrun_game_stack_sight(g, st));
		spawned++;
	    }
        }
    }
    return spawned;
}

/* ------------------------------------------------------------------ */
/* Quests + Hero active effects & spell casting (12-wire2: W3CP         */
/* "Warlords III Code Patch by trixy" F-05, F-06, F-15, F-16, F-17)     */
/* ------------------------------------------------------------------ */

int realmrun_game_unit_hero_id(const realmrun_game *g, uint8_t kind)
{
    if (!g || !g->heroes || g->hero_count == 0) return -1;
    if (kind < REALMRUN_GAME_HERO_KIND_BASE) return -1;
    size_t hidx = (size_t)(kind - REALMRUN_GAME_HERO_KIND_BASE);
    if (hidx >= g->hero_count) return -1;
    return (int)hidx;
}

realmrun_quest *realmrun_game_quest_at(realmrun_game *g, int side, int slot)
{
    if (!g || side < 1 || side >= g->side_count) return NULL;
    return realmrun_quest_at(&g->quests[side], slot);
}

const realmrun_quest *realmrun_game_quest_at_const(const realmrun_game *g,
                                                   int side, int slot)
{
    if (!g || side < 1 || side >= g->side_count) return NULL;
    return realmrun_quest_at_const(&g->quests[side], slot);
}

static int valid_quest_hero_for_side(const realmrun_game *g, int side,
                                     int hero_id)
{
    if (!g || hero_id < 0) return 0;
    if (g->heroes && g->hero_count > 0) {
        if ((size_t)hero_id >= g->hero_count) return 0;
        int hside = g->hero_sides ? g->hero_sides[hero_id] : 1;
        if (hside != side) return 0;
    }
    return 1;
}

realmrun_quest_take_result
realmrun_game_quest_take(realmrun_game *g, int side, realmrun_quest_type type,
                         realmrun_quest_difficulty difficulty, int hero_id,
                         int *out_slot)
{
    if (out_slot) *out_slot = -1;
    if (!g || side < 1 || side >= g->side_count || !g->sides[side].active)
        return REALMRUN_QUEST_TAKE_INVALID;
    if (!valid_quest_hero_for_side(g, side, hero_id))
        return REALMRUN_QUEST_TAKE_INVALID;
    if (g->rules && !realmrun_quest_enabled(g->rules, difficulty))
        return REALMRUN_QUEST_TAKE_BLOCKED;
    return realmrun_quest_take(&g->quests[side], type, difficulty, hero_id,
                               g->turn, g->codepatch, out_slot);
}

realmrun_err realmrun_game_quest_cancel(realmrun_game *g, int side, int slot,
                                        int *out_penalty_turns)
{
    if (out_penalty_turns) *out_penalty_turns = 0;
    if (!g || side < 1 || side >= g->side_count) return REALMRUN_E_INVALID;
    const realmrun_quest *q = realmrun_quest_at_const(&g->quests[side], slot);
    if (!q || !q->active) return REALMRUN_E_INVALID;
    int vanilla_pen = realmrun_quest_cancel_penalty_turns(q->difficulty);
    int pen = (g->codepatch &&
               realmrun_codepatch_enabled(g->codepatch, REALMRUN_CODEPATCH_F15))
                  ? 1
                  : vanilla_pen;
    realmrun_err err = realmrun_quest_cancel(&g->quests[side], slot, g->turn,
                                             g->codepatch);
    if (err == REALMRUN_OK && out_penalty_turns)
        *out_penalty_turns = pen;
    return err;
}

realmrun_err realmrun_game_quest_advance(realmrun_game *g, int side, int slot,
                                         int active_hero_id)
{
    if (!g || side < 1 || side >= g->side_count || !g->sides[side].active)
        return REALMRUN_E_INVALID;
    if (!valid_quest_hero_for_side(g, side, active_hero_id))
        return REALMRUN_E_INVALID;
    return realmrun_quest_advance(&g->quests[side], slot, active_hero_id,
                                  g->codepatch);
}

realmrun_err realmrun_game_quest_complete(realmrun_game *g, int side, int slot,
                                          int active_hero_id,
                                          realmrun_quest_reward *out_reward)
{
    if (out_reward) memset(out_reward, 0, sizeof(*out_reward));
    if (!g || side < 1 || side >= g->side_count || !g->sides[side].active)
        return REALMRUN_E_INVALID;
    if (!valid_quest_hero_for_side(g, side, active_hero_id))
        return REALMRUN_E_INVALID;
    const realmrun_quest *q = realmrun_quest_at_const(&g->quests[side], slot);
    if (!q || !q->active) return REALMRUN_E_INVALID;
    realmrun_quest_difficulty diff = q->difficulty;

    realmrun_quest_reward rew;
    memset(&rew, 0, sizeof(rew));
    realmrun_err err = realmrun_quest_complete(
        &g->quests[side], slot, active_hero_id, g->codepatch, &g->rng, &rew);
    if (err != REALMRUN_OK) return err;

    if (rew.type == REALMRUN_QUEST_TYPE_GOLD && rew.amount > 0)
        g->sides[side].treasury = sat_add_i32(g->sides[side].treasury, (int64_t)rew.amount, 0);

    if (g->rules && g->heroes && g->hero_count > 0) {
        long xp = realmrun_quest_xp(g->rules, diff);
        if (xp > 0 && realmrun_hero_gain_xp(&g->heroes[active_hero_id], xp) > 0) {
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
                if (!s || s->side != side) continue;
                int has_hero = 0;
                for (int u = 0; u < s->count; u++) {
                    if (realmrun_game_unit_hero_id(g, s->units[u].kind) == active_hero_id) {
                        has_hero = 1;
                        break;
                    }
                }
                if (!has_hero) continue;
                uint8_t old_mt = s->move_type;
                unsigned old_x = s->x, old_y = s->y;
                unsigned old_sight = realmrun_game_stack_sight(g, s);
                realmrun_game_recompute_stack_move_type(g, s);
                if (s->move_type != old_mt)
                    (void)relocate_stranded(g, i);
                const realmrun_stack *after = realmrun_stack_at_const(&g->stacks, i);
                if (g->fog.bits && (!after || after->x != old_x || after->y != old_y ||
                                    realmrun_game_stack_sight(g, after) != old_sight))
                    move_stack_fog(g, side, old_x, old_y, old_sight, after);
            }
        }
    }

    if (out_reward) *out_reward = rew;
    return REALMRUN_OK;
}

realmrun_err realmrun_game_quest_fail(realmrun_game *g, int side, int slot)
{
    if (!g || side < 1 || side >= g->side_count) return REALMRUN_E_INVALID;
    return realmrun_quest_fail(&g->quests[side], slot);
}

int realmrun_game_quest_hero_died(realmrun_game *g, int side, int dead_hero_id)
{
    if (!g || side < 1 || side >= g->side_count) return 0;
    return realmrun_quest_hero_died(&g->quests[side], dead_hero_id,
                                    g->codepatch);
}

int realmrun_game_quest_reward_dice(const realmrun_game *g,
                                    realmrun_quest_type type,
                                    realmrun_quest_difficulty difficulty,
                                    long *out_n, long *out_m, long *out_k)
{
    return realmrun_quest_reward_dice(type, difficulty,
                                      g ? g->codepatch : NULL,
                                      out_n, out_m, out_k);
}

size_t realmrun_game_hero_active_effects(const realmrun_game *g, int hero_id,
                                         realmrun_effect_slot *out_slots,
                                         size_t cap)
{
    if (!g || !g->heroes || hero_id < 0 || (size_t)hero_id >= g->hero_count)
        return 0;
    return realmrun_hero_active_effects(&g->heroes[hero_id], g->codepatch,
                                        out_slots, cap);
}

realmrun_err realmrun_game_rescale_active_effects(const realmrun_game *g,
                                                  realmrun_effect_slot *slots,
                                                  size_t count,
                                                  int old_level, int new_level)
{
    if (!slots && count > 0) return REALMRUN_E_INVALID;
    const realmrun_codepatch *cp = g ? g->codepatch : NULL;
    for (size_t i = 0; i < count; i++) {
        realmrun_err err = realmrun_spell_rescale_active_slot(
            cp, &slots[i], old_level, new_level);
        if (err != REALMRUN_OK) return err;
    }
    return REALMRUN_OK;
}

/* Chebyshev tile distance between (ax, ay) and (bx, by) (the fog/sight
 * metric, fog.h). */
static unsigned tile_chebyshev_dist(unsigned ax, unsigned ay,
                                    unsigned bx, unsigned by)
{
    unsigned dx = ax > bx ? ax - bx : bx - ax;
    unsigned dy = ay > by ? ay - by : by - ay;
    return dx > dy ? dx : dy;
}

static int game_live_stack_at_tile(const realmrun_game *g, unsigned x, unsigned y, int except_idx);
static realmrun_err merge_stack_tail(realmrun_game *g, const realmrun_move_cost_table *t,
    int slot0, int dst, int src, int take, int update_src_fog);

static int map_in_i(const realmrun_map *m, int x, int y)
{
    if (x < 0 || y < 0 || x > UINT16_MAX || y > UINT16_MAX) return 0;
    return !m || ((unsigned)x < m->width && (unsigned)y < m->height);
}

static int evacuation_city_allowed(const realmrun_city *c, int side, int ship)
{
    if (ship) return 0;
    return c->side == side || (c->side == REALMRUN_SIDE_NEUTRAL && !c->razed);
}

static int find_open_adj_tile(const realmrun_game *g, const realmrun_move_cost_table *mct,
    int slot0, const realmrun_stack *s, int si, realmrun_move_type mt, unsigned *ox, unsigned *oy)
{
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
	    if (dx == 0 && dy == 0) continue;
	    int ix = (int)s->x + dx, iy = (int)s->y + dy;
	    if (!map_in_i(g->map, ix, iy)) continue;
	    unsigned rx = (unsigned)ix, ry = (unsigned)iy;
	    if (game_live_stack_at_tile(g, rx, ry, si) >= 0) continue;
	    int ci = city_index_at_tile(g, rx, ry);
	    if (ci >= 0 && !evacuation_city_allowed(&g->cities.cities[ci], s->side, mt == REALMRUN_MOVE_NAVAL)) continue;
	    int own_city = ci >= 0 && g->cities.cities[ci].side == s->side;
	    if (g->map && (!own_city || mt == REALMRUN_MOVE_NAVAL) &&
	        !game_tile_passable(g, mct, slot0, mt, rx, ry)) continue;
            *ox = rx;
            *oy = ry;
	    return 1;
        }
    }
    return 0;
}

static void move_unit_slot(const realmrun_game *g, realmrun_stack *s, int from, int to)
{
    if (from == to) return;
    for (int i = 0; i < s->count; i++) {
        realmrun_move_type umt = REALMRUN_MOVE_LAND;
        (void)resolve_game_unit_move_type(g, s, i, &umt);
        s->unit_move_types[i] = (uint8_t)umt;
    }
    s->unit_move_types_valid = game_stack_valid_mask(s->count);
    realmrun_unit unit = s->units[from];
    uint8_t mt = s->unit_move_types[from];
    uint8_t spent = (uint8_t)((s->spent_zero_cap >> from) & 1u);
    int step = from < to ? 1 : -1;
    for (int i = from; i != to; i += step) {
        s->units[i] = s->units[i + step];
        s->unit_move_types[i] = s->unit_move_types[i + step];
        uint8_t shifted = (uint8_t)((s->spent_zero_cap >> (i + step)) & 1u);
        s->spent_zero_cap = (uint8_t)((s->spent_zero_cap & ~(1u << i)) | (shifted << i));
    }
    s->units[to] = unit;
    s->unit_move_types[to] = mt;
    s->spent_zero_cap = (uint8_t)((s->spent_zero_cap & ~(1u << to)) | (spent << to));
}

static int evacuate_stack_from_tile(realmrun_game *g, int si, const realmrun_move_cost_table *mct, int s0, int leave)
{
    if (!g || !mct) return 0;
    realmrun_stack *s = realmrun_stack_at(&g->stacks, si);
    if (!s || s->count <= 0) return 0;
    int sside = s->side, ret = 0;
    unsigned orig_x = s->x, orig_y = s->y;
    unsigned orig_s = g->fog.bits ? realmrun_game_stack_sight(g, s) : 0u, max_s = orig_s;
    int ship = (s->move_type == REALMRUN_MOVE_NAVAL);
    int stay = (!leave && !ship &&
        (!g->map || game_tile_passable(g, mct, s0, REALMRUN_MOVE_FLYING, s->x, s->y)));

    unsigned ox, oy;
    if (find_open_adj_tile(g, mct, s0, s, si, (realmrun_move_type)s->move_type, &ox, &oy)) {
        realmrun_stack_set_pos(s, ox, oy);
        return 0;
    }

    int fn = 0;
    if (!ship) {
        for (int u = 0; u < s->count; u++) {
	    realmrun_move_type umt;
	    if (!resolve_game_unit_move_type(g, s, u, &umt) || umt != REALMRUN_MOVE_FLYING) continue;
	    move_unit_slot(g, s, u, fn++);
        }
    }

    for (int phase = 0; phase < (stay || ship ? 1 : 2); phase++) {
    if (phase == 1) {
        realmrun_game_recompute_stack_move_type(g, s);
        if (find_open_adj_tile(g, mct, s0, s, si, (realmrun_move_type)s->move_type, &ox, &oy)) {
            realmrun_stack_set_pos(s, ox, oy);
            goto done;
        }
    }
    for (int pass = 0; pass < 2; pass++)
    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        if (dx == 0 && dy == 0) continue;
        int ix = (int)s->x + dx, iy = (int)s->y + dy;
        if (!map_in_i(g->map, ix, iy)) continue;
        unsigned rx = (unsigned)ix, ry = (unsigned)iy;
        int ci = city_index_at_tile(g, rx, ry);
        if (ci >= 0 && !evacuation_city_allowed(&g->cities.cities[ci], s->side, ship)) continue;
        if (foreign_stack_at(g, s->side, rx, ry) >= 0) continue;

        for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
	    if (j == si) continue;
	    realmrun_stack *os = realmrun_stack_at(&g->stacks, j);
	    if (!os || os->side != s->side || os->x != rx || os->y != ry ||
		os->count >= REALMRUN_STACK_MAX_UNITS || (os->move_type == REALMRUN_MOVE_NAVAL) != ship) continue;
	    if (pass == 0 && (os->ench_mask & REALMRUN_ENCH_DEBUFF_MASK) != 0u) continue;

	    int cap = REALMRUN_STACK_MAX_UNITS - os->count;
	    int out = (phase == 0 && !ship) ? (s->count - fn) : s->count;
	    if (out <= 0) { if (stay) goto done; continue; }
	    int max = cap < out ? cap : out, ok = 0;
	    for (int n = max; n >= 1; n--) {
		if (merge_stack_tail(g, mct, s0, j, si, n, 0) == REALMRUN_OK) {
		    if (g->fog.bits) {
			const realmrun_stack *cur = realmrun_stack_at_const(&g->stacks, si);
			if (cur && cur->count > 0) {
			    unsigned cs = realmrun_game_stack_sight(g, cur);
			    if (cs > max_s) max_s = cs;
			}
		    }
		    ok = 1;
		    break;
		}
	    }
	    if (!ok && phase == 1 && !ship) {
		for (int n = 0; n < cap && os->count < REALMRUN_STACK_MAX_UNITS; n++) {
		    s = realmrun_stack_at(&g->stacks, si);
		    if (!s || s->count <= 0) break;
		    int fi = -1;
		    for (int u = s->count - 1; u >= 0; u--) {
			realmrun_move_type umt;
			if (resolve_game_unit_move_type(g, s, u, &umt) && umt == REALMRUN_MOVE_FLYING) { fi = u; break; }
		    }
		    if (fi < 0) break;
		    realmrun_stack saved = *s;
		    move_unit_slot(g, s, fi, s->count - 1);
		    if (merge_stack_tail(g, mct, s0, j, si, 1, 0) == REALMRUN_OK) {
			if (g->fog.bits) {
			    const realmrun_stack *cur = realmrun_stack_at_const(&g->stacks, si);
			    if (cur && cur->count > 0) {
				unsigned cs = realmrun_game_stack_sight(g, cur);
				if (cs > max_s) max_s = cs;
			    }
			}
			ok = 1;
		    } else {
			*s = saved;
			break;
		    }
		}
	    }
	    if (ok) {
		s = realmrun_stack_at(&g->stacks, si);
		if (!s || s->count <= 0) goto done;
		if (!leave && (!g->map || game_tile_passable(g, mct, s0, (realmrun_move_type)s->move_type, s->x, s->y))) goto done;
	    }
        }
    }
    }

    realmrun_game_recompute_stack_move_type(g, s);
    if (!leave && (!g->map || game_tile_passable(g, mct, s0, (realmrun_move_type)s->move_type, s->x, s->y))) goto done;
    if (find_open_adj_tile(g, mct, s0, s, si, (realmrun_move_type)s->move_type, &ox, &oy)) {
        realmrun_stack_set_pos(s, ox, oy);
        goto done;
    }
    int fly = stay;
    unsigned fx = s->x, fy = s->y;
    if (!fly && !ship) {
        int has = 0;
        for (int u = 0; u < s->count; u++) {
	    realmrun_move_type umt;
	    if (resolve_game_unit_move_type(g, s, u, &umt) && umt == REALMRUN_MOVE_FLYING) { has = 1; break; }
        }
        fly = has && find_open_adj_tile(g, mct, s0, s, si, REALMRUN_MOVE_FLYING, &fx, &fy);
    }
    int nk = 0;
    uint8_t kept_spent = 0u;
    for (int u = 0; u < s->count; u++) {
        realmrun_move_type umt;
        if (fly && resolve_game_unit_move_type(g, s, u, &umt) && umt == REALMRUN_MOVE_FLYING) {
	    s->units[nk] = s->units[u];
	    kept_spent |= (uint8_t)(((s->spent_zero_cap >> u) & 1u) << nk);
	    s->unit_move_types[nk++] = (uint8_t)umt;
        } else if (s->side >= 1 && s->side < g->side_count) {
	    int hid = realmrun_game_unit_hero_id(g, s->units[u].kind);
	    if (hid < 0 && s->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE)
		hid = (int)(s->units[u].kind - REALMRUN_GAME_HERO_KIND_BASE);
	    if (hid >= 0) (void)realmrun_quest_hero_died(&g->quests[s->side], hid, g->codepatch);
        }
    }
    ret = s->count - nk;
    if (nk > 0) {
        s->count = nk;
        s->spent_zero_cap = kept_spent;
        s->unit_move_types_valid = game_stack_valid_mask(s->count);
        if (fx != s->x || fy != s->y) realmrun_stack_set_pos(s, fx, fy);
        realmrun_game_recompute_stack_move_type(g, s);
        goto done;
    }
    realmrun_stack_free(&g->stacks, si);
done:
    if (g->fog.bits && max_s > orig_s) {
        const realmrun_stack *cur = realmrun_stack_at_const(&g->stacks, si);
        if (!cur || cur->x != orig_x || cur->y != orig_y ||
            realmrun_game_stack_sight(g, cur) < max_s)
            refresh_fog_square(g, sside, orig_x, orig_y, max_s);
    }
    return ret;
}

static int launch_naval_from_port(realmrun_game *g, int si,
                                 const realmrun_move_cost_table *mct, int slot0, int ci,
                                 int whole_city)
{
    realmrun_stack *s = realmrun_stack_at(&g->stacks, si);
    if (!s || !g->map || ci < 0) return 0;
    const realmrun_city *c = &g->cities.cities[ci];
    unsigned x0 = whole_city ? c->x : s->x;
    unsigned y0 = whole_city ? c->y : s->y;
    unsigned x1 = whole_city ? c->x + 1u : s->x;
    unsigned y1 = whole_city ? c->y + 1u : s->y;
    unsigned bx = 0, by = 0;
    uint16_t best = REALMRUN_COST_IMPASSABLE;
    for (unsigned cy = y0; cy <= y1 && cy < g->map->height; cy++) {
        for (unsigned cx = x0; cx <= x1 && cx < g->map->width; cx++) {
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    if (dx == 0 && dy == 0) continue;
                    int nx = (int)cx + dx, ny = (int)cy + dy;
                    if (!map_in_i(g->map, nx, ny)) continue;
                    unsigned x = (unsigned)nx, y = (unsigned)ny;
                    if (city_index_at_tile(g, x, y) >= 0 ||
                        game_live_stack_at_tile(g, x, y, si) >= 0) continue;
                    uint16_t cost = game_move_cost(g, mct, slot0, REALMRUN_MOVE_NAVAL, x, y);
                    if (cost == 0u || cost >= best) continue;
                    best = cost;
                    bx = x;
                    by = y;
                }
            }
        }
    }
    if (best != REALMRUN_COST_IMPASSABLE) {
        realmrun_stack_set_pos(s, bx, by);
        return 1;
    }
    return 0;
}

/* Live city and razing evacuation uses adjacent tiles (test_capture_evacuation_fog).
 * Load-time migration uses lossless relocate_stack_on_load. */
static int relocate_stranded(realmrun_game *g, int si)
{
    if (!g) return 0;
    realmrun_stack *s = realmrun_stack_at(&g->stacks, si);
    if (!s || s->count <= 0) return 0;
    realmrun_move_cost_table mct;
    int s0 = init_move_costs(g, &mct);
    int ci = city_index_at_tile(g, s->x, s->y);
    if (g->map && ci >= 0 && s->move_type == REALMRUN_MOVE_NAVAL &&
        (g->cities.cities[ci].side != s->side ||
         !game_tile_passable(g, &mct, s0, REALMRUN_MOVE_NAVAL, s->x, s->y)) &&
        launch_naval_from_port(g, si, &mct, s0, ci, 0)) return 0;
    if (ci >= 0) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->side == s->side) {
            if (s->move_type != REALMRUN_MOVE_NAVAL) return 0;
        } else if (c->side != REALMRUN_SIDE_NEUTRAL) {
            return evacuate_stack_from_tile(g, si, &mct, s0, 1);
        }
    }
    if (!g->map) return 0;
    if (game_tile_passable(g, &mct, s0, (realmrun_move_type)s->move_type, s->x, s->y)) return 0;
    return evacuate_stack_from_tile(g, si, &mct, s0, 0);
}

realmrun_err realmrun_game_cast_spell_rng(realmrun_game *g, int side, int hero_id, const realmrun_spl *spl,
    unsigned target_x, unsigned target_y,
    realmrun_rng *rng, realmrun_spell_cast_result *out)
{
    /* Every valid .SPL spell requires mana_cost >= 1 (matching realmrun_spell_cast in spell.c:833), ensuring hidden Summon/Teleport fizzles always spend >= 1 mana. */
    if (!g || !spl || !g->map || spl->mana_cost == 0) goto invalid_cast;
    if (side < 1 || side >= g->side_count || !g->sides[side].active || side != g->current) goto invalid_cast;
    if (target_x >= g->map->width || target_y >= g->map->height)
        goto invalid_cast;

    int caster_level = 1, caster_stack = -1;
    if (g->heroes && g->hero_count > 0) {
        if (hero_id < 0 || (size_t)hero_id >= g->hero_count)
            goto invalid_cast;
        if ((g->hero_sides ? g->hero_sides[hero_id] : 1) != side)
            goto invalid_cast;
        caster_stack = find_live_hero_stack(g, side, (size_t)hero_id);
        if (caster_stack < 0) goto invalid_cast;
        const realmrun_hero *h = &g->heroes[hero_id];
        if (h->has_class) {
            const char *stem = spl->name;
            if (g->spells && g->spell_stems) {
                for (size_t i = 0; i < g->spell_count; i++) {
                    if (&g->spells[i] == spl) {
                        if (g->spell_stems[i] && g->spell_stems[i][0] != '\0')
                            stem = g->spell_stems[i];
                        break;
                    }
                }
            }
            if (!realmrun_hero_knows_spell(h, stem))
                goto invalid_cast;
        }
        caster_level = h->level >= 1 ? h->level : 1;
    } else if (hero_id >= 1 && hero_id <= REALMRUN_HERO_MAX_LEVEL) {
        caster_level = hero_id;
    }

    /* Validate 0-based / 1-based / higher-threshold amplification helpers
     * (W3CP F-06 `spells`, FORMATS §S-M5-W3CP-b Q3) on the primary slot. */
    uint16_t code0 = spl->effects[0].effect_code;
    (void)realmrun_spell_amp_multiplier(g->codepatch, caster_level, code0);
    (void)realmrun_spell_amp_multiplier_0based(g->codepatch, caster_level - 1, code0);
    (void)realmrun_spell_amp_higher_threshold_only(g->codepatch, caster_level);

    int mana = (int)g->sides[side].mana;
    realmrun_rng rng_copy;
    realmrun_rng *use_rng = NULL;
    if (rng) { rng_copy = *rng; use_rng = &rng_copy; }
    realmrun_spell_cast_result local_res;
    realmrun_spell_cast_result *res = &local_res;
    realmrun_err err = realmrun_spell_cast(spl, &mana, caster_level,
					   g->rules, g->codepatch, use_rng, res);
    if (err != REALMRUN_OK) {
        if (out) memset(out, 0, sizeof(*out));
        return err;
    }
    realmrun_err fail_err = REALMRUN_E_INVALID;
    realmrun_stack_pool *tmp_stacks = NULL;
    unsigned max_summon_sight = 0u;
    if (caster_stack < 0) {
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
	    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
	    if (s && s->side == side && s->count > 0) {
		caster_stack = i;
		break;
	    }
        }
    }
    int tp_idx = res->has_teleport ? caster_stack : -1;
    if (res->has_teleport && tp_idx < 0) goto fail_summon;
    realmrun_move_cost_table mct;
    int slot0 = init_move_costs(g, &mct);
    /* Visible blockers fail E_INVALID in tile_allows_move(..., 1); only hidden/fogged blockers set hidden_block. */
    int hidden_block = 0;
    int sum_active = 0;
    int sum_possible = 0;
    int64_t max_by_mt[REALMRUN_MOVE_TYPE_COUNT] = {0};
    int has_naval_slot = 0;
    int has_non_naval_slot = 0;
    if (tp_idx >= 0) {
        const realmrun_stack *tp = realmrun_stack_at_const(&g->stacks, tp_idx);
        /* Same-tile Teleport returns REALMRUN_E_INVALID without spending mana or refilling movement in place (tests/test_spell.c). */
        if (tp->x == target_x && tp->y == target_y) goto fail_summon;
        if (!tile_allows_move(g, &mct, slot0, side, target_x, target_y, tp->move_type, 1)) goto fail_summon;
        if (!tile_allows_move(g, &mct, slot0, side, target_x, target_y, tp->move_type, 0)) hidden_block = 1;
        if (tp->move_type == REALMRUN_MOVE_NAVAL) {
            if (friendly_naval_tile_blocked(&g->stacks, side, target_x, target_y,
                                            realmrun_stack_naval_kind(tp), tp->count, tp_idx))
                goto fail_summon;
        } else {
            if (has_friendly_naval_at(&g->stacks, side, target_x, target_y, tp_idx))
                goto fail_summon;
        }
    }

    realmrun_unit_spec sum_specs[REALMRUN_SPL_EFFECT_SLOTS] = {0};
    int sum_aidx[REALMRUN_SPL_EFFECT_SLOTS] = {0};
    if (res->has_summon) {
        if (res->summon_count > REALMRUN_SPL_EFFECT_SLOTS) goto fail_summon;
        for (size_t k = 0; k < res->summon_count; k++) {
            /* Skip static zero-max summon slots; validate every max > 0 slot
             * before checking rolled <= 0 so invalid targets cannot leak RNG. */
            if (res->summons[k].max <= 0) continue;
            sum_possible = 1;
            const char *stem = res->summons[k].arm_stem;
            realmrun_game_unit_spec(g, stem, 0, &sum_specs[k]);
            if ((unsigned)sum_specs[k].move_type >= REALMRUN_MOVE_TYPE_COUNT) goto fail_summon;
            if (!tile_allows_move(g, &mct, slot0, side, target_x, target_y, sum_specs[k].move_type, 1)) goto fail_summon;
            if (!tile_allows_move(g, &mct, slot0, side, target_x, target_y, sum_specs[k].move_type, 0)) hidden_block = 1;
            sum_aidx[k] = find_arm_index_for_tag(g, stem, -1);
            int aidx = sum_aidx[k];
            if (g->arms && g->arm_count) {
                if (aidx < 0 || (unsigned)aidx >= REALMRUN_GAME_HERO_KIND_BASE || (size_t)aidx >= g->arm_count)
                    goto fail_summon;
                if (!g->lookup) {
                    realmrun_unit_spec asp = {0};
                    realmrun_unit_spec_from_arm(&g->arms[aidx], g->codepatch, &asp);
                    if (asp.move_type != sum_specs[k].move_type) goto fail_summon;
                }
            }
            max_by_mt[sum_specs[k].move_type] += (int64_t)res->summons[k].max;
            if (sum_specs[k].move_type == REALMRUN_MOVE_NAVAL)
                has_naval_slot = 1;
            else
                has_non_naval_slot = 1;
            if (res->summons[k].rolled <= 0) continue;
            sum_active = 1;
        }
        if (sum_possible) {
            int total_naval_max = max_by_mt[REALMRUN_MOVE_NAVAL] > REALMRUN_STACK_MAX_UNITS
                ? REALMRUN_STACK_MAX_UNITS + 1
                : (int)max_by_mt[REALMRUN_MOVE_NAVAL];
            if ((has_naval_slot && has_non_naval_slot) ||
                (has_naval_slot &&
                 friendly_naval_tile_blocked(&g->stacks, side, target_x, target_y, 1,
                                             total_naval_max, -1)) ||
                (has_non_naval_slot &&
                 has_friendly_naval_at(&g->stacks, side, target_x, target_y, -1)))
                goto fail_summon;
            if (tp_idx >= 0) {
                const realmrun_stack *tp = realmrun_stack_at_const(&g->stacks, tp_idx);
                if ((tp->move_type == REALMRUN_MOVE_NAVAL &&
                     (has_non_naval_slot ||
                      (has_naval_slot &&
                       (realmrun_stack_naval_kind(tp) != 1 ||
                        friendly_naval_tile_blocked(&g->stacks, side, target_x, target_y, 1,
                                                    tp->count + total_naval_max, tp_idx))))) ||
                    (tp->move_type != REALMRUN_MOVE_NAVAL && has_naval_slot))
                    goto fail_summon;
            }
            /* Validate stack-pool capacity against static summon max (never rolled)
             * before hidden_block so neither pool-full nor partial tile capacity can
             * leak hidden occupancy or probe the pending RNG roll for free.
             * Matches spawn_unit_on_tile (game.c:661) + stack.c:122-154 (merges into ordinary or summoned friendly stacks, clearing s->summoned when mixed). */
            int free_pool = 0;
            int64_t tile_spare[REALMRUN_MOVE_TYPE_COUNT] = {0};
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                const realmrun_stack *es = realmrun_stack_at_const(&g->stacks, i);
                if (!es) {
                    free_pool++;
                } else if (es->side == side && es->x == target_x && es->y == target_y &&
                           es->move_type < REALMRUN_MOVE_TYPE_COUNT &&
                           es->count < REALMRUN_STACK_MAX_UNITS &&
                           (es->move_type == REALMRUN_MOVE_NAVAL
                                ? (es->count > 0 && realmrun_stack_naval_kind(es) == 1)
                                : (es->count == 0 || realmrun_stack_naval_kind(es) == 0))) {
                    tile_spare[es->move_type] += (int64_t)(REALMRUN_STACK_MAX_UNITS - es->count);
                }
            }
            int64_t needed_pool = 0;
            for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++) {
                if (max_by_mt[mt] > tile_spare[mt]) {
                    int64_t rem = max_by_mt[mt] - tile_spare[mt];
                    needed_pool += (rem + REALMRUN_STACK_MAX_UNITS - 1) / REALMRUN_STACK_MAX_UNITS;
                }
            }
            if (needed_pool > (int64_t)free_pool) {
                fail_err = REALMRUN_E_OVERRUN;
                goto fail_summon;
            }
        }
    }

    if (sum_active) {
        tmp_stacks = malloc(sizeof(*tmp_stacks));
        if (!tmp_stacks) {
            fail_err = REALMRUN_E_NOMEM;
            goto fail_summon;
        }
        *tmp_stacks = g->stacks;
        for (size_t k = 0; k < res->summon_count; k++) {
            if (res->summons[k].rolled <= 0) continue;
            const realmrun_unit_spec *spec = &sum_specs[k];
            int aidx = sum_aidx[k];
            uint8_t ukind = (unsigned)aidx < REALMRUN_GAME_HERO_KIND_BASE ? (uint8_t)aidx : 0;
            realmrun_unit u = {spec->move_max, spec->move_max, ukind, 0, 0, 0, 0, 0};
            for (int c = 0; c < res->summons[k].rolled; c++) {
                int sidx = spawn_unit_on_tile(tmp_stacks, side, target_x, target_y, spec->move_type, u, 1);
                if (sidx < 0) {
                    fail_err = REALMRUN_E_OVERRUN;
                    goto fail_summon;
                }
		realmrun_stack *st = realmrun_stack_at(tmp_stacks, sidx);
		st->units[st->count - 1].move_points = effective_unit_moves(g, side, spec->move_max, st->ench_mask);
		realmrun_game_recompute_stack_move_type(g, st);
		unsigned sr = realmrun_game_stack_sight(g, st);
		if (sr > max_summon_sight) max_summon_sight = sr;
            }
        }
        if (tp_idx >= 0) {
            const realmrun_stack *tp = realmrun_stack_at_const(&g->stacks, tp_idx);
            if (tp->move_type == REALMRUN_MOVE_NAVAL ?
                friendly_naval_tile_blocked(tmp_stacks, side, target_x, target_y,
                                            realmrun_stack_naval_kind(tp), tp->count, tp_idx) :
                has_friendly_naval_at(tmp_stacks, side, target_x, target_y, tp_idx)) {
                fail_err = REALMRUN_E_INVALID;
                goto fail_summon;
            }
        }
    }

    /* Intentional paid-fizzle contract (game.h:724-726, tested in test_spell.c): unseen blockers cannot be stacked onto and must not fail free (0 mana). Spending mana and zeroing *out without moving/spawning is the designed fog-of-war tradeoff (discovering a blocked fog tile requires paying the spell cost, never a free probe). */
    if (local_res.mana_spent == 0) goto fail_summon;
    if (hidden_block && (tp_idx >= 0 || sum_possible)) {
        g->sides[side].mana = (int32_t)mana;
        if (rng) *rng = rng_copy;
        if (out) {
            memset(out, 0, sizeof(*out));
            out->mana_spent = local_res.mana_spent;
            out->mana_remaining = local_res.mana_remaining;
            out->caster_level = local_res.caster_level;
        }
        free(tmp_stacks);
        return REALMRUN_OK;
    }

    g->sides[side].mana = (int32_t)mana;
    if (rng) *rng = rng_copy;
    if (tmp_stacks) {
        g->stacks = *tmp_stacks;
        free(tmp_stacks);
        if (g->fog.bits)
	    realmrun_fog_reveal(&g->fog, side, target_x, target_y, max_summon_sight);
    }

    /* 2. Instant map reveal (`has_reveal`, effect_code == 29): reveal fog for
     *    `side` around `(target_x, target_y)` with amplified `reveal_radius`. */
    if (res->has_reveal && res->reveal_radius > 0u) {
        realmrun_fog_reveal(&g->fog, side, target_x, target_y,
                            (unsigned)res->reveal_radius);
        mark_side_spell_vis(g, side, target_x, target_y, (unsigned)res->reveal_radius);
    }

    if (tp_idx >= 0) {
        realmrun_stack *tp = realmrun_stack_at(&g->stacks, tp_idx);
        if (tp) {
	    unsigned old_x = tp->x, old_y = tp->y, old_sight = realmrun_game_stack_sight(g, tp);
            tp->x = (uint16_t)target_x;
            tp->y = (uint16_t)target_y;
            for (int u = 0; u < tp->count; u++)
                tp->units[u].move_points =
		    effective_unit_moves(g, side, tp->units[u].move_max, tp->ench_mask);
            /* Intentional full-refill contract (game.h, tests/test_spell.c):
             * Teleport resets spent_zero_cap like a fresh turn refill so later
             * same-turn move bonuses grant MP normally (0-MP units still cannot
             * move until they gain positive MP). */
            tp->spent_zero_cap = 0u;
	    if (g->fog.bits)
		move_stack_fog(g, side, old_x, old_y, old_sight, tp);
        }
    }

    int pm = 0, gm = 0;
    for (size_t k = 0; k < res->slot_count; k++) {
        if (res->slots[k].effect_code == REALMRUN_EFFECT_PERSONAL_MOVE &&
            res->slots[k].amp_param1 > 0)
            pm += (int)res->slots[k].amp_param1;
        else if (res->slots[k].effect_code == REALMRUN_EFFECT_GROUP_MOVE &&
                 res->slots[k].amp_param1 > 0)
            gm += (int)res->slots[k].amp_param1;
    }
    if (gm > 0) {
        unsigned hb = (unsigned)gm;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
            if (!s || s->side != side || s->x != target_x || s->y != target_y)
                continue;
	    /* realmrun_ench_set_haste (stack.h) is monotonic (never downgrades haste); guard nc < oc defensively. */
	    uint32_t om = s->ench_mask, nm = realmrun_ench_set_haste(om, hb);
	    if (nm == om) continue;
	    s->ench_mask = nm;
            for (int u = 0; u < s->count; u++) {
                unsigned oc = effective_unit_moves(g, side, s->units[u].move_max, om);
                unsigned nc = effective_unit_moves(g, side, s->units[u].move_max, nm);
                if (nc > oc) {
                    uint8_t bit = (uint8_t)(1u << u);
                    if (oc > 0u || !(s->spent_zero_cap & bit)) {
                        uint32_t mp = (uint32_t)s->units[u].move_points + (nc - oc);
                        s->units[u].move_points = mp > UINT16_MAX ? UINT16_MAX : (uint16_t)mp;
                    }
                    s->spent_zero_cap &= (uint8_t)~bit;
                } else if (nc < oc) apply_unit_cap_drop(s, u, oc, nc, 1);
            }
        }
    }
    if (pm > 0) {
        int hh = g->heroes && g->hero_count > 0 && hero_id >= 0;
        realmrun_unit *unit = NULL;
        if (hh) {
            for (int i = 0; i < REALMRUN_STACK_POOL && !unit; i++) {
                realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
                if (!s || s->side != side || !s->count) continue;
                for (int u = 0; u < s->count; u++) {
                    if (realmrun_game_unit_hero_id(g, s->units[u].kind) == hero_id) {
                        unit = &s->units[u];
                        break;
                    }
                }
            }
        } else if (caster_stack >= 0) {
            /* Match Teleport's pre-summon no-hero-pool caster stack. */
            realmrun_stack *s = realmrun_stack_at(&g->stacks, caster_stack);
            if (s && s->side == side && s->count > 0) unit = &s->units[0];
        }
        if (unit) {
            uint32_t mp = (uint32_t)unit->move_points + (uint32_t)pm;
            unit->move_points = mp > UINT16_MAX ? UINT16_MAX : (uint16_t)mp;
        }
    }

    /* 5. Create item (`has_create_item`, effect_code == 36, FORMATS §3
     *    row 36): equip a generated item into the caster hero's satchel.
     *    The originals generate a random item (their slots carry an empty
     *    ref, so no stem to bind - SPL invariant UNEXPECTED_REF), so the
     *    item is a uniform random `g->itm_records` pick rolled via `rng`
     *    (index 0 on the deterministic no-draw path and for a
     *    single-record catalog). The original `param1` tier selector is
     *    not measurable, so no tier filtering (?). Skipped (mana still
     *    spent) when no hero pool / catalog / free satchel slot exists. */
    if (res->has_create_item && g->heroes && g->hero_count > 0 &&
        hero_id >= 0 && (size_t)hero_id < g->hero_count &&
        g->itm_records && g->itm_count > 0) {
        size_t pick = 0;
        if (g->itm_count > 1 && rng) {
            long roll = realmrun_rng_uniform(rng, 0,
                                             (long)g->itm_count - 1);
            if (roll < 0 || (size_t)roll >= g->itm_count) roll = 0;
            pick = (size_t)roll;
        }
        realmrun_item created;
        if (realmrun_item_from_itm(&g->itm_records[pick], &created) ==
            REALMRUN_OK) {
            (void)realmrun_item_equip(&g->heroes[hero_id].items, &created,
                                      NULL);
        }
    }

    /* 6. Banish summoned units (`has_banish`, effect_code == 58, FORMATS §3
     *    row 58): free every summoned (`realmrun_stack.summoned`) foreign
     *    stack within `banish_range` Chebyshev tiles of the target -
     *    "foreign" covers enemy sides and neutral stacks, matching the
     *    `foreign_stack_at` attack-bridge convention. Stack-granular: a
     *    summon that merged into a regular stack is not marked (stack.h).
     *    `param1 == 0` (Frontier's combined Dispel+Banish) affects only
     *    the exact target tile (?, FORMATS §5.3 open point 3). */
    if (res->has_banish) {
        struct { int idx; int side; unsigned x; unsigned y; unsigned sight; }
            recs[REALMRUN_STACK_POOL];
        int cnt = 0;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
            if (!s || s->side == side || realmrun_game_sides_allied(g, side, s->side) || !s->summoned) continue;
            if (tile_chebyshev_dist(s->x, s->y, target_x, target_y) >
                (unsigned)res->banish_range)
                continue;
            if (!realmrun_game_stack_visible_to(g, s, side, 0))
                continue;
            recs[cnt].idx = i;
            recs[cnt].side = s->side;
            recs[cnt].x = s->x;
            recs[cnt].y = s->y;
            recs[cnt++].sight = realmrun_game_stack_sight(g, s);
        }
        for (int k = 0; k < cnt; k++)
            realmrun_stack_free(&g->stacks, recs[k].idx);
        if (g->fog.bits)
            for (int k = 0; k < cnt; k++)
                refresh_fog_square(g, recs[k].side, recs[k].x, recs[k].y, recs[k].sight);
    }

    /* 7. Shatter item (`has_shatter`, effect_code == 59, FORMATS §3 row 59):
     *    destroy one carried item of the first foreign hero within
     *    `shatter_range` tiles of the target (`realmrun_item_drop` on the
     *    hero's first occupied satchel slot). Which of several items the
     *    originals pick is not measured (?) - first slot is the
     *    deterministic stand-in. */
    if (res->has_shatter) {
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
            if (!s || s->side == side || realmrun_game_sides_allied(g, side, s->side)) continue;
            if (tile_chebyshev_dist(s->x, s->y, target_x, target_y) >
                (unsigned)res->shatter_range)
                continue;
	    if (!realmrun_game_stack_visible_to(g, s, side, 0)) continue;
            int shattered = 0;
            for (int u = 0; u < s->count && !shattered; u++) {
                int hid = realmrun_game_unit_hero_id(g, s->units[u].kind);
                if (hid < 0 || (size_t)hid >= g->hero_count) continue;
                /* Drops drop leaves holes - find the first OCCUPIED slot,
                 * not just slot 0, and only stop on a successful drop. */
                for (int sl = 0; sl < REALMRUN_ITEM_SLOTS && !shattered;
                     sl++) {
                    if (!realmrun_inventory_at(&g->heroes[hid].items, sl))
                        continue;
                    if (realmrun_item_drop(&g->heroes[hid].items, sl,
                                           NULL) == REALMRUN_OK)
                        shattered = 1;
                }
            }
            if (shattered) break;
        }
    }

    /* 8. Dispel (`has_dispel`, effect_code == 60, FORMATS §3 row 60): cancel
     *    active overland spell effects on foreign stacks within
     *    `dispel_range` tiles. Clamp move points to the allowance and clear
     *    sustained enchantments. Bless Army (25) persists. */
    if (res->has_dispel) {
        uint64_t disp_mask[REALMRUN_STACK_POOL / 64] = {0};
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
            if (!s || s->side == side || realmrun_game_sides_allied(g, side, s->side)) continue;
            if (tile_chebyshev_dist(s->x, s->y, target_x, target_y) >
                (unsigned)res->dispel_range)
                continue;
            if (realmrun_game_stack_visible_to(g, s, side, 0))
                disp_mask[i >> 6] |= UINT64_C(1) << (i & 63);
        }
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            if (!((disp_mask[i >> 6] >> (i & 63)) & 1u)) continue;
            realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
            if (!s || s->count <= 0) continue;
	    int stack_side = s->side;
	    uint8_t old_mt = s->move_type;
	    uint32_t old_mask = s->ench_mask;
	    uint32_t new_mask = old_mask & REALMRUN_ENCH_DEBUFF_MASK;
	    unsigned old_x = s->x, old_y = s->y;
	    unsigned old_sight = realmrun_game_stack_sight(g, s);
	    realmrun_game_recompute_stack_move_type(g, s);
	    s->ench_mask = new_mask;
	    for (int u = 0; u < s->count; u++) {
	        uint16_t old_cap = effective_unit_moves(g, stack_side, s->units[u].move_max, old_mask);
	        uint16_t new_cap = effective_unit_moves(g, stack_side, s->units[u].move_max, new_mask);
	        apply_unit_cap_drop(s, u, old_cap, new_cap, 1);
	    }
	    int relocated = 0;
	    realmrun_game_recompute_stack_move_type(g, s);
	    if (s->move_type != old_mt) {
		(void)relocate_stranded(g, i);
		relocated = 1;
	    }
	    const realmrun_stack *after = realmrun_stack_at_const(&g->stacks, i);
	    if (g->fog.bits && (relocated || old_mt != (after ? after->move_type : (uint8_t)0xFFu) ||
		 (after && realmrun_game_stack_sight(g, after) != old_sight))) {
		move_stack_fog(g, stack_side, old_x, old_y, old_sight, after);
            }
        }
    }

    /* 9. Bless (`REALMRUN_EFFECT_BLESS` 25, FORMATS §3 row 25 "Bless /
     *    cure stack status"): set the per-unit army-blessing flag on every
     *    unit of `side`'s stack(s) at the target tile - the same flag the
     *    temple / shrine visit sets (frontend step events), the same flag
     *    realmrun_game_combat_unit_for_unit resolves as +strength and
     *    RRGS v6 persists per unit. Group scope, per-unit idempotent (a
     *    re-bless just refreshes the flag). Whether the originals bless
     *    every same-side stack on the tile or only a targeted one is not
     *    measured (?) - the whole army on the tile is blessed. Mana is
     *    spent even when no friendly stack stands on the target
     *    (consistent with the no-op paths above). */
    int has_bless = 0;
    for (size_t k = 0; k < res->slot_count && !has_bless; k++) {
        if (res->slots[k].effect_code == REALMRUN_EFFECT_BLESS)
            has_bless = 1;
    }
    if (has_bless) {
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
            if (!s || s->side != side || s->x != target_x || s->y != target_y)
                continue;
            for (int u = 0; u < s->count; u++)
                s->units[u].blessed = 1;
        }
    }

    int cidx = city_index_at_tile(g, target_x, target_y);
    for (size_t k = 0; k < res->slot_count; k++) {
        uint16_t code = res->slots[k].effect_code;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
	    realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
	    if (!s || s->x != target_x || s->y != target_y) continue;
	    if (s->side == side) {
		switch (code) {
		case REALMRUN_EFFECT_GROUP_FLIGHT:
		    if (s->move_type != REALMRUN_MOVE_NAVAL &&
			((cidx >= 0 && g->cities.cities[cidx].side == side) ||
			 game_tile_passable(g, &mct, slot0, REALMRUN_MOVE_FLYING, s->x, s->y))) {
			unsigned os = realmrun_game_stack_sight(g, s);
			realmrun_game_recompute_stack_move_type(g, s);
			s->ench_mask |= REALMRUN_ENCH_FLY;
			realmrun_game_recompute_stack_move_type(g, s);
			if (g->fog.bits) {
			    unsigned ns = realmrun_game_stack_sight(g, s);
			    if (ns < os) refresh_fog_square(g, side, s->x, s->y, os);
			    realmrun_fog_reveal(&g->fog, side, s->x, s->y, ns);
			}
		    }
		    break;
		case REALMRUN_EFFECT_GROUP_WALLS: s->ench_mask |= REALMRUN_ENCH_SHIELD; break;
		case REALMRUN_EFFECT_LEADERSHIP:
		case REALMRUN_EFFECT_MORALE: s->ench_mask |= REALMRUN_ENCH_MORALE; break;
		case REALMRUN_EFFECT_INVISIBILITY: s->ench_mask |= REALMRUN_ENCH_INVISIBLE;
		    break;
		case REALMRUN_EFFECT_FEAR: s->ench_mask |= REALMRUN_ENCH_FEAR;
		    break;
		case REALMRUN_EFFECT_CHAOS: s->ench_mask |= REALMRUN_ENCH_CHAOS;
		    break;
		default: break;
		}
	    } else if (!realmrun_game_sides_allied(g, side, s->side) &&
                       realmrun_game_stack_visible_to(g, s, side, 0)) {
		switch (code) {
		case REALMRUN_EFFECT_ENEMY_CURSE: case REALMRUN_EFFECT_ENEMY_DISEASE: s->ench_mask |= REALMRUN_ENCH_CURSE;
		    break;
		case REALMRUN_EFFECT_ENEMY_MOVE_PENALTY: case REALMRUN_EFFECT_ENEMY_SLOW: {
		    uint32_t old_mask = s->ench_mask;
		    uint32_t new_mask = code == REALMRUN_EFFECT_ENEMY_SLOW
			? (old_mask | REALMRUN_ENCH_SLOW)
			: realmrun_ench_set_move_penalty(old_mask, res->slots[k].amp_param1 > 0 ? res->slots[k].amp_param1 : 1u);
		    if (new_mask != old_mask) {
			s->ench_mask = new_mask;
			for (int u = 0; u < s->count; u++) {
			    uint16_t old_cap = effective_unit_moves(g, s->side, s->units[u].move_max, old_mask);
			    uint16_t new_cap = effective_unit_moves(g, s->side, s->units[u].move_max, new_mask);
			    if (new_cap < old_cap) apply_unit_cap_drop(s, u, old_cap, new_cap, 0);
			}
		    }
		    break;
		}
		default: break;
		}
	    }
        }

        realmrun_city *c = cidx >= 0 ? &g->cities.cities[cidx] : NULL;
        if (c && !c->razed && (code == REALMRUN_EFFECT_SIEGE || code == REALMRUN_EFFECT_FORTIFY)) {
	    int amp = res->slots[k].amp_param1;
	    int amt = (amp > 0 ? (amp > 17 ? 17 : amp) : (amp == 0 ? 1 : 0)) * 15;
	    if (amt > 0) {
		int defence = c->defence;
		if (code == REALMRUN_EFFECT_FORTIFY) {
		    if (c->side == side) {
			defence += amt;
			c->defence = (uint8_t)(defence > 255 ? 255 : defence);
		    }
		} else if (c->side != side && !realmrun_game_sides_allied(g, side, c->side) &&
                           (!g->fog.bits || realmrun_fog_visible(&g->fog, side, target_x, target_y))) {
		    defence -= amt;
		    c->defence = (uint8_t)(defence < 0 ? 0 : defence);
		}
	    }
        }
    }

    if (out) *out = local_res;
    return REALMRUN_OK;

fail_summon:
    free(tmp_stacks);
    if (out) memset(out, 0, sizeof(*out));
    return fail_err;

invalid_cast:
    if (out) memset(out, 0, sizeof(*out));
    return REALMRUN_E_INVALID;
}

realmrun_err realmrun_game_cast_spell(realmrun_game *g, int side, int hero_id,
                                      const realmrun_spl *spl,
                                      unsigned target_x, unsigned target_y,
                                      realmrun_spell_cast_result *out)
{
    return realmrun_game_cast_spell_rng(g, side, hero_id, spl, target_x,
                                        target_y, g ? &g->rng : NULL, out);
}

/* ------------------------------------------------------------------ */
/* Live stack-vs-stack attack bridge (T-M6-03b)                         */
/* ------------------------------------------------------------------ */

/* Index of the first live stack NOT owned by `side` standing on (x,y), or -1.
 * Fixed pool order, so the pick is deterministic. */
static int foreign_stack_at(const realmrun_game *g, int side, unsigned x, unsigned y)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->count > 0 && s->side != side && s->x == x && s->y == y) return i;
    }
    return -1;
}

/* Index of a city standing on (x,y), or -1 (fixed city-index order). */
static int city_index_at_tile(const realmrun_game *g, unsigned x, unsigned y)
{
    for (int i = 0; i < g->cities.count; i++)
        if (!g->cities.cities[i].razed && city_contains_tile(&g->cities.cities[i], x, y)) return i;
    return -1;
}

static void normalize_terrain_tokens(realmrun_combat_unit *u) {
    int dst = 0;
    for (int t = 0; t < u->token_count; t++) {
        if (!u->tokens[t][0] || game_ci_eq(u->tokens[t], "None")) continue;
        const char *r = game_ci_eq(u->tokens[t], "woods") ? "Forest" : game_ci_eq(u->tokens[t], "desertdk") ? "Desert" :
	    game_ci_eq(u->tokens[t], "swamp") ? "Marsh" : NULL;
        if (r) snprintf(u->tokens[dst], sizeof(u->tokens[dst]), "%s", r);
        else if (dst != t)
	    memmove(u->tokens[dst], u->tokens[t], sizeof(u->tokens[dst]));
        dst++;
    }
    u->token_count = dst;
}
void realmrun_game_combat_unit_for_kind(const realmrun_game *g, uint8_t kind,
                                        realmrun_combat_unit *out)
{
    if (!out) return;
    const realmrun_codepatch *cp = g ? g->codepatch : NULL;

    if (g && g->combat_lookup) {
        memset(out, 0, sizeof(*out));
        g->combat_lookup(kind, cp, out, g->combat_lookup_user);
        if (out->hits > 0 && out->hits_left == 0) {
            out->hits_left = out->hits;
            out->alive = 1;
        }
        normalize_terrain_tokens(out);
        return;
    }

    if (g && kind >= REALMRUN_GAME_HERO_KIND_BASE) {
        size_t hidx = (size_t)(kind - REALMRUN_GAME_HERO_KIND_BASE);
        int built = 0;
        const realmrun_her *used_hr = NULL;
        int has_hero = g->heroes && hidx < g->hero_count;
        if (g->her_records) {
	    int her_index = has_hero && g->heroes[hidx].has_class
		? g->heroes[hidx].her_index : -1;
	    const realmrun_her *cands[2] = {
		her_index >= 0 && (size_t)her_index < g->her_count
		    ? &g->her_records[her_index] : NULL, hidx < g->her_count ? &g->her_records[hidx] : NULL
	    };
	    for (size_t ci = 0; ci < 2u; ci++) {
		if (!cands[ci]) continue;
		int hstr = realmrun_her_base_str(cands[ci]);
		if (hstr <= 0) hstr = REALMRUN_GAME_UNIT_STRENGTH;
		if (realmrun_combat_unit_from_her(cands[ci], hstr, cp, out) == REALMRUN_OK) {
		    built = 1;
		    used_hr = cands[ci];
		    break;
		}
            }
        }
        if (built && has_hero && g->heroes[hidx].name[0] != '\0') {
	    snprintf(out->name, sizeof(out->name), "%.*s", (int)(sizeof(out->name) - 1u), g->heroes[hidx].name);
        }
        if (!built && has_hero) {
            *out = realmrun_combat_unit_make_cfg(
                g->heroes[hidx].name, REALMRUN_GAME_UNIT_STRENGTH,
                REALMRUN_GAME_UNIT_HITS, 1, cp);
            built = 1;
        }
        if (built) {
	    if (used_hr) {
		char tbuf[18];
		realmrun_her_terrain(used_hr, tbuf, sizeof(tbuf));
		if (tbuf[0] && !game_ci_eq(tbuf, "None"))
		    realmrun_combat_unit_add_token(out, tbuf);
	    }
	    if (has_hero && g->heroes[hidx].has_class) {
                realmrun_effect_slot slots[REALMRUN_HERO_LEVELS];
                size_t n = realmrun_hero_active_effects(
                    &g->heroes[hidx], cp, slots, REALMRUN_HERO_LEVELS);
                if (n > REALMRUN_HERO_LEVELS) n = REALMRUN_HERO_LEVELS;
                for (size_t i = 0; i < n; i++) {
                    if (slots[i].effect_code == REALMRUN_EFFECT_PERSONAL_STR) {
                        out->strength = realmrun_spell_clamp_unit_strength(
                            g->rules, out->strength + (int)slots[i].param1);
                    } else if (slots[i].effect_code ==
                               REALMRUN_EFFECT_PERSONAL_HITS) {
                        out->hits = realmrun_spell_clamp_unit_hits(
                            cp, out->hits + (int)slots[i].param1);
                        out->hits_left = out->hits;
                        out->alive = out->hits > 0 ? 1 : 0;
                    } else if (slots[i].effect_code ==
                               REALMRUN_EFFECT_PERSONAL_FLIGHT) {
			out->granted_fly = 1;
                    }
                }
            }
	    normalize_terrain_tokens(out);
            return;
        }
    }

    if (g && g->arms && (size_t)kind < g->arm_count) {
        if (realmrun_combat_unit_from_arm(&g->arms[kind], 0, cp, out) ==
            REALMRUN_OK) {
	    normalize_terrain_tokens(out);
            return;
        }
    }

    *out = realmrun_combat_unit_make(
        NULL, REALMRUN_GAME_UNIT_STRENGTH, REALMRUN_GAME_UNIT_HITS, 0);
}

/* W3CP F-13 (group `city`, "Warlords III Code Patch by trixy"): the combat
 * unit for a LIVE stack unit -- realmrun_game_combat_unit_for_kind for the
 * unit `kind` plus the produced-army hits bonus of the unit (level-3 city
 * delivery, realmrun_city_spawn_boosted), clamped by
 * realmrun_spell_clamp_unit_hits (the F-11 cap) -- and the temple-blessed
 * army status (P1-QUEST-DATA: the blessing is combat-relevant, FORMATS §3
 * row 25). Vanilla: identical to realmrun_game_combat_unit_for_kind. */
void realmrun_game_combat_unit_for_unit(const realmrun_game *g,
                                        const realmrun_unit *u,
                                        realmrun_combat_unit *out)
{
    if (!u) {
        if (out) memset(out, 0, sizeof(*out));
        return;
    }
    realmrun_game_combat_unit_for_kind(g, u->kind, out);
    if (!out) return;
    const realmrun_codepatch *cp = g ? g->codepatch : NULL;
    if (u->hits_bonus != 0 && cp &&
        realmrun_codepatch_enabled(cp, REALMRUN_CODEPATCH_F13)) {
        out->hits = realmrun_spell_clamp_unit_hits(
            cp, out->hits + (int)u->hits_bonus);
        out->hits_left = out->hits;
        if (out->hits <= 0) out->alive = 0;
    }
    /* Temple blessing: +strength per blessed unit (row 25's exact magnitude is
     * `(?)`; +1 mirrors the neutral placeholder scale of the per-unit defaults
     * above, rules-clamped by the Bless FinalBonusLimit band via
     * realmrun_spell_clamp_combat_delta and floored at 0). */
    if (u->blessed) {
        long str = (long)out->strength +
                   realmrun_spell_clamp_combat_delta(
                       g ? g->rules : NULL, REALMRUN_EFFECT_BLESS,
                       REALMRUN_GAME_BLESS_STRENGTH);
        out->strength = str > 0 ? (int)str : 0;
    }
    /* P3-STRATEGIC-POISON-DISEASE: the live unit's permanent combat stat
     * drops (landed Poison Str-1 / Disease Hits-1) ride every battle copy,
     * floored at 1 exactly like the resolver's in-battle drops — the unit is
     * weakened, never killed outright by the carry. */
    if (u->strength_delta) {
        int str = out->strength + (int)u->strength_delta;
        out->strength = str > 1 ? str : 1;
    }
    if (u->hits_delta) {
        int hp = out->hits + (int)u->hits_delta;
        if (cp) hp = realmrun_spell_clamp_unit_hits(cp, hp);
        out->hits = hp > 1 ? hp : 1;
        out->hits_left = out->hits;
    }
}

/* Apply one active EffectSlot's combat-relevant effect to a combat stack:
 * PERSONAL_STR (8) is bearer-only (FORMATS S-M5-04) and raises just the
 * bearer hero's own unit strength (rules-clamped, floored at 0); the three
 * stack families add their RAW per-slot delta into their OWN bucket — morale/
 * fear (4,5) -> bonus_morale_fear, leadership/chaos (1,2) ->
 * bonus_leadership_chaos, fortify/siege (3,6) -> bonus_fortify_siege (int16
 * signed), so each family is clamped by its own [COMBAT] *Limit band exactly
 * ONCE in the default pipeline (P0/P2 review: no pooling, no per-slot
 * pre-clamp); group hits (18) / life drain (54) raise every unit's hits (F-11
 * clamp); and group flight (31) grants the "fly" token.
 * P0-WIRE-ITEMS: group strength (24) is folded into the item's combat_bonus
 * scalar at bind time (item.c realmrun_item_from_itm), which
 * build_combat_stack already sums via realmrun_hero_combat_bonus; applying
 * them here too would double count. */
static void apply_combat_effect_slot(const realmrun_game *g,
                                     const realmrun_effect_slot *s,
                                     realmrun_combat_stack *out, int bearer_idx)
{
    uint16_t code = s->effect_code;
    const char *tok;
    switch (code) {
    case REALMRUN_EFFECT_PERSONAL_STR:
    case REALMRUN_EFFECT_PERSONAL_COMBAT:
        if (bearer_idx >= 0 && bearer_idx < out->count) {
            /* int16: cursed items carry a negative delta (e.g. 0xFFFE = -2) */
            int str = out->units[bearer_idx].strength +
                      realmrun_spell_clamp_combat_delta(
                          g->rules, code, (int)(int16_t)s->param1);
            out->units[bearer_idx].strength = str > 0 ? str : 0;
        }
        return;
    case REALMRUN_EFFECT_LEADERSHIP:
        /* RAW per-slot delta into the bucket - the family band is applied
         * exactly ONCE by the combat pipeline's family modifier (combat.c),
         * never per slot here (P2-COMBAT-ABILITIES review: no double clamp,
         * and mixed-sign contributions must aggregate before the band). */
        out->bonus_leadership_chaos += (int)(int16_t)s->param1;
        return;
    case REALMRUN_EFFECT_CHAOS: out->penalty_chaos += (int)(int16_t)s->param1;
        return;
    case REALMRUN_EFFECT_FORTIFY:
        out->bonus_fortify += (int)(int16_t)s->param1;
        return;
    case REALMRUN_EFFECT_SIEGE:
        out->bonus_siege += (int)(int16_t)s->param1;
        return;
    case REALMRUN_EFFECT_FEAR:
        out->penalty_fear += (int)(int16_t)s->param1;
        return;
    case REALMRUN_EFFECT_MORALE:
        out->bonus_morale_fear += (int)(int16_t)s->param1;
        return;
    case REALMRUN_EFFECT_GROUP_HITS:
    case REALMRUN_EFFECT_LIFE_DRAIN:
        for (int j = 0; j < out->count; j++) {
            out->units[j].hits = realmrun_spell_clamp_unit_hits(
                g->codepatch, out->units[j].hits + (int)s->param1);
            out->units[j].hits_left = out->units[j].hits;
	    if (code == REALMRUN_EFFECT_LIFE_DRAIN)
		realmrun_combat_unit_add_token(&out->units[j], REALMRUN_COMBAT_EFFECT_DRAIN);
        }
        return;
    case 15: tok = REALMRUN_COMBAT_EFFECT_AMBUSH;
        goto add_bearer_token;
    case 23: tok = REALMRUN_COMBAT_EFFECT_RESIST;
        goto add_bearer_token;
    case 32: tok = REALMRUN_COMBAT_EFFECT_FIRSTSTR;
        goto add_bearer_token;
    case 44: tok = REALMRUN_COMBAT_EFFECT_SLAY_DRAGON;
        goto add_bearer_token;
    case 45: tok = REALMRUN_COMBAT_EFFECT_SLAY_MONSTER;
        goto add_bearer_token;
    case 46: tok = REALMRUN_COMBAT_EFFECT_SLAY_EVIL;
        goto add_bearer_token;
    case 47: tok = REALMRUN_COMBAT_EFFECT_SLAY_HUMAN;
    add_bearer_token: if (bearer_idx >= 0 && bearer_idx < out->count)
	    realmrun_combat_unit_add_token(&out->units[bearer_idx], tok);
        return;
    case 48: tok = REALMRUN_COMBAT_EFFECT_SLAY_HUMAN;
        goto add_group_token;
    case 50: tok = REALMRUN_COMBAT_EFFECT_SLAY_EVIL;
        goto add_group_token;
    case 49:
    case 51: tok = REALMRUN_COMBAT_EFFECT_SLAY_ELF;
        goto add_group_token;
    add_group_token:
        for (int j = 0; j < out->count; j++)
	    realmrun_combat_unit_add_token(&out->units[j], tok);
        return;
    case REALMRUN_EFFECT_GROUP_FLIGHT:
        for (int j = 0; j < out->count; j++) {
            out->units[j].granted_fly = 1;
        }
        return;
    default: {
        /* P3-EFFECT-TOKEN-ATTACH / P3-EFFECT-CODE-CENSUS: the census-measured
         * special-combat-effect codes carry their combat_effects.h ability
         * token — stack-wide for the group codes 42/43/52 (acid/lightnin/
         * warding riders, mirroring group flight above), bearer-only for the
         * personal status codes 26/27/28/33/40 (poison/disease/assassin/
         * curse/paralysis) — exactly ONE point per matching EffectSlot, so a
         * Gauntlet-of-Death-style item or Thief hero skill triggers the
         * measured effect through the resolver's token_points rolls. Codes
         * with no token (e.g. 38/39) fall through. See
         * realmrun_combat_effect_token_for_code's census audit. */
        int group = 0;
        tok = realmrun_combat_effect_token_for_code(code, &group);
        if (!tok) return;
        if (group) {
            for (int j = 0; j < out->count; j++)
                realmrun_combat_unit_add_token(&out->units[j], tok);
        } else if (bearer_idx >= 0 && bearer_idx < out->count) {
            realmrun_combat_unit_add_token(&out->units[bearer_idx], tok);
        }
        return;
    }
    }
}

/* Build a combat stack (combat.h) from a live game stack: resolves each live
 * unit via `realmrun_game_combat_unit_for_unit` (kind plus F-13 produced
 * hits bonus, defaulting to
 * REALMRUN_GAME_UNIT_STRENGTH / _HITS when no lookup/ARM/HER is attached).
 * STACK_MAX_UNITS == COMBAT_MAX_UNITS (both 8), so every live unit fits. */
static void build_combat_stack(const realmrun_game *g, const realmrun_stack *s,
                               realmrun_combat_stack *out)
{
    /* Medals gate: live stack units are regulars, so MedalsForRegulars (an
     * On/Off [COMBAT] key) decides eligibility; a MISSING key reads as its
     * loader placeholder (Off), and NULL rules disables medals entirely.
     * MedalsForMercs/Allies need unit categories the live model does not
     * carry - (?) documented, HANDOFF-LOG 2026-11-16. */
    int medals_on = 0;
    if (g && g->rules) {
        const realmrun_rule *mfr = &g->rules->combat.medalsforregulars;
        if (mfr->shape == REALMRUN_RULE_SHAPE_ONOFF && mfr->status == REALMRUN_RULE_OK)
            medals_on = mfr->v.onoff ? 1 : 0;
    }
    realmrun_combat_stack_init(out);
    for (int u = 0; u < s->count && u < REALMRUN_COMBAT_MAX_UNITS; u++) {
        realmrun_combat_unit cu;
        realmrun_game_combat_unit_for_unit(g, &s->units[u], &cu);
        cu.medal_eligible = medals_on;
        cu.medal_rank = s->units[u].medal_rank; /* live rank seeds the battle */
        /* P2-CAMPAIGN-REWARD-APPLY: the side's banked REWARD-box bonuses ride
         * on top of every per-unit source (strength floored at 0, hits
         * F-11-clamped like the other hits sources). */
        const realmrun_side_unit_bonus *sb = realmrun_game_side_bonus(g, s->side);
        if (sb->strength) {
            int str = cu.strength + sb->strength;
            cu.strength = str > 0 ? str : 0;
        }
        if (sb->hits) {
            cu.hits = realmrun_spell_clamp_unit_hits(g ? g->codepatch : NULL,
                                                     cu.hits + sb->hits);
            cu.hits_left = cu.hits;
            if (cu.hits <= 0) cu.alive = 0;
        }
        realmrun_combat_stack_add(out, cu);
    }
    int has_heroes = g && g->heroes && g->hero_count > 0;
    for (int u = 0; has_heroes && u < s->count && u < REALMRUN_COMBAT_MAX_UNITS; u++) {
        int hid = realmrun_game_unit_hero_id(g, s->units[u].kind);
        if (hid < 0) continue;
        const realmrun_hero *h = &g->heroes[hid];
        /* The hero's item combat_bonus rides the leadership/chaos family (the
         * stack-strength family, (?) which band the originals use). */
        out->bonus_leadership_chaos += (int)realmrun_hero_combat_bonus(h);

        /* P0-WIRE-ITEMS: equipped .ITM EffectSlots (bonus types only; group
         * strength codes already ride the combat_bonus scalar above, PERSONAL_STR
         * bumps the bearer unit) apply independent of a bound .HER class. */
        for (int k = 0; k < REALMRUN_ITEM_SLOTS; k++) {
            const realmrun_item *item = &h->items.slots[k];
            if (!item->occupied) continue;
            realmrun_effect_slot islots[REALMRUN_ITM_EFFECT_SLOTS];
            size_t ni = realmrun_item_active_effects(
                item, islots, REALMRUN_ITM_EFFECT_SLOTS);
            if (ni > REALMRUN_ITM_EFFECT_SLOTS) ni = REALMRUN_ITM_EFFECT_SLOTS;
            for (size_t i = 0; i < ni; i++) {
                apply_combat_effect_slot(g, &islots[i], out, u);
            }
        }

        if (!h->has_class) continue;

        realmrun_effect_slot slots[REALMRUN_HERO_LEVELS];
        size_t n = realmrun_hero_active_effects(h, g->codepatch, slots,
                                                REALMRUN_HERO_LEVELS);
        if (n > REALMRUN_HERO_LEVELS) n = REALMRUN_HERO_LEVELS;
        for (size_t i = 0; i < n; i++) {
            if (slots[i].effect_code == REALMRUN_EFFECT_PERSONAL_STR) continue;
            apply_combat_effect_slot(g, &slots[i], out, u);
        }
    }

    if (s->ench_mask & REALMRUN_ENCH_FLY) {
        for (int u = 0; u < out->count; u++)
	    out->units[u].granted_fly = 1;
    }
    if (s->ench_mask & REALMRUN_ENCH_SHIELD) {
        for (int u = 0; u < out->count; u++)
	    out->units[u].granted_shield = 1;
    }
    if (s->ench_mask & REALMRUN_ENCH_MORALE) out->bonus_morale_fear += 1;
    if (s->ench_mask & REALMRUN_ENCH_FEAR) out->penalty_fear += 1;
    if (s->ench_mask & REALMRUN_ENCH_CHAOS) out->penalty_chaos += 1;
    if (s->ench_mask & REALMRUN_ENCH_CURSE) out->bonus_morale_fear -= 1;
}

void realmrun_game_terrain_token_at(const realmrun_game *g, unsigned x, unsigned y, char *out, size_t cap)
{
    if (out && cap > 0) out[0] = '\0';
    if (!g || !g->map || !out || cap == 0) return;
    if (!realmrun_map_in_map(g->map, x, y)) return;

    const uint8_t *cell = realmrun_map_cell(g->map, x, y);
    if (!cell) return;
    if (city_index_at_tile(g, x, y) < 0 && (cell[REALMRUN_CELL_STRUCTURE] & 0x40u) != 0) {
        snprintf(out, cap, "%s", "Forest");
        return;
    }
    if (g->terrain_len < 6u) return;

    unsigned cnt = (unsigned)g->terrain_blob[0] |
		   ((unsigned)g->terrain_blob[1] << 8);
    unsigned slot = (unsigned)(cell[0] & 0x1Fu);
    size_t offset = 6u + (size_t)slot * 9u;
    if (cnt == 0 || cnt > 22u || slot >= cnt || g->terrain_len < offset + 9u) return;

    const uint8_t *tag = g->terrain_blob + offset;
    char lower[10];
    size_t len = 0;
    while (len < 9u && tag[len]) {
        unsigned ch = tag[len];
        if (ch < 33u || ch > 126u) return;
        lower[len++] = (char)((ch >= 'A' && ch <= 'Z') ? ch + ('a' - 'A') : ch);
    }
    if (len == 0u || len >= 9u) return;
    lower[len] = '\0';

    static const struct {
        const char *token, *tags[5];
    } match[] = {
        {NULL, {"water", "wtr", "dngwtr", "shore", "river"}},
        {"Forest", {"forest", "wood", NULL, NULL, NULL}},
        {"Hills", {"hil", NULL, NULL, NULL, NULL}},
        {"Marsh", {"marsh", "swamp", NULL, NULL, NULL}},
        {"Desert", {"dsrt", "dst", "desert", NULL, NULL}},
        {"Ice", {"ice", NULL, NULL, NULL, NULL}},
        {"Dungeon", {"dng", "cav", "cit", "dung", NULL}},
        {NULL, {"plain", "floor", "pln", "grass", NULL}},
    };
    const char *token = NULL;
    for (size_t i = 0; i < sizeof(match) / sizeof(match[0]) && !token; i++) {
        for (size_t j = 0; j < 5 && match[i].tags[j]; j++) {
            const char *kw = match[i].tags[j];
            size_t kl = strlen(kw);
            int hit = 0;
            for (const char *p = lower; *p; p++) {
                if ((p == lower || p[-1] == '_' || p[-1] == '-') &&
                    strncmp(p, kw, kl) == 0) {
                    hit = 1;
                    break;
                }
            }
            if (!hit) continue;
            if (!(token = match[i].token)) return;
            break;
        }
    }

    if (token) len = strlen(token);
    else if (len > 8u) len = 8u;
    if (len >= cap) len = cap - 1u;
    memcpy(out, token ? token : (const char *)tag, len);
    out[len] = '\0';
}

void realmrun_game_build_combat_stack(const realmrun_game *g,
                                      const realmrun_stack *s,
                                      realmrun_combat_stack *out)
{
    if (!out) return;
    if (!s) {
        realmrun_combat_stack_init(out);
        return;
    }
    build_combat_stack(g, s, out);
}

/* P3-COMBAT-STRATEGIC-EFFECTS: fold one battle-fought combat unit's persistent
 * aftermath onto its live stack unit (see game.h for the measured magnitudes).
 * Pure per-unit state copy, no game context needed. */
void realmrun_game_unit_apply_battle(realmrun_unit *live,
                                     const realmrun_combat_unit *fought)
{
    if (!live || !fought) return;
    live->medal_rank = (uint8_t)fought->medal_rank;
    if (fought->paralyzed_ever) {
        /* Permanent Movement -3 (measured); floor at 1 keeps the army mobile
         * and never RAISES a low rating, and this turn's remaining points are
         * capped to the new rating (?) documented choice. */
        if (live->move_max > 3) live->move_max = (uint16_t)(live->move_max - 3);
        else if (live->move_max > 1) live->move_max = 1;
        if (live->move_points > live->move_max)
            live->move_points = live->move_max;
    }
    if (fought->cursed) live->blessed = 0; /* "removing a medal & blessing" */
    /* P3-STRATEGIC-POISON-DISEASE: the measured permanent stat drops (Poison
     * Str-1 per landing, Disease Hits-1 per landing) accumulate onto the live
     * unit's runtime-only carriers, clamped at the int8-safe floor — the
     * battle copy floors Strength/Hits at 1, so anything below the floor
     * bound has no further in-game effect. */
    if (fought->poison_str_lost) {
        int nd = (int)live->strength_delta - fought->poison_str_lost;
        if (nd < REALMRUN_GAME_UNIT_DELTA_FLOOR) nd = REALMRUN_GAME_UNIT_DELTA_FLOOR;
        live->strength_delta = (int8_t)nd;
    }
    if (fought->disease_hits_lost) {
        int nd = (int)live->hits_delta - fought->disease_hits_lost;
        if (nd < REALMRUN_GAME_UNIT_DELTA_FLOOR) nd = REALMRUN_GAME_UNIT_DELTA_FLOOR;
        live->hits_delta = (int8_t)nd;
    }
}

/* Compact a live stack in place to keep only the units whose matching combat
 * unit survived (alive==1), preserving order and per-unit state, and notifying
 * the side's quest table (`realmrun_quest_hero_died`, F-16 `quest-communism`)
 * if any hero unit perished. Returns the new count. */
static int apply_survivors(realmrun_game *g, realmrun_stack *s,
			   const realmrun_combat_stack *cs, const uint8_t *perm,
			   uint8_t *out_alive_mask)
{
    uint8_t alive_orig[REALMRUN_COMBAT_MAX_UNITS] = {0};
    if (out_alive_mask) *out_alive_mask = 0u;
    for (int i = 0; i < cs->count; i++) {
        int orig_u = perm ? (int)perm[i] : i;
        if (orig_u < 0 || orig_u >= s->count) continue;
        if (cs->units[i].alive) {
	    int paralyzed = g && cs->units[i].paralyzed_ever;
	    uint16_t old_cap = paralyzed
		? effective_unit_moves(g, s->side, s->units[orig_u].move_max, s->ench_mask) : 0u;
	    uint16_t old_mp = s->units[orig_u].move_points;
	    realmrun_game_unit_apply_battle(&s->units[orig_u], &cs->units[i]);
	    if (paralyzed && effective_unit_moves(g, s->side, s->units[orig_u].move_max, s->ench_mask) == 0u &&
		old_cap > 0u && old_mp < old_cap)
		s->spent_zero_cap |= (uint8_t)(1u << orig_u);
	    alive_orig[orig_u] = 1;
	    if (out_alive_mask && orig_u < REALMRUN_STACK_MAX_UNITS)
		*out_alive_mask |= (uint8_t)(1u << (unsigned)orig_u);
        } else if (g && cs->units[i].is_hero &&
                   s->side >= 1 && s->side < g->side_count) {
	    int hid = realmrun_game_unit_hero_id(g, s->units[orig_u].kind);
	    if (hid < 0 && s->units[orig_u].kind >= REALMRUN_GAME_HERO_KIND_BASE)
		hid = (int)(s->units[orig_u].kind - REALMRUN_GAME_HERO_KIND_BASE);
	    if (hid < 0) hid = (int)s->units[orig_u].kind;
            (void)realmrun_quest_hero_died(&g->quests[s->side], hid,
                                           g->codepatch);
        }
    }
    uint8_t new_valid = 0u;
    uint8_t kept_spent = 0u;
    int w = 0;
    for (int j = 0; j < s->count; j++) {
        if (!alive_orig[j]) continue;
        realmrun_move_type umt;
        if (resolve_game_unit_move_type(g, s, j, &umt)) {
            s->unit_move_types[w] = (uint8_t)umt;
            new_valid |= (uint8_t)(1u << w);
        } else {
            s->unit_move_types[w] = 0u;
        }
        kept_spent |= (uint8_t)(((s->spent_zero_cap >> j) & 1u) << w);
        s->units[w++] = s->units[j];
    }
    s->unit_move_types_valid = new_valid;
    s->spent_zero_cap = kept_spent;
    s->count = w;
    if (w > 0) realmrun_game_recompute_stack_move_type(g, s);
    return w;
}

static realmrun_err attack_vs_stack(realmrun_game *g, int attacker_stack_index,
    unsigned target_x, unsigned target_y, int def_idx, realmrun_rng *rng,
    realmrun_game_attack_result *out_result, int defer_atk_fog)
{
    if (out_result) memset(out_result, 0, sizeof(*out_result));

    /* --- validate everything before mutating any live state --- */
    if (!g || !rng || !g->map) return REALMRUN_E_INVALID;
    if (g->current < 1 || g->current >= g->side_count) return REALMRUN_E_INVALID;

    realmrun_stack *atk = realmrun_stack_at(&g->stacks, attacker_stack_index);
    if (!atk || atk->side != g->current || atk->count <= 0) return REALMRUN_E_INVALID;

    if (target_x >= g->map->width || target_y >= g->map->height) return REALMRUN_E_INVALID;

    int dx = (int)target_x - (int)atk->x;
    int dy = (int)target_y - (int)atk->y;
    if (dx < -1 || dx > 1 || dy < -1 || dy > 1 || (dx == 0 && dy == 0))
        return REALMRUN_E_INVALID; /* must be an 8-neighbour of a different tile */

    if (def_idx < 0) return REALMRUN_E_INVALID; /* undefended: capture/move, not attack */
    realmrun_stack *def = realmrun_stack_at(&g->stacks, def_idx);
    if (!def || def->side == g->current || def->x != target_x || def->y != target_y || def->count <= 0)
        return REALMRUN_E_INVALID;

    uint8_t atk_old_mt = (uint8_t)atk->move_type;
    uint8_t def_old_mt = (uint8_t)def->move_type;
    int atk_side = atk->side;
    int def_side = def->side;
    unsigned atk_old_sight = realmrun_game_stack_sight(g, atk);
    unsigned def_old_sight = realmrun_game_stack_sight(g, def);
    unsigned atk_old_x = atk->x, atk_old_y = atk->y;
    unsigned def_old_x = def->x, def_old_y = def->y;

    /* --- resolve (automatic buffers; no heap, no live-state mutation yet) --- */
    realmrun_combat_stack cat, cdef;
    build_combat_stack(g, atk, &cat);
    build_combat_stack(g, def, &cdef);

    int city_idx = city_index_at_tile(g, target_x, target_y);
    realmrun_combat_env env;
    memset(&env, 0, sizeof(env));
    realmrun_game_terrain_token_at(g, target_x, target_y, env.terrain, sizeof(env.terrain));
    if (city_idx >= 0) {
        env.in_city = 1;
        env.city_defence = g->cities.cities[city_idx].defence;
    }

    uint8_t atk_perm[REALMRUN_COMBAT_MAX_UNITS], def_perm[REALMRUN_COMBAT_MAX_UNITS];
    realmrun_combat_sort_w3dlr(&cat, atk_perm);
    realmrun_combat_sort_w3dlr(&cdef, def_perm);
    realmrun_combat_result cr;
    realmrun_err e = realmrun_combat_resolve_cfg(
        &cat, &cdef, &env, g->rules, g->codepatch, rng, NULL, 0, NULL, &cr);
    if (e != REALMRUN_OK) return e; /* only on NULL/empty, already ruled out */

    /* --- apply the outcome to the live stacks --- */
    uint8_t atk_alive_mask;
    int atk_left = apply_survivors(g, atk, &cat, atk_perm, &atk_alive_mask);
    int def_left = apply_survivors(g, def, &cdef, def_perm, NULL);
    /* Free the destroyed stack FIRST, so the undefended-city test below no longer
     * sees the emptied defender slot. */
    if (atk_left == 0) {
        realmrun_stack_free(&g->stacks, attacker_stack_index);
        atk = NULL;
    }
    if (def_left == 0) realmrun_stack_free(&g->stacks, def_idx);
    if (atk_left > 0) {
        atk->ench_mask &= ~REALMRUN_ENCH_INVISIBLE;
        realmrun_game_recompute_stack_move_type(g, atk);
    }
    int def_relocated = 0;
    int def_stranded_killed = 0;
    if (def_left > 0) {
        realmrun_game_recompute_stack_move_type(g, def);
        if (def->move_type != def_old_mt) {
	    def_stranded_killed = relocate_stranded(g, def_idx);
	    def_relocated = 1;
        }
    }

    int atk_relocated = 0, atk_stranded_killed = 0;
    atk = atk_left > 0 ? realmrun_stack_at(&g->stacks, attacker_stack_index) : NULL;
    /* Intentional stranding-before-capture contract (tests/test_game_attack.c:1052-1102):
     * attackers that lose flight over impassable water during combat must relocate
     * or drown before advancing into the cleared city. */
    if (atk && atk->count > 0 && atk->move_type != atk_old_mt) {
        atk_stranded_killed = relocate_stranded(g, attacker_stack_index);
        atk = realmrun_stack_at(&g->stacks, attacker_stack_index);
        atk_relocated = 1;
    }

    int captured = 0;
    int city_defended = 0;
    if (cr.outcome == REALMRUN_COMBAT_ATTACKER_WINS && city_idx >= 0) {
        const realmrun_city *c = &g->cities.cities[city_idx];
        for (unsigned y = c->y; y <= c->y + 1u && !city_defended; y++)
            for (unsigned x = c->x; x <= c->x + 1u && !city_defended; x++)
                city_defended = foreign_stack_at(g, g->current, x, y) >= 0;
    }
    if (cr.outcome == REALMRUN_COMBAT_ATTACKER_WINS && atk && atk->count > 0 && city_idx >= 0 &&
        /* Recheck adjacency after stranding relocation (relocate_stranded may have moved atk >1 tile away). */
        tile_chebyshev_dist(atk->x, atk->y, target_x, target_y) <= 1u &&
        g->cities.cities[city_idx].side != g->current &&
        !city_defended) {
        int can_enter = 1;
        int ground_embarked = 0;
        if (atk->move_type == REALMRUN_MOVE_NAVAL) {
	    if (realmrun_stack_naval_kind(atk) != 0)
		can_enter = 0;
	    else
		ground_embarked = 1;
        }
        if (can_enter && realmrun_game_capture_city(g, city_idx, g->current) == REALMRUN_OK) {
	    if (ground_embarked) {
		atk->move_type = REALMRUN_MOVE_LAND;
		realmrun_game_recompute_stack_move_type(g, atk);
	    }
	    realmrun_stack_set_pos(atk, target_x, target_y);
	    realmrun_fog_reveal(&g->fog, g->current, target_x, target_y, realmrun_game_stack_sight(g, atk));
	    captured = 1;
        }
    }

    if (g->fog.bits != NULL) {
        if ((!defer_atk_fog || captured) && (atk_left == 0 || atk_relocated || captured ||
	    (atk && (atk->x != atk_old_x || atk->y != atk_old_y ||
                     atk->move_type != atk_old_mt || realmrun_game_stack_sight(g, atk) != atk_old_sight)))) {
	    move_stack_fog(g, atk_side, atk_old_x, atk_old_y, atk_old_sight, atk);
        }
        const realmrun_stack *def_after = realmrun_stack_at_const(&g->stacks, def_idx);
        if (def_left == 0 || def_relocated || (def_after && (def_after->move_type != def_old_mt ||
			   realmrun_game_stack_sight(g, def_after) != def_old_sight))) {
	    move_stack_fog(g, def_side, def_old_x, def_old_y, def_old_sight, def_after);
        }
    }

    if (out_result) {
        int atk_surv = cr.attacker_survivors - atk_stranded_killed;
        int def_surv = cr.defender_survivors - def_stranded_killed;
        if (atk_surv < 0) atk_surv = 0;
        if (def_surv < 0) def_surv = 0;
        out_result->outcome            = cr.outcome;
        out_result->attacker_survivors = atk_surv;
        out_result->attacker_alive_mask = atk_stranded_killed ? 0u : atk_alive_mask;
        out_result->defender_survivors = def_surv;
        out_result->rounds             = cr.rounds;
        out_result->city_captured      = captured;
    }
    return REALMRUN_OK;
}

static int visible_foreign_stack_at(const realmrun_game *g, int side, unsigned x, unsigned y)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (!s || s->count <= 0 || s->side == side || s->x != x || s->y != y) continue;
        int allied = realmrun_game_sides_allied(g, side, s->side);
        if (realmrun_game_stack_visible_to(g, s, side, allied))
            return i;
    }
    return -1;
}

realmrun_err realmrun_game_attack(realmrun_game *g, int attacker_stack_index, unsigned target_x, unsigned target_y,
    realmrun_rng *rng, realmrun_game_attack_result *out_result)
{
    if (out_result) memset(out_result, 0, sizeof(*out_result));
    if (!g || !rng || !g->map) return REALMRUN_E_INVALID;
    realmrun_stack *atk = realmrun_stack_at(&g->stacks, attacker_stack_index);
    if (!atk || realmrun_stack_move_points(atk) == 0u) return REALMRUN_E_INVALID;
    realmrun_stack saved = *atk;
    spend_game_stack_mp(g, atk, 1u);
    realmrun_err err = attack_vs_stack(g, attacker_stack_index, target_x, target_y, visible_foreign_stack_at(g, g->current, target_x, target_y),
        rng, out_result, 0);
    if (err != REALMRUN_OK) *atk = saved;
    return err;
}

static int visible_live_stack_at_tile(const realmrun_game *g, int viewer_side, unsigned x, unsigned y, int except_idx);

static uint16_t siege_reposition_cost(const realmrun_game *g, const realmrun_move_cost_table *mct,
    int slot0, int atk_idx, const realmrun_stack *atk, int ci, unsigned px, unsigned py)
{
    if (px >= g->map->width || py >= g->map->height || tile_chebyshev_dist(atk->x, atk->y, px, py) != 1u) return REALMRUN_COST_IMPASSABLE;
    int pci = city_index_at_tile(g, px, py);
    if ((pci >= 0 && pci != ci && g->cities.cities[pci].side != atk->side) || (g->fog.bits && !realmrun_fog_visible(&g->fog, g->current, px, py)) ||
        visible_live_stack_at_tile(g, g->current, px, py, atk_idx) >= 0) return REALMRUN_COST_IMPASSABLE;
    /* Forbid naval staging on other/friendly cities; allow temporary target-city staging when passable (tests/test_game_attack.c:1290-1323). */
    if (pci >= 0 && pci != ci && atk->move_type == REALMRUN_MOVE_NAVAL) return REALMRUN_COST_IMPASSABLE;
    uint16_t cost = game_move_cost(g, mct, slot0, (realmrun_move_type)atk->move_type, px, py);
    if (atk->move_type == REALMRUN_MOVE_NAVAL && cost == 0u) return REALMRUN_COST_IMPASSABLE;
    if (pci >= 0 && g->cities.cities[pci].side == atk->side &&
        atk->move_type != REALMRUN_MOVE_NAVAL && cost == REALMRUN_COST_IMPASSABLE)
        cost = 1u;
    return cost < realmrun_stack_move_points(atk) ? cost : REALMRUN_COST_IMPASSABLE;
}

realmrun_err realmrun_game_attack_siege(realmrun_game *g, int ai, unsigned tx, unsigned ty, realmrun_rng *rng, realmrun_game_attack_result *out)
{
    if (!g || !rng || !g->map) {
        if (out) memset(out, 0, sizeof(*out));
        return REALMRUN_E_INVALID;
    }
    realmrun_stack *atk = realmrun_stack_at(&g->stacks, ai);
    if (atk && realmrun_stack_move_points(atk) == 0u) {
        if (out) memset(out, 0, sizeof(*out));
        return REALMRUN_E_INVALID;
    }
    realmrun_stack orig;
    int have = (atk && atk->count > 0);
    if (have) {
        orig = *atk;
        spend_game_stack_mp(g, atk, 1u);
    }
    realmrun_game_attack_result res;
    int di = visible_foreign_stack_at(g, g->current, tx, ty);
    int ds = -1;
    if (di >= 0) {
        const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, di);
        if (d) {
            if (realmrun_game_sides_allied(g, g->current, d->side)) {
                if (have) *atk = orig;
                if (out) memset(out, 0, sizeof(*out));
                return REALMRUN_E_INVALID;
            }
            ds = d->side;
        }
    }
    realmrun_err err = attack_vs_stack(g, ai, tx, ty, di, rng, &res, 0);
    if (err != REALMRUN_OK) {
        if (have) *atk = orig;
        if (out) *out = res;
        return err;
    }
    atk = realmrun_stack_at(&g->stacks, ai);
    int live = (atk && atk->count > 0) ? atk->count : 0;
    int evacuated = (res.attacker_survivors > live) ? (res.attacker_survivors - live) : 0;
    int ci = city_index_at_tile(g, tx, ty);
    if (!atk || res.outcome != REALMRUN_COMBAT_ATTACKER_WINS || res.city_captured || ci < 0 || g->cities.cities[ci].side == g->current) {
        if (out) *out = res;
        return REALMRUN_OK;
    }

    const realmrun_city *c = &g->cities.cities[ci];
    unsigned vx = tx, vy = ty;
    unsigned sx = atk->x, sy = atk->y, ss = realmrun_game_stack_sight(g, atk);
    unsigned vis_x = sx, vis_y = sy, vis_s = ss;
    unsigned hx = sx, hy = sy;
    realmrun_move_cost_table mct;
    int slot0 = init_move_costs(g, &mct);

    while (atk && atk->count > 0 && c->side != g->current && !res.city_captured) {
        if (realmrun_stack_move_points(atk) == 0u) break;
        unsigned ox = atk->x, oy = atk->y;
        unsigned nx = 0u, ny = 0u;
        int td = -1;
        unsigned ax = ox, ay = oy;
        uint16_t best = REALMRUN_COST_IMPASSABLE;
        int rep = 0;

        for (unsigned y = c->y; y <= c->y + 1u; y++) {
	    for (unsigned x = c->x; x <= c->x + 1u; x++) {
		if (x >= g->map->width || y >= g->map->height) continue;
		int ri;
		for (ri = 0; ri < REALMRUN_STACK_POOL; ri++) {
		    const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, ri);
		    /* Intentionally engage only initial defender side ds so bystander or allied garrisons are never drawn into unintended war (see test_siege_skips_allied_defender). */
		    if (!d || d->count <= 0 || d->side != ds || d->x != x || d->y != y) continue;
		    int allied = realmrun_game_sides_allied(g, g->current, d->side);
		    if (realmrun_game_stack_visible_to(g, d, g->current, allied)) break;
		}
		if (ri == REALMRUN_STACK_POOL) continue;
		if (tile_chebyshev_dist(ox, oy, x, y) == 1u) {
		    nx = x; ny = y;
		    rep = 0;
		    td = ri;
		    break;
		}
		uint16_t cc = REALMRUN_COST_IMPASSABLE;
		unsigned cx = vx, cy = vy;
		if (tile_chebyshev_dist(vx, vy, x, y) == 1u)
		    cc = siege_reposition_cost(g, &mct, slot0, ai, atk, ci, vx, vy);
		for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
		    if (dx == 0 && dy == 0) continue;
		    unsigned px = x + (unsigned)dx, py = y + (unsigned)dy;
		    uint16_t cost = siege_reposition_cost(g, &mct, slot0, ai, atk, ci, px, py);
		    if (cost < cc) {
			cc = cost;
			cx = px; cy = py;
		    }
		}
		if (cc < best) {
		    nx = x; ny = y;
		    ax = cx; ay = cy;
		    best = cc;
		    rep = 1;
		    td = ri;
		}
	    }
	    if (td >= 0 && !rep) break;
        }
        if (td < 0) break;

        realmrun_stack prev = *atk;
        if (rep) {
            if (game_live_stack_at_tile(g, ax, ay, ai) >= 0) {
                /* Paid bump on unseen reposition blocker: spend step MP, stay put, stop siege. */
                spend_game_stack_mp(g, atk, best);
                break;
            }
	    realmrun_stack_set_pos(atk, ax, ay);
	    spend_game_stack_mp(g, atk, best);
        }
        if (realmrun_stack_move_points(atk) == 0u) {
            *atk = prev;
	    break;
        }
        spend_game_stack_mp(g, atk, 1u);

        realmrun_game_attack_result step;
        int aci = city_index_at_tile(g, atk->x, atk->y);
        int on_temp_city = (aci >= 0 && g->cities.cities[aci].side != atk->side);
        err = attack_vs_stack(g, ai, nx, ny, td, rng, &step, on_temp_city);
        if (err != REALMRUN_OK) {
            *atk = prev;
	    break;
        }
        atk = realmrun_stack_at(&g->stacks, ai);
        int next_live = (atk && atk->count > 0) ? atk->count : 0;
        int step_evac = (step.attacker_survivors > next_live) ? (step.attacker_survivors - next_live) : 0;
        evacuated += step_evac;
        int cc = (atk && atk->count > 0) ? city_index_at_tile(g, atk->x, atk->y) : -1;
        int temp_city_pos = (atk && atk->count > 0 && !step.city_captured &&
                             cc >= 0 && g->cities.cities[cc].side != atk->side);
        if (atk && atk->count > 0 && !temp_city_pos) {
            hx = atk->x; hy = atk->y;
        }
        if (g->fog.bits && !temp_city_pos) {
            if (rep || !atk || atk->count <= 0 || atk->x != vis_x || atk->y != vis_y || realmrun_game_stack_sight(g, atk) != vis_s)
                move_stack_fog(g, g->current, vis_x, vis_y, vis_s, atk);
            if (atk && atk->count > 0) {
                vis_x = atk->x; vis_y = atk->y; vis_s = realmrun_game_stack_sight(g, atk);
            } else {
                vis_s = 0u;
            }
        }
        res.rounds += step.rounds;
        res.outcome = step.outcome;
        res.attacker_survivors = evacuated + next_live;
        res.defender_survivors = step.defender_survivors;
        res.city_captured = step.city_captured;
        vx = nx; vy = ny;
        if (step.outcome != REALMRUN_COMBAT_ATTACKER_WINS) break;
    }

    if ((!atk || atk->count <= 0) && g->fog.bits && vis_s > 0u)
        refresh_fog_square(g, g->current, vis_x, vis_y, vis_s);
    if (atk && atk->count > 0 && !res.city_captured) {
        int ec = city_index_at_tile(g, atk->x, atk->y);
        if (ec >= 0 && g->cities.cities[ec].side != atk->side) {
	    int lost = 0;
	    if (tile_chebyshev_dist(atk->x, atk->y, hx, hy) <= 1u && game_live_stack_at_tile(g, hx, hy, ai) < 0) {
		realmrun_stack_set_pos(atk, hx, hy);
		lost = relocate_stranded(g, ai);
	    } else {
		realmrun_move_cost_table rc;
		int r0 = init_move_costs(g, &rc);
		lost = evacuate_stack_from_tile(g, ai, &rc, r0, 1);
	    }
	    if (lost > 0) {
		res.attacker_survivors -= lost;
		if (res.attacker_survivors < 0) res.attacker_survivors = 0;
	    }
	    atk = realmrun_stack_at(&g->stacks, ai);
	    if (g->fog.bits) {
                move_stack_fog(g, g->current, vis_x, vis_y, vis_s, atk);
                if (atk && atk->count > 0) {
                    vis_x = atk->x; vis_y = atk->y; vis_s = realmrun_game_stack_sight(g, atk);
                }
            }
        }
    }
    if (atk && atk->count > 0 && g->fog.bits && (atk->x != vis_x || atk->y != vis_y))
        move_stack_fog(g, atk->side, vis_x, vis_y, vis_s, atk);
    if (out) *out = res;
    return REALMRUN_OK;
}

/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------ */
/* Explicit naval embark / debark (P2-NAVAL-EMBARK-UI)                  */
/* ------------------------------------------------------------------ */

/* The naval water layer is reached explicitly, not just implicitly by a stack
 * finding itself on a water tile: a land army inside a port city boards onto
 * the adjacent open water (move_type -> NAVAL, the stack then sails at the
 * measured per-slot naval costs and renders as the warship), and a naval
 * stack at a port's pier lands back onto the city tile (move_type -> LAND).
 * (?) Original port rules (which cities count as ports, whether siege engines
 * may board, whether beach landings outside ports exist) are not measured
 * yet; this implements the documented realmrun choice: every city footprint
 * adjacent to passable water is a port, any land stack may board, and
 * debark targets a friendly/neutral port city tile only. */

static int game_live_stack_at_tile(const realmrun_game *g,
                                   unsigned x, unsigned y, int except_idx)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (i != except_idx && s->used && s->count > 0 &&
            s->x == x && s->y == y)
            return i;
    }
    return -1;
}

enum { CITY_INDEX_LOOKUP = -2 };

static uint16_t game_move_cost_with_city(const realmrun_game *g, const realmrun_move_cost_table *t, int slot0,
    realmrun_move_type mt, unsigned x, unsigned y, int ci)
{
    const realmrun_map *m = g ? g->map : NULL;
    if (slot0 && mt != REALMRUN_MOVE_NAVAL && t && (unsigned)mt < REALMRUN_MOVE_TYPE_COUNT &&
        realmrun_map_in_map(m, x, y)) {
        const uint8_t *cell = realmrun_map_cell(m, x, y);
        if (cell && (cell[REALMRUN_CELL_STRUCTURE] & 0x3Fu) == REALMRUN_STRUCT_CITY &&
            (ci == CITY_INDEX_LOOKUP ? city_index_at_tile(g, x, y) : ci) < 0) {
            uint16_t b = t->enter[mt][cell[0] & 0x1Fu];
            if ((cell[REALMRUN_CELL_STRUCTURE] & 0x40u) && mt == REALMRUN_MOVE_LAND && b != REALMRUN_COST_IMPASSABLE && b < 3u)
                b = 3u;
            return b;
        }
    }
    return slot0 ? realmrun_move_tile_cost_slot0(t, mt, m, x, y) : realmrun_move_tile_cost(t, mt, m, x, y);
}

static uint16_t game_move_cost(const realmrun_game *g, const realmrun_move_cost_table *t, int slot0,
    realmrun_move_type mt, unsigned x, unsigned y)
{
    return game_move_cost_with_city(g, t, slot0, mt, x, y, CITY_INDEX_LOOKUP);
}

static int visible_live_stack_at_tile(const realmrun_game *g, int viewer_side,
                                      unsigned x, unsigned y, int except_idx)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        if (i == except_idx) continue;
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, i);
        if (!st || st->count <= 0 || st->x != x || st->y != y) continue;
        if (st->side == viewer_side) return i;
        int allied = realmrun_game_sides_allied(g, viewer_side, st->side);
        if (realmrun_game_stack_visible_to(g, st, viewer_side, allied)) return i;
    }
    return -1;
}

realmrun_err realmrun_game_stack_embark(realmrun_game *g,
                                        const realmrun_move_cost_table *t,
                                        int slot0, int stack_idx)
{
    if (!g || !t || !g->map || stack_idx < 0 || stack_idx >= REALMRUN_STACK_POOL)
        return REALMRUN_E_INVALID;
    realmrun_stack *s = realmrun_stack_at(&g->stacks, stack_idx);
    if (!s || s->count <= 0 || s->count > REALMRUN_STACK_MAX_UNITS ||
        s->move_type != REALMRUN_MOVE_LAND || s->side != g->current ||
        s->side < 1 || s->side >= g->side_count || !g->sides[s->side].active)
        return REALMRUN_E_INVALID;
    int port_ci = city_index_at_tile(g, s->x, s->y);
    if (port_ci < 0 ||
        (g->cities.cities[port_ci].side != s->side &&
         g->cities.cities[port_ci].side != REALMRUN_SIDE_NEUTRAL))
        return REALMRUN_E_INVALID;
    if (realmrun_stack_move_points(s) == 0u)
        return REALMRUN_E_INVALID;

    /* Cheapest adjacent open water tile (8-neighbour, off any city footprint,
     * clear of visible stacks) becomes the pier tile. */
    int best_dx = 0, best_dy = 0;
    uint16_t best = REALMRUN_COST_IMPASSABLE;
    realmrun_move_cost_table gmct; int gs0 = init_move_costs(g, &gmct);
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            if (dx == 0 && dy == 0) continue;
            int nx = (int)s->x + dx, ny = (int)s->y + dy;
            if (!map_in_i(g->map, nx, ny))
                continue;
            int vis = !g->fog.bits || realmrun_fog_visible(&g->fog, s->side, (unsigned)nx, (unsigned)ny);
            int adj_ci = vis ? city_index_at_tile(g, (unsigned)nx, (unsigned)ny)
                             : city_record_at_tile(g, (unsigned)nx, (unsigned)ny);
            if (adj_ci >= 0 ||
                visible_live_stack_at_tile(g, s->side, (unsigned)nx, (unsigned)ny, stack_idx) >= 0)
                continue;
	    uint16_t c = game_move_cost(g, t, slot0, REALMRUN_MOVE_NAVAL, (unsigned)nx, (unsigned)ny);
            if (gs0 && !game_tile_passable(g, &gmct, gs0, REALMRUN_MOVE_NAVAL, (unsigned)nx, (unsigned)ny)) continue;
            if (c == REALMRUN_COST_IMPASSABLE || c == 0u) continue;
            if (best == REALMRUN_COST_IMPASSABLE || c < best) {
                best = c;
                best_dx = dx;
                best_dy = dy;
            }
        }
    }
    if (best == REALMRUN_COST_IMPASSABLE)
        return REALMRUN_E_NOT_FOUND; /* port without boardable adjacent water */
    if (realmrun_stack_move_points(s) < best)
        return REALMRUN_E_INVALID; /* cannot afford the boarding step */

    uint8_t resolved_mt[REALMRUN_STACK_MAX_UNITS];
    for (int u = 0; u < s->count && u < REALMRUN_STACK_MAX_UNITS; u++) {
        realmrun_move_type umt;
        if (resolve_game_unit_move_type(g, s, u, &umt) != 1 || umt == REALMRUN_MOVE_NAVAL)
            return REALMRUN_E_INVALID;
        resolved_mt[u] = (uint8_t)umt;
    }
    unsigned dest_x = (unsigned)((int)s->x + best_dx), dest_y = (unsigned)((int)s->y + best_dy);
    /* Intentional paid-bump contract (game.h:831-833, tested in test_embark.c): cannot stack onto an unseen unit and must not fail free (0 MP). Spending the step MP and staying put is the designed fog-of-war bump (discovering an unseen blocker requires paying movement, never a free probe). */
    if (game_live_stack_at_tile(g, dest_x, dest_y, stack_idx) >= 0) {
        spend_game_stack_mp(g, s, best);
        return REALMRUN_OK;
    }
    unsigned old_x = s->x, old_y = s->y, old_sight = realmrun_game_stack_sight(g, s);
    memcpy(s->unit_move_types, resolved_mt, (size_t)s->count);
    s->unit_move_types_valid = game_stack_valid_mask(s->count);
    s->move_type = REALMRUN_MOVE_NAVAL;
    realmrun_stack_set_pos(s, dest_x, dest_y);
    spend_game_stack_mp(g, s, best);
    if (g->fog.bits) move_stack_fog(g, s->side, old_x, old_y, old_sight, s);
    return REALMRUN_OK;
}

realmrun_err realmrun_game_stack_debark(realmrun_game *g,
                                        const realmrun_move_cost_table *t,
                                        int slot0, int stack_idx)
{
    if (!g || !t || !g->map || stack_idx < 0 || stack_idx >= REALMRUN_STACK_POOL)
        return REALMRUN_E_INVALID;
    realmrun_stack *s = realmrun_stack_at(&g->stacks, stack_idx);
    if (!s || s->count <= 0 || s->move_type != REALMRUN_MOVE_NAVAL ||
        s->side != g->current || s->side < 1 || s->side >= g->side_count ||
        !g->sides[s->side].active)
        return REALMRUN_E_INVALID;
    if (realmrun_stack_naval_kind(s) != 0) return REALMRUN_E_INVALID;
    if (realmrun_stack_move_points(s) == 0u)
        return REALMRUN_E_INVALID;

    realmrun_stack preview = *s;
    preview.move_type = REALMRUN_MOVE_LAND;
    realmrun_game_recompute_stack_move_type(g, &preview);
    realmrun_move_type land_mt = (realmrun_move_type)preview.move_type;

    /* The quay is the cheapest adjacent footprint tile clear of visible
     * stacks, tracked separately for neutral and own-side cities.
     * (?) Own tie-break (P2-NAVAL-AI-L3): NEUTRAL quays are preferred over
     * own-side quays when both adjoin the stack, so a debark is an actionable
     * landing rather than an accidental homecoming — the original preference
     * is unmeasured. The preference is affordability-aware: an own quay is
     * only used when the neutral one alone exceeds the stack's move points. */
    unsigned n_x = 0u, n_y = 0u, o_x = 0u, o_y = 0u;
    uint16_t n_best = REALMRUN_COST_IMPASSABLE;
    uint16_t o_best = REALMRUN_COST_IMPASSABLE;
    realmrun_move_cost_table gmct; int gs0 = init_move_costs(g, &gmct);
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        /* City ownership/razed state is public strategic map state (matches
         * ai_predict_debark_city and test_embark); only unit stacks are fog-gated. */
        if (c->razed || (c->side != s->side && c->side != REALMRUN_SIDE_NEUTRAL))
            continue; /* landing in a foreign port is an attack, not a debark */
        const int neutral = (c->side == REALMRUN_SIDE_NEUTRAL);
        for (unsigned ty = c->y; ty <= c->y + 1u; ty++) {
            for (unsigned tx = c->x; tx <= c->x + 1u; tx++) {
                int cdx = (int)tx - (int)s->x;
                int cdy = (int)ty - (int)s->y;
                if (cdx < -1 || cdx > 1 || cdy < -1 || cdy > 1 ||
                    (cdx == 0 && cdy == 0))
                    continue;
                if (tx >= g->map->width || ty >= g->map->height ||
                    tx > UINT16_MAX || ty > UINT16_MAX)
                    continue;
                if (visible_live_stack_at_tile(g, s->side, tx, ty, stack_idx) >= 0)
                    continue;
		uint16_t cc = game_move_cost(g, t, slot0, land_mt, tx, ty);
		int own_land = (c->side == s->side && land_mt != REALMRUN_MOVE_NAVAL);
		if (own_land && cc == REALMRUN_COST_IMPASSABLE) cc = 1u;
		if (gs0 && !own_land && !game_tile_passable(g, &gmct, gs0, land_mt, tx, ty)) continue;
		if (cc == REALMRUN_COST_IMPASSABLE || cc == 0u) continue;
                uint16_t *pb = neutral ? &n_best : &o_best;
                if (*pb == REALMRUN_COST_IMPASSABLE || cc < *pb) {
                    *pb = cc;
                    if (neutral) { n_x = tx; n_y = ty; }
                    else         { o_x = tx; o_y = ty; }
                }
            }
        }
    }
    uint16_t mp = realmrun_stack_move_points(s);
    int use_neutral = n_best != REALMRUN_COST_IMPASSABLE &&
                      (o_best == REALMRUN_COST_IMPASSABLE ||
                       n_best <= mp || o_best > mp);
    uint16_t best = use_neutral ? n_best : o_best;
    unsigned best_x = use_neutral ? n_x : o_x;
    unsigned best_y = use_neutral ? n_y : o_y;
    if (best == REALMRUN_COST_IMPASSABLE)
        return REALMRUN_E_NOT_FOUND; /* no reachable friendly/neutral port pier */
    if (realmrun_stack_move_points(s) < best)
        return REALMRUN_E_INVALID; /* cannot afford the landing step */

    /* Intentional paid-bump contract (game.h:831-833, tested in test_embark.c): cannot stack onto an unseen unit and must not fail free (0 MP). Spending the step MP and staying put is the designed fog-of-war bump (discovering an unseen blocker requires paying movement, never a free probe). */
    if (game_live_stack_at_tile(g, best_x, best_y, stack_idx) >= 0) {
        spend_game_stack_mp(g, s, best);
        return REALMRUN_OK;
    }

    unsigned old_x = s->x, old_y = s->y;
    unsigned old_sight = realmrun_game_stack_sight(g, s);
    s->move_type = REALMRUN_MOVE_LAND;
    realmrun_game_recompute_stack_move_type(g, s);
    realmrun_stack_set_pos(s, best_x, best_y);
    spend_game_stack_mp(g, s, best);
    move_stack_fog(g, s->side, old_x, old_y, old_sight, s);
    return REALMRUN_OK;
}

void realmrun_game_recompute_stack_move_type(const realmrun_game *g, realmrun_stack *s)
{
    if (!g || !s || !s->used || s->count <= 0 || s->count > REALMRUN_STACK_MAX_UNITS) return;

    realmrun_move_type first_mt = REALMRUN_MOVE_LAND;
    int all_same = 1;
    int have_first = 0;
    uint8_t valid = 0u;
    for (int i = 0; i < s->count; i++) {
        realmrun_move_type innate_mt = REALMRUN_MOVE_LAND;
        if (!resolve_game_unit_move_type(g, s, i, &innate_mt)) {
            s->unit_move_types[i] = 0u;
            all_same = 0;
            continue;
        }
        uint8_t k = s->units[i].kind;
        realmrun_move_type mt;
        if (k >= REALMRUN_GAME_HERO_KIND_BASE) {
	    mt = (innate_mt == REALMRUN_MOVE_FLYING)
		     ? REALMRUN_MOVE_FLYING : REALMRUN_MOVE_LAND;
        } else if (!g->lookup && g->arms && (size_t)k < g->arm_count) {
	    realmrun_unit_spec sp;
	    realmrun_unit_spec_from_arm(&g->arms[k], g->codepatch, &sp);
	    mt = sp.move_type;
	    if (mt == REALMRUN_MOVE_NAVAL &&
                (s->move_type != REALMRUN_MOVE_NAVAL || innate_mt != REALMRUN_MOVE_NAVAL))
		mt = REALMRUN_MOVE_LAND;
        } else {
	    mt = innate_mt;
        }
        s->unit_move_types[i] = (uint8_t)mt;
        valid |= (uint8_t)(1u << i);
        if (!have_first) {
            first_mt = mt;
            have_first = 1;
        } else if (mt != first_mt) {
            all_same = 0;
        }
    }
    s->unit_move_types_valid = valid;

    if (s->move_type == REALMRUN_MOVE_NAVAL) return;
    if ((s->ench_mask & REALMRUN_ENCH_FLY) != 0u) {
        s->move_type = REALMRUN_MOVE_FLYING;
        return;
    }
    s->move_type = all_same ? (int)first_mt : REALMRUN_MOVE_LAND;
}


static realmrun_err merge_stack_tail(realmrun_game *g, const realmrun_move_cost_table *t,
    int slot0, int dst, int src, int take, int update_src_fog)
{
    if (!g || dst == src || take <= 0) return REALMRUN_E_INVALID;
    realmrun_stack *d = realmrun_stack_at(&g->stacks, dst);
    realmrun_stack *s = realmrun_stack_at(&g->stacks, src);
    if (!d || !s || d->side != s->side || d->count <= 0 || s->count <= 0 ||
        take > s->count || d->count > REALMRUN_STACK_MAX_UNITS || take > REALMRUN_STACK_MAX_UNITS - d->count) return REALMRUN_E_INVALID;

    int keep = s->count - take;
    realmrun_stack part = {.used = 1, .side = s->side, .x = d->x, .y = d->y,
        .move_type = s->move_type, .summoned = s->summoned, .ench_mask = s->ench_mask, .count = take};
    part.spent_zero_cap = (uint8_t)((s->spent_zero_cap >> keep) & game_stack_valid_mask(take));
    for (int i = 0; i < take; i++) {
        realmrun_move_type umt;
        if (!resolve_game_unit_move_type(g, s, keep + i, &umt)) return REALMRUN_E_INVALID;
        part.unit_move_types[i] = (uint8_t)umt;
        part.units[i] = s->units[keep + i];
    }
    part.unit_move_types_valid = game_stack_valid_mask(part.count);
    realmrun_game_recompute_stack_move_type(g, &part);

    if ((d->move_type == REALMRUN_MOVE_NAVAL) != (part.move_type == REALMRUN_MOVE_NAVAL)) return REALMRUN_E_INVALID;
    if (d->move_type == REALMRUN_MOVE_NAVAL) {
        int dk = realmrun_stack_naval_kind(d);
        int pk = realmrun_stack_naval_kind(&part);
        if (dk < 0 || pk < 0 || dk != pk) return REALMRUN_E_INVALID;
    }

    int mixed = (d->move_type == REALMRUN_MOVE_LAND && part.move_type == REALMRUN_MOVE_FLYING) ||
        (d->move_type == REALMRUN_MOVE_FLYING && part.move_type == REALMRUN_MOVE_LAND);
    realmrun_stack next = *d;
    next.spent_zero_cap = (uint8_t)((d->spent_zero_cap & game_stack_valid_mask(d->count)) |
        (part.spent_zero_cap << d->count));
    for (int i = 0; i < next.count; i++) {
        realmrun_move_type umt;
        if (!resolve_game_unit_move_type(g, d, i, &umt)) return REALMRUN_E_INVALID;
        next.unit_move_types[i] = (uint8_t)umt;
    }
    for (int i = 0; i < part.count; i++) {
        next.unit_move_types[next.count] = part.unit_move_types[i];
        next.units[next.count++] = part.units[i];
    }
    next.unit_move_types_valid = game_stack_valid_mask(next.count);
    next.summoned = d->summoned && part.summoned;
    next.ench_mask = realmrun_ench_merge(d->ench_mask, part.ench_mask);
    if (mixed) {
        next.move_type = REALMRUN_MOVE_LAND;
        next.ench_mask &= ~REALMRUN_ENCH_FLY;
    }
    realmrun_game_recompute_stack_move_type(g, &next);
    int nk = realmrun_stack_naval_kind(&next);
    if (next.move_type == REALMRUN_MOVE_NAVAL ? nk < 0 : nk != 0)
        return REALMRUN_E_INVALID;
    if (next.move_type == REALMRUN_MOVE_NAVAL && (d->x != s->x || d->y != s->y) &&
        friendly_naval_tile_blocked(&g->stacks, d->side, d->x, d->y, nk, next.count, dst))
        return REALMRUN_E_INVALID;

    realmrun_move_cost_table lmct;
    const realmrun_move_cost_table *ct = t;
    int cs0 = slot0;
    if (!ct && g->map) { cs0 = init_move_costs(g, &lmct); ct = &lmct; }
    int mci = city_index_at_tile(g, d->x, d->y);
    int own_city = (mci >= 0 && g->cities.cities[mci].side == d->side);
    int enemy_city = mci >= 0 && !own_city && g->cities.cities[mci].side != REALMRUN_SIDE_NEUTRAL;
    if (enemy_city) return REALMRUN_E_INVALID;
    if (g->map && ct && (enemy_city ||
        (!(next.move_type != REALMRUN_MOVE_NAVAL && own_city) &&
         !game_tile_passable(g, ct, cs0, (realmrun_move_type)next.move_type, d->x, d->y))))
        return REALMRUN_E_INVALID;
    if (g->map && t != NULL) {
        realmrun_move_cost_table gmct;
        int gs0 = init_move_costs(g, &gmct);
        if (gs0 && !(next.move_type != REALMRUN_MOVE_NAVAL && own_city) &&
            !game_tile_passable(g, &gmct, gs0, (realmrun_move_type)next.move_type, d->x, d->y))
            return REALMRUN_E_INVALID;
    }

    int side = d->side;
    int dn = d->count;
    uint32_t dm = d->ench_mask;
    uint32_t pm = part.ench_mask;
    int was_fly = (d->move_type == REALMRUN_MOVE_FLYING || part.move_type == REALMRUN_MOVE_FLYING);
    uint8_t dmt = d->move_type, smt = s->move_type;
    unsigned ds = realmrun_game_stack_sight(g, d);
    unsigned sx = s->x, sy = s->y, ss = realmrun_game_stack_sight(g, s);

    *d = next;

    uint32_t move_bits = REALMRUN_ENCH_HASTE | REALMRUN_ENCH_HASTE_BONUS_MASK | REALMRUN_ENCH_SLOW | REALMRUN_ENCH_MOVE_PEN_MASK;
    for (int i = 0; i < d->count; i++) {
        uint32_t old_mask = (i < dn) ? dm : pm;
        if ((old_mask & move_bits) != (d->ench_mask & move_bits)) {
	    uint16_t old_cap = effective_unit_moves(g, side, d->units[i].move_max, old_mask);
	    uint16_t new_cap = effective_unit_moves(g, side, d->units[i].move_max, d->ench_mask);
	    if (new_cap < old_cap) apply_unit_cap_drop(d, i, old_cap, new_cap, 0);
        }
    }

    if (keep == 0) {
        realmrun_stack_free(&g->stacks, src);
    } else {
        s->count = keep;
        s->spent_zero_cap &= game_stack_valid_mask(keep);
        realmrun_game_recompute_stack_move_type(g, s);
    }
    if (g->fog.bits) {
        unsigned ns = realmrun_game_stack_sight(g, d);
        const realmrun_stack *rest = realmrun_stack_at_const(&g->stacks, src);
        if ((was_fly && d->move_type != REALMRUN_MOVE_FLYING) || d->move_type != dmt || ns != ds)
	    move_stack_fog(g, side, d->x, d->y, ds > ns ? ds : ns, d);
        if (update_src_fog && (!rest || rest->move_type != smt || realmrun_game_stack_sight(g, rest) != ss))
	    move_stack_fog(g, side, sx, sy, ss, rest);
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_game_merge_stacks(realmrun_game *g, const realmrun_move_cost_table *t, int slot0, int dst, int src)
{
    if (!g || dst == src) return REALMRUN_E_INVALID;
    const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, dst);
    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, src);
    if (!d || !s || d->side != s->side || d->side != g->current ||
        d->side < 1 || d->side >= g->side_count || !g->sides[d->side].active ||
        d->count <= 0 || s->count <= 0 || d->x != s->x || d->y != s->y)
        return REALMRUN_E_INVALID;
    return merge_stack_tail(g, t, slot0, dst, src, s->count, 1);
}

static int stack_tile_conflict(const realmrun_game *g, int idx)
{
    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, idx);
    if (!s || s->count <= 0) return 0;
    int ci = city_index_at_tile(g, s->x, s->y);
    if (ci >= 0) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (!c->razed && c->side != s->side && c->side != REALMRUN_SIDE_NEUTRAL)
            return 1;
    }
    if (foreign_stack_at(g, s->side, s->x, s->y) >= 0) return 1;
    if (s->move_type == REALMRUN_MOVE_NAVAL) {
        int nk = realmrun_stack_naval_kind(s);
        if (nk < 0 || friendly_naval_tile_blocked(&g->stacks, s->side, s->x, s->y, nk, s->count, idx))
            return 1;
    } else if (has_friendly_naval_at(&g->stacks, s->side, s->x, s->y, idx)) {
        return 1;
    }
    return 0;
}

int realmrun_game_split_stack(realmrun_game *g, int idx, int n)
{
    if (!g) return -1;
    realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
    if (!s || s->side != g->current || s->side < 1 || s->side >= g->side_count ||
        !g->sides[s->side].active || s->count <= 0 || s->count > REALMRUN_STACK_MAX_UNITS)
        return -1;
    if (s->move_type == REALMRUN_MOVE_NAVAL && realmrun_stack_naval_kind(s) < 0)
        return -1;
    int side = s->side;
    unsigned x = s->x, y = s->y, os = realmrun_game_stack_sight(g, s);
    realmrun_stack saved = *s;
    int ni = realmrun_stack_split(&g->stacks, idx, n);
    if (ni < 0) return -1;
    realmrun_stack *split = realmrun_stack_at(&g->stacks, ni);
    realmrun_game_recompute_stack_move_type(g, s);
    realmrun_game_recompute_stack_move_type(g, split);
    int sk = realmrun_stack_naval_kind(s);
    int pk = realmrun_stack_naval_kind(split);
    if ((s->move_type == REALMRUN_MOVE_NAVAL ? sk < 0 : sk != 0) ||
        (split->move_type == REALMRUN_MOVE_NAVAL ? pk < 0 : pk != 0)) {
        *s = saved;
        realmrun_stack_free(&g->stacks, ni);
        return -1;
    }
    if (stack_tile_conflict(g, idx) || stack_tile_conflict(g, ni)) {
        *s = saved;
        realmrun_stack_free(&g->stacks, ni);
        return -1;
    }
    if (g->map) {
        realmrun_move_cost_table mct;
        int slot0 = init_move_costs(g, &mct);
        int ci = city_index_at_tile(g, x, y);
        int own_city = (ci >= 0 && g->cities.cities[ci].side == side);
        const realmrun_stack *parts[] = {s, split};
        for (int i = 0; i < 2; i++) {
	    const realmrun_stack *st = parts[i];
	    if (!(own_city && st->move_type != REALMRUN_MOVE_NAVAL) &&
	        !game_tile_passable(g, &mct, slot0, (realmrun_move_type)st->move_type, x, y)) {
                *s = saved;
		realmrun_stack_free(&g->stacks, ni);
		return -1;
	    }
        }
    }
    if (g->fog.bits && side >= 1) {
        unsigned ms = realmrun_game_stack_sight(g, s);
        unsigned ns = realmrun_game_stack_sight(g, split);
        if (ns > ms) ms = ns;
        if (ms < os) refresh_fog_square(g, side, x, y, os);
        realmrun_fog_reveal(&g->fog, side, x, y, ms);
    }
    return ni;
}

/* Save / restore (our own versioned LE binary format, ARM64-safe)      */
/* ------------------------------------------------------------------ */

static const uint8_t SAVE_MAGIC[4] = {'R', 'R', 'G', 'S'};

/* fixed per-record sizes (see game.h save format notes) */
#define STACK_HDR_BYTES 18u
#define UNIT_REC_BYTES  11u /* move_points(2)+move_max(2)+7x u8 */
#define CITY_REC_BYTES  (4 + 2 + 2 + 1 + 1 + 1 + 1 + 1 + 4 + 4 + 4 + 1 + \
                         (REALMRUN_SCN_NAME + 1) + \
                         (REALMRUN_CITY_PROD_SLOTS * REALMRUN_CITY_TAG_MAX))

static int used_stack_count(const realmrun_game *g)
{
    int n = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++)
        if (realmrun_stack_at_const(&g->stacks, i)) n++;
    return n;
}

static uint16_t vector_queue_count(const realmrun_game *g)
{
    uint16_t n = 0;
    for (int q = 0; q < REALMRUN_VECTOR_QUEUE_MAX; q++)
        if (g->vector_queue[q].active) n++;
    return n;
}

size_t realmrun_game_save_size(const realmrun_game *g)
{
    if (!g) return 0;
    size_t sz = 4 /*magic*/ + 2 /*version*/;
    sz += 2 /*side_count*/ + 4 /*turn*/ + 4 /*current*/;
    sz += (size_t)g->side_count * (1 + 4 + 4 + 5 + 1);
    sz += 4 * 8;                           /* rng state */
    sz += 4 + 4;                           /* fog w,h */
    sz += 6u * (size_t)g->side_count * g->fog.stride;
    sz += (size_t)g->side_count * (size_t)g->side_count;
    sz += 2 + (size_t)g->cities.count * CITY_REC_BYTES;
    sz += 2;                               /* stack used count */
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s) sz += STACK_HDR_BYTES + (size_t)s->count * UNIT_REC_BYTES;
    }
    sz += 1 + 4 * 4;                       /* v5: victory_cond */
    sz += 2u + (size_t)vector_queue_count(g) * 16u;
    sz += 2u + (g->terrain_len <= REALMRUN_TERRAIN_SIZE ? g->terrain_len : REALMRUN_TERRAIN_SIZE);

    return sz;
}

/* little-endian byte writer over a pre-sized buffer */
typedef struct { uint8_t *p; size_t pos; } wr;
static void w8(wr *w, uint8_t v)  { w->p[w->pos++] = v; }
static void w16(wr *w, uint16_t v){ w8(w, (uint8_t)v); w8(w, (uint8_t)(v >> 8)); }
static void w32(wr *w, uint32_t v){ w16(w, (uint16_t)v); w16(w, (uint16_t)(v >> 16)); }
static void w64(wr *w, uint64_t v){ w32(w, (uint32_t)v); w32(w, (uint32_t)(v >> 32)); }
static void wbuf(wr *w, const void *b, size_t n){ if (n) memcpy(w->p + w->pos, b, n); w->pos += n; }

static int save_stack_effective_move_type(const realmrun_game *g,
                                          const realmrun_stack *s,
                                          const realmrun_move_cost_table *mct,
                                          int slot0,
                                          int *out_mt,
                                          uint8_t *out_keep_fly)
{
    if (!g || !s || !out_mt || !out_keep_fly) return 0;
    *out_keep_fly = 0u;
    if (s->move_type < REALMRUN_MOVE_LAND || s->move_type >= REALMRUN_MOVE_TYPE_COUNT ||
        s->count < 0 || s->count > REALMRUN_STACK_MAX_UNITS)
        return 0;
    int all_fly = 1, hero_fly_upgrade = 0, hero_fly_downgrade = 0, other_non_fly = 0;
    for (int u = 0; u < s->count; u++) {
        realmrun_move_type umt;
        if (resolve_game_unit_move_type(g, s, u, &umt) != 1 ||
            (s->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE && umt == REALMRUN_MOVE_NAVAL) ||
            (s->move_type != REALMRUN_MOVE_NAVAL && umt == REALMRUN_MOVE_NAVAL))
            return 0;
        if (!g->lookup && g->arms && s->units[u].kind < REALMRUN_GAME_HERO_KIND_BASE &&
            (size_t)s->units[u].kind < g->arm_count) {
            realmrun_unit_spec sp;
            realmrun_unit_spec_from_arm(&g->arms[s->units[u].kind], g->codepatch, &sp);
            realmrun_move_type exp = (sp.move_type == REALMRUN_MOVE_NAVAL &&
                (s->move_type != REALMRUN_MOVE_NAVAL || umt != REALMRUN_MOVE_NAVAL))
                ? REALMRUN_MOVE_LAND : sp.move_type;
            if (umt != exp)
                return 0;
        }
        int downgraded_hero = 0;
        if (s->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE && g->heroes) {
            size_t hidx = (size_t)(s->units[u].kind - REALMRUN_GAME_HERO_KIND_BASE);
            if (hidx < g->hero_count) {
                int has_cached = (s->unit_move_types_valid & (uint8_t)(1u << u)) != 0u;
                if (umt == REALMRUN_MOVE_FLYING &&
                    (!has_cached || s->unit_move_types[u] == REALMRUN_MOVE_LAND)) {
                    hero_fly_upgrade = 1;
                } else if (umt == REALMRUN_MOVE_LAND &&
                           has_cached && s->unit_move_types[u] == REALMRUN_MOVE_FLYING) {
                    hero_fly_downgrade = 1;
                    downgraded_hero = 1;
                }
            }
        }
        if (umt != REALMRUN_MOVE_FLYING) {
            all_fly = 0;
            if (!downgraded_hero) other_non_fly = 1;
        }
    }
    int eff_mt = s->move_type;
    if (s->count > 0 && s->move_type != REALMRUN_MOVE_NAVAL) {
        int exp_mt = ((s->ench_mask & REALMRUN_ENCH_FLY) != 0u || all_fly)
            ? REALMRUN_MOVE_FLYING : REALMRUN_MOVE_LAND;
        if (s->move_type != exp_mt) {
            /* Serialize innate hero flight changes made before stack movement is recomputed. */
            if (s->move_type == REALMRUN_MOVE_LAND &&
                exp_mt == REALMRUN_MOVE_FLYING &&
                (s->ench_mask & REALMRUN_ENCH_FLY) == 0u &&
                hero_fly_upgrade) {
                eff_mt = REALMRUN_MOVE_FLYING;
            } else if (s->move_type == REALMRUN_MOVE_FLYING &&
                       exp_mt == REALMRUN_MOVE_LAND &&
                       (s->ench_mask & REALMRUN_ENCH_FLY) == 0u &&
                       hero_fly_downgrade && !other_non_fly) {
                int ci = city_index_at_tile(g, s->x, s->y);
                /* Own-city terrain bypass only (tests/test_game.c:3013). */
                int own = (ci >= 0 && g->cities.cities[ci].side == s->side);
                int land_ok = !mct || own || game_tile_passable(g, mct, slot0, REALMRUN_MOVE_LAND, s->x, s->y);
                if (land_ok) {
                    eff_mt = REALMRUN_MOVE_LAND;
                } else {
                    /* Preserve cached FLYING over water so save succeeds and v14 load relocates. */
                    eff_mt = REALMRUN_MOVE_FLYING;
                    *out_keep_fly = 1u;
                }
            } else {
                return 0;
            }
        }
    }
    *out_mt = eff_mt;
    return 1;
}

realmrun_err realmrun_game_save(const realmrun_game *g, uint8_t *buf, size_t cap,
                                size_t *out_len)
{
    if (!g || !buf) return REALMRUN_E_INVALID;
    if (g->side_count < 2 || g->side_count > REALMRUN_GAME_MAX_SIDES)
        return REALMRUN_E_INVALID;
    if (g->current < -1 || g->current >= g->side_count)
        return REALMRUN_E_INVALID;
    if (g->current == -1 && first_player(g) >= 0)
        return REALMRUN_E_INVALID;
    if (g->current >= 0 && (g->current == 0 || !g->sides[g->current].active))
        return REALMRUN_E_INVALID;
    if (g->terrain_len > REALMRUN_TERRAIN_SIZE) return REALMRUN_E_INVALID;
    realmrun_move_cost_table mct;
    int have_trn = g->terrain_len > 0 &&
        realmrun_move_cost_table_from_terrain(&mct, g->terrain_blob, g->terrain_len);
    if (g->terrain_len > 0 && !have_trn) return REALMRUN_E_INVALID;
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (c->razed && (c->side != REALMRUN_SIDE_NEUTRAL || c->selected >= 0 || c->vector_to >= 0))
            return REALMRUN_E_INVALID;
    }
    int slot0 = g->map && have_trn;
    int eff_mts[REALMRUN_STACK_POOL] = {0};
    uint8_t keep_fly[REALMRUN_STACK_POOL] = {0};
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (!s) continue;
        if (s->side < 0 || s->side >= g->side_count ||
            (s->count > 0 && s->side > 0 && !g->sides[s->side].active))
            return REALMRUN_E_INVALID;
        if ((g->map && (s->x >= g->map->width || s->y >= g->map->height)) ||
            (g->fog.width > 0u && g->fog.height > 0u &&
             (s->x >= g->fog.width || s->y >= g->fog.height)))
            return REALMRUN_E_INVALID;
        int eff_mt = s->move_type;
        if (!save_stack_effective_move_type(g, s, slot0 ? &mct : NULL, slot0, &eff_mt, &keep_fly[i]))
            return REALMRUN_E_INVALID;
        eff_mts[i] = eff_mt;
        if (eff_mt == REALMRUN_MOVE_NAVAL && s->count > 0 &&
            realmrun_stack_naval_kind(s) < 0)
            return REALMRUN_E_INVALID;
        if (s->count > 0 && stack_tile_conflict(g, i)) return REALMRUN_E_INVALID;
        if (slot0 && s->count > 0) {
            int ci = city_index_at_tile(g, s->x, s->y);
            /* Own-city terrain bypass only; neutral cities on impassable terrain are rejected (tests/test_game.c:3013). */
            int own = (ci >= 0 && g->cities.cities[ci].side == s->side);
            if (!(own && eff_mt != REALMRUN_MOVE_NAVAL) &&
                !game_tile_passable(g, &mct, slot0, (realmrun_move_type)eff_mt, s->x, s->y))
                return REALMRUN_E_INVALID;
        }
    }
    for (int q = 0; q < REALMRUN_VECTOR_QUEUE_MAX; q++) {
        const realmrun_vector_transit *vt = &g->vector_queue[q];
        if (!vt->active) continue;
        if (vt->kind >= REALMRUN_GAME_HERO_KIND_BASE) return REALMRUN_E_INVALID;
        if (vt->move_type == REALMRUN_MOVE_NAVAL && (!g->map || !slot0)) return REALMRUN_E_INVALID;
        if (!g->lookup && g->arms && (size_t)vt->kind < g->arm_count) {
            realmrun_unit_spec sp;
            realmrun_unit_spec_from_arm(&g->arms[vt->kind], g->codepatch, &sp);
            if ((int)vt->move_type != (int)sp.move_type) return REALMRUN_E_INVALID;
        }
    }
    size_t need = realmrun_game_save_size(g);
    if (cap < need) return REALMRUN_E_OVERRUN;

    wr w = { buf, 0 };
    wbuf(&w, SAVE_MAGIC, 4);
    w16(&w, REALMRUN_GAME_SAVE_VERSION);
    w16(&w, (uint16_t)g->side_count);
    w32(&w, (uint32_t)g->turn);
    w32(&w, (uint32_t)(int32_t)g->current);
    for (int s = 0; s < g->side_count; s++) {
        w8(&w, g->sides[s].active ? 1u : 0u);
        w32(&w, (uint32_t)g->sides[s].treasury);
        w32(&w, (uint32_t)g->sides[s].mana); /* v2: live mana pool */
        /* v8: per-side unit-bonus layer (P2-CAMPAIGN-REWARD-APPLY). */
        w8(&w, (uint8_t)g->sides[s].unit_bonus.strength);
        w8(&w, (uint8_t)g->sides[s].unit_bonus.hits);
        w8(&w, (uint8_t)g->sides[s].unit_bonus.view);
        w8(&w, (uint8_t)g->sides[s].unit_bonus.move);
        w8(&w, (uint8_t)g->sides[s].unit_bonus.production);
        w8(&w, (uint8_t)g->sides[s].applied_move_bonus);
    }
    uint64_t rng_state[REALMRUN_RNG_STATE_WORDS];
    realmrun_rng_save(&g->rng, rng_state);
    for (int i = 0; i < REALMRUN_RNG_STATE_WORDS; i++) w64(&w, rng_state[i]);

    w32(&w, g->fog.width);
    w32(&w, g->fog.height);
    size_t fog_bytes = (size_t)g->side_count * 2u * g->fog.stride;
    if (g->fog.bits) {
        wbuf(&w, g->fog.bits, fog_bytes);
        wbuf(&w, g->fog.own_bits ? g->fog.own_bits : g->fog.bits, fog_bytes);
    } else if (fog_bytes > 0u) {
        memset(w.p + w.pos, 0, fog_bytes); w.pos += fog_bytes;
        memset(w.p + w.pos, 0, fog_bytes); w.pos += fog_bytes;
    }
    size_t vis_off = (size_t)g->side_count * g->fog.stride;
    for (int side = 0; side < g->side_count; side++) {
        size_t side_off = (size_t)side * g->fog.stride;
        int active = side > 0 && g->sides[side].active;
        for (size_t i = 0; i < g->fog.stride; i++)
            w8(&w, active && g->spell_vis && g->fog.bits
                ? (g->spell_vis[side_off + i] & g->fog.bits[vis_off + side_off + i]) : 0u);
    }
    for (int side = 0; side < g->side_count; side++) {
        size_t side_off = (size_t)side * g->fog.stride;
        int active = side > 0 && g->sides[side].active;
        for (size_t i = 0; i < g->fog.stride; i++) {
            size_t off = side_off + i;
            w8(&w, active && g->legacy_vis && g->fog.bits
                ? (g->legacy_vis[off] & g->fog.bits[vis_off + off]) : 0u);
        }
    }

    for (int a = 0; a < g->side_count; a++) {
        for (int b = 0; b < g->side_count; b++) {
            size_t off = (size_t)a * (size_t)g->side_count + (size_t)b;
            uint8_t val = (a > 0 && b > 0 && a != b && g->sides[a].active &&
                           g->sides[b].active && g->fog.ally_matrix &&
                           g->fog.ally_matrix[off]) ? 1u : 0u;
            w8(&w, val);
        }
    }

    w16(&w, (uint16_t)g->cities.count);
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        w32(&w, (uint32_t)(int32_t)c->side);
        w16(&w, c->x);
        w16(&w, c->y);
        w8(&w, c->level);
        w8(&w, c->defence);
        w8(&w, c->income);
        w8(&w, c->style);
        w8(&w, (uint8_t)c->prod_count);
        w32(&w, (uint32_t)(int32_t)c->selected);
        w32(&w, (uint32_t)(int32_t)c->turns_left);
        w32(&w, (uint32_t)(int32_t)c->vector_to); /* v4: P1-CITY-OPS route */
        w8(&w, (uint8_t)(c->razed ? 1u : 0u));    /* v10: permanent raze */
        wbuf(&w, c->name, REALMRUN_SCN_NAME + 1);
        wbuf(&w, c->prod, REALMRUN_CITY_PROD_SLOTS * REALMRUN_CITY_TAG_MAX);
    }

    w16(&w, (uint16_t)used_stack_count(g));
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (!s) continue;
        w32(&w, (uint32_t)(int32_t)s->side);
        w16(&w, s->x);
        w16(&w, s->y);
        w32(&w, (uint32_t)(int32_t)eff_mts[i]);
        w8(&w, (uint8_t)s->count);
        w8(&w, (uint8_t)(s->summoned ? 1 : 0)); /* v3: Banish (58) target mark */
        w32(&w, s->ench_mask);
        for (int u = 0; u < s->count; u++) {
            w16(&w, s->units[u].move_points);
            w16(&w, s->units[u].move_max);
            w8(&w, s->units[u].kind);
            w8(&w, s->units[u].hits_bonus); /* v2: W3CP F-13 produced bonus */
            w8(&w, s->units[u].blessed ? 1 : 0); /* v6: temple army blessing */
            w8(&w, s->units[u].medal_rank); /* v7: battlefield medal rank */
            w8(&w, (uint8_t)s->units[u].strength_delta); /* v9: poison drop */
            w8(&w, (uint8_t)s->units[u].hits_delta);     /* v9: disease drop */
            realmrun_move_type umt = REALMRUN_MOVE_LAND;
            if (keep_fly[i]) umt = REALMRUN_MOVE_FLYING;
            else (void)resolve_game_unit_move_type(g, s, u, &umt);
            uint8_t spent = (s->spent_zero_cap & (uint8_t)(1u << u)) ? 0x80u : 0u;
            w8(&w, (uint8_t)umt | spent);
        }
    }

    /* v5 (P1-VICTORY): the active built-in condition round-trips. */
    w8(&w, (uint8_t)g->victory_cond.type);
    w32(&w, (uint32_t)g->victory_cond.turn_limit);
    w32(&w, (uint32_t)g->victory_cond.gold_amount);
    w32(&w, (uint32_t)g->victory_cond.cities_pct);
    w32(&w, (uint32_t)g->victory_cond.points_amount);

    w16(&w, vector_queue_count(g));
    for (int q = 0; q < REALMRUN_VECTOR_QUEUE_MAX; q++) {
        const realmrun_vector_transit *vt = &g->vector_queue[q];
        if (!vt->active) continue;
        w8(&w, vt->side);
        w8(&w, vt->kind);
        w8(&w, vt->hits_bonus);
        w8(&w, vt->move_type);
        w8(&w, vt->turns_left);
        w8(&w, vt->blessed ? 1u : 0u);
        w16(&w, vt->move_max);
        w16(&w, vt->src_city);
        w16(&w, vt->dst_city);
        w8(&w, vt->medal_rank > 4u ? 4u : vt->medal_rank);
        w8(&w, (uint8_t)vt->strength_delta);
        w8(&w, (uint8_t)vt->hits_delta);
        w8(&w, vt->retry_turns);
    }

    uint16_t tlen = (uint16_t)(g->terrain_len <= REALMRUN_TERRAIN_SIZE
				  ? g->terrain_len : REALMRUN_TERRAIN_SIZE);
    w16(&w, tlen);
    if (tlen) wbuf(&w, g->terrain_blob, tlen);

    if (out_len) *out_len = w.pos;
    return REALMRUN_OK;
}

/* bounded little-endian reader */
typedef struct { const uint8_t *p; size_t len, pos; int err; } rd;
static int rneed(rd *r, size_t n) { if (r->err || n > r->len - r->pos) { r->err = 1; return 0; } return 1; }
static uint8_t  r8(rd *r)  { if (!rneed(r, 1)) return 0; return r->p[r->pos++]; }
static uint16_t r16(rd *r) { uint16_t a = r8(r); return (uint16_t)(a | ((uint16_t)r8(r) << 8)); }
static uint32_t r32(rd *r) { uint32_t a = r16(r); return a | ((uint32_t)r16(r) << 16); }
static uint64_t r64(rd *r) { uint64_t a = r32(r); return a | ((uint64_t)r32(r) << 32); }
static void rbuf(rd *r, void *b, size_t n) { if (!rneed(r, n)) { if (n) memset(b, 0, n); return; } if (n) memcpy(b, r->p + r->pos, n); r->pos += n; }

#define REALMRUN_GAME_LEGACY_STACK_POOL 512

static void free_tmp_game(realmrun_game *g)
{
    if (!g) return;
    free(g->spell_vis);
    g->spell_vis = NULL;
    free(g->legacy_vis);
    g->legacy_vis = NULL;
    realmrun_fog_free(&g->fog);
}

/* Pre-v14 loads <= 512 stacks and splits each at most once (<= 1024 pool slots). */
_Static_assert(REALMRUN_GAME_LEGACY_STACK_POOL * 2 <= REALMRUN_STACK_POOL,
               "pre-v14 mixed naval split always fits in stack pool");
static realmrun_err split_legacy_mixed_stacks(realmrun_game *tmp)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        realmrun_stack *s = realmrun_stack_at(&tmp->stacks, i);
        if (!s || s->count <= 0 || s->move_type != REALMRUN_MOVE_NAVAL ||
            realmrun_stack_naval_kind(s) >= 0) continue;

        int keep = 0;
        uint8_t kept_spent = 0u;
        for (int u = 0; u < s->count; u++) {
            realmrun_stack *d = NULL;
            realmrun_move_type umt;
            if (!resolve_game_unit_move_type(tmp, s, u, &umt)) return REALMRUN_E_INVALID;
            if (umt == REALMRUN_MOVE_NAVAL) {
                for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                    realmrun_stack *cand = realmrun_stack_at(&tmp->stacks, j);
                    if (cand && cand != s && cand->side == s->side &&
                        cand->x == s->x && cand->y == s->y &&
                        cand->summoned == s->summoned && cand->ench_mask == s->ench_mask &&
                        cand->move_type == REALMRUN_MOVE_NAVAL && realmrun_stack_naval_kind(cand) == 1 &&
                        cand->count < REALMRUN_STACK_MAX_UNITS) {
                        d = cand;
                        break;
                    }
                }
            }
            if (d) {
                d->unit_move_types[d->count] = REALMRUN_MOVE_NAVAL;
                d->spent_zero_cap |= (uint8_t)(((s->spent_zero_cap >> u) & 1u) << d->count);
                d->units[d->count++] = s->units[u];
                d->unit_move_types_valid = game_stack_valid_mask(d->count);
            } else {
                s->units[keep] = s->units[u];
                kept_spent |= (uint8_t)(((s->spent_zero_cap >> u) & 1u) << keep);
                s->unit_move_types[keep++] = (uint8_t)umt;
            }
        }
        s->count = keep;
        s->spent_zero_cap = kept_spent;
        s->unit_move_types_valid = game_stack_valid_mask(s->count);
        if (s->count == 0) {
            realmrun_stack_free(&tmp->stacks, i);
            continue;
        }
        if (realmrun_stack_naval_kind(s) >= 0) continue;

        int si = realmrun_stack_spawn(&tmp->stacks, s->side, s->x, s->y, REALMRUN_MOVE_NAVAL);
        if (si < 0) return REALMRUN_E_OVERRUN;
        s = realmrun_stack_at(&tmp->stacks, i);
        realmrun_stack *d = realmrun_stack_at(&tmp->stacks, si);
        d->summoned = s->summoned;
        d->ench_mask = s->ench_mask;
        keep = 0;
        kept_spent = 0u;
        for (int u = 0; u < s->count; u++) {
            realmrun_move_type umt;
            if (!resolve_game_unit_move_type(tmp, s, u, &umt)) return REALMRUN_E_INVALID;
            if (umt == REALMRUN_MOVE_NAVAL) {
                d->unit_move_types[d->count] = REALMRUN_MOVE_NAVAL;
                d->spent_zero_cap |= (uint8_t)(((s->spent_zero_cap >> u) & 1u) << d->count);
                d->units[d->count++] = s->units[u];
                d->unit_move_types_valid = game_stack_valid_mask(d->count);
            } else {
                s->units[keep] = s->units[u];
                kept_spent |= (uint8_t)(((s->spent_zero_cap >> u) & 1u) << keep);
                s->unit_move_types[keep++] = (uint8_t)umt;
            }
        }
        s->count = keep;
        s->spent_zero_cap = kept_spent;
        s->unit_move_types_valid = game_stack_valid_mask(s->count);
        if (s->count == 0) realmrun_stack_free(&tmp->stacks, i);
    }
    return REALMRUN_OK;
}

static int hero_has_innate_flight(const realmrun_game_config *cfg, uint8_t kind)
{
    return cfg ? hero_pool_has_innate_flight(cfg->heroes, cfg->hero_count, cfg->codepatch, kind) : 0;
}

static void rebuild_v14_vis_from_planes(realmrun_game *g, int update_explored)
{
    if (!g || !g->fog.bits || g->fog.stride == 0) return;
    g->fog.gen++;
    size_t vis_off = (size_t)g->side_count * g->fog.stride;
    for (int s = 1; s < g->side_count; s++) {
        if (!g->sides[s].active) continue;
        size_t side_off = (size_t)s * g->fog.stride;
        uint8_t *be = g->fog.bits + side_off;
        uint8_t *bv = g->fog.bits + vis_off + side_off;
        const uint8_t *ov = g->fog.own_bits ? g->fog.own_bits + vis_off + side_off : NULL;
        const uint8_t *sp = g->spell_vis ? g->spell_vis + side_off : NULL;
        const uint8_t *leg = g->legacy_vis ? g->legacy_vis + side_off : NULL;
        for (size_t i = 0; i < g->fog.stride; i++) {
            uint8_t v = (uint8_t)((ov ? ov[i] : 0u) | (sp ? sp[i] : 0u) | (leg ? leg[i] : 0u));
            for (int k = 1; k < g->side_count; k++) {
                if (k != s && g->sides[k].active && g->fog.ally_matrix &&
                    g->fog.ally_matrix[(size_t)s * (size_t)g->side_count + (size_t)k] &&
                    g->fog.own_bits)
                    v |= g->fog.own_bits[vis_off + (size_t)k * g->fog.stride + i];
            }
            bv[i] = v;
            if (update_explored) be[i] |= v;
        }
    }
}

typedef struct {
    unsigned w, h;
    size_t npix;
    int16_t *cat;
    uint8_t *occ, *ncnt;
    size_t cursor[REALMRUN_MOVE_TYPE_COUNT];
    size_t *known[REALMRUN_MOVE_TYPE_COUNT];
    size_t known_n[REALMRUN_MOVE_TYPE_COUNT];
    size_t known_cap[REALMRUN_MOVE_TYPE_COUNT];
    int dfs_budget;
} reloc_ctx;

static void reloc_ctx_free(reloc_ctx *rc)
{
    if (!rc) return;
    free(rc->cat);
    free(rc->occ);
    free(rc->ncnt);
    rc->cat = NULL;
    rc->occ = NULL;
    rc->ncnt = NULL;
    for (int m = 0; m < REALMRUN_MOVE_TYPE_COUNT; m++) {
        free(rc->known[m]);
        rc->known[m] = NULL;
        rc->known_n[m] = 0;
        rc->known_cap[m] = 0;
    }
}

static int reloc_push_known(reloc_ctx *rc, int mt, size_t p)
{
    if (rc->known_n[mt] == rc->known_cap[mt]) {
        size_t ncap = rc->known_cap[mt] ? rc->known_cap[mt] * 2u : 64u;
        if (ncap > SIZE_MAX / sizeof(*rc->known[mt])) return 0;
        size_t *nptr = realloc(rc->known[mt], ncap * sizeof(*nptr));
        if (!nptr) return 0;
        rc->known[mt] = nptr;
        rc->known_cap[mt] = ncap;
    }
    rc->known[mt][rc->known_n[mt]++] = p;
    return 1;
}

static int reloc_tile_legal(const realmrun_game *g, const realmrun_move_cost_table *mct,
                            int slot0, int sside, int mt, unsigned x, unsigned y, int16_t ci)
{
    int naval = mt == REALMRUN_MOVE_NAVAL;
    const realmrun_city *c = ci < 0 ? NULL : &g->cities.cities[ci];
    if (c && !evacuation_city_allowed(c, sside, naval)) return 0;
    if (c && c->side == sside && !naval) return 1;
    uint16_t cost = game_move_cost_with_city(g, mct, slot0, (realmrun_move_type)mt, x, y, ci);
    return cost != REALMRUN_COST_IMPASSABLE && !(naval && cost == 0u);
}

static void reloc_pick(unsigned ox, unsigned oy, unsigned x, unsigned y,
                       int *found, uint64_t *best, unsigned *bx, unsigned *by)
{
    uint64_t dx = x > ox ? x - ox : ox - x, dy = y > oy ? y - oy : oy - y;
    uint64_t d = dx * dx + dy * dy;
    if (!*found || d < *best || (d == *best && (y < *by || (y == *by && x < *bx)))) {
        *best = d; *bx = x; *by = y; *found = 1;
    }
}

/* Linear-in-map-area load relocation: O(1) local rings (r<=16, exact finish to
 * r<=22), O(cities) open city scan, amortized O(W*H)-total-per-load monotonic
 * cursor + known passable tile pool (bounded by O(POOL)), and O(POOL) coloc scan. */
static int relocate_whole_stack_tile(realmrun_game *g, int si,
                                     const realmrun_move_cost_table *mct,
                                     int slot0, int allow_city_launch, reloc_ctx *rc)
{
    if (!g || !g->map || !mct || !rc) return 0;
    realmrun_stack *s = realmrun_stack_at(&g->stacks, si);
    if (!s || s->count <= 0) return 1;
    int mt = s->move_type;
    if (mt < 0 || mt >= REALMRUN_MOVE_TYPE_COUNT) return 0;
    int sside = s->side;
    unsigned ox = s->x, oy = s->y;
    int naval = mt == REALMRUN_MOVE_NAVAL;
    int nk = naval ? realmrun_stack_naval_kind(s) : 0;
    int ci = city_index_at_tile(g, ox, oy);

    if (allow_city_launch && naval && ci >= 0 &&
        launch_naval_from_port(g, si, mct, slot0, ci, 1)) return 1;

    unsigned rx, ry;
    if (find_open_adj_tile(g, mct, slot0, s, si, (realmrun_move_type)mt, &rx, &ry)) {
        realmrun_stack_set_pos(s, rx, ry);
        return 1;
    }

    if (!rc->cat) {
        unsigned mw = g->map->width, mh = g->map->height;
        if (mw > (unsigned)UINT16_MAX + 1u) mw = (unsigned)UINT16_MAX + 1u;
        if (mh > (unsigned)UINT16_MAX + 1u) mh = (unsigned)UINT16_MAX + 1u;
        if (!mw || !mh || (size_t)mw > SIZE_MAX / (size_t)mh) return 0;
        size_t npix = (size_t)mw * (size_t)mh;
        if (npix > SIZE_MAX / sizeof(int16_t)) return 0;
        rc->cat = malloc(npix * sizeof(*rc->cat));
        rc->occ = calloc(npix, 1u);
        rc->ncnt = calloc(npix, 1u);
        if (!rc->cat || !rc->occ || !rc->ncnt) { reloc_ctx_free(rc); return 0; }
        rc->w = mw; rc->h = mh; rc->npix = npix;
        for (size_t p = 0; p < npix; p++) rc->cat[p] = -1;
        for (int i = 0; i < g->cities.count; i++) {
            const realmrun_city *c = &g->cities.cities[i];
            if (c->razed) continue;
            for (unsigned y = c->y; y < mh && y <= c->y + 1u; y++)
                for (unsigned x = c->x; x < mw && x <= c->x + 1u; x++) {
                    size_t p = (size_t)y * mw + x;
                    if (rc->cat[p] < 0) rc->cat[p] = (int16_t)i;
                }
        }
    }
    unsigned w = rc->w, h = rc->h;
    int16_t *cat = rc->cat;
    uint8_t *occ = rc->occ, *ncnt = rc->ncnt;
    size_t op = (ox < w && oy < h) ? (size_t)oy * w + ox : rc->npix;
    enum { OCCUPIED = 1, FOREIGN = 2, FRIENDLY_NAVAL = 4, BLOCKS_NAVAL = 8 };
    for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
        const realmrun_stack *os = realmrun_stack_at_const(&g->stacks, j);
        if (j == si || !os || os->count <= 0 || os->x >= w || os->y >= h) continue;
        size_t p = (size_t)os->y * w + os->x;
        occ[p] |= OCCUPIED;
        if (os->side != sside) {
            occ[p] |= FOREIGN;
        } else if (os->move_type == REALMRUN_MOVE_NAVAL) {
            occ[p] |= FRIENDLY_NAVAL;
            if (realmrun_stack_naval_kind(os) != 1) {
                occ[p] |= BLOCKS_NAVAL;
            } else {
                int sum = (int)ncnt[p] + os->count;
                ncnt[p] = sum > 255 ? 255u : (uint8_t)sum;
            }
        } else {
            occ[p] |= BLOCKS_NAVAL;
        }
    }

    int open_found = 0, coloc_found = 0;
    unsigned open_x = 0, open_y = 0, coloc_x = 0, coloc_y = 0;
    uint64_t open_best = UINT64_MAX, coloc_best = UINT64_MAX;
    if (rc->cursor[mt] < rc->npix || rc->known_n[mt] > 0) {
        unsigned max_r = w > h ? w : h;
        if (ox > max_r) max_r = ox;
        if (oy > max_r) max_r = oy;
        unsigned lim_r = max_r < 22u ? max_r : 22u;
        for (unsigned r = 1u; r <= lim_r; r++) {
            if (open_found && (uint64_t)r * (uint64_t)r > open_best) break;
            if (!open_found && r > 16u) break;
            int x0 = (int)ox - (int)r, x1 = (int)ox + (int)r;
            int y0 = (int)oy - (int)r, y1 = (int)oy + (int)r;
            for (int edge = 0; edge < 4; edge++) {
                int row = edge < 2;
                int fixed = row ? (edge == 0 ? y0 : y1) : (edge == 2 ? x0 : x1);
                if (fixed < 0 || (unsigned)fixed >= (row ? h : w)) continue;
                int first = row ? x0 : y0 + 1, last = row ? x1 : y1 - 1;
                int limit = (int)(row ? w : h) - 1;
                if (last > limit) last = limit;
                for (int v = first < 0 ? 0 : first; v <= last; v++) {
                    unsigned x = (unsigned)(row ? v : fixed);
                    unsigned y = (unsigned)(row ? fixed : v);
                    size_t p = (size_t)y * w + x;
                    if (occ[p] || !reloc_tile_legal(g, mct, slot0, sside, mt, x, y, cat[p])) continue;
                    reloc_pick(ox, oy, x, y, &open_found, &open_best, &open_x, &open_y);
                }
            }
        }
    }
    if (!open_found) {
        for (int i = 0; i < g->cities.count; i++) {
            const realmrun_city *c = &g->cities.cities[i];
            if (c->razed || !evacuation_city_allowed(c, sside, naval)) continue;
            for (unsigned y = c->y; y < h && y <= c->y + 1u; y++) {
                for (unsigned x = c->x; x < w && x <= c->x + 1u; x++) {
                    size_t p = (size_t)y * w + x;
                    if (p == op || occ[p] || cat[p] != i) continue;
                    if (!reloc_tile_legal(g, mct, slot0, sside, mt, x, y, (int16_t)i)) continue;
                    reloc_pick(ox, oy, x, y, &open_found, &open_best, &open_x, &open_y);
                }
            }
        }
    }
    if (!open_found) {
        for (size_t k = 0; k < rc->known_n[mt]; k++) {
            size_t p = rc->known[mt][k];
            if (p == op || occ[p]) continue;
            reloc_pick(ox, oy, (unsigned)(p % w), (unsigned)(p / w),
                       &open_found, &open_best, &open_x, &open_y);
        }
    }
    if (!open_found) {
        while (rc->cursor[mt] < rc->npix) {
            size_t p = rc->cursor[mt]++;
            if (cat[p] >= 0) continue;
            unsigned x = (unsigned)(p % w), y = (unsigned)(p / w);
            if (!reloc_tile_legal(g, mct, slot0, sside, mt, x, y, -1)) continue;
            if (!reloc_push_known(rc, mt, p)) { rc->cursor[mt]--; break; }
            if (p != op && !occ[p]) { open_x = x; open_y = y; open_found = 1; break; }
        }
    }
    if (!open_found) {
        for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
            const realmrun_stack *os = realmrun_stack_at_const(&g->stacks, j);
            if (j == si || !os || os->count <= 0 || os->side != sside ||
                os->x >= w || os->y >= h || (os->x == ox && os->y == oy)) continue;
            unsigned x = os->x, y = os->y;
            size_t p = (size_t)y * w + x;
            if (occ[p] & FOREIGN) continue;
            int can_coloc = naval
                ? nk == 1 && !(occ[p] & BLOCKS_NAVAL) && s->count <= REALMRUN_STACK_MAX_UNITS &&
                  (int)ncnt[p] <= REALMRUN_STACK_MAX_UNITS - s->count
                : !(occ[p] & FRIENDLY_NAVAL);
            if (!can_coloc || !reloc_tile_legal(g, mct, slot0, sside, mt, x, y, cat[p])) continue;
            reloc_pick(ox, oy, x, y, &coloc_found, &coloc_best, &coloc_x, &coloc_y);
        }
    }
    for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
        const realmrun_stack *os = realmrun_stack_at_const(&g->stacks, j);
        if (j == si || !os || os->count <= 0 || os->x >= w || os->y >= h) continue;
        size_t p = (size_t)os->y * w + os->x;
        occ[p] = 0u;
        ncnt[p] = 0u;
    }
    if (open_found) {
        realmrun_stack_set_pos(s, open_x, open_y);
        return 1;
    }
    if (coloc_found) {
        realmrun_stack_set_pos(s, coloc_x, coloc_y);
        return 1;
    }
    return 0;
}

static int relocate_stack_on_load(realmrun_game *g, int si,
                                  const realmrun_move_cost_table *mct,
                                  int slot0, int leave, int allow_city_launch, reloc_ctx *rc)
{
    if (relocate_whole_stack_tile(g, si, mct, slot0, allow_city_launch, rc)) return 1;
    /* relocate_whole_stack_tile already checked reachable tiles for every free
     * or co-locatable tile legal for s->move_type (including LAND for any mixed
     * LAND+FLYING stack, since recompute_stack_move_type sets mixed stacks to
     * LAND) via local rings, city/stack scans, and the amortized map cursor.
     * Reaching here therefore proves no free or friendly non-naval land
     * tile exists to split ground units onto either; only partial merges into
     * existing stacks (e.g. ship capacity splits, pre-v14 tiles sharing with a
     * friendly ship, or offloading flyers to a flying stack over water) can
     * still succeed here, otherwise the caller falls back to rescue_relocate_dfs. */
    if (!g || !g->map || !mct) return 0;
    realmrun_stack *s = realmrun_stack_at(&g->stacks, si);
    int sside = s->side;
    unsigned ox = s->x, oy = s->y;
    int naval = s->move_type == REALMRUN_MOVE_NAVAL;
    int nk = naval ? realmrun_stack_naval_kind(s) : 0;
    int stay = !leave && !naval &&
        game_tile_passable(g, mct, slot0, REALMRUN_MOVE_FLYING, ox, oy);
    int grp = 0;
    if (!naval) {
        for (int u = 0; u < s->count; u++) {
            realmrun_move_type umt;
            if (resolve_game_unit_move_type(g, s, u, &umt) && umt == REALMRUN_MOVE_FLYING)
                move_unit_slot(g, s, u, grp++);
        }
    }
    int fn = stay ? grp : 0;
    for (int pass = 0; pass < 2; pass++) {
        uint8_t tried[REALMRUN_STACK_POOL] = {0};
        for (;;) {
            int best_j = -1;
            uint64_t best_d = UINT64_MAX;
            for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                if (j == si || tried[j]) continue;
                const realmrun_stack *os = realmrun_stack_at_const(&g->stacks, j);
                if (!os || os->count <= 0 || os->side != sside || (os->x == ox && os->y == oy) ||
                    os->count >= REALMRUN_STACK_MAX_UNITS || (os->move_type == REALMRUN_MOVE_NAVAL) != naval)
                    continue;
                if (pass == 0 && (os->ench_mask & REALMRUN_ENCH_DEBUFF_MASK) != 0u) continue;
                if (naval && (nk < 0 || realmrun_stack_naval_kind(os) != nk)) continue;
                int ci2 = city_index_at_tile(g, os->x, os->y);
                if (ci2 >= 0 && !evacuation_city_allowed(&g->cities.cities[ci2], sside, naval)) continue;
                if (foreign_stack_at(g, sside, os->x, os->y) >= 0) continue;
                uint64_t dx = os->x > ox ? os->x - ox : ox - os->x;
                uint64_t dy = os->y > oy ? os->y - oy : oy - os->y;
                uint64_t dist = dx * dx + dy * dy;
                if (dist < best_d) {
                    best_d = dist;
                    best_j = j;
                }
            }
            if (best_j < 0) break;
            tried[best_j] = 1;
            realmrun_stack *os = realmrun_stack_at(&g->stacks, best_j);
            s = realmrun_stack_at(&g->stacks, si);
            /* A successful tail merge can already change the source's move type. */
            realmrun_move_type prev_mt = (realmrun_move_type)s->move_type;
            int cap = REALMRUN_STACK_MAX_UNITS - os->count;
            int out = stay ? s->count - fn : s->count;
            if (out <= 0) return 1;
            int max_n = cap < out ? cap : out;
            int ok = 0;
            for (int n = max_n; n >= 1; n--) {
                if (merge_stack_tail(g, mct, slot0, best_j, si, n, 0) == REALMRUN_OK) {
                    ok = 1;
                    break;
                }
            }
            if (!ok && !stay && !naval) {
                for (int n = 0; n < cap && os->count < REALMRUN_STACK_MAX_UNITS; n++) {
                    s = realmrun_stack_at(&g->stacks, si);
                    if (!s || s->count <= 0) break;
                    int fi = -1;
                    for (int u = s->count - 1; u >= 0; u--) {
                        realmrun_move_type umt;
                        if (resolve_game_unit_move_type(g, s, u, &umt) && umt == REALMRUN_MOVE_FLYING) {
                            fi = u;
                            break;
                        }
                    }
                    if (fi < 0) break;
                    realmrun_stack saved = *s;
                    move_unit_slot(g, s, fi, s->count - 1);
                    if (merge_stack_tail(g, mct, slot0, best_j, si, 1, 0) != REALMRUN_OK) {
                        *s = saved;
                        break;
                    }
                }
            }
            s = realmrun_stack_at(&g->stacks, si);
            if (!s || s->count <= 0) return 1;
            realmrun_game_recompute_stack_move_type(g, s);
            if (!leave && game_tile_passable(g, mct, slot0, (realmrun_move_type)s->move_type, s->x, s->y))
                return 1;
            if ((realmrun_move_type)s->move_type != prev_mt &&
                relocate_whole_stack_tile(g, si, mct, slot0, allow_city_launch, rc))
                return 1;
            if (naval && s->move_type == REALMRUN_MOVE_NAVAL) nk = realmrun_stack_naval_kind(s);
            if (stay && s->count <= fn) return 1;
        }
    }
    return 0;
}

/* Bounded Kuhn augmenting-path re-seating: if relocation cannot place `si`
 * directly, swap `si` onto another stack `m`'s tile and re-seat `m` elsewhere
 * (pass 0 prefers already-moved stacks; pass 1 considers unmoved blockers).
 * `vis` tracks the active recursion path and is cleared on backtrack.
 * The shared DFS budget bounds the work. */
static int rescue_relocate_dfs(realmrun_game *g, int si,
                               const realmrun_move_cost_table *mct, int slot0,
                               uint8_t *moved, const uint8_t *m_launch,
                               uint8_t *vis, int depth, reloc_ctx *rc)
{
    if (!rc || depth > 8 || rc->dfs_budget <= 0) return 0;
    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, si);
    if (!s || s->count <= 0) return 1;
    int sside = s->side, scnt = s->count, smt = s->move_type;
    int naval = (smt == REALMRUN_MOVE_NAVAL);
    int snk = naval ? realmrun_stack_naval_kind(s) : 0;
    if (naval && snk < 0) return 0;
    unsigned sx = s->x, sy = s->y;
    vis[si] = 1;
    for (int pass = 0; pass < 2 && rc->dfs_budget > 0; pass++) {
        for (int m = 0; m < REALMRUN_STACK_POOL && rc->dfs_budget > 0; m++) {
            if (m == si || vis[m]) continue;
            if ((pass == 0) ? !moved[m] : moved[m]) continue;
            const realmrun_stack *ms = realmrun_stack_at_const(&g->stacks, m);
            if (!ms || ms->count <= 0 || (ms->x == sx && ms->y == sy)) continue;
            unsigned mx = ms->x, my = ms->y;
            int m_is_naval = (ms->move_type == REALMRUN_MOVE_NAVAL);
            int ci = city_index_at_tile(g, mx, my);
            if (ci >= 0 && !evacuation_city_allowed(&g->cities.cities[ci], sside, naval)) continue;
            if (!(ci >= 0 && g->cities.cities[ci].side == sside && !naval) &&
                !game_tile_passable(g, mct, slot0, (realmrun_move_type)smt, mx, my))
                continue;
            int blocked = 0, nsum = scnt;
            for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                if (j == si || j == m) continue;
                const realmrun_stack *os = realmrun_stack_at_const(&g->stacks, j);
                if (!os || os->count <= 0 || os->x != mx || os->y != my) continue;
                if (os->side != sside) { blocked = 1; break; }
                if (naval) {
                    if (os->move_type != REALMRUN_MOVE_NAVAL || snk != 1 ||
                        realmrun_stack_naval_kind(os) != 1 ||
                        os->count > REALMRUN_STACK_MAX_UNITS - nsum) { blocked = 1; break; }
                    nsum += os->count;
                } else if (os->move_type == REALMRUN_MOVE_NAVAL) {
                    blocked = 1; break;
                }
            }
            if (blocked) continue;
            rc->dfs_budget--;
            realmrun_stack_pool *snap = malloc(sizeof(*snap));
            if (!snap) { vis[si] = 0; return 0; }
            *snap = g->stacks;
            uint8_t prev_moved[REALMRUN_STACK_POOL];
            memcpy(prev_moved, moved, sizeof(prev_moved));
            int launch = m_launch[m] || (m_is_naval && ci >= 0);
            realmrun_stack_set_pos(realmrun_stack_at(&g->stacks, si), mx, my);
            moved[m] = 1;
            int ok = relocate_stack_on_load(g, m, mct, slot0, 1, launch, rc);
            if (!ok) {
                g->stacks = *snap;
                memcpy(moved, prev_moved, sizeof(prev_moved));
                realmrun_stack_set_pos(realmrun_stack_at(&g->stacks, si), mx, my);
                moved[m] = 1;
                ok = rescue_relocate_dfs(g, m, mct, slot0, moved, m_launch, vis, depth + 1, rc);
            }
            if (ok) { vis[si] = 0; free(snap); return 1; }
            g->stacks = *snap;
            memcpy(moved, prev_moved, sizeof(prev_moved));
            free(snap);
        }
    }
    vis[si] = 0;
    return 0;
}

realmrun_err realmrun_game_load(realmrun_game *g, const uint8_t *buf, size_t len,
                                const realmrun_map *map,
                                const realmrun_game_config *cfg)
{
    if (!g || !buf || !map || !cfg) return REALMRUN_E_INVALID;

    rd r = { buf, len, 0, 0 };
    uint8_t magic[4];
    rbuf(&r, magic, 4);
    if (r.err || memcmp(magic, SAVE_MAGIC, 4) != 0) return REALMRUN_E_INVALID;
    uint16_t version = r16(&r);
    if (r.err) return REALMRUN_E_TRUNCATED;
    if (version == 0) return REALMRUN_E_INVALID;
    if (version > REALMRUN_GAME_SAVE_VERSION || (version >= 11 && version < REALMRUN_GAME_SAVE_VERSION))
        return REALMRUN_E_UNSUPPORTED;

    int side_count = (int)r16(&r);
    if (r.err || side_count < 2 || side_count > REALMRUN_GAME_MAX_SIDES)
        return REALMRUN_E_INVALID;

    realmrun_game tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.side_count = side_count;
    tmp.turn = (int)(int32_t)r32(&r);
    tmp.current = (int)(int32_t)r32(&r);
    if (r.err) return REALMRUN_E_TRUNCATED;
    if (tmp.current < -1 || tmp.current >= side_count) return REALMRUN_E_INVALID;
    for (int s = 0; s < side_count; s++) {
        uint8_t af = r8(&r);
        if (version >= 14 && af > 1u) return REALMRUN_E_INVALID;
        tmp.sides[s].active = af ? 1 : 0;
        tmp.sides[s].treasury = (int32_t)r32(&r);
        /* RRGS v2 carries the live mana pool; a v1 blob never stored it, so it
         * migrates with the config's neutral start-mana default. */
        tmp.sides[s].mana = version >= 2 ? (int32_t)r32(&r)
                                         : (tmp.sides[s].active ? cfg->start_mana : 0);
        /* RRGS v8 carries the per-side unit-bonus layer; pre-v8 blobs migrate
         * with a zero layer (the campaign carry re-applies its boxes). */
        if (version >= 8) {
            tmp.sides[s].unit_bonus.strength   = (int8_t)r8(&r);
            tmp.sides[s].unit_bonus.hits       = (int8_t)r8(&r);
            tmp.sides[s].unit_bonus.view       = (int8_t)r8(&r);
            tmp.sides[s].unit_bonus.move       = (int8_t)r8(&r);
            tmp.sides[s].unit_bonus.production = (int8_t)r8(&r);
        }
        tmp.sides[s].applied_move_bonus = version >= 14
	    ? (int8_t)r8(&r)
	    : tmp.sides[s].unit_bonus.move;
        realmrun_quest_side_init(&tmp.quests[s]);
    }
    if (r.err) return REALMRUN_E_TRUNCATED;
    if (version >= 14) {
        if (tmp.current == -1 && first_player(&tmp) >= 0) return REALMRUN_E_INVALID;
        if (tmp.current >= 0 && (tmp.current == 0 || !tmp.sides[tmp.current].active))
            return REALMRUN_E_INVALID;
    } else if (tmp.current <= 0 || !tmp.sides[tmp.current].active) {
        tmp.current = first_player(&tmp);
    }
    uint64_t rng_state[REALMRUN_RNG_STATE_WORDS];
    for (int i = 0; i < REALMRUN_RNG_STATE_WORDS; i++) rng_state[i] = r64(&r);
    if (r.err) return REALMRUN_E_TRUNCATED;
    realmrun_rng_restore(&tmp.rng, rng_state);

    uint32_t fw = r32(&r), fh = r32(&r);
    if (r.err) return REALMRUN_E_TRUNCATED;
    if (fw != map->width || fh != map->height) return REALMRUN_E_INVALID;
    if (fw == 0u || fh == 0u) return REALMRUN_E_INVALID;
    size_t w = (size_t)fw, h = (size_t)fh, sides = (size_t)side_count;
    if (w > SIZE_MAX / h) return REALMRUN_E_INVALID;
    size_t cells = w * h;
    if (cells > SIZE_MAX - 7u) return REALMRUN_E_INVALID;
    size_t stride = (cells + 7u) / 8u;
    if (sides > SIZE_MAX / 2u || (sides * 2u) > SIZE_MAX / stride)
        return REALMRUN_E_INVALID;
    size_t fog_bytes = sides * 2u * stride;
    size_t vis_off = sides * stride;
    size_t ally_bytes = sides * sides;
    size_t need_fog = fog_bytes;
    if (version >= 14) {
        if (fog_bytes > SIZE_MAX - fog_bytes) return REALMRUN_E_INVALID;
        need_fog = fog_bytes * 2u;
        if (2u * vis_off > SIZE_MAX - need_fog) return REALMRUN_E_INVALID;
        need_fog += 2u * vis_off;
        if (ally_bytes > SIZE_MAX - need_fog) return REALMRUN_E_INVALID;
        need_fog += ally_bytes;
    }
    if (need_fog > r.len - r.pos) return REALMRUN_E_TRUNCATED;

    realmrun_err e = realmrun_fog_init(&tmp.fog, side_count, fw, fh);
    if (e != REALMRUN_OK) return e;
    tmp.spell_vis = calloc((size_t)side_count, tmp.fog.stride);
    tmp.legacy_vis = calloc((size_t)side_count, tmp.fog.stride);
    if (!tmp.spell_vis || !tmp.legacy_vis) {
        free_tmp_game(&tmp);
        return REALMRUN_E_NOMEM;
    }
    if (!rneed(&r, fog_bytes)) goto fail_trunc;
    rbuf(&r, tmp.fog.bits, fog_bytes);
    tmp.fog.gen++;
    /* Pre-v14 fog mixes own and allied exploration. */
    if (version >= 14) {
        if (!rneed(&r, fog_bytes)) goto fail_trunc;
        rbuf(&r, tmp.fog.own_bits, fog_bytes);
        for (size_t i = 0; i < fog_bytes; i++) tmp.fog.own_bits[i] &= tmp.fog.bits[i];
        if (!rneed(&r, 2u * vis_off)) goto fail_trunc;
        rbuf(&r, tmp.spell_vis, vis_off);
        rbuf(&r, tmp.legacy_vis, vis_off);
        if (!rneed(&r, ally_bytes)) goto fail_trunc;
        rbuf(&r, tmp.fog.ally_matrix, ally_bytes);
        for (int a = 0; a < side_count; a++) {
            for (int b = 0; b < side_count; b++) {
                size_t off = (size_t)a * (size_t)side_count + (size_t)b;
                uint8_t v = tmp.fog.ally_matrix[off];
                if (v > 1u || (a == b && v != 0u)) goto fail_inv;
                if (a == 0 || b == 0 || !tmp.sides[a].active || !tmp.sides[b].active)
                    tmp.fog.ally_matrix[off] = 0u;
            }
        }
        for (int s = 0; s < side_count; s++) {
	    size_t side_off = (size_t)s * tmp.fog.stride;
	    uint8_t *sp = tmp.spell_vis + side_off;
	    uint8_t *leg = tmp.legacy_vis + side_off;
	    if (s == 0 || !tmp.sides[s].active) {
		memset(sp, 0, tmp.fog.stride);
		memset(leg, 0, tmp.fog.stride);
		continue;
	    }
	    const uint8_t *be = tmp.fog.bits + (size_t)s * tmp.fog.stride;
	    const uint8_t *bv = tmp.fog.bits + vis_off + (size_t)s * tmp.fog.stride;
	    const uint8_t *oe = tmp.fog.own_bits + (size_t)s * tmp.fog.stride;
	    uint8_t *ov = tmp.fog.own_bits + vis_off + (size_t)s * tmp.fog.stride;
	    for (size_t i = 0; i < tmp.fog.stride; i++) {
		sp[i] &= ov[i] & bv[i] & be[i];
		leg[i] &= bv[i] & be[i];
		ov[i] &= oe[i] | sp[i];
	    }
        }
        tmp.fog.gen++;
    }

    uint16_t ccount = r16(&r);
    if (r.err || ccount > REALMRUN_CITY_POOL) goto fail_read;
    for (uint16_t i = 0; i < ccount; i++) {
        realmrun_city *c = &tmp.cities.cities[i];
        c->side = (int)(int32_t)r32(&r);
        c->x = r16(&r);
        c->y = r16(&r);
        c->level = r8(&r);
        c->defence = r8(&r);
        c->income = r8(&r);
        c->style = r8(&r);
        if (c->side < 0 || c->side >= side_count || c->x >= map->width || c->y >= map->height) {
	    goto fail_read;
        }
        c->prod_count = (int)r8(&r);
        c->selected = (int)(int32_t)r32(&r);
        c->turns_left = (int)(int32_t)r32(&r);
        /* v4 (P1-CITY-OPS): vector route; pre-v4 saves and out-of-range
         * indices load as "no route" (-1). */
        c->vector_to = version >= 4 ? (int)(int32_t)r32(&r) : -1;
        if (c->vector_to < -1 || c->vector_to >= ccount) c->vector_to = -1;
        c->razed = (version >= 10) ? (r8(&r) ? 1u : 0u) : 0u;
        rbuf(&r, c->name, REALMRUN_SCN_NAME + 1);
        c->name[REALMRUN_SCN_NAME] = '\0';
        rbuf(&r, c->prod, REALMRUN_CITY_PROD_SLOTS * REALMRUN_CITY_TAG_MAX);
        if (r.err) goto fail_trunc;
        if (c->prod_count > REALMRUN_CITY_PROD_SLOTS) c->prod_count = REALMRUN_CITY_PROD_SLOTS;
        if (c->selected < -1 || c->selected >= c->prod_count || c->turns_left < 0) {
	    goto fail_inv;
        }
        if (c->razed && (c->side != REALMRUN_SIDE_NEUTRAL || c->selected >= 0 || c->vector_to >= 0))
            goto fail_inv;
        for (int t = 0; t < REALMRUN_CITY_PROD_SLOTS; t++)
            c->prod[t][REALMRUN_CITY_TAG_MAX - 1] = 0;
    }
    tmp.cities.count = ccount;

    realmrun_stack_pool_init(&tmp.stacks);
    uint16_t scount = r16(&r);
    uint16_t max_scount = version < 14 ? REALMRUN_GAME_LEGACY_STACK_POOL : REALMRUN_STACK_POOL;
    if (r.err || scount > max_scount) goto fail_read;
    for (uint16_t i = 0; i < scount; i++) {
        int side = (int)(int32_t)r32(&r);
        uint16_t x = r16(&r), y = r16(&r);
        int mt = (int)(int32_t)r32(&r);
        int count = (int)r8(&r);
        if (r.err || count > REALMRUN_STACK_MAX_UNITS) goto fail_read;
        /* Neutral stacks allow sides[0].active == 0. Inactive player sides cannot hold live stacks. */
        if (side < 0 || side >= side_count || x >= map->width || y >= map->height ||
            (count > 0 && side > 0 && !tmp.sides[side].active) ||
            mt < 0 || mt >= REALMRUN_MOVE_TYPE_COUNT) {
	    goto fail_inv;
        }
        /* RRGS v3 persists the summon-provenance mark (Banish, effect 58);
         * a pre-v3 blob never stored it and loads unmarked. */
        int summoned = version >= 3 ? (int)r8(&r) : 0;
        uint32_t ench_mask = (version >= 14) ? r32(&r) : 0u;
        int idx = realmrun_stack_spawn(&tmp.stacks, side, x, y, mt);
        if (idx < 0) { free_tmp_game(&tmp); return REALMRUN_E_OVERRUN; }
        realmrun_stack *s = realmrun_stack_at(&tmp.stacks, idx);
        s->summoned = summoned ? 1 : 0;
        for (int u = 0; u < count; u++) {
            realmrun_unit un;
            un.move_points = r16(&r);
            un.move_max = r16(&r);
            un.kind = r8(&r);
            if (un.kind >= REALMRUN_GAME_HERO_KIND_BASE) s->summoned = 0;
            /* RRGS v2 persists the W3CP F-13 produced-army hits bonus; a v1
             * blob never stored it and loads with the neutral default 0. RRGS
             * v6 persists the temple army blessing; a pre-v6 blob never stored
             * it and loads unblessed. RRGS v7 persists the battlefield medal
             * rank (P2-COMBAT-ABILITIES); a pre-v7 blob loads unranked. */
            un.hits_bonus = version >= 2 ? r8(&r) : 0;
            un.blessed = version >= 6 ? r8(&r) : 0;
            /* v7 medal rank: validated into the 0..4 band so a corrupt or
             * hostile blob cannot inject an oversized strength bonus. */
            un.medal_rank = version >= 7 ? r8(&r) : 0;
            if (un.medal_rank > 4) un.medal_rank = 4;
            /* RRGS v9 persists the measured permanent poison/disease stat
             * drops; a pre-v9 blob never stored them and loads undropped
             * (delta 0). Band-clamped into the writer's [-100, 0] range so a
             * corrupt or hostile blob cannot inject a strength/hits bonus. */
            if (version >= 9) {
                int sd = (int)(int8_t)r8(&r);
                int hd = (int)(int8_t)r8(&r);
                if (sd < REALMRUN_GAME_UNIT_DELTA_FLOOR) sd = REALMRUN_GAME_UNIT_DELTA_FLOOR;
                if (sd > 0) sd = 0;
                if (hd < REALMRUN_GAME_UNIT_DELTA_FLOOR) hd = REALMRUN_GAME_UNIT_DELTA_FLOOR;
                if (hd > 0) hd = 0;
                un.strength_delta = (int8_t)sd;
                un.hits_delta = (int8_t)hd;
            } else {
                un.strength_delta = 0;
                un.hits_delta = 0;
            }
	    uint8_t ut;
	    if (version >= 14) {
		uint8_t raw_ut = r8(&r);
		ut = raw_ut & 0x7Fu;
		if (r.err || ut >= REALMRUN_MOVE_TYPE_COUNT) goto fail_read;
		if (raw_ut & 0x80u) s->spent_zero_cap |= (uint8_t)(1u << u);
	    } else {
		ut = (uint8_t)mt;
		if (un.kind >= REALMRUN_GAME_HERO_KIND_BASE) {
		    ut = hero_has_innate_flight(cfg, un.kind)
		             ? (uint8_t)REALMRUN_MOVE_FLYING
		             : (uint8_t)REALMRUN_MOVE_LAND;
		} else if (!cfg->lookup && cfg->arms && (size_t)un.kind < cfg->arm_count) {
		    realmrun_unit_spec sp;
		    realmrun_unit_spec_from_arm(&cfg->arms[un.kind], cfg->codepatch, &sp);
		    ut = (sp.move_type == REALMRUN_MOVE_NAVAL && mt != REALMRUN_MOVE_NAVAL) ? (uint8_t)REALMRUN_MOVE_LAND : (uint8_t)sp.move_type;
		} else if (mt == REALMRUN_MOVE_NAVAL) {
		    /* Intentional pre-v14 compatibility contract (test_prev14_naval_migration):
		     * real ARM-backed loads classify warships via cfg->arms above; pre-v14 saves
		     * omitted per-unit move_type and pre-v14 debark let any naval stack land, so
		     * without usable cfg->arms no metadata separates ships from embarked armies,
		     * and defaulting to embarked LAND preserves legacy debark instead of stranding. */
		    ut = (uint8_t)REALMRUN_MOVE_LAND;
		}
	    }
	    if (un.kind >= REALMRUN_GAME_HERO_KIND_BASE && ut == REALMRUN_MOVE_NAVAL) goto fail_inv;
	    if (mt != REALMRUN_MOVE_NAVAL && ut == REALMRUN_MOVE_NAVAL) goto fail_inv;
	    s->units[s->count] = un;
	    s->unit_move_types[s->count] = ut;
	    s->count++;
        }
        s->unit_move_types_valid = game_stack_valid_mask(s->count);
        s->ench_mask = ench_mask;
        if (version >= 14 && s->count > 0) {
            if (mt == REALMRUN_MOVE_NAVAL) {
                if (realmrun_stack_naval_kind(s) < 0) goto fail_inv;
            } else {
                int all_fly = 1;
                for (int u = 0; u < s->count; u++) {
                    if (s->unit_move_types[u] != REALMRUN_MOVE_FLYING) {
                        all_fly = 0;
                        break;
                    }
                }
                int exp_mt = ((s->ench_mask & REALMRUN_ENCH_FLY) != 0u || all_fly)
                    ? REALMRUN_MOVE_FLYING : REALMRUN_MOVE_LAND;
                if (mt != exp_mt) goto fail_inv;
            }
        }
    }
    if (r.err) goto fail_trunc;
    if (version >= 14) {
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            if (stack_tile_conflict(&tmp, i)) goto fail_inv;
        }
    }
    if (version < 14) {
        realmrun_err se = split_legacy_mixed_stacks(&tmp);
        if (se != REALMRUN_OK) { free_tmp_game(&tmp); return se; }
    }

    /* RRGS v5 (P1-VICTORY): the built-in condition; pre-v5 blobs load the
     * zeroed default (last side standing). */
    if (version >= 5) {
        int vt = (int)r8(&r);
        tmp.victory_cond.type = (vt >= REALMRUN_VICTORY_LAST_SIDE &&
                                 vt <= REALMRUN_VICTORY_POINTS)
                                    ? (realmrun_victory_type)vt
                                    : REALMRUN_VICTORY_LAST_SIDE;
        tmp.victory_cond.turn_limit    = (int)(int32_t)r32(&r);
        tmp.victory_cond.gold_amount   = (int)(int32_t)r32(&r);
        tmp.victory_cond.cities_pct    = (int)(int32_t)r32(&r);
        tmp.victory_cond.points_amount = (int)(int32_t)r32(&r);
        if (tmp.victory_cond.turn_limit < 0) tmp.victory_cond.turn_limit = 0;
        if (tmp.victory_cond.gold_amount < 0) tmp.victory_cond.gold_amount = 0;
        if (tmp.victory_cond.cities_pct < 0 || tmp.victory_cond.cities_pct > 100)
            tmp.victory_cond.cities_pct = 0;
        if (tmp.victory_cond.points_amount < 0) tmp.victory_cond.points_amount = 0;
        if (r.err) goto fail_trunc;
    }

    if (version >= 14) {
        uint16_t n = r16(&r);
        if (r.err || n > REALMRUN_VECTOR_QUEUE_MAX) goto fail_read;
        int cap = vector_side_cap(&tmp);
        int counts[REALMRUN_GAME_MAX_SIDES] = {0};
        for (uint16_t q = 0; q < n; q++) {
	    realmrun_vector_transit *v = &tmp.vector_queue[q];
	    v->active = 1; v->side = r8(&r); v->kind = r8(&r); v->hits_bonus = r8(&r);
	    v->move_type = r8(&r); v->turns_left = r8(&r); v->blessed = r8(&r) ? 1u : 0u;
	    v->move_max = r16(&r); v->src_city = r16(&r); v->dst_city = r16(&r); v->medal_rank = r8(&r);
	    v->strength_delta = clamp_unit_delta((int8_t)r8(&r)); v->hits_delta = clamp_unit_delta((int8_t)r8(&r));
	    v->retry_turns = r8(&r);
	    if (v->medal_rank > 4u) v->medal_rank = 4u;
	    if (v->retry_turns > REALMRUN_VECTOR_RETRY_MAX) v->retry_turns = REALMRUN_VECTOR_RETRY_MAX;
	    if (r.err || v->side < 1 || v->side >= side_count || v->move_type >= REALMRUN_MOVE_TYPE_COUNT || v->turns_left < 1 ||
		v->kind >= REALMRUN_GAME_HERO_KIND_BASE ||
		v->src_city >= ccount || v->dst_city >= ccount || v->src_city == v->dst_city) goto fail_read;
	    if (!tmp.sides[v->side].active) memset(v, 0, sizeof(*v));
	    else if (++counts[v->side] > cap) goto fail_inv;
        }
        compact_vector_queue(&tmp);
    }

    if (version >= 14) {
        uint16_t tlen = r16(&r);
        if (r.err || tlen > REALMRUN_TERRAIN_SIZE) goto fail_read;
        if (tlen > 0) {
	    rbuf(&r, tmp.terrain_blob, tlen);
	    tmp.terrain_len = tlen;
	    if (r.err) goto fail_trunc;
        }
    }

    /* Re-attach the non-serialisable bits and commit. */
    tmp.map = map;
    tmp.lookup = cfg->lookup;
    tmp.lookup_user = cfg->lookup_user;
    attach_sight(&tmp, cfg);
    tmp.victory = cfg->victory ? cfg->victory : realmrun_victory_builtin;
    /* NULL user: builtin_victory falls back to the game copy &victory_cond
     * (kept NULL through the *g = tmp commit below, so no stale pointer). */
    tmp.victory_user = cfg->victory ? cfg->victory_user : NULL;
    tmp.codepatch = cfg->codepatch;
    tmp.upkeep = cfg->upkeep;
    tmp.upkeep_user = cfg->upkeep_user;
    tmp.sites = cfg->sites;
    tmp.site_count = cfg->site_count;
    tmp.rules = cfg->rules;
    tmp.arms = cfg->arms;
    tmp.arm_count = cfg->arm_count;
    tmp.her_records = cfg->her_records;
    tmp.her_count = cfg->her_count;
    tmp.itm_records = cfg->itm_records;
    tmp.itm_count = cfg->itm_count;
    tmp.combat_lookup = cfg->combat_lookup;
    tmp.combat_lookup_user = cfg->combat_lookup_user;
    tmp.strong_neutrals = cfg->strong_neutrals;
    tmp.neutral_strength = cfg->neutral_strength;
    tmp.neutral_strength_user = cfg->neutral_strength_user;
    tmp.heroes = cfg->heroes;
    tmp.hero_count = cfg->heroes ? cfg->hero_count : 0;
    tmp.hero_sides = cfg->hero_sides;
    tmp.hero_moves = cfg->hero_moves;
    tmp.hero_warding_bits = cfg->hero_warding_bits;
    tmp.ai_skill_min_weight = cfg->ai_skill_min_weight;
    tmp.spells = cfg->spells;
    tmp.spell_stems = cfg->spell_stems;
    tmp.spell_count = cfg->spells ? cfg->spell_count : 0;
    tmp.setup_applied = 1;

    int had_saved_terrain = tmp.terrain_len > 0;
    /* Contract (test_save_load): always validate caller cfg->terrain_blob even when saved terrain exists. */
    if (cfg->terrain_len > 0) {
        realmrun_move_cost_table cmct;
        if (!cfg->terrain_blob || cfg->terrain_len > REALMRUN_TERRAIN_SIZE ||
            !realmrun_move_cost_table_from_terrain(&cmct, cfg->terrain_blob, cfg->terrain_len))
            goto fail_inv;
        if (tmp.terrain_len == 0) {
            /* Preserve persisted RRGS v14 terrain; cfg->terrain_blob only supplies
             * fallback terrain for pre-v14 or terrainless saves. */
            memcpy(tmp.terrain_blob, cfg->terrain_blob, cfg->terrain_len);
            tmp.terrain_len = cfg->terrain_len;
        }
    }
    realmrun_move_cost_table mct;
    int slot0 = init_move_costs(&tmp, &mct);
    if (version >= 14 && tmp.terrain_len > 0 && !slot0)
        goto fail_inv;
    uint8_t pre_mt[REALMRUN_STACK_POOL] = {0};
    unsigned pre_sight[REALMRUN_STACK_POOL] = {0};
    unsigned post_rec_sight[REALMRUN_STACK_POOL] = {0};
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        realmrun_stack *s = realmrun_stack_at(&tmp.stacks, i);
        if (!s) continue;
        /* Deserialization already rejected contradictory v14 headers (mt != exp_mt).
         * Reject invalid NAVAL promotions against live cfg->arms and reconcile
         * non-naval LAND <-> FLYING updates with realmrun_game_recompute_stack_move_type. */
        if (version >= 14 && !tmp.lookup && tmp.arms) {
	    for (int u = 0; u < s->count; u++) {
		uint8_t k = s->units[u].kind;
		if (k >= REALMRUN_GAME_HERO_KIND_BASE || (size_t)k >= tmp.arm_count) continue;
		realmrun_unit_spec sp;
		realmrun_unit_spec_from_arm(&tmp.arms[k], tmp.codepatch, &sp);
		realmrun_move_type umt;
		if (!resolve_game_unit_move_type(&tmp, s, u, &umt) ||
		    (umt == REALMRUN_MOVE_NAVAL && sp.move_type != REALMRUN_MOVE_NAVAL)) goto fail_inv;
	    }
        }
        pre_mt[i] = (uint8_t)s->move_type;
        pre_sight[i] = realmrun_game_stack_sight(&tmp, s);
        realmrun_game_recompute_stack_move_type(&tmp, s);
        if (version < 14 && s->count > 0 && (int)pre_mt[i] == REALMRUN_MOVE_FLYING &&
            s->move_type != REALMRUN_MOVE_FLYING && s->move_type != REALMRUN_MOVE_NAVAL) {
            /* Pre-v14 saves (v1..v10) did not serialize ench_mask, so magical flight
             * on an ARM-backed land or hero stack cannot be distinguished from a later
             * ARM flight downgrade. Preserve saved flying movement via REALMRUN_ENCH_FLY
             * so valid pre-v14 saves with spell-flying armies over water stay loadable
             * without forced relocation (test_prev14_flying_hero_stack). ARM flight
             * downgrades are detected and relocated on RRGS v14+ saves where ench_mask
             * is explicit (test_v14_arm_downgrade_relocates_flyer). */
            s->ench_mask |= REALMRUN_ENCH_FLY;
            realmrun_game_recompute_stack_move_type(&tmp, s);
        }
        post_rec_sight[i] = realmrun_game_stack_sight(&tmp, s);
    }

    uint8_t had_vis[REALMRUN_GAME_MAX_SIDES] = {0};
    if (tmp.fog.bits) {
        tmp.fog.gen++;
        size_t vis_off = (size_t)side_count * tmp.fog.stride;
        for (int s = 0; s < tmp.side_count; s++) {
            if (s == 0 || !tmp.sides[s].active) {
                size_t off = vis_off + (size_t)s * tmp.fog.stride;
                memset(tmp.fog.bits + off, 0, tmp.fog.stride);
                if (tmp.fog.own_bits)
                    memset(tmp.fog.own_bits + off, 0, tmp.fog.stride);
            }
        }
        if (version >= 14) rebuild_v14_vis_from_planes(&tmp, 0);
        for (int s = 1; s < tmp.side_count; s++) {
            if (!tmp.sides[s].active) continue;
            had_vis[s] = realmrun_fog_has_visible(&tmp.fog, s) ? 1u : 0u;
        }
        if (version < 14 && tmp.fog.own_bits && tmp.fog.stride > 0) {
            uint8_t *allowed = malloc(tmp.fog.stride);
            if (!allowed) {
                free_tmp_game(&tmp);
                return REALMRUN_E_NOMEM;
            }
            for (int s = 1; s < tmp.side_count; s++) {
                if (!had_vis[s]) continue;
                fill_side_own_sight_allowed(&tmp, s, allowed);
                size_t side_off = (size_t)s * tmp.fog.stride;
                const uint8_t *exp = tmp.fog.bits + side_off;
                uint8_t *vis = tmp.fog.bits + vis_off + side_off;
                uint8_t *own_exp = tmp.fog.own_bits + side_off;
                uint8_t *own_vis = own_exp + vis_off;
                uint8_t *leg = tmp.legacy_vis + side_off;
                /* Pre-v14 saves (v1..v10) stored a single combined explored/visible plane with
                 * no own_bits provenance, so historic self-explored tiles outside current sight
                 * cannot be distinguished from former allied exploration. Keep all explored
                 * tiles on the player's map (exp), but conservatively seed own_exp only inside
                 * current allowed sight so former allied exploration is never re-shared to new
                 * allies (required by test_save_owned_fog in tests/test_game.c). */
                for (size_t i = 0; i < tmp.fog.stride; i++) {
                    own_vis[i] = vis[i] & allowed[i];
                    own_exp[i] = (exp[i] & allowed[i]) | own_vis[i];
                    leg[i] = vis[i] & (uint8_t)~own_vis[i];
                }
            }
            free(allowed);
            tmp.fog.gen++;
        }
    }

    uint8_t orig_used[REALMRUN_STACK_POOL] = {0}, orig_vis[REALMRUN_STACK_POOL] = {0};
    uint8_t moved[REALMRUN_STACK_POOL] = {0}, m_launch[REALMRUN_STACK_POOL] = {0};
    int orig_side[REALMRUN_STACK_POOL] = {0};
    unsigned orig_x[REALMRUN_STACK_POOL] = {0}, orig_y[REALMRUN_STACK_POOL] = {0};
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&tmp.stacks, i);
        if (!s || s->count <= 0) continue;
        orig_used[i] = 1;
        orig_side[i] = s->side;
        orig_x[i] = s->x;
        orig_y[i] = s->y;
        orig_vis[i] = (tmp.fog.bits && s->side >= 1 && s->side < tmp.side_count &&
                       realmrun_fog_visible(&tmp.fog, s->side, s->x, s->y)) ? 1u : 0u;
    }
    uint8_t *saved_fog = tmp.fog.bits;
    tmp.fog.bits = NULL;
    /* Reuse cat/occ/ncnt and monotonic per-move-type scan cursors across load
     * (O(W*H) total map scan, O(POOL) dirty-clear); cap DFS backtracking at 64. */
    reloc_ctx rctx = {.dfs_budget = 64};

    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&tmp.stacks, i);
        if (!s) continue;
        int ci = city_index_at_tile(&tmp, s->x, s->y);
        /* Unreleased v14 contract (game.h, tests/test_game.c:3013-3014): own-city terrain bypass only; neutral cities on impassable terrain are rejected by save and load. */
        int own = (ci >= 0 && tmp.cities.cities[ci].side == s->side);
        if (slot0 && s->count > 0 && !(own && s->move_type != REALMRUN_MOVE_NAVAL) &&
            !game_tile_passable(&tmp, &mct, slot0, (realmrun_move_type)s->move_type, s->x, s->y)) {
            if (version >= 14 && had_saved_terrain && s->move_type == (int)pre_mt[i]) {
                reloc_ctx_free(&rctx);
                tmp.fog.bits = saved_fog;
                goto fail_inv;
            }
            realmrun_stack_pool *pre_snap = malloc(sizeof(*pre_snap));
            if (!pre_snap) { reloc_ctx_free(&rctx); tmp.fog.bits = saved_fog; free_tmp_game(&tmp); return REALMRUN_E_NOMEM; }
            *pre_snap = tmp.stacks;
            int relocated = relocate_stack_on_load(&tmp, i, &mct, slot0, 0, 1, &rctx);
            if (!relocated) {
                tmp.stacks = *pre_snap;
                uint8_t vis_s[REALMRUN_STACK_POOL] = {0};
                relocated = rescue_relocate_dfs(&tmp, i, &mct, slot0, moved, m_launch, vis_s, 0, &rctx);
            }
            free(pre_snap);
            if (!relocated) { reloc_ctx_free(&rctx); tmp.fog.bits = saved_fog; goto fail_inv; }
            moved[i] = 1;
            m_launch[i] = 1;
        }
    }
    if (version < 14) {
        /* Evacuate legacy tile conflicts deterministically (city owner first, then pool order). */
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *s = realmrun_stack_at_const(&tmp.stacks, i);
            if (!s || s->count <= 0) continue;
            int ci = city_index_at_tile(&tmp, s->x, s->y);
            int own = (ci >= 0 && tmp.cities.cities[ci].side == s->side);
            int conflict = 0;
            const realmrun_city *c = ci >= 0 ? &tmp.cities.cities[ci] : NULL;
            if (c && !c->razed && c->side != s->side && c->side != REALMRUN_SIDE_NEUTRAL) {
                conflict = 1;
            } else {
                int nk = s->move_type == REALMRUN_MOVE_NAVAL ? realmrun_stack_naval_kind(s) : 0;
                int naval_bad = s->move_type == REALMRUN_MOVE_NAVAL
                    ? (nk < 0 || friendly_naval_tile_blocked(&tmp.stacks, s->side, s->x, s->y, nk, s->count, i))
                    : has_friendly_naval_at(&tmp.stacks, s->side, s->x, s->y, i);
                for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                    if (j == i) continue;
                    const realmrun_stack *es = realmrun_stack_at_const(&tmp.stacks, j);
                    if (!es || es->count <= 0 || es->x != s->x || es->y != s->y) continue;
                    if (es->side != s->side) {
                        int eown = ci >= 0 && tmp.cities.cities[ci].side == es->side;
                        if (eown || (!own && j < i)) { conflict = 1; break; }
                    } else if (j < i && naval_bad) { conflict = 1; break; }
                }
            }
            if (!conflict) continue;
            realmrun_stack_pool *pre_snap = malloc(sizeof(*pre_snap));
            if (!pre_snap) { reloc_ctx_free(&rctx); tmp.fog.bits = saved_fog; free_tmp_game(&tmp); return REALMRUN_E_NOMEM; }
            *pre_snap = tmp.stacks;
            int relocated = relocate_stack_on_load(&tmp, i, &mct, slot0, 1, 0, &rctx);
            if (!relocated) {
                tmp.stacks = *pre_snap;
                uint8_t vis_s[REALMRUN_STACK_POOL] = {0};
                relocated = rescue_relocate_dfs(&tmp, i, &mct, slot0, moved, m_launch, vis_s, 0, &rctx);
            }
            free(pre_snap);
            /* On degenerate saturated maps, fail atomically with REALMRUN_E_INVALID
             * rather than silently deleting armies or leaving illegal overlaps. */
            if (!relocated) { reloc_ctx_free(&rctx); tmp.fog.bits = saved_fog; goto fail_inv; }
            moved[i] = 1;
        }
    }
    reloc_ctx_free(&rctx);
    tmp.fog.bits = saved_fog;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&tmp.stacks, i);
        if (s && s->count > 0) {
            int nk = realmrun_stack_naval_kind(s);
            if (nk < 0 || (s->move_type != REALMRUN_MOVE_NAVAL && nk != 0)) goto fail_inv;
        }
        /* Repair fog for relocated/merged stacks and stationary merge recipients
         * whose sight changed during relocation (never pre-relocation gains). */
        if (orig_used[i] && tmp.fog.bits && orig_side[i] >= 1 && orig_side[i] < tmp.side_count &&
            had_vis[orig_side[i]] && orig_vis[i] &&
            (!s || s->x != orig_x[i] || s->y != orig_y[i] ||
             realmrun_game_stack_sight(&tmp, s) != post_rec_sight[i])) {
            move_stack_fog(&tmp, orig_side[i], orig_x[i], orig_y[i], pre_sight[i], s);
        }
    }
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        if (stack_tile_conflict(&tmp, i)) goto fail_inv;
    }
    if (version >= 14 && tmp.fog.bits && tmp.fog.stride > 0) {
        /* Intentional RRGS v14 contract (test_v14_reload_sight / test_save_load):
         * own_vis tracks live city+stack sight and is clipped to loaded sight without
         * expanding saved visibility or exploration (callers raising cfg->sight call
         * realmrun_game_refresh_side_fog); non-unit reveals that must survive reload
         * use realmrun_game_sage_reveal / cast_spell (spell_vis) or pre-v14 migration
         * (legacy_vis), which are never clipped by `allowed`. */
        uint8_t *allowed = malloc(tmp.fog.stride);
        if (!allowed) {
            free_tmp_game(&tmp);
            return REALMRUN_E_NOMEM;
        }
        size_t vis_off = (size_t)side_count * tmp.fog.stride;
        for (int s = 1; s < tmp.side_count; s++) {
            if (!tmp.sides[s].active || !had_vis[s]) continue;
            fill_side_own_sight_allowed(&tmp, s, allowed);
            if (!tmp.fog.own_bits) continue;
            uint8_t *ov = tmp.fog.own_bits + vis_off + (size_t)s * tmp.fog.stride;
            for (size_t i = 0; i < tmp.fog.stride; i++) ov[i] &= allowed[i];
        }
        free(allowed);

        /* Unsigned local saves trust spell_vis (same-turn spell/sage reveals)
         * and legacy_vis (pre-v14 sight migrated until the next begin_turn)
         * like explored and treasury. Rebuild bv from clipped own_vis, those
         * saved planes, and ally_matrix-linked allied own_vis for plane
         * consistency and byte-identical round-trips. */
        rebuild_v14_vis_from_planes(&tmp, 1);
    }
    for (int q = 0; q < REALMRUN_VECTOR_QUEUE_MAX; q++) {
        realmrun_vector_transit *vt = &tmp.vector_queue[q];
        if (!vt->active) continue;
        if (vt->move_type == REALMRUN_MOVE_NAVAL && (!tmp.map || !slot0)) goto fail_inv;
        if (!tmp.lookup && tmp.arms && vt->kind < REALMRUN_GAME_HERO_KIND_BASE && (size_t)vt->kind < tmp.arm_count) {
            realmrun_unit_spec sp;
            realmrun_unit_spec_from_arm(&tmp.arms[vt->kind], tmp.codepatch, &sp);
            if (vt->move_type == REALMRUN_MOVE_NAVAL) {
                if (sp.move_type != REALMRUN_MOVE_NAVAL) goto fail_inv;
            } else if (sp.move_type == REALMRUN_MOVE_NAVAL) {
                goto fail_inv;
            } else {
                /* Reconcile non-naval LAND <-> FLYING ARM balance updates identically to deployed stacks. */
                vt->move_type = (uint8_t)sp.move_type;
            }
        }
    }
    realmrun_game_free(g); /* release any prior fog in the target */
    *g = tmp;
    return REALMRUN_OK;

fail_read:
    if (r.err) goto fail_trunc;
fail_inv:
    free_tmp_game(&tmp);
    return REALMRUN_E_INVALID;
fail_trunc:
    free_tmp_game(&tmp);
    return REALMRUN_E_TRUNCATED;
}
