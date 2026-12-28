/* A page on the touchscreen that the plugin fills by itself (oc_page.lua of the API Server draws it). The same two files in every
 * native plugin that uses it; happyscreen.c is the way to the screen. See happypage.py for the plugins on the SBC. */
#ifndef OC_HAPPYPAGE_H
#define OC_HAPPYPAGE_H
#include "happyscreen.h"

typedef struct {
    Json *(*parts)(void);       /* [hp_part(...)], everything that can be ticked, in order */
    Json *(*first)(void);       /* ids ticked when the page is turned on the first time; NULL: all of them */
    Json *(*values)(void);      /* {id: value} of the bars (0-100) and the switches */
    Json *(*hidden)(void);      /* [id] that make no sense now */
    Json *(*status)(void);      /* {id: {text, colour}}: next to each switch made with "status": true; or NULL */
    void (*line)(char *text, size_t sz, const char **colour);
    int (*tap)(const char *id, int on, char *err, size_t esz);      /* -1: err is told to who tapped */
} HpConf;

/* kind: "bar", "switch" or "button". confirm: a text for two taps (a switch only when it goes off), or NULL. colour: or NULL */
Json *hp_part(const char *id, const char *kind, const char *text, const char *colour, const char *confirm);
/* "valid" and "answer" of HsConf are set here */
void hp_start(const HsConf *hs, const HpConf *page);
/* What takes time: "busy" is shown while work() runs in the background, then its text for some seconds, or the line
 * at once if it left none. One at a time. */
typedef void (*HpWork)(const char *what, char *text, size_t sz, const char **colour);
void hp_later(const char *busy, HpWork work, const char *what, size_t stack);
/* GET and POST of /api/screen: {"rev","on","items","note","parts":[{"id","text"}]} */
Json *hp_shown(void);
Json *hp_set(const Json *data, char *err, size_t esz);
#endif
