/* wm2-pinch: two-finger touchpad pinch -> page zoom (Ctrl+wheel) on X11.
 *
 * Chrome and Chromium on X11 do not take the X server's XInput 2.4 pinch
 * gestures themselves.  wm2-pinch listens for pinches on the root window
 * (without a grab, so it only sees pinches that no application selected)
 * and, when the window under the pointer belongs to one of the chosen
 * applications, sends Ctrl+wheel through XTest: fingers apart = wheel up =
 * zoom in, fingers together = wheel down = zoom out, one step for every
 * "step" times the scale changes, while the fingers are still moving.
 * Ctrl+wheel does not depend on the keyboard layout or the input method,
 * as Ctrl+plus does.  Needs neither root nor the "input" group.
 *
 *   wm2-pinch [-a apps] [-s step] [-v]
 *     -a LIST  WM_CLASS of the applications to zoom: words separated by
 *              spaces or commas, each matched case-insensitively against
 *              part of the class or instance name; "none" turns it off
 *              (default: ~/.wm2rc pinch_apps, else "chrome chromium")
 *     -s R     pinch scale for one zoom step, more than 1; larger is less
 *              sensitive (default: ~/.wm2rc pinch_step, else 1.12)
 *     -v       log every pinch to stderr
 *
 * ~/.wm2rc is read again at the start of a pinch when it has changed, so
 * pinch_apps and pinch_step take effect without a restart.  Started by
 * wm2-session when installed.
 *
 * Copyright (c) 2026 tetsu.  MIT licence, see COPYING.
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XInput2.h>
#include <X11/extensions/XTest.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_APPS "chrome chromium"
#define DEFAULT_STEP 1.12

static int verbose;
static char apps[512] = DEFAULT_APPS;	/* in effect */
static double step = DEFAULT_STEP;
static const char *optApps;		/* -a / -s win over ~/.wm2rc */
static double optStep;

static char rcPath[1024];
static struct timespec rcTime;		/* ~/.wm2rc as last read */
static off_t rcSize = -1;

/* "key value  # comment" or 'key "value with #"', the ~/.wm2rc syntax */
static int splitLine(char *line, char **key, char **val)
{
    char *p = line, *q;
    while (isspace((unsigned char)*p)) ++p;
    if (!*p || *p == '#') return 0;
    *key = p;
    while (*p && !isspace((unsigned char)*p)) ++p;
    if (*p) *p++ = '\0';
    while (isspace((unsigned char)*p)) ++p;
    if (*p == '"') {
        ++p;
        if ((q = strchr(p, '"'))) *q = '\0';
    } else {
        if ((q = strchr(p, '#'))) *q = '\0';
        q = p + strlen(p);
        while (q > p && isspace((unsigned char)q[-1])) *--q = '\0';
    }
    *val = p;
    return 1;
}

/* Settings from ~/.wm2rc when it changed since the last call (and the first
 * time); the command line options stay in force over it. */
static void readConfig(void)
{
    struct stat st;
    if (stat(rcPath, &st) != 0) {	/* no ~/.wm2rc: the defaults */
        memset(&st, 0, sizeof st);
        st.st_size = -2;
    }
    if (st.st_size == rcSize && st.st_mtim.tv_sec == rcTime.tv_sec
        && st.st_mtim.tv_nsec == rcTime.tv_nsec)
        return;
    rcTime = st.st_mtim;
    rcSize = st.st_size;

    char fileApps[sizeof apps] = DEFAULT_APPS;
    double fileStep = DEFAULT_STEP;
    FILE *f = fopen(rcPath, "r");
    if (f) {
        char line[1024], *k, *v;
        while (fgets(line, sizeof line, f)) {
            if (!splitLine(line, &k, &v)) continue;
            if (!strcmp(k, "pinch_apps")) snprintf(fileApps, sizeof fileApps, "%s", v);
            else if (!strcmp(k, "pinch_step")) {
                double s = atof(v);
                if (s > 1.0) fileStep = s;
                else fprintf(stderr, "wm2-pinch: %s: pinch_step must be more than 1\n", rcPath);
            }
        }
        fclose(f);
    }
    snprintf(apps, sizeof apps, "%s", optApps ? optApps : fileApps);
    step = optStep > 1.0 ? optStep : fileStep;
    if (verbose) fprintf(stderr, "wm2-pinch: apps \"%s\", step %.3f\n", apps, step);
}

/* s contains (case-insensitively) one of the words of apps */
static int isWanted(const char *s)
{
    if (!s || !*s) return 0;
    const char *w = apps;
    for (;;) {
        while (*w == ' ' || *w == '\t' || *w == ',') ++w;
        if (!*w) return 0;
        size_t n = strcspn(w, " \t,");
        if (n == 4 && !strncasecmp(w, "none", 4)) return 0;
        for (const char *p = s; *p; ++p)
            if (!strncasecmp(p, w, n)) return 1;
        w += n;
    }
}

/* Depth-first search below w (topmost child first) for the window with
 * WM_CLASS, i.e. the client inside the window manager's frame; 1 if it is
 * one of the applications.  name gets "instance/class" for the log. */
static int findApp(Display *d, Window w, int depth, char *name, size_t nlen)
{
    XClassHint h;
    if (XGetClassHint(d, w, &h)) {
        int hit = isWanted(h.res_class) || isWanted(h.res_name);
        snprintf(name, nlen, "%s/%s", h.res_name ? h.res_name : "",
                 h.res_class ? h.res_class : "");
        if (h.res_name) XFree(h.res_name);
        if (h.res_class) XFree(h.res_class);
        return hit;
    }
    if (depth > 4) return 0;
    Window root, parent, *kids = NULL;
    unsigned int n = 0;
    int hit = 0;
    if (XQueryTree(d, w, &root, &parent, &kids, &n)) {
        for (int i = (int)n - 1; i >= 0 && !hit; i--)
            hit = findApp(d, kids[i], depth + 1, name, nlen);
        if (kids) XFree(kids);
    }
    return hit;
}

/* X allows one client per window to select gesture events (as with button
 * presses): BadAccess on the root window means another program has them. */
static int selectFailed;
static int onSelectError(Display *d, XErrorEvent *e)
{
    (void)d;
    if (e->error_code == BadAccess) selectFailed = 1;
    else selectFailed = 2;
    return 0;
}

static void zoom(Display *d, KeyCode ctrl, int in)
{
    unsigned int button = in ? 4 : 5;
    XTestFakeKeyEvent(d, ctrl, True, CurrentTime);
    XTestFakeButtonEvent(d, button, True, CurrentTime);
    XTestFakeButtonEvent(d, button, False, CurrentTime);
    XTestFakeKeyEvent(d, ctrl, False, CurrentTime);
    XFlush(d);
}

static void usage(int status)
{
    fputs("usage: wm2-pinch [-a apps] [-s step] [-v]\n"
          "  -a LIST  WM_CLASS words of the applications to zoom, \"none\" = off\n"
          "           (default: ~/.wm2rc pinch_apps, else \"" DEFAULT_APPS "\")\n"
          "  -s R     pinch scale per zoom step, > 1; larger = less sensitive\n"
          "           (default: ~/.wm2rc pinch_step, else 1.12)\n"
          "  -v       log every pinch to stderr\n", status ? stderr : stdout);
    exit(status);
}

int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "a:s:vh")) != -1) {
        switch (opt) {
        case 'a': optApps = optarg; break;
        case 's':
            optStep = atof(optarg);
            if (optStep <= 1.0) {
                fprintf(stderr, "wm2-pinch: -s needs a number more than 1\n");
                return 2;
            }
            break;
        case 'v': verbose = 1; break;
        case 'h': usage(0); break;
        default: usage(2);
        }
    }
    if (optind < argc) usage(2);

    const char *home = getenv("HOME");
    snprintf(rcPath, sizeof rcPath, "%s/.wm2rc", home ? home : ".");
    readConfig();

    Display *d = XOpenDisplay(NULL);
    if (!d) { fprintf(stderr, "wm2-pinch: cannot open display\n"); return 1; }
    int xi, ev, er, major = 2, minor = 4;
    if (!XQueryExtension(d, "XInputExtension", &xi, &ev, &er) ||
        XIQueryVersion(d, &major, &minor) != Success || major * 10 + minor < 24) {
        fprintf(stderr, "wm2-pinch: the X server has no XInput 2.4 gestures (Xorg 21 or later)\n");
        return 1;
    }
    int tev, terr, tmaj, tmin;
    if (!XTestQueryExtension(d, &tev, &terr, &tmaj, &tmin)) {
        fprintf(stderr, "wm2-pinch: the X server has no XTEST extension\n");
        return 1;
    }
    Window root = DefaultRootWindow(d);
    KeyCode ctrl = XKeysymToKeycode(d, XK_Control_L);
    if (!ctrl) { fprintf(stderr, "wm2-pinch: no keycode for Control_L\n"); return 1; }

    unsigned char bits[XIMaskLen(XI_LASTEVENT)] = {0};
    XISetMask(bits, XI_GesturePinchBegin);
    XISetMask(bits, XI_GesturePinchUpdate);
    XISetMask(bits, XI_GesturePinchEnd);
    XIEventMask mask = { XIAllMasterDevices, sizeof bits, bits };
    /* No grab (unlike wm2-swipe): an application that handles pinches
     * itself keeps them, and only the rest reach the root window. */
    XErrorHandler oldHandler = XSetErrorHandler(onSelectError);
    XISelectEvents(d, root, &mask, 1);
    XSync(d, False);
    XSetErrorHandler(oldHandler);
    if (selectFailed) {
        fprintf(stderr, selectFailed == 1
                ? "wm2-pinch: another program already receives the pinch gestures on the "
                  "root window (wm2-pinch running twice, or a desktop such as GNOME)\n"
                : "wm2-pinch: cannot select the pinch gestures on the root window\n");
        return 1;
    }

    int active = 0, sent = 0;
    for (;;) {
        XEvent e;
        XNextEvent(d, &e);
        if (e.type != GenericEvent || e.xcookie.extension != xi
            || !XGetEventData(d, &e.xcookie))
            continue;
        XIGesturePinchEvent *g = e.xcookie.data;
        switch (e.xcookie.evtype) {
        case XI_GesturePinchBegin: {
            char name[256] = "";
            readConfig();
            active = g->child && findApp(d, g->child, 0, name, sizeof name);
            sent = 0;
            if (verbose) fprintf(stderr, "wm2-pinch: begin child=0x%lx %s -> %s\n",
                                 g->child, name, active ? "zoom" : "ignore");
            break;
        }
        case XI_GesturePinchUpdate:
            if (active && g->scale > 0) {
                double steps = log(g->scale) / log(step);
                while (steps - sent >= 1.0) { zoom(d, ctrl, 1); sent++; }
                while (steps - sent <= -1.0) { zoom(d, ctrl, 0); sent--; }
            }
            break;
        case XI_GesturePinchEnd:
            if (verbose) fprintf(stderr, "wm2-pinch: end scale=%.2f steps=%d\n",
                                 g->scale, sent);
            active = 0;
            break;
        }
        XFreeEventData(d, &e.xcookie);
    }
}
