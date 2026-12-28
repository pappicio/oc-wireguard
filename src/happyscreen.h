/* The page of a plugin on the printer's touchscreen (a HappyPlugin of HappyScreen 0.8.0 or later), from the printer.
 * The same two files in every native plugin that has such a page; see happyscreen.py for the plugins on the SBC.
 *
 * The choice of the user: "on" (the page is there or not) and "items" (what he ticked). One for the plugin on the printer and for the
 * one on the SBC: it is on the board of the API Server (bridge/data/<key>), with a copy in <data>/screen.json, and the higher "rev"
 * wins. The board is a file of this machine: it is looked at when somebody asks, and read only if it changed. The command
 * oc-happyscreen of the API Server puts the page on the touchscreen and takes it away.
 *
 * The agent: the daemon signs up to Moonraker and the page calls server.extensions.request. Nothing goes through Klipper, so a print
 * is never touched. Only while the page is on. */
#ifndef OC_HAPPYSCREEN_H
#define OC_HAPPYSCREEN_H
#include "json.h"
#include <stddef.h>

#define HS_MOST 40
#define HS_ID 100       /* characters of an id */

typedef struct {
    const char *page;       /* its folder in the API Server */
    const char *key;        /* on the board */
    const char *agent;      /* name for Moonraker */
    const char *version;
    const char *data;       /* folder of the settings */
    const char *root;       /* /usr/data/opencreator */
    int (*moonraker)(char *url, size_t sz);                                          /* the one in use: 0, or -1 */
    int (*valid)(const char *item);                                                  /* may it be ticked */
    Json *(*answer)(const char *method, const Json *asked, char *err, size_t esz);   /* for the page, or NULL and why */
    void (*log)(const char *text);
} HsConf;

void hs_start(const HsConf *conf);              /* strings are not copied */
Json *hs_shown(void);                           /* {"rev","on","items","note"} */
Json *hs_set(const Json *data, char *err, size_t esz);  /* {"items"} and/or {"on"}: as hs_shown, or NULL */
Json *hs_items(void);                           /* the ids, a copy */
void hs_label(char *out, size_t sz);            /* another one: the page asks for its buttons again */
void hs_edited(void);                           /* the names of the items may be others */
#endif
