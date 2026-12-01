#ifndef TED_CLIPBOARD_H
#define TED_CLIPBOARD_H

#include "util.h"

#include <stddef.h>

/*
 * System clipboard.
 *
 * Copying uses two channels, so it works both locally and over SSH:
 *   - OSC 52: an escape sequence asking the terminal to set its clipboard
 *     (kitty, WezTerm, iTerm2, Alacritty, foot, Windows Terminal, xterm with
 *     allowWindowOps, tmux with set-clipboard on, ...);
 *   - a local tool when a desktop session is visible: wl-copy, xclip, xsel
 *     or pbcopy.
 * Reading the clipboard (for Ctrl+V) only uses local tools: terminals rarely
 * allow programs to read it. Ctrl+Shift+V in the terminal always works.
 */

/* Copy text: appends the OSC 52 sequence to `out` (to be written to the
 * terminal) and hands the text to a local tool if there is one. */
void clipboard_copy(const char *text, size_t len, Str *out);

/* Read the clipboard through a local tool. Returns false if none worked. */
[[nodiscard]] bool clipboard_paste(Str *out);

/* Building blocks, exposed for tests. */
void clipboard_osc52(const char *text, size_t len, Str *out);
void base64_encode(const unsigned char *data, size_t len, Str *out);

#endif
