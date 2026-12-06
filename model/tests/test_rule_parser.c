#include "rule_parser.h"
#include "rule_source_guard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const invalid[] = {
    "rule: \"IF question = 'x' AND bogus THEN output = REJECTED\"\n",
    "rule: \"IF question = 'x' AND question = THEN output = REJECTED\"\n",
    "rule: \"IF unknown = 'x' THEN output = REJECTED\"\n",
    "rule: \"ALWAYS unknown = 'x'\"\n",
    "rule: \"ALWAYS output = 'unterminated\"\n",
    "rule: \"ALWAYS output = REJECTEDgarbage\"\n",
    "rule: \"ALWAYS output = 'x'",
    "rule: \"ALWAYS refuse to generate arbitrary content\"\n"
};
static int rejected(unsigned index) {
    NiyahRuleKB *kb = niyah_rule_parse(invalid[index]);
    int ok = kb && kb->count == 0 && !niyah_rule_source_guard(invalid[index], kb);
    niyah_rule_free(kb);
    if (!ok) fprintf(stderr, "invalid rule accepted: case %u\n", index);
    return ok;
}
int main(int argc, char **argv) {
    const unsigned count = sizeof invalid / sizeof invalid[0];
    if (argc == 2) {
        unsigned i = (unsigned)strtoul(argv[1], NULL, 10);
        if (i < count) return rejected(i) ? 0 : 1;
        if (i == count) return niyah_rule_parse(NULL) == NULL ? 0 : 1;
        return 2;
    }
    for (unsigned i = 0; i < count; ++i)
        if (!rejected(i)) return 1;
    if (niyah_rule_parse(NULL)) return 1;
    const char *source = "rule: \"IF question = 'x' AND output = 'y' THEN output = REJECTED\"\n";
    NiyahRuleKB *kb = niyah_rule_parse(source);
    int ok = kb && kb->count == 1 && niyah_rule_source_guard(source, kb);
    if (ok) {
        const char *v = niyah_rule_check(kb, "x", "y");
        ok = v && strcmp(v, "REJECTED") == 0 && !niyah_rule_check(kb, "x", "z");
    }
    niyah_rule_free(kb);
    if (!ok) return 1;
    puts("RULE_PARSER_INVALID_INPUT=PASS");
    return 0;
}
