/* See LICENSE for license details.
 *
 * bar.c — the built-in status bar.
 *
 * Deliberately primitive: X core fonts only (no Xft/fontconfig/freetype),
 * one window per monitor, redrawn on events plus a 1 Hz tick from the
 * main select() loop.  Layout:
 *
 *   [tag1][tag2]...[layout]        title        [clock]
 *
 * The current tag is drawn in the accent colour, tags holding windows on
 * other monitors in the unfocused colour.  Clicking a tag views it.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "kwm.h"

static XFontStruct *xfont;
static unsigned long p_bg, p_fg, p_accent, p_dim;
static int have_font;

/* last drawn tag positions per monitor (for click handling) */
static struct {
	int x[MAX_TAGS];
} tagmap[MAX_MONS];

void
bar_reload(void)
{
	if (xfont) {
		XFreeFont(dpy, xfont);
		xfont = NULL;
	}
	have_font = 0;
	xfont = XLoadQueryFont(dpy, cfg.barfont);
	if (!xfont)
		xfont = XLoadQueryFont(dpy, "fixed");
	have_font = (xfont != NULL);

	p_bg     = alloc_color(cfg.col_barbg,     BlackPixel(dpy, screen));
	p_fg     = alloc_color(cfg.col_barfg,     WhitePixel(dpy, screen));
	p_accent = alloc_color(cfg.col_baraccent, WhitePixel(dpy, screen));
	p_dim    = alloc_color(cfg.col_unfocused, WhitePixel(dpy, screen));

	bar_draw_all();
}

void
bar_create(Monitor *m)
{
	XSetWindowAttributes wa;
	XClassHint ch = { "kwm", "kwm" };

	memset(&wa, 0, sizeof(wa));
	wa.override_redirect = True;
	wa.background_pixmap = ParentRelative;
	wa.event_mask = ExposureMask | ButtonPressMask;
	m->barwin = XCreateWindow(dpy, root, m->mx, m->my, m->mw, cfg.barh, 0,
		DefaultDepth(dpy, screen), CopyFromParent,
		DefaultVisual(dpy, screen),
		CWOverrideRedirect | CWBackPixmap | CWEventMask, &wa);
	XMapRaised(dpy, m->barwin);
	XSetClassHint(dpy, m->barwin, &ch);
	bar_draw(m);
}

void
bar_destroy(Monitor *m)
{
	if (m->barwin) {
		XDestroyWindow(dpy, m->barwin);
		m->barwin = None;
	}
}

void
bar_draw(Monitor *m)
{
	GC gc;
	char buf[64], title[MAX_NAME];
	char right[64];
	time_t now;
	struct tm *tm;
	int y, x, i, pad = 8, avail, tw, rw;
	Client *c;

	if (!m->barwin)
		return;
	gc = DefaultGC(dpy, screen);

	/* background */
	XSetForeground(dpy, gc, p_bg);
	XFillRectangle(dpy, m->barwin, gc, 0, 0, m->mw, cfg.barh);
	if (!have_font)
		return;

	y = (int)((cfg.barh - xfont->ascent - xfont->descent) / 2) +
	    xfont->ascent;

	/* tags (left) */
	x = pad;
	for (i = 0; i < MAX_TAGS; i++) {
		int occ_this = 0, occ_other = 0, k;
		for (k = 0; k < nclients; k++) {
			c = &clients[k];
			if (!c->used || !((c->tags >> i) & 1))
				continue;
			if (c->mon == m->num)
				occ_this = 1;
			else
				occ_other = 1;
		}
		snprintf(buf, sizeof(buf), "%s", cfg.tagname[i]);
		if (i == curtag)
			XSetForeground(dpy, gc, p_accent);
		else if (occ_this)
			XSetForeground(dpy, gc, p_fg);
		else
			XSetForeground(dpy, gc, p_dim);
		XDrawString(dpy, m->barwin, gc, x, y, buf, (int)strlen(buf));
		tagmap[m->num].x[i] = x;
		x += XTextWidth(xfont, buf, (int)strlen(buf)) + pad;
		(void)occ_other;
	}

	/* layout symbol */
	XSetForeground(dpy, gc, p_fg);
	snprintf(buf, sizeof(buf), "[%s]", layout_names[tags[curtag].layout]);
	XDrawString(dpy, m->barwin, gc, x, y, buf, (int)strlen(buf));
	x += XTextWidth(xfont, buf, (int)strlen(buf)) + pad * 2;

	/* clock (right) */
	now = time(NULL);
	tm = localtime(&now);
	if (tm)
		strftime(right, sizeof(right), cfg.clockfmt, tm);
	else
		snprintf(right, sizeof(right), "??:??");
	rw = XTextWidth(xfont, right, (int)strlen(right));
	XSetForeground(dpy, gc, p_fg);
	XDrawString(dpy, m->barwin, gc, m->mw - pad - rw, y, right,
	            (int)strlen(right));

	/* title (centred between the two) */
	title[0] = '\0';
	{
		Client *s = sel;
		if (s && s->used && ((s->tags >> curtag) & 1) && s->mon == m->num)
			snprintf(title, sizeof(title), "%s", s->name);
	}
	avail = (m->mw - pad - rw - pad) - x;
	if (avail > 20 && title[0]) {
		/* truncate to fit */
		while (XTextWidth(xfont, title, (int)strlen(title)) > avail &&
		       strlen(title) > 1)
			title[strlen(title) - 1] = '\0';
		tw = XTextWidth(xfont, title, (int)strlen(title));
		XSetForeground(dpy, gc, p_fg);
		XDrawString(dpy, m->barwin, gc, x + (avail - tw) / 2, y, title,
		            (int)strlen(title));
	}
	XFlush(dpy);
}

void
bar_draw_all(void)
{
	int i;
	for (i = 0; i < nmons; i++)
		if (mons[i].barwin)
			bar_draw(&mons[i]);
}

void
bar_tick(void)
{
	/* 1 Hz redraw keeps the clock fresh; cheap enough to always do */
	bar_draw_all();
}

int
bar_tag_at(Monitor *m, int x)
{
	int i, w;

	if (m->num < 0 || m->num >= MAX_MONS)
		return -1;
	for (i = 0; i < MAX_TAGS; i++) {
		w = XTextWidth(xfont, cfg.tagname[i], (int)strlen(cfg.tagname[i]));
		if (x >= tagmap[m->num].x[i] && x < tagmap[m->num].x[i] + w + 8)
			return i;
	}
	return -1;
}