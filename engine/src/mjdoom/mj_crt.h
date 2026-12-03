//
// Sends console output to the host `log`, makes `exit` stop only the engine, and puts heap memory on the engine's own heap.
// (force-included into every engine file)
//
#ifndef MJ_CRT_H
#define MJ_CRT_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int MJ_Printf(const char *fmt, ...);
int MJ_Fprintf(FILE *stream, const char *fmt, ...);
int MJ_Vprintf(const char *fmt, va_list args);
int MJ_Vfprintf(FILE *stream, const char *fmt, va_list args);
int MJ_Puts(const char *text);
int MJ_Putchar(int c);
int MJ_Fputs(const char *text, FILE *stream);
int MJ_Fflush(FILE *stream);

// Stops the engine like `MJ_Exit`, reporting code 0 as a quit and any other as an error.
#if defined(_MSC_VER)
__declspec(noreturn)
#endif
void MJ_CrtExit(int code);

// The engine's heap, destroyed whole at exit. (mj_heap.c)
void *MJ_Malloc(size_t size);
void *MJ_Calloc(size_t count, size_t size);
void *MJ_Realloc(void *block, size_t size);
void MJ_Free(void *block);
char *MJ_Strdup(const char *text);

#define printf(...)   MJ_Printf(__VA_ARGS__)
#define fprintf(...)  MJ_Fprintf(__VA_ARGS__)
#define vprintf(...)  MJ_Vprintf(__VA_ARGS__)
#define vfprintf(...) MJ_Vfprintf(__VA_ARGS__)
#define puts(...)     MJ_Puts(__VA_ARGS__)
#define putchar(...)  MJ_Putchar(__VA_ARGS__)
#define fputs(...)    MJ_Fputs(__VA_ARGS__)
#define fflush(...)   MJ_Fflush(__VA_ARGS__)
#define exit(code)    MJ_CrtExit(code)

// NOTE: A CRT function that returns memory for the caller to free needs a macro here too,
//       or `free` hands that memory to the wrong heap.
#define malloc(size)         MJ_Malloc(size)
#define calloc(count, size)  MJ_Calloc(count, size)
#define realloc(block, size) MJ_Realloc(block, size)
#define free(block)          MJ_Free(block)
#define strdup(text)         MJ_Strdup(text)

#endif // MJ_CRT_H
