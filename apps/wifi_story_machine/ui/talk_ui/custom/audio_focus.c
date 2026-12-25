// SPDX-License-Identifier: MIT
#include <string.h>
#include "audio_focus.h"

static uint32_t af_mask;
static audio_focus_owner_t af_top;
static audio_focus_cb_t af_cb;
static void *af_priv;

static uint8_t af_prio(audio_focus_owner_t owner)
{
    switch(owner) {
    case AUDIO_FOCUS_CALL:      return 60;
    case AUDIO_FOCUS_ALARM:     return 50;
    case AUDIO_FOCUS_AI:        return 30;
    case AUDIO_FOCUS_MUSIC:     return 20;
    case AUDIO_FOCUS_UI_PROMPT: return 10;
    default:                    return 0;
    }
}

static audio_focus_owner_t af_calc_top(void)
{
    audio_focus_owner_t best = AUDIO_FOCUS_NONE;

    for(uint8_t o = AUDIO_FOCUS_UI_PROMPT; o < AUDIO_FOCUS_OWNER_NUM; o++) {
        if(!(af_mask & (1u << o))) continue;
        if(af_prio((audio_focus_owner_t)o) > af_prio(best)) {
            best = (audio_focus_owner_t)o;
        }
    }
    return best;
}

static void af_update(void)
{
    audio_focus_owner_t old = af_top;
    audio_focus_owner_t now = af_calc_top();

    if(now == old) {
        return;
    }
    af_top = now;
    if(af_cb) {
        af_cb(now, old, af_priv);
    }
}

void audio_focus_init(audio_focus_cb_t cb, void *priv)
{
    af_mask = 0;
    af_top  = AUDIO_FOCUS_NONE;
    af_cb   = cb;
    af_priv = priv;
}

int audio_focus_request(audio_focus_owner_t owner)
{
    if(owner <= AUDIO_FOCUS_NONE || owner >= AUDIO_FOCUS_OWNER_NUM) {
        return 0;
    }
    af_mask |= (1u << owner);
    af_update();
    return (af_top == owner) ? 1 : 0;
}

void audio_focus_release(audio_focus_owner_t owner)
{
    if(owner <= AUDIO_FOCUS_NONE || owner >= AUDIO_FOCUS_OWNER_NUM) {
        return;
    }
    af_mask &= ~(1u << owner);
    af_update();
}

audio_focus_owner_t audio_focus_top(void)
{
    return af_top;
}

int audio_focus_has(audio_focus_owner_t owner)
{
    if(owner <= AUDIO_FOCUS_NONE || owner >= AUDIO_FOCUS_OWNER_NUM) {
        return 0;
    }
    return (af_mask & (1u << owner)) ? 1 : 0;
}
