/* The fs::glob matcher, split from vm_std.c: a bitset NFA
   simulation with no backtracking, so a hostile pattern
   cannot make a directory scan quadratic. */

#include "core/utf8.h"
#include "vm/internal.h"

#include <stdint.h>
#include <stdlib.h>

/* Glob matching for fs::glob: "*" matches any run of
   characters and "?" exactly one, over Unicode scalar
   values. The matcher is a bitset NFA simulation: the
   state is the set of pattern positions reachable after
   each text character, advanced one word at a time, so
   the cost is O(text * pattern / 64) with no backtracking.
   The previous Freya implementation retried a literal
   segment after a star at every text offset, which is
   quadratic for a pattern like "*aaaa...b" over a name of
   nothing but "a", and paid interpreter cost per step.

   Two bounds keep a hostile pattern from dominating a
   directory scan. Star runs collapse to one star, and a
   pattern with more non-star characters than the name has
   characters cannot match, so decoding stops as soon as
   that count is exceeded: per name the scan is
   O(name length), never O(pattern length), once the
   caller has collapsed star runs (std/fs.frey does, once
   per glob call). */
static size_t glob_decode(const char *data, size_t length,
                          size_t at, uint32_t *codepoint) {
    size_t step = freya_utf8_decode(data + at, length - at,
                                     codepoint);
    if (step == 0) {
        /* Strings are valid UTF-8 by construction; a name
           that somehow is not matches byte by byte rather
           than failing the whole glob. */
        *codepoint = (unsigned char)data[at];
        return 1;
    }
    return step;
}

static void glob_closure(uint64_t *state, const uint64_t *star_mask,
                         size_t words) {
    size_t w = words;
    while (w > 0) {
        uint64_t stars;
        w--;
        stars = state[w] & star_mask[w];
        state[w] |= stars << 1;
        if (w + 1 < words && stars != 0) {
            state[w + 1] |= stars >> 63;
        }
    }
}

static size_t glob_literal_slot(const uint32_t *keys,
                                size_t capacity, uint32_t cp) {
    uint32_t hash = cp + UINT32_C(0x9E3779B9);
    size_t at;
    hash ^= hash >> 16;
    hash *= UINT32_C(0x85EBCA6B);
    hash ^= hash >> 13;
    at = hash & (capacity - 1);
    while (keys[at] != 0 && keys[at] != cp + 1) {
        at = (at + 1) & (capacity - 1);
    }
    return at;
}

int freya_vm_glob_match(const char *pattern, size_t pattern_length,
                         const char *text, size_t text_length) {
    uint32_t *text_cps = NULL;
    uint32_t *tokens = NULL;
    uint32_t *literal_keys = NULL;
    size_t *literal_index = NULL;
    uint64_t *star_mask = NULL;
    uint64_t *question_mask = NULL;
    uint64_t *literal_masks = NULL;
    uint64_t *state = NULL;
    uint64_t *next = NULL;
    size_t text_count = 0;
    size_t token_count = 0;
    size_t non_star = 0;
    size_t at = 0;
    size_t words;
    size_t literal_capacity = 16;
    size_t literal_count = 0;
    size_t i;
    int result = 0;

    text_cps = (uint32_t *)malloc(
        (text_length == 0 ? 1 : text_length) * sizeof *text_cps);
    if (text_cps == NULL) {
        return 0;
    }
    while (at < text_length) {
        at += glob_decode(text, text_length, at,
                          &text_cps[text_count++]);
    }
    tokens = (uint32_t *)malloc((2 * text_count + 2) *
                                 sizeof *tokens);
    if (tokens == NULL) {
        goto done;
    }
    at = 0;
    while (at < pattern_length) {
        uint32_t cp;
        at += glob_decode(pattern, pattern_length, at, &cp);
        if (cp == '*') {
            if (token_count > 0 &&
                tokens[token_count - 1] == '*') {
                continue;
            }
        } else {
            non_star++;
            if (non_star > text_count) {
                goto done;
            }
        }
        tokens[token_count++] = cp;
    }
    if (token_count == 0) {
        result = text_count == 0;
        goto done;
    }
    words = (token_count + 64) / 64;
    while (literal_capacity < (token_count + 1) * 2) {
        literal_capacity *= 2;
    }
    literal_keys = (uint32_t *)calloc(literal_capacity,
                                      sizeof *literal_keys);
    literal_index = (size_t *)calloc(literal_capacity,
                                     sizeof *literal_index);
    star_mask = (uint64_t *)calloc(words, sizeof *star_mask);
    question_mask =
        (uint64_t *)calloc(words, sizeof *question_mask);
    state = (uint64_t *)calloc(words, sizeof *state);
    next = (uint64_t *)calloc(words, sizeof *next);
    if (literal_keys == NULL || literal_index == NULL ||
        star_mask == NULL || question_mask == NULL ||
        state == NULL || next == NULL) {
        goto done;
    }
    for (i = 0; i < token_count; i++) {
        if (tokens[i] == '*') {
            star_mask[i / 64] |= UINT64_C(1) << (i % 64);
        } else if (tokens[i] == '?') {
            question_mask[i / 64] |= UINT64_C(1) << (i % 64);
        } else {
            size_t slot = glob_literal_slot(literal_keys,
                                            literal_capacity,
                                            tokens[i]);
            if (literal_keys[slot] == 0) {
                literal_keys[slot] = tokens[i] + 1;
                literal_index[slot] = literal_count++;
            }
        }
    }
    literal_masks = (uint64_t *)calloc(
        (literal_count == 0 ? 1 : literal_count) * words,
        sizeof *literal_masks);
    if (literal_masks == NULL) {
        goto done;
    }
    for (i = 0; i < token_count; i++) {
        if (tokens[i] != '*' && tokens[i] != '?') {
            size_t slot = glob_literal_slot(literal_keys,
                                            literal_capacity,
                                            tokens[i]);
            literal_masks[literal_index[slot] * words + i / 64] |=
                UINT64_C(1) << (i % 64);
        }
    }
    state[0] = 1;
    glob_closure(state, star_mask, words);
    for (i = 0; i < text_count; i++) {
        const uint64_t *literal = NULL;
        uint64_t carry = 0;
        size_t w;
        int any = 0;
        if (literal_count > 0) {
            size_t slot = glob_literal_slot(literal_keys,
                                            literal_capacity,
                                            text_cps[i]);
            if (literal_keys[slot] != 0) {
                literal =
                    literal_masks + literal_index[slot] * words;
            }
        }
        for (w = 0; w < words; w++) {
            uint64_t matching = state[w] &
                (question_mask[w] |
                 (literal == NULL ? 0 : literal[w]));
            next[w] = (matching << 1) | carry |
                      (state[w] & star_mask[w]);
            carry = matching >> 63;
        }
        glob_closure(next, star_mask, words);
        for (w = 0; w < words; w++) {
            state[w] = next[w];
            if (state[w] != 0) {
                any = 1;
            }
        }
        if (!any) {
            goto done;
        }
    }
    result = (state[token_count / 64] >>
              (token_count % 64)) & 1;
done:
    free(text_cps);
    free(tokens);
    free(literal_keys);
    free(literal_index);
    free(star_mask);
    free(question_mask);
    free(literal_masks);
    free(state);
    free(next);
    return result;
}
