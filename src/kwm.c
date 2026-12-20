/* See LICENSE for license details.
 *
 * kwm — a minimal dynamic window manager, inspired by dwm (suckless).
 *
 * Design goals, in order:
 *   1. tiny + fast: one process, static arrays, zero heap after startup,
 *      libX11 only, hand-tuned x86_64 asm on the hottest path.
 *   2. tiling that just works: master/stack + monocle, gaps, borders.
 *   3. configuration you never compile: a plain-text file in
 *      ~/.config/kwm/config, re-read live (inotify / SIGHUP / keybind).
 *   4. focus follows the pointer ("crosshair" auto-focus).
 *
 * Window/geometry convention: c->x/y/w/h are the full window geometry
 * as the X server sees it (border included), in root coordinates.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <ctype.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <limits.h>
#include <locale.h>
#include <sys/wait.h>
#include <sys/select.h>
#include <sys/time.h>
#ifdef __linux__
#include <sys/inotify.h>
#endif

#include <X11/Xproto.h>  /* X_* request codes for the error handler */
#include <X11/XKBlib.h>  /* XkbKeycodeToKeysym */
#include "kwm.h"

#define MAX(a, b)  ((a) > (b) ? (a) : (b))
#define MIN(a, b)  ((a) < (b) ? (a) : (b))
#define CLEANMASK(m) ((m) & ~(LockMask | numlockmask))
#define LENGTH(x)   (sizeof(x) / sizeof((x)[0]))

enum { L_MASTER = 0, L_MONOCLE = 1 };

/* ------------------------------------------------------------------ */
/* globals                                                             */
/* ------------------------------------------------------------------ */
Display *dpy;
int      screen;
Window   root;
Client   clients[MAX_CLIENTS];
int      nclients;
unsigned long clientwins[MAX_CLIENTS];
Monitor  mons[MAX_MONS];
int      nmons;
Monitor *selmon;
Tag      tags[MAX_TAGS];
int      curtag;
Client  *sel;
int      running = 1;

static int sw, sh;                    /* screen size */
static unsigned int numlockmask;
static unsigned long px_focused, px_unfocused, px_pinned;
static Window wmcheckwin;
static Bool globalfloat;              /* runtime "global_floating" toggle */
static unsigned long last_ffm;        /* focus-follows-mouse throttle */
static char cfgpath[PATH_MAX];        /* config path in use */

static Atom wmatom[WMLast], netatom[NetLast];
static int (*xerrorxlib)(Display *, XErrorEvent *);

#ifdef KWM_XRANDR
static int rr_ebase = -1, rr_errbase;
static Bool rr_ok;
#endif

static void applyrules(Client *c);
static int  clamp_mon(int i);
static long getstate(Window w);
static Atom getatomprop(Window w, Atom prop);
static void buttonpress(XEvent *e);
static void checkotherwm(void);
static void cleanup(void);
static void clientmessage(XEvent *e);
static void configure(Client *c);
static void configurenotify(XEvent *e);
static void configurerequest(XEvent *e);
static void destroynotify(XEvent *e);
static void enternotify(XEvent *e);
static void exec_bind(const Bind *b);
static void expose(XEvent *e);
static void focusin(XEvent *e);
static void grabkeys(void);
static void keypress(XEvent *e);
static void manage(Window w, XWindowAttributes *wa);
static void mappingnotify(XEvent *e);
static void maprequest(XEvent *e);
static void motionnotify(XEvent *e);
static void propertynotify(XEvent *e);
static void run_command(int func);
static void scan(void);
static void setfocus(Client *c);
static void unmanage(Client *c, int destroyed);
static void unmapnotify(XEvent *e);
static void updatebarpos(Monitor *m);
static void updatebars(void);
static int  updategeom(void);
static void updatenumlockmask(void);
static void updatesizehints(Client *c);
static void updatewmhints(Client *c);
static void view_tag(int t);
static void tag_to(int t);
static Monitor *wintomon_(Window w);
static int xerror(Display *dpy, XErrorEvent *ee);
static int xerrordummy(Display *dpy, XErrorEvent *ee);
static int xerrorstart(Display *dpy, XErrorEvent *ee);
static int applysizehints(Client *c, int *x, int *y, int *w, int *h, int interact);
static void resize(Client *c, int x, int y, int w, int h, int interact);
static void resizeclient(Client *c, int x, int y, int w, int h);
static void restack_(Monitor *m);
static void tile(Monitor *m);
static void monocle(Monitor *m);
static void close_window(void);
static void master_swap(int dir);
static void move_win(Client *c, int dx, int dy);
static void resize_win(Client *c, int dw, int dh);
static void snapwin(Client *c);
static Bool isfloating(const Client *c);
static Bool vis(const Client *c, const Monitor *m);
static void update_border(Client *c);
static void alloc_colors(void);
static long long now_ms(void);

static void (*handler[LASTEvent]) (XEvent *) = {
	[ButtonPress]      = buttonpress,
	[ClientMessage]    = clientmessage,
	[ConfigureRequest] = configurerequest,
	[ConfigureNotify]  = configurenotify,
	[DestroyNotify]    = destroynotify,
	[EnterNotify]      = enternotify,
	[Expose]           = expose,
	[FocusIn]          = focusin,
	[KeyPress]         = keypress,
	[MappingNotify]    = mappingnotify,
	[MapRequest]       = maprequest,
	[MotionNotify]     = motionnotify,
	[PropertyNotify]   = propertynotify,
	[UnmapNotify]      = unmapnotify,
};

/* ------------------------------------------------------------------ */
/* misc utilities                                                      */
/* ------------------------------------------------------------------ */
void
die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	if (fmt[0] && fmt[strlen(fmt) - 1] == ':') {
		fputc(' ', stderr);
		perror(NULL);
	}
	fputc('\n', stderr);
	exit(1);
}

long long
now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

const char *
cfg_path(void)
{
	static char buf[PATH_MAX];
	const char *e, *home, *xdg;

	e = getenv("KWM_CONFIG");
	if (e && *e)
		return e;
	xdg = getenv("XDG_CONFIG_HOME");
	if (xdg && *xdg) {
		snprintf(buf, sizeof(buf), "%s/kwm/config", xdg);
		return buf;
	}
	home = getenv("HOME");
	if (!home || !*home)
		home = "/";
	snprintf(buf, sizeof(buf), "%s/.config/kwm/config", home);
	return buf;
}

Client *
wintoclient(Window w)
{
	int i = kwm_win_find(clientwins, nclients, (unsigned long)w);
	return i >= 0 ? &clients[i] : NULL;
}

static Bool
vis(const Client *c, const Monitor *m)
{
	return c->used && ((c->tags >> curtag) & 1) && c->mon == m->num;
}

static Bool
isfloating(const Client *c)
{
	return c->floating || globalfloat || c->fixed;
}

Monitor *
dirtomon(int dir)
{
	int i;
	if (nmons < 2)
		return selmon;
	i = (selmon->num + dir) % nmons;
	if (i < 0)
		i += nmons;
	return &mons[i];
}

Monitor *
recttomon(int x, int y, int w, int h)
{
	Monitor *m, *r = selmon;
	int a, best = 0;

	for (m = mons; m < mons + nmons; m++) {
		a = MAX(0, MIN(x + w, m->mx + m->mw) - MAX(x, m->mx)) *
		    MAX(0, MIN(y + h, m->my + m->mh) - MAX(y, m->my));
		if (a > best) {
			best = a;
			r = m;
		}
	}
	return r;
}

static Monitor *
wintomon_(Window w)
{
	int i, x, y;
	unsigned int dui;
	Window dummy;

	for (i = 0; i < nmons; i++)
		if (mons[i].barwin == w)
			return &mons[i];
	if (w == root && XQueryPointer(dpy, root, &dummy, &dummy,
	                               &x, &y, &i, &i, &dui))
		return recttomon(x, y, 1, 1);
	return selmon;
}

unsigned long
alloc_color(unsigned int rgb, unsigned long fallback)
{
	XColor c;
	c.pixel = 0;
	c.red   = (unsigned short)(((rgb >> 16) & 0xff) * 257);
	c.green = (unsigned short)(((rgb >> 8) & 0xff) * 257);
	c.blue  = (unsigned short)((rgb & 0xff) * 257);
	c.flags = DoRed | DoGreen | DoBlue;
	if (!XAllocColor(dpy, DefaultColormap(dpy, screen), &c))
		return fallback;
	return c.pixel;
}

static void
alloc_colors(void)
{
	px_focused   = alloc_color(cfg.col_focused,   BlackPixel(dpy, screen));
	px_unfocused = alloc_color(cfg.col_unfocused, WhitePixel(dpy, screen));
	px_pinned    = alloc_color(cfg.col_pinned,    WhitePixel(dpy, screen));
}

static void
update_border(Client *c)
{
	unsigned long p = c->pinned ? px_pinned
	                            : (c == sel ? px_focused : px_unfocused);
	XSetWindowBorder(dpy, c->win, p);
}

/* ------------------------------------------------------------------ */
/* X property helpers                                                  */
/* ------------------------------------------------------------------ */
static Atom
getatomprop(Window w, Atom prop)
{
	int format;
	unsigned long nitems, bytes_after;
	unsigned char *p = NULL;
	Atom type, atom = None;

	if (XGetWindowProperty(dpy, w, prop, 0, 1, False, XA_ATOM,
	                       &type, &format, &nitems, &bytes_after, &p) == Success && p) {
		if (nitems > 0 && format == 32)
			atom = *(Atom *)p;
		XFree(p);
	}
	return atom;
}

int
gettextprop(Window w, Atom atom, char *text, unsigned int size)
{
	char **list = NULL;
	int n;
	XTextProperty name;

	if (!text || !size)
		return 0;
	text[0] = '\0';
	if (!XGetTextProperty(dpy, w, &name, atom) || !name.nitems)
		return 0;
	if (name.encoding == XA_STRING) {
		snprintf(text, size, "%s", (char *)name.value);
	} else if (XmbTextPropertyToTextList(dpy, &name, &list, &n) >= Success && n > 0 && *list) {
		snprintf(text, size, "%s", *list);
		XFreeStringList(list);
	}
	XFree(name.value);
	return 1;
}

void
updatetitle(Client *c)
{
	if (!gettextprop(c->win, netatom[NetWMName], c->name, sizeof(c->name)))
		gettextprop(c->win, XA_WM_NAME, c->name, sizeof(c->name));
	if (!c->name[0])
		snprintf(c->name, sizeof(c->name), "broken");
}

void
setclientstate(Client *c, long state)
{
	long data[] = { state, None };
	XChangeProperty(dpy, c->win, wmatom[WMState], wmatom[WMState], 32,
		PropModeReplace, (unsigned char *)data, 2);
}

int
sendevent(Client *c, Atom proto)
{
	int n, exists = 0;
	Atom *protocols;
	XEvent ev;

	if (XGetWMProtocols(dpy, c->win, &protocols, &n)) {
		while (!exists && n--)
			exists = protocols[n] == proto;
		XFree(protocols);
	}
	if (exists) {
		ev.type = ClientMessage;
		ev.xclient.window = c->win;
		ev.xclient.message_type = wmatom[WMProtocols];
		ev.xclient.format = 32;
		ev.xclient.data.l[0] = proto;
		ev.xclient.data.l[1] = CurrentTime;
		XSendEvent(dpy, c->win, False, NoEventMask, &ev);
	}
	return exists;
}

/* ------------------------------------------------------------------ */
/* monitors                                                            */
/* ------------------------------------------------------------------ */
static int
updategeom(void)
{
	int i, n = 0, dirty = 0;
	int nx[MAX_MONS], ny[MAX_MONS], nw[MAX_MONS], nh[MAX_MONS];

#ifdef KWM_XRANDR
	if (rr_ok) {
		XRRScreenResources *res = XRRGetScreenResources(dpy, root);
		if (res) {
			for (i = 0; i < res->ncrtc && n < MAX_MONS; i++) {
				XRRCrtcInfo *ci = XRRGetCrtcInfo(dpy, res, res->crtcs[i]);
				if (ci) {
					if (ci->width > 0 && ci->height > 0) {
						nx[n] = ci->x; ny[n] = ci->y;
						nw[n] = ci->width; nh[n] = ci->height;
						n++;
					}
					XRRFreeCrtcInfo(ci);
				}
			}
			XRRFreeScreenResources(res);
		}
	}
#endif
	if (n == 0) { /* single monitor covering the screen */
		nx[0] = 0; ny[0] = 0;
		nw[0] = sw; nh[0] = sh;
		n = 1;
	}

	if (n != nmons)
		dirty = 1;
	else
		for (i = 0; i < n; i++)
			if (mons[i].mx != nx[i] || mons[i].my != ny[i] ||
			    mons[i].mw != nw[i] || mons[i].mh != nh[i]) {
				dirty = 1;
				break;
			}
	if (!dirty)
		return 0;

	/* clients on monitors that disappeared move to monitor 0 */
	if (n < nmons) {
		for (i = 0; i < nmons; i++) {
			if (mons[i].barwin) {
				bar_destroy(&mons[i]);
			}
		}
		for (i = 0; i < nclients; i++)
			if (clients[i].mon >= n)
				clients[i].mon = 0;
	}
	nmons = n;
	for (i = 0; i < n; i++) {
		mons[i].num = i;
		mons[i].mx = nx[i]; mons[i].my = ny[i];
		mons[i].mw = nw[i]; mons[i].mh = nh[i];
		mons[i].barwin = None;
	}
	selmon = &mons[0];
	return 1;
}

static void
updatebarpos(Monitor *m)
{
	m->wx = m->mx;
	m->ww = m->mw;
	m->wy = m->my;
	m->wh = m->mh;
	if (cfg.showbar) {
		m->wh -= (int)cfg.barh;
		m->by = cfg.bartop ? m->wy : m->wy + m->wh;
		m->wy = cfg.bartop ? m->wy + (int)cfg.barh : m->wy;
	} else {
		m->by = -cfg.barh;
	}
}

static void
updatebars(void)
{
	int i;
	for (i = 0; i < nmons; i++) {
		if (cfg.showbar && !mons[i].barwin)
			bar_create(&mons[i]);
		else if (!cfg.showbar && mons[i].barwin)
			bar_destroy(&mons[i]);
	}
}

/* ------------------------------------------------------------------ */
/* size hints (ICCCM)                                                  */
/* ------------------------------------------------------------------ */
static void
updatesizehints(Client *c)
{
	long msize;
	XSizeHints size;

	if (!XGetWMNormalHints(dpy, c->win, &size, &msize))
		size.flags = PSize; /* uninitialized: don't touch flags */
	if (size.flags & PBaseSize) {
		c->basew = MAX(0, size.base_width);
		c->baseh = MAX(0, size.base_height);
	} else if (size.flags & PMinSize) {
		c->basew = MAX(0, size.min_width);
		c->baseh = MAX(0, size.min_height);
	} else {
		c->basew = c->baseh = 0;
	}
	if (size.flags & PResizeInc) {
		c->incw = MAX(0, size.width_inc);
		c->inch = MAX(0, size.height_inc);
	} else {
		c->incw = c->inch = 0;
	}
	if (size.flags & PMaxSize) {
		c->maxw = MAX(0, size.max_width);
		c->maxh = MAX(0, size.max_height);
	} else {
		c->maxw = c->maxh = 0;
	}
	if (size.flags & PMinSize) {
		c->minw = MAX(0, size.min_width);
		c->minh = MAX(0, size.min_height);
	} else if (size.flags & PBaseSize) {
		c->minw = MAX(0, size.base_width);
		c->minh = MAX(0, size.base_height);
	} else {
		c->minw = c->minh = 0;
	}
	if ((size.flags & PAspect) && size.min_aspect.x > 0 && size.max_aspect.y > 0) {
		c->mina = (float)size.min_aspect.y / size.min_aspect.x;
		c->maxa = (float)size.max_aspect.x / size.max_aspect.y;
	} else {
		c->mina = c->maxa = 0.0f;
	}
	c->fixed = (c->maxw && c->maxh && c->maxw == c->minw && c->maxh == c->minh);
	c->hintsvalid = 1;
}

static int
applysizehints(Client *c, int *x, int *y, int *w, int *h, int interact)
{
	int baseismin;
	Monitor *m = &mons[c->mon];
	int cw, ch;

	*w = MAX(1, *w);
	*h = MAX(1, *h);
	if (interact) {
		if (*x > sw)
			*x = sw - *w;
		if (*y > sh)
			*y = sh - *h;
		if (*x + *w < 0)
			*x = 0;
		if (*y + *h < 0)
			*y = 0;
	} else {
		if (*x >= m->wx + m->ww)
			*x = m->wx + m->ww - *w;
		if (*y >= m->wy + m->wh)
			*y = m->wy + m->wh - *h;
		if (*x + *w <= m->wx)
			*x = m->wx;
		if (*y + *h <= m->wy)
			*y = m->wy;
	}
	if (cfg.resizehints || isfloating(c)) {
		if (!c->hintsvalid)
			updatesizehints(c);
		/* size hints apply to the client area (excl. our border) */
		cw = *w - 2 * c->bw;
		ch = *h - 2 * c->bw;
		baseismin = (c->basew == c->minw && c->baseh == c->minh);
		if (!baseismin) {
			cw -= c->basew;
			ch -= c->baseh;
		}
		if (c->mina > 0 && c->maxa > 0 && cw > 0 && ch > 0) {
			if (c->maxa < (float)cw / ch)
				cw = (int)(ch * c->maxa + 0.5);
			else if (c->mina < (float)ch / cw)
				ch = (int)(cw * c->mina + 0.5);
		}
		if (baseismin) {
			cw -= c->basew;
			ch -= c->baseh;
		}
		if (c->incw && cw > 0)
			cw -= cw % c->incw;
		if (c->inch && ch > 0)
			ch -= ch % c->inch;
		cw = MAX(cw + c->basew, c->minw);
		ch = MAX(ch + c->baseh, c->minh);
		if (c->maxw)
			cw = MIN(cw, c->maxw);
		if (c->maxh)
			ch = MIN(ch, c->maxh);
		*w = cw + 2 * c->bw;
		*h = ch + 2 * c->bw;
	}
	/* changed relative to the client's current geometry (dwm semantics) */
	return *x != c->x || *y != c->y || *w != c->w || *h != c->h;
}

/* ------------------------------------------------------------------ */
/* window management                                                   */
/* ------------------------------------------------------------------ */
static void
applyrules(Client *c)
{
	int i;

	c->tags = 1u << curtag;
	for (i = 0; i < cfg.nfloat; i++)
		if ((c->class[0] && strstr(c->class, cfg.floatpat[i])) ||
		    (c->inst[0] && strstr(c->inst, cfg.floatpat[i]))) {
			c->floating = 1;
			break;
		}
	for (i = 0; i < cfg.nfullscreen; i++)
		if ((c->class[0] && strstr(c->class, cfg.fspat[i])) ||
		    (c->inst[0] && strstr(c->inst, cfg.fspat[i]))) {
			c->fullscreen = 1;
			break;
		}
}

static void
updatewmhints(Client *c)
{
	XWMHints *wmh;

	if ((wmh = XGetWMHints(dpy, c->win))) {
		c->neverfocus = (wmh->flags & InputHint) ? !wmh->input : 0;
		XFree(wmh);
	}
}

static void
manage(Window w, XWindowAttributes *wa)
{
	Client *c;
	Window trans = None;
	XClassHint ch = { NULL, NULL };
	XWindowChanges wc;
	int i;

	if (nclients >= MAX_CLIENTS) {
		fprintf(stderr, "kwm: too many clients, ignoring window\n");
		return;
	}

	/* place the new client in tiling order */
	if (cfg.newwinmaster && !wa->override_redirect) {
		memmove(&clients[1], clients, nclients * sizeof(Client));
		memmove(&clientwins[1], clientwins, nclients * sizeof(unsigned long));
		c = &clients[0];
	} else {
		c = &clients[nclients];
	}
	nclients++;
	memset(c, 0, sizeof(*c));
	c->used = 1;
	c->win = w;
	clientwins[c - clients] = (unsigned long)w;

	/* geometry (full size incl. border) */
	c->x = wa->x;
	c->y = wa->y;
	c->w = wa->width;
	c->h = wa->height;
	c->oldbw = wa->border_width;
	c->bw = cfg.borderpx;

	updatetitle(c);
	if (XGetClassHint(dpy, w, &ch)) {
		if (ch.res_class) {
			for (i = 0; ch.res_class[i] && i < MAX_CLASS - 1; i++)
				c->class[i] = (char)tolower((unsigned char)ch.res_class[i]);
			c->class[i] = '\0';
			XFree(ch.res_class);
		}
		if (ch.res_name) {
			for (i = 0; ch.res_name[i] && i < MAX_CLASS - 1; i++)
				c->inst[i] = (char)tolower((unsigned char)ch.res_name[i]);
			c->inst[i] = '\0';
			XFree(ch.res_name);
		}
	}

	/* monitor + rules */
	if (XGetTransientForHint(dpy, w, &trans)) {
		Client *p = wintoclient(trans);
		if (p) {
			c->mon = p->mon;
			c->tags = p->tags;
			c->floating = 1; /* dialogs float over their parent */
		} else {
			c->mon = wintomon_(w)->num;
			applyrules(c);
		}
	} else {
		c->mon = wintomon_(w)->num;
		applyrules(c);
	}
	c->mon = clamp_mon(c->mon);

	/* window type / initial state */
	if (getatomprop(w, netatom[NetWMWindowType]) == netatom[NetWMWindowTypeDialog])
		c->floating = 1;
	if (getatomprop(w, netatom[NetWMState]) == netatom[NetWMFullscreen])
		c->fullscreen = 1;

	updatesizehints(c);
	updatewmhints(c);

	/* border */
	wc.border_width = c->fullscreen ? 0 : c->bw;
	XConfigureWindow(dpy, w, CWBorderWidth, &wc);
	update_border(c);
	XSelectInput(dpy, w, EnterWindowMask | FocusChangeMask |
	             PropertyChangeMask | StructureNotifyMask);
	setclientstate(c, NormalState);

	/* initial float position: clamp into monitor, else centre */
	if (isfloating(c) && !c->fullscreen) {
		Monitor *m = &mons[c->mon];
		if (c->x < m->mx || c->x + c->w > m->mx + m->mw ||
		    c->y < m->my || c->y + c->h > m->my + m->mh) {
			c->x = m->wx + (m->ww - (int)c->w) / 2;
			c->y = m->wy + (m->wh - (int)c->h) / 2;
		}
		c->x = MAX(c->x, m->wx);
		c->y = MAX(c->y, m->wy);
	}

	arrange(NULL);
	XMapWindow(dpy, w);
	updateclientlist();
	if (cfg.newwinfocus && !c->neverfocus)
		focus(c, False);
	else if (!sel)
		focus(NULL, False);
}

static void
unmanage(Client *c, int destroyed)
{
	int i = (int)(c - clients);
	XWindowChanges wc;
	Monitor *m = &mons[clamp_mon(c->mon)];

	if (i >= 0 && i < nclients) {
		if (i < nclients - 1) {
			memmove(&clients[i], &clients[i + 1],
			        (nclients - 1 - i) * sizeof(Client));
			memmove(&clientwins[i], &clientwins[i + 1],
			        (nclients - 1 - i) * sizeof(unsigned long));
		}
		nclients--;
		memset(&clients[nclients], 0, sizeof(Client));
	}
	if (!destroyed) {
		wc.border_width = c->oldbw;
		XGrabServer(dpy); /* avoid race conditions */
		XSetErrorHandler(xerrordummy);
		XSelectInput(dpy, c->win, NoEventMask);
		XConfigureWindow(dpy, c->win, CWBorderWidth, &wc);
		setclientstate(c, WithdrawnState);
		XSync(dpy, False);
		XSetErrorHandler(xerror);
		XUngrabServer(dpy);
	}
	if (sel == c) {
		sel = NULL;
		focus(NULL, False);
	}
	updateclientlist();
	arrange(m);
}

static int
clamp_mon(int i)
{
	return (i >= 0 && i < nmons) ? i : 0;
}

static void
configure(Client *c)
{
	XConfigureEvent ce;

	ce.type = ConfigureNotify;
	ce.display = dpy;
	ce.event = c->win;
	ce.window = c->win;
	ce.x = c->x;
	ce.y = c->y;
	ce.width = c->w;
	ce.height = c->h;
	ce.border_width = c->bw;
	ce.above = None;
	ce.override_redirect = False;
	XSendEvent(dpy, c->win, False, StructureNotifyMask, (XEvent *)&ce);
}

static void
resizeclient(Client *c, int x, int y, int w, int h)
{
	XWindowChanges wc;

	c->x = wc.x = x;
	c->y = wc.y = y;
	c->w = wc.width = w;
	c->h = wc.height = h;
	wc.border_width = c->bw;
	XConfigureWindow(dpy, c->win,
	                 CWX | CWY | CWWidth | CWHeight | CWBorderWidth, &wc);
	configure(c);
}

static void
resize(Client *c, int x, int y, int w, int h, int interact)
{
	if (applysizehints(c, &x, &y, &w, &h, interact))
		resizeclient(c, x, y, w, h);
}

/* ------------------------------------------------------------------ */
/* layout                                                              */
/* ------------------------------------------------------------------ */
static void
tile(Monitor *mon)
{
	unsigned int g = cfg.gaps, n = 0, nmaster, i = 0;
	Client *c;
	int ux, uy, uw, uh, mw, masterw, stackw, h, k, ntiled;
	static int tidx[MAX_CLIENTS];

	for (k = 0; k < nclients; k++) {
		c = &clients[k];
		if (vis(c, mon) && !c->fullscreen && !isfloating(c))
			tidx[n++] = k;
	}
	if (n == 0)
		return;
	ntiled = (int)n;
	nmaster = MIN(cfg.master_count, n);

	ux = mon->wx + (int)g;
	uy = mon->wy + (int)g;
	uw = mon->ww - 2 * (int)g;
	uh = mon->wh - 2 * (int)g;
	if (uw < 60 || uh < 40)
		return;

	if (ntiled <= (int)nmaster) {
		mw = uw;
	} else {
		mw = (int)((unsigned)uw * cfg.master_pct / 100);
		if (mw < 80)
			mw = 80;
		if (mw > uw - 80)
			mw = uw - 80;
	}
	masterw = (ntiled <= (int)nmaster) ? uw : mw - (int)g;
	stackw = uw - mw;

	for (i = 0; i < (unsigned)n; i++) {
		c = &clients[tidx[i]];
		if ((int)i < (int)nmaster) {
			h = (uh - (int)(nmaster - 1) * (int)g) / (int)nmaster;
			resize(c, ux, uy + (h + (int)g) * (int)i,
			       masterw, h, 0);
		} else {
			int si = (int)i - (int)nmaster;
			int ns = ntiled - (int)nmaster;
			h = (uh - (ns - 1) * (int)g) / ns;
			resize(c, ux + mw, uy + (h + (int)g) * si,
			       stackw, h, 0);
		}
	}
}

static void
monocle(Monitor *mon)
{
	unsigned int g = cfg.gaps;
	int k;

	for (k = 0; k < nclients; k++) {
		Client *c = &clients[k];
		if (vis(c, mon) && !c->fullscreen && !isfloating(c))
			resize(c, mon->wx + (int)g, mon->wy + (int)g,
			       mon->ww - 2 * (int)g, mon->wh - 2 * (int)g, 0);
	}
}

void
arrange(Monitor *m)
{
	int mi, i;

	for (mi = 0; mi < nmons; mi++) {
		Monitor *mon = &mons[mi];
		if (m && mon != m)
			continue;
		updatebarpos(mon);
		if (mon->barwin)
			XMoveResizeWindow(dpy, mon->barwin, mon->mx, mon->by,
			                  mon->mw, cfg.barh);
		for (i = 0; i < nclients; i++) {
			Client *c = &clients[i];
			if (!vis(c, mon)) {
				XMoveWindow(dpy, c->win, -2 * c->w, c->y);
				continue;
			}
			if (c->fullscreen) {
				resizeclient(c, mon->mx, mon->my, mon->mw, mon->mh);
			} else if (isfloating(c)) {
				/* keep floating windows on their monitor */
				int nx = c->x, ny = c->y, nw = c->w, nh = c->h;
				if (nx < mon->wx)
					nx = mon->wx;
				if (ny < mon->wy)
					ny = mon->wy;
				if (nx + nw > mon->wx + mon->ww)
					nx = mon->wx + mon->ww - nw;
				if (ny + nh > mon->wy + mon->wh)
					ny = mon->wy + mon->wh - nh;
				if (nx != c->x || ny != c->y || nw != c->w || nh != c->h) {
					c->x = nx; c->y = ny; c->w = nw; c->h = nh;
					resizeclient(c, nx, ny, nw, nh);
				}
			}
			/* tiled windows are placed by the layout pass below */
		}
		if (tags[curtag].layout == L_MONOCLE)
			monocle(mon);
		else
			tile(mon);
		restack_(mon);
	}
	bar_draw_all();
}

static void
restack_(Monitor *mon)
{
	XWindowChanges wc;
	Window prev;
	int i;

	prev = mon->barwin; /* chain tiled windows below the bar */
	wc.stack_mode = Below;
	for (i = 0; i < nclients; i++) {
		Client *c = &clients[i];
		if (!vis(c, mon) || c->fullscreen || isfloating(c) || c->pinned)
			continue;
		wc.sibling = prev;
		XConfigureWindow(dpy, c->win, CWSibling | CWStackMode, &wc);
		prev = c->win;
	}
	if (cfg.floatontop) {
		for (i = 0; i < nclients; i++) {
			Client *c = &clients[i];
			if (!vis(c, mon) || c->fullscreen || !isfloating(c) || c->pinned)
				continue;
			wc.sibling = prev;
			XConfigureWindow(dpy, c->win, CWSibling | CWStackMode, &wc);
			prev = c->win;
		}
	}
	for (i = 0; i < nclients; i++) {
		Client *c = &clients[i];
		if (!vis(c, mon) || c->fullscreen || !c->pinned)
			continue;
		wc.sibling = prev;
		XConfigureWindow(dpy, c->win, CWSibling | CWStackMode, &wc);
		prev = c->win;
	}
	if (sel && vis(sel, mon) && !sel->fullscreen &&
	    (isfloating(sel) || sel->pinned))
		XRaiseWindow(dpy, sel->win);
	XSync(dpy, False);
}

/* ------------------------------------------------------------------ */
/* focus                                                               */
/* ------------------------------------------------------------------ */
static void
setfocus(Client *c)
{
	if (!c->neverfocus)
		XSetInputFocus(dpy, c->win, RevertToPointerRoot, CurrentTime);
	XChangeProperty(dpy, root, netatom[NetActiveWindow], XA_WINDOW, 32,
		PropModeReplace, (unsigned char *)&c->win, 1);
	sendevent(c, wmatom[WMTakeFocus]);
}

void
focus(Client *c, Bool nowarp)
{
	int i;

	if (!c || !c->used || !vis(c, selmon)) {
		c = NULL;
		for (i = 0; i < nclients; i++)
			if (vis(&clients[i], selmon)) {
				c = &clients[i];
				break;
			}
	}
	if (sel && sel != c && sel->used)
		update_border(sel);
	if (c) {
		if (c->mon != selmon->num)
			selmon = &mons[c->mon];
		update_border(c);
		setfocus(c);
		if (cfg.warp && !nowarp)
			XWarpPointer(dpy, None, c->win, 0, 0, 0, 0,
			             c->w / 2, c->h / 2);
	} else {
		XSetInputFocus(dpy, root, RevertToPointerRoot, CurrentTime);
		XDeleteProperty(dpy, root, netatom[NetActiveWindow]);
	}
	sel = c;
	bar_draw_all();
}

/* ------------------------------------------------------------------ */
/* commands                                                            */
/* ------------------------------------------------------------------ */
static void
close_window(void)
{
	if (!sel)
		return;
	if (!sendevent(sel, wmatom[WMDelete])) {
		XGrabServer(dpy);
		XSetErrorHandler(xerrordummy);
		XSetCloseDownMode(dpy, DestroyAll);
		XKillClient(dpy, sel->win);
		XSync(dpy, False);
		XSetErrorHandler(xerror);
		XUngrabServer(dpy);
	}
}

void
setfullscreen(Client *c, Bool on)
{
	if (on && !c->fullscreen) {
		XChangeProperty(dpy, c->win, netatom[NetWMState], XA_ATOM, 32,
			PropModeReplace, (unsigned char *)&netatom[NetWMFullscreen], 1);
		c->ox = c->x; c->oy = c->y; c->ow = c->w; c->oh = c->h;
		c->fullscreen = 1;
		c->bw = 0;
		resizeclient(c, mons[c->mon].mx, mons[c->mon].my,
		             mons[c->mon].mw, mons[c->mon].mh);
		XRaiseWindow(dpy, c->win);
	} else if (!on && c->fullscreen) {
		XChangeProperty(dpy, c->win, netatom[NetWMState], XA_ATOM, 32,
			PropModeReplace, (unsigned char *)0, 0);
		c->fullscreen = 0;
		c->bw = cfg.borderpx;
		c->x = c->ox; c->y = c->oy; c->w = c->ow; c->h = c->oh;
		resizeclient(c, c->x, c->y, c->w, c->h);
		arrange(&mons[c->mon]);
	}
	update_border(c);
}

static void
snapwin(Client *c)
{
	Monitor *m = &mons[c->mon];
	int s = (int)cfg.snap;

	if (!s || c->fullscreen)
		return;
	if (abs(c->x - m->wx) < s)
		c->x = m->wx;
	else if (abs((m->wx + m->ww) - (c->x + c->w)) < s)
		c->x = m->wx + m->ww - c->w;
	if (abs(c->y - m->wy) < s)
		c->y = m->wy;
	else if (abs((m->wy + m->wh) - (c->y + c->h)) < s)
		c->y = m->wy + m->wh - c->h;
}

static void
move_win(Client *c, int dx, int dy)
{
	Monitor *m;
	if (!c || c->fullscreen)
		return;
	if (!isfloating(c))
		c->floating = 1; /* keyboard moves act on floating windows */
	m = &mons[c->mon];
	c->x += dx;
	c->y += dy;
	snapwin(c);
	if (c->x < m->wx)
		c->x = m->wx;
	if (c->y < m->wy)
		c->y = m->wy;
	if (c->x + c->w > m->wx + m->ww)
		c->x = m->wx + m->ww - c->w;
	if (c->y + c->h > m->wy + m->wh)
		c->y = m->wy + m->wh - c->h;
	resizeclient(c, c->x, c->y, c->w, c->h);
	restack_(m);
}

static void
resize_win(Client *c, int dw, int dh)
{
	int x, y, w, h;

	if (!c || c->fullscreen)
		return;
	if (!isfloating(c))
		c->floating = 1;
	x = c->x;
	y = c->y;
	w = c->w + dw;
	h = c->h + dh;
	if (!applysizehints(c, &x, &y, &w, &h, 1))
		return;
	resizeclient(c, x, y, w, h);
}

static void
master_swap(int dir)
{
	static int tidx[MAX_CLIENTS];
	int i, k, nt = 0, pos = -1;

	if (!sel || sel->floating || sel->fullscreen)
		return;
	i = (int)(sel - clients);
	for (k = 0; k < nclients; k++)
		if (vis(&clients[k], selmon) && !isfloating(&clients[k]) &&
		    !clients[k].fullscreen)
			tidx[nt++] = k;
	for (k = 0; k < nt; k++)
		if (tidx[k] == i) {
			pos = k;
			break;
		}
	if (pos < 0 || nt < 2)
		return;
	pos = (pos + dir + nt) % nt;
	{
		Client t = clients[i];
		unsigned long wt;
		int j = tidx[pos];
		clients[i] = clients[j];
		clients[j] = t;
		wt = clientwins[i];
		clientwins[i] = clientwins[j];
		clientwins[j] = wt;
	}
	arrange(selmon);
}

static void
view_tag(int t)
{
	long data;
	if (t == curtag || t < 0 || t >= MAX_TAGS)
		return;
	curtag = t;
	data = curtag;
	XChangeProperty(dpy, root, netatom[NetCurrentDesktop], XA_CARDINAL, 32,
		PropModeReplace, (unsigned char *)&data, 1);
	focus(NULL, False);
	arrange(NULL);
}

static void
tag_to(int t)
{
	if (!sel || t < 0 || t >= MAX_TAGS)
		return;
	sel->tags = 1u << t;
	view_tag(t);
}

static void
run_command(int func)
{
	Monitor *m;
	int i;

	switch (func) {
	case F_CLOSE:
		close_window();
		break;
	case F_QUIT:
		running = 0;
		break;
	case F_FOCUS_NEXT:
	case F_FOCUS_PREV: {
		Client *c = NULL;
		int step = (func == F_FOCUS_NEXT) ? 1 : -1;
		int start = sel ? (int)(sel - clients) : (step > 0 ? -1 : 0);
		int n = nclients;
		for (i = 1; n && i <= n; i++) {
			int k = ((start + step * i) % n + n) % n;
			if (vis(&clients[k], selmon)) {
				c = &clients[k];
				break;
			}
		}
		if (c) {
			focus(c, False);
			restack_(selmon);
		}
		break;
	}
	case F_FOCUS_MON_NEXT:
	case F_FOCUS_MON_PREV:
		if (nmons > 1) {
			m = dirtomon(func == F_FOCUS_MON_NEXT ? 1 : -1);
			if (m != selmon) {
				selmon = m;
				focus(NULL, False);
			}
		}
		break;
	case F_MOVE_MON_NEXT:
	case F_MOVE_MON_PREV:
		if (sel && nmons > 1) {
			m = dirtomon(func == F_MOVE_MON_NEXT ? 1 : -1);
			if (m != selmon) {
				sel->mon = m->num;
				selmon = m;
				if (sel->fullscreen)
					resizeclient(sel, m->mx, m->my, m->mw, m->mh);
				focus(sel, False);
				arrange(NULL);
			}
		}
		break;
	case F_MASTER_NEXT:
		master_swap(1);
		break;
	case F_MASTER_PREV:
		master_swap(-1);
		break;
	case F_MASTER_INC:
		cfg.master_pct = MIN(90, cfg.master_pct + cfg.mastep);
		arrange(NULL);
		break;
	case F_MASTER_DEC:
		cfg.master_pct = MAX(10, cfg.master_pct - cfg.mastep);
		arrange(NULL);
		break;
	case F_MOVE_UP:    move_win(sel, 0, -(int)cfg.moveamt); break;
	case F_MOVE_DOWN:  move_win(sel, 0,  (int)cfg.moveamt); break;
	case F_MOVE_LEFT:  move_win(sel, -(int)cfg.moveamt, 0); break;
	case F_MOVE_RIGHT: move_win(sel,  (int)cfg.moveamt, 0); break;
	case F_RESIZE_UP:    resize_win(sel, 0, -(int)cfg.resizeamt); break;
	case F_RESIZE_DOWN:  resize_win(sel, 0,  (int)cfg.resizeamt); break;
	case F_RESIZE_LEFT:  resize_win(sel, -(int)cfg.resizeamt, 0); break;
	case F_RESIZE_RIGHT: resize_win(sel,  (int)cfg.resizeamt, 0); break;
	case F_GAP_INC:
		cfg.gaps = MIN(64, cfg.gaps + 2);
		arrange(NULL);
		break;
	case F_GAP_DEC:
		cfg.gaps = cfg.gaps >= 2 ? cfg.gaps - 2 : 0;
		arrange(NULL);
		break;
	case F_TOGGLE_FLOAT:
		if (sel && !sel->fullscreen) {
			sel->floating = !sel->floating;
			arrange(selmon);
		}
		break;
	case F_GLOBAL_FLOAT:
		globalfloat = !globalfloat;
		arrange(NULL);
		break;
	case F_FULLSCREEN:
		if (sel)
			setfullscreen(sel, !sel->fullscreen);
		break;
	case F_MONOCLE:
		tags[curtag].layout = (tags[curtag].layout == L_MONOCLE) ? L_MASTER : L_MONOCLE;
		arrange(NULL);
		break;
	case F_NEXT_LAYOUT:
	case F_PREV_LAYOUT:
		tags[curtag].layout = (tags[curtag].layout +
			(func == F_NEXT_LAYOUT ? 1 : NLAYOUTS - 1)) % NLAYOUTS;
		arrange(NULL);
		break;
	case F_PIN:
		if (sel) {
			sel->pinned = !sel->pinned;
			update_border(sel);
			restack_(selmon);
		}
		break;
	case F_RELOAD:
		do_reload();
		break;
	case F_CENTRE:
		if (sel && !sel->fullscreen) {
			m = &mons[sel->mon];
			if (!isfloating(sel))
				sel->floating = 1;
			sel->x = m->wx + (m->ww - sel->w) / 2;
			sel->y = m->wy + (m->wh - sel->h) / 2;
			resizeclient(sel, sel->x, sel->y, sel->w, sel->h);
			restack_(m);
		}
		break;
	case F_TOGGLE_BAR:
		cfg.showbar = !cfg.showbar;
		updatebars();
		arrange(NULL);
		break;
	default:
		break;
	}
}

static void
exec_bind(const Bind *b)
{
	switch (b->type) {
	case B_SPAWN:
		spawn(b->cmd);
		break;
	case B_FUNC:
		run_command(b->func);
		break;
	case B_TAGMOVE:
		view_tag(b->tag);
		break;
	case B_TAGSWAP:
		tag_to(b->tag);
		break;
	}
}

void
spawn(const char *cmd)
{
	pid_t pid;
	struct sigaction sa;

	if ((pid = fork()) == -1) {
		fprintf(stderr, "kwm: fork failed: %s\n", strerror(errno));
		return;
	}
	if (pid == 0) {
		if (dpy)
			close(ConnectionNumber(dpy));
		setsid();
		sigemptyset(&sa.sa_mask);
		sa.sa_flags = 0;
		sa.sa_handler = SIG_DFL;
		sigaction(SIGCHLD, &sa, NULL);
		execl(cfg.shell, cfg.shell, "-c", cmd, (char *)NULL);
		_exit(127);
	}
}

/* ------------------------------------------------------------------ */
/* event handlers                                                      */
/* ------------------------------------------------------------------ */
static void
buttonpress(XEvent *e)
{
	XButtonPressedEvent *ev = &e->xbutton;
	Client *c;
	Monitor *m;
	int i, t;

	if ((m = wintomon_(ev->window)) && m != selmon)
		selmon = m;
	if (ev->window == root)
		return;
	if ((c = wintoclient(ev->window))) {
		if (c != sel)
			focus(c, True);
		restack_(selmon);
		return;
	}
	for (i = 0; i < nmons; i++) {
		if (mons[i].barwin == ev->window) {
			t = bar_tag_at(&mons[i], ev->x);
			if (t >= 0)
				view_tag(t);
			return;
		}
	}
}

static void
clientmessage(XEvent *e)
{
	XClientMessageEvent *cme = &e->xclient;
	Client *c = wintoclient(cme->window);

	if (!c)
		return;
	if (cme->message_type == netatom[NetWMState]) {
		if ((unsigned long)cme->data.l[1] == netatom[NetWMFullscreen] ||
		    (unsigned long)cme->data.l[2] == netatom[NetWMFullscreen])
			setfullscreen(c, cme->data.l[0] == 1 /* ADD */ ||
			              (cme->data.l[0] == 2 /* TOGGLE */ && !c->fullscreen));
	} else if (cme->message_type == netatom[NetActiveWindow]) {
		if (c != sel && vis(c, selmon) && !c->neverfocus)
			focus(c, True);
	} else if (cme->message_type == netatom[NetCloseWindow]) {
		if (c == sel)
			close_window();
	}
}

static void
configurenotify(XEvent *e)
{
	XConfigureEvent *ev = &e->xconfigure;

	if (ev->window == root && ev->width > 0 && ev->height > 0) {
		sw = ev->width;
		sh = ev->height;
		if (updategeom()) {
			updatebars();
			focus(NULL, False);
			arrange(NULL);
		}
	}
}

static void
configurerequest(XEvent *e)
{
	XConfigureRequestEvent *ev = &e->xconfigurerequest;
	XWindowChanges wc;
	Client *c;
	Monitor *m;

	if ((c = wintoclient(ev->window))) {
		if (ev->value_mask & CWBorderWidth) {
			c->bw = ev->border_width;
		} else if (isfloating(c)) {
			m = &mons[clamp_mon(c->mon)];
			if (ev->value_mask & CWX)
				c->x = ev->x;
			if (ev->value_mask & CWY)
				c->y = ev->y;
			if (ev->value_mask & CWWidth)
				c->w = ev->width;
			if (ev->value_mask & CWHeight)
				c->h = ev->height;
			/* keep dragged windows reachable */
			if (c->x + c->w > m->mx + m->mw)
				c->x = m->mx + (m->mw / 2 - c->w / 2);
			if (c->y + c->h > m->my + m->mh)
				c->y = m->my + (m->mh / 2 - c->h / 2);
			if ((ev->value_mask & (CWX | CWY)) &&
			    !(ev->value_mask & (CWWidth | CWHeight)))
				configure(c);
			if (vis(c, m))
				XMoveResizeWindow(dpy, c->win, c->x, c->y, c->w, c->h);
		} else {
			configure(c); /* tiled: send geometry back */
		}
	} else {
		wc.x = ev->x;
		wc.y = ev->y;
		wc.width = ev->width;
		wc.height = ev->height;
		wc.border_width = ev->border_width;
		wc.sibling = ev->above;
		wc.stack_mode = ev->detail;
		XConfigureWindow(dpy, ev->window, ev->value_mask, &wc);
	}
	XSync(dpy, False);
}

static void
destroynotify(XEvent *e)
{
	Client *c;
	XDestroyWindowEvent *ev = &e->xdestroywindow;

	if ((c = wintoclient(ev->window)))
		unmanage(c, 1);
}

static void
enternotify(XEvent *e)
{
	XCrossingEvent *ev = &e->xcrossing;
	Client *c;
	Monitor *m;

	if ((ev->mode != NotifyNormal || ev->detail == NotifyInferior) &&
	    ev->window != root)
		return;
	c = wintoclient(ev->window);
	m = c ? &mons[clamp_mon(c->mon)] : wintomon_(ev->window);
	if (m && m != selmon) {
		selmon = m;
		if (!c)
			focus(NULL, False);
	}
	if (!c || !cfg.focusffm || c == sel)
		return;
	if (!((c->tags >> curtag) & 1))
		return;
	/* motion_throttle: don't refocus faster than this (ms) */
	if (ev->time - last_ffm < cfg.throttle)
		return;
	last_ffm = ev->time;
	focus(c, True); /* pointer is already there: never warp */
}

static void
expose(XEvent *e)
{
	XExposeEvent *ev = &e->xexpose;
	int i;

	if (ev->count)
		return;
	for (i = 0; i < nmons; i++)
		if (mons[i].barwin == ev->window)
			bar_draw(&mons[i]);
}

static void
focusin(XEvent *e)
{
	/* some broken clients steal focus; give it back */
	XFocusChangeEvent *ev = &e->xfocus;
	if (sel && ev->window != sel->win)
		setfocus(sel);
}

static void
keypress(XEvent *e)
{
	XKeyEvent *ev = &e->xkey;
	KeySym ks = XkbKeycodeToKeysym(dpy, (KeyCode)ev->keycode, 0, 0);
	unsigned int st = CLEANMASK(ev->state);
	int i;

	for (i = 0; i < cfg.nbinds; i++)
		if (cfg.binds[i].ks == ks && CLEANMASK(cfg.binds[i].mask) == st) {
			exec_bind(&cfg.binds[i]);
			return; /* first match wins */
		}
}

static void
mappingnotify(XEvent *e)
{
	XMappingEvent *ev = &e->xmapping;

	XRefreshKeyboardMapping(ev);
	if (ev->request == MappingKeyboard)
		grabkeys();
}

static void
maprequest(XEvent *e)
{
	static XWindowAttributes wa;
	XMapRequestEvent *ev = &e->xmaprequest;

	if (!XGetWindowAttributes(dpy, ev->window, &wa) || wa.override_redirect)
		return;
	if (!wintoclient(ev->window))
		manage(ev->window, &wa);
}

static void
motionnotify(XEvent *e)
{
	static Monitor *mon;
	Monitor *m;
	XMotionEvent *ev = &e->xmotion;
	int rx, ry, wx, wy;
	unsigned int dui;
	Window dummy;

	if (ev->window != root || nmons < 2)
		return;
	if (!XQueryPointer(dpy, root, &dummy, &dummy, &rx, &ry, &wx, &wy, &dui))
		return;
	m = recttomon(rx, ry, 1, 1);
	if (m != mon && mon) {
		selmon = m;
		focus(NULL, False);
	}
	mon = m;
}

static void
propertynotify(XEvent *e)
{
	XPropertyEvent *ev = &e->xproperty;
	Client *c;
	Window trans;

	if (ev->window == root && ev->atom == XA_WM_NAME) {
		bar_draw_all();
		return;
	}
	if (ev->state == PropertyDelete)
		return;
	if ((c = wintoclient(ev->window))) {
		switch (ev->atom) {
		case XA_WM_TRANSIENT_FOR:
			if (!isfloating(c) && XGetTransientForHint(dpy, c->win, &trans) &&
			    wintoclient(trans)) {
				c->floating = 1;
				arrange(c->mon >= 0 && c->mon < nmons ? &mons[c->mon] : selmon);
			}
			break;
		case XA_WM_NORMAL_HINTS:
			c->hintsvalid = 0;
			break;
		case XA_WM_HINTS:
			updatewmhints(c);
			bar_draw_all();
			break;
		}
		if (ev->atom == XA_WM_NAME || ev->atom == netatom[NetWMName]) {
			updatetitle(c);
			bar_draw_all();
		}
	}
}

static void
unmapnotify(XEvent *e)
{
	Client *c;
	XUnmapEvent *ev = &e->xunmap;

	if ((c = wintoclient(ev->window))) {
		if (ev->send_event)
			setclientstate(c, WithdrawnState);
		else
			unmanage(c, 0);
	}
}

/* ------------------------------------------------------------------ */
/* key grabbing                                                        */
/* ------------------------------------------------------------------ */
static void
updatenumlockmask(void)
{
	unsigned int i, j;
	XModifierKeymap *modmap;

	numlockmask = 0;
	if (!(modmap = XGetModifierMapping(dpy)))
		return;
	for (i = 0; i < 8; i++)
		for (j = 0; j < (unsigned)modmap->max_keypermod; j++)
			if (modmap->modifiermap[i * modmap->max_keypermod + j] ==
			    XKeysymToKeycode(dpy, XK_Num_Lock))
				numlockmask = (1 << i);
	XFreeModifiermap(modmap);
}

static void
grabkeys(void)
{
	unsigned int i, j, mods[] = { 0, LockMask, numlockmask,
	                              numlockmask | LockMask };
	KeyCode kc;

	updatenumlockmask();
	XUngrabKey(dpy, AnyKey, AnyModifier, root);
	for (i = 0; i < (unsigned)cfg.nbinds; i++) {
		kc = XKeysymToKeycode(dpy, cfg.binds[i].ks);
		if (!kc)
			continue;
		for (j = 0; j < LENGTH(mods); j++)
			XGrabKey(dpy, kc, cfg.binds[i].mask | mods[j], root,
			         True, GrabModeAsync, GrabModeAsync);
	}
}

/* ------------------------------------------------------------------ */
/* config reload                                                       */
/* ------------------------------------------------------------------ */
void
do_reload(void)
{
	int i, r;

	r = cfg_load(cfgpath, 0);
	if (r < 0) {
		fprintf(stderr, "kwm: reload: cannot open %s, keeping current config\n",
		        cfgpath);
		return;
	}
	if (r > 0) {
		fprintf(stderr, "kwm: reload: %d error(s) in %s, keeping current config\n",
		        r, cfgpath);
		return;
	}
	alloc_colors();
	grabkeys();
	for (i = 0; i < nclients; i++) {
		clients[i].bw = clients[i].fullscreen ? 0 : cfg.borderpx;
		update_border(&clients[i]);
	}
	bar_reload();
	updatebars();
	arrange(NULL);
	fprintf(stderr, "kwm: reloaded %s\n", cfgpath);
}

/* ------------------------------------------------------------------ */
/* inotify config watching (Linux)                                     */
/* ------------------------------------------------------------------ */
#ifdef __linux__
static int ifd = -1, iwd_file = -1;
static char ino_dir[PATH_MAX], ino_name[NAME_MAX];
static int ino_pending;
static long long last_reload_at;

static void
ino_setup(void)
{
	const char *p = cfgpath;
	const char *slash;
	size_t len;

	ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (ifd < 0)
		return;
	slash = strrchr(p, '/');
	if (!slash)
		return;
	len = (size_t)(slash - p);
	if (len >= sizeof(ino_dir))
		len = sizeof(ino_dir) - 1;
	memcpy(ino_dir, p, len);
	ino_dir[len] = '\0';
	if (!ino_dir[0])
		memcpy(ino_dir, "/", 2);
	snprintf(ino_name, sizeof(ino_name), "%s", slash + 1);

	/* watch the directory: survives editors that save via rename */
	inotify_add_watch(ifd, ino_dir,
		IN_CREATE | IN_MOVED_TO | IN_CLOSE_WRITE | IN_DELETE_SELF);
	/* and the file itself, if it exists */
	iwd_file = inotify_add_watch(ifd, p,
		IN_MODIFY | IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE |
		IN_DELETE_SELF | IN_MOVE_SELF | IN_ATTRIB);
}

/* returns 1 if an event concerning our config file was seen */
static int
ino_check(void)
{
	static char buf[8192];
	ssize_t n = read(ifd, buf, sizeof(buf));
	struct inotify_event *ev;
	int hit = 0;

	while (n > 0) {
		for (ev = (struct inotify_event *)buf;
		     (char *)ev < buf + n;
		     ev = (struct inotify_event *)((char *)ev +
		          sizeof(struct inotify_event) + ev->len)) {
			if (ev->wd == iwd_file) {
				hit = 1;
			} else if (ev->len > 0 && !strcmp(ev->name, ino_name) &&
			           (ev->mask & (IN_CREATE | IN_MOVED_TO |
			                        IN_CLOSE_WRITE | IN_MODIFY |
			                        IN_DELETE | IN_DELETE_SELF))) {
				hit = 1;
			}
		}
		n = read(ifd, buf, sizeof(buf));
	}
	return hit;
}
#else
static void ino_setup(void) {}
static int  ino_check(void) { return 0; }
#endif

/* ------------------------------------------------------------------ */
/* startup / shutdown                                                  */
/* ------------------------------------------------------------------ */
static void
checkotherwm(void)
{
	xerrorxlib = XSetErrorHandler(xerrorstart);
	/* errors here mean another WM is running */
	XSelectInput(dpy, DefaultRootWindow(dpy), SubstructureRedirectMask);
	XSync(dpy, False);
	XSetErrorHandler(xerror);
	XSync(dpy, False);
}

static void
scan(void)
{
	unsigned int i, num;
	Window d1, d2, *wins = NULL;
	XWindowAttributes wa;

	if (XQueryTree(dpy, root, &d1, &d2, &wins, &num)) {
		for (i = 0; i < num; i++) {
			if (!XGetWindowAttributes(dpy, wins[i], &wa) ||
			    wa.override_redirect ||
			    XGetTransientForHint(dpy, wins[i], &d1))
				continue;
			if (wa.map_state == IsViewable || getstate(wins[i]) == IconicState)
				manage(wins[i], &wa);
		}
		for (i = 0; i < num; i++) { /* now the transients */
			if (!XGetWindowAttributes(dpy, wins[i], &wa))
				continue;
			if (XGetTransientForHint(dpy, wins[i], &d1) &&
			    (wa.map_state == IsViewable ||
			     getstate(wins[i]) == IconicState))
				manage(wins[i], &wa);
		}
		if (wins)
			XFree(wins);
	}
}

static long
getstate(Window w)
{
	int format;
	long result = -1;
	unsigned char *p = NULL;
	unsigned long n, extra;
	Atom real;

	if (XGetWindowProperty(dpy, w, wmatom[WMState], 0, 2, False,
	                       wmatom[WMState], &real, &format, &n, &extra,
	                       &p) != Success)
		return -1;
	if (n != 0 && format == 32)
		result = *(long *)p;
	XFree(p);
	return result;
}

void
updateclientlist(void)
{
	int i;

	XDeleteProperty(dpy, root, netatom[NetClientList]);
	for (i = 0; i < nclients; i++)
		XChangeProperty(dpy, root, netatom[NetClientList], XA_WINDOW, 32,
			PropModeAppend, (unsigned char *)&clients[i].win, 1);
}

static void
setup(void)
{
	XSetWindowAttributes wa;
	Atom utf8string;
	struct sigaction sa;
	int i;
	long ndesks = MAX_TAGS;
	char *dnames;
	size_t dnlen = 0;

	memset(&wa, 0, sizeof(wa));

	/* don't turn children into zombies */
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = SA_NOCLDSTOP | SA_NOCLDWAIT | SA_RESTART;
	sa.sa_handler = SIG_IGN;
	sigaction(SIGCHLD, &sa, NULL);
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;

	screen = DefaultScreen(dpy);
	sw = DisplayWidth(dpy, screen);
	sh = DisplayHeight(dpy, screen);
	root = RootWindow(dpy, screen);

#ifdef KWM_XRANDR
	if (XRRQueryExtension(dpy, &rr_ebase, &rr_errbase))
		rr_ok = 1;
#endif

	/* atoms */
	utf8string = XInternAtom(dpy, "UTF8_STRING", False);
	wmatom[WMProtocols] = XInternAtom(dpy, "WM_PROTOCOLS", False);
	wmatom[WMDelete] = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
	wmatom[WMState] = XInternAtom(dpy, "WM_STATE", False);
	wmatom[WMTakeFocus] = XInternAtom(dpy, "WM_TAKE_FOCUS", False);
	netatom[NetActiveWindow] = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
	netatom[NetSupported] = XInternAtom(dpy, "_NET_SUPPORTED", False);
	netatom[NetWMName] = XInternAtom(dpy, "_NET_WM_NAME", False);
	netatom[NetWMState] = XInternAtom(dpy, "_NET_WM_STATE", False);
	netatom[NetWMCheck] = XInternAtom(dpy, "_NET_SUPPORTING_WM_CHECK", False);
	netatom[NetWMFullscreen] = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
	netatom[NetWMWindowType] = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
	netatom[NetWMWindowTypeDialog] = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DIALOG", False);
	netatom[NetClientList] = XInternAtom(dpy, "_NET_CLIENT_LIST", False);
	netatom[NetCurrentDesktop] = XInternAtom(dpy, "_NET_CURRENT_DESKTOP", False);
	netatom[NetNumberOfDesktops] = XInternAtom(dpy, "_NET_NUMBER_OF_DESKTOPS", False);
	netatom[NetDesktopNames] = XInternAtom(dpy, "_NET_DESKTOP_NAMES", False);
	netatom[NetCloseWindow] = XInternAtom(dpy, "_NET_CLOSE_WINDOW", False);

	/* monitors + bars */
	updategeom();
	alloc_colors();
	bar_reload();
	updatebars();

	/* supporting window for _NET_SUPPORTING_WM_CHECK */
	wmcheckwin = XCreateSimpleWindow(dpy, root, 0, 0, 1, 1, 0, 0, 0);
	XChangeProperty(dpy, wmcheckwin, netatom[NetWMCheck], XA_WINDOW, 32,
		PropModeReplace, (unsigned char *)&wmcheckwin, 1);
	XChangeProperty(dpy, wmcheckwin, netatom[NetWMName], utf8string, 8,
		PropModeReplace, (unsigned char *)"kwm", 3);
	XChangeProperty(dpy, root, netatom[NetWMCheck], XA_WINDOW, 32,
		PropModeReplace, (unsigned char *)&wmcheckwin, 1);

	/* EWMH */
	{
		static const Atom supported[] = {
			NetSupported, NetWMName, NetWMState, NetWMCheck,
			NetWMFullscreen, NetWMWindowType, NetClientList,
			NetActiveWindow, NetCurrentDesktop, NetNumberOfDesktops,
			NetDesktopNames, NetCloseWindow,
		};
		XChangeProperty(dpy, root, netatom[NetSupported], XA_ATOM, 32,
			PropModeReplace, (unsigned char *)supported,
			(int)(sizeof(supported) / sizeof(supported[0])));
	}
	XChangeProperty(dpy, root, netatom[NetNumberOfDesktops], XA_CARDINAL, 32,
		PropModeReplace, (unsigned char *)&ndesks, 1);
	dnames = malloc(256);
	if (dnames) {
		dnames[0] = '\0';
		for (i = 0; i < MAX_TAGS && dnlen + 16 < 256; i++) {
			size_t l = strlen(cfg.tagname[i]) + 1;
			memcpy(dnames + dnlen, cfg.tagname[i], l);
			dnlen += l;
		}
		XChangeProperty(dpy, root, netatom[NetDesktopNames], utf8string, 8,
			PropModeReplace, (unsigned char *)dnames, (int)dnlen);
		free(dnames);
	}
	{
		long cur = curtag;
		XChangeProperty(dpy, root, netatom[NetCurrentDesktop], XA_CARDINAL, 32,
			PropModeReplace, (unsigned char *)&cur, 1);
	}
	XDeleteProperty(dpy, root, netatom[NetClientList]);

	/* select root events */
	wa.event_mask = SubstructureRedirectMask | SubstructureNotifyMask |
		ButtonPressMask | PointerMotionMask | EnterWindowMask |
		LeaveWindowMask | StructureNotifyMask | PropertyChangeMask;
	XChangeWindowAttributes(dpy, root, CWEventMask, &wa);
	XSelectInput(dpy, root, wa.event_mask);

#ifdef KWM_XRANDR
	if (rr_ok)
		XRRSelectInput(dpy, root, RRScreenChangeNotifyMask);
#endif

	grabkeys();
	focus(NULL, False);
}

static void
cleanup(void)
{
	int i;

	for (i = 0; i < nmons; i++)
		if (mons[i].barwin)
			bar_destroy(&mons[i]);
	for (i = 0; i < nclients; i++) {
		XWindowChanges wc;
		wc.border_width = clients[i].oldbw;
		XConfigureWindow(dpy, clients[i].win, CWBorderWidth, &wc);
	}
	XUngrabKey(dpy, AnyKey, AnyModifier, root);
	XDeleteProperty(dpy, root, netatom[NetActiveWindow]);
	XDeleteProperty(dpy, root, netatom[NetClientList]);
	XDestroyWindow(dpy, wmcheckwin);
	XSync(dpy, False);
	XSetInputFocus(dpy, root, RevertToPointerRoot, CurrentTime);
}

/* ------------------------------------------------------------------ */
/* main loop: X events + inotify + 1 Hz tick, all through select()     */
/* ------------------------------------------------------------------ */
static volatile sig_atomic_t sig_hup, sig_term;

static void
sighup_handler(int sig)
{
	(void)sig;
	sig_hup = 1;
}

static void
sigterm_handler(int sig)
{
	(void)sig;
	sig_term = 1;
}

static void
dispatch(XEvent *ev)
{
#ifdef KWM_XRANDR
	if (rr_ok && ev->type == rr_ebase + RRScreenChangeNotify) {
		if (XRRUpdateConfiguration(ev)) {
			if (updategeom()) {
				updatebars();
				focus(NULL, False);
				arrange(NULL);
			}
		}
		return;
	}
#endif
	if (ev->type > 0 && ev->type < (int)LASTEvent && handler[ev->type])
		handler[ev->type](ev);
}

static void
run(void)
{
	XEvent ev;
	int xfd = ConnectionNumber(dpy);
	long long last_tick = now_ms();
	struct sigaction sa;

	/* no SA_RESTART: select() must return EINTR so HUP/TERM feel instant */
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	sa.sa_handler = sighup_handler;
	sigaction(SIGHUP, &sa, NULL);
	sa.sa_handler = sigterm_handler;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	XSync(dpy, False);
	while (running) {
		fd_set rdf;
		struct timeval tv;
		int maxfd, r;

		while (XPending(dpy)) {
			XNextEvent(dpy, &ev);
			dispatch(&ev);
		}
		if (!running)
			break;
		if (sig_term) {
			running = 0;
			break;
		}
		if (sig_hup) {
			sig_hup = 0;
			do_reload();
		}
#ifdef __linux__
		if (ino_pending && now_ms() - last_reload_at >= 150) {
			ino_pending = 0;
			do_reload();
		}
#endif
		FD_ZERO(&rdf);
		FD_SET(xfd, &rdf);
		maxfd = xfd;
#ifdef __linux__
		if (ifd >= 0) {
			FD_SET(ifd, &rdf);
			if (ifd > maxfd)
				maxfd = ifd;
		}
#endif
		tv.tv_sec = 1;
		tv.tv_usec = 0;
		r = select(maxfd + 1, &rdf, NULL, NULL, &tv);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
#ifdef __linux__
		if (r > 0 && ifd >= 0 && FD_ISSET(ifd, &rdf)) {
			if (ino_check()) {
				ino_pending = 1;
				last_reload_at = now_ms();
			}
		}
#endif
		if (now_ms() - last_tick >= 1000) {
			last_tick = now_ms();
			bar_tick();
		}
	}
}

/* ------------------------------------------------------------------ */
/* error handling                                                      */
/* ------------------------------------------------------------------ */
int
xerror(Display *dpy, XErrorEvent *ee)
{
	if (ee->error_code == BadWindow ||
	    (ee->request_code == X_SetInputFocus && ee->error_code == BadMatch) ||
	    (ee->request_code == X_PolyText8 && ee->error_code == BadDrawable) ||
	    (ee->request_code == X_PolyFillRectangle && ee->error_code == BadDrawable) ||
	    (ee->request_code == X_PolySegment && ee->error_code == BadDrawable) ||
	    (ee->request_code == X_ConfigureWindow && ee->error_code == BadMatch) ||
	    (ee->request_code == X_GrabButton && ee->error_code == BadAccess) ||
	    (ee->request_code == X_GrabKey && ee->error_code == BadAccess) ||
	    (ee->request_code == X_CopyArea && ee->error_code == BadDrawable))
		return 0;
	fprintf(stderr, "kwm: fatal: request code=%d, error code=%d\n",
	        ee->request_code, ee->error_code);
	return xerrorxlib(dpy, ee); /* may exit */
}

int
xerrordummy(Display *dpy, XErrorEvent *ee)
{
	(void)dpy; (void)ee;
	return 0;
}

int
xerrorstart(Display *dpy, XErrorEvent *ee)
{
	(void)dpy; (void)ee;
	die("kwm: another window manager is already running");
	return -1;
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */
static void
usage(FILE *out, int rc)
{
	fprintf(out,
		"usage: kwm [-c config] [config-file] [-v] [-h] [--check-config] [--dump-config]\n"
		"  -c FILE         use FILE instead of ~/.config/kwm/config\n"
		"  -v, --version   print version\n"
		"  -h, --help      this text\n"
		"  --check-config  parse the config and exit (0 = ok)\n"
		"  --dump-config   print the parsed config canonically and exit\n");
	exit(rc);
}

int
main(int argc, char *argv[])
{
	int i, check = 0, dump = 0, r;

	for (i = 1; i < argc; i++) {
		const char *arg = argv[i];
		if (!strcmp(arg, "-v") || !strcmp(arg, "--version")) {
			printf("kwm " KWM_VERSION "\n");
			return 0;
		} else if (!strcmp(arg, "-h") || !strcmp(arg, "--help")) {
			usage(stdout, 0);
		} else if (!strcmp(arg, "--check-config")) {
			check = 1;
		} else if (!strcmp(arg, "--dump-config")) {
			dump = 1;
		} else if (!strcmp(arg, "-c") && i + 1 < argc) {
			snprintf(cfgpath, sizeof(cfgpath), "%s", argv[++i]);
		} else if (arg[0] != '-') {
			snprintf(cfgpath, sizeof(cfgpath), "%s", arg);
		} else {
			usage(stderr, 1);
		}
	}

	cfg_defaults();
	if (!cfgpath[0])
		snprintf(cfgpath, sizeof(cfgpath), "%s", cfg_path());

	r = cfg_load(cfgpath, check || dump);
	if (r < 0) {
		if (check || dump) {
			fprintf(stderr, "kwm: cannot open %s\n", cfgpath);
			return 2;
		}
		fprintf(stderr, "kwm: warning: cannot open %s, using defaults\n",
		        cfgpath);
	} else if (r > 0) {
		fprintf(stderr, "kwm: %d error(s) in %s\n", r, cfgpath);
		if (check || dump)
			return 1;
		fprintf(stderr, "kwm: running with defaults\n");
	}

	if (dump) {
		cfg_dump(stdout);
		return 0;
	}
	if (check) {
		printf("kwm: %s: ok\n", cfgpath);
		return 0;
	}

	if (!setlocale(LC_CTYPE, "") || !XSupportsLocale())
		fputs("kwm: warning: no locale support\n", stderr);
	if (!(dpy = XOpenDisplay(NULL)))
		die("kwm: cannot open display:");
	checkotherwm();
	setup();
	ino_setup();
	scan();
	run();
	cleanup();
	XCloseDisplay(dpy);
	return 0;
}