/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_perf.h"
#include "xbr_cpu.h"
#include <SDL.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>

void sdl_sfx_event_params(realmrun_sfx_event ev,
                          const realmrun_frontend_session *fs,
                          int has_pos, int tile_x, int tile_y, uint32_t *rng_state,
                          realmrun_mixer_play_params *out)
{
    int pitch_base = 0, pitch_range = 0;
    if (!out) return;
    out->vol = REALMRUN_VOL_UNITY; out->loop = 0; out->pan = 0;
    out->pitch_q8 = 256; out->reverb_send = 0; out->duck_music = 0;

    switch (ev) {
    case REALMRUN_SFX_MOVE_LAND: case REALMRUN_SFX_MOVE_WATER:
        out->reverb_send = 72; pitch_base = 247; pitch_range = 19; break;
    case REALMRUN_SFX_COMBAT_ATT_HIT: case REALMRUN_SFX_COMBAT_DEF_HIT:
    case REALMRUN_SFX_COMBAT_ATT_DEAD: case REALMRUN_SFX_COMBAT_DEF_DEAD:
        out->reverb_send = 148; pitch_base = 246; pitch_range = 21; break;
    case REALMRUN_SFX_COMBAT:
        out->reverb_send = 148; out->duck_music = 1; break;
    case REALMRUN_SFX_CITY_CAPTURE: case REALMRUN_SFX_CITY_RAZE:
    case REALMRUN_SFX_QUEST_DONE: case REALMRUN_SFX_LEVELUP:
    case REALMRUN_SFX_VICTORY: case REALMRUN_SFX_DEFEAT:
        out->reverb_send = 200; out->duck_music = 1; break;
    case REALMRUN_SFX_RUIN_SEARCH: case REALMRUN_SFX_RUIN_OK:
    case REALMRUN_SFX_RUIN_DIE:
        out->reverb_send = 245; out->duck_music = 1; break;
    case REALMRUN_SFX_SPELL_CAST: case REALMRUN_SFX_SPELL_DISPEL:
    case REALMRUN_SFX_SPELL_BANISH: case REALMRUN_SFX_SPELL_SHATTER:
        out->reverb_send = 245; out->duck_music = 1;
        pitch_base = 248; pitch_range = 17; break;
    default: break;
    }
    if (pitch_range && rng_state) {
        uint32_t r = *rng_state ? *rng_state : 0x9E3779B9u;
        r ^= r << 13; r ^= r >> 17; r ^= r << 5;
        *rng_state = r;
        out->pitch_q8 = pitch_base + (int)(r % (uint32_t)pitch_range);
    }
    if (ev != REALMRUN_SFX_UI_CLICK && ev != REALMRUN_SFX_TURN_START &&
        ev != REALMRUN_SFX_TURN_END && ev != REALMRUN_SFX_VICTORY &&
        ev != REALMRUN_SFX_DEFEAT && fs && fs->opened &&
        fs->view.tile_px > 0 && fs->view.view_w > 0 &&
        has_pos && tile_x >= 0 && tile_y >= 0) {
        int64_t rel_x = (int64_t)tile_x * fs->view.tile_px +
                        fs->view.tile_px / 2 - fs->view.scroll_x;
        int64_t rel_y = (int64_t)tile_y * fs->view.tile_px +
                        fs->view.tile_px / 2 - fs->view.scroll_y;
        int vw = fs->view.view_w;
        if (rel_x >= 0 && rel_x < vw &&
            (fs->view.view_h <= 0 || (rel_y >= 0 && rel_y < fs->view.view_h))) {
            int pan = (int)(rel_x * 144 / vw) - 72;
            out->pan = pan < -72 ? -72 : (pan > 72 ? 72 : pan);
        }
    }
}

void sdl_hover_flood_init(sdl_hover_flood_cache *c) { if (c) memset(c, 0, sizeof *c); }
void sdl_hover_flood_free(sdl_hover_flood_cache *c) { if (c) { free(c->scratch.buf); memset(c, 0, sizeof *c); } }
void sdl_hover_flood_invalidate(sdl_hover_flood_cache *c) { if (c) c->valid = 0; }
realmrun_err sdl_hover_flood_ensure(sdl_hover_flood_cache *c, int stack_idx, uint64_t occ_hash, const realmrun_map *m, const realmrun_move_cost_table *t, realmrun_move_type mt, int slot0_mode, int hidden_map, uint64_t fog_gen, realmrun_tile_explored_fn is_explored, const void *explored_ctx, uint16_t unk_cost, realmrun_tile_explored_fn is_blocked, const void *blocked_ctx, realmrun_tile_blocked_fn is_turn_blocked, const void *turn_blocked_ctx, uint32_t turn_budget, uint32_t turn_max_mp, unsigned sx, unsigned sy, uint32_t max_cost)
{
    if (!c || !m || !t || (unsigned)mt >= REALMRUN_MOVE_TYPE_COUNT || !realmrun_map_in_map(m,sx,sy) || (is_explored && !unk_cost)) return REALMRUN_E_INVALID;
    if (c->valid && c->stack_idx == stack_idx && c->occ_hash == occ_hash && c->map_ptr == m && c->table == t && c->map_w == m->width && c->map_h == m->height && c->move_type == (int)mt && c->slot0_mode == slot0_mode && c->hidden_map == hidden_map && c->fog_gen == fog_gen && c->is_explored == is_explored && c->explored_ctx == explored_ctx && c->unk_cost == unk_cost && c->is_blocked == is_blocked && c->blocked_ctx == blocked_ctx && c->is_turn_blocked == is_turn_blocked && c->turn_blocked_ctx == turn_blocked_ctx && c->turn_budget == turn_budget && c->turn_max_mp == turn_max_mp && c->sx == sx && c->sy == sy && c->max_cost == max_cost) return REALMRUN_OK;
    c->valid = 0;
    uint32_t step = realmrun_move_cost_table_max_step(t, mt);
    if (is_explored && unk_cost != REALMRUN_COST_IMPASSABLE && unk_cost > step) step = unk_cost;
    if (is_turn_blocked || turn_budget || turn_max_mp) {
        if (!step) step = 1;
        uint32_t wait = turn_budget > turn_max_mp ? turn_budget : turn_max_mp;
        if (wait >= UINT32_MAX - step) return REALMRUN_E_INVALID;
        step += wait;
    }
    if (m->height && (size_t)m->width > SIZE_MAX / m->height) return REALMRUN_E_INVALID;
    size_t need = realmrun_path_scratch_bytes((size_t)m->width * m->height, step);
    if (!need) return REALMRUN_E_NOMEM;
    if (need > c->scratch.size) { void *p = realloc(c->scratch.buf, need); if (!p) return REALMRUN_E_NOMEM; c->scratch.buf = p; c->scratch.size = need; }
    realmrun_err e = realmrun_path_flood_fog_blocked_turn_scratch(m,t,mt,slot0_mode,is_explored,explored_ctx,unk_cost,is_blocked,blocked_ctx,is_turn_blocked,turn_blocked_ctx,turn_budget,turn_max_mp,sx,sy,max_cost,&c->scratch,&c->flood);
    if (e != REALMRUN_OK) return e;
    c->stack_idx=stack_idx; c->occ_hash=occ_hash; c->map_ptr=m; c->table=t; c->map_w=m->width; c->map_h=m->height; c->move_type=mt; c->slot0_mode=slot0_mode; c->hidden_map=hidden_map; c->fog_gen=fog_gen; c->is_explored=is_explored; c->explored_ctx=explored_ctx; c->unk_cost=unk_cost; c->is_blocked=is_blocked; c->blocked_ctx=blocked_ctx; c->is_turn_blocked=is_turn_blocked; c->turn_blocked_ctx=turn_blocked_ctx; c->turn_budget=turn_budget; c->turn_max_mp=turn_max_mp; c->sx=sx; c->sy=sy; c->max_cost=max_cost; c->valid=1;
    return REALMRUN_OK;
}
realmrun_err sdl_hover_flood_query(const sdl_hover_flood_cache *c, unsigned dx, unsigned dy, realmrun_point *out, size_t cap, size_t *len, uint32_t *cost) { if (!c || !c->valid) return REALMRUN_E_INVALID; return realmrun_path_flood_route(&c->flood,dx,dy,out,cap,len,cost); }
int sdl_hover_flood_query_best_neighbor(const sdl_hover_flood_cache *c, unsigned tx, unsigned ty, realmrun_point *out, size_t cap, size_t *len, uint32_t *cost)
{
    if (!c || !c->valid || tx >= c->flood.width || ty >= c->flood.height) return 0;
    uint32_t best = UINT32_MAX; unsigned bx=0, by=0; int found=0;
    for (int y=-1;y<=1;y++) for (int x=-1;x<=1;x++) { if (!x && !y) continue; int64_t nx=(int64_t)tx+x, ny=(int64_t)ty+y; if (nx<0 || ny<0 || nx>=c->flood.width || ny>=c->flood.height) continue; size_t i=(size_t)ny*c->flood.width+(size_t)nx; if (c->flood.settled[i] && (!found || c->flood.dist[i]<best)) { found=1; best=c->flood.dist[i]; bx=(unsigned)nx; by=(unsigned)ny; } }
    return found && sdl_hover_flood_query(c,bx,by,out,cap,len,cost)==REALMRUN_OK;
}

typedef struct {
    SDL_Thread *thread; SDL_mutex *mutex; SDL_cond *work_cv, *done_cv;
    int stop, work, done, result;
    const uint8_t *src, *pal; uint8_t *dst;
    int w,h,factor,rx,rw,y0,y1;
    int32_t *worker_luma, *main_luma; size_t worker_cap, main_cap;
} xbr_state;
static xbr_state xs;
static SDL_atomic_t xs_busy;
static int xbr_worker(void *arg)
{
    xbr_state *s=arg; SDL_LockMutex(s->mutex);
    for (;;) {
        while (!s->work && !s->stop) SDL_CondWait(s->work_cv,s->mutex);
        if (s->stop) break;
        s->work=0; SDL_UnlockMutex(s->mutex);
        int result=realmrun_xbr_scale_indexed_rect_scratch(s->src,s->pal,s->w,s->h,s->dst,s->factor,s->rx,s->y0,s->rw,s->y1-s->y0,s->worker_luma,s->worker_cap);
        SDL_LockMutex(s->mutex); s->result=result; s->done=1; SDL_CondSignal(s->done_cv);
    }
    SDL_UnlockMutex(s->mutex); return 0;
}
void sdl_xbr_mt_shutdown(void)
{
    if (xs.thread) { SDL_LockMutex(xs.mutex); xs.stop=1; SDL_CondSignal(xs.work_cv); SDL_UnlockMutex(xs.mutex); SDL_WaitThread(xs.thread,NULL); }
    if (xs.work_cv) SDL_DestroyCond(xs.work_cv);
    if (xs.done_cv) SDL_DestroyCond(xs.done_cv);
    if (xs.mutex) SDL_DestroyMutex(xs.mutex);
    free(xs.main_luma); free(xs.worker_luma); memset(&xs,0,sizeof xs);
}
static int xbr_init(void)
{
    if (xs.thread) return 1;
    xs.mutex=SDL_CreateMutex(); xs.work_cv=SDL_CreateCond(); xs.done_cv=SDL_CreateCond();
    if (xs.mutex && xs.work_cv && xs.done_cv) xs.thread=SDL_CreateThread(xbr_worker,"realmrun-xbr",&xs);
    if (!xs.thread) { sdl_xbr_mt_shutdown(); return 0; }
    return 1;
}
static int xbr_reserve(int32_t **p,size_t *cap,size_t n)
{
    if (n <= *cap) return 1;
    if (n > SIZE_MAX / sizeof **p) return 0;
    void *q=realloc(*p,n*sizeof **p); if (!q) return 0; *p=q; *cap=n; return 1;
}
int sdl_xbr_mt_scale_indexed_rect(const uint8_t *src,const uint8_t pal[768],int w,int h,uint8_t *dst,int factor,int rx,int ry,int rw,int rh)
{
    int64_t ey=(int64_t)ry+rh, ex=(int64_t)rx+rw;
    int y0=ry<0?0:ry, y1=ey>h?h:(ey<INT_MIN?INT_MIN:(int)ey);
    int x0=rx<0?0:rx, x1=ex>w?w:(ex<INT_MIN?INT_MIN:(int)ex);
    if (!src || !pal || !dst || w<=0 || h<=0 || (factor!=2 && factor!=3) || rh<128 || y0>=y1 || x0>=x1 || y1-y0<128 || SDL_GetCPUCount()<2 || !SDL_AtomicCAS(&xs_busy,0,1))
        return realmrun_xbr_scale_indexed_rect_scratch(src,pal,w,h,dst,factor,rx,ry,rw,rh,NULL,0);
    if (!xbr_init()) {
        SDL_AtomicSet(&xs_busy,0);
        return realmrun_xbr_scale_indexed_rect_scratch(src,pal,w,h,dst,factor,rx,ry,rw,rh,NULL,0);
    }
    int mid=y0+(y1-y0)/2; size_t pitch=(size_t)(x1-x0)+4, rows=(size_t)(y1-mid)+4;
    if (pitch>SIZE_MAX/rows || !xbr_reserve(&xs.worker_luma,&xs.worker_cap,pitch*rows) || !xbr_reserve(&xs.main_luma,&xs.main_cap,pitch*((size_t)(mid-y0)+4))) {
        SDL_AtomicSet(&xs_busy,0);
        return realmrun_xbr_scale_indexed_rect_scratch(src,pal,w,h,dst,factor,rx,ry,rw,rh,NULL,0);
    }
    SDL_LockMutex(xs.mutex); xs.src=src; xs.pal=pal; xs.dst=dst; xs.w=w; xs.h=h; xs.factor=factor; xs.rx=x0; xs.rw=x1-x0; xs.y0=mid; xs.y1=y1; xs.done=0; xs.work=1; SDL_CondSignal(xs.work_cv); SDL_UnlockMutex(xs.mutex);
    int result=realmrun_xbr_scale_indexed_rect_scratch(src,pal,w,h,dst,factor,x0,y0,x1-x0,mid-y0,xs.main_luma,xs.main_cap);
    SDL_LockMutex(xs.mutex); while (!xs.done) SDL_CondWait(xs.done_cv,xs.mutex); result=result && xs.result; SDL_UnlockMutex(xs.mutex);
    SDL_AtomicSet(&xs_busy,0); return result;
}

static struct { SDL_Thread *thread; SDL_atomic_t done; int count; sdl_sfx_preload_entry entries[32]; } preload;
static int preload_worker(void *unused)
{
    (void)unused;
    for (int i=0;i<preload.count;i++) {
        sdl_sfx_preload_entry *e=&preload.entries[i]; e->err=1;
        FILE *f=fopen(e->path,"rb"); if (!f) continue;
        if (fseek(f,0,SEEK_END)!=0) { fclose(f); continue; }
        long n=ftell(f); if (n<=0 || n>16L*1024L*1024L || fseek(f,0,SEEK_SET)!=0) { fclose(f); continue; }
        uint8_t *buf=malloc((size_t)n); if (!buf) { fclose(f); continue; }
        size_t got=fread(buf,1,(size_t)n,f); fclose(f);
        realmrun_wav wav; realmrun_sound snd;
        if (got==(size_t)n && realmrun_wav_parse(buf,got,&wav)==REALMRUN_OK && realmrun_sound_from_wav(&wav,&snd)==REALMRUN_OK) {
            if (!snd.channels || (snd.bits!=8 && snd.bits!=16) ||
                snd.channels > got/(snd.bits/8u) ||
                snd.frames > got/((size_t)snd.channels*(snd.bits/8u))) { free(buf); continue; }
            size_t bytes=(size_t)snd.frames * snd.channels * (snd.bits/8u);
            uint8_t *pcm=malloc(bytes ? bytes : 1);
            if (pcm) { memcpy(pcm,snd.pcm,bytes); snd.pcm=pcm; e->snd=snd; e->err=0; }
        }
        free(buf);
    }
    SDL_AtomicSet(&preload.done,1); return 0;
}
void sdl_sfx_preload_shutdown(void)
{
    if (preload.thread) SDL_WaitThread(preload.thread,NULL);
    for (int i=0;i<preload.count;i++) free((void *)preload.entries[i].snd.pcm);
    memset(&preload,0,sizeof preload);
}
int sdl_sfx_preload_start(const char *const *paths,int count)
{
    if (preload.thread && !SDL_AtomicGet(&preload.done)) return 0;
    if (!paths || count<=0) return 0;
    if (count>32) count=32;
    for (int i=0;i<count;i++) if (!paths[i] || strlen(paths[i])>=sizeof preload.entries[i].path) return 0;
    sdl_sfx_preload_shutdown(); preload.count=count;
    for (int i=0;i<count;i++) memcpy(preload.entries[i].path,paths[i],strlen(paths[i])+1);
    preload.thread=SDL_CreateThread(preload_worker,"realmrun-sfx",NULL);
    if (!preload.thread) { sdl_sfx_preload_shutdown(); return 0; }
    return 1;
}
int sdl_sfx_preload_poll_ready(void) { return preload.thread && SDL_AtomicGet(&preload.done); }
int sdl_sfx_preload_take(int index,realmrun_sound *out)
{
    if (!out || !sdl_sfx_preload_poll_ready() || index<0 || index>=preload.count || preload.entries[index].err || !preload.entries[index].snd.pcm) return 0;
    *out=preload.entries[index].snd; memset(&preload.entries[index].snd,0,sizeof preload.entries[index].snd); return 1;
}
