//
// MJDOOM log: engine `stdout` / `stderr` output as whole lines for the host `log`.
//
#include <stdlib.h>
#include <string.h>

#include "mj_internal.h"

// Real stdio here. (mj_crt.h is force-included ahead of this file)
#undef printf
#undef fprintf
#undef vprintf
#undef vfprintf
#undef puts
#undef putchar
#undef fputs
#undef fflush

// Text since the last newline. (Doom prints lines in pieces)
typedef struct
{
    char *text;
    size_t length, capacity;
} pending_line_t;

static pending_line_t pending[2];   // 0: `stdout`, 1: `stderr`

// Slot in `pending` for `stream`, or -1 for output that stays real. (files, and every stream when the host has no `log`)
static int StreamIndex(FILE *stream)
{
    if (MJ_Host.log == NULL)
    {
        return -1;
    }
    return (stream == stdout) ? 0 : (stream == stderr) ? 1 : -1;
}

static void EmitLine(int index)
{
    pending_line_t *line = &pending[index];
    size_t length = line->length;

    if (length > 0 && line->text[length - 1] == '\r')
    {
        --length;
    }
    if (length > 0)     // blank lines only pad banners
    {
        char *copy;

        line->text[length] = '\0';
        MJ_Host.log(MJ_Host.user, (index == 0) ? MJ_LOG_INFO : MJ_LOG_ERROR, MJ_ValidUtf8(line->text, &copy));
        free(copy);
    }
    line->length = 0;
}

static void Append(int index, const char *text, size_t length)
{
    pending_line_t *line = &pending[index];

    for (size_t i = 0; i < length; ++i)
    {
        if (text[i] == '\n')
        {
            EmitLine(index);
            continue;
        }
        if (line->length + 1 >= line->capacity)     // + 1: room for the terminator
        {
            const size_t capacity = (line->capacity > 0) ? line->capacity * 2 : 256;
            char *grown = realloc(line->text, capacity);
            if (grown == NULL)
            {
                continue;   // out of memory: drop the character
            }
            line->text = grown;
            line->capacity = capacity;
        }
        line->text[line->length++] = text[i];
    }
}

static int Write(FILE *stream, const char *fmt, va_list args)
{
    const int index = StreamIndex(stream);
    char small[512];
    char *large;
    va_list copy;
    int length;

    if (index < 0)
    {
        return vfprintf(stream, fmt, args);
    }

    va_copy(copy, args);
    length = vsnprintf(small, sizeof(small), fmt, copy);
    va_end(copy);
    if (length < 0 || (size_t)length < sizeof(small))
    {
        if (length > 0)
        {
            Append(index, small, (size_t)length);
        }
        return length;
    }

    large = malloc((size_t)length + 1);
    if (large == NULL)
    {
        return -1;
    }
    vsnprintf(large, (size_t)length + 1, fmt, args);
    Append(index, large, (size_t)length);
    free(large);
    return length;
}

int MJ_Vfprintf(FILE *stream, const char *fmt, va_list args)
{
    return Write(stream, fmt, args);
}

int MJ_Vprintf(const char *fmt, va_list args)
{
    return Write(stdout, fmt, args);
}

int MJ_Fprintf(FILE *stream, const char *fmt, ...)
{
    va_list args;
    int result;

    va_start(args, fmt);
    result = Write(stream, fmt, args);
    va_end(args);
    return result;
}

int MJ_Printf(const char *fmt, ...)
{
    va_list args;
    int result;

    va_start(args, fmt);
    result = Write(stdout, fmt, args);
    va_end(args);
    return result;
}

int MJ_Fputs(const char *text, FILE *stream)
{
    const int index = StreamIndex(stream);

    if (index < 0)
    {
        return fputs(text, stream);
    }
    Append(index, text, strlen(text));
    return 0;
}

int MJ_Puts(const char *text)
{
    const int index = StreamIndex(stdout);

    if (index < 0)
    {
        return puts(text);
    }
    Append(index, text, strlen(text));
    Append(index, "\n", 1);
    return 0;
}

int MJ_Putchar(int c)
{
    const int index = StreamIndex(stdout);
    const char ch = (char)c;

    if (index < 0)
    {
        return putchar(c);
    }
    Append(index, &ch, 1);
    return (unsigned char)c;
}

// Flushes real output only. (redirected streams are assembled line by line)
int MJ_Fflush(FILE *stream)
{
    if (stream != NULL && StreamIndex(stream) >= 0)
    {
        return 0;
    }
    return fflush(stream);
}

void MJ_LogFlush(void)
{
    if (MJ_Host.log == NULL)
    {
        return;
    }
    for (int i = 0; i < 2; ++i)
    {
        if (pending[i].length > 0)
        {
            EmitLine(i);
        }
    }
}
