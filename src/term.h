/*
 * term.h - Virtual terminal emulator (VT500 parser -> Grid + terminal modes).
 */
#ifndef SPINDLE_TERM_H
#define SPINDLE_TERM_H

#include "machina/base.h"
#include "grid.h"
#include "vt_parser.h"

typedef enum TermMode {
    TERM_MODE_WRAP          = 1u << 0,  /* ?7  DECAWM auto-wrap           */
    TERM_MODE_ORIGIN        = 1u << 1,  /* ?6  DECOM origin mode          */
    TERM_MODE_INSERT        = 1u << 2,  /* 4   IRM insert mode            */
    TERM_MODE_APP_CURSOR    = 1u << 3,  /* ?1  DECCKM app cursor keys     */
    TERM_MODE_APP_KEYPAD    = 1u << 4,  /* =/> DECKPAM keypad mode        */
    TERM_MODE_BRACKET_PASTE = 1u << 5,  /* ?2004 bracketed paste          */
    TERM_MODE_MOUSE_X10     = 1u << 6,  /* ?1000 X10 mouse click          */
    TERM_MODE_MOUSE_BTN     = 1u << 7,  /* ?1002 button-event tracking    */
    TERM_MODE_MOUSE_ANY     = 1u << 8,  /* ?1003 any-event tracking       */
    TERM_MODE_MOUSE_SGR     = 1u << 9,  /* ?1006 SGR extended mouse       */
    TERM_MODE_FOCUS_EVENTS  = 1u << 10, /* ?1004 focus in/out reports     */
    TERM_MODE_SYNC_OUT      = 1u << 11  /* ?2026 synchronized output      */
} TermMode;

typedef struct TermCursor {
    u16   x;
    u16   y;
    Color fg;
    Color bg;
    u16   attrs;
    bool  pending_wrap;
    bool  visible;
    u8    style;   /* DECSCUSR: 0..6 */
    bool  origin;
    bool  g0_dec_graphics;
} TermCursor;

typedef struct TermHooks {
    void (*on_reply)(void *ctx, const void *data, usize len);
    void (*on_clipboard)(void *ctx, Str8 b64_payload);
    void (*on_bell)(void *ctx);
    void *ctx;
} TermHooks;

typedef struct Term {
    Allocator  alloc;
    VtParser   parser;
    Scrollback scrollback;
    Grid       primary;
    Grid       alt;
    Grid      *active;
    bool       using_alt;

    u16        cols;
    u16        rows;
    u16        scroll_top;
    u16        scroll_bot; /* Exclusive bottom row (1..rows) */

    TermCursor cur;
    TermCursor saved_primary;
    TermCursor saved_alt;

    u32        modes;
    u8        *tabstops;
    u32        last_cp;

    char       title[256];
    usize      title_len;

    TermHooks  hooks;
} Term;

bool term_init(Term *t, Allocator alloc, u16 cols, u16 rows, usize scrollback_lines);
void term_free(Term *t);
void term_reset(Term *t);
bool term_resize(Term *t, u16 new_cols, u16 new_rows);
void term_set_hooks(Term *t, TermHooks hooks);
void term_feed(Term *t, const u8 *data, usize len);

OS_STATIC_INLINE Str8 term_title(const Term *t) {
    return t ? str8(t->title, t->title_len) : str8_empty();
}

#endif /* SPINDLE_TERM_H */
