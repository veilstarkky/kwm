/* See LICENSE for license details. */
#ifndef KWM_H
#define KWM_H

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#define KWM_VERSION "0.1.0"

/* ------------------------------------------------------------------ */
/* compile-time limits: ALL state lives in static arrays, so the WM    */
/* never allocates after startup and its memory footprint is fixed.    */
/* ------------------------------------------------------------------ */
#define MAX_CLIENTS  256
#define MAX_TAGS     9
#define MAX_MONS     4
#define MAX_BINDS    64
#define MAX_RULES    32
#define MAX_NAME     64
#define MAX_CLASS    32
#define MAX_CMD      128
#define MAX_FONT     128
#define MAX_FMT      128

#ifdef KWM_XRANDR
#include <X11/extensions/Xrandr.h>
#endif

/* atom arrays indices (Xatom.h defines neither; same approach as dwm) */
enum { WMProtocols, WMDelete, WMState, WMTakeFocus, WMLast };
enum {
	NetSupported, NetWMName, NetWMState, NetWMCheck, NetWMFullscreen,
	NetActiveWindow, NetWMWindowType, NetWMWindowTypeDialog, NetClientList,
	NetCurrentDesktop, NetNumberOfDesktops, NetDesktopNames, NetCloseWindow,
	NetLast
};

/* ------------------------------------------------------------------ */
/* core types                                                          */
/* ------------------------------------------------------------------ */
typedef struct {
	Bool   used;
	Window win;
	int    mon;                  /* monitor index */
	unsigned int tags;           /* tag bitmask */
	Bool   floating, fullscreen, pinned, fixed, neverfocus;
	int    x, y, w, h;           /* current geometry (includes border) */
	int    ox, oy, ow, oh;       /* geometry saved before fullscreen/float */
	int    bw;                   /* border width */
	int    oldbw;                /* border width before we took over */
	char   name[MAX_NAME], class[MAX_CLASS], inst[MAX_CLASS];
	/* WM size hints (ICCCM) */
	int    basew, baseh, incw, inch, maxw, maxh, minw, minh;
	float  mina, maxa;
	Bool   hintsvalid;
} Client;

typedef struct {
	int layout;                  /* index into layout_names[] */
} Tag;

typedef struct {
	int    num;
	int    mx, my, mw, mh;       /* full monitor geometry */
	int    wx, wy, ww, wh;       /* work area (bar excluded) */
	int    by;                   /* bar y */
	Window barwin;
} Monitor;

/* bind kinds */
enum { B_SPAWN, B_FUNC, B_TAGMOVE, B_TAGSWAP };

/* built-in function ids (name -> id table lives in config.c) */
enum {
	F_CLOSE, F_QUIT,
	F_FOCUS_NEXT, F_FOCUS_PREV,
	F_FOCUS_MON_NEXT, F_FOCUS_MON_PREV,
	F_MOVE_MON_NEXT, F_MOVE_MON_PREV,
	F_MASTER_NEXT, F_MASTER_PREV,
	F_MASTER_INC, F_MASTER_DEC,
	F_MOVE_UP, F_MOVE_DOWN, F_MOVE_LEFT, F_MOVE_RIGHT,
	F_RESIZE_UP, F_RESIZE_DOWN, F_RESIZE_LEFT, F_RESIZE_RIGHT,
	F_GAP_INC, F_GAP_DEC,
	F_TOGGLE_FLOAT, F_GLOBAL_FLOAT, F_FULLSCREEN,
	F_MONOCLE, F_PIN, F_RELOAD, F_CENTRE,
	F_NEXT_LAYOUT, F_PREV_LAYOUT, F_TOGGLE_BAR,
	F_COUNT
};

typedef struct {
	KeySym       ks;
	unsigned int mask;
	int          type;
	int          func;           /* B_FUNC */
	int          tag;            /* B_TAGMOVE / B_TAGSWAP: 0-based */
	char         cmd[MAX_CMD];   /* B_SPAWN */
} Bind;

/* fully parsed configuration (see config.c) */
typedef struct {
	/* geometry / tiling */
	unsigned int borderpx, gaps, snap;
	unsigned int master_pct, master_count, mastep;
	unsigned int moveamt, resizeamt, throttle;
	/* behaviour */
	Bool   focusffm;             /* focus follows mouse */
	Bool   warp;                 /* warp pointer to focused window */
	Bool   floatontop;
	Bool   newwinfocus;
	Bool   newwinmaster;
	Bool   showbar, bartop;
	Bool   resizehints;
	char   shell[64];            /* interpreter used for bind commands */
	/* bar */
	unsigned int barh;
	char   barfont[MAX_FONT], clockfmt[32];
	char   tagname[MAX_TAGS][16];
	/* colours (0xRRGGBB) */
	unsigned int col_focused, col_unfocused, col_pinned;
	unsigned int col_barbg, col_barfg, col_baraccent;
	/* rules */
	int    nfloat, nfullscreen;
	char   floatpat[MAX_RULES][MAX_CLASS];
	char   fspat[MAX_RULES][MAX_CLASS];
	/* keymap */
	unsigned int modmask;
	int    nbinds;
	Bind   binds[MAX_BINDS];
} Config;

extern Config cfg;

/* layouts (keep in sync with layout_names[] in kwm.c) */
extern const char *const layout_names[];
#define NLAYOUTS 2

/* ------------------------------------------------------------------ */
/* hand-written x86_64 assembly helpers (Linux only).                  */
/* These sit on the hottest paths (window lookup per X event).         */
/* Build with KWM_NO_ASM=1 to force the portable C fallbacks.          */
/* ------------------------------------------------------------------ */
#if defined(__x86_64__) && defined(__linux__) && !defined(KWM_NO_ASM)
int kwm_streq(const char *a, const char *b);
int kwm_win_find(const unsigned long *wins, int n, unsigned long w);
#else
static inline int
kwm_streq(const char *a, const char *b)
{
	while (*a && *a == *b) { a++; b++; }
	return *a == *b;
}

static inline int
kwm_win_find(const unsigned long *wins, int n, unsigned long w)
{
	int i;
	for (i = 0; i < n; i++)
		if (wins[i] == w)
			return i;
	return -1;
}
#endif

/* ------------------------------------------------------------------ */
/* kwm.c                                                               */
/* ------------------------------------------------------------------ */
extern Display *dpy;
extern int      screen;
extern Window   root;
extern Client   clients[MAX_CLIENTS];
extern int      nclients;
extern unsigned long clientwins[MAX_CLIENTS]; /* parallel id array (asm scan) */
extern Monitor  mons[MAX_MONS];
extern int      nmons;
extern Monitor *selmon;
extern Tag      tags[MAX_TAGS];
extern int      curtag;
extern Client  *sel;
extern int      running;

void    die(const char *fmt, ...);
Client *wintoclient(Window w);
Monitor *recttomon(int x, int y, int w, int h);
void    arrange(Monitor *m);
void    focus(Client *c, Bool nowarp);
void    spawn(const char *cmd);
void    setfullscreen(Client *c, Bool on);
void    updateclientlist(void);
void    setclientstate(Client *c, long state);
int     sendevent(Client *c, Atom proto);
unsigned long alloc_color(unsigned int rgb, unsigned long fallback);
Monitor *dirtomon(int dir);
void    updatetitle(Client *c);
int     gettextprop(Window w, Atom atom, char *text, unsigned int size);
void    do_reload(void);
const char *cfg_path(void);

/* ------------------------------------------------------------------ */
/* config.c                                                            */
/* ------------------------------------------------------------------ */
void        cfg_defaults(void);
int         cfg_load(const char *path, int strict); /* 0 ok, -1 open error */
const char *cfg_errstr(void);
int         func_index(const char *name);           /* name -> F_* or -1 */
void        cfg_dump(FILE *out);                    /* canonical dump (tests) */

/* ------------------------------------------------------------------ */
/* bar.c                                                               */
/* ------------------------------------------------------------------ */
void bar_create(Monitor *m);
void bar_destroy(Monitor *m);
void bar_draw(Monitor *m);
void bar_draw_all(void);
void bar_tick(void);   /* ~1 Hz: clock refresh */
void bar_reload(void); /* after config reload */
int  bar_tag_at(Monitor *m, int x); /* tag index at bar x, or -1 */

#endif /* KWM_H */