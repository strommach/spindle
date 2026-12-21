#include "utf8.h"

void utf8_decoder_init(Utf8Decoder *d) {
    if (!d) return;
    d->cp        = 0u;
    d->min_cp    = 0u;
    d->remaining = 0u;
}

Utf8Status utf8_decoder_push(Utf8Decoder *d, u8 byte, u32 *out_cp) {
    if (!d || !out_cp) return UTF8_INVALID;

    if (d->remaining == 0u) {
        if (byte < 0x80u) {
            *out_cp = (u32)byte;
            return UTF8_OK;
        }
        if ((byte & 0xE0u) == 0xC0u) {
            d->cp        = (u32)(byte & 0x1Fu);
            d->min_cp    = 0x80u;
            d->remaining = 1u;
            return UTF8_NEED_MORE;
        }
        if ((byte & 0xF0u) == 0xE0u) {
            d->cp        = (u32)(byte & 0x0Fu);
            d->min_cp    = 0x800u;
            d->remaining = 2u;
            return UTF8_NEED_MORE;
        }
        if ((byte & 0xF8u) == 0xF0u && byte <= 0xF4u) {
            d->cp        = (u32)(byte & 0x07u);
            d->min_cp    = 0x10000u;
            d->remaining = 3u;
            return UTF8_NEED_MORE;
        }
        *out_cp = UTF8_REPLACEMENT;
        return UTF8_INVALID;
    }

    /* Expecting continuation byte 10xxxxxx */
    if ((byte & 0xC0u) != 0x80u) {
        utf8_decoder_init(d);
        *out_cp = UTF8_REPLACEMENT;
        return UTF8_INVALID_REPLAY;
    }

    d->cp = (d->cp << 6u) | (u32)(byte & 0x3Fu);
    d->remaining--;
    if (d->remaining > 0u) {
        return UTF8_NEED_MORE;
    }

    u32 cp     = d->cp;
    u32 min_cp = d->min_cp;
    utf8_decoder_init(d);

    /* Reject overlong encodings, UTF-16 surrogates, and > U+10FFFF */
    if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        *out_cp = UTF8_REPLACEMENT;
        return UTF8_INVALID;
    }

    *out_cp = cp;
    return UTF8_OK;
}

usize utf8_encode(u32 cp, u8 out[4]) {
    if (!out) return 0u;
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        cp = UTF8_REPLACEMENT;
    }
    if (cp < 0x80u) {
        out[0] = (u8)cp;
        return 1u;
    }
    if (cp < 0x800u) {
        out[0] = (u8)(0xC0u | (cp >> 6u));
        out[1] = (u8)(0x80u | (cp & 0x3Fu));
        return 2u;
    }
    if (cp < 0x10000u) {
        out[0] = (u8)(0xE0u | (cp >> 12u));
        out[1] = (u8)(0x80u | ((cp >> 6u) & 0x3Fu));
        out[2] = (u8)(0x80u | (cp & 0x3Fu));
        return 3u;
    }
    out[0] = (u8)(0xF0u | (cp >> 18u));
    out[1] = (u8)(0x80u | ((cp >> 12u) & 0x3Fu));
    out[2] = (u8)(0x80u | ((cp >> 6u) & 0x3Fu));
    out[3] = (u8)(0x80u | (cp & 0x3Fu));
    return 4u;
}

typedef struct Utf8Range {
    u32 lo;
    u32 hi;
} Utf8Range;

static bool utf8__in_ranges(u32 cp, const Utf8Range *ranges, usize count) {
    usize lo = 0u;
    usize hi = count;
    while (lo < hi) {
        usize mid = lo + (hi - lo) / 2u;
        if (cp < ranges[mid].lo) {
            hi = mid;
        } else if (cp > ranges[mid].hi) {
            lo = mid + 1u;
        } else {
            return true;
        }
    }
    return false;
}

/* Sorted, non-overlapping zero-width combining & format codepoint ranges */
static const Utf8Range utf8__zero_width[] = {
    { 0x00ADu, 0x00ADu }, /* Soft hyphen */
    { 0x0300u, 0x036Fu }, /* Combining Diacritical Marks */
    { 0x0483u, 0x0489u }, /* Cyrillic combining */
    { 0x0591u, 0x05BDu }, /* Hebrew combining */
    { 0x0610u, 0x061Au }, /* Arabic combining */
    { 0x064Bu, 0x065Fu }, /* Arabic harakat */
    { 0x0670u, 0x0670u },
    { 0x0711u, 0x0711u },
    { 0x0E31u, 0x0E31u }, /* Thai combining */
    { 0x0E34u, 0x0E3Au },
    { 0x0E47u, 0x0E4Eu },
    { 0x1AB0u, 0x1AFFu }, /* Combining Diacritical Marks Extended */
    { 0x1DC0u, 0x1DFFu }, /* Combining Diacritical Marks Supplement */
    { 0x200Bu, 0x200Fu }, /* ZWSP, ZWNJ, ZWJ, LRM, RLM */
    { 0x202Au, 0x202Eu }, /* Bidi overrides */
    { 0x2060u, 0x206Fu }, /* Word joiner & invisible operators */
    { 0x20D0u, 0x20FFu }, /* Combining Diacritical Marks for Symbols */
    { 0xFE00u, 0xFE0Fu }, /* Variation Selectors */
    { 0xFE20u, 0xFE2Fu }, /* Combining Half Marks */
    { 0xFEFFu, 0xFEFFu }, /* BOM / ZWNBSP */
    { 0xE0100u, 0xE01EFu } /* Variation Selectors Supplement */
};

/* Sorted, non-overlapping East Asian Wide / Fullwidth / Emoji ranges */
static const Utf8Range utf8__wide[] = {
    { 0x1100u, 0x115Fu }, /* Hangul Jamo init */
    { 0x231Au, 0x231Bu }, /* Watch, Hourglass */
    { 0x2329u, 0x232Au }, /* Angle brackets */
    { 0x23E9u, 0x23ECu },
    { 0x23F0u, 0x23F0u },
    { 0x23F3u, 0x23F3u },
    { 0x25FDu, 0x25FEu },
    { 0x2614u, 0x2615u },
    { 0x2648u, 0x2653u },
    { 0x267Fu, 0x267Fu },
    { 0x2693u, 0x2693u },
    { 0x26A1u, 0x26A1u },
    { 0x26AAu, 0x26ABu },
    { 0x26BDu, 0x26BEu },
    { 0x26C4u, 0x26C5u },
    { 0x26CEu, 0x26CEu },
    { 0x26D4u, 0x26D4u },
    { 0x26EAu, 0x26EAu },
    { 0x26F2u, 0x26F3u },
    { 0x26F5u, 0x26F5u },
    { 0x26FAu, 0x26FAu },
    { 0x26FDu, 0x26FDu },
    { 0x2705u, 0x2705u },
    { 0x270Au, 0x270Bu },
    { 0x2728u, 0x2728u },
    { 0x274Cu, 0x274Cu },
    { 0x274Eu, 0x274Eu },
    { 0x2753u, 0x2755u },
    { 0x2757u, 0x2757u },
    { 0x2795u, 0x2797u },
    { 0x27B0u, 0x27B0u },
    { 0x27BFu, 0x27BFu },
    { 0x2B1Bu, 0x2B1Cu },
    { 0x2B50u, 0x2B50u },
    { 0x2B55u, 0x2B55u },
    { 0x2E80u, 0x303Eu }, /* CJK Radicals .. CJK Symbols */
    { 0x3041u, 0x33FFu }, /* Hiragana, Katakana, Bopomofo, CJK Compat */
    { 0x3400u, 0x4DBFu }, /* CJK Unified Ideographs Ext A */
    { 0x4E00u, 0xA4CFu }, /* CJK Unified Ideographs & Yi */
    { 0xA960u, 0xA97Cu }, /* Hangul Jamo Ext A */
    { 0xAC00u, 0xD7A3u }, /* Hangul Syllables */
    { 0xF900u, 0xFAFFu }, /* CJK Compat Ideographs */
    { 0xFE10u, 0xFE19u }, /* Vertical Forms */
    { 0xFE30u, 0xFE6Fu }, /* CJK Compat Forms & Small Form Variants */
    { 0xFF00u, 0xFF60u }, /* Fullwidth Forms */
    { 0xFFE0u, 0xFFE6u }, /* Fullwidth Signs */
    { 0x1F004u, 0x1F004u },
    { 0x1F0CFu, 0x1F0CFu },
    { 0x1F18Eu, 0x1F18Eu },
    { 0x1F191u, 0x1F19Au },
    { 0x1F200u, 0x1F2FFu },
    { 0x1F300u, 0x1F64Fu }, /* Misc Symbols & Pictographs, Emoticons */
    { 0x1F680u, 0x1F6FFu }, /* Transport & Map */
    { 0x1F7E0u, 0x1F7EBu },
    { 0x1F900u, 0x1FAFFu }, /* Supplemental Symbols & Extended-A */
    { 0x20000u, 0x2FFFDu }, /* SIP CJK */
    { 0x30000u, 0x3FFFDu }  /* TIP CJK */
};

i32 utf8_wcwidth(u32 cp) {
    if (cp == 0u) return 0;
    if (cp < 0x20u || (cp >= 0x7Fu && cp < 0xA0u)) return -1;
    if (cp < 0x7Fu) return 1;
    if (utf8__in_ranges(cp, utf8__zero_width, OS_ARRAY_COUNT(utf8__zero_width))) {
        return 0;
    }
    if (utf8__in_ranges(cp, utf8__wide, OS_ARRAY_COUNT(utf8__wide))) {
        return 2;
    }
    return 1;
}
