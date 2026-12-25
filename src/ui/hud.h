/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_UI_HUD_H
#define REALMRUN_UI_HUD_H

#include <stddef.h>
#include <stdint.h>
#include "../core/controller.h"
#include "../core/error.h"
#include "../core/frontend_session.h"
#include "../core/options.h"
#include "../core/pcx.h"
#include "../core/redraw.h"
#include "diplo_report.h"
#include "victory_view.h"

#define REALMRUN_HUD_FB_W 640
#define REALMRUN_HUD_FB_H 480
#define REALMRUN_HUD_STRIP_H 20
#define REALMRUN_HUD_MAX_UNIT_KINDS 128

/* Framed Warlords III tactical screen layout (War3.RES Sec 14):
 * Map viewport at (36, 84, 456, 356), BORD_T (0,0,528,84), BORD_B (0,440,528,40),
 * BORD_L (0,84,36,356), BORD_R (492,84,36,356), MAINSCR right sidebar (528,0,112,480),
 * Minimap at (535,4,100,125), 3x3 command buttons at x=530,566,602 y=140,172,204 (34x30),
 * 2x4 stack unit slots at x=533,587 y=257,311,363,416 (47x47). */
#define REALMRUN_HUD_FRAMED_MAP_X 16
#define REALMRUN_HUD_FRAMED_MAP_Y 52
#define REALMRUN_HUD_FRAMED_MAP_W 496
#define REALMRUN_HUD_FRAMED_MAP_H 408
#define REALMRUN_HUD_MINIMAP_X    535
#define REALMRUN_HUD_MINIMAP_Y    4
#define REALMRUN_HUD_MINIMAP_W    100
#define REALMRUN_HUD_MINIMAP_H    125

#define REALMRUN_HUD_INCOMING_MODAL_X 160
#define REALMRUN_HUD_INCOMING_MODAL_Y 150
#define REALMRUN_HUD_INCOMING_MODAL_W 320
#define REALMRUN_HUD_INCOMING_MODAL_H 160

#define REALMRUN_HUD_OFFER_MODAL_X 180
#define REALMRUN_HUD_OFFER_MODAL_Y 160
#define REALMRUN_HUD_OFFER_MODAL_W 280
#define REALMRUN_HUD_OFFER_MODAL_H 140

/* City-conquest Victory view (W3CP F-08): sized for the title + the up-to-4
 * victory_view lines + a CLOSE button. */
#define REALMRUN_HUD_VICTORY_MODAL_X 180
#define REALMRUN_HUD_VICTORY_MODAL_Y 130
#define REALMRUN_HUD_VICTORY_MODAL_W 280
#define REALMRUN_HUD_VICTORY_MODAL_H 170

/* Hotseat turn hand-over banner (T-M4-06 slice 2): centred band drawn while
 * realmrun_frontend_session_banner_up() is 1 (S-M4-02 §3–§4/§8: the original
 * shows TURN.PCX art + hides city/army sprites; realmrun draws its OWN
 * procedural chrome — no original art ships, LEGAL §3/§4). */
#define REALMRUN_HUD_TURN_BANNER_X 120
#define REALMRUN_HUD_TURN_BANNER_Y 180
#define REALMRUN_HUD_TURN_BANNER_W 400
#define REALMRUN_HUD_TURN_BANNER_H 120

/* TURN.PCX banner art (recon 2026-11-08 GO slice): measured fixed origin of
 * the original hand-over bitmap; the blit uses the decoded image's own
 * extents (original measures 600x374) clipped like hud_fb_fill. SPEC-BLOCKED
 * (?) until L3-Proton-Compare: the transparency key of the ragged edges
 * (none applied — every index is blitted opaque over the D-017 underlay), the
 * three cls=19 text anchors, and the RES Sec-18 -> Section-0 `picts\`
 * order/index screen->bitmap mapping. */
#define REALMRUN_HUD_TURN_ART_X 20
#define REALMRUN_HUD_TURN_ART_Y 53

/* Bribery dialog (W3CP audit item 5): sized for title + target line + amount
 * line + ire preview + pay button, mirroring the offer-peace modal chrome. */
#define REALMRUN_HUD_BRIBE_MODAL_X 180
#define REALMRUN_HUD_BRIBE_MODAL_Y 140
#define REALMRUN_HUD_BRIBE_MODAL_W 280
#define REALMRUN_HUD_BRIBE_MODAL_H 180

/* Ruin-search confirm dialog (W3CP audit item 12): title + ruin line + hint +
 * SEARCH/CANCEL buttons, same chrome family as the offer-peace modal. */
#define REALMRUN_HUD_RUIN_MODAL_X 180
#define REALMRUN_HUD_RUIN_MODAL_Y 160
#define REALMRUN_HUD_RUIN_MODAL_W 280
#define REALMRUN_HUD_RUIN_MODAL_H 140

/* Stack split / group dialog (P1-UI-WIRING): title + party line + size
 * shifter + SPLIT/CANCEL button row (same chrome family as the ruin modal). */
#define REALMRUN_HUD_SPLIT_MODAL_X 180
#define REALMRUN_HUD_SPLIT_MODAL_Y 115
#define REALMRUN_HUD_SPLIT_MODAL_W 300
#define REALMRUN_HUD_SPLIT_MODAL_H 250

/* Strategic City Report dialog (DLG_BIG.PCX 620x460: minimap + bar graph) */
#define REALMRUN_HUD_REPORT_MODAL_X 10
#define REALMRUN_HUD_REPORT_MODAL_Y 10
#define REALMRUN_HUD_REPORT_MODAL_W 620
#define REALMRUN_HUD_REPORT_MODAL_H 460

/* Framed Warlords III popup window (SETS/Fantasy/DLG_SMAL.PCX, 357x275)
 * centred over the 496x408 tactical map viewport, with BUT_MED.PCX (138x33)
 * and BUT_SMAL.PCX (102x33) parchment scroll buttons. */
#define REALMRUN_HUD_DLG_SMAL_X 85
#define REALMRUN_HUD_DLG_SMAL_Y 118
#define REALMRUN_HUD_DLG_SMAL_W 357
#define REALMRUN_HUD_DLG_SMAL_H 275

/* Hero Info & 4-slot Item Satchel (SETS/Fantasy/DLG_HINF.PCX, 380x295) */
#define REALMRUN_HUD_DLG_HINF_X 73
#define REALMRUN_HUD_DLG_HINF_Y 108
#define REALMRUN_HUD_DLG_HINF_W 380
#define REALMRUN_HUD_DLG_HINF_H 295

/* Overland Item Pickup Popup (SETS/Fantasy/DLG_IPOP.PCX, 249x162) */
#define REALMRUN_HUD_DLG_IPOP_X 139
#define REALMRUN_HUD_DLG_IPOP_Y 174
#define REALMRUN_HUD_DLG_IPOP_W 249
#define REALMRUN_HUD_DLG_IPOP_H 162

/* Hero Abilities & Free Skill Selection (SETS/Fantasy/DLG_ABIL.PCX, 510x445) */
#define REALMRUN_HUD_DLG_ABIL_X 65
#define REALMRUN_HUD_DLG_ABIL_Y 18
#define REALMRUN_HUD_DLG_ABIL_W 510
#define REALMRUN_HUD_DLG_ABIL_H 445

/* Hero Death Notice (SETS/Fantasy/DLG_DETH.PCX, 445x200) */
#define REALMRUN_HUD_DLG_DETH_X 97
#define REALMRUN_HUD_DLG_DETH_Y 140
#define REALMRUN_HUD_DLG_DETH_W 445
#define REALMRUN_HUD_DLG_DETH_H 200

#define REALMRUN_HUD_MAX_HER_ART 16

/* Abstract UI action for keyboard or raw controller buttons. */
typedef enum {
    REALMRUN_HUD_ACT_NONE = 0,
    REALMRUN_HUD_ACT_CONFIRM,
    REALMRUN_HUD_ACT_BACK,
    REALMRUN_HUD_ACT_LEFT,
    REALMRUN_HUD_ACT_RIGHT,
    REALMRUN_HUD_ACT_UP,
    REALMRUN_HUD_ACT_DOWN,
    REALMRUN_HUD_ACT_OPEN_PEACE,
    REALMRUN_HUD_ACT_OPEN_BRIBE,
    REALMRUN_HUD_ACT_SEARCH_RUIN,
    REALMRUN_HUD_ACT_OPEN_HERO,
    REALMRUN_HUD_ACT_OPEN_ABILITIES,
    REALMRUN_HUD_ACT_OPEN_SPELLBOOK,
    REALMRUN_HUD_ACT_OPEN_QUEST,
    REALMRUN_HUD_ACT_CITY_OPS,
    REALMRUN_HUD_ACT_CYCLE_HERO,
    REALMRUN_HUD_ACT_OPEN_SPLIT,
    REALMRUN_HUD_ACT_OPEN_REPORT,
    REALMRUN_HUD_ACT_TOGGLE_HISTORY,
    REALMRUN_HUD_ACT_OPEN_OPTIONS,
    REALMRUN_HUD_ACT_END_TURN,
    REALMRUN_HUD_ACT_OPEN_DIPLO,
    REALMRUN_HUD_ACT_OPEN_HELP,
    REALMRUN_HUD_ACT_OPEN_INSPECT,
    REALMRUN_HUD_ACT_DEFEND,
    REALMRUN_HUD_ACT_OPTIONS_TAB,
} realmrun_hud_action;

typedef enum {
    REALMRUN_REPORT_CITY = 0,
    REALMRUN_REPORT_ARMY,
    REALMRUN_REPORT_GOLD,
    REALMRUN_REPORT_PROD,
    REALMRUN_REPORT_HEROES,
    REALMRUN_REPORT_WINNING,
    REALMRUN_REPORT_RUINS,
    REALMRUN_REPORT_SITES,
    REALMRUN_REPORT_COUNT
} realmrun_report_kind;

/* Result / intent returned to caller from realmrun_hud_apply_action. */
typedef enum {
    REALMRUN_HUD_RES_NONE = 0,
    REALMRUN_HUD_RES_REDRAW,
    REALMRUN_HUD_RES_END_TURN,
    REALMRUN_HUD_RES_PEACE_ACCEPTED,
    REALMRUN_HUD_RES_PEACE_OFFERED,
    REALMRUN_HUD_RES_BRIBE_PAID,
    REALMRUN_HUD_RES_RUIN_SEARCHED,
    REALMRUN_HUD_RES_HERO_HIRED,
    REALMRUN_HUD_RES_SPELL_CAST,
    REALMRUN_HUD_RES_STACK_SPLIT,
    REALMRUN_HUD_RES_OPTIONS_CHANGED
} realmrun_hud_result;

/* Modal peace / hero / item dialog state. */
typedef enum {
    REALMRUN_HUD_MODAL_NONE = 0,
    REALMRUN_HUD_MODAL_INCOMING_PEACE,
    REALMRUN_HUD_MODAL_OFFER_PEACE,
    REALMRUN_HUD_MODAL_VICTORY,      /* city-conquest Victory view (W3CP F-08) */
    REALMRUN_HUD_MODAL_OFFER_BRIBE,  /* bribery dialog (W3CP audit item 5, F-02) */
    REALMRUN_HUD_MODAL_SEARCH_RUIN,  /* ruin-search confirm (audit item 12) */
    REALMRUN_HUD_MODAL_RUIN_RESULT,  /* ruin-search outcome report */
    REALMRUN_HUD_MODAL_HERO_INFO,    /* DLG_HINF.PCX hero stats + 4-slot satchel */
    REALMRUN_HUD_MODAL_ITEM_PICKUP,  /* DLG_IPOP.PCX overland item bag pickup */
    REALMRUN_HUD_MODAL_HERO_OFFER,   /* "HERO OFFERS TO JOIN!" turn-start hire */
    REALMRUN_HUD_MODAL_HERO_LEVELUP, /* DLG_ABIL.PCX level-up & free skill pick */
    REALMRUN_HUD_MODAL_HERO_DEATH,   /* DLG_DETH.PCX hero slain + satchel drop */
    REALMRUN_HUD_MODAL_SPELLBOOK,    /* Hero learned spells casting dialog */
    REALMRUN_HUD_MODAL_QUEST,        /* QUEST.PCX hero quest offer / progress */
    REALMRUN_HUD_MODAL_QUEST_DONE,   /* QUEST.PCX quest completed reward report */
    REALMRUN_HUD_MODAL_CITY_CAPTURE, /* P1-CITY-OPS occupy/pillage/sack choice */
    REALMRUN_HUD_MODAL_CITY_OPS,     /* P1-CITY-OPS production/upgrade/vector screen */
    REALMRUN_HUD_MODAL_SPLIT,        /* P1-UI-WIRING stack split/group dialog */
    REALMRUN_HUD_MODAL_CITY_REPORT,  /* Strategic City Report (minimap + bar graph) */
    REALMRUN_HUD_MODAL_OPTIONS,      /* In-game Preferences / W3CP switches (DLG_MED) */
    REALMRUN_HUD_MODAL_DIPLO, REALMRUN_HUD_MODAL_SAGE, REALMRUN_HUD_MODAL_INSPECT, REALMRUN_HUD_MODAL_HELP
} realmrun_hud_modal_kind;

#define REALMRUN_HUD_OPT_ROW_COUNT 11
#define REALMRUN_HUD_OPT_AUDIO_ROWS 12
#define REALMRUN_HUD_OPT_MAX_ROWS 12
#define REALMRUN_HUD_OPT_ROW_Y 64
#define REALMRUN_HUD_OPT_ROW_H 18
#define REALMRUN_HUD_OPT_PAGE_COUNT 2
#define REALMRUN_HUD_DLG_MED_X 61
#define REALMRUN_HUD_DLG_MED_Y 53
#define REALMRUN_HUD_DLG_MED_W 518
#define REALMRUN_HUD_DLG_MED_H 374

typedef struct {
    realmrun_hud_modal_kind kind;
    int target_side;          /* offering side (INCOMING) or recipient side (OFFER) */
    int selected_button;      /* 0 = Accept/Send/Drop, 1 = Decline/Cancel/Close */
    int eligible_targets[REALMRUN_GAME_MAX_SIDES];
    int eligible_count;
    int eligible_index;
    int amount_index;         /* BRIBE: index into realmrun_diplo_bribe_amounts */
    int selected_slot;        /* HERO_INFO: selected satchel slot 0..3 */
    uint8_t options_page;     /* 0 = Audio & Gameplay, 1 = Display & Controls */
    int ruin_kind;            /* RUIN_RESULT: realmrun_ruin_outcome_kind */
    long ruin_amount;         /* RUIN_RESULT: gold / mana / allies rolled */
    int item_dropped;         /* RUIN_RESULT: 1 if satchel was full -> dropped bag */
    uint8_t item_icon;        /* RUIN_RESULT / ITEM_PICKUP: ITEMS.PCX 0..31 */
    uint16_t item_value;      /* RUIN_RESULT / ITEM_PICKUP: gold value */
    int item_bonus;           /* RUIN_RESULT / ITEM_PICKUP: +N combat bonus */
    char item_name[36];       /* RUIN_RESULT / ITEM_PICKUP: item display name */
    int city_index;           /* CITY_CAPTURE / CITY_OPS: acted-on city index */
    int split_take;           /* SPLIT: units moved into the new stack (1..max-1) */
    int split_max;            /* SPLIT: unit count of the stack when opened */
    uint8_t report_kind;      /* CITY_REPORT: 0=City..6=Ruins (realmrun_report_kind) */
    uint8_t report_history_mode; /* CITY_REPORT: 0=Report, 1=History graph */
    int report_scroll;        /* CITY_REPORT: list row scroll offset */
    uint8_t city_ops_mode;    /* CITY_OPS: 0=MAIN, 1=BUY_SLOT, 2=VECTOR, 3=RAZE_CONFIRM */
    int     city_ops_scroll;  /* CITY_OPS: scroll offset in pickers */
    int sage_ruin_index;
    int diplo_sel_side;       /* DIPLO: selected empire side */
    uint16_t inspect_x;
    uint16_t inspect_y;
} realmrun_hud_peace_dialog;

/* Configuration for HUD initialization. Zero-initialization is safe:
 * - ink == bg falls back to ink = 255, bg = 0 (or bg = ink ^ 255u if bg != 0)
 * - ink == frame falls back to frame = ink ^ 255u (like realmrun_seat_overlay_init)
 * - all-zero side_colour[0..8] falls back to { 1, 2, 3, 4, 5, 6, 7, 8, 9 }
 * - map_dst_x / map_dst_y default to (0, 0).
 * - turn_art == NULL keeps the procedural D-017 banner band (art optional). */
typedef enum {
    REALMRUN_TEXT_UI_SM = 0,
    REALMRUN_TEXT_UI_MD,
    REALMRUN_TEXT_DISPLAY_SM,
    REALMRUN_TEXT_DISPLAY_MD,
    REALMRUN_TEXT_DISPLAY_LG
} realmrun_text_style;

typedef enum {
    REALMRUN_TEXT_ALIGN_LEFT = 0,
    REALMRUN_TEXT_ALIGN_CENTER,
    REALMRUN_TEXT_ALIGN_RIGHT
} realmrun_text_align;

typedef struct realmrun_text_renderer {
    void *ctx;
    int (*measure_text)(void *ctx, const char *str, realmrun_text_style style);
    void (*draw_text)(void *ctx, uint8_t *fb, int fb_w, int fb_h, int pitch,
                      int x, int y, const char *str, uint8_t color,
                      int shadow_color, realmrun_text_style style,
                      realmrun_text_align align);
} realmrun_text_renderer;

typedef struct {
    uint8_t ink;              /* foreground mark/text index; 0 with bg==0 -> 255 */
    uint8_t frame;            /* border/outline index; equal to ink -> ink ^ 255u */
    uint8_t bg;               /* strip & modal background fill index; default 0 */
    uint8_t side_colour[REALMRUN_GAME_MAX_SIDES]; /* palette index per side 0..8 */
    int map_dst_x;            /* framebuffer X origin of map viewport (0 today) */
    int map_dst_y;            /* framebuffer Y origin of map viewport (0 today) */
    /* TURN.PCX banner art (recon 2026-11-08): borrowed decode; NULL keeps the
     * procedural D-017 band. `session_palette` (768 bytes RGB, borrowed) builds
     * a deterministic nearest-index LUT at init (ties -> lowest index); a NULL
     * palette blits raw PCX indexes. Both zero-init-safe. */
    const realmrun_pcx *turn_art;
    const uint8_t *session_palette;
    realmrun_redraw *redraw;  /* optional dirty-rect sink (D-016) */

    /* Optional framed tactical screen art (MAINSCR.PCX, BORD_T..R.PCX,
     * PROGRESS.PCX, SHIELD.PCX, ARMY PCX, FLAGS DISC.PCX).
     * When mainscr_art is NULL, the 20px strip fallback is used unchanged. */
    const realmrun_pcx *mainscr_art;
    const realmrun_pcx *bord_t_art;
    const realmrun_pcx *bord_b_art;
    const realmrun_pcx *bord_l_art;
    const realmrun_pcx *bord_r_art;
    const realmrun_pcx *progress_art;
    const realmrun_pcx *shield_art;
    const realmrun_pcx *but_main_art;
    const realmrun_pcx *mvarrow_art;
    const realmrun_pcx *cursors_art;
    const realmrun_pcx *hidden_art;
    const realmrun_pcx *ship_art;
    const realmrun_pcx *dlg_smal_art;
    const realmrun_pcx *but_med_art;
    const realmrun_pcx *but_smal_art;
    const realmrun_pcx *victory_art;
    const realmrun_pcx *bribe_art;
    const realmrun_pcx *sage_art;
    const realmrun_pcx *items_art;
    const realmrun_pcx *dlg_hinf_art;
    const realmrun_pcx *dlg_ipop_art;
    const realmrun_pcx *dlg_abil_art;
    const realmrun_pcx *dlg_deth_art;
    const realmrun_pcx *dlg_big_art;
    const realmrun_pcx *dlg_med_art;
    const realmrun_pcx *butt_std_art;
    const realmrun_pcx *frame200_art;
    const realmrun_pcx *quest_art;
    const realmrun_pcx *advisor_art[4];
    const realmrun_pcx *raze_art;
    const realmrun_pcx *hero_male_art[REALMRUN_HUD_MAX_HER_ART];
    const realmrun_pcx *hero_female_art[REALMRUN_HUD_MAX_HER_ART];
    const realmrun_pcx *unit_art[REALMRUN_GAME_MAX_SIDES];
    const realmrun_pcx *flag_art[REALMRUN_GAME_MAX_SIDES];
    uint8_t side_shield_slot[REALMRUN_GAME_MAX_SIDES]; /* 0..8 cell in SHIELD.PCX */
    int unit_kind_count;
    const realmrun_pcx *unit_kind_art[REALMRUN_HUD_MAX_UNIT_KINDS];
    const char *unit_kind_name[REALMRUN_HUD_MAX_UNIT_KINDS];
    const uint8_t (*unit_kind_lut)[256];
    const uint8_t (*unit_kind_key)[256];

    /* Optional TTF/external text renderer (SDL-free callback; NULL -> 5x7 font) */
    const realmrun_text_renderer *text_ren;
    int campaign_chapter; /* 0 = scenario/skirmish, >=1 = campaign "Ch. N" */
    realmrun_options *options; /* optional mutable preferences storage */
} realmrun_hud_config;

#define REALMRUN_HUD_PATH_CAP 256

/* Cursor sprite kinds from PICTS/Cursors.pcx (9x8 grid of 32x25 cells). */
typedef enum {
    REALMRUN_HUD_CURSOR_ARROW   = 0, /* col 0, row 0, hotspot (0,0) */
    REALMRUN_HUD_CURSOR_HAND    = 1, /* col 0, row 1, hotspot (6,0) */
    REALMRUN_HUD_CURSOR_BOOTS   = 2, /* col 0..3, row 2, hotspot (12,12) */
    REALMRUN_HUD_CURSOR_WINGS   = 3, /* col 4..7, row 3, hotspot (12,12) */
    REALMRUN_HUD_CURSOR_SWORD   = 4, /* col 1, row 1, hotspot (12,12) */
    REALMRUN_HUD_CURSOR_ANVIL   = 5, /* col 5..8, row 0, hotspot (12,12) */
    REALMRUN_HUD_CURSOR_MAGNIFY = 6, /* col 4, row 1, hotspot (12,12) */
    REALMRUN_HUD_CURSOR_STOP    = 7  /* col 6, row 1, hotspot (12,12) */
} realmrun_hud_cursor_kind;

/* HUD view-model state. */
typedef struct {
    /* Cached session state for dirty tracking */
    int synced;
    int turn;
    int current_side;
    int32_t gold;
    int is_ai;
    int peace_pending;
    int no_war_targets_notice;
    int no_bribe_notice;      /* OPEN_BRIBE refused (no target / no funds) chip */
    int no_search_notice;     /* SEARCH_RUIN refused (no stack / no ruin / searched) */
    int banner_up;            /* cached hand-over-banner state (dirty tracking) */

    /* Per-turn bitmask of sides (bit s = 1u << s) whose incoming peace offer
     * was declined by current_side this turn; cleared when turn or current_side
     * changes. */
    uint16_t declined_peace_mask;

    /* Selected stack tracking */
    int selected_stack_index;
    uint16_t selected_stack_x;
    uint16_t selected_stack_y;

    /* Palette indices & viewport offset */
    uint8_t ink;
    uint8_t frame;
    uint8_t bg;
    uint8_t side_colour[REALMRUN_GAME_MAX_SIDES];
    int map_dst_x;
    int map_dst_y;

    /* Active modal dialog */
    realmrun_hud_peace_dialog dialog;

    /* Built city-conquest Victory view while dialog.kind == MODAL_VICTORY
     * (W3CP F-08; the level line appears only when the fix is enabled). */
    realmrun_victory_view victory;

    /* TURN.PCX banner art (recon 2026-11-08): borrowed decode + LUT + chromakey */
    const realmrun_pcx *turn_art; /* NULL -> procedural band only (fallback) */
    uint8_t turn_art_lut[256];    /* art palette index -> session palette index */
    uint8_t turn_art_key[256];    /* 1 for chromakey magenta/corner background */
    int turn_art_mapped;          /* 1 when the LUT was built from a palette */

    /* Framed tactical chrome art (borrowed) + palette LUTs & chroma keys */
    const realmrun_pcx *mainscr_art;
    const realmrun_pcx *bord_t_art;
    const realmrun_pcx *bord_b_art;
    const realmrun_pcx *bord_l_art;
    const realmrun_pcx *bord_r_art;
    const realmrun_pcx *progress_art;
    const realmrun_pcx *shield_art;
    const realmrun_pcx *but_main_art;
    const realmrun_pcx *mvarrow_art;
    const realmrun_pcx *cursors_art;
    const realmrun_pcx *hidden_art;
    const realmrun_pcx *ship_art;
    const realmrun_pcx *dlg_smal_art;
    const realmrun_pcx *but_med_art;
    const realmrun_pcx *but_smal_art;
    const realmrun_pcx *victory_art;
    const realmrun_pcx *bribe_art;
    const realmrun_pcx *sage_art;
    const realmrun_pcx *items_art;
    const realmrun_pcx *dlg_hinf_art;
    const realmrun_pcx *dlg_ipop_art;
    const realmrun_pcx *dlg_abil_art;
    const realmrun_pcx *dlg_deth_art;
    const realmrun_pcx *dlg_big_art;
    const realmrun_pcx *dlg_med_art;
    const realmrun_pcx *butt_std_art;
    const realmrun_pcx *frame200_art;
    const realmrun_pcx *quest_art;
    const realmrun_pcx *advisor_art[4];
    const realmrun_pcx *raze_art;
    const realmrun_pcx *hero_male_art[REALMRUN_HUD_MAX_HER_ART];
    const realmrun_pcx *hero_female_art[REALMRUN_HUD_MAX_HER_ART];
    const realmrun_pcx *unit_art[REALMRUN_GAME_MAX_SIDES];
    const realmrun_pcx *flag_art[REALMRUN_GAME_MAX_SIDES];
    uint8_t side_shield_slot[REALMRUN_GAME_MAX_SIDES];
    int unit_kind_count;
    const realmrun_pcx *unit_kind_art[REALMRUN_HUD_MAX_UNIT_KINDS];
    const char *unit_kind_name[REALMRUN_HUD_MAX_UNIT_KINDS];
    const uint8_t (*unit_kind_lut)[256];
    const uint8_t (*unit_kind_key)[256];
    uint8_t mainscr_lut[256];
    uint8_t bord_t_lut[256];
    uint8_t bord_t_key[256];
    uint8_t bord_b_lut[256];
    uint8_t bord_b_key[256];
    uint8_t bord_l_lut[256];
    uint8_t bord_l_key[256];
    uint8_t bord_r_lut[256];
    uint8_t bord_r_key[256];
    uint8_t progress_lut[256];
    uint8_t progress_key[256];
    uint8_t shield_lut[256];
    uint8_t shield_key[256];
    uint8_t but_main_lut[256];
    uint8_t but_main_key[256];
    uint8_t mvarrow_lut[256];
    uint8_t mvarrow_key[256];
    uint8_t cursors_lut[256];
    uint8_t cursors_key[256];
    uint8_t hidden_lut[256];
    uint8_t hidden_key[256];
    uint8_t dlg_smal_lut[256];
    uint8_t dlg_smal_key[256];
    uint8_t but_med_lut[256];
    uint8_t but_med_key[256];
    uint8_t but_smal_lut[256];
    uint8_t but_smal_key[256];
    uint8_t victory_lut[256];
    uint8_t bribe_lut[256];
    uint8_t sage_lut[256];
    uint8_t items_lut[256];
    uint8_t items_key[256];
    uint8_t dlg_hinf_lut[256];
    uint8_t dlg_hinf_key[256];
    uint8_t dlg_ipop_lut[256];
    uint8_t dlg_ipop_key[256];
    uint8_t dlg_abil_lut[256];
    uint8_t dlg_abil_key[256];
    uint8_t dlg_deth_lut[256];
    uint8_t dlg_deth_key[256];
    uint8_t dlg_big_lut[256];
    uint8_t dlg_big_key[256];
    uint8_t dlg_med_lut[256];
    uint8_t dlg_med_key[256];
    uint8_t butt_std_lut[256];
    uint8_t butt_std_key[256];
    uint8_t frame200_lut[256];
    uint8_t frame200_key[256];
    uint8_t quest_lut[256];
    uint8_t advisor_lut[4][256];
    uint8_t advisor_key[4][256];
    uint8_t raze_lut[256];
    uint8_t raze_key[256];
    uint8_t hero_male_lut[REALMRUN_HUD_MAX_HER_ART][256];
    uint8_t hero_male_key[REALMRUN_HUD_MAX_HER_ART][256];
    uint8_t hero_female_lut[REALMRUN_HUD_MAX_HER_ART][256];
    uint8_t hero_female_key[REALMRUN_HUD_MAX_HER_ART][256];
    uint8_t grey_idx;
    uint8_t ship_lut[REALMRUN_GAME_MAX_SIDES][256];
    uint8_t ship_key[256];
    uint8_t unit_lut[REALMRUN_GAME_MAX_SIDES][256];
    uint8_t unit_key[REALMRUN_GAME_MAX_SIDES][256];
    uint8_t flag_lut[REALMRUN_GAME_MAX_SIDES][256];
    uint8_t flag_key[REALMRUN_GAME_MAX_SIDES][256];
    uint8_t unit_kind_fallback_lut[REALMRUN_HUD_MAX_UNIT_KINDS][256];
    uint8_t unit_kind_fallback_key[REALMRUN_HUD_MAX_UNIT_KINDS][256];
    uint8_t unit_kind_has_fallback_lut[REALMRUN_HUD_MAX_UNIT_KINDS];
    uint8_t green_idx;
    uint8_t gold_idx;
    uint8_t dark_idx;
    uint8_t white_idx;
    uint8_t scroll_ink_idx;
    uint8_t stack_dir[REALMRUN_STACK_POOL];  /* 0..7 facing (0=N..4=S..7=NW) */
    uint8_t stack_anim[REALMRUN_STACK_POOL]; /* 0..3 walk/stand frame (3=stand) */
    uint8_t sidebar_unit_sel_mask;
    uint16_t stack_goal_x[REALMRUN_STACK_POOL];
    uint16_t stack_goal_y[REALMRUN_STACK_POOL];
    uint8_t stack_has_goal[REALMRUN_STACK_POOL];

    /* Movement path line overlay (PICTS/MVARROW.PCX) */
    uint16_t path_x[REALMRUN_HUD_PATH_CAP];
    uint16_t path_y[REALMRUN_HUD_PATH_CAP];
    uint8_t  path_grey[REALMRUN_HUD_PATH_CAP]; /* 0 = turn 1 (red), 1 = turn 3+ (silver), 2 = turn 2 (yellow) */
    uint8_t  path_tiers_explicit;              /* 1 = caller populated 0/2/1 tiers; 0 = legacy 0/1 */
    int      path_len;                         /* total points in path_x/y (0 = hidden) */
    int      path_start;                       /* first visible step index (>= 1) */

    /* Smart software cursor (PICTS/Cursors.pcx): visible only for mouse / analog stick */
    int      cursor_visible;
    int      cursor_x;
    int      cursor_y;
    uint8_t  cursor_kind;
    uint8_t  cursor_anim;
    int      cursor_skip_software; /* 1 => GPU renderer draws cursor overlay */
    int      march_interp_active;  /* 1 => apply pixel offset to march_interp_stack */
    int      march_interp_stack;   /* stack pool index for sub-tile interpolation */
    int      march_interp_ox;      /* pixel X offset from destination tile */
    int      march_interp_oy;      /* pixel Y offset from destination tile */
    char hover_tooltip[160];
    int hover_x;
    int hover_y;
    int hover_visible;
    uint8_t input_mode;       /* 0 = Mouse/KB, 1 = Gamepad, 2 = Touch */

    int  spell_target_mode_enabled;
    int  spell_target_active;
    int  spell_target_idx;
    int  spell_target_hero_id;
    uint16_t spell_target_tx;
    uint16_t spell_target_ty;
    char spell_target_name[48];
    char spell_target_error[32];
    char spell_cast_notice[32];

    /* Redraw integration */
    uint8_t render_map_only;
    realmrun_redraw *redraw;  /* borrowed dirty-rect scheduler */
    uint64_t marks;           /* count of dirty rects emitted (for tests) */
    const realmrun_text_renderer *text_ren; /* optional TTF text renderer */
    int campaign_chapter;     /* 0 = skirmish, >=1 = campaign Ch. N */
    realmrun_options *options_ptr; /* borrowed external options (NULL -> options_buf) */
    realmrun_options  options_buf;
} realmrun_hud_view_model;

/* Initialize view-model with zero-init-safe defaults (cfg may be NULL). */
void realmrun_hud_init(realmrun_hud_view_model *hud, const realmrun_hud_config *cfg);

/* Synchronize HUD with current session state (strip fields + incoming peace
 * offer modal queue for human sides).
 * Returns 1 if any visible HUD property changed (and marks dirty rects), 0 otherwise. */
int realmrun_hud_sync(realmrun_hud_view_model *hud, const realmrun_frontend_session *fs);

/* Select a live stack to highlight (-1 or invalid/dead slot to clear selection).
 * Uses `fs` (may be NULL if only clearing without dirty projection) to project
 * old and new tile rectangles and emit dirty rects to `hud->redraw`. */
void realmrun_hud_select_stack(realmrun_hud_view_model *hud,
                               const realmrun_frontend_session *fs,
                               int stack_index);

/* Translate a keyboard key (`REALMRUN_KEY_*` or ASCII code from controller.h)
 * or raw controller button (`realmrun_ctrl_button`) into a `realmrun_hud_action`
 * according to the current modal state (`realmrun_hud_blocks_map_input(hud)`). */
/* P1-UI-WIRING: pure split-dialog FSM (see .c) — headless testable. */
realmrun_err realmrun_hud_split_dialog_action(realmrun_hud_view_model *hud,
                                              realmrun_hud_action act,
                                              realmrun_hud_result *out_res);
realmrun_hud_action realmrun_hud_key_action(const realmrun_hud_view_model *hud, int key);
realmrun_hud_action realmrun_hud_button_action(const realmrun_hud_view_model *hud,
                                               realmrun_ctrl_button btn);

/* Apply an abstract UI action. Writes resulting intent into `out_res` (if non-NULL). */
realmrun_err realmrun_hud_apply_action(realmrun_hud_view_model *hud,
                                       realmrun_frontend_session *fs,
                                       realmrun_hud_action act,
                                       realmrun_hud_result *out_res);

/* Returns 1 if a modal dialog is currently open (blocking map scroll/zoom/quit), 0 otherwise. */
int realmrun_hud_blocks_map_input(const realmrun_hud_view_model *hud);

/* Open the DLG_IPOP.PCX overland item pickup modal for a newly acquired item. */
void realmrun_hud_open_item_pickup(realmrun_hud_view_model *hud,
                                   const realmrun_item *item,
                                   uint8_t icon_idx);

/* Open the sage dialog for the given ruin. */
void realmrun_hud_open_sage(realmrun_hud_view_model *hud, int ruin_index);

/* Open the inspect dialog for the given map tile. */
void realmrun_hud_open_inspect(realmrun_hud_view_model *hud, unsigned tx, unsigned ty);

/* Open the help dialog. */
void realmrun_hud_open_help(realmrun_hud_view_model *hud);

/* Enable or disable spell target mode. */
void realmrun_hud_set_spell_target_mode(realmrun_hud_view_model *hud, int enabled);

void realmrun_hud_cursor_geom(uint8_t cursor_kind, uint8_t cursor_anim,
                              int *out_cell_x, int *out_cell_y,
                              int *out_hx, int *out_hy);

/* Render HUD overlays (visible stack markers over the map viewport, top 640x20
 * strip, and active modal dialog) into the 8bpp indexed framebuffer.
 * `pitch`: bytes per row (0 means `fb_w`). Allocates nothing. */
void realmrun_hud_render(const realmrun_hud_view_model *hud,
                         const realmrun_frontend_session *fs,
                         uint8_t *fb, int fb_w, int fb_h, int pitch);

/* Draw `str` with the HUD's built-in 5x7 bitmap font at (x, y) into an 8bpp
 * indexed framebuffer (fb_w x fb_h, row pitch `pitch`; 0 => fb_w) using palette
 * index `idx`. Bounds-clipped per pixel, allocates nothing. Exposed so the SDL
 * setup-screen phase (T-M4-06 slice 2) renders with the same font without
 * duplicating the glyph table. */
void realmrun_hud_font_text(uint8_t *fb, int fb_w, int fb_h, int pitch,
                            int x, int y, const char *str, uint8_t idx);

#endif /* REALMRUN_UI_HUD_H */
