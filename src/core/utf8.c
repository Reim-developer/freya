#include <stdint.h>
#include <string.h>

#include "core/utf8.h"

#include "core/alloc.h"
#include "utf8proc.h"

/* Portable UTF-8 codepoint count. A codepoint starts at every
   byte whose top two bits are not 10, so counting is length minus
   continuation bytes; the word-at-a-time loop finds continuation
   bytes with the classic zero-byte test applied to
   (word & 0xc0..) ^ 0x80... This is the fallback on platforms
   without an assembly kernel and the differential reference for
   the kernels in src/core/asm/. */
size_t freya_utf8_count_fallback(const char *data, size_t length) {
    size_t at = 0;
    size_t count = 0;
    while (at + 8 <= length) {
        uint64_t word;
        uint64_t marked;
        uint64_t zero;
        memcpy(&word, data + at, 8);
        marked = (word & UINT64_C(0xC0C0C0C0C0C0C0C0)) ^
                 UINT64_C(0x8080808080808080);
        /* 0x80 in each byte lane that was a continuation byte. */
        zero = (marked - UINT64_C(0x0101010101010101)) & ~marked &
               UINT64_C(0x8080808080808080);
        /* Horizontal sum of the lane markers. */
        zero = (zero >> 7) & UINT64_C(0x0101010101010101);
        count += 8 - (size_t)((zero * UINT64_C(0x0101010101010101)) >>
                              56);
        at += 8;
    }
    while (at < length) {
        if (((unsigned char)data[at] & 0xC0) != 0x80) {
            count++;
        }
        at++;
    }
    return count;
}

int freya_utf8_is_ascii_fallback(const char *data,
                                 size_t length) {
    size_t at = 0;
    while (at + 8 <= length) {
        uint64_t word;
        memcpy(&word, data + at, sizeof word);
        if ((word & UINT64_C(0x8080808080808080)) != 0) {
            return 0;
        }
        at += 8;
    }
    while (at < length) {
        if ((unsigned char)data[at] >= 0x80) {
            return 0;
        }
        at++;
    }
    return 1;
}

size_t freya_utf8_invalid_offset(const char *data, size_t length) {
    size_t at = 0;
    /* ASCII fast path: OR whole words; a word with no high bit
       set is eight valid one-byte encodings. The first word with
       a high bit falls into the exact decoder below, starting at
       that word, so the reported offset is unchanged. */
    while (at + 8 <= length) {
        uint64_t word;
        memcpy(&word, data + at, sizeof word);
        if ((word & UINT64_C(0x8080808080808080)) != 0) {
            break;
        }
        at += 8;
    }
    while (at < length) {
        uint32_t codepoint;
        size_t step =
            freya_utf8_decode(data + at, length - at, &codepoint);
        if (step == 0) {
            return at;
        }
        at += step;
    }
    return (size_t)-1;
}

/* Portable codepoint offset: count start bytes a word at a
   time until the word that crosses the index, then walk bytes.
   A start byte is any byte whose top two bits are not 10. */
size_t freya_utf8_offset_fallback(const char *data, size_t length,
                                  size_t index) {
    size_t at = 0;
    size_t seen = 0;
    while (at + 8 <= length && seen < index) {
        uint64_t word;
        uint64_t marked;
        uint64_t zero;
        size_t starts;
        memcpy(&word, data + at, sizeof word);
        marked = (word & UINT64_C(0xC0C0C0C0C0C0C0C0)) ^
                 UINT64_C(0x8080808080808080);
        zero = (marked - UINT64_C(0x0101010101010101)) & ~marked &
               UINT64_C(0x8080808080808080);
        zero = (zero >> 7) & UINT64_C(0x0101010101010101);
        starts = 8 - (size_t)((zero * UINT64_C(0x0101010101010101)) >>
                              56);
        if (seen + starts > index) {
            break;
        }
        seen += starts;
        at += 8;
    }
    while (at < length) {
        if (((unsigned char)data[at] & 0xC0) != 0x80) {
            if (seen == index) {
                return at;
            }
            seen++;
        }
        at++;
    }
    return seen == index ? length : (size_t)-1;
}

#ifndef FREYA_ASM_KERNELS
int freya_utf8_is_ascii(const char *data, size_t length) {
    return freya_utf8_is_ascii_fallback(data, length);
}

size_t freya_utf8_count(const char *data, size_t length) {
    return freya_utf8_count_fallback(data, length);
}

size_t freya_utf8_offset(const char *data, size_t length,
                         size_t index) {
    return freya_utf8_offset_fallback(data, length, index);
}
#endif

int freya_utf8_is_space(uint32_t codepoint) {
    utf8proc_category_t category;
    if (codepoint >= 0x09 && codepoint <= 0x0D) return 1;
    if (codepoint == 0x85) return 1;
    category = utf8proc_category((utf8proc_int32_t)codepoint);
    return category == UTF8PROC_CATEGORY_ZS ||
           category == UTF8PROC_CATEGORY_ZL ||
           category == UTF8PROC_CATEGORY_ZP;
}

int freya_utf8_char_width(uint32_t codepoint) {
    return utf8proc_charwidth((utf8proc_int32_t)codepoint);
}

/* Full case mappings that differ from the simple one-to-one
   mapping: the unconditional entries of Unicode 18.0.0
   SpecialCasing.txt whose full mapping is not the simple
   mapping utf8proc_toupper/utf8proc_tolower returns. Every
   other codepoint's full mapping is its simple mapping.
   Sorted by codepoint for binary search. Regenerate from
   SpecialCasing.txt when utf8proc's Unicode version moves;
   do not edit by hand. */
typedef struct {
    uint32_t codepoint;
    uint32_t mapped[3];
    uint8_t count;
} CaseSpecial;

static const CaseSpecial case_special_upper[] = {
    {0x00DF, {0x0053, 0x0053, 0x0000}, 2},
    {0x0149, {0x02BC, 0x004E, 0x0000}, 2},
    {0x01F0, {0x004A, 0x030C, 0x0000}, 2},
    {0x0390, {0x0399, 0x0308, 0x0301}, 3},
    {0x03B0, {0x03A5, 0x0308, 0x0301}, 3},
    {0x0587, {0x0535, 0x0552, 0x0000}, 2},
    {0x1E96, {0x0048, 0x0331, 0x0000}, 2},
    {0x1E97, {0x0054, 0x0308, 0x0000}, 2},
    {0x1E98, {0x0057, 0x030A, 0x0000}, 2},
    {0x1E99, {0x0059, 0x030A, 0x0000}, 2},
    {0x1E9A, {0x0041, 0x02BE, 0x0000}, 2},
    {0x1F50, {0x03A5, 0x0313, 0x0000}, 2},
    {0x1F52, {0x03A5, 0x0313, 0x0300}, 3},
    {0x1F54, {0x03A5, 0x0313, 0x0301}, 3},
    {0x1F56, {0x03A5, 0x0313, 0x0342}, 3},
    {0x1F80, {0x1F08, 0x0399, 0x0000}, 2},
    {0x1F81, {0x1F09, 0x0399, 0x0000}, 2},
    {0x1F82, {0x1F0A, 0x0399, 0x0000}, 2},
    {0x1F83, {0x1F0B, 0x0399, 0x0000}, 2},
    {0x1F84, {0x1F0C, 0x0399, 0x0000}, 2},
    {0x1F85, {0x1F0D, 0x0399, 0x0000}, 2},
    {0x1F86, {0x1F0E, 0x0399, 0x0000}, 2},
    {0x1F87, {0x1F0F, 0x0399, 0x0000}, 2},
    {0x1F88, {0x1F08, 0x0399, 0x0000}, 2},
    {0x1F89, {0x1F09, 0x0399, 0x0000}, 2},
    {0x1F8A, {0x1F0A, 0x0399, 0x0000}, 2},
    {0x1F8B, {0x1F0B, 0x0399, 0x0000}, 2},
    {0x1F8C, {0x1F0C, 0x0399, 0x0000}, 2},
    {0x1F8D, {0x1F0D, 0x0399, 0x0000}, 2},
    {0x1F8E, {0x1F0E, 0x0399, 0x0000}, 2},
    {0x1F8F, {0x1F0F, 0x0399, 0x0000}, 2},
    {0x1F90, {0x1F28, 0x0399, 0x0000}, 2},
    {0x1F91, {0x1F29, 0x0399, 0x0000}, 2},
    {0x1F92, {0x1F2A, 0x0399, 0x0000}, 2},
    {0x1F93, {0x1F2B, 0x0399, 0x0000}, 2},
    {0x1F94, {0x1F2C, 0x0399, 0x0000}, 2},
    {0x1F95, {0x1F2D, 0x0399, 0x0000}, 2},
    {0x1F96, {0x1F2E, 0x0399, 0x0000}, 2},
    {0x1F97, {0x1F2F, 0x0399, 0x0000}, 2},
    {0x1F98, {0x1F28, 0x0399, 0x0000}, 2},
    {0x1F99, {0x1F29, 0x0399, 0x0000}, 2},
    {0x1F9A, {0x1F2A, 0x0399, 0x0000}, 2},
    {0x1F9B, {0x1F2B, 0x0399, 0x0000}, 2},
    {0x1F9C, {0x1F2C, 0x0399, 0x0000}, 2},
    {0x1F9D, {0x1F2D, 0x0399, 0x0000}, 2},
    {0x1F9E, {0x1F2E, 0x0399, 0x0000}, 2},
    {0x1F9F, {0x1F2F, 0x0399, 0x0000}, 2},
    {0x1FA0, {0x1F68, 0x0399, 0x0000}, 2},
    {0x1FA1, {0x1F69, 0x0399, 0x0000}, 2},
    {0x1FA2, {0x1F6A, 0x0399, 0x0000}, 2},
    {0x1FA3, {0x1F6B, 0x0399, 0x0000}, 2},
    {0x1FA4, {0x1F6C, 0x0399, 0x0000}, 2},
    {0x1FA5, {0x1F6D, 0x0399, 0x0000}, 2},
    {0x1FA6, {0x1F6E, 0x0399, 0x0000}, 2},
    {0x1FA7, {0x1F6F, 0x0399, 0x0000}, 2},
    {0x1FA8, {0x1F68, 0x0399, 0x0000}, 2},
    {0x1FA9, {0x1F69, 0x0399, 0x0000}, 2},
    {0x1FAA, {0x1F6A, 0x0399, 0x0000}, 2},
    {0x1FAB, {0x1F6B, 0x0399, 0x0000}, 2},
    {0x1FAC, {0x1F6C, 0x0399, 0x0000}, 2},
    {0x1FAD, {0x1F6D, 0x0399, 0x0000}, 2},
    {0x1FAE, {0x1F6E, 0x0399, 0x0000}, 2},
    {0x1FAF, {0x1F6F, 0x0399, 0x0000}, 2},
    {0x1FB2, {0x1FBA, 0x0399, 0x0000}, 2},
    {0x1FB3, {0x0391, 0x0399, 0x0000}, 2},
    {0x1FB4, {0x0386, 0x0399, 0x0000}, 2},
    {0x1FB6, {0x0391, 0x0342, 0x0000}, 2},
    {0x1FB7, {0x0391, 0x0342, 0x0399}, 3},
    {0x1FBC, {0x0391, 0x0399, 0x0000}, 2},
    {0x1FC2, {0x1FCA, 0x0399, 0x0000}, 2},
    {0x1FC3, {0x0397, 0x0399, 0x0000}, 2},
    {0x1FC4, {0x0389, 0x0399, 0x0000}, 2},
    {0x1FC6, {0x0397, 0x0342, 0x0000}, 2},
    {0x1FC7, {0x0397, 0x0342, 0x0399}, 3},
    {0x1FCC, {0x0397, 0x0399, 0x0000}, 2},
    {0x1FD2, {0x0399, 0x0308, 0x0300}, 3},
    {0x1FD3, {0x0399, 0x0308, 0x0301}, 3},
    {0x1FD6, {0x0399, 0x0342, 0x0000}, 2},
    {0x1FD7, {0x0399, 0x0308, 0x0342}, 3},
    {0x1FE2, {0x03A5, 0x0308, 0x0300}, 3},
    {0x1FE3, {0x03A5, 0x0308, 0x0301}, 3},
    {0x1FE4, {0x03A1, 0x0313, 0x0000}, 2},
    {0x1FE6, {0x03A5, 0x0342, 0x0000}, 2},
    {0x1FE7, {0x03A5, 0x0308, 0x0342}, 3},
    {0x1FF2, {0x1FFA, 0x0399, 0x0000}, 2},
    {0x1FF3, {0x03A9, 0x0399, 0x0000}, 2},
    {0x1FF4, {0x038F, 0x0399, 0x0000}, 2},
    {0x1FF6, {0x03A9, 0x0342, 0x0000}, 2},
    {0x1FF7, {0x03A9, 0x0342, 0x0399}, 3},
    {0x1FFC, {0x03A9, 0x0399, 0x0000}, 2},
    {0xFB00, {0x0046, 0x0046, 0x0000}, 2},
    {0xFB01, {0x0046, 0x0049, 0x0000}, 2},
    {0xFB02, {0x0046, 0x004C, 0x0000}, 2},
    {0xFB03, {0x0046, 0x0046, 0x0049}, 3},
    {0xFB04, {0x0046, 0x0046, 0x004C}, 3},
    {0xFB05, {0x0053, 0x0054, 0x0000}, 2},
    {0xFB06, {0x0053, 0x0054, 0x0000}, 2},
    {0xFB13, {0x0544, 0x0546, 0x0000}, 2},
    {0xFB14, {0x0544, 0x0535, 0x0000}, 2},
    {0xFB15, {0x0544, 0x053B, 0x0000}, 2},
    {0xFB16, {0x054E, 0x0546, 0x0000}, 2},
    {0xFB17, {0x0544, 0x053D, 0x0000}, 2},
    {0x1DF95, {0x0053, 0x0053, 0x0000}, 2},
};

static const CaseSpecial case_special_lower[] = {
    {0x0130, {0x0069, 0x0307, 0x0000}, 2},
};

static const CaseSpecial *case_special_find(
    const CaseSpecial *table, size_t count, uint32_t codepoint) {
    size_t low = 0;
    size_t high = count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (table[mid].codepoint < codepoint) {
            low = mid + 1;
        } else if (table[mid].codepoint > codepoint) {
            high = mid;
        } else {
            return &table[mid];
        }
    }
    return NULL;
}

/* The Final_Sigma context (Unicode Default Case Conversion):
   U+03A3 lowercases to U+03C2 when preceded by a cased
   character (ignoring case-ignorable characters) and not
   followed by one (again ignoring case-ignorable characters),
   and to U+03C3 otherwise. The context is the original
   string, never the mapped output. */
static int case_is_ignorable(uint32_t codepoint) {
    utf8proc_category_t category =
        utf8proc_category((utf8proc_int32_t)codepoint);
    if (category == UTF8PROC_CATEGORY_MN ||
        category == UTF8PROC_CATEGORY_ME ||
        category == UTF8PROC_CATEGORY_CF ||
        category == UTF8PROC_CATEGORY_LM ||
        category == UTF8PROC_CATEGORY_SK) {
        return 1;
    }
    /* The punctuation members of Case_Ignorable, which the
       categories above do not cover (Word_Break MidLetter,
       MidNumLetQ, and Single_Quote). */
    switch (codepoint) {
    case 0x0027:
    case 0x002E:
    case 0x003A:
    case 0x00B7:
    case 0x0387:
    case 0x055F:
    case 0x05F4:
    case 0x2018:
    case 0x2019:
    case 0x2024:
    case 0x2027:
    case 0xFE13:
    case 0xFE52:
    case 0xFE55:
    case 0xFF07:
    case 0xFF0E:
    case 0xFF1A:
        return 1;
    default:
        return 0;
    }
}

static int case_is_cased(uint32_t codepoint) {
    return utf8proc_islower((utf8proc_int32_t)codepoint) ||
           utf8proc_isupper((utf8proc_int32_t)codepoint) ||
           utf8proc_category((utf8proc_int32_t)codepoint) ==
               UTF8PROC_CATEGORY_LT;
}

/* Decode the codepoint ending at data[0..end), for the
   backwards Final_Sigma scan. Returns its start offset, or
   end when the trailing bytes are not one valid encoding. */
static size_t case_decode_before(const char *data, size_t end,
                                 uint32_t *codepoint_out) {
    size_t start = end - 1;
    size_t step;
    while (start > 0 && ((unsigned char)data[start] & 0xC0) == 0x80 &&
           end - start < 4) {
        start--;
    }
    step = freya_utf8_decode(data + start, end - start,
                             codepoint_out);
    if (step == 0 || start + step != end) return end;
    return start;
}

static int case_sigma_is_final(const char *data, size_t length,
                               size_t at, size_t step) {
    size_t end = at;
    size_t scan = at + step;
    int preceded = 0;
    while (end > 0) {
        uint32_t codepoint = 0;
        size_t start = case_decode_before(data, end, &codepoint);
        if (start == end) break;
        if (!case_is_ignorable(codepoint)) {
            preceded = case_is_cased(codepoint);
            break;
        }
        end = start;
    }
    if (!preceded) return 0;
    while (scan < length) {
        uint32_t codepoint = 0;
        size_t next =
            freya_utf8_decode(data + scan, length - scan,
                              &codepoint);
        if (next == 0) break;
        if (!case_is_ignorable(codepoint)) {
            return !case_is_cased(codepoint);
        }
        scan += next;
    }
    return 1;
}

static char *case_grow(char *out, size_t *capacity,
                       size_t needed) {
    while (needed > *capacity) {
        if (*capacity > SIZE_MAX / 2) freya_oom();
        *capacity *= 2;
    }
    return (char *)freya_xrealloc(out, *capacity);
}

char *freya_utf8_case_map(const char *data, size_t length,
                          int upper, size_t *length_out) {
    size_t capacity = length + 16;
    size_t written = 0;
    size_t at = 0;
    char *out = (char *)freya_xmalloc(capacity);
    while (at < length) {
        uint32_t codepoint = 0;
        size_t step =
            freya_utf8_decode(data + at, length - at, &codepoint);
        uint32_t mapped[3];
        size_t mapped_count;
        size_t i;
        if (step == 0) {
            /* Invalid byte: copied verbatim (see utf8.h). */
            if (written + 1 > capacity) {
                out = case_grow(out, &capacity, written + 1);
            }
            out[written++] = data[at++];
            continue;
        }
        if (!upper && codepoint == 0x03A3 &&
            case_sigma_is_final(data, length, at, step)) {
            mapped[0] = 0x03C2;
            mapped_count = 1;
        } else {
            const CaseSpecial *special =
                upper ? case_special_find(
                            case_special_upper,
                            sizeof case_special_upper /
                                sizeof case_special_upper[0],
                            codepoint)
                      : case_special_find(
                            case_special_lower,
                            sizeof case_special_lower /
                                sizeof case_special_lower[0],
                            codepoint);
            if (special != NULL) {
                mapped[0] = special->mapped[0];
                mapped[1] = special->mapped[1];
                mapped[2] = special->mapped[2];
                mapped_count = special->count;
            } else {
                mapped[0] = (uint32_t)(upper
                    ? utf8proc_toupper((utf8proc_int32_t)codepoint)
                    : utf8proc_tolower(
                          (utf8proc_int32_t)codepoint));
                mapped_count = 1;
            }
        }
        if (written + mapped_count * 4 > capacity) {
            out = case_grow(out, &capacity,
                            written + mapped_count * 4);
        }
        for (i = 0; i < mapped_count; i++) {
            written += freya_utf8_encode(mapped[i], out + written);
        }
        at += step;
    }
    *length_out = written;
    return out;
}
