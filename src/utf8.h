/*
 * utf8.h - Streaming UTF-8 decoder, encoder, and compact wcwidth lookup.
 */
#ifndef SPINDLE_UTF8_H
#define SPINDLE_UTF8_H

#include "machina/base.h"

#define UTF8_REPLACEMENT 0xFFFDu

typedef enum Utf8Status {
    UTF8_NEED_MORE      = 0, /* Multi-byte sequence in progress               */
    UTF8_OK             = 1, /* Valid codepoint emitted in *out_cp            */
    UTF8_INVALID        = 2, /* Invalid byte consumed, U+FFFD emitted         */
    UTF8_INVALID_REPLAY = 3  /* Truncated sequence aborted; emit U+FFFD and   */
                             /* re-feed current byte to the caller/decoder    */
} Utf8Status;

typedef struct Utf8Decoder {
    u32 cp;
    u32 min_cp;
    u8  remaining;
} Utf8Decoder;

void       utf8_decoder_init(Utf8Decoder *d);
Utf8Status utf8_decoder_push(Utf8Decoder *d, u8 byte, u32 *out_cp);

/* Encodes cp into out[0..3]; returns byte length (1..4). Invalid -> U+FFFD. */
usize utf8_encode(u32 cp, u8 out[4]);

/* Terminal display column width: -1 control, 0 combining/ZW, 1 normal, 2 wide. */
i32   utf8_wcwidth(u32 cp);

#endif /* SPINDLE_UTF8_H */
