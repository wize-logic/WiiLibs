// SPDX-License-Identifier: MIT
#include "xbox/runtime/play_switch.h"

#include <stdio.h>
#include <string.h>

#include "wl/base/runswitch.h"
#include "xbox/runtime/play.h"

static WlResult switch_begin(void *user, WlXbPlayStep *step) {
    char name[WL_RUNSWITCH_NAME_MAX], word[8], extra[2], known[256];
    bool on;
    int words;

    (void)user;
    words = sscanf(step->arg != NULL ? step->arg : "", "%31s %7s %1s", name, word, extra);
    if (words != 2 || (strcmp(word, "on") != 0 && strcmp(word, "off") != 0)) {
        snprintf(step->why, sizeof step->why, "switch: \"%s\" is not <name> on|off", step->arg != NULL ? step->arg : "");
        return WL_ERR_ARG;
    }
    on = strcmp(word, "on") == 0;
    if (wl_runswitch_set(name, on) != WL_OK) {
        (void)wl_runswitch_names(known, sizeof known);
        wl_xb_play_log("switch: no switch \"%s\" (known: %s)", name, known[0] != '\0' ? known : "none");
        snprintf(step->why, sizeof step->why, "switch: no switch \"%s\"", name);
        return WL_ERR_NOT_FOUND;
    }
    wl_xb_play_log("switch: %s %s", name, on ? "on" : "off");
    return WL_OK;
}

static WlXbStepStatus switch_frame(void *user, WlXbPlayStep *step) {
    (void)user;
    (void)step;
    return WL_XB_STEP_DONE;
}

WlResult wl_xb_play_switch_register(void) {
    static const WlXbPlayStepType type = {switch_begin, switch_frame, NULL, 10.0};

    return wl_xb_play_register_step("switch", &type, NULL);
}
