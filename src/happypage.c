#define _GNU_SOURCE
#include "happypage.h"
#include "util.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SAID 12.0       /* s that a result stays */

static HpConf P;
static pthread_mutex_t M = PTHREAD_MUTEX_INITIALIZER;   /* guards what follows */
static char busy[100], said[260], what_of[100];
static const char *said_colour = "dim";
static double said_at = -99;
static HpWork job;

static double mono(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

Json *hp_part(const char *id, const char *kind, const char *text, const char *colour, const char *confirm)
{
    Json *j = jobj();
    jset(j, "id", jstr(id));
    jset(j, "kind", jstr(kind));
    jset(j, "text", jstr(text));
    if (colour) jset(j, "colour", jstr(colour));
    if (confirm) jset(j, "confirm", jstr(confirm));
    return j;
}

static const Json *find(const Json *parts, const char *id)
{
    size_t k;
    for (k = 0; k < parts->len; k++) if (!strcmp(jstr_or(parts->items[k], "id", ""), id)) return parts->items[k];
    return NULL;
}

static int valid(const char *id)
{
    Json *parts = P.parts();
    int ok = find(parts, id) != NULL;
    json_free(parts);
    return ok;
}

static int ticked(const Json *items, const char *id)
{
    size_t k;
    for (k = 0; k < items->len; k++) if (!strcmp(items->items[k]->s, id)) return 1;
    return 0;
}

static Json *answer(const char *method, const Json *asked, char *err, size_t esz)
{
    Json *parts = P.parts(), *items = hs_items(), *r, *l, *list;
    char text[260] = "", label[40];
    const char *colour = "dim";
    size_t k;
    int kept = 0;
    if (!strcmp(method, "tap")) {
        const char *id = jstr_or(asked, "id", "");
        const Json *part = ticked(items, id) ? find(parts, id) : NULL, *v = jget(asked, "value");
        const char *kind = part ? jstr_or(part, "kind", "") : "";
        int is_switch = !strcmp(kind, "switch"), bad = 1;
        if (!part || !strcmp(kind, "bar")) snprintf(err, esz, "Not one of the ticked ones");
        else if (is_switch && (!v || v->t != J_BOOL)) snprintf(err, esz, "On or off?");
        else {
            LOGI("touchscreen: %s%s", id, !is_switch ? "" : v->b ? " on" : " off");
            pthread_mutex_lock(&M);
            said_at = -99;
            pthread_mutex_unlock(&M);
            bad = P.tap(id, is_switch && v->b, err, esz);
        }
        if (bad) { json_free(parts); json_free(items); return NULL; }
    } else if (strcmp(method, "state") && strcmp(method, "buttons")) {
        snprintf(err, esz, "Unknown request");
        json_free(parts);
        json_free(items);
        return NULL;
    }
    pthread_mutex_lock(&M);
    if (busy[0]) { snprintf(text, sizeof(text), "%s", busy); colour = "accent"; kept = 1; }
    else if (mono() - said_at < SAID) { snprintf(text, sizeof(text), "%s", said); colour = said_colour; kept = 1; }
    pthread_mutex_unlock(&M);
    if (!kept) P.line(text, sizeof(text), &colour);
    hs_label(label, sizeof(label));
    r = jobj();
    l = jobj();
    jset(l, "text", jstr(text));
    jset(l, "colour", jstr(colour));
    jset(r, "rev", jstr(label));
    jset(r, "line", l);
    jset(r, "values", P.values());
    jset(r, "hidden", P.hidden());
    if (P.status) jset(r, "status", P.status());
    if (!strcmp(method, "buttons")) {
        list = jarr();
        for (k = 0; k < parts->len; k++)
            if (ticked(items, jstr_or(parts->items[k], "id", ""))) jpush(list, json_dup(parts->items[k]));
        jset(r, "items", list);
    }
    json_free(parts);
    json_free(items);
    return r;
}

static void *work_thread(void *arg)
{
    char text[260] = "", what[100];
    const char *colour = "dim";
    HpWork w;
    (void)arg;
    pthread_mutex_lock(&M);
    w = job;
    snprintf(what, sizeof(what), "%s", what_of);
    pthread_mutex_unlock(&M);
    w(what, text, sizeof(text), &colour);
    pthread_mutex_lock(&M);
    snprintf(said, sizeof(said), "%s", text);
    said_colour = colour;
    said_at = text[0] ? mono() : -99;
    busy[0] = '\0';
    pthread_mutex_unlock(&M);
    return NULL;
}

void hp_later(const char *text, HpWork work, const char *what, size_t stack)
{
    pthread_t t;
    pthread_attr_t at;
    pthread_mutex_lock(&M);
    if (!busy[0]) {
        snprintf(busy, sizeof(busy), "%s", text);
        snprintf(what_of, sizeof(what_of), "%s", what ? what : "");
        job = work;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, stack);
        if (pthread_create(&t, &at, work_thread, NULL) != 0) busy[0] = '\0';
        pthread_attr_destroy(&at);
    }
    pthread_mutex_unlock(&M);
}

static Json *for_web(Json *choice)
{
    Json *parts = P.parts(), *list = jarr();
    size_t k;
    for (k = 0; k < parts->len; k++) {
        Json *p = jobj();
        jset(p, "id", jstr(jstr_or(parts->items[k], "id", "")));
        jset(p, "text", jstr(jstr_or(parts->items[k], "text", "")));
        jpush(list, p);
    }
    jset(choice, "parts", list);
    json_free(parts);
    return choice;
}

Json *hp_shown(void) { return for_web(hs_shown()); }

Json *hp_set(const Json *data, char *err, size_t esz)
{
    const Json *on = jget(data, "on");
    Json *had = hs_items(), *mine = NULL, *r;
    if (on && on->t == J_BOOL && on->b && !had->len && !jget(data, "items")) {     /* the first time */
        Json *first = NULL;
        size_t k;
        if (P.first) first = P.first();
        else {
            Json *parts = P.parts();
            first = jarr();
            for (k = 0; k < parts->len && k < HS_MOST; k++) jpush(first, jstr(jstr_or(parts->items[k], "id", "")));
            json_free(parts);
        }
        mine = jobj();
        jset(mine, "on", jbool(1));
        jset(mine, "items", first);
    }
    r = hs_set(mine ? mine : data, err, esz);
    json_free(mine);
    json_free(had);
    return r ? for_web(r) : NULL;
}

void hp_start(const HsConf *hs, const HpConf *page)
{
    HsConf c = *hs;
    P = *page;
    c.valid = valid;
    c.answer = answer;
    hs_start(&c);
}
