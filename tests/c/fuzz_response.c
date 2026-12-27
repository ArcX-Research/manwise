/* Formatted replies share byte offsets between highlighting and selection. */
#include "manwise.h"
#include "response.h"
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) abort(); } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > MW_AGENT_OUTPUT || !mw_utf8((const char *)data, size) || memchr(data, 0, size)) return 0;
    char *input = malloc(size + 1);
    CHECK(input);
    memcpy(input, data, size);
    input[size] = 0;
    mw_response out;
    memset(&out, 0xff, sizeof(out));
    mw_response_format(&out, input);
    free(input);
    size_t n = strnlen(out.text, sizeof(out.text));
    CHECK(n <= MW_AGENT_OUTPUT && (n || !size) && mw_utf8(out.text, n));
    for (size_t i = 0; i < n; i++) {
        CHECK(out.styles[i] <= MW_COLUMN);
        if (((unsigned char)out.text[i] & 0xc0) == 0x80)
            CHECK(i && out.styles[i] == out.styles[i - 1]);
    }
    return 0;
}
