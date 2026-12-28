/* The users on the printer's touchscreen: a switch for each one that is ticked, and next to it whether he is connected. */
#define _GNU_SOURCE
#include "screen.h"
#include "happypage.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOST 64

/* The threads made meanwhile leave the signals to the daemon's own thread */
static void quiet(int on, sigset_t *old)
{
	sigset_t s;
	if (!on) { pthread_sigmask(SIG_SETMASK, old, NULL); return; }
	sigemptyset(&s);
	sigaddset(&s, SIGTERM);
	sigaddset(&s, SIGINT);
	pthread_sigmask(SIG_BLOCK, &s, old);
}

static void item_of(int id, char out[12]) { snprintf(out, 12, "u%d", id); }

/* ------------------------------------------------------------ what is on the page */

static Json *parts(void)
{
	app_user u[MOST];
	int n = app_users(u, MOST);
	Json *a = jarr();
	for (int i = 0; i < n; i++) {
		char item[12];
		item_of(u[i].id, item);
		Json *p = hp_part(item, "switch", u[i].name, NULL, NULL);
		jset(p, "status", jbool(1));
		jpush(a, p);
	}
	return a;
}

static Json *values(void)
{
	app_user u[MOST];
	int n = app_users(u, MOST);
	Json *r = jobj();
	for (int i = 0; i < n; i++) {
		char item[12];
		item_of(u[i].id, item);
		jset(r, item, jbool(u[i].on));
	}
	return r;
}

static Json *status(void)
{
	app_user u[MOST];
	int n = app_users(u, MOST);
	Json *r = jobj();
	for (int i = 0; i < n; i++) {
		char item[12], t[60];
		const char *colour = "dim";
		if (!u[i].on) { snprintf(t, sizeof t, "Disabled"); colour = "warning"; }
		else if (u[i].live) { snprintf(t, sizeof t, "Connected"); colour = "success"; }
		else if (u[i].ago < 0) snprintf(t, sizeof t, "Offline, never seen");
		else if (u[i].ago < 60) snprintf(t, sizeof t, "Offline, seen a moment ago");
		else if (u[i].ago < 3600) snprintf(t, sizeof t, "Offline, seen %ld min ago", u[i].ago / 60);
		else if (u[i].ago < 86400) snprintf(t, sizeof t, "Offline, seen %ld h ago", u[i].ago / 3600);
		else snprintf(t, sizeof t, "Offline, seen %ld days ago", u[i].ago / 86400);
		Json *s = jobj();
		jset(s, "text", jstr(t));
		jset(s, "colour", jstr(colour));
		item_of(u[i].id, item);
		jset(r, item, s);
	}
	return r;
}

static Json *hidden(void) { return jarr(); }

static void line(char *t, size_t sz, const char **colour)
{
	app_user u[MOST];
	char why[200];
	int up = app_vpn(why, sizeof why), n = app_users(u, MOST), live = 0;
	for (int i = 0; i < n; i++) live += u[i].live;
	*colour = "warning";
	if (up == 0) snprintf(t, sz, "The VPN is switched off in the page of OC WireGuard");
	else if (up < 0) { snprintf(t, sz, "VPN error: %s", why); *colour = "danger"; }
	else if (!n) snprintf(t, sz, "No users yet: add them in the page of OC WireGuard");
	else { snprintf(t, sz, "Connected now: %d of %d", live, n); *colour = live ? "success" : "dim"; }
}

static int tap(const char *id, int on, char *err, size_t esz)
{
	return app_user_set(atoi(id + 1), on, err, esz);
}

/* ------------------------------------------------------------ for the daemon */

void screen_start(const char *data, const char *version)
{
	static const HpConf page = { .parts = parts, .values = values, .hidden = hidden, .status = status, .line = line, .tap = tap };
	const char *root = getenv("OC_DIR");
	HsConf c = { .page = "oc-wireguard", .key = "oc-wireguard-screen", .agent = "oc_wireguard", .version = version, .data = data,
		     .root = root && *root ? root : "/usr/data/opencreator", .moonraker = app_moonraker, .log = app_log };
	sigset_t old;
	quiet(1, &old);
	hp_start(&c, &page);
	quiet(0, &old);
}

static char *text_of(Json *j)
{
	size_t n;
	char *t = json_dump(j, -1, 0, &n);
	json_free(j);
	return t;
}

char *screen_get(void)
{
	sigset_t old;
	quiet(1, &old);
	Json *j = hp_shown();
	quiet(0, &old);
	return text_of(j);
}

char *screen_post(const char *body, size_t n, int *status_code)
{
	char err[200] = "bad json";
	sigset_t old;
	Json *data = json_parse(body, n, NULL, 0);
	quiet(1, &old);
	Json *r = data && data->t == J_OBJ ? hp_set(data, err, sizeof err) : NULL;
	quiet(0, &old);
	json_free(data);
	*status_code = r ? 200 : 400;
	if (!r) {
		r = jobj();
		jset(r, "error", jstr(err));
	}
	return text_of(r);
}

static void choose(Json *items)
{
	char err[200];
	sigset_t old;
	Json *data = jobj();
	jset(data, "items", items);
	quiet(1, &old);
	json_free(hs_set(data, err, sizeof err));
	quiet(0, &old);
	json_free(data);
}

static void change(int id, int add)
{
	char item[12];
	Json *now = hs_shown(), *next = jarr();
	const Json *had = jget(now, "items");
	int there = 0;
	item_of(id, item);
	for (size_t k = 0; k < had->len; k++) {
		if (!strcmp(had->items[k]->s, item)) there = 1;
		else jpush(next, jstr(had->items[k]->s));
	}
	if (add) jpush(next, jstr(item));
	if (add ? !there && (jget(now, "on")->b || had->len) && had->len < HS_MOST : there) choose(next);
	else json_free(next);
	json_free(now);
	hs_edited();
}

void screen_added(int id) { change(id, 1); }
void screen_gone(int id) { change(id, 0); }
