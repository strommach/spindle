/*
 * config.h - Compile-time configuration for Spindle (suckless-style).
 *
 * Edit this file and recompile (`make`) to customize prefix key, keybindings,
 * scrollback capacity, border glyphs, colors, and terminal behavior.
 */
#ifndef SPINDLE_CONFIG_H
#define SPINDLE_CONFIG_H

/* Version */
#define SPINDLE_VERSION "0.7.0"

/* Prefix key: Ctrl-a (0x01). Change to 0x02 for Ctrl-b. */
#define SPINDLE_PREFIX_KEY 0x01

/* Suckless-style compile-time prefix keybinding table.
 * Press SPINDLE_PREFIX_KEY followed by any key below. */
#define SPINDLE_KEYBINDINGS {                \
    { 'd',  ACT_DETACH       },              \
    { '%',  ACT_SPLIT_VERT   },              \
    { '|',  ACT_SPLIT_VERT   },              \
    { '"',  ACT_SPLIT_HORIZ  },              \
    { '-',  ACT_SPLIT_HORIZ  },              \
    { 'x',  ACT_CLOSE_PANE   },              \
    { 'z',  ACT_ZOOM_PANE    },              \
    { 'h',  ACT_FOCUS_LEFT   },              \
    { 'j',  ACT_FOCUS_DOWN   },              \
    { 'k',  ACT_FOCUS_UP     },              \
    { 'l',  ACT_FOCUS_RIGHT  },              \
    { 'H',  ACT_RESIZE_LEFT  },              \
    { 'J',  ACT_RESIZE_DOWN  },              \
    { 'K',  ACT_RESIZE_UP    },              \
    { 'L',  ACT_RESIZE_RIGHT },              \
    { 'c',  ACT_WIN_NEW      },              \
    { 'n',  ACT_WIN_NEXT     },              \
    { 'p',  ACT_WIN_PREV     },              \
    { '&',  ACT_WIN_CLOSE    },              \
    { '0',  ACT_WIN_SELECT_0 },              \
    { '1',  ACT_WIN_SELECT_1 },              \
    { '2',  ACT_WIN_SELECT_2 },              \
    { '3',  ACT_WIN_SELECT_3 },              \
    { '4',  ACT_WIN_SELECT_4 },              \
    { '5',  ACT_WIN_SELECT_5 },              \
    { '6',  ACT_WIN_SELECT_6 },              \
    { '7',  ACT_WIN_SELECT_7 },              \
    { '8',  ACT_WIN_SELECT_8 },              \
    { '9',  ACT_WIN_SELECT_9 },              \
    { '[',  ACT_COPY_MODE    },              \
    { ']',  ACT_PASTE        },              \
    { 'r',  ACT_REDRAW       }               \
}

/* Escape sequence disambiguation timeout (milliseconds) */
#define SPINDLE_ESC_TIMEOUT_MS 25

/* Default scrollback lines retained per pane */
#define SPINDLE_SCROLLBACK_LINES 4000

/* Minimum pane dimensions (columns x rows) */
#define SPINDLE_MIN_PANE_COLS 4
#define SPINDLE_MIN_PANE_ROWS 2

/* Resize step (percentage of split node, 1..40) */
#define SPINDLE_RESIZE_STEP_PCT 5

/* Frame coalescing interval (milliseconds; ~120fps ceiling) */
#define SPINDLE_FRAME_INTERVAL_MS 8

/* Default TERM reported to child PTYs */
#define SPINDLE_DEFAULT_TERM "xterm-256color"

/* Optional mouse passthrough & click-to-focus (1 = enabled, 0 = disabled) */
#define SPINDLE_ENABLE_MOUSE 1

/* Box-drawing border glyphs (UTF-8) */
#define SPINDLE_BORDER_V  0x2502u /* │ */
#define SPINDLE_BORDER_H  0x2500u /* ─ */
#define SPINDLE_BORDER_TL 0x250Cu /* ┌ */
#define SPINDLE_BORDER_TR 0x2510u /* ┐ */
#define SPINDLE_BORDER_BL 0x2514u /* └ */
#define SPINDLE_BORDER_BR 0x2518u /* ┘ */
#define SPINDLE_BORDER_TT 0x252Cu /* ┬ */
#define SPINDLE_BORDER_TB 0x2534u /* ┴ */
#define SPINDLE_BORDER_TL_J 0x251Cu /* ├ */
#define SPINDLE_BORDER_TR_J 0x2524u /* ┤ */
#define SPINDLE_BORDER_X  0x253Cu /* ┼ */

/* Status bar & border palette (ANSI 256-color indices) */
#define SPINDLE_COLOR_STATUS_BG        235
#define SPINDLE_COLOR_STATUS_FG        250
#define SPINDLE_COLOR_STATUS_ACTIVE_BG 39
#define SPINDLE_COLOR_STATUS_ACTIVE_FG 16
#define SPINDLE_COLOR_BORDER_INACTIVE  238
#define SPINDLE_COLOR_BORDER_ACTIVE    39

#endif /* SPINDLE_CONFIG_H */
