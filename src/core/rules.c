/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rules.h"

#include <ctype.h>
#include <string.h>

/* Schema table for the 72 S-M5-01 keys. The `member` argument of R() is a
 * member-designator into realmrun_rules (e.g. combat.finalbonuslimit); offsetof
 * with a nested designator is standard C. Section/key spelling and order follow
 * FORMATS.md §"Rules semantics (S-M5-01)" exactly. */
#define R(sec, keyname, shapesuffix, member) \
    { sec, keyname, REALMRUN_RULE_SHAPE_##shapesuffix, offsetof(realmrun_rules, member) }

static const realmrun_rule_desc RULES_SCHEMA[] = {
    /* [HEROES] - 21 keys */
    R("HEROES", "FirstHeroCost", DICE, heroes.firstherocost),
    R("HEROES", "NextHeroCost", DICE, heroes.nextherocost),
    R("HEROES", "FirstHeroChance", INTEGER, heroes.firstherochance),
    R("HEROES", "FirstHeroMultiplayerChance", INTEGER, heroes.firstheromultiplayerchance),
    R("HEROES", "NextHeroChance", INTEGER, heroes.nextherochance),
    R("HEROES", "NextHeroMultiplayerChance", INTEGER, heroes.nextheromultiplayerchance),
    R("HEROES", "BonusHeroesIfNone", ONOFF, heroes.bonusheroesifnone),
    R("HEROES", "ExtraBonusHeroesIfNoneMultiplayer", ONOFF, heroes.extrabonusheroesifnonemultiplayer),
    R("HEROES", "BonusHeroesIfNoneTurn", INTEGER, heroes.bonusheroesifnoneturn),
    R("HEROES", "InitialHeroes", ONOFF, heroes.initialheroes),
    R("HEROES", "InitialType1Heroes", ONOFF, heroes.initialtype1heroes),
    R("HEROES", "SubsequentHeroes", ONOFF, heroes.subsequentheroes),
    R("HEROES", "MaxHeroesPerSide", INTEGER, heroes.maxheroesperside),
    R("HEROES", "XPForBlessing", INTEGER, heroes.xpforblessing),
    R("HEROES", "XPForEasyQuest", INTEGER, heroes.xpforeasyquest),
    R("HEROES", "XPForAverageQuest", INTEGER, heroes.xpforaveragequest),
    R("HEROES", "XPForHardQuest", INTEGER, heroes.xpforhardquest),
    R("HEROES", "XPForVictoryInCity", INTEGER, heroes.xpforvictoryincity),
    R("HEROES", "XPForVictoryInOpen", INTEGER, heroes.xpforvictoryinopen),
    R("HEROES", "XPForDefence", INTEGER, heroes.xpfordefence),
    R("HEROES", "XPForSearching", INTEGER, heroes.xpforsearching),

    /* [ALLIES] - 4 keys */
    R("ALLIES", "NewHeroAllies", ONOFF, allies.newheroallies),
    R("ALLIES", "HeroAllyNumbers", TIER, allies.heroallynumbers),
    R("ALLIES", "HeroAllyQuality", TIER, allies.heroallyquality),
    R("ALLIES", "FirstHeroAllies", ONOFF, allies.firstheroallies),

    /* [QUESTS] - 5 keys */
    R("QUESTS", "EasyQuests", ONOFF, quests.easyquests),
    R("QUESTS", "AverageQuests", ONOFF, quests.averagequests),
    R("QUESTS", "HardQuests", ONOFF, quests.hardquests),
    R("QUESTS", "QuestDifficulty", TIER, quests.questdifficulty),
    R("QUESTS", "QuestGenerosity", TIER, quests.questgenerosity),

    /* [BUILDING] - 4 keys */
    R("BUILDING", "BuildCity", INTEGER, building.buildcity),
    R("BUILDING", "BuildSite", INTEGER, building.buildsite),
    R("BUILDING", "BuildLevel2", INTEGER, building.buildlevel2),
    R("BUILDING", "BuildLevel3", INTEGER, building.buildlevel3),

    /* [ARMYSETS] - 2 keys */
    R("ARMYSETS", "ArmySetPoints", INTEGER, armysets.armysetpoints),
    R("ARMYSETS", "ArmySetSlotLimits", ONOFF, armysets.armysetslotlimits),

    /* [COMBAT] - 19 keys */
    R("COMBAT", "FinalBonusLimit", RANGE, combat.finalbonuslimit),
    R("COMBAT", "MoraleFearLimit", RANGE, combat.moralefearlimit),
    R("COMBAT", "LeadershipChaosLimit", RANGE, combat.leadershipchaoslimit),
    R("COMBAT", "FortifySiegeLimit", RANGE, combat.fortifysiegelimit),
    R("COMBAT", "BaseDiseaseChance", INTEGER, combat.basediseasechance),
    R("COMBAT", "BasePoisonChance", INTEGER, combat.basepoisonchance),
    R("COMBAT", "BaseParalyzationChance", INTEGER, combat.baseparalyzationchance),
    R("COMBAT", "BaseCurseChance", INTEGER, combat.basecursechance),
    R("COMBAT", "BaseAssassinationChance", INTEGER, combat.baseassassinationchance),
    R("COMBAT", "BaseLightningChance", INTEGER, combat.baselightningchance),
    R("COMBAT", "BaseAcidChance", INTEGER, combat.baseacidchance),
    R("COMBAT", "BaseMedalChance", INTEGER, combat.basemedalchance),
    R("COMBAT", "MedalsForRegulars", ONOFF, combat.medalsforregulars),
    R("COMBAT", "MedalsForMercs", ONOFF, combat.medalsformercs),
    R("COMBAT", "MedalsForAllies", ONOFF, combat.medalsforallies),
    R("COMBAT", "MedalDice1", INTEGER, combat.medaldice1),
    R("COMBAT", "MedalDice2", INTEGER, combat.medaldice2),
    R("COMBAT", "MedalDice3", INTEGER, combat.medaldice3),
    R("COMBAT", "MedalDice4", INTEGER, combat.medaldice4),

    /* [SEARCHING] - 12 keys */
    R("SEARCHING", "GuardianDifficulty", TIER, searching.guardiandifficulty),
    R("SEARCHING", "EarlyBaseSuccessChance", INTEGER, searching.earlybasesuccesschance),
    R("SEARCHING", "EarlyBaseSuccessTurn", INTEGER, searching.earlybasesuccessturn),
    R("SEARCHING", "BaseSuccessChance", INTEGER, searching.basesuccesschance),
    R("SEARCHING", "RuinGoldNormal", DICE, searching.ruingoldnormal),
    R("SEARCHING", "RuinGoldAGrade", DICE, searching.ruingoldagrade),
    R("SEARCHING", "RuinManaNormal", DICE, searching.ruinmananormal),
    R("SEARCHING", "RuinManaAGrade", DICE, searching.ruinmanaagrade),
    R("SEARCHING", "RuinAlliesNormal", DICE, searching.ruinalliesnormal),
    R("SEARCHING", "RuinAlliesAGrade", DICE, searching.ruinalliesagrade),
    R("SEARCHING", "RuinSageGemValue", DICE, searching.ruinsagegemvalue),
    R("SEARCHING", "RuinSageMapSize", TIER, searching.ruinsagemapsize),

    /* [MERCENARIES] - 5 keys */
    R("MERCENARIES", "BaseMercChance", INTEGER, mercenaries.basemercchance),
    R("MERCENARIES", "FreeMercChance", INTEGER, mercenaries.freemercchance),
    R("MERCENARIES", "BaseMercNumber", DICE, mercenaries.basemercnumber),
    R("MERCENARIES", "BaseMercQuality", TIER, mercenaries.basemercquality),
    R("MERCENARIES", "BaseMercPrice", TIER, mercenaries.basemercprice),
};

#undef R

#define RULES_SCHEMA_COUNT (sizeof(RULES_SCHEMA) / sizeof(RULES_SCHEMA[0]))

const realmrun_rule_desc *realmrun_rules_schema(void)
{
    return RULES_SCHEMA;
}

size_t realmrun_rules_schema_count(void)
{
    return RULES_SCHEMA_COUNT;
}

static realmrun_rule *rule_at(realmrun_rules *rules, const realmrun_rule_desc *desc)
{
    return (realmrun_rule *)((char *)rules + desc->offset);
}

static const realmrun_rule *rule_at_const(const realmrun_rules *rules, const realmrun_rule_desc *desc)
{
    return (const realmrun_rule *)((const char *)rules + desc->offset);
}

/* Sets the neutral, non-original placeholder for a slot (status MISSING). The
 * union is zeroed, which is the placeholder for every shape (integer 0, range
 * [0,0], dice 0d0+0, Off, tier UNSET). */
static void rule_set_placeholder(realmrun_rule *r, realmrun_rule_shape shape)
{
    r->shape = shape;
    r->status = REALMRUN_RULE_MISSING;
    memset(&r->v, 0, sizeof(r->v));
}

/* Fills r->v from a parsed value if the shape matches, marking OK; otherwise
 * leaves the placeholder untouched and returns 0 (caller marks WRONGSHAPE). */
static int rule_fill(realmrun_rule *r, const realmrun_rul_value *v)
{
    switch (r->shape) {
    case REALMRUN_RULE_SHAPE_INTEGER:
        if (v->kind != REALMRUN_RUL_INTEGER) return 0;
        r->v.integer = v->v.integer;
        break;
    case REALMRUN_RULE_SHAPE_RANGE:
        if (v->kind != REALMRUN_RUL_RANGE) return 0;
        r->v.range.min = v->v.range.lo;
        r->v.range.max = v->v.range.hi;
        break;
    case REALMRUN_RULE_SHAPE_DICE:
        if (v->kind != REALMRUN_RUL_DICE) return 0;
        r->v.dice.n = v->v.dice.n;
        r->v.dice.m = v->v.dice.m;
        r->v.dice.k = v->v.dice.k;
        break;
    case REALMRUN_RULE_SHAPE_ONOFF:
        if (v->kind != REALMRUN_RUL_ONOFF) return 0;
        r->v.onoff = v->v.onoff;
        break;
    case REALMRUN_RULE_SHAPE_TIER: {
        if (v->kind != REALMRUN_RUL_WORD) return 0;
        realmrun_tier t = realmrun_tier_from_word(v->v.word);
        if (t == REALMRUN_TIER_UNSET) return 0; /* an alpha word, but not a tier */
        r->v.tier = t;
        break;
    }
    default:
        return 0;
    }
    r->status = REALMRUN_RULE_OK;
    return 1;
}

realmrun_err realmrun_rules_load(const realmrun_rul_doc *doc, realmrun_rules *out)
{
    if (!doc || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    for (size_t i = 0; i < RULES_SCHEMA_COUNT; i++) {
        const realmrun_rule_desc *d = &RULES_SCHEMA[i];
        realmrun_rule *r = rule_at(out, d);
        rule_set_placeholder(r, d->shape);

        const realmrun_rul_value *v = realmrun_rul_lookup(doc, d->section, d->key);
        if (!v) continue; /* key absent -> MISSING placeholder */
        if (!rule_fill(r, v)) r->status = REALMRUN_RULE_WRONGSHAPE;
    }
    return REALMRUN_OK;
}

const realmrun_rule *realmrun_rules_get(const realmrun_rules *rules, const realmrun_rule_desc *desc)
{
    return rule_at_const(rules, desc);
}

void realmrun_rules_tally(const realmrun_rules *rules, size_t *n_ok, size_t *n_missing,
                          size_t *n_wrong)
{
    size_t ok = 0, missing = 0, wrong = 0;
    for (size_t i = 0; i < RULES_SCHEMA_COUNT; i++) {
        const realmrun_rule *r = rule_at_const(rules, &RULES_SCHEMA[i]);
        switch (r->status) {
        case REALMRUN_RULE_OK:         ok++; break;
        case REALMRUN_RULE_MISSING:    missing++; break;
        case REALMRUN_RULE_WRONGSHAPE: wrong++; break;
        }
    }
    if (n_ok) *n_ok = ok;
    if (n_missing) *n_missing = missing;
    if (n_wrong) *n_wrong = wrong;
}

long realmrun_rules_clamp(const realmrun_rule *range_rule, long value)
{
    if (!range_rule || range_rule->shape != REALMRUN_RULE_SHAPE_RANGE) return value;
    long lo = range_rule->v.range.min;
    long hi = range_rule->v.range.max;
    if (lo > hi) {
        long t = lo;
        lo = hi;
        hi = t;
    }
    if (value < lo) return lo;
    if (value > hi) return hi;
    return value;
}

static int ci_equal(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

realmrun_tier realmrun_tier_from_word(const char *word)
{
    if (!word) return REALMRUN_TIER_UNSET;
    if (ci_equal(word, "VeryLow")) return REALMRUN_TIER_VERYLOW;
    if (ci_equal(word, "Low")) return REALMRUN_TIER_LOW;
    if (ci_equal(word, "Average")) return REALMRUN_TIER_AVERAGE;
    if (ci_equal(word, "High")) return REALMRUN_TIER_HIGH;
    if (ci_equal(word, "VeryHigh")) return REALMRUN_TIER_VERYHIGH;
    return REALMRUN_TIER_UNSET;
}

const char *realmrun_tier_name(realmrun_tier tier)
{
    switch (tier) {
    case REALMRUN_TIER_VERYLOW:  return "VeryLow";
    case REALMRUN_TIER_LOW:      return "Low";
    case REALMRUN_TIER_AVERAGE:  return "Average";
    case REALMRUN_TIER_HIGH:     return "High";
    case REALMRUN_TIER_VERYHIGH: return "VeryHigh";
    case REALMRUN_TIER_UNSET:    return "(unset)";
    }
    return "(unset)";
}

const char *realmrun_rule_shape_name(realmrun_rule_shape shape)
{
    switch (shape) {
    case REALMRUN_RULE_SHAPE_INTEGER: return "integer";
    case REALMRUN_RULE_SHAPE_RANGE:   return "range";
    case REALMRUN_RULE_SHAPE_DICE:    return "dice";
    case REALMRUN_RULE_SHAPE_ONOFF:   return "on/off";
    case REALMRUN_RULE_SHAPE_TIER:    return "tier";
    }
    return "?";
}

const char *realmrun_rule_status_name(realmrun_rule_status status)
{
    switch (status) {
    case REALMRUN_RULE_OK:         return "ok";
    case REALMRUN_RULE_MISSING:    return "missing";
    case REALMRUN_RULE_WRONGSHAPE: return "wrong-shape";
    }
    return "?";
}
