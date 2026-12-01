//
// Force-included into every engine file: `stdout` / `stderr` writes go to the host `log`, file writes pass through.
//
#ifndef MJ_STDIO_H
#define MJ_STDIO_H

#include <stdarg.h>
#include <stdio.h>

int MJ_Printf(const char *fmt, ...);
int MJ_Fprintf(FILE *stream, const char *fmt, ...);
int MJ_Vprintf(const char *fmt, va_list args);
int MJ_Vfprintf(FILE *stream, const char *fmt, va_list args);
int MJ_Puts(const char *text);
int MJ_Putchar(int c);
int MJ_Fputs(const char *text, FILE *stream);
int MJ_Fflush(FILE *stream);

#define printf(...)   MJ_Printf(__VA_ARGS__)
#define fprintf(...)  MJ_Fprintf(__VA_ARGS__)
#define vprintf(...)  MJ_Vprintf(__VA_ARGS__)
#define vfprintf(...) MJ_Vfprintf(__VA_ARGS__)
#define puts(...)     MJ_Puts(__VA_ARGS__)
#define putchar(...)  MJ_Putchar(__VA_ARGS__)
#define fputs(...)    MJ_Fputs(__VA_ARGS__)
#define fflush(...)   MJ_Fflush(__VA_ARGS__)

#endif // MJ_STDIO_H
