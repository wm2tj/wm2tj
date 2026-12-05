/* wm2-tappaste: a touchpad middle-button tap pastes the clipboard on X11.
 *
 * The middle button of X11 pastes PRIMARY, the text selected last, not the
 * CLIPBOARD that Ctrl+C fills.  People used to other systems tap with three
 * fingers (libinput's middle button) expecting what they copied, and get
 * whatever was selected last instead (an autocompleted address bar, for
 * instance).  wm2-tappaste takes a synchronous passive grab of the middle
 * button on the root window; when a press comes from a touchpad, it copies
 * the text of CLIPBOARD into PRIMARY (owning PRIMARY itself) while the
 * pointer is frozen, then replays the press to the application, which then
 * pastes it.  Presses from other devices (a mouse's real middle button) are
 * replayed untouched, so they keep pasting the selected text.  Needs
 * neither root nor the "input" group.
 *
 *   wm2-tappaste [-m mode] [-d devices] [-v]
 *     -m MODE  clipboard: a touchpad middle click pastes the clipboard;
 *              primary: it pastes the selected text as usual (nothing done)
 *              (default: ~/.wm2rc tap_paste, else clipboard)
 *     -d LIST  devices that count as touchpads: words matched
 *              case-insensitively against part of the X input device name
 *              (default: any device with libinput or synaptics tapping, or
 *              with "touchpad", "trackpad" or "glidepoint" in its name)
 *     -v       log every middle click to stderr
 *
 * When the clipboard is empty or holds no text, PRIMARY is left as it is.
 * ~/.wm2rc is read again at a middle click when it has changed.  Started by
 * wm2-session when installed.
 *
 * Copyright (c) 2026 tetsu.  MIT licence, see COPYING.
 */
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/extensions/XInput2.h>
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FETCH_TIMEOUT_MS 300		/* the clipboard owner's first answer */
#define INCR_TIMEOUT_MS  2000		/* a large (INCR) clipboard, in all */
#define MAX_TEXT (64L << 20)		/* larger clipboards are left alone */
#define INCR_CHUNK (64L << 10)		/* what we send per INCR step */
#define MAX_XFERS 8

static int verbose;
static int pasteClipboard = 1;		/* in effect */
static const char *optMode;		/* -m wins over ~/.wm2rc */
static const char *optDevices;

static char rcPath[1024];
static struct timespec rcTime;
static off_t rcSize = -1;

static Display *dpy;
static Window win;			/* ours: receives the clipboard, owns PRIMARY */
static Atom aClipboard, aTargets, aTimestamp, aUtf8, aText, aTextPlain,
            aTextPlainUtf8, aIncr, aProp;

static unsigned char *text;		/* PRIMARY's contents while we own it */
static long textLen;
static Time ownTime;
static long maxProp;			/* bytes that fit in one ChangeProperty */

/* INCR transfers of our PRIMARY to requestors, one step per property delete */
static struct Xfer {
    Window w;
    Atom prop, type;
    unsigned char *data;
    long len, off;
} xfers[MAX_XFERS];

/* ---- ~/.wm2rc ---------------------------------------------------------- */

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

/* 1 = clipboard, 0 = primary, -1 = neither */
static int parseMode(const char *s)
{
    if (!strcasecmp(s, "clipboard")) return 1;
    if (!strcasecmp(s, "primary")) return 0;
    return -1;
}

static void readConfig(void)
{
    struct stat st;
    if (stat(rcPath, &st) != 0) {
        memset(&st, 0, sizeof st);
        st.st_size = -2;
    }
    if (st.st_size == rcSize && st.st_mtim.tv_sec == rcTime.tv_sec
        && st.st_mtim.tv_nsec == rcTime.tv_nsec)
        return;
    rcTime = st.st_mtim;
    rcSize = st.st_size;

    int fileMode = 1;
    FILE *f = fopen(rcPath, "r");
    if (f) {
        char line[1024], *k, *v;
        while (fgets(line, sizeof line, f)) {
            if (!splitLine(line, &k, &v) || strcmp(k, "tap_paste")) continue;
            int m = parseMode(v);
            if (m < 0) fprintf(stderr, "wm2-tappaste: %s: tap_paste must be clipboard or primary\n", rcPath);
            else fileMode = m;
        }
        fclose(f);
    }
    pasteClipboard = optMode ? parseMode(optMode) : fileMode;
    if (verbose) fprintf(stderr, "wm2-tappaste: tap_paste %s\n",
                         pasteClipboard ? "clipboard" : "primary");
}

/* ---- which device is a touchpad ---------------------------------------- */

static struct { int id, touchpad; } devCache[64];
static int nDevCache;

static int hasWord(const char *s, const char *words)
{
    const char *w = words;
    for (;;) {
        while (*w == ' ' || *w == '\t' || *w == ',') ++w;
        if (!*w) return 0;
        size_t n = strcspn(w, " \t,");
        for (const char *p = s; *p; ++p)
            if (!strncasecmp(p, w, n)) return 1;
        w += n;
    }
}

static int isTouchpad(int id)
{
    for (int i = 0; i < nDevCache; i++)
        if (devCache[i].id == id) return devCache[i].touchpad;

    int found = 0, n = 0;
    XIDeviceInfo *info = XIQueryDevice(dpy, id, &n);
    if (info && n > 0 && info->use == XISlavePointer) {
        if (optDevices) found = hasWord(info->name, optDevices);
        else {
            int np = 0;
            Atom *props = XIListProperties(dpy, id, &np);
            for (int i = 0; i < np && !found; i++) {
                char *pn = XGetAtomName(dpy, props[i]);
                if (pn && (!strcmp(pn, "libinput Tapping Enabled")
                           || !strcmp(pn, "Synaptics Tap Action")))
                    found = 1;
                if (pn) XFree(pn);
            }
            if (props) XFree(props);
            if (!found) found = hasWord(info->name, "touchpad trackpad glidepoint");
        }
        if (verbose) fprintf(stderr, "wm2-tappaste: device %d \"%s\": %s\n",
                             id, info->name, found ? "touchpad" : "not a touchpad");
    }
    if (info) XIFreeDeviceInfo(info);
    if (nDevCache < (int)(sizeof devCache / sizeof devCache[0])) {
        devCache[nDevCache].id = id;
        devCache[nDevCache].touchpad = found;
        nDevCache++;
    }
    return found;
}

/* ---- waiting for one kind of event, with a deadline -------------------- */

static long nowMs(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* Take the first queued event that pred accepts, leaving the others queued,
 * waiting until the deadline (nowMs() time).  0 when none came in time. */
static int waitFor(XEvent *e, Bool (*pred)(Display *, XEvent *, XPointer),
                   XPointer arg, long deadline)
{
    for (;;) {
        if (XCheckIfEvent(dpy, e, pred, arg)) return 1;
        long left = deadline - nowMs();
        if (left <= 0) return 0;
        struct pollfd p = { ConnectionNumber(dpy), POLLIN, 0 };
        if (poll(&p, 1, (int)left) < 0 && errno != EINTR) return 0;
        /* read what arrived into the queue without blocking */
        XEventsQueued(dpy, QueuedAfterReading);
    }
}

static Bool isSelNotify(Display *d, XEvent *e, XPointer arg)
{
    (void)d; (void)arg;
    return e->type == SelectionNotify && e->xselection.requestor == win;
}

static Bool isPropNew(Display *d, XEvent *e, XPointer arg)
{
    (void)d; (void)arg;
    return e->type == PropertyNotify && e->xproperty.window == win
        && e->xproperty.atom == aProp && e->xproperty.state == PropertyNewValue;
}

/* ---- getting the clipboard's text -------------------------------------- */

static int append(unsigned char **buf, long *len, const unsigned char *p, long n)
{
    if (*len + n > MAX_TEXT) return 0;
    unsigned char *b = realloc(*buf, *len + n + 1);
    if (!b) return 0;
    memcpy(b + *len, p, n);
    *len += n;
    b[*len] = '\0';
    *buf = b;
    return 1;
}

/* Read aProp on our window (deleting it); its type in *type.  The bytes
 * read, -2 when the property is not there, -1 on error. */
static long readProp(unsigned char **buf, long *len, Atom *type)
{
    Atom t; int fmt; unsigned long n, after; unsigned char *p = NULL;
    if (XGetWindowProperty(dpy, win, aProp, 0, MAX_TEXT / 4 + 1, True, AnyPropertyType,
                           &t, &fmt, &n, &after, &p) != Success)
        return -1;
    *type = t;
    long bytes = (long)n * (fmt == 32 ? (long)sizeof(long) : fmt / 8);
    long r = (t == None) ? -2 : bytes;
    if (p && t != aIncr && t != None && fmt == 8 && !append(buf, len, p, bytes)) r = -1;
    if (after) r = -1;			/* larger than MAX_TEXT */
    if (p) XFree(p);
    return r;
}

/* The clipboard's text as UTF-8 (malloc'd, NUL-terminated) or NULL. */
static unsigned char *fetchClipboard(Time t, long *outLen)
{
    Window owner = XGetSelectionOwner(dpy, aClipboard);
    if (owner == None) {
        if (verbose) fprintf(stderr, "wm2-tappaste: the clipboard is empty\n");
        return NULL;
    }
    unsigned char *buf = NULL;
    long len = 0;
    Atom type;
    XEvent e;
    /* UTF8_STRING first; text/plain;charset=utf-8 for the few owners that
     * only offer MIME types */
    Atom tries[2] = { aUtf8, aTextPlainUtf8 };
    for (int i = 0; i < 2; i++) {
        XDeleteProperty(dpy, win, aProp);
        XConvertSelection(dpy, aClipboard, tries[i], aProp, win, t);
        XFlush(dpy);
        if (!waitFor(&e, isSelNotify, NULL, nowMs() + FETCH_TIMEOUT_MS)) {
            if (verbose) fprintf(stderr, "wm2-tappaste: no answer from the clipboard owner 0x%lx\n", owner);
            return NULL;
        }
        if (e.xselection.property == None) continue;	/* refused: not text */
        long r = readProp(&buf, &len, &type);
        if (r < 0) break;
        /* Note: PropertyNotify events of this exchange stay queued (they are
         * dropped by the main loop), so an INCR chunk's notice may be an old
         * one: the property is then simply not there yet. */
        if (type == aIncr) {
            /* large: chunks follow, each announced by a new property value,
             * until an empty one */
            long deadline = nowMs() + INCR_TIMEOUT_MS;
            for (;;) {
                if (!waitFor(&e, isPropNew, NULL, deadline)) { r = -1; break; }
                long before = len;
                r = readProp(&buf, &len, &type);
                if (r == -2) continue;		/* an old notice */
                if (r < 0 || len == before) break;
            }
            if (r < 0) {
                if (verbose) fprintf(stderr, "wm2-tappaste: the large clipboard did not come in time\n");
                free(buf);
                return NULL;
            }
        }
        /* the type the owner wrote: some (xclip -t image/png) answer every
         * target with what they hold */
        int isText = type == aUtf8 || type == aTextPlainUtf8;
        if (type == XA_STRING) {	/* Latin-1: taken only when plain ASCII */
            isText = 1;
            for (long k = 0; k < len; k++) if (buf[k] >= 0x80) isText = 0;
        }
        if (buf && isText && !memchr(buf, '\0', len)) { *outLen = len; return buf; }
        if (verbose) {
            char *tn = type != None ? XGetAtomName(dpy, type) : NULL;
            fprintf(stderr, "wm2-tappaste: the clipboard owner answered with %s\n", tn ? tn : "nothing");
            if (tn) XFree(tn);
        }
        free(buf);
        buf = NULL;
        len = 0;
    }
    if (verbose) fprintf(stderr, "wm2-tappaste: the clipboard holds no text\n");
    free(buf);
    return NULL;
}

/* ---- serving PRIMARY --------------------------------------------------- */

static int ignoreErrors(Display *d, XErrorEvent *e)
{
    (void)d;			/* mostly a requestor that went away: BadWindow */
    if (verbose) fprintf(stderr, "wm2-tappaste: X error %d (request %d)\n",
                         e->error_code, e->request_code);
    return 0;
}

static void endXfer(struct Xfer *x)
{
    XSelectInput(dpy, x->w, NoEventMask);
    free(x->data);
    memset(x, 0, sizeof *x);
}

/* text as Latin-1 for STRING: what does not fit becomes '?' */
static unsigned char *toLatin1(long *outLen)
{
    unsigned char *s = malloc(textLen + 1), *o = s;
    if (!s) return NULL;
    for (long i = 0; i < textLen; ) {
        unsigned c = text[i];
        if (c < 0x80) { *o++ = c; i++; }
        else if ((c & 0xe0) == 0xc0 && i + 1 < textLen) {
            unsigned u = ((c & 0x1f) << 6) | (text[i + 1] & 0x3f);
            *o++ = u < 0x100 ? u : '?';
            i += 2;
        } else {
            *o++ = '?';
            i++;
            while (i < textLen && (text[i] & 0xc0) == 0x80) i++;
        }
    }
    *outLen = o - s;
    return s;
}

static void answer(XSelectionRequestEvent *r)
{
    XSelectionEvent n = { .type = SelectionNotify, .display = dpy, .requestor = r->requestor,
                          .selection = r->selection, .target = r->target,
                          .property = None, .time = r->time };
    Atom prop = r->property != None ? r->property : r->target;	/* ICCCM: obsolete clients */

    if (r->selection == XA_PRIMARY && text
        && (r->time == CurrentTime || r->time >= ownTime)) {
        if (r->target == aTargets) {
            Atom t[] = { aTargets, aTimestamp, aUtf8, aTextPlainUtf8, aText, XA_STRING, aTextPlain };
            XChangeProperty(dpy, r->requestor, prop, XA_ATOM, 32, PropModeReplace,
                            (unsigned char *)t, sizeof t / sizeof t[0]);
            n.property = prop;
        } else if (r->target == aTimestamp) {
            long ts = (long)ownTime;
            XChangeProperty(dpy, r->requestor, prop, XA_INTEGER, 32, PropModeReplace,
                            (unsigned char *)&ts, 1);
            n.property = prop;
        } else if (r->target == aUtf8 || r->target == aText || r->target == aTextPlainUtf8
                   || r->target == XA_STRING || r->target == aTextPlain) {
            int latin1 = r->target == XA_STRING || r->target == aTextPlain;
            Atom type = latin1 ? XA_STRING : r->target == aText ? aUtf8 : r->target;
            long len = textLen;
            unsigned char *data = latin1 ? toLatin1(&len) : NULL;
            unsigned char *src = latin1 ? data : text;
            if (src && len <= maxProp) {
                XChangeProperty(dpy, r->requestor, prop, type, 8, PropModeReplace, src, (int)len);
                n.property = prop;
                free(data);
            } else if (src) {
                /* INCR: announce the size, then a chunk each time the
                 * requestor deletes the property */
                struct Xfer *x = NULL;
                for (int i = 0; i < MAX_XFERS && !x; i++) if (!xfers[i].w) x = &xfers[i];
                if (x) {
                    x->w = r->requestor; x->prop = prop; x->type = type;
                    x->len = len; x->off = 0;
                    if (!latin1) { x->data = malloc(len); if (x->data) memcpy(x->data, text, len); }
                    else { x->data = data; data = NULL; }
                    if (x->data) {
                        XSelectInput(dpy, x->w, PropertyChangeMask);
                        long size = len;
                        XChangeProperty(dpy, x->w, prop, aIncr, 32, PropModeReplace,
                                        (unsigned char *)&size, 1);
                        n.property = prop;
                    } else memset(x, 0, sizeof *x);
                }
                free(data);
            }
        }
        /* MULTIPLE and anything else: refused (property None) */
    }
    if (verbose) {
        char *tn = XGetAtomName(dpy, r->target);
        fprintf(stderr, "wm2-tappaste: request for %s from 0x%lx: %s\n",
                tn ? tn : "?", r->requestor, n.property != None ? "sent" : "refused");
        if (tn) XFree(tn);
    }
    XSendEvent(dpy, r->requestor, False, NoEventMask, (XEvent *)&n);
    XFlush(dpy);
}

static void xferStep(XPropertyEvent *p)
{
    if (p->state != PropertyDelete) return;
    for (int i = 0; i < MAX_XFERS; i++) {
        struct Xfer *x = &xfers[i];
        if (!x->w || x->w != p->window || x->prop != p->atom) continue;
        long n = x->len - x->off;
        if (n > INCR_CHUNK) n = INCR_CHUNK;
        XChangeProperty(dpy, x->w, x->prop, x->type, 8, PropModeReplace, x->data + x->off, (int)n);
        x->off += n;
        if (n == 0) endXfer(x);		/* the empty chunk ends it */
        XFlush(dpy);
        return;
    }
}

/* ---- the middle button ------------------------------------------------- */

static void onMiddle(XIDeviceEvent *ev)
{
    readConfig();
    int pad = isTouchpad(ev->sourceid);
    if (pad && pasteClipboard) {
        long len = 0, t0 = nowMs();
        unsigned char *clip = fetchClipboard(ev->time, &len);
        if (verbose) fprintf(stderr, "wm2-tappaste: the pointer was held for %ld ms\n", nowMs() - t0);
        if (clip) {
            XSetSelectionOwner(dpy, XA_PRIMARY, win, ev->time);
            if (XGetSelectionOwner(dpy, XA_PRIMARY) == win) {
                free(text);
                text = clip;
                textLen = len;
                ownTime = ev->time;
                if (verbose) fprintf(stderr, "wm2-tappaste: PRIMARY = the clipboard (%ld bytes)\n", len);
            } else {
                free(clip);
                if (verbose) fprintf(stderr, "wm2-tappaste: could not take PRIMARY\n");
            }
        }
    } else if (verbose)
        fprintf(stderr, "wm2-tappaste: middle click from device %d: left alone\n", ev->sourceid);
    /* always: the application gets the press (as if no grab had been there) */
    XIAllowEvents(dpy, ev->deviceid, XIReplayDevice, CurrentTime);
    XFlush(dpy);
}

/* ---- main --------------------------------------------------------------- */

static int grabFailed;
static int onGrabError(Display *d, XErrorEvent *e)
{
    (void)d;
    grabFailed = e->error_code == BadAccess ? 1 : 2;
    return 0;
}

static void usage(int status)
{
    fputs("usage: wm2-tappaste [-m mode] [-d devices] [-v]\n"
          "  -m MODE  clipboard: a touchpad middle click pastes the clipboard (Ctrl+C);\n"
          "           primary: the selected text, as usual\n"
          "           (default: ~/.wm2rc tap_paste, else clipboard)\n"
          "  -d LIST  words of the input device names that count as touchpads\n"
          "           (default: devices with tapping, or named touchpad/trackpad)\n"
          "  -v       log every middle click to stderr\n", status ? stderr : stdout);
    exit(status);
}

int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "m:d:vh")) != -1) {
        switch (opt) {
        case 'm':
            if (parseMode(optarg) < 0) {
                fprintf(stderr, "wm2-tappaste: -m needs clipboard or primary\n");
                return 2;
            }
            optMode = optarg;
            break;
        case 'd': optDevices = optarg; break;
        case 'v': verbose = 1; break;
        case 'h': usage(0); break;
        default: usage(2);
        }
    }
    if (optind < argc) usage(2);

    const char *home = getenv("HOME");
    snprintf(rcPath, sizeof rcPath, "%s/.wm2rc", home ? home : ".");
    readConfig();

    dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "wm2-tappaste: cannot open display\n"); return 1; }
    int xi, ev, er, major = 2, minor = 0;
    if (!XQueryExtension(dpy, "XInputExtension", &xi, &ev, &er) ||
        XIQueryVersion(dpy, &major, &minor) != Success) {
        fprintf(stderr, "wm2-tappaste: the X server has no XInput 2\n");
        return 1;
    }
    Window root = DefaultRootWindow(dpy);
    win = XCreateSimpleWindow(dpy, root, -10, -10, 1, 1, 0, 0, 0);
    XSelectInput(dpy, win, PropertyChangeMask);
    XStoreName(dpy, win, "wm2-tappaste");
    aClipboard = XInternAtom(dpy, "CLIPBOARD", False);
    aTargets = XInternAtom(dpy, "TARGETS", False);
    aTimestamp = XInternAtom(dpy, "TIMESTAMP", False);
    aUtf8 = XInternAtom(dpy, "UTF8_STRING", False);
    aText = XInternAtom(dpy, "TEXT", False);
    aTextPlain = XInternAtom(dpy, "text/plain", False);
    aTextPlainUtf8 = XInternAtom(dpy, "text/plain;charset=utf-8", False);
    aIncr = XInternAtom(dpy, "INCR", False);
    aProp = XInternAtom(dpy, "WM2_TAPPASTE", False);
    long maxReq = XExtendedMaxRequestSize(dpy);
    if (!maxReq) maxReq = XMaxRequestSize(dpy);
    maxProp = maxReq * 4 - 1024;
    if (maxProp > 4L << 20) maxProp = 4L << 20;

    /* Synchronous: the pointer stays frozen until onMiddle has put the
     * clipboard into PRIMARY and replays the press.  Grabs are tried from
     * the root window down, so this one comes before the window manager's
     * frame grabs, which still get the replayed press. */
    unsigned char bits[XIMaskLen(XI_LASTEVENT)] = {0};
    XISetMask(bits, XI_ButtonPress);
    XIEventMask mask = { XIAllMasterDevices, sizeof bits, bits };
    XIGrabModifiers any = { XIAnyModifier, 0 };
    XErrorHandler old = XSetErrorHandler(onGrabError);
    int failed = XIGrabButton(dpy, XIAllMasterDevices, 2, root, None, XIGrabModeSync,
                              XIGrabModeAsync, False, &mask, 1, &any);
    XSync(dpy, False);
    XSetErrorHandler(old);
    if (failed > 0 || grabFailed) {
        fprintf(stderr, failed > 0 || grabFailed == 1
                ? "wm2-tappaste: another program already grabs the middle button on the "
                  "root window (wm2-tappaste running twice?)\n"
                : "wm2-tappaste: cannot grab the middle button on the root window\n");
        return 1;
    }
    /* a touchpad plugged in or out: look at the devices again */
    memset(bits, 0, sizeof bits);
    XISetMask(bits, XI_HierarchyChanged);
    mask.deviceid = XIAllDevices;		/* the only way to select it */
    XISelectEvents(dpy, root, &mask, 1);
    XSetErrorHandler(ignoreErrors);
    XFlush(dpy);

    for (;;) {
        XEvent e;
        XNextEvent(dpy, &e);
        switch (e.type) {
        case SelectionRequest:
            answer(&e.xselectionrequest);
            break;
        case SelectionClear:
            if (e.xselectionclear.selection == XA_PRIMARY) {
                if (verbose) fprintf(stderr, "wm2-tappaste: PRIMARY taken by another program\n");
                free(text);
                text = NULL;
                textLen = 0;
            }
            break;
        case PropertyNotify:
            if (e.xproperty.window != win) xferStep(&e.xproperty);
            break;
        case GenericEvent:
            if (e.xcookie.extension != xi || !XGetEventData(dpy, &e.xcookie)) break;
            if (e.xcookie.evtype == XI_ButtonPress)
                onMiddle(e.xcookie.data);
            else if (e.xcookie.evtype == XI_HierarchyChanged)
                nDevCache = 0;
            XFreeEventData(dpy, &e.xcookie);
            break;
        }
    }
}
