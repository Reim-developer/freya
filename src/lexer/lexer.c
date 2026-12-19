#include "lexer/lexer.h"

#include <errno.h>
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
    FreyaTokenKind kind;
} Keyword;

static const Keyword KEYWORDS[] = {
    {"function", FREYA_TOK_FUNCTION}, {"struct", FREYA_TOK_STRUCT},
    {"enum", FREYA_TOK_ENUM}, {"match", FREYA_TOK_MATCH},
    {"impl", FREYA_TOK_IMPL},
    {"pub", FREYA_TOK_PUB},           {"import", FREYA_TOK_IMPORT},
    {"as", FREYA_TOK_AS},
    {"let", FREYA_TOK_LET},           {"var", FREYA_TOK_VAR},
    {"if", FREYA_TOK_IF},             {"elif", FREYA_TOK_ELIF},
    {"else", FREYA_TOK_ELSE},         {"while", FREYA_TOK_WHILE},
    {"for", FREYA_TOK_FOR},           {"in", FREYA_TOK_IN},
    {"break", FREYA_TOK_BREAK},       {"continue", FREYA_TOK_CONTINUE},
    {"return", FREYA_TOK_RETURN}, {"end", FREYA_TOK_END},     {"true", FREYA_TOK_TRUE},
    {"false", FREYA_TOK_FALSE},       {"and", FREYA_TOK_AND},
    {"or", FREYA_TOK_OR},             {"not", FREYA_TOK_NOT},
    {"fn", FREYA_TOK_FN},             {"type", FREYA_TOK_TYPE},
    {"const", FREYA_TOK_CONST},       {"use", FREYA_TOK_USE},
    {"trait", FREYA_TOK_TRAIT},
};

static void lex_ident(Lexer *lx) {
    size_t start = lx->pos;
    size_t length;
    size_t i;
    FreyaToken token;
    while (lx->pos < lx->length &&
           is_ident_part((unsigned char)lx->source[lx->pos])) {
        lx->pos++;
    }
    length = lx->pos - start;
    memset(&token, 0, sizeof token);
    token.kind = FREYA_TOK_IDENT;
    token.span = span_at(lx, start, length);
    token.text = freya_arena_strndup(lx->arena, lx->source + start, length);
    for (i = 0; i < sizeof KEYWORDS / sizeof KEYWORDS[0]; i++) {
        if (strlen(KEYWORDS[i].word) == length &&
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
    token.literal_kind = is_float ? FREYA_TYPE_FLOAT : FREYA_TYPE_INT;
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
            freya_diag_add(lx->arena, lx->diags,
                           span_at(lx, suffix_start, suffix_length),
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
        token.float_value = strtod(token.text, NULL);
        if (token.literal_kind == FREYA_TYPE_F32) {
            float narrowed = (float)token.float_value;
            if (isinf(narrowed) && isfinite(token.float_value)) {
                freya_diag_add(lx->arena, lx->diags, token.span,
                               "f32 literal is out of range");
            }
            token.float_value = (double)narrowed;
        }
    } else {
        uint64_t value = 0;
        size_t i;
        int overflow = 0;
        token.kind = FREYA_TOK_INT;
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
            (token.literal_kind == FREYA_TYPE_INT &&
             value > (uint64_t)INT64_MAX + 1) ||
            (token.literal_kind == FREYA_TYPE_I32 &&
             value > (uint64_t)INT32_MAX + 1) ||
            (token.literal_kind == FREYA_TYPE_U32 &&
             value > (uint64_t)UINT32_MAX)) {
            freya_diag_add(lx->arena, lx->diags, token.span,
                           "integer literal is too large for its type");
            value = 0;
            token.uint_value = 0;
        }
        token.int_value = value > (uint64_t)INT64_MAX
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
        if (c == '\n') {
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
            char decoded;
            lx->pos++;
            if (lx->pos >= lx->length) {
                break;
            }
            switch (lx->source[lx->pos]) {
            case 'n': decoded = '\n'; break;
            case 't': decoded = '\t'; break;
            case 'r': decoded = '\r'; break;
            case '\\': decoded = '\\'; break;
            case '"': decoded = '"'; break;
            case '0': decoded = '\0'; break;
            default:
                freya_diag_add(lx->arena, lx->diags,
                               span_at(lx, escape_offset, 2),
                               "invalid escape sequence '\\%c'",
                               lx->source[lx->pos]);
                decoded = lx->source[lx->pos];
                break;
            }
            FREYA_VEC_PUSH(lx->arena, &bytes, char, decoded);
            lx->pos++;
            continue;
        }
        FREYA_VEC_PUSH(lx->arena, &bytes, char, c);
        lx->pos++;
    }
    if (!closed) {
        freya_diag_add(lx->arena, lx->diags, span_at(lx, start, 1),
                       "unterminated string literal");
    }
    memset(&token, 0, sizeof token);
    token.kind = kind;
    token.span = span_at(lx, start, lx->pos - start);
    token.text = freya_arena_strndup(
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
    {"**=", FREYA_TOK_POW_ASSIGN}, {"//=", FREYA_TOK_FLOOR_DIV_ASSIGN},
    {"<<=", FREYA_TOK_SHL_ASSIGN}, {">>=", FREYA_TOK_SHR_ASSIGN},
    {"..=", FREYA_TOK_DOTDOTEQ}, {"**", FREYA_TOK_STARSTAR},
    {"//", FREYA_TOK_SLASHSLASH}, {"<<", FREYA_TOK_SHL},
    {">>", FREYA_TOK_SHR}, {"::", FREYA_TOK_COLONCOLON},
    {"=>", FREYA_TOK_FAT_ARROW}, {"++", FREYA_TOK_PLUSPLUS},
    {"--", FREYA_TOK_MINUSMINUS}, {"+=", FREYA_TOK_PLUS_ASSIGN},
    {"-=", FREYA_TOK_MINUS_ASSIGN}, {"*=", FREYA_TOK_STAR_ASSIGN},
    {"/=", FREYA_TOK_SLASH_ASSIGN}, {"%=", FREYA_TOK_PERCENT_ASSIGN},
    {"&=", FREYA_TOK_AMP_ASSIGN}, {"|=", FREYA_TOK_PIPE_ASSIGN},
    {"^=", FREYA_TOK_CARET_ASSIGN},
    {"->", FREYA_TOK_ARROW}, {"==", FREYA_TOK_EQ},   {"!=", FREYA_TOK_NE},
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
};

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
    lx.diags = diags;
    lx.interp_count = 0;
    freya_vec_init(&lx.tokens, sizeof(FreyaToken));

    if (!freya_source_is_clean(source, length, &bad_offset)) {
        size_t line = 1;
        size_t line_start = 0;
        size_t i;
        for (i = 0; i < bad_offset; i++) {
            if (source[i] == '\n') {
                line++;
                line_start = i + 1;
            }
        }
        freya_diag_add(arena, diags,
                       freya_span_make(bad_offset, 1, line,
                                       bad_offset - line_start + 1),
                       source[bad_offset] == '\0'
                           ? "NUL byte in source"
                           : "invalid UTF-8 in source");
    }

    while (lx.pos < lx.length) {
        unsigned char c = (unsigned char)lx.source[lx.pos];
        size_t i;
        int matched = 0;
        if (c == ' ' || c == '\t' || c == '\r') {
            lx.pos++;
            continue;
        }
        if (c == '#') {
            while (lx.pos < lx.length && lx.source[lx.pos] != '\n') {
                lx.pos++;
            }
            continue;
        }
        if (c == '\n') {
            push_token(&lx, FREYA_TOK_NEWLINE, lx.pos, 1);
            lx.pos++;
            lx.line++;
            lx.line_start = lx.pos;
            continue;
        }
        if (is_ident_start(c)) {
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
        if (c >= 0x20 && c < 0x7F) {
            freya_diag_add(arena, diags, span_at(&lx, lx.pos, 1),
                           "unexpected character '%c'", c);
        } else {
            freya_diag_add(arena, diags, span_at(&lx, lx.pos, 1),
                           "unexpected byte 0x%02x", c);
        }
        lx.pos++;
    }
    if (lx.interp_count > 0) {
        freya_diag_add(arena, diags, span_at(&lx, lx.pos, 0),
                       "unterminated string interpolation");
    }
    push_token(&lx, FREYA_TOK_EOF, lx.pos, 0);
    result.tokens = lx.tokens;
    return result;
}

const char *freya_token_kind_name(FreyaTokenKind kind) {
    static const char *const NAMES[] = {
        "end of file", "newline", "identifier", "integer", "float",
        "string", "function", "struct", "enum", "match",
        "impl", "pub", "import", "as", "let",
        "var", "if", "elif", "else", "while",
        "for", "in", "break", "continue", "return",
        "end", "true", "false", "and", "or",
        "not", "fn", "type", "const", "trait", "':'", "','", "'.'", "'..'",
        "'('", "')'", "'['", "']'", "'{'",
        "'}'", "'->'", "'='", "'=='", "'!='",
        "'<'", "'<='", "'>'", "'>='", "'+'",
        "'-'", "'*'", "'/'", "'%'", "'?'",
        "'&'", "'|'", "'^'", "'~'", "'<<'",
        "'>>'", "'**'", "'//'", "'..='", "'::'",
        "'=>'", "'++'", "'--'", "'+='", "'-='",
        "'*='", "'/='", "'%='", "'&='", "'|='",
        "'^='", "'<<='", "'>>='", "'**='", "'//='",
        "'...'", "'@'", "'use'", "string interpolation", "string interpolation",
        "string interpolation",
    };
    if ((size_t)kind < sizeof NAMES / sizeof NAMES[0]) {
        return NAMES[kind];
    }
    return "unknown token";
}
