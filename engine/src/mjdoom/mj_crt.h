//
// Sends console output to the host `log` and makes `exit` stop only the engine. (force-included into every engine file)
//
#ifndef MJ_CRT_H
#define MJ_CRT_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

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

#define printf(...)   MJ_Printf(__VA_ARGS__)
#define fprintf(...)  MJ_Fprintf(__VA_ARGS__)
#define vprintf(...)  MJ_Vprintf(__VA_ARGS__)
#define vfprintf(...) MJ_Vfprintf(__VA_ARGS__)
#define puts(...)     MJ_Puts(__VA_ARGS__)
#define putchar(...)  MJ_Putchar(__VA_ARGS__)
#define fputs(...)    MJ_Fputs(__VA_ARGS__)
#define fflush(...)   MJ_Fflush(__VA_ARGS__)
#define exit(code)    MJ_CrtExit(code)

#endif // MJ_CRT_H
