/* See LICENSE for license details.
 *
 * config.c — runtime configuration parser.
 *
 * Format (whitespace tolerant, '#' starts a comment):
 *
 *     key                      : value
 *     bind   : mod + Return    : "st"
 *     call   : mod + shift + q : close_window
 *     workspace : mod + 1      : move 1
 *
 * Values may be numbers, booleans (true/false/yes/no/on/off/1/0),
 * #rrggbb colours, quoted strings, or comma separated quoted/unquoted
 * lists.  The file is re-read live (inotify / SIGHUP / reload_config),
 * so saving your editor is all it takes to apply changes.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <ctype.h>
#include <limits.h>
#include <unistd.h>

#include "kwm.h"

Config cfg;
static Config defaults;
static int defaults_ready;

static char errbuf[256];
static int  nerrors, nwarnings, strict_mode;

/* sentinel OR-ed into a bind mask when the literal token "mod" was used;
 * resolved to cfg.modmask once the whole file has been read. */
#define MODTOKEN 0x40000000u

const char *const layout_names[] = { "master", "monocle" };

/* ------------------------------------------------------------------ */
/* built-in function table                                             */
/* ------------------------------------------------------------------ */
static const struct { const char *name; int id; } funclist[] = {
	{ "close_window",     F_CLOSE },
	{ "killclient",       F_CLOSE },
	{ "kill",             F_CLOSE },
	{ "quit",             F_QUIT },
	{ "focus_next",       F_FOCUS_NEXT },
	{ "focus_prev",       F_FOCUS_PREV },
	{ "focus_next_mon",   F_FOCUS_MON_NEXT },
	{ "focus_prev_mon",   F_FOCUS_MON_PREV },
	{ "move_next_mon",    F_MOVE_MON_NEXT },
	{ "move_prev_mon",    F_MOVE_MON_PREV },
	{ "master_next",      F_MASTER_NEXT },
	{ "master_prev",      F_MASTER_PREV },
	{ "master_increase",  F_MASTER_INC },
	{ "master_decrease",  F_MASTER_DEC },
	{ "move_win_up",      F_MOVE_UP },
	{ "move_win_down",    F_MOVE_DOWN },
	{ "move_win_left",    F_MOVE_LEFT },
	{ "move_win_right",   F_MOVE_RIGHT },
	{ "resize_win_up",    F_RESIZE_UP },
	{ "resize_win_down",  F_RESIZE_DOWN },
	{ "resize_win_left",  F_RESIZE_LEFT },
	{ "resize_win_right", F_RESIZE_RIGHT },
	{ "increase_gaps",    F_GAP_INC },
	{ "decrease_gaps",    F_GAP_DEC },
	{ "toggle_floating",  F_TOGGLE_FLOAT },
	{ "global_floating",  F_GLOBAL_FLOAT },
	{ "fullscreen",       F_FULLSCREEN },
	{ "toggle_monocle",   F_MONOCLE },
	{ "toggle_pin",       F_PIN },
	{ "reload_config",    F_RELOAD },
	{ "centre_window",    F_CENTRE },
	{ "center_window",    F_CENTRE },
	{ "next_layout",      F_NEXT_LAYOUT },
	{ "prev_layout",      F_PREV_LAYOUT },
	{ "toggle_bar",       F_TOGGLE_BAR },
};

int
func_index(const char *name)
{
	size_t i;
	for (i = 0; i < sizeof(funclist) / sizeof(funclist[0]); i++)
		if (!strcasecmp(name, funclist[i].name))
			return funclist[i].id;
	return -1;
}

/* ------------------------------------------------------------------ */
/* keysym name table                                                   */
/* ------------------------------------------------------------------ */
static const struct { const char *name; KeySym ks; } keysymtab[] = {
	{ "return", XK_Return },     { "enter", XK_Return },
	{ "space",  XK_space },      { "tab",   XK_Tab },
	{ "escape", XK_Escape },     { "esc",   XK_Escape },
	{ "backspace", XK_BackSpace },{ "delete", XK_Delete },
	{ "insert", XK_Insert },     { "home",  XK_Home },
	{ "end",    XK_End },
	{ "page_up",   XK_Page_Up }, { "pageup",   XK_Page_Up },
	{ "prior",     XK_Page_Up },
	{ "page_down", XK_Page_Down },{ "pagedown", XK_Page_Down },
	{ "next",      XK_Page_Down },
	{ "up",    XK_Up },   { "down",  XK_Down },
	{ "left",  XK_Left }, { "right", XK_Right },
	{ "comma",    XK_comma },    { "period",   XK_period },
	{ "slash",    XK_slash },    { "semicolon", XK_semicolon },
	{ "quote",    XK_quoteright },{ "apostrophe", XK_apostrophe },
	{ "equal",    XK_equal },    { "minus",    XK_minus },
	{ "plus",     XK_plus },
	{ "bracket_left",  XK_bracketleft },
	{ "bracketleft",   XK_bracketleft },
	{ "bracket_right", XK_bracketright },
	{ "bracketright",  XK_bracketright },
	{ "backslash", XK_backslash },
	{ "grave",    XK_grave },    { "backtick", XK_grave },
	{ "print",    XK_Print },    { "screen",   XK_Print },
	{ "scroll_lock", XK_Scroll_Lock },
	{ "scrollock",    XK_Scroll_Lock },
	{ "pause",    XK_Pause },    { "menu",     XK_Menu },
	{ "f1", XK_F1 },  { "f2", XK_F2 },  { "f3", XK_F3 },
	{ "f4", XK_F4 },  { "f5", XK_F5 },  { "f6", XK_F6 },
	{ "f7", XK_F7 },  { "f8", XK_F8 },  { "f9", XK_F9 },
	{ "f10", XK_F10 }, { "f11", XK_F11 }, { "f12", XK_F12 },
};

static KeySym
keysym_from_name(const char *name)
{
	size_t i;
	char tmp[32];
	if (strlen(name) >= sizeof(tmp))
		return NoSymbol;
	for (i = 0; name[i]; i++)
		tmp[i] = (char)tolower((unsigned char)name[i]);
	tmp[i] = '\0';
	for (i = 0; i < sizeof(keysymtab) / sizeof(keysymtab[0]); i++)
		if (!strcmp(tmp, keysymtab[i].name))
			return keysymtab[i].ks;
	/* single character fallback: a-z, 0-9 */
	if (tmp[0] && !tmp[1]) {
		if (tmp[0] >= 'a' && tmp[0] <= 'z')
			return (KeySym)(XK_a + (tmp[0] - 'a'));
		if (tmp[0] >= '0' && tmp[0] <= '9')
			return (KeySym)(XK_0 + (tmp[0] - '0'));
	}
	return NoSymbol;
}

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */
static char *
trim(char *s)
{
	char *e;
	while (*s && isspace((unsigned char)*s))
		s++;
	if (!*s)
		return s;
	e = s + strlen(s) - 1;
	while (e > s && isspace((unsigned char)*e))
		*e-- = '\0';
	return s;
}

static void
errline(int lineno, const char *fmt, ...)
{
	va_list ap;
	nerrors++;
	fprintf(stderr, "kwm: config:%d: error: ", lineno);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static void
warnline(int lineno, const char *fmt, ...)
{
	va_list ap;
	nwarnings++;
	fprintf(stderr, "kwm: config:%d: warning: ", lineno);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

const char *
cfg_errstr(void)
{
	return errbuf[0] ? errbuf : "configuration error";
}

/* strip a trailing " # comment" from an unquoted value (in place) */
static void
strip_comment(char *s)
{
	char *p;
	for (p = s; *p; p++) {
		if (p[0] == ' ' && p[1] == '#') {
			*p = '\0';
			return;
		}
	}
}

/* parse "..." (with \" and \\ escapes) into out; returns 1 on success */
static int
parse_quoted(const char *s, char *out, size_t n)
{
	size_t o = 0;
	if (*s != '"')
		return 0;
	s++;
	while (*s && *s != '"') {
		char c = *s;
		if (c == '\\' && s[1]) {
			s++;
			c = *s;
		}
		if (o + 1 < n)
			out[o++] = c;
		s++;
	}
	if (*s != '"')
		return 0;
	out[o] = '\0';
	return 1;
}

static int
parse_uint(const char *s, unsigned int *out)
{
	char *e;
	unsigned long v;
	s = trim((char *)s);
	if (!*s)
		return 0;
	v = strtoul(s, &e, 10);
	if (*e || v > 0x7fffffffUL)
		return 0;
	*out = (unsigned int)v;
	return 1;
}

static int
parse_bool(const char *s, int *out)
{
	s = trim((char *)s);
	if (!strcasecmp(s, "true") || !strcasecmp(s, "yes") ||
	    !strcasecmp(s, "on") || !strcasecmp(s, "1") ||
	    !strcasecmp(s, "enabled")) {
		*out = 1;
		return 1;
	}
	if (!strcasecmp(s, "false") || !strcasecmp(s, "no") ||
	    !strcasecmp(s, "off") || !strcasecmp(s, "0") ||
	    !strcasecmp(s, "disabled")) {
		*out = 0;
		return 1;
	}
	return 0;
}

static int
parse_color(const char *s, unsigned int *out)
{
	char buf[16];
	size_t i, l;
	s = trim((char *)s);
	if (*s == '#')
		s++;
	l = strlen(s);
	if (l != 6 && l != 3)
		return 0;
	for (i = 0; i < l; i++)
		if (!isxdigit((unsigned char)s[i]))
			return 0;
	if (l == 3) {
		buf[0] = buf[1] = s[0];
		buf[2] = buf[3] = s[1];
		buf[4] = buf[5] = s[2];
		buf[6] = '\0';
		s = buf;
	}
	*out = (unsigned int)strtoul(s, NULL, 16);
	return 1;
}

/* comma separated list → arr; quoted or bare elements; returns count */
static int
parse_list(const char *s, char arr[][MAX_CLASS], int max)
{
	char buf[512];
	char *save = NULL, *tok, *q;
	int n = 0;
	snprintf(buf, sizeof(buf), "%s", s);
	for (tok = strtok_r(buf, ",", &save); tok && n < max;
	     tok = strtok_r(NULL, ",", &save)) {
		tok = trim(tok);
		if (!*tok)
			continue;
		q = arr[n];
		if (*tok == '"') {
			if (!parse_quoted(tok, q, MAX_CLASS))
				continue;
		} else {
			strip_comment(tok);
			snprintf(q, MAX_CLASS, "%s", tok);
		}
		if (q[0])
			n++;
	}
	return n;
}

/* parse "mod + shift + q" → mask + keysym.  "mod" sets MODTOKEN. */
static int
parse_combo(const char *s, unsigned int *maskp, KeySym *ksp)
{
	char buf[128], tmp[32];
	char *save = NULL, *tok;
	unsigned int mask = 0;
	KeySym ks = NoSymbol;
	int modtok = 0;

	snprintf(buf, sizeof(buf), "%s", s);
	for (tok = strtok_r(buf, "+", &save); tok;
	     tok = strtok_r(NULL, "+", &save)) {
		tok = trim(tok);
		if (!*tok)
			continue;
		if (strlen(tok) >= sizeof(tmp))
			return 0;
		for (size_t i = 0; tok[i]; i++)
			tmp[i] = (char)tolower((unsigned char)tok[i]);
		tmp[strlen(tok)] = '\0';

		if (!strcmp(tmp, "mod")) {
			modtok = 1;
		} else if (!strcmp(tmp, "shift")) {
			mask |= ShiftMask;
		} else if (!strcmp(tmp, "ctrl") || !strcmp(tmp, "control")) {
			mask |= ControlMask;
		} else if (!strcmp(tmp, "alt") || !strcmp(tmp, "mod1")) {
			mask |= Mod1Mask;
		} else if (!strcmp(tmp, "mod2")) {
			mask |= Mod2Mask;
		} else if (!strcmp(tmp, "mod3") || !strcmp(tmp, "hyper")) {
			mask |= Mod3Mask;
		} else if (!strcmp(tmp, "super") || !strcmp(tmp, "mod4") ||
			   !strcmp(tmp, "win") || !strcmp(tmp, "logo") ||
			   !strcmp(tmp, "cmd")) {
			mask |= Mod4Mask;
		} else if (!strcmp(tmp, "mod5")) {
			mask |= Mod5Mask;
		} else {
			KeySym k = keysym_from_name(tmp);
			if (k == NoSymbol)
				return 0;
			if (ks != NoSymbol)
				return 0; /* two plain keys in one combo */
			ks = k;
		}
	}
	if (ks == NoSymbol)
		return 0;
	*maskp = mask | (modtok ? MODTOKEN : 0);
	*ksp = ks;
	return 1;
}

static unsigned int
parse_modkey(const char *s)
{
	char tmp[32];
	size_t i;
	s = trim((char *)s);
	if (strlen(s) >= sizeof(tmp))
		return 0;
	for (i = 0; s[i]; i++)
		tmp[i] = (char)tolower((unsigned char)s[i]);
	tmp[i] = '\0';
	if (!strcmp(tmp, "super") || !strcmp(tmp, "mod4") ||
	    !strcmp(tmp, "win") || !strcmp(tmp, "logo"))
		return Mod4Mask;
	if (!strcmp(tmp, "alt") || !strcmp(tmp, "mod1"))
		return Mod1Mask;
	if (!strcmp(tmp, "ctrl") || !strcmp(tmp, "control") || !strcmp(tmp, "mod5"))
		return ControlMask;
	if (!strcmp(tmp, "mod2"))
		return Mod2Mask;
	if (!strcmp(tmp, "mod3") || !strcmp(tmp, "hyper"))
		return Mod3Mask;
	if (!strcmp(tmp, "shift"))
		return ShiftMask;
	return 0;
}

/* ------------------------------------------------------------------ */
/* line dispatch                                                       */
/* ------------------------------------------------------------------ */
static void
set_color(Config *c, const char *key, const char *val, int lineno)
{
	unsigned int v;
	if (!parse_color(val, &v)) {
		errline(lineno, "bad colour '%s' for %s", val, key);
		return;
	}
	if (!strcmp(key, "focused_border_colour") || !strcmp(key, "focused_border_color"))
		c->col_focused = v;
	else if (!strcmp(key, "unfocused_border_colour") || !strcmp(key, "unfocused_border_color"))
		c->col_unfocused = v;
	else if (!strcmp(key, "pinned_border_colour") || !strcmp(key, "pinned_border_color"))
		c->col_pinned = v;
	else if (!strcmp(key, "bar_bg_colour") || !strcmp(key, "bar_bg_color"))
		c->col_barbg = v;
	else if (!strcmp(key, "bar_fg_colour") || !strcmp(key, "bar_fg_color"))
		c->col_barfg = v;
	else if (!strcmp(key, "bar_accent_colour") || !strcmp(key, "bar_accent_color"))
		c->col_baraccent = v;
}

static void
set_uint(Config *c, const char *key, const char *val, int lineno)
{
	unsigned int v;
	if (!parse_uint(val, &v)) {
		errline(lineno, "bad number '%s' for %s", val, key);
		return;
	}
	if (!strcmp(key, "gaps"))
		c->gaps = v;
	else if (!strcmp(key, "border_width"))
		c->borderpx = v;
	else if (!strcmp(key, "master_width"))
		c->master_pct = v;
	else if (!strcmp(key, "master_count"))
		c->master_count = v;
	else if (!strcmp(key, "resize_master_amount"))
		c->mastep = v;
	else if (!strcmp(key, "move_window_amount"))
		c->moveamt = v;
	else if (!strcmp(key, "resize_window_amount"))
		c->resizeamt = v;
	else if (!strcmp(key, "snap_distance"))
		c->snap = v;
	else if (!strcmp(key, "motion_throttle"))
		c->throttle = v;
	else if (!strcmp(key, "statusbar_height") || !strcmp(key, "bar_height"))
		c->barh = v;
}

static void
set_bool(Config *c, const char *key, const char *val, int lineno)
{
	int v;
	if (!parse_bool(val, &v)) {
		errline(lineno, "bad boolean '%s' for %s", val, key);
		return;
	}
	if (!strcmp(key, "new_win_focus"))
		c->newwinfocus = v;
	else if (!strcmp(key, "warp_cursor"))
		c->warp = v;
	else if (!strcmp(key, "floating_on_top"))
		c->floatontop = v;
	else if (!strcmp(key, "new_win_master"))
		c->newwinmaster = v;
	else if (!strcmp(key, "focus_follows_mouse") || !strcmp(key, "auto_focus"))
		c->focusffm = v;
	else if (!strcmp(key, "statusbar") || !strcmp(key, "show_bar"))
		c->showbar = v;
	else if (!strcmp(key, "statusbar_top") || !strcmp(key, "bar_top"))
		c->bartop = v;
	else if (!strcmp(key, "respect_size_hints"))
		c->resizehints = v;
}

static void
add_bind(Config *c, const Bind *b, int lineno)
{
	if (c->nbinds >= MAX_BINDS) {
		warnline(lineno, "too many binds (max %d), ignored", MAX_BINDS);
		return;
	}
	c->binds[c->nbinds++] = *b;
}

static void
parse_bind_line(Config *c, const char *rest, int lineno, const char *kind)
{
	const char *p = strchr(rest, ':');
	char combo[128], val[512];
	unsigned int mask;
	KeySym ks;
	Bind b;

	if (!p) {
		errline(lineno, "%s line needs 'kind : combo : value'", kind);
		return;
	}
	if ((size_t)(p - rest) >= sizeof(combo)) {
		errline(lineno, "combo too long");
		return;
	}
	snprintf(combo, sizeof(combo), "%.*s", (int)(p - rest), rest);
	p++;
	/* value: quoted or bare (may itself contain ':') */
	{
		char *t = trim((char *)p);
		if (*t == '"') {
			if (!parse_quoted(t, val, sizeof(val))) {
				errline(lineno, "unterminated quote");
				return;
			}
		} else {
			snprintf(val, sizeof(val), "%s", t);
			strip_comment(val);
			trim(val);
		}
	}
	if (!parse_combo(combo, &mask, &ks)) {
		errline(lineno, "bad key combo '%s'", combo);
		return;
	}
	memset(&b, 0, sizeof(b));
	b.ks = ks;
	b.mask = mask;

	if (!strcmp(kind, "bind")) {
		if (!val[0]) {
			errline(lineno, "empty command");
			return;
		}
		b.type = B_SPAWN;
		snprintf(b.cmd, sizeof(b.cmd), "%.127s", val);
	} else if (!strcmp(kind, "call")) {
		int f = func_index(val);
		if (f < 0) {
			errline(lineno, "unknown function '%s'", val);
			return;
		}
		b.type = B_FUNC;
		b.func = f;
	} else { /* workspace */
		char act[16];
		int n, tag;
		if (sscanf(val, "%15s %d", act, &n) != 2) {
			errline(lineno, "workspace action needs 'move N' / 'swap N'");
			return;
		}
		if (n < 1 || n > MAX_TAGS) {
			errline(lineno, "workspace number out of range (1-%d)", MAX_TAGS);
			return;
		}
		tag = n - 1;
		if (!strcasecmp(act, "swap"))
			b.type = B_TAGSWAP;
		else if (!strcasecmp(act, "move") || !strcasecmp(act, "view") ||
			 !strcasecmp(act, "toggle"))
			b.type = B_TAGMOVE;
		else {
			errline(lineno, "unknown workspace action '%s'", act);
			return;
		}
		b.tag = tag;
	}
	add_bind(c, &b, lineno);
}

static int
parse_line(Config *c, char *line, int lineno)
{
	char *colon, *key, kbuf[64], *val;

	/* strip trailing newline / CR */
	line[strcspn(line, "\r\n")] = '\0';
	key = trim(line);
	if (!*key || *key == '#')
		return 0;

	colon = strchr(key, ':');
	if (!colon) {
		errline(lineno, "expected 'key : value'");
		return 0;
	}
	*colon = '\0';
	key = trim(key);
	val = trim(colon + 1);
	if (!key[0]) {
		errline(lineno, "empty key");
		return 0;
	}

	if (strlen(key) >= sizeof(kbuf)) {
		errline(lineno, "key too long");
		return 0;
	}
	{
		size_t i;
		for (i = 0; key[i]; i++)
			kbuf[i] = (char)tolower((unsigned char)key[i]);
		kbuf[i] = '\0';
	}

	/* bind / call / workspace lines carry their own structure */
	if (!strcmp(kbuf, "bind") || !strcmp(kbuf, "call") || !strcmp(kbuf, "workspace")) {
		parse_bind_line(c, val, lineno, kbuf);
		return 0;
	}

	/* colours: value may start with '#' (not a comment) */
	if (!strcmp(kbuf, "focused_border_colour") || !strcmp(kbuf, "focused_border_color") ||
	    !strcmp(kbuf, "unfocused_border_colour") || !strcmp(kbuf, "unfocused_border_color") ||
	    !strcmp(kbuf, "pinned_border_colour") || !strcmp(kbuf, "pinned_border_color") ||
	    !strcmp(kbuf, "bar_bg_colour") || !strcmp(kbuf, "bar_bg_color") ||
	    !strcmp(kbuf, "bar_fg_colour") || !strcmp(kbuf, "bar_fg_color") ||
	    !strcmp(kbuf, "bar_accent_colour") || !strcmp(kbuf, "bar_accent_color")) {
		set_color(c, kbuf, val, lineno);
		return 0;
	}

	/* unquoted values: drop trailing comments, unless the value is a colour */
	{
		char tmp[512];
		snprintf(tmp, sizeof(tmp), "%s", val);
		if (tmp[0] != '#' && tmp[0] != '"')
			strip_comment(tmp);
		val = trim(tmp);
	}

	/* numbers */
	if (!strcmp(kbuf, "gaps") || !strcmp(kbuf, "border_width") ||
	    !strcmp(kbuf, "master_width") || !strcmp(kbuf, "master_count") ||
	    !strcmp(kbuf, "resize_master_amount") || !strcmp(kbuf, "move_window_amount") ||
	    !strcmp(kbuf, "resize_window_amount") || !strcmp(kbuf, "snap_distance") ||
	    !strcmp(kbuf, "motion_throttle") || !strcmp(kbuf, "statusbar_height") ||
	    !strcmp(kbuf, "bar_height")) {
		set_uint(c, kbuf, val, lineno);
		return 0;
	}

	/* booleans */
	if (!strcmp(kbuf, "new_win_focus") || !strcmp(kbuf, "warp_cursor") ||
	    !strcmp(kbuf, "floating_on_top") || !strcmp(kbuf, "new_win_master") ||
	    !strcmp(kbuf, "focus_follows_mouse") || !strcmp(kbuf, "auto_focus") ||
	    !strcmp(kbuf, "statusbar") || !strcmp(kbuf, "show_bar") ||
	    !strcmp(kbuf, "statusbar_top") || !strcmp(kbuf, "bar_top") ||
	    !strcmp(kbuf, "respect_size_hints")) {
		set_bool(c, kbuf, val, lineno);
		return 0;
	}

	/* strings */
	if (!strcmp(kbuf, "mod_key")) {
		unsigned int m = parse_modkey(val);
		if (!m) {
			errline(lineno, "bad mod_key '%s'", val);
			return 0;
		}
		c->modmask = m;
		return 0;
	}
	if (!strcmp(kbuf, "statusbar_font") || !strcmp(kbuf, "bar_font")) {
		if (*val == '"') {
			char q[MAX_FONT];
			if (!parse_quoted(val, q, sizeof(q))) {
				errline(lineno, "unterminated quote");
				return 0;
			}
			snprintf(c->barfont, sizeof(c->barfont), "%s", q);
		} else {
			snprintf(c->barfont, sizeof(c->barfont), "%s", val);
		}
		return 0;
	}
	if (!strcmp(kbuf, "clock_format")) {
		snprintf(c->clockfmt, sizeof(c->clockfmt), "%s", val);
		return 0;
	}
	if (!strcmp(kbuf, "shell")) {
		if (*val == '"') {
			char q[sizeof(c->shell)];
			if (!parse_quoted(val, q, sizeof(q))) {
				errline(lineno, "unterminated quote for shell");
				return 0;
			}
			val = q;
		}
		snprintf(c->shell, sizeof(c->shell), "%s", val);
		return 0;
	}

	/* lists */
	if (!strcmp(kbuf, "should_float")) {
		c->nfloat = parse_list(val, c->floatpat, MAX_RULES);
		return 0;
	}
	if (!strcmp(kbuf, "start_fullscreen")) {
		c->nfullscreen = parse_list(val, c->fspat, MAX_RULES);
		return 0;
	}
	if (!strcmp(kbuf, "tag_names") || !strcmp(kbuf, "tags")) {
		char items[MAX_TAGS][MAX_CLASS];
		int n = parse_list(val, items, MAX_TAGS), i;
		for (i = 0; i < n; i++)
			snprintf(c->tagname[i], sizeof(c->tagname[i]), "%.15s", items[i]);
		return 0;
	}

	if (strict_mode)
		errline(lineno, "unknown key '%s'", key);
	else
		warnline(lineno, "unknown key '%s'", key);
	return 0;
}

/* ------------------------------------------------------------------ */
/* public interface                                                    */
/* ------------------------------------------------------------------ */
void
cfg_defaults(void)
{
	memset(&defaults, 0, sizeof(defaults));
	defaults.borderpx    = 1;
	defaults.gaps        = 4;
	defaults.snap        = 5;
	defaults.master_pct  = 60;
	defaults.master_count = 1;
	defaults.mastep      = 5;
	defaults.moveamt     = 25;
	defaults.resizeamt   = 25;
	defaults.throttle    = 60;
	defaults.focusffm    = 1;
	defaults.warp        = 1;
	defaults.floatontop  = 1;
	defaults.newwinfocus = 1;
	defaults.newwinmaster = 0;
	defaults.showbar     = 1;
	defaults.bartop      = 1;
	defaults.resizehints = 1;
	defaults.barh        = 18;
	defaults.modmask     = Mod4Mask;
	snprintf(defaults.shell, sizeof(defaults.shell), "%s", "/bin/sh");
	snprintf(defaults.barfont, sizeof(defaults.barfont),
	         "-*-fixed-medium-r-normal--*-*-*-*-*-iso8859-1");
	/* NOTE: strftime pattern, not a printf format */
	strncpy(defaults.clockfmt, "%H:%M", sizeof(defaults.clockfmt) - 1);
	defaults.clockfmt[sizeof(defaults.clockfmt) - 1] = '\0';
	defaults.col_focused   = 0x005577;
	defaults.col_unfocused = 0x444444;
	defaults.col_pinned    = 0xffb000;
	defaults.col_barbg     = 0x222222;
	defaults.col_barfg     = 0xbbbbbb;
	defaults.col_baraccent = 0x005577;
	{
		int i;
		char buf[8];
		for (i = 0; i < MAX_TAGS; i++) {
			snprintf(buf, sizeof(buf), "%d", i + 1);
			snprintf(defaults.tagname[i], sizeof(defaults.tagname[i]),
			         "%s", buf);
		}
	}
	defaults_ready = 1;
	cfg = defaults;
}

static void
finalize(Config *c)
{
	int i;
	if (c->master_pct < 10)   c->master_pct = 10;
	if (c->master_pct > 90)   c->master_pct = 90;
	if (c->master_count < 1)  c->master_count = 1;
	if (c->master_count > 8)  c->master_count = 8;
	if (c->gaps > 64)         c->gaps = 64;
	if (c->borderpx > 16)     c->borderpx = 16;
	if (c->snap > 64)         c->snap = 64;
	if (c->throttle > 1000)   c->throttle = 1000;
	if (!c->moveamt)          c->moveamt = 25;
	if (c->moveamt > 4096)    c->moveamt = 4096;
	if (!c->resizeamt)        c->resizeamt = 25;
	if (c->resizeamt > 4096)  c->resizeamt = 4096;
	if (!c->mastep)           c->mastep = 5;
	if (c->mastep > 20)       c->mastep = 20;
	if (c->barh < 8)          c->barh = 8;
	if (c->barh > 64)         c->barh = 64;
	if (!c->modmask)          c->modmask = Mod4Mask;
	if (!c->barfont[0])
		snprintf(c->barfont, sizeof(c->barfont),
		         "-*-fixed-medium-r-normal--*-*-*-*-*-iso8859-1");
	if (!c->clockfmt[0]) {
		/* strftime pattern, not a printf format */
		strncpy(c->clockfmt, "%H:%M", sizeof(c->clockfmt) - 1);
		c->clockfmt[sizeof(c->clockfmt) - 1] = '\0';
	}
	for (i = 0; i < MAX_TAGS && !c->tagname[i][0]; i++) {
		char buf[8];
		snprintf(buf, sizeof(buf), "%d", i + 1);
		snprintf(c->tagname[i], sizeof(c->tagname[i]), "%s", buf);
	}
	/* resolve "mod" tokens now that mod_key is known */
	for (i = 0; i < c->nbinds; i++) {
		Bind *b = &c->binds[i];
		if (b->mask & MODTOKEN)
			b->mask = (b->mask & ~MODTOKEN) | c->modmask;
	}
}

/* parse file into *out (pre-filled with defaults).
 * returns: -1 file not readable; >0 number of errors (only possible in
 * strict mode, where the result must be rejected); 0 = ok.
 * In non-strict (runtime) mode bad lines are skipped with a message and
 * the rest of the file is applied, so one typo never bricks the WM. */
static int
parse_file(const char *path, Config *out, int strict)
{
	FILE *f;
	char *line = NULL;
	size_t cap = 0;
	int lineno = 0;

	*out = defaults;
	nerrors = nwarnings = 0;
	strict_mode = strict;
	errbuf[0] = '\0';

	f = fopen(path, "r");
	if (!f)
		return -1;
	while (getline(&line, &cap, f) != -1) {
		lineno++;
		parse_line(out, line, lineno);
	}
	free(line);
	fclose(f);

	if (strict && nerrors > 0)
		return nerrors;   /* reject: caller keeps the previous config */
	finalize(out);
	return 0;
}

int
cfg_load(const char *path, int strict)
{
	Config fresh;
	int r;

	if (!defaults_ready)
		cfg_defaults();
	r = parse_file(path, &fresh, strict);
	if (r < 0)
		return r;             /* not readable; cfg untouched */
	if (r > 0)
		return r;             /* strict errors; cfg untouched */
	cfg = fresh;              /* atomic swap */
	return 0;
}

/* canonical dump — used by the test-suite to verify parsing */
void
cfg_dump(FILE *out)
{
	int i;
	fprintf(out, "modmask=0x%x\n", cfg.modmask);
	fprintf(out, "gaps=%u\n", cfg.gaps);
	fprintf(out, "border_width=%u\n", cfg.borderpx);
	fprintf(out, "master_width=%u\n", cfg.master_pct);
	fprintf(out, "master_count=%u\n", cfg.master_count);
	fprintf(out, "snap=%u\n", cfg.snap);
	fprintf(out, "throttle=%u\n", cfg.throttle);
	fprintf(out, "moveamt=%u\n", cfg.moveamt);
	fprintf(out, "resizeamt=%u\n", cfg.resizeamt);
	fprintf(out, "mastep=%u\n", cfg.mastep);
	fprintf(out, "focusffm=%d\n", cfg.focusffm);
	fprintf(out, "warp=%d\n", cfg.warp);
	fprintf(out, "floatontop=%d\n", cfg.floatontop);
	fprintf(out, "newwinfocus=%d\n", cfg.newwinfocus);
	fprintf(out, "newwinmaster=%d\n", cfg.newwinmaster);
	fprintf(out, "showbar=%d\n", cfg.showbar);
	fprintf(out, "bartop=%d\n", cfg.bartop);
	fprintf(out, "barh=%u\n", cfg.barh);
	fprintf(out, "barfont=%s\n", cfg.barfont);
	fprintf(out, "clockfmt=%s\n", cfg.clockfmt);
	fprintf(out, "shell=%s\n", cfg.shell);
	fprintf(out, "col_focused=%06x\n", cfg.col_focused);
	fprintf(out, "col_unfocused=%06x\n", cfg.col_unfocused);
	fprintf(out, "col_pinned=%06x\n", cfg.col_pinned);
	fprintf(out, "col_barbg=%06x\n", cfg.col_barbg);
	fprintf(out, "col_barfg=%06x\n", cfg.col_barfg);
	fprintf(out, "col_baraccent=%06x\n", cfg.col_baraccent);
	fprintf(out, "nfloat=%d\n", cfg.nfloat);
	for (i = 0; i < cfg.nfloat; i++)
		fprintf(out, "floatpat=%s\n", cfg.floatpat[i]);
	fprintf(out, "nfullscreen=%d\n", cfg.nfullscreen);
	for (i = 0; i < cfg.nfullscreen; i++)
		fprintf(out, "fspat=%s\n", cfg.fspat[i]);
	fprintf(out, "nbinds=%d\n", cfg.nbinds);
	for (i = 0; i < cfg.nbinds; i++) {
		Bind *b = &cfg.binds[i];
		const char *tname = b->type == B_SPAWN ? "spawn" :
		                    b->type == B_FUNC ? "func" :
		                    b->type == B_TAGMOVE ? "tagmove" : "tagswap";
		fprintf(out, "bind %s mask=0x%x ks=0x%lx", tname, b->mask, (unsigned long)b->ks);
		if (b->type == B_SPAWN)
			fprintf(out, " cmd=%s", b->cmd);
		else if (b->type == B_FUNC)
			fprintf(out, " func=%d", b->func);
		else
			fprintf(out, " tag=%d", b->tag);
		fputc('\n', out);
	}
	for (i = 0; i < MAX_TAGS; i++)
		fprintf(out, "tagname=%s\n", cfg.tagname[i]);
}