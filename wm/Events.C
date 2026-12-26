#include <sys/wait.h>

#include "Manager.h"
#include <X11/extensions/Xrandr.h>
#include "Client.h"


int WindowManager::loop()
{
    XEvent ev;
    m_looping = True;

    while (m_looping) {

	nextEvent(&ev);
	m_currentTime = CurrentTime;

	// The root menu's input method connection watches its server's
	// window; only XFilterEvent tells Xlib it was destroyed (an ibus
	// restart), and without that the next menu waits for ever on the
	// old server with the pointer and keyboard grabbed.
	if (ev.type == DestroyNotify) XFilterEvent(&ev, None);

	switch (ev.type) {

	case ButtonPress:
	    eventButton(&ev.xbutton);
	    break;

	case ButtonRelease:
	    break;

	case MapRequest:
	    eventMapRequest(&ev.xmaprequest);
	    break;

	case ConfigureRequest:
	    eventConfigureRequest(&ev.xconfigurerequest);
	    break;

	case UnmapNotify:
	    eventUnmap(&ev.xunmap);
	    break;

	case CreateNotify:
	    eventCreate(&ev.xcreatewindow);
	    break;

	case DestroyNotify:
	    eventDestroy(&ev.xdestroywindow);
	    break;

	case ClientMessage:
	    eventClient(&ev.xclient);
	    break;

	case ColormapNotify:
	    eventColormap(&ev.xcolormap);
	    break;
	    
	case PropertyNotify:
	    eventProperty(&ev.xproperty);
	    break;
	    
	case SelectionClear:
	    fprintf(stderr, "wm2tj: SelectionClear (this should not happen)\n");
	    break;

	case SelectionNotify:
	    fprintf(stderr, "wm2tj: SelectionNotify (this should not happen)\n");
	    break;

	case SelectionRequest:
	    fprintf(stderr, "wm2tj: SelectionRequest (this should not happen)\n");
	    break;

	case EnterNotify:
	case LeaveNotify:
	    eventEnter(&ev.xcrossing);
	    break;

	case ReparentNotify:
	    eventReparent(&ev.xreparent);
	    break;

	case FocusIn:
	    eventFocusIn(&ev.xfocus);
	    break;

	case Expose:		// might be wm tab
	    eventExposure(&ev.xexpose);
	    break;

	case MotionNotify:
	    if (CONFIG_AUTO_RAISE && m_focusChanging) {
		if (!m_focusPointerMoved) m_focusPointerMoved = True;
		else m_focusPointerNowStill = False;
	    }
	    break;

	case FocusOut:
	case ConfigureNotify:
	case MapNotify:
	case MappingNotify:
	    break;

	default:
//	    if (ev.type == m_shapeEvent) eventShapeNotify((XShapeEvent *)&ev);
	    if (m_rrEvent >= 0 && ev.type == m_rrEvent + RRScreenChangeNotify) {
		XRRUpdateConfiguration(&ev);
		updateMonitors();
	    } else if (ev.type == m_shapeEvent) {
		fprintf(stderr, "wm2tj: shaped windows are not supported\n");
	    } else {
		fprintf(stderr, "wm2tj: unsupported event type %d\n", ev.type);
	    }
	    break;
	}

	// wm2 is exec'd by wm2-session, so it inherits the script's
	// background jobs (panel, applets) as children: reap them here.
	// (No SIGCHLD handler: an EINTR in nextEvent()'s select is fatal.)
	while (waitpid(-1, 0, WNOHANG) > 0) ;

	// keep panel tasklist/pager in sync
	switch (ev.type) {
	case MapRequest: case UnmapNotify: case DestroyNotify:
	case ClientMessage: case ButtonRelease: case ReparentNotify:
	    updateDynamicDesktops();
	    updateClientList();
	    break;
	case PropertyNotify:
	    if (ev.xproperty.atom == Atoms::net_wm_strut ||
		ev.xproperty.atom == Atoms::net_wm_strut_partial)
		recomputeStruts();
	    break;
	case ConfigureNotify:	// a dock moved or changed size
	case MapNotify:
	    if (ev.type == ConfigureNotify && ev.xconfigure.window == m_root) {
		// also sent for a monitor change without a new mode (xrandr
		// --setmonitor), which brings no RRScreenChangeNotify
		XRRUpdateConfiguration(&ev);
		updateMonitors();
	    } else if (isDock(ev.type == MapNotify ? ev.xmap.window : ev.xconfigure.window))
		recomputeStruts();
	    break;
	}
    }
    
    release();
    return m_returnCode;
}


void WindowManager::nextEvent(XEvent *e)
{
    int fd;
    fd_set rfds;
    struct timeval t;
    int r;

    if (!m_signalled) {

    waiting:

	// XPending, not QLength: it writes out our requests and then looks in
	// xcb's own queue too.  Writing can read as well, so an event arriving
	// at that very moment ends up there, where select() can't see it: with
	// the old "select, XFlush, select" order we slept on it until something
	// else happened, and if it was the click caught by the sync grab on a
	// client window the pointer stayed frozen (cursor moving, clicks dead).
	// So nothing may be written between this and the blocking select.
	if (XPending(m_display) > 0) {
	    XNextEvent(m_display, e);
	    return;
	}

	fd = ConnectionNumber(m_display);
	memset((void *)&rfds, 0, sizeof(fd_set)); // SGI's FD_ZERO is fucked
	FD_SET(fd, &rfds);

#ifdef hpux
#define select(a,b,c,d,e) select((a),(int *)(b),(c),(d),(e))
#endif

	t.tv_sec = 0; t.tv_usec = 20000;

	if ((r = select(fd + 1, &rfds, NULL, NULL,
			(m_focusChanging) ? &t :
			(struct timeval *)NULL)) == 1) {
	    XNextEvent(m_display, e);
	    return;
	}

	if (CONFIG_AUTO_RAISE && m_focusChanging) { // timeout on select
	    checkDelaysForFocus();
	}

	if (r == 0) goto waiting;

	if (errno != EINTR || !m_signalled) {
	    perror("wm2tj: select failed");
	    m_looping = False;
	}
    }

    fprintf(stderr, "wm2tj: signal caught, exiting\n");
    m_looping = False;
    m_returnCode = 0;
}


void WindowManager::checkDelaysForFocus()
{
    if (!CONFIG_AUTO_RAISE) return;

    Time t = timestamp(True);

    if (m_focusPointerMoved) {	// only raise when pointer stops

	if (t < m_focusTimestamp ||
	    t - m_focusTimestamp > (Time)CONFIG_POINTER_STOPPED_DELAY) {

	    if (m_focusPointerNowStill) {
		m_focusCandidate->focusIfAppropriate(True);
//		if (m_focusCandidate->isNormal()) m_focusCandidate->mapRaised();
//		stopConsideringFocus();

	    } else m_focusPointerNowStill = True; // until proven false
	}
    } else {

	if (t < m_focusTimestamp ||
	    t - m_focusTimestamp > (Time)CONFIG_AUTO_RAISE_DELAY) {

	    m_focusCandidate->focusIfAppropriate(True);

//	    if (m_focusCandidate->isNormal()) m_focusCandidate->mapRaised();
//	    stopConsideringFocus();
	}
    }
}


void WindowManager::considerFocusChange(Client *c, Window w, Time timestamp)
{
    if (!CONFIG_AUTO_RAISE) return;

    if (m_focusChanging) {
	stopConsideringFocus();
    }

    m_focusChanging = True;
    m_focusTimestamp = timestamp;
    m_focusCandidate = c;
    m_focusCandidateWindow = w;

    // we need to wait until at least one pointer-motion event has
    // come in before we can start to wonder if the pointer's
    // stopped moving -- otherwise we'll be caught out by all the
    // windows for which we don't get motion events at all

    m_focusPointerMoved = False;
    m_focusPointerNowStill = False;
    m_focusCandidate->selectOnMotion(m_focusCandidateWindow, True);
}


void WindowManager::stopConsideringFocus()
{
    if (!CONFIG_AUTO_RAISE) return;

    m_focusChanging = False;
    if (m_focusChanging && m_focusCandidateWindow) {
	m_focusCandidate->selectOnMotion(m_focusCandidateWindow, False);
    }
}


void Client::focusIfAppropriate(Boolean ifActive)
{
    if (!CONFIG_AUTO_RAISE) return;
    if (!m_managed || !isNormal()) return;
    if (!ifActive && isActive()) return;
    
    Window rw, cw;
    int rx, ry, cx, cy;
    unsigned int k;

    XQueryPointer(display(), root(), &rw, &cw, &rx, &ry, &cx, &cy, &k);

    if (hasWindow(cw)) {
	activate();
	mapRaised();
	m_windowManager->stopConsideringFocus();
    }
}


void WindowManager::eventConfigureRequest(XConfigureRequestEvent *e)
{
    XWindowChanges wc;
    Client *c = windowToClient(e->window);

    e->value_mask &= ~CWSibling;
    if (c) c->eventConfigureRequest(e);
    else {

	wc.x = e->x;
	wc.y = e->y;
	wc.width  = e->width;
	wc.height = e->height;
	wc.border_width = 0;
	wc.sibling = None;
	wc.stack_mode = Above;
	e->value_mask &= ~CWStackMode;
	e->value_mask |= CWBorderWidth;

	XConfigureWindow(display(), e->window, e->value_mask, &wc);
    }
}


void Client::eventConfigureRequest(XConfigureRequestEvent *e)
{
    XWindowChanges wc;
    Boolean raise = False;

    e->value_mask &= ~CWSibling;

    gravitate(True);

    if (e->value_mask & CWX)      m_x = e->x;
    if (e->value_mask & CWY)      m_y = e->y;
    if (e->value_mask & CWWidth)  m_w = e->width;
    if (e->value_mask & CWHeight) m_h = e->height;
    if (e->value_mask & CWBorderWidth) m_bw = e->border_width;

    gravitate(False);

    // apps restoring a saved position may ask for y under the panel
    if (m_managed && m_y < minY()) {
	m_y = minY();
	e->value_mask |= CWY;
    }

    if (e->value_mask & CWStackMode) {
	if (e->detail == Above) raise = True;
	e->value_mask &= ~CWStackMode;
    }

    if (parent() != root() && m_window == e->window) {
	m_border->configure(m_x, m_y, m_w, m_h, e->value_mask, e->detail);
	sendConfigureNotify();
    }

    if (m_managed) {
	wc.x = m_border->xIndent();
	wc.y = m_border->yIndent();
    } else {
	wc.x = e->x;
	wc.y = e->y;
    }

    wc.width = e->width;
    wc.height = e->height;
    wc.border_width = 0;
    wc.sibling = None;
    wc.stack_mode = Above;
    e->value_mask &= ~CWStackMode;
    e->value_mask |= CWBorderWidth;

    XConfigureWindow(display(), e->window, e->value_mask, &wc);

    // if parent==root, it's not managed yet -- & it'll be raised when it is
    if (raise && parent() != root()) {

	if (CONFIG_AUTO_RAISE) {

	    m_windowManager->stopConsideringFocus();

	    if (!m_stubborn) { // outstubborn stubborn windows
		Time popTime = windowManager()->timestamp(True);

		if (m_lastPopTime > 0L &&
		    popTime > m_lastPopTime &&
		    popTime - m_lastPopTime < 2000) { // 2 pops in 2 seconds
		    m_stubborn = True;
		    m_lastPopTime = 0L;

		    fprintf(stderr, "wm2tj: client \"%s\" declared stubborn\n",
			    label());

		} else {
		    m_lastPopTime = popTime;
		}

		mapRaised();
	    }
	} else {
	    mapRaised();
	    if (CONFIG_CLICK_TO_FOCUS) activate();
	}
    }
}


void WindowManager::eventMapRequest(XMapRequestEvent *e)
{
    // a tray icon on the root: leave it unmapped for the tray to dock
    if (e->parent == root() && isTrayIcon(e->window)) {
	Client *t = windowToClient(e->window);
	if (!t || t->parent() == root()) {
	    dropPlaceholder(e->window);
	    return;
	}
    }

    Boolean isDock;
    if (isUnmanagedType(e->window, &isDock)) {
	Client *u = windowToClient(e->window);
	if (!u || u->parent() == root()) {
	    mapUnmanaged(e->window, isDock);
	    return;
	}
    }

    Client *c = windowToClient(e->window);

    // some stuff for multi-screen fuckups here, omitted

    if (c) c->eventMapRequest(e);
    else {
	fprintf(stderr, "wm2tj: bad map request for window %lx\n", e->window);
    }
}


void Client::eventMapRequest(XMapRequestEvent *)
{
    switch(m_state) {

    case WithdrawnState:
	if (parent() == root()) {
	    manage(False);
	    return;
	}

	m_border->reparent();

	if (CONFIG_AUTO_RAISE) m_windowManager->stopConsideringFocus();
	XAddToSaveSet(display(), m_window);
	XMapWindow(display(), m_window);
	// Normal before mapRaised(): it maps no frame for a withdrawn
	// client, which would leave the window mapped but never shown.
	setState(NormalState);
	// A withdrawn client re-mapping should land on the current desktop,
	// not stay stranded on whatever desktop it was hidden on.
	m_desktop = m_windowManager->currentDesktop();
	m_offDesktop = False;
	mapRaised();
	if (CONFIG_CLICK_TO_FOCUS) activate();
	break;

    case NormalState:
	// An off-desktop client mapping itself (e.g. via DBus/urgency)
	// pulls itself onto the current desktop instead of appearing as
	// a frame-only ghost on its old one.
	if (m_offDesktop) {
	    m_desktop = m_windowManager->currentDesktop();
	    m_offDesktop = False;
	}
	XMapWindow(display(), m_window);
	mapRaised();
	if (CONFIG_CLICK_TO_FOCUS) activate();
	break;

    case IconicState:
	if (CONFIG_AUTO_RAISE) m_windowManager->stopConsideringFocus();
	unhide(True);
	break;
    }
}


void WindowManager::eventUnmap(XUnmapEvent *e)
{
    Client *c = windowToClient(e->window);
    if (c) c->eventUnmap(e);
}


void Client::eventUnmap(XUnmapEvent *e)
{
    // Only the client window's own unmap means anything.  windowToClient
    // also matches our frame windows, and the frame's UnmapNotify (from
    // withdraw() or hideForDesktop()) can arrive after the client has
    // mapped again: taken for a client unmap, it would withdraw() the
    // mapped window -- reparented to root, unframed, on every desktop.
    if (e->window != m_window) return;

    if (!e->send_event && m_ignoreUnmaps > 0) {
	--m_ignoreUnmaps;
	return;
    }

    switch (m_state) {

    case IconicState:
	if (e->send_event) {
	    unhide(False);
	    withdraw();
	}
	break;

    case NormalState:
	if (m_offDesktop) {
	    // wm2's own unmap for desktop switching; ignore the notify.
	    break;
	}
	if (isActive()) m_windowManager->clearFocus();
	if (!m_reparenting) withdraw();
	break;
    }

    m_reparenting = False;
    m_stubborn = False;
}


void WindowManager::eventCreate(XCreateWindowEvent *e)
{
    if (e->override_redirect) return;
    // By the time we get round to this event the window may already have
    // been reparented elsewhere -- typically a tray icon that the panel
    // embedded straight after its creation.  Framing it then would steal
    // it from the tray, so only adopt windows still sitting on the root.
    if (!windowToClient(e->window) && !isRootChild(e->window)) return;
    (void)windowToClient(e->window, True);
}


void WindowManager::eventDestroy(XDestroyWindowEvent *e)
{
    forgetDock(e->window);
    Client *c = windowToClient(e->window);

    if (c) {

	if (CONFIG_AUTO_RAISE && m_focusChanging && c == m_focusCandidate) {
	    m_focusChanging = False;
	}

	for (int i = m_clients.count()-1; i >= 0; --i) {
	    if (m_clients.item(i) == c) {
		m_clients.remove(i);
		break;
	    }
	}

	c->release();

	ignoreBadWindowErrors = True;
	XSync(display(), False);
	ignoreBadWindowErrors = False;
    }
}


void WindowManager::eventClient(XClientMessageEvent *e)
{
    Client *c = windowToClient(e->window);

    if (e->message_type == Atoms::wm_changeState) {
	if (c && e->format == 32 && e->data.l[0] == IconicState && c != 0) {
	    if (c->isNormal()) c->hide();
	    return;
	}
    }

    if (e->message_type == Atoms::net_wm_state) {
	if (c && c->window() == e->window && c->isManaged() && e->format == 32)
	    c->eventNetWmState(e);
	return;
    }

    if (e->message_type == Atoms::net_active_window) {
	if (c && c->window() == e->window && c->isManaged()) {
	    if (!c->isSticky() && c->desktop() != m_currentDesktop)
		switchToDesktop(c->desktop());
	    if (c->isHidden()) c->unhide(True);
	    c->mapRaised();
	    c->activate();
	}
	return;
    }

    if (e->message_type == Atoms::net_current_desktop) {
	if (e->format == 32) {
	    switchToDesktop((int)e->data.l[0]);
	}
	return;
    }

    if (e->message_type == Atoms::net_wm_desktop) {
	if (c && e->format == 32) {
	    int d = (int)e->data.l[0];
	    if (d < 0 || (unsigned long)e->data.l[0] == 0xFFFFFFFFUL) {
		// EWMH all-desktops / sticky. Keep the window visible on every
		// desktop instead of clamping it onto desktop 0.
		c->setSticky(True);
		if (c->isNormal() && c->isOffDesktop()) {
		    c->unhideForDesktop();
		    c->mapRaised();	// brought here on purpose: show it on top
		}
	    } else {
		if (d >= m_numDesktops) d = m_numDesktops - 1;
		c->setSticky(False);
		c->setDesktop(d);
		if (c->isNormal()) {
		    if (d == m_currentDesktop && c->isOffDesktop()) {
			c->unhideForDesktop();
			c->mapRaised();
		    } else if (d != m_currentDesktop && !c->isOffDesktop()) {
			c->hideForDesktop();
		    }
		}
	    }
	}
	return;
    }

    fprintf(stderr, "wm2tj: unexpected XClientMessageEvent, type 0x%lx, "
	    "window 0x%lx\n", e->message_type, e->window);
}


void WindowManager::eventColormap(XColormapEvent *e)
{
    Client *c = windowToClient(e->window);
    int i;

    if (e->c_new) {  // this field is called "new" in the old C++-unaware Xlib

	if (c) c->eventColormap(e);
	else {
	    for (i = 0; i < m_clients.count(); ++i) {
		m_clients.item(i)->eventColormap(e);
	    }
	}
    }
}


void Client::eventColormap(XColormapEvent *e)
{
    if (e->window == m_window || e->window == parent()) {

	m_colormap = e->colormap;
	if (isActive()) installColormap();

    } else {

	for (int i = 0; i < m_colormapWinCount; ++i) {
	    if (m_colormapWindows[i] == e->window) {
		m_windowColormaps[i] = e->colormap;
		if (isActive()) installColormap();
		return;
	    }
	}
    }
}


void WindowManager::eventProperty(XPropertyEvent *e)
{
    Client *c = windowToClient(e->window);
    if (c) c->eventProperty(e);
}


void Client::eventProperty(XPropertyEvent *e)
{
    Atom a = e->atom;
    Boolean shouldDelete = (e->state == PropertyDelete);

    switch (a) {

    case XA_WM_ICON_NAME:
	if (m_iconName) XFree((char *)m_iconName);
	m_iconName = shouldDelete ? 0 : getProperty(a);
	if (setLabel()) rename();
	return;

    case XA_WM_NAME:
	if (m_name) XFree((char *)m_name);
	m_name = shouldDelete ? 0 : getProperty(a);
	if (setLabel()) rename();
	return;
    }

    if (a == XInternAtom(display(), "_NET_WM_NAME", False)) {
	if (m_name) XFree((char *)m_name);
	m_name = getProperty(XA_WM_NAME);
	if (setLabel()) rename();
	return;
    }
    if (a == XInternAtom(display(), "_NET_WM_ICON_NAME", False)) {
	if (m_iconName) XFree((char *)m_iconName);
	m_iconName = getProperty(XA_WM_ICON_NAME);
	if (setLabel()) rename();
	return;
    }

    switch (a) {

    case XA_WM_TRANSIENT_FOR:
	getTransient();
	return;
    }

    if (a == Atoms::wm_colormaps) {
	getColormaps();
	if (isActive()) installColormap();
    }
}


void WindowManager::eventReparent(XReparentEvent *e)
{
    if (e->override_redirect) return;
    // a window moved into someone else's window (a tray embedding an
    // icon) is not ours; adopt it only if it comes back to the root
    if (!windowToClient(e->window) &&
	(e->parent != m_root || !isRootChild(e->window))) return;
    (void)windowToClient(e->window, True); // create if absent

    // odd screen complications, omitted
}


void WindowManager::eventEnter(XCrossingEvent *e)
{
    if (e->type != EnterNotify) return;

    while (XCheckMaskEvent(m_display, EnterWindowMask, (XEvent *)e));
    m_currentTime = e->time;	// not CurrentTime

    Client *c = windowToClient(e->window);
    if (c) c->eventEnter(e);
}


void Client::eventEnter(XCrossingEvent *e)
{
    // first, big checks so as not to allow focus to change "through"
    // the hole in the tab

    if (!isActive() && activeClient() && activeClient()->isNormal() &&
	!activeClient()->isTransient()) {

	int x, y;
	Window c;

	XTranslateCoordinates
	    (display(), activeClient()->parent(), e->window, 0, 0, &x, &y, &c);

	if (activeClient()->coordsInHole(e->x - x, e->y - y)) return;
    }

    if (e->type == EnterNotify) {
	if (!isActive() && !CONFIG_CLICK_TO_FOCUS) {
	    activate();
	    if (CONFIG_AUTO_RAISE) {
		windowManager()->considerFocusChange(this, m_window, e->time);
	    } else if (CONFIG_RAISE_ON_FOCUS) {
		mapRaised();
	    }
	}
    }
}


Boolean Client::coordsInHole(int x, int y)	// relative to parent
{
    return m_border->coordsInHole(x, y);
}


Boolean Border::coordsInHole(int x, int y)	// this is all a bit of a hack
{
    return (x > 1 && x < m_tabWidth-1 &&
	    y > 1 && y < m_tabWidth-1);
}


void WindowManager::eventFocusIn(XFocusInEvent *e)
{
    // An unmanaged window that took the focus itself (the panel's Whisker
    // Menu) drops it to PointerRoot when it closes, while we still think
    // the old client is active.  Keys then reach the app only through
    // pointer-root focus and GTK stops feeding them to the input method
    // (fcitx5), so hand the focus back to the active client.
    if (e->window == root()) {
	if (e->mode == NotifyNormal &&
	    (e->detail == NotifyPointerRoot || e->detail == NotifyDetailNone)) {
	    Client *c = activeClient();
	    if (c && c->isNormal() && !c->isOffDesktop()) c->refocus();
	}
	return;
    }

    if (e->detail != NotifyNonlinearVirtual) return;
    Client *c = windowToClient(e->window);

    if (c) c->eventFocusIn(e);
}


void Client::eventFocusIn(XFocusInEvent *e)
{
    if (m_window == e->window && !isActive()) {
	activate();
	mapRaised();
    }
}


void WindowManager::eventExposure(XExposeEvent *e)
{
    if (e->count != 0) return;
    Client *c = windowToClient(e->window);
    if (c) c->eventExposure(e);
}


void Client::eventExposure(XExposeEvent *e)
{
    if (m_border->hasWindow(e->window)) {
	m_border->expose(e);
    }
}


