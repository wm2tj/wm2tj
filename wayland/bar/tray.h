/*
 * The system tray of wm2tj-bar-wl: StatusNotifierItem over D-Bus.
 * Everything is asynchronous; a program that does not answer holds nothing up.
 */
#ifndef TRAY_H
#define TRAY_H

#include <cairo.h>
#include <stdint.h>

typedef struct TrayNode {	/* a row of an icon's menu (com.canonical.dbusmenu) */
    int id;
    char *label;
    int separator, enabled, submenu;
    int toggle;			/* 0: no mark, 1: one that is off, 2: one that is on */
    struct TrayNode *kids;
    int nKids;
} TrayNode;

/* changed(): icons came, went or look different. menuReady(): the menu asked
   for with trayAskMenu() is there (trayMenu()), to open for icon i. */
int  trayStart(void (*changed)(void), void (*menuReady)(int i));
void trayStop(void);
int  trayFd(void);		/* -1: no tray */
int  trayEvents(void);		/* for poll() */
int  trayTimeout(void);		/* ms, -1: none */
void trayDispatch(void);

int  trayCount(void);
unsigned traySerial(int i);	/* stays with the icon while others come and go */
int  trayBySerial(unsigned serial);	/* -1: gone */
const char *trayId(int i);	/* what tray_hide names */
const char *trayTip(int i);
int  trayShown(int i);		/* not "Passive" */
/* a square image, size x size pixels; symbolic icons in the colour rgb */
cairo_surface_t *trayImage(int i, int size, const double *rgb);

/* x, y: where on the screen; token: xdg-activation, or 0 */
void trayActivate(int i, int x, int y, const char *token);
void traySecondary(int i, int x, int y);
void trayScroll(int i, int delta);
void trayAskMenu(int i, int x, int y);

const TrayNode *trayMenu(void);
const TrayNode *trayNode(int id);
void trayLoadNode(int id);	/* a submenu its program fills when it is opened */
void trayClicked(int id);

#endif
