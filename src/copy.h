/*
 * copy.h - Vi-style scrollback navigation, selection, search, and OSC 52 yank.
 */
#ifndef SPINDLE_COPY_H
#define SPINDLE_COPY_H

#include "machina/base.h"
#include "session.h"

void copy_enter(Pane *pane);
void copy_exit(Pane *pane);
void copy_handle_input(MuxState *mux, Pane *pane, const u8 *data, usize len);

#endif /* SPINDLE_COPY_H */
