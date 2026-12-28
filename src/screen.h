/* The page of the users on the printer's touchscreen: between the daemon (ocwg.c) and happypage.c. */
#ifndef OCWG_SCREEN_H
#define OCWG_SCREEN_H
#include <stddef.h>

/* ---- in ocwg.c; each of them waits until the daemon has finished what it is doing */
typedef struct {
	int  id;
	char name[33];
	int  on;        /* may connect */
	int  live;      /* connected now */
	long ago;       /* seconds since the last contact, -1: never */
} app_user;
int  app_users(app_user *u, int max);
int  app_vpn(char *why, size_t n);                       /* 1 up, 0 switched off, -1 broken: why */
int  app_user_set(int id, int on, char *err, size_t n);  /* 0, or -1 and why */
int  app_moonraker(char *url, size_t n);                 /* the one in use: 0, or -1 */
void app_log(const char *text);

/* ---- in screen.c, for the thread of the daemon. The texts are JSON, to be freed */
void  screen_start(const char *data, const char *version);
char *screen_get(void);
char *screen_post(const char *body, size_t n, int *status);
void  screen_added(int id);     /* a new user is ticked too, once the page has been used */
void  screen_gone(int id);
#endif
