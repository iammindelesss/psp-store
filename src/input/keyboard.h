/*
 * PSP Store - native text input (PSP on-screen keyboard).
 */
#ifndef PSPSTORE_KEYBOARD_H
#define PSPSTORE_KEYBOARD_H

/* Open the PSP on-screen keyboard. On confirm, copies the entered text into
   buf (NUL-terminated, truncated to bufsz-1) and returns 1. On cancel or
   failure returns 0 and leaves buf empty. Blocks only while the user is
   interacting with the system keyboard. */
int keyboard_open_text(const char *title, char *buf, int bufsz);

#endif /* PSPSTORE_KEYBOARD_H */