/* On-screen message for a failed scene/resource check.  C only, no C++ guard. */
#ifndef MHGU_RES_SCREEN_H
#define MHGU_RES_SCREEN_H

typedef enum {
    RES_SCREEN_SHOWN = 0,     /* the frame was drawn and the display queue took it */
    RES_SCREEN_UNAVAILABLE,   /* real setup failure: the caller keeps the console record as the message */
} ResScreenStatus;

/* v56: draws the caller's two lines through the real text renderer
 * (res_screen_show_lines, generated glyph mask) and automatically appends the aot.log
 * location.  The old baked res_screen_image.h blit is gone from this path: that header, its
 * bake tool and resource_check.c stay in the tree as history and are not reconnected to a
 * ROMFS check.  Both lines are optional; NULL or an empty string falls back to a fixed
 * default.  Never called on the success path. */
ResScreenStatus res_screen_show(const char *line1, const char *line2);

/* Draws up to RES_SCREEN_MAX_LINES text lines (generated DejaVu-free font in res_screen_font.h) over a
 * dark frame and holds the frame so the numbers can be read or photographed.  Used by the memory probe,
 * where no file system is trusted: what is on screen came from the same measurements as the file.  Lines
 * longer than RES_SCREEN_MAX_COLS are truncated; NULL entries and a NULL array are drawn as empty. */
#define RES_SCREEN_MAX_LINES 11
#define RES_SCREEN_MAX_COLS  46
ResScreenStatus res_screen_show_lines(const char *const *lines, int count);

#endif /* MHGU_RES_SCREEN_H */
