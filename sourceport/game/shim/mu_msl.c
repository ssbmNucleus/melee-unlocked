/* The pieces of the console's C runtime that were the compiler's or the linker's job.
 *
 * The game carries its own C library (src/MSL), and most of it compiles natively. What does not is
 * what Metrowerks supplied by other means: a character-class table that lived in a library, a
 * float conversion helper, the stdio object table, the stack bounds the linker defined, and
 * setjmp, which saved PowerPC registers. */
#include "mu_shim.h"

/* ---- character classes ----
 * MSL's ctype.h indexes this table (ctype.h defines the bit for each class). The values are the
 * ASCII classes; the game only ever asks about ASCII. */
#define MU_CTRL 0x01
#define MU_WHITE 0x02
#define MU_PUNCT 0x04
#define MU_DIGIT 0x08
#define MU_HEX 0x10
#define MU_LOWER 0x20
#define MU_UPPER 0x40

const unsigned char __ctype_map[256] = {
    /* 0x00 */ MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL,
    /* 0x08 */ MU_CTRL, MU_CTRL | MU_WHITE, MU_CTRL | MU_WHITE, MU_CTRL | MU_WHITE,
               MU_CTRL | MU_WHITE, MU_CTRL | MU_WHITE, MU_CTRL, MU_CTRL,
    /* 0x10 */ MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL,
    /* 0x18 */ MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL, MU_CTRL,
    /* 0x20 */ MU_WHITE, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT,
    /* 0x28 */ MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT,
    /* 0x30 */ MU_DIGIT | MU_HEX, MU_DIGIT | MU_HEX, MU_DIGIT | MU_HEX, MU_DIGIT | MU_HEX,
               MU_DIGIT | MU_HEX, MU_DIGIT | MU_HEX, MU_DIGIT | MU_HEX, MU_DIGIT | MU_HEX,
    /* 0x38 */ MU_DIGIT | MU_HEX, MU_DIGIT | MU_HEX, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT,
               MU_PUNCT, MU_PUNCT,
    /* 0x40 */ MU_PUNCT, MU_UPPER | MU_HEX, MU_UPPER | MU_HEX, MU_UPPER | MU_HEX,
               MU_UPPER | MU_HEX, MU_UPPER | MU_HEX, MU_UPPER | MU_HEX, MU_UPPER,
    /* 0x48 */ MU_UPPER, MU_UPPER, MU_UPPER, MU_UPPER, MU_UPPER, MU_UPPER, MU_UPPER, MU_UPPER,
    /* 0x50 */ MU_UPPER, MU_UPPER, MU_UPPER, MU_UPPER, MU_UPPER, MU_UPPER, MU_UPPER, MU_UPPER,
    /* 0x58 */ MU_UPPER, MU_UPPER, MU_UPPER, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT,
    /* 0x60 */ MU_PUNCT, MU_LOWER | MU_HEX, MU_LOWER | MU_HEX, MU_LOWER | MU_HEX,
               MU_LOWER | MU_HEX, MU_LOWER | MU_HEX, MU_LOWER | MU_HEX, MU_LOWER,
    /* 0x68 */ MU_LOWER, MU_LOWER, MU_LOWER, MU_LOWER, MU_LOWER, MU_LOWER, MU_LOWER, MU_LOWER,
    /* 0x70 */ MU_LOWER, MU_LOWER, MU_LOWER, MU_LOWER, MU_LOWER, MU_LOWER, MU_LOWER, MU_LOWER,
    /* 0x78 */ MU_LOWER, MU_LOWER, MU_LOWER, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_PUNCT, MU_CTRL,
    /* 0x80 and up: the game's Japanese text is handled by its own Shift-JIS code, not by these. */
    0
};

/* ---- the stack ----
 * The console's linker placed the stack and defined these; the debug build prints how much of it
 * was ever touched. Natively the game runs on the host's stack, so this is a window of the right
 * size for that code to measure against. */
unsigned char _stack_end[64 * 1024];
unsigned char _stack_addr[1] = { 0 };

/* ---- stdio ----
 * MSL's file table. Nothing in the game opens a file; the one reference comes from code that
 * checks whether a stream is buffered before it would print. */
void* __files[3] = { 0, 0, 0 };

/* ---- float conversion ----
 * Metrowerks' helper for turning a double into an unsigned 64-bit value, used where the game
 * converts a frame count. The C cast is the same operation. */
unsigned long long __cvt_dbl_usll(double value)
{
    if (value <= 0.0)
        return 0;
    if (value >= 18446744073709551616.0)
        return ~0ull;
    return (unsigned long long) value;
}

/* ---- debugger ---- */
int DBIsDebuggerPresent(void) { return 0; }

/* A pointer that had to fit a 32-bit slot did not (see mu_disc.h). */
void mu_addr32_failed(const void* ptr, const char* file, int line)
{
    (void) ptr;
    mu_host->panic(file, line, "a pointer does not fit its 32-bit slot");
}

#ifdef MU_NATIVE_MAC_ARM64
/* ELF AArch64 uses registers for unnamed arguments. Darwin uses eight-byte
 * stack slots. Collect the arguments with GCC's va_arg before calling Darwin's
 * formatter through a fixed, non-variadic interface. */
typedef __builtin_va_list MuVaList;
typedef __UINT64_TYPE__ MuFormatSlot;
typedef __SIZE_TYPE__ MuFormatSize;
extern int mu_mac_vformat(void* stream, char* out, MuFormatSize size, const char* fmt,
                          const MuFormatSlot* slots) __attribute__((weak, visibility("default")));

static int mac_format(void* stream, char* out, MuFormatSize size, const char* fmt, MuVaList source)
{
    MuFormatSlot slots[128];
    unsigned int count = 0;
    MuVaList args;
    __builtin_va_copy(args, source);
    for (const char* p = fmt; *p; ++p) {
        if (*p != '%' || *++p == '%')
            continue;
        if (!*p)
            goto invalid;
        for (; *p == '-' || *p == '+' || *p == ' ' || *p == '#' || *p == '0' || *p == '\''; ++p) {}
        for (int field = 0; field < 2; ++field) {
            if (field == 1) {
                if (*p != '.')
                    break;
                ++p;
            }
            if (*p == '*') {
                if (count == sizeof slots / sizeof slots[0])
                    goto invalid;
                slots[count++] = (unsigned int) __builtin_va_arg(args, int);
                ++p;
            }
            while (*p >= '0' && *p <= '9')
                ++p;
        }
        char length = *p;
        if (length == 'h' || length == 'l' || length == 'j' ||
            length == 'z' || length == 't' || length == 'L') {
            ++p;
            if ((length == 'h' || length == 'l') && *p == length) {
                length = length == 'l' ? 'q' : 'h';
                ++p;
            }
        } else {
            length = 0;
        }
        if (count == sizeof slots / sizeof slots[0])
            goto invalid;
        switch (*p) {
        case 'd': case 'i': case 'o': case 'u': case 'x': case 'X':
            if (length == 'l')
                slots[count++] = __builtin_va_arg(args, unsigned long);
            else if (length == 'q')
                slots[count++] = __builtin_va_arg(args, unsigned long long);
            else if (length == 'z' || length == 't')
                slots[count++] = __builtin_va_arg(args, __SIZE_TYPE__);
            else if (length == 'j')
                slots[count++] = __builtin_va_arg(args, __UINTMAX_TYPE__);
            else
                slots[count++] = __builtin_va_arg(args, unsigned int);
            break;
        case 'a': case 'A': case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': {
            union { double value; MuFormatSlot bits; } fp;
            fp.value = length == 'L' ? (double) __builtin_va_arg(args, long double)
                                     : __builtin_va_arg(args, double);
            slots[count++] = fp.bits;
            break;
        }
        case 'c':
            slots[count++] = __builtin_va_arg(args, unsigned int);
            break;
        case 's': case 'p': case 'n':
            slots[count++] = (mu_uptr) __builtin_va_arg(args, void*);
            break;
        default:
            goto invalid;
        }
    }
    __builtin_va_end(args);
    return mu_mac_vformat ? mu_mac_vformat(stream, out, size, fmt, slots) : -1;
invalid:
    __builtin_va_end(args);
    if (out && size)
        out[0] = '\0';
    return -1;
}

int vsnprintf(char* out, MuFormatSize size, const char* fmt, MuVaList args)
{
    return mac_format(0, out, size, fmt, args);
}

int vsprintf(char* out, const char* fmt, MuVaList args)
{
    return mac_format(0, out, (MuFormatSize) -1, fmt, args);
}

int snprintf(char* out, MuFormatSize size, const char* fmt, ...)
{
    MuVaList args;
    __builtin_va_start(args, fmt);
    int result = vsnprintf(out, size, fmt, args);
    __builtin_va_end(args);
    return result;
}

int sprintf(char* out, const char* fmt, ...)
{
    MuVaList args;
    __builtin_va_start(args, fmt);
    int result = vsprintf(out, fmt, args);
    __builtin_va_end(args);
    return result;
}

int printf(const char* fmt, ...)
{
    MuVaList args;
    __builtin_va_start(args, fmt);
    int result = mac_format((void*) 1, 0, 0, fmt, args);
    __builtin_va_end(args);
    return result;
}

int fprintf(void* stream, const char* fmt, ...)
{
    MuVaList args;
    __builtin_va_start(args, fmt);
    int result = mac_format(stream, 0, 0, fmt, args);
    __builtin_va_end(args);
    return result;
}
#endif
