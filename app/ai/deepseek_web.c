#include "deepseek_client.h"
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* stdout is an ASCII status line followed by the original UTF-8 event stream. */
static int write_status(unsigned long status, void *context)
{
    FILE *output = context;
    return fprintf(output, "%lu\n", status) > 0 && fflush(output) == 0;
}

static int write_chunk(const char *bytes, size_t length, void *context)
{
    FILE *output = context;
    return fwrite(bytes, 1, length, output) == length && fflush(output) == 0;
}

int main(void)
{
    const size_t limit = 4 * 1024 * 1024;
    wchar_t error[DS_ERROR_SIZE];
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 ||
        _setmode(_fileno(stdout), _O_BINARY) == -1) {
        fputs("Could not open byte streams.\n", stderr);
        return 1;
    }
    char *request = malloc(limit + 1);
    if (!request) {
        fputs("Out of memory.\n", stderr);
        return 1;
    }
    size_t size = fread(request, 1, limit + 1, stdin);
    if (ferror(stdin) || !size || size > limit || memchr(request, '\0', size)) {
        fputs("Invalid or oversized chat request.\n", stderr);
        free(request);
        return 1;
    }
    request[size] = '\0';
    int ok = deepseek_stream_chat(request, write_status, write_chunk, stdout, error);
    if (!ok) fwprintf(stderr, L"%ls\n", error);
    free(request);
    return ok ? 0 : 1;
}
