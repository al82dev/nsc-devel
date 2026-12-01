/* A C library whose records have bit-fields laid out by the System V rules: bit-fields of different declared types
   share a unit, a bit-field packs into the bytes after a plain member, a bit-field moves to the next unit of its
   type only when it would straddle one, and a zero-width bit-field aligns the next member without aligning the
   record. */
#ifndef SYSVBITS_H
#define SYSVBITS_H

/* a and b share bytes 0-1; c follows in byte 2 (4 bytes in all). */
typedef struct BitsMixed
{
    char a : 4;
    int b : 12;
    char c;
} BitsMixed;

/* b fills bytes 1-3 after a: a three-byte access unit. */
typedef struct BitsAfterChar
{
    char a;
    int b : 24;
} BitsAfterChar;

/* c does not fit in byte 1 and moves to byte 2. */
typedef struct BitsSizes
{
    unsigned char a : 3;
    unsigned short b : 10;
    unsigned char c : 7;
} BitsSizes;

/* b would straddle its 32-bit unit after the 40 bits of a, so it starts at bit 64. */
typedef struct BitsWide
{
    long long a : 40;
    int b : 30;
    unsigned d : 2;
} BitsWide;

/* b starts at byte 4; the record keeps alignment 1 (5 bytes). */
typedef struct BitsZero
{
    char a : 3;
    int : 0;
    char b : 2;
} BitsZero;

/* Volatile bit-fields in a three-byte unit after a plain member. */
typedef struct BitsVolatile
{
    char a;
    volatile unsigned b : 20;
    volatile unsigned c : 4;
} BitsVolatile;

/* Seven-byte unit after a plain member (a 64-bit unit would cover a). */
typedef struct BitsSeven
{
    char tag;
    unsigned long long value : 50;
    unsigned long long flag : 1;
} BitsSeven;

unsigned bits_sizes(void);
BitsMixed bits_mixed_make(int a, int b, int c);
int bits_mixed_sum(BitsMixed value);
BitsAfterChar bits_after_make(int a, int b);
int bits_after_check(BitsAfterChar value, int a, int b);
BitsSizes bits_sizes_make(unsigned a, unsigned b, unsigned c);
unsigned bits_sizes_sum(BitsSizes value);
BitsWide bits_wide_make(long long a, int b, unsigned d);
long long bits_wide_sum(BitsWide value);
BitsZero bits_zero_make(int a, int b);
int bits_zero_sum(BitsZero value);
void bits_volatile_set(BitsVolatile* value, unsigned b, unsigned c);
unsigned bits_volatile_sum(const BitsVolatile* value);
BitsSeven bits_seven_make(int tag, unsigned long long value, int flag);
unsigned long long bits_seven_sum(BitsSeven value);

#endif
