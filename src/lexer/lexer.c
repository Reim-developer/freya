#include "freya/lexer.h"

#include "core/utf8.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    FreyaArena *arena;
    const char *source;
    size_t length;
    size_t pos;
    size_t line;
    size_t line_start;
    FreyaDiagList *diags;
    FreyaVec tokens;
    /* Brace depth of each open string interpolation, innermost
       last. A '}' at depth 0 resumes string scanning. */
    int interp_depths[64];
    size_t interp_count;
} Lexer;

/* A newline is LF, CRLF, or CR. Each form is one line break and
   one FREYA_TOK_NEWLINE token whose span covers the whole
   sequence, so the same program lexes identically whatever line
   endings its file carries, including mixed endings. A literal
   newline of any form inside a string or character literal is an
   error; the escapes \n and \r are the way to write those
   characters as data. */
static int is_newline_character(char c) {
    return c == '\n' || c == '\r';
}

/* Length of the newline sequence at pos, which must hold a
   newline character: 2 for CRLF, 1 for a lone LF or CR. */
static size_t newline_length(const Lexer *lx, size_t pos) {
    if (lx->source[pos] == '\r' && pos + 1 < lx->length &&
        lx->source[pos + 1] == '\n') {
        return 2;
    }
    return 1;
}

/* Consumes the newline sequence at lx->pos and starts the next
   line. */
static void advance_newline(Lexer *lx) {
    lx->pos += newline_length(lx, lx->pos);
    lx->line++;
    lx->line_start = lx->pos;
}

static FreyaSpan span_at(const Lexer *lx, size_t offset, size_t length) {
    return freya_span_make(offset, length, lx->line,
                           offset - lx->line_start + 1);
}

static void push_token(Lexer *lx, FreyaTokenKind kind, size_t offset,
                       size_t length) {
    FreyaToken token;
    memset(&token, 0, sizeof token);
    token.kind = kind;
    token.span = span_at(lx, offset, length);
    FREYA_VEC_PUSH(lx->arena, &lx->tokens, FreyaToken, token);
}

static int is_ident_start(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_ident_part(unsigned char c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

static int is_digit(unsigned char c) {
    return c >= '0' && c <= '9';
}

typedef struct {
    const char *word;
    size_t length;
    FreyaTokenKind kind;
} Keyword;

static const Keyword KEYWORDS[] = {
    {"FUNCTION", 8, FREYA_TOK_FUNCTION}, {"STRUCTURE", 9, FREYA_TOK_STRUCT},
    {"ENUMERATION", 11, FREYA_TOK_ENUM}, {"MATCH", 5, FREYA_TOK_MATCH},
    {"IMPLEMENT", 9, FREYA_TOK_IMPLEMENT},
    {"PUBLIC", 6, FREYA_TOK_PUBLIC},
    {"PRIVATE", 7, FREYA_TOK_PRIVATE},   {"IMPORT", 6, FREYA_TOK_IMPORT},
    {"AS", 2, FREYA_TOK_AS},
    {"VARIABLE", 8, FREYA_TOK_VARIABLE},
    {"IF", 2, FREYA_TOK_IF},
    {"ELSE", 4, FREYA_TOK_ELSE},         {"WHILE", 5, FREYA_TOK_WHILE},
    {"FOR", 3, FREYA_TOK_FOR},           {"IN", 2, FREYA_TOK_IN},
    {"BREAK", 5, FREYA_TOK_BREAK},       {"CONTINUE", 8, FREYA_TOK_CONTINUE},
    {"RETURN", 6, FREYA_TOK_RETURN}, {"END", 3, FREYA_TOK_END},
    {"TRUE", 4, FREYA_TOK_TRUE},
    {"FALSE", 5, FREYA_TOK_FALSE},       {"AND", 3, FREYA_TOK_AND},
    {"OR", 2, FREYA_TOK_OR},             {"NOT", 3, FREYA_TOK_NOT},
    {"TYPE", 4, FREYA_TOK_TYPE},
    {"TRAIT", 5, FREYA_TOK_TRAIT}, {"YIELD", 5, FREYA_TOK_YIELD},
    {"GENERATOR", 9, FREYA_TOK_GENERATOR},
    {"ASYNCHRONOUS", 12, FREYA_TOK_ASYNC},
    {"AWAIT", 5, FREYA_TOK_AWAIT},
    {"UNSAFE", 6, FREYA_TOK_UNSAFE}, {"DEFER", 5, FREYA_TOK_DEFER},
    {"USING", 5, FREYA_TOK_USING}, {"NEW", 3, FREYA_TOK_NEW},
    {"MUTABLE", 7, FREYA_TOK_MUTABLE},
    {"BIND", 4, FREYA_TOK_BIND}, {"TO", 2, FREYA_TOK_TO},
    {"THEN", 4, FREYA_TOK_THEN}, {"ARRAY", 5, FREYA_TOK_ARRAY},
    {"OF", 2, FREYA_TOK_OF}, {"AT", 2, FREYA_TOK_AT_KW},
    {"EQUAL", 5, FREYA_TOK_EQUAL},
    {"GREATER", 7, FREYA_TOK_GREATER}, {"LESS", 4, FREYA_TOK_LESS},
    {"THAN", 4, FREYA_TOK_THAN},
    {"IDENTICAL", 9, FREYA_TOK_IDENTICAL},
    {"ANNOTATIONS", 11, FREYA_TOK_ANNOTATIONS},
    {"DO", 2, FREYA_TOK_DO},
    {"NOTHING", 7, FREYA_TOK_NOTHING},
    {"EMPTY", 5, FREYA_TOK_EMPTY},
    {"STRING", 6, FREYA_TOK_STRING_KW},
    {"EXPORT", 6, FREYA_TOK_EXPORT},
    {"CHOOSE", 6, FREYA_TOK_CHOOSE}, {"WHEN", 4, FREYA_TOK_WHEN},
    {"SHARED", 6, FREYA_TOK_SHARED},
};

/* Identifiers are ASCII-only. A run mixing ASCII identifier
   characters with valid non-ASCII codepoints (a Vietnamese
   or CJK name, say) is one identifier-shaped run and earns
   exactly one diagnostic naming the first non-ASCII
   character and its codepoint, spanning the whole run; it
   still lexes as one identifier token, so the parser sees
   the name the user meant and does not cascade. The old
   behavior was one "unexpected byte 0xe1" per UTF-8 byte,
   with carets landing mid-codepoint. UTF-8 in strings and
   comments never reaches here. Invalid UTF-8 is the single
   E0105 from the source check; its bytes are skipped. */
static size_t non_ascii_at(const Lexer *lx, size_t pos,
                           uint32_t *codepoint_out) {
    if (pos >= lx->length ||
        (unsigned char)lx->source[pos] < 0x80) {
        return 0;
    }
    return freya_utf8_decode(lx->source + pos, lx->length - pos,
                             codepoint_out);
}

/* Consumes identifier-run continuation at lx->pos: ASCII
   identifier characters and valid non-ASCII codepoints.
   Records the first non-ASCII character seen, if any, and
   returns whether one was consumed. */
static int consume_ident_run(Lexer *lx, uint32_t *first_codepoint,
                             size_t *first_offset,
                             size_t *first_length) {
    int saw_non_ascii = 0;
    for (;;) {
        uint32_t codepoint = 0;
        size_t width;
        if (lx->pos < lx->length &&
            is_ident_part((unsigned char)lx->source[lx->pos])) {
            lx->pos++;
            continue;
        }
        width = non_ascii_at(lx, lx->pos, &codepoint);
        if (width == 0) {
            return saw_non_ascii;
        }
        if (!saw_non_ascii) {
            saw_non_ascii = 1;
            *first_codepoint = codepoint;
            *first_offset = lx->pos;
            *first_length = width;
        }
        lx->pos += width;
    }
}

static void diag_non_ascii_run(Lexer *lx, size_t start,
                               uint32_t codepoint,
                               size_t char_offset,
                               size_t char_length) {
    /* Echo the character itself, except controls and bidi
       formatting characters, which would corrupt or spoof
       the diagnostic line; the codepoint always names it. */
    int echo = codepoint >= 0xA0 && codepoint != 0x00AD &&
               !(codepoint >= 0x202A && codepoint <= 0x202E) &&
               !(codepoint >= 0x2066 && codepoint <= 0x2069) &&
               codepoint != 0x2028 && codepoint != 0x2029 &&
               codepoint != 0xFEFF;
    char character[8];
    if (echo) {
        memcpy(character, lx->source + char_offset, char_length);
        character[char_length] = '\0';
    } else {
        character[0] = '\0';
    }
    if (echo) {
        freya_diag_add_ex(
            lx->arena, lx->diags,
            span_at(lx, start, lx->pos - start),
            FREYA_DIAG_LEX_INVALID_CHARACTER,
            "non-ASCII character",
            "rename it with ASCII letters, digits, and '_'; "
            "non-ASCII text belongs in a string or comment",
            "non-ASCII character '%s' (U+%04X) is not allowed "
            "in code; identifiers are ASCII-only",
            character, (unsigned)codepoint);
    } else {
        freya_diag_add_ex(
            lx->arena, lx->diags,
            span_at(lx, start, lx->pos - start),
            FREYA_DIAG_LEX_INVALID_CHARACTER,
            "non-ASCII character",
            "rename it with ASCII letters, digits, and '_'; "
            "non-ASCII text belongs in a string or comment",
            "non-ASCII character (U+%04X) is not allowed in "
            "code; identifiers are ASCII-only",
            (unsigned)codepoint);
    }
}

static void lex_ident(Lexer *lx) {
    size_t start = lx->pos;
    size_t length;
    size_t i;
    FreyaToken token;
    uint32_t first_codepoint = 0;
    size_t first_offset = 0;
    size_t first_length = 0;
    /* An ASCII start followed by non-ASCII codepoints is one
       identifier run: consume it whole and diagnose once. */
    if (consume_ident_run(lx, &first_codepoint, &first_offset,
                          &first_length)) {
        diag_non_ascii_run(lx, start, first_codepoint,
                           first_offset, first_length);
    }
    length = lx->pos - start;
    memset(&token, 0, sizeof token);
    token.kind = FREYA_TOK_IDENT;
    token.span = span_at(lx, start, length);
    token.text = freya_arena_intern(lx->arena, lx->source + start, length);
    for (i = 0; i < sizeof KEYWORDS / sizeof KEYWORDS[0]; i++) {
        if (KEYWORDS[i].length == length &&
            memcmp(KEYWORDS[i].word, lx->source + start, length) == 0) {
            token.kind = KEYWORDS[i].kind;
            break;
        }
    }
    FREYA_VEC_PUSH(lx->arena, &lx->tokens, FreyaToken, token);
}

static void lex_number(Lexer *lx) {
    size_t start = lx->pos;
    size_t digits_end;
    int is_float = 0;
    int invalid_suffix = 0;
    int tuple_index = lx->tokens.count > 0 &&
        ((FreyaToken *)freya_vec_get(&lx->tokens,
                                     lx->tokens.count - 1))
                ->kind == FREYA_TOK_DOT;
    FreyaToken token;
    while (lx->pos < lx->length &&
           is_digit((unsigned char)lx->source[lx->pos])) {
        lx->pos++;
    }
    if (!tuple_index && lx->pos + 1 < lx->length &&
        lx->source[lx->pos] == '.' &&
        is_digit((unsigned char)lx->source[lx->pos + 1])) {
        is_float = 1;
        lx->pos++;
        while (lx->pos < lx->length &&
               is_digit((unsigned char)lx->source[lx->pos])) {
            lx->pos++;
        }
    }
    if (!tuple_index && lx->pos < lx->length &&
        (lx->source[lx->pos] == 'e' || lx->source[lx->pos] == 'E')) {
        size_t look = lx->pos + 1;
        if (look < lx->length &&
            (lx->source[look] == '+' || lx->source[look] == '-')) {
            look++;
        }
        if (look < lx->length && is_digit((unsigned char)lx->source[look])) {
            is_float = 1;
            lx->pos = look;
            while (lx->pos < lx->length &&
                   is_digit((unsigned char)lx->source[lx->pos])) {
                lx->pos++;
            }
        }
    }
    digits_end = lx->pos;
    memset(&token, 0, sizeof token);
    token.literal_kind = is_float ? FREYA_TYPE_FLOAT : FREYA_TYPE_INTEGER;
    /* Optional type suffix, written adjacent: 1i32, 1u32, 1u64,
       1.5f32, 2f32. Any other adjacent identifier characters are an
       invalid suffix, never a separate name. */
    if (!tuple_index && lx->pos < lx->length &&
        is_ident_start((unsigned char)lx->source[lx->pos])) {
        size_t suffix_start = lx->pos;
        size_t suffix_length;
        while (lx->pos < lx->length &&
               is_ident_part((unsigned char)lx->source[lx->pos])) {
            lx->pos++;
        }
        suffix_length = lx->pos - suffix_start;
        if (suffix_length == 3 &&
            memcmp(lx->source + suffix_start, "i32", 3) == 0 && !is_float) {
            token.literal_kind = FREYA_TYPE_I32;
        } else if (suffix_length == 3 &&
                   memcmp(lx->source + suffix_start, "u32", 3) == 0 &&
                   !is_float) {
            token.literal_kind = FREYA_TYPE_U32;
        } else if (suffix_length == 3 &&
                   memcmp(lx->source + suffix_start, "u64", 3) == 0 &&
                   !is_float) {
            token.literal_kind = FREYA_TYPE_U64;
        } else if (suffix_length == 3 &&
                   memcmp(lx->source + suffix_start, "f32", 3) == 0) {
            token.literal_kind = FREYA_TYPE_F32;
            is_float = 1;
        } else {
            invalid_suffix = 1;
            freya_diag_add(lx->arena, lx->diags,
                           span_at(lx, suffix_start, suffix_length),
                               FREYA_DIAG_LEX_INVALID_LITERAL,
                           "invalid numeric literal suffix; use i32, "
                           "u32, u64, or f32");
        }
    }
    token.span = span_at(lx, start, lx->pos - start);
    token.text =
        freya_arena_strndup(lx->arena, lx->source + start,
                            digits_end - start);
    if (is_float) {
        token.kind = FREYA_TOK_FLOAT;
        /* A float literal rounds to the nearest value of its
           type, subnormal results included, and a magnitude
           below half the smallest subnormal rounds to zero.
           A magnitude that would round to infinity is a
           diagnostic, never a silent inf: the literal type
           is fixed by the suffix alone, so no annotation
           context can widen or narrow it after the fact.
           The f32 form converts straight from the decimal
           text with strtof; going through binary64 first
           double-rounds at the overflow and underflow
           edges. An invalid suffix already diagnosed the
           literal, so the range check does not cascade
           behind it, and the token value is poisoned to
           zero like an overflowing integer literal. */
        if (invalid_suffix) {
            token.float_value = 0.0;
        } else if (token.literal_kind == FREYA_TYPE_F32) {
            float narrowed = strtof(token.text, NULL);
            if (isinf(narrowed)) {
                freya_diag_add_ex(
                    lx->arena, lx->diags, token.span,
                    FREYA_DIAG_LEX_LITERAL_RANGE,
                    "literal out of range",
                    "write a finite f32 literal; the largest "
                    "finite f32 is 3.4028235e38, and a plain "
                    "float literal has the wider range",
                    "f32 literal is out of range");
                token.float_value = 0.0;
            } else {
                token.float_value = (double)narrowed;
            }
        } else {
            double value = strtod(token.text, NULL);
            if (isinf(value)) {
                freya_diag_add_ex(
                    lx->arena, lx->diags, token.span,
                    FREYA_DIAG_LEX_LITERAL_RANGE,
                    "literal out of range",
                    "write a finite float literal; the largest "
                    "finite float is 1.7976931348623157e308",
                    "float literal is out of range");
                token.float_value = 0.0;
            } else {
                token.float_value = value;
            }
        }
    } else {
        /* Hand-rolled on purpose: the accepted range depends on
           the literal kind (INT64_MAX + 1 is lexed for unary
           minus, u64 spans the full uint64 range), which no
           single strto* call expresses. */
        uint64_t value = 0;
        size_t i;
        int overflow = 0;
        token.kind = FREYA_TOK_INTEGER;
        for (i = start; i < digits_end; i++) {
            unsigned digit = (unsigned)(lx->source[i] - '0');
            if (value > (UINT64_MAX - digit) / 10) {
                overflow = 1;
            } else if (!overflow) {
                value = value * 10 + digit;
            }
        }
        token.uint_value = value;
        if (overflow ||
            (token.literal_kind == FREYA_TYPE_INTEGER &&
             value > (uint64_t)INT64_MAX + 1) ||
            (token.literal_kind == FREYA_TYPE_I32 &&
             value > (uint64_t)INT32_MAX + 1) ||
            (token.literal_kind == FREYA_TYPE_U32 &&
             value > (uint64_t)UINT32_MAX)) {
            freya_diag_add(lx->arena, lx->diags, token.span,
                FREYA_DIAG_LEX_LITERAL_RANGE,
                           "integer literal is too large for its type");
            value = 0;
            token.uint_value = 0;
        }
        token.integer_value = value > (uint64_t)INT64_MAX
                              ? INT64_MIN
                              : (int64_t)value;
    }
    FREYA_VEC_PUSH(lx->arena, &lx->tokens, FreyaToken, token);
}

/* Scans one string chunk. A fresh string starts at the opening
   quote; a resumed chunk starts just after the '}' that closed an
   interpolation. "{{" is a literal brace; a single '{' opens an
   interpolation and ends the chunk with INTERP_START/INTERP_MID.
   The closing quote ends it with STRING/INTERP_END. A single '}'
   inside a chunk is literal text, as before interpolation existed. */

/* Parse a \u{XXXX} escape; lx->pos is at 'u'. On success lx->pos is
   past '}' and the scalar is returned. Diagnostics name the exact
   failure; -1 is returned after a diagnostic. */
static int32_t lex_unicode_escape(Lexer *lx, size_t escape_offset) {
    uint32_t codepoint = 0;
    size_t digits = 0;
    lx->pos++; /* u */
    if (lx->pos >= lx->length || lx->source[lx->pos] != '{') {
        freya_diag_add(lx->arena, lx->diags,
                       span_at(lx, escape_offset, 2),
                           FREYA_DIAG_LEX_INVALID_ESCAPE,
                       "unicode escape must be written \\u{...}");
        return -1;
    }
    lx->pos++; /* { */
    while (lx->pos < lx->length && lx->source[lx->pos] != '}') {
        char c = lx->source[lx->pos];
        unsigned digit;
        if (c >= '0' && c <= '9') digit = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') digit = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = (unsigned)(c - 'A' + 10);
        else break;
        codepoint = codepoint * 16 + digit;
        if (codepoint > 0x10FFFF) {
            freya_diag_add(lx->arena, lx->diags,
                           span_at(lx, escape_offset,
                                   lx->pos - escape_offset),
                                       FREYA_DIAG_LEX_INVALID_ESCAPE,
                           "unicode escape is above U+10FFFF");
            while (lx->pos < lx->length && lx->source[lx->pos] != '}') {
                lx->pos++;
            }
            if (lx->pos < lx->length) lx->pos++;
            return -1;
        }
        digits++;
        lx->pos++;
    }
    if (lx->pos >= lx->length || lx->source[lx->pos] != '}' ||
        digits == 0) {
        freya_diag_add(lx->arena, lx->diags,
                       span_at(lx, escape_offset,
                               lx->pos - escape_offset),
                                   FREYA_DIAG_LEX_INVALID_ESCAPE,
                       "unicode escape must be \\u{...} with hex digits");
        return -1;
    }
    lx->pos++; /* } */
    if (!freya_utf8_is_scalar(codepoint)) {
        freya_diag_add(lx->arena, lx->diags,
                       span_at(lx, escape_offset,
                               lx->pos - escape_offset),
                                   FREYA_DIAG_LEX_INVALID_ESCAPE,
                       "unicode escape is a surrogate, not a scalar value");
        return -1;
    }
    return (int32_t)codepoint;
}

/* One escape after a backslash, shared by string and character literals.
   lx->pos is at the escape letter. Returns the codepoint, or -1
   after a diagnostic, in which case the caller inserts nothing.
   Invalid escapes are diagnostics. */
static int32_t lex_escape(Lexer *lx, size_t escape_offset) {
    char c;
    if (lx->pos >= lx->length) return -1;
    c = lx->source[lx->pos];
    switch (c) {
    case 'n': lx->pos++; return '\n';
    case 't': lx->pos++; return '\t';
    case 'r': lx->pos++; return '\r';
    case '\\': lx->pos++; return '\\';
    case '"': lx->pos++; return '"';
    case '\'': lx->pos++; return '\'';
    case '0': lx->pos++; return 0;
    case 'u': return lex_unicode_escape(lx, escape_offset);
    default:
        if (is_newline_character(c)) {
            /* Recovery consumes the whole sequence and counts the
               line, so later diagnostics stay on the right line. */
            freya_diag_add(lx->arena, lx->diags,
                           span_at(lx, escape_offset,
                                   1 + newline_length(lx, lx->pos)),
                                       FREYA_DIAG_LEX_INVALID_LITERAL,
                           "a newline cannot follow a backslash in a "
                           "string or character literal; use \\n or \\r");
            advance_newline(lx);
            return -1;
        }
        freya_diag_add(lx->arena, lx->diags,
                       span_at(lx, escape_offset, 2),
                           FREYA_DIAG_LEX_INVALID_ESCAPE,
                       "invalid escape sequence '\\%c'", c);
        lx->pos++;
        return (unsigned char)c;
    }
}

/* Character literal: 'a', '\n', '\u{1F600}'. Exactly one scalar value. */
static void lex_character(Lexer *lx) {
    size_t start = lx->pos;
    uint32_t codepoint = 0;
    FreyaToken token;
    lx->pos++; /* opening quote */
    if (lx->pos < lx->length && lx->source[lx->pos] == '\'') {
        freya_diag_add(lx->arena, lx->diags, span_at(lx, start, 2),
            FREYA_DIAG_LEX_INVALID_LITERAL,
                       "empty character literal");
        lx->pos++;
    } else if (lx->pos < lx->length && lx->source[lx->pos] == '\\') {
        size_t escape_offset = lx->pos;
        int32_t escaped;
        lx->pos++;
        escaped = lex_escape(lx, escape_offset);
        if (escaped >= 0) {
            codepoint = (uint32_t)escaped;
        }
    } else if (lx->pos < lx->length && !is_newline_character(lx->source[lx->pos])) {
        size_t step = freya_utf8_decode(lx->source + lx->pos,
                                        lx->length - lx->pos,
                                        &codepoint);
        if (step == 0) {
            freya_diag_add(lx->arena, lx->diags, span_at(lx, lx->pos, 1),
                FREYA_DIAG_LEX_SOURCE_ENCODING,
                           "invalid UTF-8 in character literal");
            lx->pos++;
        } else {
            lx->pos += step;
        }
    }
    if (lx->pos < lx->length && lx->source[lx->pos] == '\'') {
        lx->pos++;
    } else {
        freya_diag_add(lx->arena, lx->diags, span_at(lx, start, 1),
            FREYA_DIAG_LEX_INVALID_LITERAL,
                       "character literal must contain exactly one "
                       "character");
        while (lx->pos < lx->length && lx->source[lx->pos] != '\'' &&
               !is_newline_character(lx->source[lx->pos])) {
            lx->pos++;
        }
        if (lx->pos < lx->length && lx->source[lx->pos] == '\'') {
            lx->pos++;
        }
    }
    memset(&token, 0, sizeof token);
    token.kind = FREYA_TOK_CHARACTER;
    token.span = span_at(lx, start, lx->pos - start);
    token.integer_value = (int64_t)codepoint;
    token.literal_kind = FREYA_TYPE_CHARACTER;
    FREYA_VEC_PUSH(lx->arena, &lx->tokens, FreyaToken, token);
}

static void lex_string_chunk(Lexer *lx, int resume) {
    size_t start = lx->pos;
    FreyaVec bytes;
    FreyaToken token;
    FreyaTokenKind kind = resume ? FREYA_TOK_INTERP_END : FREYA_TOK_STRING;
    int closed = 0;
    freya_vec_init(&bytes, sizeof(char));
    if (!resume) {
        lx->pos++; /* opening quote */
    }
    while (lx->pos < lx->length) {
        char c = lx->source[lx->pos];
        if (c == '"') {
            lx->pos++;
            closed = 1;
            break;
        }
        if (is_newline_character(c)) {
            break;
        }
        if (c == '{') {
            if (lx->pos + 1 < lx->length &&
                lx->source[lx->pos + 1] == '{') {
                FREYA_VEC_PUSH(lx->arena, &bytes, char, '{');
                lx->pos += 2;
                continue;
            }
            if (lx->interp_count >=
                sizeof lx->interp_depths / sizeof lx->interp_depths[0]) {
                freya_diag_add(lx->arena, lx->diags,
                               span_at(lx, lx->pos, 1),
                                   FREYA_DIAG_LEX_INVALID_LITERAL,
                               "string interpolation is nested too "
                               "deeply");
                FREYA_VEC_PUSH(lx->arena, &bytes, char, '{');
                lx->pos++;
                continue;
            }
            lx->pos++; /* { */
            lx->interp_depths[lx->interp_count++] = 0;
            kind = resume ? FREYA_TOK_INTERP_MID : FREYA_TOK_INTERP_START;
            closed = 1;
            break;
        }
        if (c == '\\') {
            size_t escape_offset = lx->pos;
            int32_t codepoint;
            char encoded[4];
            size_t encoded_length;
            lx->pos++;
            if (lx->pos >= lx->length) {
                break;
            }
            codepoint = lex_escape(lx, escape_offset);
            if (codepoint >= 0) {
                encoded_length =
                    freya_utf8_encode((uint32_t)codepoint, encoded);
                freya_vec_append(lx->arena, &bytes, encoded,
                                 encoded_length);
            }
            continue;
        }
        {
            /* Plain run: copy up to the next special character in
               one append. The scan is bounded by lx->length, not
               NUL-terminated, so strcspn does not apply. */
            size_t run_start = lx->pos;
            while (lx->pos < lx->length) {
                char next = lx->source[lx->pos];
                if (next == '"' || next == '{' || next == '\\' ||
                    is_newline_character(next)) {
                    break;
                }
                lx->pos++;
            }
            freya_vec_append(lx->arena, &bytes,
                             lx->source + run_start,
                             lx->pos - run_start);
        }
    }
    if (!closed) {
        freya_diag_add(lx->arena, lx->diags, span_at(lx, start, 1),
            FREYA_DIAG_LEX_UNTERMINATED,
                       "unterminated string literal");
    } else if (kind == FREYA_TOK_STRING && bytes.count == 0) {
        /* The empty string is EMPTY STRING, never "". */
        freya_diag_add(lx->arena, lx->diags, span_at(lx, start, 2),
            FREYA_DIAG_LEX_INVALID_LITERAL,
                       "empty string literal");
    }
    memset(&token, 0, sizeof token);
    token.kind = kind;
    token.span = span_at(lx, start, lx->pos - start);
    token.text = freya_arena_intern(
        lx->arena, bytes.items == NULL ? "" : (const char *)bytes.items,
        bytes.count);
    token.text_length = bytes.count;
    FREYA_VEC_PUSH(lx->arena, &lx->tokens, FreyaToken, token);
}

typedef struct {
    const char *text;
    FreyaTokenKind kind;
} Symbol;

/* Longest first so two-character operators win. */
static const Symbol SYMBOLS[] = {
    {"...", FREYA_TOK_ELLIPSIS},
    {"**=", FREYA_TOK_POW_ASSIGN},
    {"<<=", FREYA_TOK_SHL_ASSIGN}, {">>=", FREYA_TOK_SHR_ASSIGN},
    {"..=", FREYA_TOK_DOTDOTEQ}, {"**", FREYA_TOK_STARSTAR},
    {"<<", FREYA_TOK_SHL},
    {">>", FREYA_TOK_SHR}, {"::", FREYA_TOK_COLONCOLON},
    {"=>", FREYA_TOK_FAT_ARROW}, {"++", FREYA_TOK_PLUSPLUS},
    {"--", FREYA_TOK_MINUSMINUS}, {"+=", FREYA_TOK_PLUS_ASSIGN},
    {"-=", FREYA_TOK_MINUS_ASSIGN}, {"*=", FREYA_TOK_STAR_ASSIGN},
    {"/=", FREYA_TOK_SLASH_ASSIGN}, {"%=", FREYA_TOK_PERCENT_ASSIGN},
    {"&=", FREYA_TOK_AMP_ASSIGN}, {"|=", FREYA_TOK_PIPE_ASSIGN},
    {"^=", FREYA_TOK_CARET_ASSIGN},
    {"==", FREYA_TOK_EQ},   {"!=", FREYA_TOK_NE},
    {"<=", FREYA_TOK_LE},    {">=", FREYA_TOK_GE},   {"..", FREYA_TOK_DOTDOT},
    {":", FREYA_TOK_COLON},  {",", FREYA_TOK_COMMA}, {".", FREYA_TOK_DOT},
    {"(", FREYA_TOK_LPAREN}, {")", FREYA_TOK_RPAREN},
    {"[", FREYA_TOK_LBRACKET}, {"]", FREYA_TOK_RBRACKET},
    {"{", FREYA_TOK_LBRACE}, {"}", FREYA_TOK_RBRACE},
    {"=", FREYA_TOK_ASSIGN}, {"<", FREYA_TOK_LT},    {">", FREYA_TOK_GT},
    {"+", FREYA_TOK_PLUS},   {"-", FREYA_TOK_MINUS}, {"*", FREYA_TOK_STAR},
    {"/", FREYA_TOK_SLASH},  {"%", FREYA_TOK_PERCENT},
    {"?", FREYA_TOK_QUESTION}, {"&", FREYA_TOK_AMP},
    {"|", FREYA_TOK_PIPE}, {"^", FREYA_TOK_CARET},
    {"~", FREYA_TOK_TILDE}, {"@", FREYA_TOK_AT},
    {";", FREYA_TOK_SEMICOLON},
};

/* A structured COMMENT block: the word COMMENT alone on a
   line, section lines, and END COMMENT alone on a line. The
   whole block is one token carrying its source text; the
   parser splits and validates the sections, so DESCRIPTION
   and RETURNS IMMUTABLE VALUE prose is never tokenized as code. Returns 1
   when a block was consumed. COMMENT in any other position
   stays an ordinary identifier. */
static int lex_comment_block(Lexer *lx) {
    size_t start = lx->pos;
    size_t start_line = lx->line;
    size_t i;
    size_t line_start;
    if (lx->interp_count > 0 || lx->length - start < 7 ||
        memcmp(lx->source + start, "COMMENT", 7) != 0) {
        return 0;
    }
    for (i = lx->line_start; i < start; i++) {
        if (lx->source[i] != ' ' && lx->source[i] != '\t') {
            return 0;
        }
    }
    i = start + 7;
    while (i < lx->length &&
           (lx->source[i] == ' ' || lx->source[i] == '\t')) {
        i++;
    }
    if (i < lx->length && !is_newline_character(lx->source[i])) {
        return 0;
    }
    /* Scan whole lines for the END COMMENT line. */
    line_start = i;
    while (line_start < lx->length) {
        size_t line_end = line_start;
        size_t first;
        size_t last;
        if (is_newline_character(lx->source[line_start])) {
            line_start += newline_length(lx, line_start);
            continue;
        }
        while (line_end < lx->length &&
               !is_newline_character(lx->source[line_end])) {
            line_end++;
        }
        first = line_start;
        while (first < line_end &&
               (lx->source[first] == ' ' ||
                lx->source[first] == '\t')) {
            first++;
        }
        last = line_end;
        while (last > first &&
               (lx->source[last - 1] == ' ' ||
                lx->source[last - 1] == '\t')) {
            last--;
        }
        if (last - first == 11 &&
            memcmp(lx->source + first, "END COMMENT", 11) == 0) {
            FreyaToken token;
            memset(&token, 0, sizeof token);
            token.kind = FREYA_TOK_COMMENT_BLOCK;
            token.span = freya_span_make(
                start, line_end - start, start_line,
                start - lx->line_start + 1);
            token.text = freya_arena_intern(
                lx->arena, lx->source + start, line_end - start);
            token.text_length = line_end - start;
            FREYA_VEC_PUSH(lx->arena, &lx->tokens, FreyaToken,
                           token);
            /* Advance line bookkeeping to the END COMMENT
               line; its newline stays for the main loop. */
            while (lx->pos < line_start) {
                if (is_newline_character(lx->source[lx->pos])) {
                    advance_newline(lx);
                } else {
                    lx->pos++;
                }
            }
            lx->pos = line_end;
            return 1;
        }
        line_start = line_end;
    }
    freya_diag_add(lx->arena, lx->diags,
                   freya_span_make(start, 7, start_line,
                                   start - lx->line_start + 1),
                   FREYA_DIAG_LEX_UNTERMINATED,
                   "unterminated COMMENT block");
    {
        FreyaToken token;
        memset(&token, 0, sizeof token);
        token.kind = FREYA_TOK_COMMENT_BLOCK;
        token.span = freya_span_make(start, lx->length - start,
                                     start_line,
                                     start - lx->line_start + 1);
        token.text = freya_arena_intern(
            lx->arena, lx->source + start, lx->length - start);
        token.text_length = lx->length - start;
        FREYA_VEC_PUSH(lx->arena, &lx->tokens, FreyaToken, token);
    }
    while (lx->pos < lx->length) {
        if (is_newline_character(lx->source[lx->pos])) {
            advance_newline(lx);
        } else {
            lx->pos++;
        }
    }
    return 1;
}

FreyaLexResult freya_lex(FreyaArena *arena, const char *source, size_t length,
                         FreyaDiagList *diags) {
    Lexer lx;
    FreyaLexResult result;
    size_t bad_offset = 0;
    lx.arena = arena;
    lx.source = source;
    lx.length = length;
    lx.pos = 0;
    lx.line = 1;
    lx.line_start = 0;
    /* A UTF-8 byte order mark at the start of the file is
       skipped: editors on Windows write one by default, and it
       carries no meaning in Freya source. Columns count from
       after the mark. */
    if (length >= 3 && (unsigned char)source[0] == 0xEF &&
        (unsigned char)source[1] == 0xBB &&
        (unsigned char)source[2] == 0xBF) {
        lx.pos = 3;
        lx.line_start = 3;
    }
    lx.diags = diags;
    lx.interp_count = 0;
    /* Register the source so every diagnostic for this file
       (lex, parse, check, runtime) renders with a caret span.
       The loader stamps current_file before lexing. */
    freya_diag_add_source(arena, diags, diags->current_file, source,
                          length);
    freya_vec_init(&lx.tokens, sizeof(FreyaToken));

    if (!freya_source_is_clean(source, length, &bad_offset)) {
        size_t line = 1;
        size_t line_start = 0;
        size_t i;
        for (i = 0; i < bad_offset; i++) {
            if (is_newline_character(source[i])) {
                /* CRLF is one line break, not two. */
                if (source[i] == '\r' && i + 1 < bad_offset &&
                    source[i + 1] == '\n') {
                    i++;
                }
                line++;
                line_start = i + 1;
            }
        }
        freya_diag_add(arena, diags,
                       freya_span_make(bad_offset, 1, line,
                                       bad_offset - line_start + 1),
                                           FREYA_DIAG_LEX_SOURCE_ENCODING,
                       source[bad_offset] == '\0'
                           ? "NUL byte in source"
                           : "invalid UTF-8 in source");
    }

    while (lx.pos < lx.length) {
        unsigned char c = (unsigned char)lx.source[lx.pos];
        size_t i;
        int matched = 0;
        if (c == ' ' || c == '\t') {
            lx.pos++;
            continue;
        }
        /* There is no line comment: a slash is division, so
           two slashes are two division tokens and the parser
           rejects them as a plain error. Documentation is a
           structured COMMENT block; an internal note is a
           block comment. */
        if (c == '/' && lx.pos + 1 < lx.length &&
            lx.source[lx.pos + 1] == '*') {
            /* Block comment, nested as in Rust: an inner opener
               needs its own closer, so commenting out code that
               contains a block comment works. A block comment
               containing a newline emits one newline token, so
               it terminates a statement exactly like the line
               break it spans; without a newline it is plain
               whitespace. An unterminated block comment is a
               diagnostic at its opening span. */
            size_t start = lx.pos;
            size_t start_line = lx.line;
            size_t start_line_start = lx.line_start;
            int depth = 0;
            int saw_newline = 0;
            while (lx.pos < lx.length) {
                if (lx.pos + 1 < lx.length &&
                    lx.source[lx.pos] == '/' &&
                    lx.source[lx.pos + 1] == '*') {
                    depth++;
                    lx.pos += 2;
                } else if (lx.pos + 1 < lx.length &&
                           lx.source[lx.pos] == '*' &&
                           lx.source[lx.pos + 1] == '/') {
                    depth--;
                    lx.pos += 2;
                    if (depth == 0) {
                        break;
                    }
                } else if (is_newline_character(lx.source[lx.pos])) {
                    saw_newline = 1;
                    advance_newline(&lx);
                } else {
                    lx.pos++;
                }
            }
            if (depth != 0) {
                freya_diag_add(
                    arena, diags,
                    freya_span_make(start, 2, start_line,
                                    start - start_line_start + 1),
                                        FREYA_DIAG_LEX_UNTERMINATED,
                    "unterminated block comment");
            } else if (saw_newline) {
                FreyaToken token;
                memset(&token, 0, sizeof token);
                token.kind = FREYA_TOK_NEWLINE;
                token.span = freya_span_make(start, lx.pos - start,
                                             start_line,
                                             start - start_line_start + 1);
                FREYA_VEC_PUSH(lx.arena, &lx.tokens, FreyaToken,
                               token);
            }
            continue;
        }
        if (is_newline_character((char)c)) {
            push_token(&lx, FREYA_TOK_NEWLINE, lx.pos,
                       newline_length(&lx, lx.pos));
            advance_newline(&lx);
            continue;
        }
        if (is_ident_start(c)) {
            if (lex_comment_block(&lx)) {
                continue;
            }
            lex_ident(&lx);
            continue;
        }
        if (is_digit(c)) {
            lex_number(&lx);
            continue;
        }
        if (c == '"') {
            lex_string_chunk(&lx, 0);
            continue;
        }
        if (c == '\'') {
            lex_character(&lx);
            continue;
        }
        if (lx.interp_count > 0 && c == '{') {
            lx.interp_depths[lx.interp_count - 1]++;
        }
        if (lx.interp_count > 0 && c == '}') {
            if (lx.interp_depths[lx.interp_count - 1] > 0) {
                lx.interp_depths[lx.interp_count - 1]--;
            } else {
                /* Close the interpolation and resume the string. */
                lx.interp_count--;
                lx.pos++; /* } */
                lex_string_chunk(&lx, 1);
                continue;
            }
        }
        for (i = 0; i < sizeof SYMBOLS / sizeof SYMBOLS[0]; i++) {
            size_t symbol_length = strlen(SYMBOLS[i].text);
            if (lx.pos + symbol_length <= lx.length &&
                memcmp(lx.source + lx.pos, SYMBOLS[i].text, symbol_length) ==
                    0) {
                push_token(&lx, SYMBOLS[i].kind, lx.pos, symbol_length);
                lx.pos += symbol_length;
                matched = 1;
                break;
            }
        }
        if (matched) {
            continue;
        }
        if (c == 0) {
            lx.pos++;
            continue;
        }
        if (c >= 0x80) {
            /* A valid non-ASCII codepoint starts an
               identifier run: one diagnostic for the run,
               one identifier token for the parser. An
               invalid UTF-8 byte is already covered by the
               single E0105 source diagnostic; skip it. */
            uint32_t codepoint = 0;
            if (non_ascii_at(&lx, lx.pos, &codepoint) == 0) {
                lx.pos++;
                continue;
            }
            {
                size_t start = lx.pos;
                uint32_t first_codepoint = 0;
                size_t first_offset = 0;
                size_t first_length = 0;
                FreyaToken token;
                consume_ident_run(&lx, &first_codepoint,
                                  &first_offset, &first_length);
                diag_non_ascii_run(&lx, start, first_codepoint,
                                   first_offset, first_length);
                memset(&token, 0, sizeof token);
                token.kind = FREYA_TOK_IDENT;
                token.span = span_at(&lx, start, lx.pos - start);
                token.text = freya_arena_intern(
                    lx.arena, lx.source + start, lx.pos - start);
                FREYA_VEC_PUSH(lx.arena, &lx.tokens, FreyaToken,
                               token);
            }
            continue;
        }
        if (c >= 0x20 && c < 0x7F) {
            freya_diag_add(arena, diags, span_at(&lx, lx.pos, 1),
                FREYA_DIAG_LEX_INVALID_CHARACTER,
                           "unexpected character '%c'", c);
        } else {
            freya_diag_add(arena, diags, span_at(&lx, lx.pos, 1),
                FREYA_DIAG_LEX_INVALID_CHARACTER,
                           "unexpected byte 0x%02x", c);
        }
        lx.pos++;
    }
    if (lx.interp_count > 0) {
        freya_diag_add(arena, diags, span_at(&lx, lx.pos, 0),
            FREYA_DIAG_LEX_UNTERMINATED,
                       "unterminated string interpolation");
    }
    push_token(&lx, FREYA_TOK_EOF, lx.pos, 0);
    result.tokens = lx.tokens;
    return result;
}

const char *freya_token_kind_name(FreyaTokenKind kind) {
    static const char *const NAMES[] = {
        "end of file", "newline", "identifier", "integer", "float",
        "string", "character literal", "FUNCTION", "STRUCTURE",
        "ENUMERATION", "MATCH", "IMPLEMENT", "PUBLIC", "PRIVATE",
        "IMPORT", "AS", "VARIABLE", "IF", "ELSE", "WHILE", "FOR",
        "IN", "BREAK", "CONTINUE", "RETURN", "END", "TRUE",
        "FALSE", "AND", "OR", "NOT", "TYPE", "TRAIT", "YIELD",
        "GENERATOR", "ASYNCHRONOUS", "AWAIT", "UNSAFE", "DEFER",
        "USING", "NEW", "MUTABLE", "BIND", "TO", "THEN", "ARRAY",
        "OF", "AT", "EQUAL", "GREATER", "LESS", "THAN",
        "IDENTICAL", "ANNOTATIONS", "DO", "NOTHING", "EMPTY",
        "STRING",
        "EXPORT", "CHOOSE", "WHEN", "SHARED", "COMMENT",
        "':'", "','",
        "'.'", "'..'",
        "'('", "')'", "'['", "']'", "'{'",
        "'}'", "'='", "'=='", "'!='",
        "'LESS THAN'", "'LESS THAN OR EQUAL'", "'>'", "'>='", "'+'",
        "'-'", "'*'", "'/'", "'%'", "'?'",
        "'&'", "'|'", "'^'", "'~'", "'<<'",
        "'>>'", "'**'", "'..='", "'::'",
        "'=>'", "'++'", "'--'", "'+='", "'-='",
        "'*='", "'/='", "'%='", "'&='", "'|='",
        "'^='", "'<<='", "'>>='", "'**='",
        "'...'", "'@'", "string interpolation", "string interpolation",
        "string interpolation", "';'",
    };
    if ((size_t)kind < sizeof NAMES / sizeof NAMES[0]) {
        return NAMES[kind];
    }
    return "unknown token";
}
