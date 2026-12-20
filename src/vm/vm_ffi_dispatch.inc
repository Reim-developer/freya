/* Generated FFI call dispatch: one case per argument-class
   pattern (I = integer class int64_t, D = double, F = float)
   up to 6 arguments with at most 2 float-class arguments,
   per return class. Integer-class values travel in a full
   64-bit register slot on SysV, AAPCS64, and Win64, so
   narrower C integer types read the low bits the caller
   sign- or zero-extended. The symbol address moves into a
   typed function pointer through memcpy: ISO C forbids
   casting object pointers to function pointers, and every
   supported platform gives both the same representation.
   Regenerate by enumerating the same patterns; do not edit
   cases by hand. */

typedef union {
    int64_t i;
    double d;
    float f;
} FreyaFfiSlot;

static int ffi_dispatch(void *function, const char *pattern,
                        char return_class, FreyaFfiSlot *args,
                        FreyaFfiSlot *result) {
    unsigned key = 0;
    size_t i;
    for (i = 0; pattern[i] != '\0'; i++) {
        key = key * 4 + (pattern[i] == 'I' ? 1u :
                         pattern[i] == 'D' ? 2u : 3u);
    }
    key = key * 4 + (return_class == 'I' ? 0u :
                     return_class == 'D' ? 1u :
                     return_class == 'F' ? 2u : 3u);
    switch (key) {
    case 0: { /* - -> I */
        int64_t (*fn)(void);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn();
        return 1;
    }
    case 1: { /* - -> D */
        double (*fn)(void);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn();
        return 1;
    }
    case 2: { /* - -> F */
        float (*fn)(void);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn();
        return 1;
    }
    case 3: { /* - -> V */
        void (*fn)(void);
        memcpy(&fn, &function, sizeof fn);
        fn();
        return 1;
    }
    case 4: { /* I -> I */
        int64_t (*fn)(int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i);
        return 1;
    }
    case 5: { /* I -> D */
        double (*fn)(int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i);
        return 1;
    }
    case 6: { /* I -> F */
        float (*fn)(int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i);
        return 1;
    }
    case 7: { /* I -> V */
        void (*fn)(int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i);
        return 1;
    }
    case 8: { /* D -> I */
        int64_t (*fn)(double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d);
        return 1;
    }
    case 9: { /* D -> D */
        double (*fn)(double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d);
        return 1;
    }
    case 10: { /* D -> F */
        float (*fn)(double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d);
        return 1;
    }
    case 11: { /* D -> V */
        void (*fn)(double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d);
        return 1;
    }
    case 12: { /* F -> I */
        int64_t (*fn)(float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f);
        return 1;
    }
    case 13: { /* F -> D */
        double (*fn)(float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f);
        return 1;
    }
    case 14: { /* F -> F */
        float (*fn)(float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f);
        return 1;
    }
    case 15: { /* F -> V */
        void (*fn)(float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f);
        return 1;
    }
    case 20: { /* II -> I */
        int64_t (*fn)(int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i);
        return 1;
    }
    case 21: { /* II -> D */
        double (*fn)(int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i);
        return 1;
    }
    case 22: { /* II -> F */
        float (*fn)(int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i);
        return 1;
    }
    case 23: { /* II -> V */
        void (*fn)(int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i);
        return 1;
    }
    case 24: { /* ID -> I */
        int64_t (*fn)(int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d);
        return 1;
    }
    case 25: { /* ID -> D */
        double (*fn)(int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d);
        return 1;
    }
    case 26: { /* ID -> F */
        float (*fn)(int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d);
        return 1;
    }
    case 27: { /* ID -> V */
        void (*fn)(int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d);
        return 1;
    }
    case 28: { /* IF -> I */
        int64_t (*fn)(int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f);
        return 1;
    }
    case 29: { /* IF -> D */
        double (*fn)(int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f);
        return 1;
    }
    case 30: { /* IF -> F */
        float (*fn)(int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f);
        return 1;
    }
    case 31: { /* IF -> V */
        void (*fn)(int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f);
        return 1;
    }
    case 36: { /* DI -> I */
        int64_t (*fn)(double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i);
        return 1;
    }
    case 37: { /* DI -> D */
        double (*fn)(double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i);
        return 1;
    }
    case 38: { /* DI -> F */
        float (*fn)(double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i);
        return 1;
    }
    case 39: { /* DI -> V */
        void (*fn)(double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i);
        return 1;
    }
    case 40: { /* DD -> I */
        int64_t (*fn)(double, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].d);
        return 1;
    }
    case 41: { /* DD -> D */
        double (*fn)(double, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].d);
        return 1;
    }
    case 42: { /* DD -> F */
        float (*fn)(double, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].d);
        return 1;
    }
    case 43: { /* DD -> V */
        void (*fn)(double, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].d);
        return 1;
    }
    case 44: { /* DF -> I */
        int64_t (*fn)(double, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].f);
        return 1;
    }
    case 45: { /* DF -> D */
        double (*fn)(double, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].f);
        return 1;
    }
    case 46: { /* DF -> F */
        float (*fn)(double, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].f);
        return 1;
    }
    case 47: { /* DF -> V */
        void (*fn)(double, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].f);
        return 1;
    }
    case 52: { /* FI -> I */
        int64_t (*fn)(float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i);
        return 1;
    }
    case 53: { /* FI -> D */
        double (*fn)(float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i);
        return 1;
    }
    case 54: { /* FI -> F */
        float (*fn)(float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i);
        return 1;
    }
    case 55: { /* FI -> V */
        void (*fn)(float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i);
        return 1;
    }
    case 56: { /* FD -> I */
        int64_t (*fn)(float, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].d);
        return 1;
    }
    case 57: { /* FD -> D */
        double (*fn)(float, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].d);
        return 1;
    }
    case 58: { /* FD -> F */
        float (*fn)(float, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].d);
        return 1;
    }
    case 59: { /* FD -> V */
        void (*fn)(float, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].d);
        return 1;
    }
    case 60: { /* FF -> I */
        int64_t (*fn)(float, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].f);
        return 1;
    }
    case 61: { /* FF -> D */
        double (*fn)(float, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].f);
        return 1;
    }
    case 62: { /* FF -> F */
        float (*fn)(float, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].f);
        return 1;
    }
    case 63: { /* FF -> V */
        void (*fn)(float, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].f);
        return 1;
    }
    case 84: { /* III -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i);
        return 1;
    }
    case 85: { /* III -> D */
        double (*fn)(int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i);
        return 1;
    }
    case 86: { /* III -> F */
        float (*fn)(int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i);
        return 1;
    }
    case 87: { /* III -> V */
        void (*fn)(int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i);
        return 1;
    }
    case 88: { /* IID -> I */
        int64_t (*fn)(int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d);
        return 1;
    }
    case 89: { /* IID -> D */
        double (*fn)(int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d);
        return 1;
    }
    case 90: { /* IID -> F */
        float (*fn)(int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d);
        return 1;
    }
    case 91: { /* IID -> V */
        void (*fn)(int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d);
        return 1;
    }
    case 92: { /* IIF -> I */
        int64_t (*fn)(int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f);
        return 1;
    }
    case 93: { /* IIF -> D */
        double (*fn)(int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f);
        return 1;
    }
    case 94: { /* IIF -> F */
        float (*fn)(int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f);
        return 1;
    }
    case 95: { /* IIF -> V */
        void (*fn)(int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f);
        return 1;
    }
    case 100: { /* IDI -> I */
        int64_t (*fn)(int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i);
        return 1;
    }
    case 101: { /* IDI -> D */
        double (*fn)(int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i);
        return 1;
    }
    case 102: { /* IDI -> F */
        float (*fn)(int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i);
        return 1;
    }
    case 103: { /* IDI -> V */
        void (*fn)(int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i);
        return 1;
    }
    case 104: { /* IDD -> I */
        int64_t (*fn)(int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].d);
        return 1;
    }
    case 105: { /* IDD -> D */
        double (*fn)(int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].d);
        return 1;
    }
    case 106: { /* IDD -> F */
        float (*fn)(int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].d);
        return 1;
    }
    case 107: { /* IDD -> V */
        void (*fn)(int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].d);
        return 1;
    }
    case 108: { /* IDF -> I */
        int64_t (*fn)(int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].f);
        return 1;
    }
    case 109: { /* IDF -> D */
        double (*fn)(int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].f);
        return 1;
    }
    case 110: { /* IDF -> F */
        float (*fn)(int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].f);
        return 1;
    }
    case 111: { /* IDF -> V */
        void (*fn)(int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].f);
        return 1;
    }
    case 116: { /* IFI -> I */
        int64_t (*fn)(int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i);
        return 1;
    }
    case 117: { /* IFI -> D */
        double (*fn)(int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i);
        return 1;
    }
    case 118: { /* IFI -> F */
        float (*fn)(int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i);
        return 1;
    }
    case 119: { /* IFI -> V */
        void (*fn)(int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i);
        return 1;
    }
    case 120: { /* IFD -> I */
        int64_t (*fn)(int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].d);
        return 1;
    }
    case 121: { /* IFD -> D */
        double (*fn)(int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].d);
        return 1;
    }
    case 122: { /* IFD -> F */
        float (*fn)(int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].d);
        return 1;
    }
    case 123: { /* IFD -> V */
        void (*fn)(int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].d);
        return 1;
    }
    case 124: { /* IFF -> I */
        int64_t (*fn)(int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].f);
        return 1;
    }
    case 125: { /* IFF -> D */
        double (*fn)(int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].f);
        return 1;
    }
    case 126: { /* IFF -> F */
        float (*fn)(int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].f);
        return 1;
    }
    case 127: { /* IFF -> V */
        void (*fn)(int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].f);
        return 1;
    }
    case 148: { /* DII -> I */
        int64_t (*fn)(double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i);
        return 1;
    }
    case 149: { /* DII -> D */
        double (*fn)(double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i);
        return 1;
    }
    case 150: { /* DII -> F */
        float (*fn)(double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i);
        return 1;
    }
    case 151: { /* DII -> V */
        void (*fn)(double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i);
        return 1;
    }
    case 152: { /* DID -> I */
        int64_t (*fn)(double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].d);
        return 1;
    }
    case 153: { /* DID -> D */
        double (*fn)(double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].d);
        return 1;
    }
    case 154: { /* DID -> F */
        float (*fn)(double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].d);
        return 1;
    }
    case 155: { /* DID -> V */
        void (*fn)(double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].d);
        return 1;
    }
    case 156: { /* DIF -> I */
        int64_t (*fn)(double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].f);
        return 1;
    }
    case 157: { /* DIF -> D */
        double (*fn)(double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].f);
        return 1;
    }
    case 158: { /* DIF -> F */
        float (*fn)(double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].f);
        return 1;
    }
    case 159: { /* DIF -> V */
        void (*fn)(double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].f);
        return 1;
    }
    case 164: { /* DDI -> I */
        int64_t (*fn)(double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].d, args[2].i);
        return 1;
    }
    case 165: { /* DDI -> D */
        double (*fn)(double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].d, args[2].i);
        return 1;
    }
    case 166: { /* DDI -> F */
        float (*fn)(double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].d, args[2].i);
        return 1;
    }
    case 167: { /* DDI -> V */
        void (*fn)(double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].d, args[2].i);
        return 1;
    }
    case 180: { /* DFI -> I */
        int64_t (*fn)(double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].f, args[2].i);
        return 1;
    }
    case 181: { /* DFI -> D */
        double (*fn)(double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].f, args[2].i);
        return 1;
    }
    case 182: { /* DFI -> F */
        float (*fn)(double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].f, args[2].i);
        return 1;
    }
    case 183: { /* DFI -> V */
        void (*fn)(double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].f, args[2].i);
        return 1;
    }
    case 212: { /* FII -> I */
        int64_t (*fn)(float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i);
        return 1;
    }
    case 213: { /* FII -> D */
        double (*fn)(float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i);
        return 1;
    }
    case 214: { /* FII -> F */
        float (*fn)(float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i);
        return 1;
    }
    case 215: { /* FII -> V */
        void (*fn)(float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i);
        return 1;
    }
    case 216: { /* FID -> I */
        int64_t (*fn)(float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].d);
        return 1;
    }
    case 217: { /* FID -> D */
        double (*fn)(float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].d);
        return 1;
    }
    case 218: { /* FID -> F */
        float (*fn)(float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].d);
        return 1;
    }
    case 219: { /* FID -> V */
        void (*fn)(float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].d);
        return 1;
    }
    case 220: { /* FIF -> I */
        int64_t (*fn)(float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].f);
        return 1;
    }
    case 221: { /* FIF -> D */
        double (*fn)(float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].f);
        return 1;
    }
    case 222: { /* FIF -> F */
        float (*fn)(float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].f);
        return 1;
    }
    case 223: { /* FIF -> V */
        void (*fn)(float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].f);
        return 1;
    }
    case 228: { /* FDI -> I */
        int64_t (*fn)(float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].d, args[2].i);
        return 1;
    }
    case 229: { /* FDI -> D */
        double (*fn)(float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].d, args[2].i);
        return 1;
    }
    case 230: { /* FDI -> F */
        float (*fn)(float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].d, args[2].i);
        return 1;
    }
    case 231: { /* FDI -> V */
        void (*fn)(float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].d, args[2].i);
        return 1;
    }
    case 244: { /* FFI -> I */
        int64_t (*fn)(float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].f, args[2].i);
        return 1;
    }
    case 245: { /* FFI -> D */
        double (*fn)(float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].f, args[2].i);
        return 1;
    }
    case 246: { /* FFI -> F */
        float (*fn)(float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].f, args[2].i);
        return 1;
    }
    case 247: { /* FFI -> V */
        void (*fn)(float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].f, args[2].i);
        return 1;
    }
    case 340: { /* IIII -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 341: { /* IIII -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 342: { /* IIII -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 343: { /* IIII -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 344: { /* IIID -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 345: { /* IIID -> D */
        double (*fn)(int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 346: { /* IIID -> F */
        float (*fn)(int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 347: { /* IIID -> V */
        void (*fn)(int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 348: { /* IIIF -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 349: { /* IIIF -> D */
        double (*fn)(int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 350: { /* IIIF -> F */
        float (*fn)(int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 351: { /* IIIF -> V */
        void (*fn)(int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 356: { /* IIDI -> I */
        int64_t (*fn)(int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 357: { /* IIDI -> D */
        double (*fn)(int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 358: { /* IIDI -> F */
        float (*fn)(int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 359: { /* IIDI -> V */
        void (*fn)(int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 360: { /* IIDD -> I */
        int64_t (*fn)(int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].d);
        return 1;
    }
    case 361: { /* IIDD -> D */
        double (*fn)(int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].d);
        return 1;
    }
    case 362: { /* IIDD -> F */
        float (*fn)(int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].d);
        return 1;
    }
    case 363: { /* IIDD -> V */
        void (*fn)(int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].d);
        return 1;
    }
    case 364: { /* IIDF -> I */
        int64_t (*fn)(int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].f);
        return 1;
    }
    case 365: { /* IIDF -> D */
        double (*fn)(int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].f);
        return 1;
    }
    case 366: { /* IIDF -> F */
        float (*fn)(int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].f);
        return 1;
    }
    case 367: { /* IIDF -> V */
        void (*fn)(int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].f);
        return 1;
    }
    case 372: { /* IIFI -> I */
        int64_t (*fn)(int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 373: { /* IIFI -> D */
        double (*fn)(int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 374: { /* IIFI -> F */
        float (*fn)(int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 375: { /* IIFI -> V */
        void (*fn)(int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 376: { /* IIFD -> I */
        int64_t (*fn)(int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].d);
        return 1;
    }
    case 377: { /* IIFD -> D */
        double (*fn)(int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].d);
        return 1;
    }
    case 378: { /* IIFD -> F */
        float (*fn)(int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].d);
        return 1;
    }
    case 379: { /* IIFD -> V */
        void (*fn)(int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].d);
        return 1;
    }
    case 380: { /* IIFF -> I */
        int64_t (*fn)(int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].f);
        return 1;
    }
    case 381: { /* IIFF -> D */
        double (*fn)(int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].f);
        return 1;
    }
    case 382: { /* IIFF -> F */
        float (*fn)(int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].f);
        return 1;
    }
    case 383: { /* IIFF -> V */
        void (*fn)(int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].f);
        return 1;
    }
    case 404: { /* IDII -> I */
        int64_t (*fn)(int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 405: { /* IDII -> D */
        double (*fn)(int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 406: { /* IDII -> F */
        float (*fn)(int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 407: { /* IDII -> V */
        void (*fn)(int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 408: { /* IDID -> I */
        int64_t (*fn)(int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].d);
        return 1;
    }
    case 409: { /* IDID -> D */
        double (*fn)(int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].d);
        return 1;
    }
    case 410: { /* IDID -> F */
        float (*fn)(int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].d);
        return 1;
    }
    case 411: { /* IDID -> V */
        void (*fn)(int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].d);
        return 1;
    }
    case 412: { /* IDIF -> I */
        int64_t (*fn)(int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].f);
        return 1;
    }
    case 413: { /* IDIF -> D */
        double (*fn)(int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].f);
        return 1;
    }
    case 414: { /* IDIF -> F */
        float (*fn)(int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].f);
        return 1;
    }
    case 415: { /* IDIF -> V */
        void (*fn)(int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].f);
        return 1;
    }
    case 420: { /* IDDI -> I */
        int64_t (*fn)(int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].d, args[3].i);
        return 1;
    }
    case 421: { /* IDDI -> D */
        double (*fn)(int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].d, args[3].i);
        return 1;
    }
    case 422: { /* IDDI -> F */
        float (*fn)(int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].d, args[3].i);
        return 1;
    }
    case 423: { /* IDDI -> V */
        void (*fn)(int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].d, args[3].i);
        return 1;
    }
    case 436: { /* IDFI -> I */
        int64_t (*fn)(int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].f, args[3].i);
        return 1;
    }
    case 437: { /* IDFI -> D */
        double (*fn)(int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].f, args[3].i);
        return 1;
    }
    case 438: { /* IDFI -> F */
        float (*fn)(int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].f, args[3].i);
        return 1;
    }
    case 439: { /* IDFI -> V */
        void (*fn)(int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].f, args[3].i);
        return 1;
    }
    case 468: { /* IFII -> I */
        int64_t (*fn)(int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 469: { /* IFII -> D */
        double (*fn)(int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 470: { /* IFII -> F */
        float (*fn)(int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 471: { /* IFII -> V */
        void (*fn)(int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 472: { /* IFID -> I */
        int64_t (*fn)(int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].d);
        return 1;
    }
    case 473: { /* IFID -> D */
        double (*fn)(int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].d);
        return 1;
    }
    case 474: { /* IFID -> F */
        float (*fn)(int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].d);
        return 1;
    }
    case 475: { /* IFID -> V */
        void (*fn)(int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].d);
        return 1;
    }
    case 476: { /* IFIF -> I */
        int64_t (*fn)(int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].f);
        return 1;
    }
    case 477: { /* IFIF -> D */
        double (*fn)(int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].f);
        return 1;
    }
    case 478: { /* IFIF -> F */
        float (*fn)(int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].f);
        return 1;
    }
    case 479: { /* IFIF -> V */
        void (*fn)(int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].f);
        return 1;
    }
    case 484: { /* IFDI -> I */
        int64_t (*fn)(int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].d, args[3].i);
        return 1;
    }
    case 485: { /* IFDI -> D */
        double (*fn)(int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].d, args[3].i);
        return 1;
    }
    case 486: { /* IFDI -> F */
        float (*fn)(int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].d, args[3].i);
        return 1;
    }
    case 487: { /* IFDI -> V */
        void (*fn)(int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].d, args[3].i);
        return 1;
    }
    case 500: { /* IFFI -> I */
        int64_t (*fn)(int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].f, args[3].i);
        return 1;
    }
    case 501: { /* IFFI -> D */
        double (*fn)(int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].f, args[3].i);
        return 1;
    }
    case 502: { /* IFFI -> F */
        float (*fn)(int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].f, args[3].i);
        return 1;
    }
    case 503: { /* IFFI -> V */
        void (*fn)(int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].f, args[3].i);
        return 1;
    }
    case 596: { /* DIII -> I */
        int64_t (*fn)(double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 597: { /* DIII -> D */
        double (*fn)(double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 598: { /* DIII -> F */
        float (*fn)(double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 599: { /* DIII -> V */
        void (*fn)(double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 600: { /* DIID -> I */
        int64_t (*fn)(double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 601: { /* DIID -> D */
        double (*fn)(double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 602: { /* DIID -> F */
        float (*fn)(double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 603: { /* DIID -> V */
        void (*fn)(double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 604: { /* DIIF -> I */
        int64_t (*fn)(double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 605: { /* DIIF -> D */
        double (*fn)(double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 606: { /* DIIF -> F */
        float (*fn)(double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 607: { /* DIIF -> V */
        void (*fn)(double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 612: { /* DIDI -> I */
        int64_t (*fn)(double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 613: { /* DIDI -> D */
        double (*fn)(double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 614: { /* DIDI -> F */
        float (*fn)(double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 615: { /* DIDI -> V */
        void (*fn)(double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 628: { /* DIFI -> I */
        int64_t (*fn)(double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 629: { /* DIFI -> D */
        double (*fn)(double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 630: { /* DIFI -> F */
        float (*fn)(double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 631: { /* DIFI -> V */
        void (*fn)(double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 660: { /* DDII -> I */
        int64_t (*fn)(double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 661: { /* DDII -> D */
        double (*fn)(double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 662: { /* DDII -> F */
        float (*fn)(double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 663: { /* DDII -> V */
        void (*fn)(double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 724: { /* DFII -> I */
        int64_t (*fn)(double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 725: { /* DFII -> D */
        double (*fn)(double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 726: { /* DFII -> F */
        float (*fn)(double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 727: { /* DFII -> V */
        void (*fn)(double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 852: { /* FIII -> I */
        int64_t (*fn)(float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 853: { /* FIII -> D */
        double (*fn)(float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 854: { /* FIII -> F */
        float (*fn)(float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 855: { /* FIII -> V */
        void (*fn)(float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].i);
        return 1;
    }
    case 856: { /* FIID -> I */
        int64_t (*fn)(float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 857: { /* FIID -> D */
        double (*fn)(float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 858: { /* FIID -> F */
        float (*fn)(float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 859: { /* FIID -> V */
        void (*fn)(float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].d);
        return 1;
    }
    case 860: { /* FIIF -> I */
        int64_t (*fn)(float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 861: { /* FIIF -> D */
        double (*fn)(float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 862: { /* FIIF -> F */
        float (*fn)(float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 863: { /* FIIF -> V */
        void (*fn)(float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].f);
        return 1;
    }
    case 868: { /* FIDI -> I */
        int64_t (*fn)(float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 869: { /* FIDI -> D */
        double (*fn)(float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 870: { /* FIDI -> F */
        float (*fn)(float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 871: { /* FIDI -> V */
        void (*fn)(float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].d, args[3].i);
        return 1;
    }
    case 884: { /* FIFI -> I */
        int64_t (*fn)(float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 885: { /* FIFI -> D */
        double (*fn)(float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 886: { /* FIFI -> F */
        float (*fn)(float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 887: { /* FIFI -> V */
        void (*fn)(float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].f, args[3].i);
        return 1;
    }
    case 916: { /* FDII -> I */
        int64_t (*fn)(float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 917: { /* FDII -> D */
        double (*fn)(float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 918: { /* FDII -> F */
        float (*fn)(float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 919: { /* FDII -> V */
        void (*fn)(float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].d, args[2].i, args[3].i);
        return 1;
    }
    case 980: { /* FFII -> I */
        int64_t (*fn)(float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 981: { /* FFII -> D */
        double (*fn)(float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 982: { /* FFII -> F */
        float (*fn)(float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 983: { /* FFII -> V */
        void (*fn)(float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].f, args[2].i, args[3].i);
        return 1;
    }
    case 1364: { /* IIIII -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1365: { /* IIIII -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1366: { /* IIIII -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1367: { /* IIIII -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1368: { /* IIIID -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1369: { /* IIIID -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1370: { /* IIIID -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1371: { /* IIIID -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1372: { /* IIIIF -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1373: { /* IIIIF -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1374: { /* IIIIF -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1375: { /* IIIIF -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1380: { /* IIIDI -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1381: { /* IIIDI -> D */
        double (*fn)(int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1382: { /* IIIDI -> F */
        float (*fn)(int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1383: { /* IIIDI -> V */
        void (*fn)(int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1384: { /* IIIDD -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].d);
        return 1;
    }
    case 1385: { /* IIIDD -> D */
        double (*fn)(int64_t, int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].d);
        return 1;
    }
    case 1386: { /* IIIDD -> F */
        float (*fn)(int64_t, int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].d);
        return 1;
    }
    case 1387: { /* IIIDD -> V */
        void (*fn)(int64_t, int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].d);
        return 1;
    }
    case 1388: { /* IIIDF -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].f);
        return 1;
    }
    case 1389: { /* IIIDF -> D */
        double (*fn)(int64_t, int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].f);
        return 1;
    }
    case 1390: { /* IIIDF -> F */
        float (*fn)(int64_t, int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].f);
        return 1;
    }
    case 1391: { /* IIIDF -> V */
        void (*fn)(int64_t, int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].f);
        return 1;
    }
    case 1396: { /* IIIFI -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1397: { /* IIIFI -> D */
        double (*fn)(int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1398: { /* IIIFI -> F */
        float (*fn)(int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1399: { /* IIIFI -> V */
        void (*fn)(int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1400: { /* IIIFD -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].d);
        return 1;
    }
    case 1401: { /* IIIFD -> D */
        double (*fn)(int64_t, int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].d);
        return 1;
    }
    case 1402: { /* IIIFD -> F */
        float (*fn)(int64_t, int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].d);
        return 1;
    }
    case 1403: { /* IIIFD -> V */
        void (*fn)(int64_t, int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].d);
        return 1;
    }
    case 1404: { /* IIIFF -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].f);
        return 1;
    }
    case 1405: { /* IIIFF -> D */
        double (*fn)(int64_t, int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].f);
        return 1;
    }
    case 1406: { /* IIIFF -> F */
        float (*fn)(int64_t, int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].f);
        return 1;
    }
    case 1407: { /* IIIFF -> V */
        void (*fn)(int64_t, int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].f);
        return 1;
    }
    case 1428: { /* IIDII -> I */
        int64_t (*fn)(int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1429: { /* IIDII -> D */
        double (*fn)(int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1430: { /* IIDII -> F */
        float (*fn)(int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1431: { /* IIDII -> V */
        void (*fn)(int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1432: { /* IIDID -> I */
        int64_t (*fn)(int64_t, int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].d);
        return 1;
    }
    case 1433: { /* IIDID -> D */
        double (*fn)(int64_t, int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].d);
        return 1;
    }
    case 1434: { /* IIDID -> F */
        float (*fn)(int64_t, int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].d);
        return 1;
    }
    case 1435: { /* IIDID -> V */
        void (*fn)(int64_t, int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].d);
        return 1;
    }
    case 1436: { /* IIDIF -> I */
        int64_t (*fn)(int64_t, int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].f);
        return 1;
    }
    case 1437: { /* IIDIF -> D */
        double (*fn)(int64_t, int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].f);
        return 1;
    }
    case 1438: { /* IIDIF -> F */
        float (*fn)(int64_t, int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].f);
        return 1;
    }
    case 1439: { /* IIDIF -> V */
        void (*fn)(int64_t, int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].f);
        return 1;
    }
    case 1444: { /* IIDDI -> I */
        int64_t (*fn)(int64_t, int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].d, args[4].i);
        return 1;
    }
    case 1445: { /* IIDDI -> D */
        double (*fn)(int64_t, int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].d, args[4].i);
        return 1;
    }
    case 1446: { /* IIDDI -> F */
        float (*fn)(int64_t, int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].d, args[4].i);
        return 1;
    }
    case 1447: { /* IIDDI -> V */
        void (*fn)(int64_t, int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].d, args[4].i);
        return 1;
    }
    case 1460: { /* IIDFI -> I */
        int64_t (*fn)(int64_t, int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].f, args[4].i);
        return 1;
    }
    case 1461: { /* IIDFI -> D */
        double (*fn)(int64_t, int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].f, args[4].i);
        return 1;
    }
    case 1462: { /* IIDFI -> F */
        float (*fn)(int64_t, int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].f, args[4].i);
        return 1;
    }
    case 1463: { /* IIDFI -> V */
        void (*fn)(int64_t, int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].f, args[4].i);
        return 1;
    }
    case 1492: { /* IIFII -> I */
        int64_t (*fn)(int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 1493: { /* IIFII -> D */
        double (*fn)(int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 1494: { /* IIFII -> F */
        float (*fn)(int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 1495: { /* IIFII -> V */
        void (*fn)(int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 1496: { /* IIFID -> I */
        int64_t (*fn)(int64_t, int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].d);
        return 1;
    }
    case 1497: { /* IIFID -> D */
        double (*fn)(int64_t, int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].d);
        return 1;
    }
    case 1498: { /* IIFID -> F */
        float (*fn)(int64_t, int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].d);
        return 1;
    }
    case 1499: { /* IIFID -> V */
        void (*fn)(int64_t, int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].d);
        return 1;
    }
    case 1500: { /* IIFIF -> I */
        int64_t (*fn)(int64_t, int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].f);
        return 1;
    }
    case 1501: { /* IIFIF -> D */
        double (*fn)(int64_t, int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].f);
        return 1;
    }
    case 1502: { /* IIFIF -> F */
        float (*fn)(int64_t, int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].f);
        return 1;
    }
    case 1503: { /* IIFIF -> V */
        void (*fn)(int64_t, int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].f);
        return 1;
    }
    case 1508: { /* IIFDI -> I */
        int64_t (*fn)(int64_t, int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].d, args[4].i);
        return 1;
    }
    case 1509: { /* IIFDI -> D */
        double (*fn)(int64_t, int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].d, args[4].i);
        return 1;
    }
    case 1510: { /* IIFDI -> F */
        float (*fn)(int64_t, int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].d, args[4].i);
        return 1;
    }
    case 1511: { /* IIFDI -> V */
        void (*fn)(int64_t, int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].d, args[4].i);
        return 1;
    }
    case 1524: { /* IIFFI -> I */
        int64_t (*fn)(int64_t, int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].f, args[4].i);
        return 1;
    }
    case 1525: { /* IIFFI -> D */
        double (*fn)(int64_t, int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].f, args[4].i);
        return 1;
    }
    case 1526: { /* IIFFI -> F */
        float (*fn)(int64_t, int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].f, args[4].i);
        return 1;
    }
    case 1527: { /* IIFFI -> V */
        void (*fn)(int64_t, int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].f, args[4].i);
        return 1;
    }
    case 1620: { /* IDIII -> I */
        int64_t (*fn)(int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1621: { /* IDIII -> D */
        double (*fn)(int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1622: { /* IDIII -> F */
        float (*fn)(int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1623: { /* IDIII -> V */
        void (*fn)(int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1624: { /* IDIID -> I */
        int64_t (*fn)(int64_t, double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1625: { /* IDIID -> D */
        double (*fn)(int64_t, double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1626: { /* IDIID -> F */
        float (*fn)(int64_t, double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1627: { /* IDIID -> V */
        void (*fn)(int64_t, double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1628: { /* IDIIF -> I */
        int64_t (*fn)(int64_t, double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1629: { /* IDIIF -> D */
        double (*fn)(int64_t, double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1630: { /* IDIIF -> F */
        float (*fn)(int64_t, double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1631: { /* IDIIF -> V */
        void (*fn)(int64_t, double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1636: { /* IDIDI -> I */
        int64_t (*fn)(int64_t, double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1637: { /* IDIDI -> D */
        double (*fn)(int64_t, double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1638: { /* IDIDI -> F */
        float (*fn)(int64_t, double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1639: { /* IDIDI -> V */
        void (*fn)(int64_t, double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1652: { /* IDIFI -> I */
        int64_t (*fn)(int64_t, double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1653: { /* IDIFI -> D */
        double (*fn)(int64_t, double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1654: { /* IDIFI -> F */
        float (*fn)(int64_t, double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1655: { /* IDIFI -> V */
        void (*fn)(int64_t, double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1684: { /* IDDII -> I */
        int64_t (*fn)(int64_t, double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1685: { /* IDDII -> D */
        double (*fn)(int64_t, double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1686: { /* IDDII -> F */
        float (*fn)(int64_t, double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1687: { /* IDDII -> V */
        void (*fn)(int64_t, double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1748: { /* IDFII -> I */
        int64_t (*fn)(int64_t, double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 1749: { /* IDFII -> D */
        double (*fn)(int64_t, double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 1750: { /* IDFII -> F */
        float (*fn)(int64_t, double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 1751: { /* IDFII -> V */
        void (*fn)(int64_t, double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 1876: { /* IFIII -> I */
        int64_t (*fn)(int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1877: { /* IFIII -> D */
        double (*fn)(int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1878: { /* IFIII -> F */
        float (*fn)(int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1879: { /* IFIII -> V */
        void (*fn)(int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 1880: { /* IFIID -> I */
        int64_t (*fn)(int64_t, float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1881: { /* IFIID -> D */
        double (*fn)(int64_t, float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1882: { /* IFIID -> F */
        float (*fn)(int64_t, float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1883: { /* IFIID -> V */
        void (*fn)(int64_t, float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 1884: { /* IFIIF -> I */
        int64_t (*fn)(int64_t, float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1885: { /* IFIIF -> D */
        double (*fn)(int64_t, float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1886: { /* IFIIF -> F */
        float (*fn)(int64_t, float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1887: { /* IFIIF -> V */
        void (*fn)(int64_t, float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 1892: { /* IFIDI -> I */
        int64_t (*fn)(int64_t, float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1893: { /* IFIDI -> D */
        double (*fn)(int64_t, float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1894: { /* IFIDI -> F */
        float (*fn)(int64_t, float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1895: { /* IFIDI -> V */
        void (*fn)(int64_t, float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 1908: { /* IFIFI -> I */
        int64_t (*fn)(int64_t, float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1909: { /* IFIFI -> D */
        double (*fn)(int64_t, float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1910: { /* IFIFI -> F */
        float (*fn)(int64_t, float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1911: { /* IFIFI -> V */
        void (*fn)(int64_t, float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 1940: { /* IFDII -> I */
        int64_t (*fn)(int64_t, float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1941: { /* IFDII -> D */
        double (*fn)(int64_t, float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1942: { /* IFDII -> F */
        float (*fn)(int64_t, float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 1943: { /* IFDII -> V */
        void (*fn)(int64_t, float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 2004: { /* IFFII -> I */
        int64_t (*fn)(int64_t, float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 2005: { /* IFFII -> D */
        double (*fn)(int64_t, float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 2006: { /* IFFII -> F */
        float (*fn)(int64_t, float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 2007: { /* IFFII -> V */
        void (*fn)(int64_t, float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 2388: { /* DIIII -> I */
        int64_t (*fn)(double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2389: { /* DIIII -> D */
        double (*fn)(double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2390: { /* DIIII -> F */
        float (*fn)(double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2391: { /* DIIII -> V */
        void (*fn)(double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2392: { /* DIIID -> I */
        int64_t (*fn)(double, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 2393: { /* DIIID -> D */
        double (*fn)(double, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 2394: { /* DIIID -> F */
        float (*fn)(double, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 2395: { /* DIIID -> V */
        void (*fn)(double, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 2396: { /* DIIIF -> I */
        int64_t (*fn)(double, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 2397: { /* DIIIF -> D */
        double (*fn)(double, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 2398: { /* DIIIF -> F */
        float (*fn)(double, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 2399: { /* DIIIF -> V */
        void (*fn)(double, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 2404: { /* DIIDI -> I */
        int64_t (*fn)(double, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 2405: { /* DIIDI -> D */
        double (*fn)(double, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 2406: { /* DIIDI -> F */
        float (*fn)(double, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 2407: { /* DIIDI -> V */
        void (*fn)(double, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 2420: { /* DIIFI -> I */
        int64_t (*fn)(double, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 2421: { /* DIIFI -> D */
        double (*fn)(double, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 2422: { /* DIIFI -> F */
        float (*fn)(double, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 2423: { /* DIIFI -> V */
        void (*fn)(double, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 2452: { /* DIDII -> I */
        int64_t (*fn)(double, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 2453: { /* DIDII -> D */
        double (*fn)(double, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 2454: { /* DIDII -> F */
        float (*fn)(double, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 2455: { /* DIDII -> V */
        void (*fn)(double, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 2516: { /* DIFII -> I */
        int64_t (*fn)(double, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 2517: { /* DIFII -> D */
        double (*fn)(double, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 2518: { /* DIFII -> F */
        float (*fn)(double, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 2519: { /* DIFII -> V */
        void (*fn)(double, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 2644: { /* DDIII -> I */
        int64_t (*fn)(double, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2645: { /* DDIII -> D */
        double (*fn)(double, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2646: { /* DDIII -> F */
        float (*fn)(double, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2647: { /* DDIII -> V */
        void (*fn)(double, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2900: { /* DFIII -> I */
        int64_t (*fn)(double, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2901: { /* DFIII -> D */
        double (*fn)(double, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2902: { /* DFIII -> F */
        float (*fn)(double, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 2903: { /* DFIII -> V */
        void (*fn)(double, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3412: { /* FIIII -> I */
        int64_t (*fn)(float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3413: { /* FIIII -> D */
        double (*fn)(float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3414: { /* FIIII -> F */
        float (*fn)(float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3415: { /* FIIII -> V */
        void (*fn)(float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3416: { /* FIIID -> I */
        int64_t (*fn)(float, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 3417: { /* FIIID -> D */
        double (*fn)(float, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 3418: { /* FIIID -> F */
        float (*fn)(float, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 3419: { /* FIIID -> V */
        void (*fn)(float, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].d);
        return 1;
    }
    case 3420: { /* FIIIF -> I */
        int64_t (*fn)(float, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 3421: { /* FIIIF -> D */
        double (*fn)(float, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 3422: { /* FIIIF -> F */
        float (*fn)(float, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 3423: { /* FIIIF -> V */
        void (*fn)(float, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].f);
        return 1;
    }
    case 3428: { /* FIIDI -> I */
        int64_t (*fn)(float, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 3429: { /* FIIDI -> D */
        double (*fn)(float, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 3430: { /* FIIDI -> F */
        float (*fn)(float, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 3431: { /* FIIDI -> V */
        void (*fn)(float, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].d, args[4].i);
        return 1;
    }
    case 3444: { /* FIIFI -> I */
        int64_t (*fn)(float, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 3445: { /* FIIFI -> D */
        double (*fn)(float, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 3446: { /* FIIFI -> F */
        float (*fn)(float, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 3447: { /* FIIFI -> V */
        void (*fn)(float, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].f, args[4].i);
        return 1;
    }
    case 3476: { /* FIDII -> I */
        int64_t (*fn)(float, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 3477: { /* FIDII -> D */
        double (*fn)(float, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 3478: { /* FIDII -> F */
        float (*fn)(float, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 3479: { /* FIDII -> V */
        void (*fn)(float, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].d, args[3].i, args[4].i);
        return 1;
    }
    case 3540: { /* FIFII -> I */
        int64_t (*fn)(float, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 3541: { /* FIFII -> D */
        double (*fn)(float, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 3542: { /* FIFII -> F */
        float (*fn)(float, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 3543: { /* FIFII -> V */
        void (*fn)(float, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].f, args[3].i, args[4].i);
        return 1;
    }
    case 3668: { /* FDIII -> I */
        int64_t (*fn)(float, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3669: { /* FDIII -> D */
        double (*fn)(float, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3670: { /* FDIII -> F */
        float (*fn)(float, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3671: { /* FDIII -> V */
        void (*fn)(float, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].d, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3924: { /* FFIII -> I */
        int64_t (*fn)(float, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3925: { /* FFIII -> D */
        double (*fn)(float, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3926: { /* FFIII -> F */
        float (*fn)(float, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 3927: { /* FFIII -> V */
        void (*fn)(float, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].f, args[2].i, args[3].i, args[4].i);
        return 1;
    }
    case 5460: { /* IIIIII -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5461: { /* IIIIII -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5462: { /* IIIIII -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5463: { /* IIIIII -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5464: { /* IIIIID -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5465: { /* IIIIID -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5466: { /* IIIIID -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5467: { /* IIIIID -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5468: { /* IIIIIF -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5469: { /* IIIIIF -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5470: { /* IIIIIF -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5471: { /* IIIIIF -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5476: { /* IIIIDI -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5477: { /* IIIIDI -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5478: { /* IIIIDI -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5479: { /* IIIIDI -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5480: { /* IIIIDD -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].d);
        return 1;
    }
    case 5481: { /* IIIIDD -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].d);
        return 1;
    }
    case 5482: { /* IIIIDD -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].d);
        return 1;
    }
    case 5483: { /* IIIIDD -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, double, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].d);
        return 1;
    }
    case 5484: { /* IIIIDF -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].f);
        return 1;
    }
    case 5485: { /* IIIIDF -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].f);
        return 1;
    }
    case 5486: { /* IIIIDF -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].f);
        return 1;
    }
    case 5487: { /* IIIIDF -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, double, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].d, args[5].f);
        return 1;
    }
    case 5492: { /* IIIIFI -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 5493: { /* IIIIFI -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 5494: { /* IIIIFI -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 5495: { /* IIIIFI -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 5496: { /* IIIIFD -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].d);
        return 1;
    }
    case 5497: { /* IIIIFD -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].d);
        return 1;
    }
    case 5498: { /* IIIIFD -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].d);
        return 1;
    }
    case 5499: { /* IIIIFD -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, float, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].d);
        return 1;
    }
    case 5500: { /* IIIIFF -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].f);
        return 1;
    }
    case 5501: { /* IIIIFF -> D */
        double (*fn)(int64_t, int64_t, int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].f);
        return 1;
    }
    case 5502: { /* IIIIFF -> F */
        float (*fn)(int64_t, int64_t, int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].f);
        return 1;
    }
    case 5503: { /* IIIIFF -> V */
        void (*fn)(int64_t, int64_t, int64_t, int64_t, float, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].i, args[4].f, args[5].f);
        return 1;
    }
    case 5524: { /* IIIDII -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 5525: { /* IIIDII -> D */
        double (*fn)(int64_t, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 5526: { /* IIIDII -> F */
        float (*fn)(int64_t, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 5527: { /* IIIDII -> V */
        void (*fn)(int64_t, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 5528: { /* IIIDID -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].d);
        return 1;
    }
    case 5529: { /* IIIDID -> D */
        double (*fn)(int64_t, int64_t, int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].d);
        return 1;
    }
    case 5530: { /* IIIDID -> F */
        float (*fn)(int64_t, int64_t, int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].d);
        return 1;
    }
    case 5531: { /* IIIDID -> V */
        void (*fn)(int64_t, int64_t, int64_t, double, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].d);
        return 1;
    }
    case 5532: { /* IIIDIF -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].f);
        return 1;
    }
    case 5533: { /* IIIDIF -> D */
        double (*fn)(int64_t, int64_t, int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].f);
        return 1;
    }
    case 5534: { /* IIIDIF -> F */
        float (*fn)(int64_t, int64_t, int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].f);
        return 1;
    }
    case 5535: { /* IIIDIF -> V */
        void (*fn)(int64_t, int64_t, int64_t, double, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].i, args[5].f);
        return 1;
    }
    case 5540: { /* IIIDDI -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].d, args[5].i);
        return 1;
    }
    case 5541: { /* IIIDDI -> D */
        double (*fn)(int64_t, int64_t, int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].d, args[5].i);
        return 1;
    }
    case 5542: { /* IIIDDI -> F */
        float (*fn)(int64_t, int64_t, int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].d, args[5].i);
        return 1;
    }
    case 5543: { /* IIIDDI -> V */
        void (*fn)(int64_t, int64_t, int64_t, double, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].d, args[5].i);
        return 1;
    }
    case 5556: { /* IIIDFI -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].f, args[5].i);
        return 1;
    }
    case 5557: { /* IIIDFI -> D */
        double (*fn)(int64_t, int64_t, int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].f, args[5].i);
        return 1;
    }
    case 5558: { /* IIIDFI -> F */
        float (*fn)(int64_t, int64_t, int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].f, args[5].i);
        return 1;
    }
    case 5559: { /* IIIDFI -> V */
        void (*fn)(int64_t, int64_t, int64_t, double, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].d, args[4].f, args[5].i);
        return 1;
    }
    case 5588: { /* IIIFII -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 5589: { /* IIIFII -> D */
        double (*fn)(int64_t, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 5590: { /* IIIFII -> F */
        float (*fn)(int64_t, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 5591: { /* IIIFII -> V */
        void (*fn)(int64_t, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 5592: { /* IIIFID -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].d);
        return 1;
    }
    case 5593: { /* IIIFID -> D */
        double (*fn)(int64_t, int64_t, int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].d);
        return 1;
    }
    case 5594: { /* IIIFID -> F */
        float (*fn)(int64_t, int64_t, int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].d);
        return 1;
    }
    case 5595: { /* IIIFID -> V */
        void (*fn)(int64_t, int64_t, int64_t, float, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].d);
        return 1;
    }
    case 5596: { /* IIIFIF -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].f);
        return 1;
    }
    case 5597: { /* IIIFIF -> D */
        double (*fn)(int64_t, int64_t, int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].f);
        return 1;
    }
    case 5598: { /* IIIFIF -> F */
        float (*fn)(int64_t, int64_t, int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].f);
        return 1;
    }
    case 5599: { /* IIIFIF -> V */
        void (*fn)(int64_t, int64_t, int64_t, float, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].i, args[5].f);
        return 1;
    }
    case 5604: { /* IIIFDI -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].d, args[5].i);
        return 1;
    }
    case 5605: { /* IIIFDI -> D */
        double (*fn)(int64_t, int64_t, int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].d, args[5].i);
        return 1;
    }
    case 5606: { /* IIIFDI -> F */
        float (*fn)(int64_t, int64_t, int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].d, args[5].i);
        return 1;
    }
    case 5607: { /* IIIFDI -> V */
        void (*fn)(int64_t, int64_t, int64_t, float, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].d, args[5].i);
        return 1;
    }
    case 5620: { /* IIIFFI -> I */
        int64_t (*fn)(int64_t, int64_t, int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].f, args[5].i);
        return 1;
    }
    case 5621: { /* IIIFFI -> D */
        double (*fn)(int64_t, int64_t, int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].f, args[5].i);
        return 1;
    }
    case 5622: { /* IIIFFI -> F */
        float (*fn)(int64_t, int64_t, int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].f, args[5].i);
        return 1;
    }
    case 5623: { /* IIIFFI -> V */
        void (*fn)(int64_t, int64_t, int64_t, float, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].i, args[3].f, args[4].f, args[5].i);
        return 1;
    }
    case 5716: { /* IIDIII -> I */
        int64_t (*fn)(int64_t, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5717: { /* IIDIII -> D */
        double (*fn)(int64_t, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5718: { /* IIDIII -> F */
        float (*fn)(int64_t, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5719: { /* IIDIII -> V */
        void (*fn)(int64_t, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5720: { /* IIDIID -> I */
        int64_t (*fn)(int64_t, int64_t, double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5721: { /* IIDIID -> D */
        double (*fn)(int64_t, int64_t, double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5722: { /* IIDIID -> F */
        float (*fn)(int64_t, int64_t, double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5723: { /* IIDIID -> V */
        void (*fn)(int64_t, int64_t, double, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5724: { /* IIDIIF -> I */
        int64_t (*fn)(int64_t, int64_t, double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5725: { /* IIDIIF -> D */
        double (*fn)(int64_t, int64_t, double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5726: { /* IIDIIF -> F */
        float (*fn)(int64_t, int64_t, double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5727: { /* IIDIIF -> V */
        void (*fn)(int64_t, int64_t, double, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5732: { /* IIDIDI -> I */
        int64_t (*fn)(int64_t, int64_t, double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5733: { /* IIDIDI -> D */
        double (*fn)(int64_t, int64_t, double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5734: { /* IIDIDI -> F */
        float (*fn)(int64_t, int64_t, double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5735: { /* IIDIDI -> V */
        void (*fn)(int64_t, int64_t, double, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5748: { /* IIDIFI -> I */
        int64_t (*fn)(int64_t, int64_t, double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 5749: { /* IIDIFI -> D */
        double (*fn)(int64_t, int64_t, double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 5750: { /* IIDIFI -> F */
        float (*fn)(int64_t, int64_t, double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 5751: { /* IIDIFI -> V */
        void (*fn)(int64_t, int64_t, double, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 5780: { /* IIDDII -> I */
        int64_t (*fn)(int64_t, int64_t, double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 5781: { /* IIDDII -> D */
        double (*fn)(int64_t, int64_t, double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 5782: { /* IIDDII -> F */
        float (*fn)(int64_t, int64_t, double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 5783: { /* IIDDII -> V */
        void (*fn)(int64_t, int64_t, double, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 5844: { /* IIDFII -> I */
        int64_t (*fn)(int64_t, int64_t, double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].d, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 5845: { /* IIDFII -> D */
        double (*fn)(int64_t, int64_t, double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].d, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 5846: { /* IIDFII -> F */
        float (*fn)(int64_t, int64_t, double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].d, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 5847: { /* IIDFII -> V */
        void (*fn)(int64_t, int64_t, double, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].d, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 5972: { /* IIFIII -> I */
        int64_t (*fn)(int64_t, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5973: { /* IIFIII -> D */
        double (*fn)(int64_t, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5974: { /* IIFIII -> F */
        float (*fn)(int64_t, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5975: { /* IIFIII -> V */
        void (*fn)(int64_t, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 5976: { /* IIFIID -> I */
        int64_t (*fn)(int64_t, int64_t, float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5977: { /* IIFIID -> D */
        double (*fn)(int64_t, int64_t, float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5978: { /* IIFIID -> F */
        float (*fn)(int64_t, int64_t, float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5979: { /* IIFIID -> V */
        void (*fn)(int64_t, int64_t, float, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 5980: { /* IIFIIF -> I */
        int64_t (*fn)(int64_t, int64_t, float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5981: { /* IIFIIF -> D */
        double (*fn)(int64_t, int64_t, float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5982: { /* IIFIIF -> F */
        float (*fn)(int64_t, int64_t, float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5983: { /* IIFIIF -> V */
        void (*fn)(int64_t, int64_t, float, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 5988: { /* IIFIDI -> I */
        int64_t (*fn)(int64_t, int64_t, float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5989: { /* IIFIDI -> D */
        double (*fn)(int64_t, int64_t, float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5990: { /* IIFIDI -> F */
        float (*fn)(int64_t, int64_t, float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 5991: { /* IIFIDI -> V */
        void (*fn)(int64_t, int64_t, float, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 6004: { /* IIFIFI -> I */
        int64_t (*fn)(int64_t, int64_t, float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 6005: { /* IIFIFI -> D */
        double (*fn)(int64_t, int64_t, float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 6006: { /* IIFIFI -> F */
        float (*fn)(int64_t, int64_t, float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 6007: { /* IIFIFI -> V */
        void (*fn)(int64_t, int64_t, float, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 6036: { /* IIFDII -> I */
        int64_t (*fn)(int64_t, int64_t, float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 6037: { /* IIFDII -> D */
        double (*fn)(int64_t, int64_t, float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 6038: { /* IIFDII -> F */
        float (*fn)(int64_t, int64_t, float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 6039: { /* IIFDII -> V */
        void (*fn)(int64_t, int64_t, float, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 6100: { /* IIFFII -> I */
        int64_t (*fn)(int64_t, int64_t, float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].i, args[2].f, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 6101: { /* IIFFII -> D */
        double (*fn)(int64_t, int64_t, float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].i, args[2].f, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 6102: { /* IIFFII -> F */
        float (*fn)(int64_t, int64_t, float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].i, args[2].f, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 6103: { /* IIFFII -> V */
        void (*fn)(int64_t, int64_t, float, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].i, args[2].f, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 6484: { /* IDIIII -> I */
        int64_t (*fn)(int64_t, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6485: { /* IDIIII -> D */
        double (*fn)(int64_t, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6486: { /* IDIIII -> F */
        float (*fn)(int64_t, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6487: { /* IDIIII -> V */
        void (*fn)(int64_t, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6488: { /* IDIIID -> I */
        int64_t (*fn)(int64_t, double, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 6489: { /* IDIIID -> D */
        double (*fn)(int64_t, double, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 6490: { /* IDIIID -> F */
        float (*fn)(int64_t, double, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 6491: { /* IDIIID -> V */
        void (*fn)(int64_t, double, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 6492: { /* IDIIIF -> I */
        int64_t (*fn)(int64_t, double, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 6493: { /* IDIIIF -> D */
        double (*fn)(int64_t, double, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 6494: { /* IDIIIF -> F */
        float (*fn)(int64_t, double, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 6495: { /* IDIIIF -> V */
        void (*fn)(int64_t, double, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 6500: { /* IDIIDI -> I */
        int64_t (*fn)(int64_t, double, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 6501: { /* IDIIDI -> D */
        double (*fn)(int64_t, double, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 6502: { /* IDIIDI -> F */
        float (*fn)(int64_t, double, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 6503: { /* IDIIDI -> V */
        void (*fn)(int64_t, double, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 6516: { /* IDIIFI -> I */
        int64_t (*fn)(int64_t, double, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 6517: { /* IDIIFI -> D */
        double (*fn)(int64_t, double, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 6518: { /* IDIIFI -> F */
        float (*fn)(int64_t, double, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 6519: { /* IDIIFI -> V */
        void (*fn)(int64_t, double, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 6548: { /* IDIDII -> I */
        int64_t (*fn)(int64_t, double, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 6549: { /* IDIDII -> D */
        double (*fn)(int64_t, double, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 6550: { /* IDIDII -> F */
        float (*fn)(int64_t, double, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 6551: { /* IDIDII -> V */
        void (*fn)(int64_t, double, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 6612: { /* IDIFII -> I */
        int64_t (*fn)(int64_t, double, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 6613: { /* IDIFII -> D */
        double (*fn)(int64_t, double, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 6614: { /* IDIFII -> F */
        float (*fn)(int64_t, double, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 6615: { /* IDIFII -> V */
        void (*fn)(int64_t, double, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 6740: { /* IDDIII -> I */
        int64_t (*fn)(int64_t, double, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6741: { /* IDDIII -> D */
        double (*fn)(int64_t, double, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6742: { /* IDDIII -> F */
        float (*fn)(int64_t, double, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6743: { /* IDDIII -> V */
        void (*fn)(int64_t, double, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6996: { /* IDFIII -> I */
        int64_t (*fn)(int64_t, double, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].d, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6997: { /* IDFIII -> D */
        double (*fn)(int64_t, double, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].d, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6998: { /* IDFIII -> F */
        float (*fn)(int64_t, double, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].d, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 6999: { /* IDFIII -> V */
        void (*fn)(int64_t, double, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].d, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 7508: { /* IFIIII -> I */
        int64_t (*fn)(int64_t, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 7509: { /* IFIIII -> D */
        double (*fn)(int64_t, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 7510: { /* IFIIII -> F */
        float (*fn)(int64_t, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 7511: { /* IFIIII -> V */
        void (*fn)(int64_t, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 7512: { /* IFIIID -> I */
        int64_t (*fn)(int64_t, float, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 7513: { /* IFIIID -> D */
        double (*fn)(int64_t, float, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 7514: { /* IFIIID -> F */
        float (*fn)(int64_t, float, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 7515: { /* IFIIID -> V */
        void (*fn)(int64_t, float, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 7516: { /* IFIIIF -> I */
        int64_t (*fn)(int64_t, float, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 7517: { /* IFIIIF -> D */
        double (*fn)(int64_t, float, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 7518: { /* IFIIIF -> F */
        float (*fn)(int64_t, float, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 7519: { /* IFIIIF -> V */
        void (*fn)(int64_t, float, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 7524: { /* IFIIDI -> I */
        int64_t (*fn)(int64_t, float, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 7525: { /* IFIIDI -> D */
        double (*fn)(int64_t, float, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 7526: { /* IFIIDI -> F */
        float (*fn)(int64_t, float, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 7527: { /* IFIIDI -> V */
        void (*fn)(int64_t, float, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 7540: { /* IFIIFI -> I */
        int64_t (*fn)(int64_t, float, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 7541: { /* IFIIFI -> D */
        double (*fn)(int64_t, float, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 7542: { /* IFIIFI -> F */
        float (*fn)(int64_t, float, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 7543: { /* IFIIFI -> V */
        void (*fn)(int64_t, float, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 7572: { /* IFIDII -> I */
        int64_t (*fn)(int64_t, float, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 7573: { /* IFIDII -> D */
        double (*fn)(int64_t, float, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 7574: { /* IFIDII -> F */
        float (*fn)(int64_t, float, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 7575: { /* IFIDII -> V */
        void (*fn)(int64_t, float, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 7636: { /* IFIFII -> I */
        int64_t (*fn)(int64_t, float, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 7637: { /* IFIFII -> D */
        double (*fn)(int64_t, float, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 7638: { /* IFIFII -> F */
        float (*fn)(int64_t, float, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 7639: { /* IFIFII -> V */
        void (*fn)(int64_t, float, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 7764: { /* IFDIII -> I */
        int64_t (*fn)(int64_t, float, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 7765: { /* IFDIII -> D */
        double (*fn)(int64_t, float, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 7766: { /* IFDIII -> F */
        float (*fn)(int64_t, float, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 7767: { /* IFDIII -> V */
        void (*fn)(int64_t, float, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 8020: { /* IFFIII -> I */
        int64_t (*fn)(int64_t, float, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].i, args[1].f, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 8021: { /* IFFIII -> D */
        double (*fn)(int64_t, float, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].i, args[1].f, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 8022: { /* IFFIII -> F */
        float (*fn)(int64_t, float, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].i, args[1].f, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 8023: { /* IFFIII -> V */
        void (*fn)(int64_t, float, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].i, args[1].f, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 9556: { /* DIIIII -> I */
        int64_t (*fn)(double, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 9557: { /* DIIIII -> D */
        double (*fn)(double, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 9558: { /* DIIIII -> F */
        float (*fn)(double, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 9559: { /* DIIIII -> V */
        void (*fn)(double, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 9560: { /* DIIIID -> I */
        int64_t (*fn)(double, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 9561: { /* DIIIID -> D */
        double (*fn)(double, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 9562: { /* DIIIID -> F */
        float (*fn)(double, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 9563: { /* DIIIID -> V */
        void (*fn)(double, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 9564: { /* DIIIIF -> I */
        int64_t (*fn)(double, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 9565: { /* DIIIIF -> D */
        double (*fn)(double, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 9566: { /* DIIIIF -> F */
        float (*fn)(double, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 9567: { /* DIIIIF -> V */
        void (*fn)(double, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 9572: { /* DIIIDI -> I */
        int64_t (*fn)(double, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 9573: { /* DIIIDI -> D */
        double (*fn)(double, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 9574: { /* DIIIDI -> F */
        float (*fn)(double, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 9575: { /* DIIIDI -> V */
        void (*fn)(double, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 9588: { /* DIIIFI -> I */
        int64_t (*fn)(double, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 9589: { /* DIIIFI -> D */
        double (*fn)(double, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 9590: { /* DIIIFI -> F */
        float (*fn)(double, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 9591: { /* DIIIFI -> V */
        void (*fn)(double, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 9620: { /* DIIDII -> I */
        int64_t (*fn)(double, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 9621: { /* DIIDII -> D */
        double (*fn)(double, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 9622: { /* DIIDII -> F */
        float (*fn)(double, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 9623: { /* DIIDII -> V */
        void (*fn)(double, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 9684: { /* DIIFII -> I */
        int64_t (*fn)(double, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 9685: { /* DIIFII -> D */
        double (*fn)(double, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 9686: { /* DIIFII -> F */
        float (*fn)(double, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 9687: { /* DIIFII -> V */
        void (*fn)(double, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 9812: { /* DIDIII -> I */
        int64_t (*fn)(double, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 9813: { /* DIDIII -> D */
        double (*fn)(double, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 9814: { /* DIDIII -> F */
        float (*fn)(double, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 9815: { /* DIDIII -> V */
        void (*fn)(double, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 10068: { /* DIFIII -> I */
        int64_t (*fn)(double, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 10069: { /* DIFIII -> D */
        double (*fn)(double, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 10070: { /* DIFIII -> F */
        float (*fn)(double, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 10071: { /* DIFIII -> V */
        void (*fn)(double, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 10580: { /* DDIIII -> I */
        int64_t (*fn)(double, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 10581: { /* DDIIII -> D */
        double (*fn)(double, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 10582: { /* DDIIII -> F */
        float (*fn)(double, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 10583: { /* DDIIII -> V */
        void (*fn)(double, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 11604: { /* DFIIII -> I */
        int64_t (*fn)(double, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].d, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 11605: { /* DFIIII -> D */
        double (*fn)(double, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].d, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 11606: { /* DFIIII -> F */
        float (*fn)(double, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].d, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 11607: { /* DFIIII -> V */
        void (*fn)(double, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].d, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 13652: { /* FIIIII -> I */
        int64_t (*fn)(float, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 13653: { /* FIIIII -> D */
        double (*fn)(float, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 13654: { /* FIIIII -> F */
        float (*fn)(float, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 13655: { /* FIIIII -> V */
        void (*fn)(float, int64_t, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 13656: { /* FIIIID -> I */
        int64_t (*fn)(float, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 13657: { /* FIIIID -> D */
        double (*fn)(float, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 13658: { /* FIIIID -> F */
        float (*fn)(float, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 13659: { /* FIIIID -> V */
        void (*fn)(float, int64_t, int64_t, int64_t, int64_t, double);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].d);
        return 1;
    }
    case 13660: { /* FIIIIF -> I */
        int64_t (*fn)(float, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 13661: { /* FIIIIF -> D */
        double (*fn)(float, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 13662: { /* FIIIIF -> F */
        float (*fn)(float, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 13663: { /* FIIIIF -> V */
        void (*fn)(float, int64_t, int64_t, int64_t, int64_t, float);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].i, args[5].f);
        return 1;
    }
    case 13668: { /* FIIIDI -> I */
        int64_t (*fn)(float, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 13669: { /* FIIIDI -> D */
        double (*fn)(float, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 13670: { /* FIIIDI -> F */
        float (*fn)(float, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 13671: { /* FIIIDI -> V */
        void (*fn)(float, int64_t, int64_t, int64_t, double, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].d, args[5].i);
        return 1;
    }
    case 13684: { /* FIIIFI -> I */
        int64_t (*fn)(float, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 13685: { /* FIIIFI -> D */
        double (*fn)(float, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 13686: { /* FIIIFI -> F */
        float (*fn)(float, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 13687: { /* FIIIFI -> V */
        void (*fn)(float, int64_t, int64_t, int64_t, float, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].i, args[4].f, args[5].i);
        return 1;
    }
    case 13716: { /* FIIDII -> I */
        int64_t (*fn)(float, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 13717: { /* FIIDII -> D */
        double (*fn)(float, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 13718: { /* FIIDII -> F */
        float (*fn)(float, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 13719: { /* FIIDII -> V */
        void (*fn)(float, int64_t, int64_t, double, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].d, args[4].i, args[5].i);
        return 1;
    }
    case 13780: { /* FIIFII -> I */
        int64_t (*fn)(float, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 13781: { /* FIIFII -> D */
        double (*fn)(float, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 13782: { /* FIIFII -> F */
        float (*fn)(float, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 13783: { /* FIIFII -> V */
        void (*fn)(float, int64_t, int64_t, float, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].i, args[3].f, args[4].i, args[5].i);
        return 1;
    }
    case 13908: { /* FIDIII -> I */
        int64_t (*fn)(float, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 13909: { /* FIDIII -> D */
        double (*fn)(float, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 13910: { /* FIDIII -> F */
        float (*fn)(float, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 13911: { /* FIDIII -> V */
        void (*fn)(float, int64_t, double, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].d, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 14164: { /* FIFIII -> I */
        int64_t (*fn)(float, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 14165: { /* FIFIII -> D */
        double (*fn)(float, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 14166: { /* FIFIII -> F */
        float (*fn)(float, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 14167: { /* FIFIII -> V */
        void (*fn)(float, int64_t, float, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].i, args[2].f, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 14676: { /* FDIIII -> I */
        int64_t (*fn)(float, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 14677: { /* FDIIII -> D */
        double (*fn)(float, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 14678: { /* FDIIII -> F */
        float (*fn)(float, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 14679: { /* FDIIII -> V */
        void (*fn)(float, double, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].d, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 15700: { /* FFIIII -> I */
        int64_t (*fn)(float, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->i = fn(args[0].f, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 15701: { /* FFIIII -> D */
        double (*fn)(float, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->d = fn(args[0].f, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 15702: { /* FFIIII -> F */
        float (*fn)(float, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        result->f = fn(args[0].f, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    case 15703: { /* FFIIII -> V */
        void (*fn)(float, float, int64_t, int64_t, int64_t, int64_t);
        memcpy(&fn, &function, sizeof fn);
        fn(args[0].f, args[1].f, args[2].i, args[3].i, args[4].i, args[5].i);
        return 1;
    }
    default:
        return 0;
    }
}
