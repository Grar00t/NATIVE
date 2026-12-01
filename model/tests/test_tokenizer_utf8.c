/* RFC 3629 section 3 makes overlong sequences invalid UTF-8. The tokenizer
 * keeps unsupported input as raw bytes, so decoding must return the same bytes. */
#include "tokenizer.h"

#include <stdio.h>
#include <string.h>

int main(void)
{
    static const char *const cases[] = {
        "\xd8\xa8",                 /* U+0628, shortest form */
        "\xef\xad\x90",             /* U+FB50, shortest form */
        "\xe0\x98\xa8",             /* U+0628 in three bytes */
        "\xf0\x80\x98\xa8",         /* U+0628 in four bytes */
        "\xf0\x8f\xad\x90",         /* U+FB50 in four bytes */
        "a \xe0\x98\xa8 b \xd8\xa8"
    };
    uint32_t tokens[64];
    int failures = 0;
    size_t i;

    tokenizer_init();
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint32_t n = tokenizer_encode(cases[i], tokens, 64u);
        char *text = tokenizer_decode(tokens, n);
        if (!text || strcmp(text, cases[i]) != 0) {
            fprintf(stderr, "tokenizer utf-8: case %llu did not round trip\n", (unsigned long long)i);
            ++failures;
        }
        tokenizer_free_string(text);
    }
    /* A shortest-form Arabic letter keeps its single codepoint token. */
    if (tokenizer_encode("\xd8\xa8", tokens, 64u) != 3u) {
        fputs("tokenizer utf-8: Arabic letter is no longer one token\n", stderr);
        ++failures;
    }
    tokenizer_free();
    if (failures) return 1;
    puts("Tokenizer UTF-8 round trips passed");
    return 0;
}
