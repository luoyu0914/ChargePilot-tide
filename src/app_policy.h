#ifndef CP_APP_POLICY_H
#define CP_APP_POLICY_H

#include "config.h"

#define CP_APP_CATEGORY_LEN 32 /* incl. NUL */
#define CP_APP_MAX_ORDER 32
#define CP_APP_MAX_CLOUD_ROWS 8192
#define CP_APP_MAX_APPS 1024
#define CP_APP_MAX_CATEGORIES 64

typedef struct cp_app_policy cp_app_policy_t;
typedef struct {
    cp_config_t cfg; /* use for this decision only; never persist over the base */
    char pkg[CP_MAX_PKG_LEN]; /* empty if no match */
    char category[CP_APP_CATEGORY_LEN]; /* may be empty on a package-only rule */
    bool managed, retained, night_exception;
    bool explicit_cc_skip; /* category/app requested skip, not merely inherited global */
    /* Replace games.list lookup in the engine with game_trigger. Keep wired,
     * bypass_auto_game, low-SOC, and hardware gates. prefer_bypass describes
     * the resulting app request, not device capability or an applied action.
     * allow_pseudo is permission for that request ONLY (not manual/SOC/temp). */
    bool game_trigger, prefer_bypass, allow_pseudo;
    bool block_game_grace, block_pseudo_grace; /* explicit foreground opt-outs */
} cp_app_result_t;

/* Single-owner API. Creation allocates an empty cache. Call reload before use
 * and on poll: 1 = published change, 0 = unchanged, -1 = failed (old snapshot
 * retained). Missing files are valid empty layers. No file I/O in resolve. */
cp_app_policy_t *app_policy_create(const char *moddir);
void app_policy_destroy(cp_app_policy_t *p);
int app_policy_reload(cp_app_policy_t *p);
bool app_policy_has_entries(const cp_app_policy_t *p); /* excludes base.games */

/* DELETED suppresses every source. Manual CATEGORY wins; otherwise rank all
 * historical cloud memberships plus legacy games membership by order (default:
 * game first, unspecified names lexicographically). Overlay only specified
 * category fields, then app fields, on base. A category cannot exempt night.
 *
 * fg_pkg on SCREEN_INTERACTIVE must be a current observation, not a stale
 * cached pre-unlock package. NULL/empty interactive fg clears retention. Idle
 * ignores fg entirely (lockscreen focus may be stale). SCREEN_UNKNOWN and
 * unplug clear all evidence. monotonic_s and activity evidence use one clock. */
void app_policy_resolve(cp_app_policy_t *p, const cp_config_t *base, charge_src_t src,
                        screen_state_t screen, const char *fg_pkg, double monotonic_s,
                        cp_app_result_t *out);
/* Borrowed string (empty if none). Only a positive observation of activity by
 * this exact candidate may refresh it; mere absence of contrary evidence must
 * not extend its timeout. A confirmed end discards the candidate immediately. */
const char *app_policy_retained_candidate(const cp_app_policy_t *p);
void app_policy_note_active(cp_app_policy_t *p, double monotonic_s);
void app_policy_note_ended(cp_app_policy_t *p);

#endif
