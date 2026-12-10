/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_RULES_H
#define REALMRUN_RULES_H

#include <stddef.h>

#include "error.h"
#include "rul.h"

/* Typed view over a parsed .rul document for the 72 keys of FORMATS.md
 * §"Rules semantics (S-M5-01)". The low-level rul.c parser (rul.h) proves the
 * grammar and value *shapes*; this layer gives each documented key a named,
 * shape-checked slot grouped by its [SECTION], plus a loader, per-field status,
 * and a clamp helper for the four [COMBAT] *Limit ranges.
 *
 * IMPORTANT (clean-room / LEGAL.md §3-§4): this file contains NO original
 * balance values. The built-in placeholders below are deliberately neutral
 * (integer 0, range [0,0], dice 0d0+0 -> EV 0, switch Off, tier UNSET) and are
 * NOT the game's tuned numbers. A caller MUST load a real Default.rul /
 * Frontier.rul to obtain meaningful values; any field left at its placeholder
 * reports status MISSING so callers never mistake a placeholder for a value. */

/* The documented ordinal tier scale `VeryLow < Low < Average < High < VeryHigh`
 * (FORMATS S-M5-01). UNSET is the neutral placeholder for an unloaded/missing
 * tier key and is ordered below VeryLow so comparisons stay well-defined. The
 * numeric effect of each tier per subsystem is `(?)` in the spec (L3 parity). */
typedef enum {
    REALMRUN_TIER_UNSET = 0,
    REALMRUN_TIER_VERYLOW,
    REALMRUN_TIER_LOW,
    REALMRUN_TIER_AVERAGE,
    REALMRUN_TIER_HIGH,
    REALMRUN_TIER_VERYHIGH,
} realmrun_tier;

/* The five value shapes a rules key can take (a typed restatement of the .rul
 * grammar's value kinds, with the tier scale broken out from bare words). */
typedef enum {
    REALMRUN_RULE_SHAPE_INTEGER, /* plain count / percent / gold / turn */
    REALMRUN_RULE_SHAPE_RANGE,   /* inclusive [min,max] clamp band */
    REALMRUN_RULE_SHAPE_DICE,    /* NdM+K roll */
    REALMRUN_RULE_SHAPE_ONOFF,   /* On/Off feature switch */
    REALMRUN_RULE_SHAPE_TIER,    /* VeryLow..VeryHigh ordinal */
} realmrun_rule_shape;

/* Load outcome for a single key. */
typedef enum {
    REALMRUN_RULE_OK,         /* present in the .rul with the expected shape */
    REALMRUN_RULE_MISSING,    /* absent; slot holds the neutral placeholder */
    REALMRUN_RULE_WRONGSHAPE, /* present but wrong value shape; placeholder kept */
} realmrun_rule_status;

/* One typed key slot. `shape` is fixed by the schema; `status` records the load
 * outcome; `v` holds the value (or the neutral placeholder when not OK). */
typedef struct {
    realmrun_rule_shape shape;
    realmrun_rule_status status;
    union {
        long integer;
        struct { long min, max; } range;
        struct { long n, m, k; } dice;
        int onoff;
        realmrun_tier tier;
    } v;
} realmrun_rule;

/* --- The typed model, grouped by the eight [SECTION]s (S-M5-01 order). --- */

typedef struct {
    realmrun_rule firstherocost;                   /* dice */
    realmrun_rule nextherocost;                    /* dice */
    realmrun_rule firstherochance;                 /* integer % */
    realmrun_rule firstheromultiplayerchance;      /* integer % */
    realmrun_rule nextherochance;                  /* integer % */
    realmrun_rule nextheromultiplayerchance;       /* integer % */
    realmrun_rule bonusheroesifnone;               /* on/off */
    realmrun_rule extrabonusheroesifnonemultiplayer; /* on/off */
    realmrun_rule bonusheroesifnoneturn;           /* integer turn */
    realmrun_rule initialheroes;                   /* on/off */
    realmrun_rule initialtype1heroes;              /* on/off */
    realmrun_rule subsequentheroes;                /* on/off */
    realmrun_rule maxheroesperside;                /* integer count */
    realmrun_rule xpforblessing;                   /* integer XP */
    realmrun_rule xpforeasyquest;                  /* integer XP */
    realmrun_rule xpforaveragequest;               /* integer XP */
    realmrun_rule xpforhardquest;                  /* integer XP */
    realmrun_rule xpforvictoryincity;              /* integer XP */
    realmrun_rule xpforvictoryinopen;              /* integer XP */
    realmrun_rule xpfordefence;                    /* integer XP */
    realmrun_rule xpforsearching;                  /* integer XP */
} realmrun_heroes_rules;

typedef struct {
    realmrun_rule newheroallies;   /* on/off */
    realmrun_rule heroallynumbers; /* tier */
    realmrun_rule heroallyquality; /* tier */
    realmrun_rule firstheroallies; /* on/off */
} realmrun_allies_rules;

typedef struct {
    realmrun_rule easyquests;      /* on/off */
    realmrun_rule averagequests;   /* on/off */
    realmrun_rule hardquests;      /* on/off */
    realmrun_rule questdifficulty; /* tier */
    realmrun_rule questgenerosity; /* tier */
} realmrun_quests_rules;

typedef struct {
    realmrun_rule buildcity;   /* integer gold */
    realmrun_rule buildsite;   /* integer gold */
    realmrun_rule buildlevel2; /* integer gold */
    realmrun_rule buildlevel3; /* integer gold */
} realmrun_building_rules;

typedef struct {
    realmrun_rule armysetpoints;     /* integer points */
    realmrun_rule armysetslotlimits; /* on/off */
} realmrun_armysets_rules;

typedef struct {
    realmrun_rule finalbonuslimit;        /* range */
    realmrun_rule moralefearlimit;        /* range */
    realmrun_rule leadershipchaoslimit;   /* range */
    realmrun_rule fortifysiegelimit;      /* range */
    realmrun_rule basediseasechance;      /* integer % */
    realmrun_rule basepoisonchance;       /* integer % */
    realmrun_rule baseparalyzationchance; /* integer % */
    realmrun_rule basecursechance;        /* integer % */
    realmrun_rule baseassassinationchance;/* integer % */
    realmrun_rule baselightningchance;    /* integer % */
    realmrun_rule baseacidchance;         /* integer % */
    realmrun_rule basemedalchance;        /* integer % */
    realmrun_rule medalsforregulars;      /* on/off */
    realmrun_rule medalsformercs;         /* on/off */
    realmrun_rule medalsforallies;        /* on/off */
    realmrun_rule medaldice1;             /* integer gate */
    realmrun_rule medaldice2;             /* integer gate */
    realmrun_rule medaldice3;             /* integer gate */
    realmrun_rule medaldice4;             /* integer gate */
} realmrun_combat_rules;

typedef struct {
    realmrun_rule guardiandifficulty;      /* tier */
    realmrun_rule earlybasesuccesschance;  /* integer % */
    realmrun_rule earlybasesuccessturn;    /* integer turn */
    realmrun_rule basesuccesschance;       /* integer % */
    realmrun_rule ruingoldnormal;          /* dice */
    realmrun_rule ruingoldagrade;          /* dice */
    realmrun_rule ruinmananormal;          /* dice */
    realmrun_rule ruinmanaagrade;          /* dice */
    realmrun_rule ruinalliesnormal;        /* dice */
    realmrun_rule ruinalliesagrade;        /* dice */
    realmrun_rule ruinsagegemvalue;        /* dice */
    realmrun_rule ruinsagemapsize;         /* tier */
} realmrun_searching_rules;

typedef struct {
    realmrun_rule basemercchance;  /* integer % */
    realmrun_rule freemercchance;  /* integer % */
    realmrun_rule basemercnumber;  /* dice */
    realmrun_rule basemercquality; /* tier */
    realmrun_rule basemercprice;   /* tier */
} realmrun_mercenaries_rules;

typedef struct {
    realmrun_heroes_rules heroes;
    realmrun_allies_rules allies;
    realmrun_quests_rules quests;
    realmrun_building_rules building;
    realmrun_armysets_rules armysets;
    realmrun_combat_rules combat;
    realmrun_searching_rules searching;
    realmrun_mercenaries_rules mercenaries;
} realmrun_rules;

/* Schema descriptor: binds each documented key to its [SECTION], key name,
 * expected shape, and the byte offset of its slot inside realmrun_rules. Drives
 * both the loader and generic iteration (dump tools, tallies). */
typedef struct {
    const char *section;
    const char *key;
    realmrun_rule_shape shape;
    size_t offset;
} realmrun_rule_desc;

/* The 72-entry schema table (S-M5-01) and its length. */
const realmrun_rule_desc *realmrun_rules_schema(void);
size_t realmrun_rules_schema_count(void);

/* Load a typed model from a parsed .rul document. Every slot is first set to
 * its neutral placeholder + MISSING; present keys with the expected shape are
 * filled and marked OK; present keys of the wrong shape keep the placeholder
 * and are marked WRONGSHAPE (reported, not fatal). Returns REALMRUN_E_INVALID
 * only on a NULL argument; a structurally valid doc always loads (keep going),
 * with problems recorded per-field. */
realmrun_err realmrun_rules_load(const realmrun_rul_doc *doc, realmrun_rules *out);

/* Fetch the slot a schema descriptor points at (generic/typed read-back). */
const realmrun_rule *realmrun_rules_get(const realmrun_rules *rules, const realmrun_rule_desc *desc);

/* Count fields by load status across the whole model. Any out pointer may be
 * NULL. */
void realmrun_rules_tally(const realmrun_rules *rules, size_t *n_ok, size_t *n_missing,
                          size_t *n_wrong);

/* Clamp `value` into a RANGE field's inclusive [min,max] band - the operation
 * the four [COMBAT] *Limit keys exist for. Bounds are normalised if stored
 * reversed. A non-RANGE (or NULL) field returns `value` unchanged. */
long realmrun_rules_clamp(const realmrun_rule *range_rule, long value);

/* Tier <-> word helpers. from_word is case-insensitive and returns
 * REALMRUN_TIER_UNSET for anything outside the five-tier scale. */
realmrun_tier realmrun_tier_from_word(const char *word);
const char *realmrun_tier_name(realmrun_tier tier);

/* Human-readable names for diagnostics / the dump tool. */
const char *realmrun_rule_shape_name(realmrun_rule_shape shape);
const char *realmrun_rule_status_name(realmrun_rule_status status);

#endif
