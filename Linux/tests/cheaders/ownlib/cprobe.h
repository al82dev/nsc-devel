/* A C library used by a NativeSharp program through this header. */
#ifndef CPROBE_H
#define CPROBE_H

#include <stdarg.h>
#include <stddef.h>
#include <wchar.h>

#define CPROBE_VERSION 7
#define CPROBE_LIMIT (CPROBE_VERSION * 6)

typedef enum CprobeColor
{
    CPROBE_RED = 1,
    CPROBE_GREEN = 2,
    CPROBE_BLUE = 40
} CprobeColor;

typedef struct CprobePoint
{
    int x;
    int y;
} CprobePoint;

typedef struct CprobeBox
{
    CprobePoint low;
    CprobePoint high;
    double weight;
} CprobeBox;

typedef union CprobeValue
{
    int asInt;
    float asFloat;
    unsigned char bytes[4];
} CprobeValue;

typedef int (*CprobeCombine)(int left, int right);

extern _Thread_local int cprobe_counter;

CprobePoint cprobe_add(CprobePoint left, CprobePoint right);
CprobeBox cprobe_grow(CprobeBox box, int amount);
void cprobe_scale(CprobePoint* point, int factor);
int cprobe_value_int(CprobeValue value);
int cprobe_color_code(CprobeColor color);
int cprobe_sum(int count, ...);
int cprobe_fold(const int* values, int count, CprobeCombine combine);
void cprobe_register(CprobeCombine combine);
int cprobe_call_registered(int left, int right);
int cprobe_fail_with(int code);
int cprobe_bump(void);
size_t cprobe_wide_length(const wchar_t* text);

#endif
