/* On-screen message for a failed resource check.  C only, no C++ guard. */
#ifndef MHGU_RES_SCREEN_H
#define MHGU_RES_SCREEN_H

typedef enum {
    RES_SCREEN_SHOWN = 0,     /* the frame was drawn and the display queue took it */
    RES_SCREEN_UNAVAILABLE,   /* real setup failure: the caller keeps the console record as the message */
} ResScreenStatus;

/* Draws the two lines (ASCII, lowercase folded to uppercase) on a real GXM frame and waits for the user
 * to acknowledge it.  Both lines are optional; NULL falls back to a fixed default.  Never called on the
 * success path: only a failed resource check reaches here. */
ResScreenStatus res_screen_show(const char *line1, const char *line2);

/* Draws up to RES_SCREEN_MAX_LINES text lines (generated DejaVu-free font in res_screen_font.h) over a
 * dark frame and holds the frame so the numbers can be read or photographed.  Used by the memory probe,
 * where no file system is trusted: what is on screen came from the same measurements as the file.  Lines
 * longer than RES_SCREEN_MAX_COLS are truncated; NULL entries and a NULL array are drawn as empty. */
#define RES_SCREEN_MAX_LINES 11
#define RES_SCREEN_MAX_COLS  46
ResScreenStatus res_screen_show_lines(const char *const *lines, int count);

#endif /* MHGU_RES_SCREEN_H */
