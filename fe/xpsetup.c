/*
 * XPSETUP.EXE: the Windows 3.1 front end for XP's text-mode setup.
 *
 * Runs as the shell of the Win 3.1 that nt31 hosts during text-mode setup.
 * setupdd.sys (vanilla) runs in the background and keeps drawing its text
 * screens; the host hands each finished screen to us through the bridge
 * (trap FE 38 F0) and passes our keys back to setupdd. Every setupdd screen
 * becomes a window here:
 *
 *   caption    setupdd's title line
 *   body       its text, re-wrapped into paragraphs
 *   list       its highlighted list (partitions, file systems); clicking an
 *              item moves setupdd's highlight there with arrow keys
 *   gauge      its percentage gauge, as a progress bar
 *   buttons    one per key in its footer ("ENTER=Continue  F3=Quit")
 *
 * Any key typed goes straight to setupdd too, so nothing it asks for is out
 * of reach. Build with Open Watcom: wcl -bt=windows -l=windows -ml -zW.
 */
#include <conio.h>
#include <windows.h>
#include <string.h>
#include <stdlib.h>

/* ------------------------------------------------------------------ */
/* the bridge                                                          */

unsigned short br_probe(void);
#pragma aux br_probe = 0x31 0xC0 0xFE 0x38 0xF0 value [ax] modify [bx cx dx];
unsigned short br_state(void);
#pragma aux br_state = 0xB8 0x01 0x00 0xFE 0x38 0xF0 value [ax] modify [bx cx dx];
unsigned short br_serial(void);
#pragma aux br_serial = 0xB8 0x01 0x00 0xFE 0x38 0xF0 0x89 0xD8 value [ax] modify [bx cx dx];
void br_screen(unsigned char far *buf);
#pragma aux br_screen = 0xB8 0x02 0x00 0xFE 0x38 0xF0 parm [es di] modify [ax bx cx dx];
void br_key(unsigned short k);
#pragma aux br_key = 0x89 0xC3 0xB8 0x03 0x00 0xFE 0x38 0xF0 parm [ax] modify [ax bx cx dx];
unsigned short br_disc(void);       /* 0: no disc in the drive setup runs from */
#pragma aux br_disc = 0xB8 0x06 0x00 0xFE 0x38 0xF0 value [ax] modify [bx cx dx];
unsigned short br_upgrade(void);    /* 1: an upgrade started from inside Windows */
#pragma aux br_upgrade = 0xB8 0x05 0x00 0xFE 0x38 0xF0 value [ax] modify [bx cx dx];
unsigned long br_ms(void);          /* the host's clock: 3.1's own runs slow while setupdd works */
#pragma aux br_ms = 0xB8 0x04 0x00 0xFE 0x38 0xF0 value [dx ax] modify [bx cx];

#define K_E0 0x100

/* ------------------------------------------------------------------ */
/* setupdd's screen, parsed                                            */

#define ROWS 50
#define COLS 80
#define MAXPARA 24
#define MAXITEM 16
#define MAXKEY 6

typedef struct {
    char text[COLS + 1];
    int  first;                 /* column of the first text character, -1 if none */
    int  box;                   /* the row has frame characters */
} ROW;

typedef struct {
    char  title[COLS + 1];
    char  para[MAXPARA][512];
    int   npara;
    int   item_row[MAXITEM];
    char  item[MAXITEM][COLS + 1];
    int   nitem, sel;           /* sel: index of setupdd's highlight, -1 none */
    int   percent;              /* -1: no gauge */
    char  gauge_text[COLS + 1]; /* the line above the gauge */
    int   bar_cells, bar_filled;    /* setupdd's bar: its width and filled cells (0 cells: none found) */
    int   bar_fill, bar_empty;      /* their colours, as text-mode colour numbers */
    char  status[COLS + 1];     /* footer text that is not a key */
    char  keyname[MAXKEY][24];
    char  keylabel[MAXKEY][40];
    unsigned short keycode[MAXKEY];
    int   nkey;
    unsigned long shape;        /* hash of everything but numbers */
} SCREEN;

static unsigned char g_raw[ROWS * COLS * 2];
static ROW    g_row[ROWS];
static SCREEN g_scr;
static int    g_have_screen;

static void trim(char *s)
{
    int n = strlen(s);
    while (n && s[n - 1] == ' ') s[--n] = 0;
    n = 0;
    while (s[n] == ' ') n++;
    if (n) memmove(s, s + n, strlen(s + n) + 1);
}

static unsigned short keycode(const char *name)
{
    static const char letters[] = "QWERTYUIOP\0\0\0\0ASDFGHJKL\0\0\0\0\0ZXCVBNM";
    int n = strlen(name);
    if (!strcmp(name, "ENTER")) return 0x1C;
    if (!strcmp(name, "ESC")) return 0x01;
    if (!strcmp(name, "PAGE DOWN") || !strcmp(name, "PGDN")) return K_E0 | 0x51;
    if (!strcmp(name, "PAGE UP") || !strcmp(name, "PGUP")) return K_E0 | 0x49;
    if (!strcmp(name, "DEL") || !strcmp(name, "DELETE")) return K_E0 | 0x53;
    if (!strcmp(name, "BACKSPACE")) return 0x0E;
    if (!strcmp(name, "TAB")) return 0x0F;
    if (!strcmp(name, "SPACE")) return 0x39;
    if (name[0] == 'F' && n >= 2 && n <= 3) {
        int f = atoi(name + 1);
        if (f >= 1 && f <= 10) return (unsigned short)(0x3A + f);
        if (f == 11) return 0x57;
        if (f == 12) return 0x58;
    }
    if (n == 1 && name[0] >= 'A' && name[0] <= 'Z') {
        const char *p = memchr(letters, name[0], sizeof(letters));
        if (p) return (unsigned short)(0x10 + (p - letters));
    }
    if (n == 1 && name[0] >= '1' && name[0] <= '9') return (unsigned short)(0x02 + name[0] - '1');
    if (n == 1 && name[0] == '0') return 0x0B;
    return 0;
}

/* footer "ENTER=Continue  R=Repair  F3=Quit": tokens split on 2+ spaces */
static void parse_footer(const char *f, SCREEN *s)
{
    char tok[COLS + 1];
    int i = 0;
    s->nkey = 0;
    s->status[0] = 0;
    while (f[i]) {
        int n = 0;
        char *eq;
        while (f[i] == ' ') i++;
        if (!f[i]) break;
        while (f[i] && !(f[i] == ' ' && f[i + 1] == ' ') && n < COLS) tok[n++] = f[i++];
        tok[n] = 0;
        eq = strchr(tok, '=');
        if (eq && s->nkey < MAXKEY) {
            *eq = 0;
            if (keycode(tok)) {
                strncpy(s->keyname[s->nkey], tok, 23); s->keyname[s->nkey][23] = 0;
                strncpy(s->keylabel[s->nkey], eq + 1, 39); s->keylabel[s->nkey][39] = 0;
                s->keycode[s->nkey] = keycode(tok);
                s->nkey++;
                continue;
            }
            *eq = '=';
        }
        if (s->status[0]) strcat(s->status, "  ");
        if (strlen(s->status) + strlen(tok) < COLS) strcat(s->status, tok);
    }
}

static int is_box(unsigned char c) { return c >= 0xB3 && c <= 0xDA; }

static void parse_screen(void)
{
    SCREEN *s = &g_scr;
    int r, c, last = -1, hl = -1, gauge = -1;
    unsigned char body = 0x1F;
    int count[256];
    unsigned long h = 0;

    memset(count, 0, sizeof(count));
    for (r = 0; r < ROWS; r++) {
        ROW *w = &g_row[r];
        w->first = -1;
        w->box = 0;
        for (c = 0; c < COLS; c++) {
            unsigned char ch = g_raw[(r * COLS + c) * 2], at = g_raw[(r * COLS + c) * 2 + 1];
            int box = is_box(ch);
            if (box) { ch = ' '; w->box = 1; }
            if (ch < 0x20 || ch > 0x7E) ch = ' ';
            w->text[c] = (char)ch;
            if (ch != ' ' && !box) {
                if (w->first < 0) w->first = c;
                count[at]++;
                if (ch < '0' || ch > '9') h = h * 33 + ch + r;
            }
        }
        w->text[COLS] = 0;
        for (c = COLS - 1; c >= 0 && w->text[c] == ' '; c--) w->text[c] = 0;
        if (w->first >= 0) last = r;
    }
    s->shape = h;
    for (c = 0; c < 256; c++) if (count[c] > count[body]) body = (unsigned char)c;

    memset(s, 0, sizeof(*s));
    s->shape = h;
    s->sel = -1;
    s->percent = -1;
    if (last < 0) return;

    /* title: the first text row */
    for (r = 0; r < last && g_row[r].first < 0; r++) ;
    strcpy(s->title, g_row[r].text);
    trim(s->title);
    {
        int title = r;
        char tmp[COLS + 1];
        strcpy(tmp, g_row[last].text);
        trim(tmp);
        if (tmp[0] && strlen(tmp) <= 4 && tmp[strlen(tmp) - 1] == '%') last++;     /* a gauge and no footer */
        else parse_footer(tmp, s);

        /* gauge: a row holding just "NN%"; highlight: a row in another background */
        for (r = title + 1; r < last; r++) {
            ROW *w = &g_row[r];
            char t[COLS + 1];
            if (w->first < 0) continue;
            strcpy(t, w->text); trim(t);
            if (strlen(t) <= 4 && t[strlen(t) - 1] == '%') { gauge = r; s->percent = atoi(t); continue; }
            if (hl < 0) {
                int k, other = 0, all = 0;
                for (k = 0; k < COLS; k++) {
                    unsigned char ch = g_raw[(r * COLS + k) * 2], at = g_raw[(r * COLS + k) * 2 + 1];
                    if (ch <= ' ' || ch > 0x7E || is_box(ch)) continue;
                    all++;
                    if ((at & 0xF0) != (body & 0xF0)) other++;
                }
                if (all && other * 2 > all) hl = r;
            }
        }

        /* the list around the highlight: rows inside its frame, or rows
           starting in the same column with at most one blank between */
        if (hl >= 0) {
            int lo = hl, hi = hl;
            if (g_row[hl].box) {                /* every row inside the frame */
                while (lo > title + 1 && g_row[lo - 1].box) lo--;
                while (hi < last - 1 && g_row[hi + 1].box) hi++;
            } else {
                for (;;) {
                    int n = lo - 1;
                    if (n > title && g_row[n].first < 0) n--;
                    if (n <= title || g_row[n].first != g_row[hl].first) break;
                    lo = n;
                }
                for (;;) {
                    int n = hi + 1;
                    if (n < last && g_row[n].first < 0) n++;
                    if (n >= last || g_row[n].first != g_row[hl].first) break;
                    hi = n;
                }
            }
            for (r = lo; r <= hi && s->nitem < MAXITEM; r++) {
                char t[COLS + 1];
                strcpy(t, g_row[r].text);
                trim(t);
                if (!t[0]) continue;
                if (r == hl) s->sel = s->nitem;
                s->item_row[s->nitem] = r;
                strcpy(s->item[s->nitem++], t);
            }
            /* everything else in [lo, hi] belongs to the list, not the body */
            for (r = lo; r <= hi; r++) g_row[r].first = -2;
        }

        /* setupdd's bar: the first framed row below the percentage, cell by cell */
        if (gauge >= 0) {
            for (r = gauge + 1; r < ROWS && r <= gauge + 4 && !s->bar_cells; r++) {
                const unsigned char *row = g_raw + r * COLS * 2;
                int L = -1, R = -1, k;
                for (k = 0; k < COLS / 2; k++) if (row[k * 2] == 0xB3 || row[k * 2] == 0xBA) L = k;
                for (k = COLS - 1; k >= COLS / 2; k--) if (row[k * 2] == 0xB3 || row[k * 2] == 0xBA) R = k;
                if (L < 0 || R < 0 || R - L < 4) continue;
                k = row[(L - COLS) * 2];                /* the bar's own frame, not the box around it all */
                if (k != 0xDA && k != 0xC9) continue;
                {
                    int empty = row[(R - 1) * 2 + 1] >> 4, n = 0, fill = -1;
                    for (k = L + 1; k < R; k++) {
                        unsigned char ch = row[k * 2], at = row[k * 2 + 1];
                        int blk = ch == 0xDB || (ch >= 0xB0 && ch <= 0xB2) || (ch >= 0xDC && ch <= 0xDF);
                        if (blk) { n++; if (fill < 0) fill = at & 15; }
                        else if ((at >> 4) != empty && s->percent < 100) { n++; if (fill < 0) fill = at >> 4; }
                        else if (s->percent >= 100) { n++; if (fill < 0) fill = at >> 4; }
                    }
                    s->bar_cells = R - L - 1;
                    s->bar_filled = n;
                    s->bar_fill = fill < 0 ? 14 : fill;
                    s->bar_empty = empty;
                }
            }
        }

        /* body: paragraphs separated by blank rows; the gauge's caption is
           the paragraph just above it */
        for (r = title + 1; r < last; r++) {
            char t[COLS + 1];
            if (g_row[r].first == -2) continue;
            if (r == gauge) {
                if (s->npara) { strncpy(s->gauge_text, s->para[s->npara - 1], COLS); s->npara--; }
                continue;
            }
            if (g_row[r].first < 0) {
                if (s->npara < MAXPARA && (s->npara == 0 || s->para[s->npara - 1][0])) s->para[s->npara++][0] = 0;
                continue;
            }
            strcpy(t, g_row[r].text); trim(t);
            if (!s->npara) s->para[s->npara++][0] = 0;
            {
                char *p = s->para[s->npara - 1];
                if (*p && strlen(p) + strlen(t) + 2 < 512) strcat(p, " ");
                if (strlen(p) + strlen(t) + 1 < 512) strcat(p, t);
            }
        }
        while (s->npara && !s->para[s->npara - 1][0]) s->npara--;
        /* drop leading empties */
        while (s->npara && !s->para[0][0]) {
            memmove(s->para[0], s->para[1], sizeof(s->para[0]) * (s->npara - 1));
            s->npara--;
        }
    }
}

/* ------------------------------------------------------------------ */
/* steps (cosmetic: which part of setup this screen belongs to)         */

/* which part of text-mode setup a screen is: 0 welcome, 1 licence, 2 partitions,
   3 format and disk check, 4 copying, 5 restart */
static int g_upgrade;                   /* started from inside Windows: straight to the copying */

/* 98 Setup's icons (W98SETUP.BIN): 1 the setup computer, 2-5 the magnifier animation */
static HICON g_ico_setup, g_ico_busy[4], g_icon;
/* XP Setup's own 16-colour screen (USETUP.EXE; see resxp.py), in pieces */
static HBITMAP g_top, g_bottom, g_left_ask, g_left_copy, g_board, g_dot[20];
static int g_copying;                   /* setupdd has started copying: the bar and the dots are out */
static int g_copied;                    /* its gauge has been seen */
static int g_last_pct;                  /* and what it last said */
static int g_dots;                      /* the dots' frame */
static int g_full;                      /* no window up: the screen is XP's, dot for dot */
static int g_busy, g_frame;

/* The billboards of XP's graphical setup, set like the one on this screen
   (billboards.py). They change while a clean install copies; an upgrade has XP's one. */
#define MAXBB 40
#ifndef BB_FIRST
#define BB_FIRST 0                      /* the one to start with (for testing the others) */
#endif
#define BB_MS 40000L
static int g_bb_res[MAXBB], g_bb_y[MAXBB], g_nbb, g_bb;
static HBITMAP g_bb_head, g_bb_body;
static DWORD g_bb_t;
static int g_step;

static int screen_has(const char *w)
{
    int i;
    if (strstr(g_scr.title, w) || strstr(g_scr.gauge_text, w) || strstr(g_scr.status, w)) return 1;
    for (i = 0; i < g_scr.npara; i++) if (strstr(g_scr.para[i], w)) return 1;
    return 0;
}

static HINSTANCE g_inst;

/* Two of setupdd's screens get a window of their own kind, over the billboard:
   a missing disc 98 Setup's "Insert Disk" box, a file it cannot copy 98's "File
   Copying Problem" window. setupdd says the same of a file when the disc is out,
   so the host looks in the drive. */
enum { W_SCREEN, W_DISC, W_COPY };
static int g_window;
static HICON g_ico_cd;

static void pick_window(void)
{
    static const char *copy[] = { "cannot copy the file", "not copied correctly", "unable to copy the file", 0 };
    static const char *disc[] = { "Insert the CD labeled", "Insert the disk labeled", 0 };
    HRSRC h;
    HGLOBAL g;
    LPSTR p;
    int i;
    g_window = W_SCREEN;
    for (i = 0; disc[i]; i++) if (screen_has(disc[i])) g_window = W_DISC;
    for (i = 0; copy[i]; i++) if (screen_has(copy[i])) g_window = W_COPY;
    if (g_window == W_DISC && g_scr.npara > 2) {    /* setupdd's own request: its first three lines are one sentence */
        for (i = 1; i < 3; i++) {
            strcat(g_scr.para[0], " ");
            strcat(g_scr.para[0], g_scr.para[i]);
        }
        for (i = 3; i < g_scr.npara; i++) strcpy(g_scr.para[i - 2], g_scr.para[i]);
        g_scr.npara -= 2;
    }
    if (g_window == W_COPY && !br_disc() && (h = FindResource(g_inst, MAKEINTRESOURCE(2), RT_RCDATA)) != 0 &&
        (g = LoadResource(g_inst, h)) != 0 && (p = LockResource(g)) != 0) {
        g_window = W_DISC;
        for (i = 0; *p && i < MAXPARA; i++, p += lstrlen(p) + 1) lstrcpy(g_scr.para[i], p);
        g_scr.npara = i;
        for (i = 0; i < g_scr.nkey; i++)            /* two buttons, as there: no skipping every file */
            if (!strcmp(g_scr.keyname[i], "ESC")) {
                g_scr.nkey--;
                for (; i < g_scr.nkey; i++) {
                    strcpy(g_scr.keyname[i], g_scr.keyname[i + 1]);
                    strcpy(g_scr.keylabel[i], g_scr.keylabel[i + 1]);
                    g_scr.keycode[i] = g_scr.keycode[i + 1];
                }
            }
    }
    if (g_window == W_COPY) {                       /* the buttons say what the keys do */
        int n = 0;
        for (i = 0; i < g_scr.npara; i++) {
            if (!strncmp(g_scr.para[i], "To ", 3) && strstr(g_scr.para[i], ", press ")) continue;
            if (n != i) strcpy(g_scr.para[n], g_scr.para[i]);
            n++;
        }
        g_scr.npara = n;
    }
    g_scr.shape += g_window * 0x01000193ul;         /* the same text in another window is another screen */
}

/* the dialog's icon: setupdd's errors get 3.1's stop sign, its "are you sure"
   screens the exclamation mark, the rest the icon of their step */
static void pick_icon(void)
{
    static const char *stop[] = { "cannot", "Cannot", "error", "Error", "failed", "not enough", 0 };
    static const char *warn[] = { "Are you sure", "not completely set up", "will be lost", "You asked Setup to delete",
                                  "WARNING", "Warning", 0 };
    int i;
    g_busy = 0;
    if (g_window == W_COPY) { g_icon = g_ico_cd; return; }
    if (g_window == W_DISC) { g_icon = LoadIcon(NULL, IDI_HAND); return; }
    for (i = 0; stop[i]; i++) if (screen_has(stop[i])) { g_icon = LoadIcon(NULL, IDI_HAND); return; }
    for (i = 0; warn[i]; i++) if (screen_has(warn[i])) { g_icon = LoadIcon(NULL, IDI_EXCLAMATION); return; }
    g_busy = g_scr.percent >= 0 || screen_has("Please wait") || screen_has("examining") || screen_has("formatting");
    g_icon = g_busy ? g_ico_busy[g_frame] : g_ico_setup;
}

static void update_step(void)
{
    if (g_window != W_SCREEN) return;
    if (screen_has("Licens")) g_step = 1;
    else if (screen_has("partitions") || screen_has("unpartitioned")) g_step = 2;
    else if (screen_has("format") || screen_has("examines your disks")) g_step = 3;
    else if (screen_has("copies files") || screen_has("copying")) g_step = 4;
    else if (screen_has("restart") || screen_has("Restart")) g_step = 5;
}

/* ------------------------------------------------------------------ */
/* windows                                                             */

#define ID_KEY   100
#define ID_LIST  200
#define ID_BODY  201
#define LEFT_W   184                    /* XP's layout at 640x480: the divider... */
#define TOP_H    43                     /* ...and the dithered bands */
#define BOT_H    42
#define PANEL_W  190                    /* pieces of the screen, as resxp.py cuts them */
#define BOARD_X  212
#define BOARD_Y  58
#define BOARD_W  400
#define BOARD_H  136
#define BB_HEAD_Y (66 - 4)              /* billboards.py leaves 4 rows above the capitals */
#define DOTS_X   542
#define DOTS_Y   460
#define DOTS_MS  131                    /* a frame, as setupdd times them */
#define NAVY     RGB(128, 0, 128)       /* a colour nothing else uses: set_palette() makes it XP's navy */

static HWND g_main, g_dlg, g_list, g_body, g_btn[MAXKEY];
static HFONT g_fui;
static HBRUSH g_navy;
static RECT g_gauge;                    /* the bar itself */
static RECT g_gauge_area;               /* percentage and bar: what changes as setupdd counts */
static int g_gauge_caption, g_gauge_pct;
static unsigned short g_serial = 0xFFFF;
static unsigned long g_shape = 0xFFFFFFFFul;
static int g_icon_x = 12, g_icon_y = 12;
static int g_target = -1, g_target_enter;
static int g_last_hl = -1;

/* copying, with nothing to answer: no window, XP's own screen alone */
static int copying_alone(void)
{
    if (!g_have_screen) return g_copying;
    return g_step == 4 && g_scr.percent >= 0 && !g_scr.nkey;
}

/* The palette entry of one of the 16 colours */
static int dac_index(int c)
{
    int i;
    inp(0x3DA);
    outp(0x3C0, c);
    i = inp(0x3C1);
    inp(0x3DA);
    outp(0x3C0, 0x20);                  /* display back on */
    return i;
}

/* 3.1's display has shades of its own for the darker colours: navy is (0,0,170).  Its
   windows keep them; the background has XP's navy in the entry of a colour not in use.
   With no window up, all sixteen are XP's. */
static void set_palette(int xp)
{
    static const unsigned char std[16][3] = {   /* in the display driver's order: bit 0 is red */
        {0,0,0},{128,0,0},{0,128,0},{128,128,0},{0,0,128},{0,0,128},{0,128,128},{128,128,128},
        {192,192,192},{255,0,0},{0,255,0},{255,255,0},{0,0,255},{255,0,255},{0,255,255},{255,255,255} };
    static unsigned char own[16][3];
    static int saved;
    int c, k, i;
    _asm cli
    if (!saved) {
        for (c = 0; c < 16; c++) {
            i = dac_index(c);
            outp(0x3C7, i);
            for (k = 0; k < 3; k++) own[c][k] = (unsigned char)inp(0x3C9);
        }
        saved = 1;
    }
    for (c = 0; c < 16; c++) {
        i = dac_index(c);
        outp(0x3C8, i);
        for (k = 0; k < 3; k++) outp(0x3C9, xp || c == 5 || c == 2 ? std[c][k] >> 2 : own[c][k]);
    }
    _asm sti
}

/* the billboards of the edition being installed: 'P'rofessional or 'H'ome */
static void find_billboards(void)
{
    char edition = strstr(g_scr.title, "Home") ? 'H' : 'P';
    HRSRC h = FindResource(g_inst, MAKEINTRESOURCE(1), RT_RCDATA);
    HGLOBAL g = h ? LoadResource(g_inst, h) : NULL;
    unsigned char far *p = g ? (unsigned char far *)LockResource(g) : NULL;
    int n;
    for (n = 0; p && p[n * 2] && g_nbb < MAXBB; n++)
        if (p[n * 2] == edition) { g_bb_res[g_nbb] = 1000 + 2 * n; g_bb_y[g_nbb++] = p[n * 2 + 1]; }
}

static void show_billboard(int n)
{
    RECT r;
    if (g_bb_head) DeleteObject(g_bb_head);
    if (g_bb_body) DeleteObject(g_bb_body);
    g_bb = n;
    g_bb_head = LoadBitmap(g_inst, MAKEINTRESOURCE(g_bb_res[n]));
    g_bb_body = LoadBitmap(g_inst, MAKEINTRESOURCE(g_bb_res[n] + 1));
    g_bb_t = br_ms();
    r.left = PANEL_W; r.top = TOP_H; r.right = 640; r.bottom = 480 - BOT_H;
    InvalidateRect(g_main, &r, FALSE);
}

static void update_billboard(void)
{
    static DWORD shown;
    static int paused;
    if (g_upgrade) return;
    if (!g_full || !g_have_screen) {            /* frozen while a window is up; then it gets the rest of its time */
        if (g_bb_head && !paused) { shown = br_ms() - g_bb_t; paused = 1; }
        return;
    }
    if (paused) { g_bb_t = br_ms() - shown; paused = 0; }
    if (!g_nbb) {
        find_billboards();
        if (g_nbb) show_billboard(BB_FIRST % g_nbb);
    } else if (br_ms() - g_bb_t >= BB_MS)
        show_billboard((g_bb + 1) % g_nbb);
}

static void update_full(void)
{
    int full = copying_alone();
    if (full == g_full) return;
    g_full = full;
    set_palette(full);
    ShowCursor(!full);                  /* nothing to point at */
    InvalidateRect(g_main, NULL, FALSE);
}

static HFONT make_font(int h, int bold, const char *face)
{
    return CreateFont(h, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0, ANSI_CHARSET,
                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                      VARIABLE_PITCH | FF_SWISS, face);
}

/* height of text when wrapped to width w */
static int text_height(HDC dc, const char *t, int w)
{
    RECT r;
    r.left = 0; r.top = 0; r.right = w; r.bottom = 0;
    DrawText(dc, t, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    return r.bottom;
}

static void destroy_controls(void)
{
    int i;
    for (i = 0; i < MAXKEY; i++) if (g_btn[i]) { DestroyWindow(g_btn[i]); g_btn[i] = 0; }
    if (g_list) { DestroyWindow(g_list); g_list = 0; }
    if (g_body) { DestroyWindow(g_body); g_body = 0; }
}

/* lay the dialog out for the current screen and create its controls */
/* the button for setupdd's key i */
static void add_button(int i, int x, int y, int w, int h, HFONT f, int def)
{
    g_btn[i] = CreateWindow("BUTTON", g_scr.keylabel[i], WS_CHILD | WS_VISIBLE | (def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
                            x, y, w, h, g_dlg, (HMENU)(ID_KEY + i), g_inst, NULL);
    SendMessage(g_btn[i], WM_SETFONT, (WPARAM)f, 0);
}

static void build_popup(void)
{
    static char body[2048];
    HFONT f = g_window == W_DISC ? GetStockObject(SYSTEM_FONT) : g_fui, old;
    HDC dc;
    RECT wr, cr;
    int i, w, h, tx, ty, tw, th, bw, bh, x, y, n = 0;

    body[0] = 0;
    for (i = 0; i < g_scr.npara; i++) {
        if (!g_scr.para[i][0]) continue;
        if (body[0]) strcat(body, g_window == W_DISC ? " " : "\r\n\r\n");
        strcat(body, g_scr.para[i]);
    }
    if (g_window == W_DISC) { w = 359; tx = 68; ty = 17; tw = 278; bw = 58; bh = 28; g_icon_x = 18; g_icon_y = 17; }
    else { w = 390; tx = 53; ty = 16; tw = 240; bw = 75; bh = 23; g_icon_x = 8; g_icon_y = 16; }    /* SETUPX dialog 122 */
    dc = GetDC(g_dlg);
    old = SelectObject(dc, f);
    th = text_height(dc, body, tw);
    for (i = 0; i < g_scr.nkey; i++) {
        int t = LOWORD(GetTextExtent(dc, g_scr.keylabel[i], strlen(g_scr.keylabel[i]))) + 16;
        if (t > bw) bw = t;
    }
    SelectObject(dc, old);
    ReleaseDC(g_dlg, dc);
    if (g_window == W_DISC) h = ty + (th < 32 ? 32 : th) + 20 + bh + 12;
    else { h = ty + th + 14; if (h < 158) h = 158; }

    GetWindowRect(g_dlg, &wr);
    GetClientRect(g_dlg, &cr);
    wr.right = w + (wr.right - wr.left - cr.right);
    wr.bottom = h + (wr.bottom - wr.top - cr.bottom);
    if (g_window == W_DISC) { x = (640 - wr.right) / 2; y = (480 - wr.bottom) / 2; }    /* a message box: mid-screen */
    else {
        x = LEFT_W + 1 + (640 - LEFT_W - wr.right) / 2;
        y = TOP_H + (480 - TOP_H - BOT_H - wr.bottom) / 2;
    }
    SetWindowText(g_dlg, g_scr.title);
    MoveWindow(g_dlg, x, y, wr.right, wr.bottom, TRUE);

    g_body = CreateWindow("STATIC", body, WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
                          tx, ty, tw, th, g_dlg, (HMENU)ID_BODY, g_inst, NULL);
    SendMessage(g_body, WM_SETFONT, (WPARAM)f, 0);
    if (g_window == W_DISC) {
        x = (w - g_scr.nkey * bw - (g_scr.nkey - 1) * 16) / 2;
        for (i = 0; i < g_scr.nkey; i++, x += bw + 16) add_button(i, x, h - 12 - bh, bw, bh, f, i == 0);
    } else {                                    /* down the right: go on, give up; apart from them, the rest */
        static const int at[] = { 16, 44, 93, 122 };
        int k, pass;
        for (pass = 0; pass < 3; pass++)
            for (i = 0; i < g_scr.nkey; i++) {
                k = !strcmp(g_scr.keyname[i], "ENTER") ? 0 : !strcmp(g_scr.keyname[i], "F3") ? 1 : 2;
                if (k != pass || n > 3) continue;
                if (pass == 2 && n < 2) n = 2;
                add_button(i, w - 12 - bw, at[n], bw, bh, f, pass == 0);
                n++;
            }
    }
    ShowWindow(g_dlg, SW_SHOW);
    InvalidateRect(g_dlg, NULL, TRUE);
    SetFocus(g_dlg);
    InvalidateRect(g_main, NULL, FALSE);
}

static void build_dialog(void)
{
    HDC dc;
    HFONT old;
    int w = 440, pad, y, bodyh = 0, listh = 0, gaugeh = 0, btnw, btnh, x, i, line;
    int tx, tw, top;
    int areaw = 640 - LEFT_W, areah = 480 - TOP_H - BOT_H, h, longbody = 0;
    RECT wr;
    TEXTMETRIC tm;
    static char body[4096];

    destroy_controls();
    if (copying_alone()) {
        ShowWindow(g_dlg, SW_HIDE);
        SetFocus(g_main);
        InvalidateRect(g_main, NULL, FALSE);
        return;
    }
    if (g_window != W_SCREEN) { build_popup(); return; }
    g_icon_x = g_icon_y = 12;
    body[0] = 0;
    for (i = 0; i < g_scr.npara; i++) {
        if (i) strcat(body, "\r\n\r\n");
        if (strlen(body) + strlen(g_scr.para[i]) + 8 < sizeof(body)) strcat(body, g_scr.para[i]);
    }

    /* measured in MS Sans Serif, as the controls use it */
    dc = GetDC(g_dlg);
    old = SelectObject(dc, g_fui);
    GetTextMetrics(dc, &tm);
    line = tm.tmHeight + tm.tmExternalLeading;
    pad = 12;
    tx = pad + 32 + pad;                        /* text starts right of the icon */
    tw = w - tx - pad;
    if (body[0]) bodyh = text_height(dc, body, tw);
    if (bodyh > 20 * line) { bodyh = 20 * line; longbody = 1; }
    /* the gauge as setupdd lays it out: caption, percentage, then the bar */
    if (g_scr.percent >= 0) gaugeh = (g_scr.gauge_text[0] ? line + 6 : 0) + line + 2 + line + 6;
    if (g_scr.nitem) listh = (g_scr.nitem > 6 ? 6 : g_scr.nitem) * (line + 3) + 4;
    btnw = 0;
    for (i = 0; i < g_scr.nkey; i++) {
        int t = LOWORD(GetTextExtent(dc, g_scr.keylabel[i], strlen(g_scr.keylabel[i]))) + 4 * tm.tmAveCharWidth;
        if (t > btnw) btnw = t;
    }
    if (btnw < 75) btnw = 75;
    btnh = 23;
    SelectObject(dc, old);
    ReleaseDC(g_dlg, dc);

    top = (bodyh ? bodyh + pad : 0) + (listh ? listh + pad : 0) + (gaugeh ? gaugeh + pad : 0);
    if (top < 32 + pad) top = 32 + pad;         /* at least the icon */
    h = pad + top + (g_scr.nkey ? btnh + pad : 0);

    {   /* frame and caption as this Windows really draws them */
        RECT cr;
        GetWindowRect(g_dlg, &wr);
        GetClientRect(g_dlg, &cr);
        wr.right = w + (wr.right - wr.left - cr.right);
        wr.bottom = h + (wr.bottom - wr.top - cr.bottom);
        wr.left = wr.top = 0;
    }
    if (wr.bottom > areah - 4) {
        int cut = wr.bottom - (areah - 4);
        h -= cut; wr.bottom -= cut;
        if (bodyh > cut) bodyh -= cut;
    }
    SetWindowText(g_dlg, g_scr.title);
    /* centred beside the left panel */
    MoveWindow(g_dlg, LEFT_W + 1 + (areaw - wr.right) / 2, TOP_H + (areah - wr.bottom) / 2, wr.right, wr.bottom, TRUE);

    y = pad;
    if (body[0]) {
        if (longbody)
            g_body = CreateWindow("EDIT", body, WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL |
                                  ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                  tx, y, tw, bodyh, g_dlg, (HMENU)ID_BODY, g_inst, NULL);
        else
            g_body = CreateWindow("STATIC", body, WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
                                  tx, y, tw, bodyh, g_dlg, (HMENU)ID_BODY, g_inst, NULL);
        SendMessage(g_body, WM_SETFONT, (WPARAM)g_fui, 0);
        y += bodyh + pad;
    }
    if (listh) {
        g_list = CreateWindow("LISTBOX", "", WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | LBS_NOTIFY,
                              tx, y, tw, listh, g_dlg, (HMENU)ID_LIST, g_inst, NULL);
        SendMessage(g_list, WM_SETFONT, (WPARAM)g_fui, 0);
        for (i = 0; i < g_scr.nitem; i++) SendMessage(g_list, LB_ADDSTRING, 0, (LPARAM)(LPSTR)g_scr.item[i]);
        SendMessage(g_list, LB_SETCURSEL, g_scr.sel, 0);
        y += listh + pad;
    }
    if (gaugeh) {
        g_gauge_caption = y;
        g_gauge_pct = y + (g_scr.gauge_text[0] ? line + 6 : 0);
        g_gauge.left = tx;
        g_gauge.right = tx + tw;
        g_gauge.top = g_gauge_pct + line + 2;
        g_gauge.bottom = g_gauge.top + line + 6;
        g_gauge_area = g_gauge;
        g_gauge_area.top = g_gauge_pct;
        y += gaugeh + pad;
    }

    /* buttons right-aligned at the bottom, as in 98's setup dialogs */
    x = w - pad - g_scr.nkey * btnw - (g_scr.nkey - 1) * 6;
    if (x < tx) {
        btnw = (w - tx - pad - (g_scr.nkey - 1) * 6) / (g_scr.nkey ? g_scr.nkey : 1);
        x = tx;
    }
    for (i = 0; i < g_scr.nkey; i++) {
        g_btn[i] = CreateWindow("BUTTON", g_scr.keylabel[i], WS_CHILD | WS_VISIBLE |
                                (i == 0 ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
                                x, h - pad - btnh, btnw, btnh, g_dlg, (HMENU)(ID_KEY + i), g_inst, NULL);
        SendMessage(g_btn[i], WM_SETFONT, (WPARAM)g_fui, 0);
        x += btnw + 6;
    }
    ShowWindow(g_dlg, SW_SHOW);
    InvalidateRect(g_dlg, NULL, TRUE);
    SetFocus(g_dlg);
    InvalidateRect(g_main, NULL, FALSE);
}

static void send_key(unsigned short k) { br_key(k); }

/* move setupdd's highlight towards the item the user picked, one key per screen */
static void chase_target(void)
{
    int hl;
    if (g_target < 0) return;
    hl = g_scr.sel >= 0 ? g_scr.item_row[g_scr.sel] : -1;
    if (hl == g_target || hl < 0 || hl == g_last_hl) {
        if (hl == g_target && g_target_enter) send_key(0x1C);
        g_target = -1; g_last_hl = -1;
        return;
    }
    g_last_hl = hl;
    send_key(hl < g_target ? (K_E0 | 0x50) : (K_E0 | 0x48));
}

/* how much of w setupdd's bar covers, by its own cells */
static int bar_width(int w)
{
    if (!g_have_screen || g_scr.percent < 0) return !g_copied ? 0 : g_step > 4 || g_last_pct >= 95 ? w :
        (int)((long)w * g_last_pct / 100);      /* past the copying: full; an error on the way: as it was */
    if (g_step == 4) g_last_pct = g_scr.percent;
    if (g_scr.bar_cells) return (int)((long)w * g_scr.bar_filled / g_scr.bar_cells);
    return (int)((long)w * g_scr.percent / 100);
}

/* the bar follows setupdd's own; what is already green stays as it is */
static int g_bar_shown;

static void draw_bar(HDC dc)
{
    RECT r;
    HBRUSH g;
    int w = bar_width(121);
    if (w == g_bar_shown) return;
    r.top = 353; r.bottom = 365;
    r.left = 29 + (w > g_bar_shown ? g_bar_shown : w);
    r.right = 29 + (w > g_bar_shown ? w : g_bar_shown);
    g = CreateSolidBrush(w > g_bar_shown ? RGB(0, 255, 0) : RGB(255, 255, 255));
    FillRect(dc, &r, g);
    DeleteObject(g);
    g_bar_shown = w;
}

static void update_bar(void)
{
    HDC dc = GetDC(g_main);
    draw_bar(dc);
    ReleaseDC(g_main, dc);
}

static void poll_setupdd(void)
{
    unsigned short serial = br_serial();
    if (serial == g_serial) return;
    g_serial = serial;
    br_screen(g_raw);
    parse_screen();
    if (!g_scr.title[0] && !g_scr.npara && !g_scr.nkey) {      /* setupdd has not drawn yet */
        if (g_have_screen) { g_have_screen = 0; destroy_controls(); ShowWindow(g_dlg, SW_HIDE); InvalidateRect(g_main, NULL, TRUE); }
        update_full();
        g_shape = 0xFFFFFFFFul;
        return;
    }
    g_have_screen = 1;
    pick_window();
    update_step();
    if (g_step == 4 && g_scr.percent >= 0 && !g_copied) {
        g_copying = g_copied = 1;
        InvalidateRect(g_main, NULL, FALSE);
    }
    pick_icon();
    if (g_full && copying_alone()) {            /* only the bar changes: no redrawing, no flicker */
        g_shape = g_scr.shape;
        update_bar();
        return;
    }
    update_full();
    if (g_scr.shape != g_shape) {
        g_shape = g_scr.shape;
        build_dialog();
    } else {
        RECT st;
        /* same screen, new numbers or highlight */
        if (g_list) SendMessage(g_list, LB_SETCURSEL, g_scr.sel, 0);
        if (g_scr.percent >= 0) InvalidateRect(g_dlg, &g_gauge_area, TRUE);
        st.left = 0; st.top = 330; st.right = LEFT_W; st.bottom = 480 - BOT_H;    /* bar and status */
        InvalidateRect(g_main, &st, FALSE);
    }
    chase_target();
}

/* VK -> set-1 scancode for keys passed straight to setupdd */
static unsigned short vk_scan(WPARAM vk)
{
    switch (vk) {
    case VK_RETURN: return 0x1C;
    case VK_ESCAPE: return 0x01;
    case VK_BACK:   return 0x0E;
    case VK_TAB:    return 0x0F;
    case VK_SPACE:  return 0x39;
    case VK_UP:     return K_E0 | 0x48;
    case VK_DOWN:   return K_E0 | 0x50;
    case VK_LEFT:   return K_E0 | 0x4B;
    case VK_RIGHT:  return K_E0 | 0x4D;
    case VK_PRIOR:  return K_E0 | 0x49;
    case VK_NEXT:   return K_E0 | 0x51;
    case VK_HOME:   return K_E0 | 0x47;
    case VK_END:    return K_E0 | 0x4F;
    case VK_DELETE: return K_E0 | 0x53;
    case VK_INSERT: return K_E0 | 0x52;
    }
    if (vk >= VK_F1 && vk <= VK_F10) return (unsigned short)(0x3B + vk - VK_F1);
    if (vk == VK_F11) return 0x57;
    if (vk == VK_F12) return 0x58;
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        char n[2]; n[0] = (char)vk; n[1] = 0;
        return keycode(n);
    }
    return 0;
}

static void draw_bmp(HDC dc, HBITMAP b, int x, int y)
{
    HDC m = CreateCompatibleDC(dc);
    BITMAP bm;
    HBITMAP ob;
    GetObject(b, sizeof bm, &bm);
    ob = SelectObject(m, b);
    BitBlt(dc, x, y, bm.bmWidth, bm.bmHeight, m, 0, 0, SRCCOPY);
    SelectObject(m, ob);
    DeleteDC(m);
}

/* the white dots of a black and white bitmap, in a stock brush's colour */
static void draw_mask(HDC dc, HBITMAP b, int x, int y, int brush)
{
    HDC m = CreateCompatibleDC(dc);
    BITMAP bm;
    HBITMAP ob;
    HBRUSH old = SelectObject(dc, GetStockObject(brush));
    GetObject(b, sizeof bm, &bm);
    ob = SelectObject(m, b);
    SetTextColor(dc, RGB(0, 0, 0));
    SetBkColor(dc, RGB(255, 255, 255));
    BitBlt(dc, x, y, bm.bmWidth, bm.bmHeight, m, 0, 0, 0x00E20746L);     /* DSPDxax: brush where it is white */
    SelectObject(m, ob);
    SelectObject(dc, old);
    DeleteDC(m);
}

/* XP's setup screen, from XP's own pictures of it */
static void paint(HDC dc)
{
    RECT r;

    draw_bmp(dc, g_top, 0, 0);
    draw_bmp(dc, g_bottom, 0, 480 - BOT_H);
    /* once the questions are over it is "Preparing installation"; the bar comes with the copying */
    draw_bmp(dc, g_copying || g_step >= 3 ? g_left_copy : g_left_ask, 0, TOP_H);
    if (!g_copying) {
        r.left = 20; r.top = 330; r.right = 160; r.bottom = 372;
        FillRect(dc, &r, g_navy);
    }
    r.left = PANEL_W; r.right = 640; r.top = TOP_H; r.bottom = 480 - BOT_H;
    if ((g_full || g_window != W_SCREEN) && !g_bb_head) {                 /* the billboard, and navy around it */
        ExcludeClipRect(dc, BOARD_X, BOARD_Y, BOARD_X + BOARD_W, BOARD_Y + BOARD_H);
        FillRect(dc, &r, g_navy);
        SelectClipRgn(dc, NULL);
        draw_bmp(dc, g_board, BOARD_X, BOARD_Y);
    } else {
        FillRect(dc, &r, g_navy);
        if (g_full || g_window != W_SCREEN) {   /* it stays up behind those two windows */
            draw_mask(dc, g_bb_head, BOARD_X + 2, BB_HEAD_Y + 2, BLACK_BRUSH);
            draw_mask(dc, g_bb_head, BOARD_X, BB_HEAD_Y, WHITE_BRUSH);
            draw_mask(dc, g_bb_body, BOARD_X, g_bb_y[g_bb] - 4, WHITE_BRUSH);
        }
    }
    if (g_copying) {
        draw_bmp(dc, g_dot[g_dots], DOTS_X, DOTS_Y);
        g_bar_shown = 0;
        draw_bar(dc);
    }
    if (!g_full && g_have_screen && g_scr.status[0]) {  /* beside a window: what setupdd says it is at */
        HFONT old = SelectObject(dc, g_fui);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        r.left = 26; r.right = LEFT_W - 6; r.top = g_copying ? 371 : 336; r.bottom = 480 - BOT_H;
        DrawText(dc, g_scr.status, -1, &r, DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, old);
    }
}

/* text-mode colours, for setupdd's bar, as the solid colours of 3.1's display */
static COLORREF text_colour(int i)
{
    static const unsigned char c[16][3] = {
        {0,0,0},{0,0,128},{0,128,0},{0,128,128},{128,0,0},{128,0,128},{128,128,0},{192,192,192},
        {128,128,128},{0,0,255},{0,255,0},{0,255,255},{255,0,0},{255,0,255},{255,255,0},{255,255,255} };
    return RGB(c[i & 15][0], c[i & 15][1], c[i & 15][2]);
}

/* the icon, and the gauge drawn as setupdd draws it: caption and percentage
   centred above a framed bar that fills cell by cell, in setupdd's colours */
static void paint_dialog(HDC dc)
{
    RECT t, f;
    char pc[8];
    HBRUSH b;
    HFONT old;
    int filled;
    if (g_icon) DrawIcon(dc, g_icon_x, g_icon_y, g_icon);
    if (g_scr.percent < 0) return;
    old = SelectObject(dc, g_fui);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
    t.left = g_gauge.left; t.right = g_gauge.right;
    if (g_scr.gauge_text[0]) {
        t.top = g_gauge_caption; t.bottom = g_gauge_pct;
        DrawText(dc, g_scr.gauge_text, -1, &t, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    wsprintf(pc, "%d%%", g_scr.percent);
    t.top = g_gauge_pct; t.bottom = g_gauge.top;
    DrawText(dc, pc, -1, &t, DT_CENTER | DT_SINGLELINE);

    t = g_gauge;
    FrameRect(dc, &t, GetStockObject(BLACK_BRUSH));
    InflateRect(&t, -1, -1);
    f = t;
    if (g_scr.bar_cells)        /* setupdd's own cells */
        filled = (int)((long)(t.right - t.left) * g_scr.bar_filled / g_scr.bar_cells);
    else
        filled = (int)((long)(t.right - t.left) * g_scr.percent / 100);
    f.right = f.left + filled;
    b = CreateSolidBrush(text_colour(g_scr.bar_cells ? g_scr.bar_fill : 14));
    FillRect(dc, &f, b);
    DeleteObject(b);
    f.left = f.right; f.right = t.right;
    b = CreateSolidBrush(text_colour(g_scr.bar_cells ? g_scr.bar_empty : 1));
    FillRect(dc, &f, b);
    DeleteObject(b);
    SelectObject(dc, old);
}

/* what both windows do with commands and keys */
static int handle_input(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    (void)w;
    switch (m) {
    case WM_COMMAND:
        if (wp >= ID_KEY && wp < ID_KEY + MAXKEY) {
            send_key(g_scr.keycode[wp - ID_KEY]);
            SetFocus(g_dlg);
            return 1;
        }
        if (wp == ID_LIST && (HIWORD(lp) == LBN_SELCHANGE || HIWORD(lp) == LBN_DBLCLK)) {
            int i = (int)SendMessage(g_list, LB_GETCURSEL, 0, 0);
            if (i >= 0 && i < g_scr.nitem) {
                g_target = g_scr.item_row[i];
                g_target_enter = HIWORD(lp) == LBN_DBLCLK;
                g_last_hl = -1;
                chase_target();
            }
            SetFocus(g_dlg);
            return 1;
        }
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        unsigned short k = vk_scan(wp);
        if (k) { send_key(k); return 1; }
        return 0;
    }
    }
    return 0;
}

long FAR PASCAL __export dlg_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        paint_dialog(dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND:                         /* 98's copying problem is on gray */
        if (g_window == W_COPY) {
            RECT r;
            GetClientRect(w, &r);
            FillRect((HDC)wp, &r, GetStockObject(LTGRAY_BRUSH));
            return 1;
        }
        break;
    case WM_CTLCOLOR:
        if (g_window == W_COPY) {
            SetBkColor((HDC)wp, RGB(192, 192, 192));
            return (long)(WORD)GetStockObject(LTGRAY_BRUSH);
        }
        break;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_CLOSE) {        /* Close: setupdd's own way out */
            int i;
            for (i = 0; i < g_scr.nkey; i++)
                if (!strcmp(g_scr.keyname[i], "F3")) { send_key(g_scr.keycode[i]); return 0; }
            for (i = 0; i < g_scr.nkey; i++)
                if (!strcmp(g_scr.keyname[i], "ESC")) { send_key(g_scr.keycode[i]); return 0; }
            return 0;
        }
        break;
    case WM_CLOSE:
        return 0;
    }
    if (handle_input(w, m, wp, lp)) return 0;
    return DefWindowProc(w, m, wp, lp);
}

long FAR PASCAL __export main_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_MOUSEACTIVATE:                      /* a click on the background leaves the window its focus */
        return MA_NOACTIVATE;
    case WM_CREATE:
        SetTimer(w, 1, 150, NULL);
        SetTimer(w, 2, 55, NULL);
        return 0;
    case WM_TIMER:
        if (wp == 2) {                          /* the dots */
            int f = (int)(br_ms() / DOTS_MS % 20);
            if (g_copying && g_window == W_SCREEN && f != g_dots) {     /* they stop at an error */
                HDC dc = GetDC(w);
                g_dots = f;
                draw_bmp(dc, g_dot[g_dots], DOTS_X, DOTS_Y);
                ReleaseDC(w, dc);
            }
            return 0;
        }
        poll_setupdd();
        update_billboard();
        if (g_busy && g_have_screen && g_icon != LoadIcon(NULL, IDI_HAND)) {   /* 98's magnifier, animated */
            static int tick;
            if (++tick % 3 == 0) {
                RECT r;
                g_frame = (g_frame + 1) & 3;
                g_icon = g_ico_busy[g_frame];
                r.left = 12; r.top = 12; r.right = 44; r.bottom = 44;
                InvalidateRect(g_dlg, &r, TRUE);
            }
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        paint(dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_COMMAND:
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (handle_input(w, m, wp, lp)) return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(w, m, wp, lp);
}

int PASCAL WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASS wc;
    MSG msg;
    (void)cmd; (void)show;
    g_inst = inst;
    if (br_probe() != 0x5331) {
        MessageBox(NULL, "This program runs only inside Windows XP text-mode setup.", "Windows XP Setup",
                   MB_OK | MB_ICONSTOP);
        return 1;
    }
    g_upgrade = g_copying = br_upgrade();
    g_navy = CreateSolidBrush(NAVY);
    g_fui = make_font(-11, 0, "MS Sans Serif");
    {
        int i;
        g_ico_setup = LoadIcon(inst, MAKEINTRESOURCE(1));
        for (i = 0; i < 4; i++) g_ico_busy[i] = LoadIcon(inst, MAKEINTRESOURCE(i + 2));
        g_ico_cd = LoadIcon(inst, MAKEINTRESOURCE(6));
        g_top = LoadBitmap(inst, MAKEINTRESOURCE(701));
        g_bottom = LoadBitmap(inst, MAKEINTRESOURCE(702));
        g_left_ask = LoadBitmap(inst, MAKEINTRESOURCE(703));
        g_left_copy = LoadBitmap(inst, MAKEINTRESOURCE(704));
        g_board = LoadBitmap(inst, MAKEINTRESOURCE(705));
        for (i = 0; i < 20; i++) g_dot[i] = LoadBitmap(inst, MAKEINTRESOURCE(501 + i));
    }
    if (!prev) {
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = main_proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = "XPSetup";
        if (!RegisterClass(&wc)) return 1;
        wc.lpfnWndProc = dlg_proc;
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = "XPSetupScreen";
        if (!RegisterClass(&wc)) return 1;
    }
    set_palette(0);
    g_main = CreateWindow("XPSetup", "Windows XP Setup", WS_POPUP | WS_VISIBLE, 0, 0,
                          GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), NULL, NULL, inst, NULL);
    if (!g_main) return 1;
    /* setupdd's screens appear in this one: a plain 3.1 window with a caption,
       system menu and dialog frame, drawn by Windows itself */
    g_dlg = CreateWindowEx(WS_EX_DLGMODALFRAME, "XPSetupScreen", "", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                           LEFT_W + 40, TOP_H + 40, 400, 200, g_main, NULL, inst, NULL);
    if (!g_dlg) return 1;
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return 0;
}
