/* The launcher, answered without a user (PROGRESS-settings.md has the full inventory).
 *
 * Before the launcher opens, the game loads app.cfg into 0xa47148..0xa47173 (or, with no
 * app.cfg, its first-start defaults) and the dialog procedure's WM_INITDIALOG sets the
 * radio buttons from those values. Confirming with IDOK makes the procedure read the
 * buttons back, so the stored choices reach the game through its own code. This file
 * only changes what a user would change:
 *   - full screen (radio 1001) is answered with windowed (1002): exclusive mode is not
 *     implemented. The request is kept in hle_launcher_fullscreen_requested;
 *   - MBR_GAME_SPEED=N opens "Detailed configuration" (button 1039, dialog 106) and types
 *     N into "Game speed (1-1000)" (edit 1057). The game does not keep this value from one
 *     start to the next (it resets it to 60 after loading cfg.cfg), so the browser's
 *     settings page keeps it and passes it here at every start;
 *   - MBR_LAUNCHER and MBR_LAUNCHER_DETAIL: comma-separated control IDs to click in dialog
 *     101 and 106, as port-work's probe does with MBPROBE_LAUNCHER and MBPROBE_DETAIL under
 *     Wine (tests: the same clicks must write the same app.cfg).
 * Dialog 106's WM_INITDIALOG does not set the "Problem evasion check" box (1053) from the
 * stored value, so its OK would clear it; like a user keeping their settings, the box is
 * ticked here when app.cfg had it on. */
#include "hle.h"
#include "hle_launcher.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ADDR_EVASION 0xa47170u  /* app.cfg +0x28, bit 0: "Problem evasion check" */
#define ADDR_GAME_RATE 0x476a14u /* FUN_0040d140's frame rate (the limiter's 1/N s) */

int hle_launcher_fullscreen_requested;

/* Radio pairs (each an auto radio group of two) of dialogs 101 and 106. */
static const uint16_t radio_pairs[][2] = {
    { 1001, 1002 }, /* 101: full screen / windowed */
    { 1003, 1004 }, /* 101: 16 / 32-bit colour */
    { 1040, 1041 }, /* 106: common graphics 16 / 32-bit */
    { 1043, 1044 }, /* 106: battle background 1 */
    { 1051, 1052 }, /* 106: battle background 2 */
    { 1045, 1046 }, /* 106: battle character */
    { 1047, 1048 }, /* 106: battle character effect */
    { 1049, 1050 }, /* 106: battle character effect 2 */
};

/* What a mouse click on the control does: a radio checks itself and clears its partner, a
 * check box toggles, anything else is a push button and sends WM_COMMAND. */
static void click(uint32_t id)
{
    for (size_t i = 0; i < sizeof radio_pairs / sizeof radio_pairs[0]; i++)
        for (int k = 0; k < 2; k++)
            if (radio_pairs[i][k] == id) {
                hle_dlg_set_checked(radio_pairs[i][k], 1);
                hle_dlg_set_checked(radio_pairs[i][!k], 0);
                return;
            }
    if (id == 1053 || (id >= 1063 && id <= 1065)) {
        hle_dlg_set_checked(id, !hle_dlg_checked(id));
        return;
    }
    hle_dlg_command(id);
}

static void click_list(const char *var, const char *what)
{
    const char *v = getenv(var);
    if (!v || !*v) return;
    char buf[256];
    snprintf(buf, sizeof buf, "%s", v);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        uint32_t id = (uint32_t)strtoul(tok, NULL, 10);
        if (!id) continue;
        hle_log("  %s: click %u (%s)\n", what, id, var);
        click(id);
    }
}

static const char *env_set(const char *var) /* set and not empty */
{
    const char *v = getenv(var);
    return v && *v ? v : NULL;
}

static const char *game_speed(void) { return env_set("MBR_GAME_SPEED"); }

void hle_launcher_dialog(uint32_t tmpl)
{
    if (tmpl == 101) {
        hle_log("  launcher: as loaded: %s, %s\n", hle_dlg_checked(1001) ? "full screen" : hle_dlg_checked(1002) ? "windowed" : "no screen mode",
                hle_dlg_checked(1003) ? "16-bit colour" : hle_dlg_checked(1004) ? "32-bit colour" : "no colour depth");
        click_list("MBR_LAUNCHER", "launcher");
        if (game_speed() || env_set("MBR_LAUNCHER_DETAIL")) {
            hle_log("  launcher: opening Detailed configuration\n");
            click(1039); /* runs dialog 106 to its end; hle_launcher_dialog(106) below */
        }
        /* FULL-SCREEN FALLBACK: delete this block when exclusive mode exists (the full-screen
         * branch's launcher_choice() then decides; PROGRESS-settings.md, "Merge notes"). */
        if (hle_dlg_checked(1001)) {
            /* The launcher starts on "full screen" with no app.cfg (a copy that has never
             * run, which is what a fresh import is) or when app.cfg asks for it. Exclusive
             * mode is not implemented, so pick "windowed" (1002) as the Phase 0 probe did by
             * clicking it; the OK handler only reads the two radio states. */
            hle_launcher_fullscreen_requested = 1;
            hle_dlg_set_checked(1001, 0);
            hle_dlg_set_checked(1002, 1);
            hle_log("  launcher: full screen was selected (first start or app.cfg); exclusive mode is not implemented, choosing windowed\n");
        }
    } else if (tmpl == 106) {
        if (rd32(ADDR_EVASION) & 1) hle_dlg_set_checked(1053, 1);
        click_list("MBR_LAUNCHER_DETAIL", "detail");
        const char *speed = game_speed();
        if (speed) {
            hle_log("  detail: game speed %s\n", speed);
            hle_dlg_set_text(1057, speed);
        }
    }
}

int hle_game_rate(void)
{
    int32_t r = (int32_t)rd32(ADDR_GAME_RATE);
    if (r < 1) return 60; /* before the main loop sets it */
    return r > 1000 ? 1000 : r;
}
