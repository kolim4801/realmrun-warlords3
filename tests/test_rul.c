/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/rul.h"

static realmrun_err parse_str(const char *text, realmrun_rul_doc *out, int *line)
{
    return realmrun_rul_parse(text, strlen(text), out, line);
}

int main(void)
{
    /* --- all five value shapes, mixed CRLF/LF, comments anywhere, tabs
     * around '=' --- */
    {
        const char *text =
            "// header comment block\r\n"
            "// second header line\n"
            "[HEROES]\r\n"
            "MaxLevel = 10\r\n"
            "// comment inside a section\r\n"
            "StartGold\t=\t-5\r\n"
            "LevelRange=-2,7\r\n"
            "HealDice=3d6+2\r\n"
            "BareDice=2d4\r\n"
            "NegDice=1d8-1\r\n"
            "Recruit=On\r\n"
            "AutoCast=Off\r\n"
            "Quality=High\r\n"
            "\r\n"
            "[ALLIES]\n"
            "Trust=3\n";

        realmrun_rul_doc doc;
        int line = -1;
        realmrun_err err = parse_str(text, &doc, &line);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(doc.section_count == 2);

            const realmrun_rul_value *v = realmrun_rul_lookup(&doc, "HEROES", "MaxLevel");
            CHECK(v && v->kind == REALMRUN_RUL_INTEGER && v->v.integer == 10);

            v = realmrun_rul_lookup(&doc, "heroes", "startgold"); /* case-insensitive */
            CHECK(v && v->kind == REALMRUN_RUL_INTEGER && v->v.integer == -5);

            v = realmrun_rul_lookup(&doc, "HEROES", "LevelRange");
            CHECK(v && v->kind == REALMRUN_RUL_RANGE && v->v.range.lo == -2 && v->v.range.hi == 7);

            v = realmrun_rul_lookup(&doc, "HEROES", "HealDice");
            CHECK(v && v->kind == REALMRUN_RUL_DICE && v->v.dice.n == 3 && v->v.dice.m == 6 &&
                  v->v.dice.k == 2);

            v = realmrun_rul_lookup(&doc, "HEROES", "BareDice");
            CHECK(v && v->kind == REALMRUN_RUL_DICE && v->v.dice.n == 2 && v->v.dice.m == 4 &&
                  v->v.dice.k == 0);

            v = realmrun_rul_lookup(&doc, "HEROES", "NegDice");
            CHECK(v && v->kind == REALMRUN_RUL_DICE && v->v.dice.n == 1 && v->v.dice.m == 8 &&
                  v->v.dice.k == -1);

            v = realmrun_rul_lookup(&doc, "HEROES", "Recruit");
            CHECK(v && v->kind == REALMRUN_RUL_ONOFF && v->v.onoff == 1);

            v = realmrun_rul_lookup(&doc, "HEROES", "AutoCast");
            CHECK(v && v->kind == REALMRUN_RUL_ONOFF && v->v.onoff == 0);

            v = realmrun_rul_lookup(&doc, "HEROES", "Quality");
            CHECK(v && v->kind == REALMRUN_RUL_WORD && strcmp(v->v.word, "High") == 0);

            v = realmrun_rul_lookup(&doc, "ALLIES", "Trust");
            CHECK(v && v->kind == REALMRUN_RUL_INTEGER && v->v.integer == 3);

            CHECK(realmrun_rul_lookup(&doc, "HEROES", "NoSuchKey") == NULL);
            CHECK(realmrun_rul_lookup(&doc, "NOSECTION", "Trust") == NULL);

            realmrun_rul_free(&doc);
        }
    }

    /* --- unknown sections are allowed --- */
    {
        const char *text = "[BUILDING]\nCost=5\n[NOTACATALOGUEDNAME]\nX=1\n";
        realmrun_rul_doc doc;
        int line;
        realmrun_err err = parse_str(text, &doc, &line);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(doc.section_count == 2);
            realmrun_rul_free(&doc);
        }
    }

    /* --- malformed: key=value line before any section --- */
    {
        const char *text = "Loose=1\n[HEROES]\nX=1\n";
        realmrun_rul_doc doc;
        int line = -1;
        realmrun_err err = parse_str(text, &doc, &line);
        CHECK(err == REALMRUN_E_INVALID);
        CHECK(line == 1);
    }

    /* --- malformed: lower-case section name --- */
    {
        const char *text = "[heroes]\nX=1\n";
        realmrun_rul_doc doc;
        int line = -1;
        realmrun_err err = parse_str(text, &doc, &line);
        CHECK(err == REALMRUN_E_INVALID);
        CHECK(line == 1);
    }

    /* --- malformed: missing '=' --- */
    {
        const char *text = "[HEROES]\nMaxLevel 10\n";
        realmrun_rul_doc doc;
        int line = -1;
        realmrun_err err = parse_str(text, &doc, &line);
        CHECK(err == REALMRUN_E_INVALID);
        CHECK(line == 2);
    }

    /* --- malformed: unrecognised value shape --- */
    {
        const char *text = "[HEROES]\nMaxLevel=10abc\n";
        realmrun_rul_doc doc;
        int line = -1;
        realmrun_err err = parse_str(text, &doc, &line);
        CHECK(err == REALMRUN_E_INVALID);
        CHECK(line == 2);
    }

    /* --- malformed: empty value --- */
    {
        const char *text = "[HEROES]\nMaxLevel=\n";
        realmrun_rul_doc doc;
        int line = -1;
        realmrun_err err = parse_str(text, &doc, &line);
        CHECK(err == REALMRUN_E_INVALID);
    }

    /* --- malformed: unterminated section header --- */
    {
        const char *text = "[HEROES\nX=1\n";
        realmrun_rul_doc doc;
        int line = -1;
        realmrun_err err = parse_str(text, &doc, &line);
        CHECK(err == REALMRUN_E_INVALID);
        CHECK(line == 1);
    }

    /* --- malformed: a value with too many digits to fit `long` must be a
     * clean parse error (line number set), not UB from signed overflow --- */
    {
        const char *text = "[HEROES]\nMaxLevel=123456789012345678901234567890\n";
        realmrun_rul_doc doc;
        int line = -1;
        realmrun_err err = parse_str(text, &doc, &line);
        CHECK(err == REALMRUN_E_INVALID);
        CHECK(line == 2);
    }

    /* --- empty document (only comments/blank lines) is valid, zero sections --- */
    {
        const char *text = "// just a comment\n\n// another\n";
        realmrun_rul_doc doc;
        int line = -1;
        realmrun_err err = parse_str(text, &doc, &line);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(doc.section_count == 0);
            realmrun_rul_free(&doc);
        }
    }

    TEST_EXIT();
}
