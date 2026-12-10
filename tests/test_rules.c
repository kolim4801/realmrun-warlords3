/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/rul.h"
#include "../src/core/rules.h"

/* All fixtures are synthetic .rul text written here in the test - no original
 * balance values are used or shipped (clean-room, LEGAL.md §3). */

static const realmrun_rule *find(const realmrun_rules *rules, const char *section, const char *key)
{
    const realmrun_rule_desc *schema = realmrun_rules_schema();
    size_t n = realmrun_rules_schema_count();
    for (size_t i = 0; i < n; i++) {
        if (strcmp(schema[i].section, section) == 0 && strcmp(schema[i].key, key) == 0)
            return realmrun_rules_get(rules, &schema[i]);
    }
    return NULL;
}

static realmrun_err load_str(const char *text, realmrun_rul_doc *doc, realmrun_rules *rules)
{
    int line = 0;
    realmrun_err e = realmrun_rul_parse(text, strlen(text), doc, &line);
    if (e != REALMRUN_OK) return e;
    return realmrun_rules_load(doc, rules);
}

int main(void)
{
    /* --- schema shape: exactly 72 keys, all section names expected --- */
    {
        CHECK(realmrun_rules_schema_count() == 72);
    }

    /* --- every shape loads from a typed-correct fixture --- */
    {
        const char *text =
            "[HEROES]\n"
            "FirstHeroCost = 2d6+3\n"   /* dice */
            "FirstHeroChance = 40\n"    /* integer */
            "InitialHeroes = On\n"      /* on/off */
            "[ALLIES]\n"
            "HeroAllyNumbers = Average\n" /* tier */
            "[COMBAT]\n"
            "FinalBonusLimit = -5,8\n"; /* range */

        realmrun_rul_doc doc;
        realmrun_rules rules;
        CHECK(load_str(text, &doc, &rules) == REALMRUN_OK);

        const realmrun_rule *r = find(&rules, "HEROES", "FirstHeroCost");
        CHECK(r && r->status == REALMRUN_RULE_OK && r->shape == REALMRUN_RULE_SHAPE_DICE);
        CHECK(r && r->v.dice.n == 2 && r->v.dice.m == 6 && r->v.dice.k == 3);

        r = find(&rules, "HEROES", "FirstHeroChance");
        CHECK(r && r->status == REALMRUN_RULE_OK && r->v.integer == 40);

        r = find(&rules, "HEROES", "InitialHeroes");
        CHECK(r && r->status == REALMRUN_RULE_OK && r->v.onoff == 1);

        r = find(&rules, "ALLIES", "HeroAllyNumbers");
        CHECK(r && r->status == REALMRUN_RULE_OK && r->shape == REALMRUN_RULE_SHAPE_TIER);
        CHECK(r && r->v.tier == REALMRUN_TIER_AVERAGE);

        r = find(&rules, "COMBAT", "FinalBonusLimit");
        CHECK(r && r->status == REALMRUN_RULE_OK && r->shape == REALMRUN_RULE_SHAPE_RANGE);
        CHECK(r && r->v.range.min == -5 && r->v.range.max == 8);

        realmrun_rul_free(&doc);
    }

    /* --- missing keys stay at the neutral placeholder + MISSING --- */
    {
        const char *text = "[HEROES]\nFirstHeroChance = 10\n";
        realmrun_rul_doc doc;
        realmrun_rules rules;
        CHECK(load_str(text, &doc, &rules) == REALMRUN_OK);

        const realmrun_rule *r = find(&rules, "HEROES", "MaxHeroesPerSide");
        CHECK(r && r->status == REALMRUN_RULE_MISSING);
        CHECK(r && r->v.integer == 0); /* neutral placeholder, not an original value */

        r = find(&rules, "ALLIES", "HeroAllyNumbers");
        CHECK(r && r->status == REALMRUN_RULE_MISSING && r->v.tier == REALMRUN_TIER_UNSET);

        size_t n_ok = 0, n_missing = 0, n_wrong = 0;
        realmrun_rules_tally(&rules, &n_ok, &n_missing, &n_wrong);
        CHECK(n_ok == 1 && n_wrong == 0 && n_missing == 71);

        realmrun_rul_free(&doc);
    }

    /* --- wrong shape is reported (WRONGSHAPE), placeholder kept, load keeps
     * going for the remaining keys --- */
    {
        const char *text =
            "[HEROES]\n"
            "FirstHeroChance = 3d6\n"   /* integer key given a dice value */
            "FirstHeroCost = 25\n"      /* dice key given an integer value */
            "InitialHeroes = High\n"    /* on/off key given a tier word */
            "MaxHeroesPerSide = 4\n";   /* correct, proves load continues */

        realmrun_rul_doc doc;
        realmrun_rules rules;
        CHECK(load_str(text, &doc, &rules) == REALMRUN_OK);

        const realmrun_rule *r = find(&rules, "HEROES", "FirstHeroChance");
        CHECK(r && r->status == REALMRUN_RULE_WRONGSHAPE && r->v.integer == 0);

        r = find(&rules, "HEROES", "FirstHeroCost");
        CHECK(r && r->status == REALMRUN_RULE_WRONGSHAPE);

        r = find(&rules, "HEROES", "InitialHeroes");
        CHECK(r && r->status == REALMRUN_RULE_WRONGSHAPE);

        r = find(&rules, "HEROES", "MaxHeroesPerSide");
        CHECK(r && r->status == REALMRUN_RULE_OK && r->v.integer == 4);

        size_t n_wrong = 0;
        realmrun_rules_tally(&rules, NULL, NULL, &n_wrong);
        CHECK(n_wrong == 3);

        realmrun_rul_free(&doc);
    }

    /* --- a tier key with an alpha word outside the five-tier scale is
     * WRONGSHAPE, not silently accepted --- */
    {
        const char *text = "[QUESTS]\nQuestDifficulty = Brutal\n";
        realmrun_rul_doc doc;
        realmrun_rules rules;
        CHECK(load_str(text, &doc, &rules) == REALMRUN_OK);
        const realmrun_rule *r = find(&rules, "QUESTS", "QuestDifficulty");
        CHECK(r && r->status == REALMRUN_RULE_WRONGSHAPE && r->v.tier == REALMRUN_TIER_UNSET);
        realmrun_rul_free(&doc);
    }

    /* --- clamp helper for the *Limit ranges --- */
    {
        const char *text = "[COMBAT]\nMoraleFearLimit = -4,6\n";
        realmrun_rul_doc doc;
        realmrun_rules rules;
        CHECK(load_str(text, &doc, &rules) == REALMRUN_OK);
        const realmrun_rule *r = find(&rules, "COMBAT", "MoraleFearLimit");
        CHECK(r && r->status == REALMRUN_RULE_OK);
        CHECK(realmrun_rules_clamp(r, -10) == -4); /* below floor */
        CHECK(realmrun_rules_clamp(r, 100) == 6);  /* above cap */
        CHECK(realmrun_rules_clamp(r, 0) == 0);    /* inside band */
        CHECK(realmrun_rules_clamp(r, 6) == 6);    /* on the cap */

        /* a non-range field returns the value untouched */
        const realmrun_rule *intr = find(&rules, "COMBAT", "BaseDiseaseChance");
        CHECK(realmrun_rules_clamp(intr, 999) == 999);
        realmrun_rul_free(&doc);
    }

    /* --- tier parsing is case-insensitive and round-trips by name --- */
    {
        CHECK(realmrun_tier_from_word("verylow") == REALMRUN_TIER_VERYLOW);
        CHECK(realmrun_tier_from_word("VeryHigh") == REALMRUN_TIER_VERYHIGH);
        CHECK(realmrun_tier_from_word("average") == REALMRUN_TIER_AVERAGE);
        CHECK(realmrun_tier_from_word("nonsense") == REALMRUN_TIER_UNSET);
        CHECK(realmrun_tier_from_word(NULL) == REALMRUN_TIER_UNSET);
        CHECK(strcmp(realmrun_tier_name(REALMRUN_TIER_HIGH), "High") == 0);
    }

    /* --- NULL arguments rejected --- */
    {
        realmrun_rules rules;
        CHECK(realmrun_rules_load(NULL, &rules) == REALMRUN_E_INVALID);
    }

    TEST_EXIT();
}
