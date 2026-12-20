/* See LICENSE for license details.
 *
 * test-client — tiny X client used by the kwm test-suite.
 *
 * Modes:
 *   (default)       map N windows (staggered), print their ids and every
 *                   geometry change, run for T seconds (-k = forever).
 *                   Honours WM_DELETE_WINDOW (destroys the window).
 *   --warp X Y      warp the pointer to absolute X Y, then exit
 *   --active        print _NET_ACTIVE_WINDOW (decimal) or "none", exit
 *   --desktop       print _NET_CURRENT_DESKTOP (decimal) or "none", exit
 *   --clients       print _NET_CLIENT_LIST ("COUNT n" + one id per line)
 *
 * Output lines:
 *   WIN <index> <windowid>
 *   GEO <index> <x> <y> <w> <h>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>

static volatile sig_atomic_t quitflag;
static Atom delatom;

static void
onterm(int sig)
{
	(void)sig;
	quitflag = 1;
}

/* returns 1 and sets *out if the property exists (even when its value
 * is 0); returns 0 when the property is absent */
static int
getprop(Display *dpy, Window w, const char *prop, Atom rtype,
        unsigned long *out)
{
	Atom atom = XInternAtom(dpy, prop, False);
	Atom type = None;
	int fmt = 0;
	unsigned long n = 0, after = 0;
	unsigned char *p = NULL;
	int ok = 0;

	if (XGetWindowProperty(dpy, w, atom, 0, 1, False, rtype,
	                       &type, &fmt, &n, &after, &p) == Success && p && n) {
		*out = *(unsigned long *)p;
		ok = 1;
		XFree(p);
	}
	return ok;
}

int
main(int argc, char *argv[])
{
	Display *dpy;
	Window root;
	int n = 3, t = 3, keep = 0, i;
	const char *cls = "kwmtest";
	int wins[64];
	int lastx[64], lasty[64], lastw[64], lasth[64];
	int dead[64];
	struct sigaction sa;

	memset(dead, 0, sizeof(dead));

	/* --- argument parsing --- */
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-n") && i + 1 < argc) {
			n = atoi(argv[++i]);
		} else if (!strcmp(argv[i], "-t") && i + 1 < argc) {
			t = atoi(argv[++i]);
		} else if (!strcmp(argv[i], "-c") && i + 1 < argc) {
			cls = argv[++i];
		} else if (!strcmp(argv[i], "-k")) {
			keep = 1;
		} else if (!strcmp(argv[i], "--warp") && i + 2 < argc) {
			int x = atoi(argv[i + 1]), y = atoi(argv[i + 2]);
			if (!(dpy = XOpenDisplay(NULL))) {
				fprintf(stderr, "test-client: cannot open display\n");
				return 1;
			}
			XWarpPointer(dpy, None, DefaultRootWindow(dpy), 0, 0, 0, 0, x, y);
			XSync(dpy, False);
			XCloseDisplay(dpy);
			return 0;
		} else if (!strcmp(argv[i], "--active") || !strcmp(argv[i], "--desktop")) {
			int isactive = !strcmp(argv[i], "--active");
			const char *prop = isactive ? "_NET_ACTIVE_WINDOW"
			                            : "_NET_CURRENT_DESKTOP";
			Atom rtype = isactive ? XA_WINDOW : XA_CARDINAL;
			unsigned long v = 0;
			if (!(dpy = XOpenDisplay(NULL)))
				return 1;
			if (getprop(dpy, DefaultRootWindow(dpy), prop, rtype, &v))
				printf("%lu\n", v);
			else
				printf("none\n");
			XCloseDisplay(dpy);
			return 0;
		} else if (!strcmp(argv[i], "--clients")) {
			Atom type = None;
			int fmt = 0;
			unsigned long n = 0, after = 0, k;
			unsigned char *p = NULL;
			unsigned long *wl;
			if (!(dpy = XOpenDisplay(NULL)))
				return 1;
			if (XGetWindowProperty(dpy, DefaultRootWindow(dpy),
			                       XInternAtom(dpy, "_NET_CLIENT_LIST", False),
			                       0, 4096, False, XA_WINDOW, &type, &fmt,
			                       &n, &after, &p) == Success && p) {
				printf("COUNT %lu\n", n);
				wl = (unsigned long *)p;
				for (k = 0; k < n; k++)
					printf("WIN %lu\n", wl[k]);
				XFree(p);
			} else {
				printf("COUNT 0\n");
			}
			XCloseDisplay(dpy);
			return 0;
		} else {
			fprintf(stderr, "usage: test-client [-n N] [-t SEC] [-c CLASS] [-k]"
			                " | --warp X Y | --active | --desktop | --clients\n");
			return 1;
		}
	}
	if (n < 1)
		n = 1;
	if (n > 64)
		n = 64;

	if (!(dpy = XOpenDisplay(NULL))) {
		fprintf(stderr, "test-client: cannot open display\n");
		return 1;
	}
	root = DefaultRootWindow(dpy);

	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	sa.sa_handler = onterm;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);

	/* --- map windows --- */
	for (i = 0; i < n; i++) {
		char name[32];
		XSetWindowAttributes swa;
		XClassHint ch;
		XSizeHints sh;
		Window w;
		Atom del;
		Atom plist[1];

		memset(&swa, 0, sizeof(swa));
		swa.background_pixel = WhitePixel(dpy, DefaultScreen(dpy));
		swa.border_pixel = BlackPixel(dpy, DefaultScreen(dpy));
		w = XCreateWindow(dpy, root, 50 + i * 30, 50 + i * 30, 300, 200,
		                  0, CopyFromParent, InputOutput,
		                  CopyFromParent, CWBackPixel | CWBorderPixel, &swa);
		snprintf(name, sizeof(name), "kwm-test-%d", i);
		XStoreName(dpy, w, name);

		ch.res_name = (char *)cls;
		ch.res_class = "Kwmtest";
		XSetClassHint(dpy, w, &ch);

		memset(&sh, 0, sizeof(sh));
		sh.flags = PMinSize;
		sh.min_width = 120;
		sh.min_height = 90;
		XSetWMNormalHints(dpy, w, &sh);

		del = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
		delatom = del;
		plist[0] = del;
		XSetWMProtocols(dpy, w, plist, 1);
		/* NB: ClientMessage events are delivered regardless of event
		 * masks, so no XSelectInput is needed to see WM_DELETE_WINDOW */

		wins[i] = (int)w;
		lastx[i] = lasty[i] = lastw[i] = lasth[i] = -1;
		XMapWindow(dpy, w);
		printf("WIN %d %lu\n", i, (unsigned long)w);
		fflush(stdout);
		XSync(dpy, False);
		usleep(200 * 1000); /* stagger so the WM sees each map separately */
	}

	/* --- poll geometry until timeout / signal --- */
	{
		int elapsed_ms = 0;
		while (!quitflag && elapsed_ms < t * 1000) {
			XEvent ev;
			/* honour WM_DELETE_WINDOW from the WM */
			while (XPending(dpy)) {
				XNextEvent(dpy, &ev);
				if (ev.type == ClientMessage &&
				    (Atom)ev.xclient.data.l[0] == delatom) {
					Window dw = (Window)ev.xclient.window;
					for (i = 0; i < n; i++)
						if ((Window)wins[i] == dw)
							dead[i] = 1;
					XDestroyWindow(dpy, dw);
				}
			}
			for (i = 0; i < n; i++) {
				XWindowAttributes wa;
				if (dead[i] || !XGetWindowAttributes(dpy, wins[i], &wa))
					continue;
				if (wa.map_state != IsViewable)
					continue;
				if (wa.x != lastx[i] || wa.y != lasty[i] ||
				    wa.width != lastw[i] || wa.height != lasth[i]) {
					lastx[i] = wa.x;
					lasty[i] = wa.y;
					lastw[i] = wa.width;
					lasth[i] = wa.height;
					printf("GEO %d %d %d %d %d\n", i, wa.x, wa.y,
					       wa.width, wa.height);
					fflush(stdout);
				}
			}
			usleep(150 * 1000);
			elapsed_ms += 150;
		}
	}
	(void)keep;

	XCloseDisplay(dpy); /* destroys the windows → exercises unmanage */
	return 0;
}