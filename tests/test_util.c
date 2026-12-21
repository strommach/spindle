#include "test.h"
#include "machina/base.h"
#include "util_buf.h"
#include "util_ring.h"
#include "utf8.h"

TEST(bytebuf_basic_and_writer) {
    ByteBuf b;
    bytebuf_init(&b, heap_allocator());

    ASSERT_TRUE(bytebuf_push_cstr(&b, "hello"));
    ASSERT_TRUE(bytebuf_push_byte(&b, ' '));
    ASSERT_TRUE(bytebuf_push_fmt(&b, "world %d", 42));

    Writer w = bytebuf_writer(&b);
    ASSERT_EQ(1, writer_write_all(w, "!", 1));

    Str8 s = bytebuf_str(&b);
    ASSERT_TRUE(str8_eq(s, str8_lit("hello world 42!")));

    /* Test > 512 byte format growth path */
    char big[700];
    memset(big, 'x', sizeof(big) - 1u);
    big[sizeof(big) - 1u] = '\0';
    bytebuf_clear(&b);
    ASSERT_TRUE(bytebuf_push_fmt(&b, "[%s]", big));
    ASSERT_EQ(701, b.len);
    ASSERT_EQ('[', b.data[0]);
    ASSERT_EQ(']', b.data[700]);

    bytebuf_free(&b);
}

TEST(bytebuf_arena_backed) {
    Arena a = arena_create(OS_KB(64), OS_KB(16));
    ByteBuf b;
    bytebuf_init(&b, arena_allocator(&a));

    for (int i = 0; i < 200; ++i) {
        ASSERT_TRUE(bytebuf_push_fmt(&b, "%d,", i));
    }
    ASSERT_TRUE(b.len > 600u);
    arena_destroy(&a);
}

TEST(ringbuf_wraparound_and_peek) {
    RingBuf r;
    ASSERT_TRUE(ringbuf_init(&r, heap_allocator(), 16u));
    ASSERT_EQ(16, r.cap);
    ASSERT_TRUE(ringbuf_is_empty(&r));

    const char *msg1 = "0123456789AB"; /* 12 bytes */
    ASSERT_EQ(12, ringbuf_write(&r, msg1, 12u));
    ASSERT_EQ(12, ringbuf_len(&r));
    ASSERT_EQ(4, ringbuf_avail(&r));

    char out[16];
    ASSERT_EQ(8, ringbuf_read(&r, out, 8u));
    ASSERT_MEM_EQ("01234567", out, 8u);
    ASSERT_EQ(4, ringbuf_len(&r));

    /* Wrap around write: 10 bytes (4 bytes left at tail, 6 wrap to front) */
    const char *msg2 = "abcdefghij";
    ASSERT_EQ(10, ringbuf_write(&r, msg2, 10u));
    ASSERT_EQ(14, ringbuf_len(&r));

    /* Zero-copy contiguous peek reads up to buffer end */
    Str8 p = ringbuf_peek_contig(&r);
    ASSERT_EQ(8, p.len); /* "89ABabcd" */
    ASSERT_MEM_EQ("89ABabcd", p.data, 8u);
    ringbuf_consume(&r, p.len);

    p = ringbuf_peek_contig(&r);
    ASSERT_EQ(6, p.len); /* "efghij" */
    ASSERT_MEM_EQ("efghij", p.data, 6u);
    ringbuf_consume(&r, p.len);
    ASSERT_TRUE(ringbuf_is_empty(&r));

    ringbuf_free(&r);
}

TEST(utf8_decode_encode_and_invalid) {
    Utf8Decoder d;
    utf8_decoder_init(&d);

    /* ASCII */
    u32 cp = 0;
    ASSERT_EQ(UTF8_OK, utf8_decoder_push(&d, 'A', &cp));
    ASSERT_EQ('A', cp);

    /* 2-byte: U+00E9 ('é' = C3 A9) */
    ASSERT_EQ(UTF8_NEED_MORE, utf8_decoder_push(&d, 0xC3u, &cp));
    ASSERT_EQ(UTF8_OK, utf8_decoder_push(&d, 0xA9u, &cp));
    ASSERT_EQ(0x00E9u, cp);

    /* 3-byte: U+2502 ('│' = E2 94 82) */
    ASSERT_EQ(UTF8_NEED_MORE, utf8_decoder_push(&d, 0xE2u, &cp));
    ASSERT_EQ(UTF8_NEED_MORE, utf8_decoder_push(&d, 0x94u, &cp));
    ASSERT_EQ(UTF8_OK, utf8_decoder_push(&d, 0x82u, &cp));
    ASSERT_EQ(0x2502u, cp);

    /* 4-byte: U+1F680 (rocket = F0 9F 9A 80) */
    ASSERT_EQ(UTF8_NEED_MORE, utf8_decoder_push(&d, 0xF0u, &cp));
    ASSERT_EQ(UTF8_NEED_MORE, utf8_decoder_push(&d, 0x9Fu, &cp));
    ASSERT_EQ(UTF8_NEED_MORE, utf8_decoder_push(&d, 0x9Au, &cp));
    ASSERT_EQ(UTF8_OK, utf8_decoder_push(&d, 0x80u, &cp));
    ASSERT_EQ(0x1F680u, cp);

    /* Roundtrip encode */
    u8 enc[4];
    ASSERT_EQ(4, utf8_encode(0x1F680u, enc));
    ASSERT_EQ(0xF0u, enc[0]);
    ASSERT_EQ(0x9Fu, enc[1]);
    ASSERT_EQ(0x9Au, enc[2]);
    ASSERT_EQ(0x80u, enc[3]);

    /* Overlong 2-byte encoding of '/' (C0 AF) -> rejected */
    ASSERT_EQ(UTF8_NEED_MORE, utf8_decoder_push(&d, 0xC0u, &cp));
    ASSERT_EQ(UTF8_INVALID, utf8_decoder_push(&d, 0xAFu, &cp));
    ASSERT_EQ(UTF8_REPLACEMENT, cp);

    /* Truncated sequence followed by ESC -> replay ESC cleanly */
    ASSERT_EQ(UTF8_NEED_MORE, utf8_decoder_push(&d, 0xE2u, &cp));
    ASSERT_EQ(UTF8_INVALID_REPLAY, utf8_decoder_push(&d, 0x1Bu, &cp));
    ASSERT_EQ(UTF8_REPLACEMENT, cp);
    ASSERT_EQ(UTF8_OK, utf8_decoder_push(&d, 0x1Bu, &cp));
    ASSERT_EQ(0x1Bu, cp);
}

TEST(utf8_wcwidth_values) {
    ASSERT_EQ(0,  utf8_wcwidth(0x0000u));
    ASSERT_EQ(-1, utf8_wcwidth(0x001Bu)); /* ESC */
    ASSERT_EQ(1,  utf8_wcwidth('a'));
    ASSERT_EQ(1,  utf8_wcwidth(0x2502u)); /* Box drawing │ */
    ASSERT_EQ(0,  utf8_wcwidth(0x0301u)); /* Combining acute accent */
    ASSERT_EQ(0,  utf8_wcwidth(0x200Du)); /* ZWJ */
    ASSERT_EQ(2,  utf8_wcwidth(0x4E2Du)); /* CJK '中' */
    ASSERT_EQ(2,  utf8_wcwidth(0x1F680u)); /* Rocket emoji */
}

int main(void) {
    RUN_TEST(bytebuf_basic_and_writer);
    RUN_TEST(bytebuf_arena_backed);
    RUN_TEST(ringbuf_wraparound_and_peek);
    RUN_TEST(utf8_decode_encode_and_invalid);
    RUN_TEST(utf8_wcwidth_values);
    scratch_release_thread();
    return TEST_SUMMARY();
}
