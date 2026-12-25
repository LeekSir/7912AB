/* SDL2 后端：Windows / Linux / macOS 通用 */
#define SDL_MAIN_HANDLED
#if defined(__has_include)
#  if __has_include(<SDL2/SDL.h>)
#    include <SDL2/SDL.h>
#  else
#    include <SDL.h>
#  endif
#else
#  include <SDL2/SDL.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sim_runtime.h"

static void map_mouse(SDL_Window *win, int mx, int my, int *ox, int *oy)
{
    int ww = SIM_W, wh = SIM_H;
    SDL_GetWindowSize(win, &ww, &wh);
    if (ww <= 0) ww = SIM_W;
    if (wh <= 0) wh = SIM_H;
    int x = mx * SIM_W / ww;
    int y = my * SIM_H / wh;
    if (x < 0) x = 0;
    if (x >= SIM_W) x = SIM_W - 1;
    if (y < 0) y = 0;
    if (y >= SIM_H) y = SIM_H - 1;
    *ox = x;
    *oy = y;
}

#define SIM_MAX_AUTO_EVENTS 16
typedef struct {
    int type;       /* 0=tap, 1=key */
    int x, y;
    int key;
    int at_ms;
    int pressed;
    int done;
} sim_auto_event_t;

int main(int argc, char **argv)
{
    const char *auto_shot = NULL;
    int auto_shot_delay = 3000;
    int auto_run_ms = 0;
    sim_auto_event_t events[SIM_MAX_AUTO_EVENTS];
    int event_cnt = 0;
    memset(events, 0, sizeof(events));

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
            auto_shot = argv[++i];
        } else if (strcmp(argv[i], "--delay") == 0 && i + 1 < argc) {
            auto_shot_delay = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--run") == 0 && i + 1 < argc) {
            auto_run_ms = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--tap") == 0 && i + 1 < argc &&
                   event_cnt < SIM_MAX_AUTO_EVENTS) {
            /* --tap x,y@ms */
            int x = 0, y = 0, at = 0;
            if (sscanf(argv[++i], "%d,%d@%d", &x, &y, &at) == 3) {
                events[event_cnt].type = 0;
                events[event_cnt].x = x;
                events[event_cnt].y = y;
                events[event_cnt].at_ms = at;
                event_cnt++;
            }
        } else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc &&
                   event_cnt < SIM_MAX_AUTO_EVENTS) {
            /* --key space@ms | --key b@ms | --key w@ms | --key s@ms */
            char kbuf[32] = { 0 };
            int at = 0;
            if (sscanf(argv[++i], "%31[^@]@%d", kbuf, &at) == 2) {
                int k = (strcmp(kbuf, "space") == 0) ? ' ' : (int)kbuf[0];
                events[event_cnt].type = 1;
                events[event_cnt].key = k;
                events[event_cnt].at_ms = at;
                event_cnt++;
            }
        }
    }
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window *win = SDL_CreateWindow("AI Speaker UI Simulator (296x240)",
                                       SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       SIM_W * 3, SIM_H * 3,
                                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (win == NULL) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (ren == NULL) {
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    }
    if (ren == NULL) {
        fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB888,
                                         SDL_TEXTUREACCESS_STREAMING, SIM_W, SIM_H);
    if (tex == NULL) {
        fprintf(stderr, "SDL_CreateTexture failed: %s\n", SDL_GetError());
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    sim_runtime_init();

    int mouse_down = 0;
    Uint32 start = SDL_GetTicks();
    Uint32 last = start;
    int running = 1;
    int auto_shot_done = 0;
    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_QUIT:
                running = 0;
                break;
            case SDL_WINDOWEVENT:
                if (ev.window.event == SDL_WINDOWEVENT_CLOSE) running = 0;
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    int x, y;
                    map_mouse(win, ev.button.x, ev.button.y, &x, &y);
                    mouse_down = 1;
                    sim_pointer_set(1, x, y);
                }
                break;
            case SDL_MOUSEBUTTONUP:
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    int x, y;
                    map_mouse(win, ev.button.x, ev.button.y, &x, &y);
                    mouse_down = 0;
                    sim_pointer_set(0, x, y);
                }
                break;
            case SDL_MOUSEMOTION:
                if (mouse_down) {
                    int x, y;
                    map_mouse(win, ev.motion.x, ev.motion.y, &x, &y);
                    sim_pointer_set(1, x, y);
                }
                break;
            case SDL_KEYDOWN:
                if (ev.key.repeat) break;
                switch (ev.key.keysym.sym) {
                case SDLK_SPACE: sim_handle_hotkey(' '); break;
                case SDLK_b:     sim_handle_hotkey('b'); break;
                case SDLK_w:     sim_handle_hotkey('w'); break;
                case SDLK_s:     sim_handle_hotkey('s'); break;
                case SDLK_p:     sim_handle_hotkey('p'); break;
                case SDLK_c:     sim_handle_hotkey('c'); break;
                default: break;
                }
                break;
            default:
                break;
            }
        }

        Uint32 now = SDL_GetTicks();
        int dt = (int)(now - last);
        last = now;
        if (dt < 1) dt = 1;

        sim_runtime_loop(dt);

        if (sim_fb_take_dirty()) {
            SDL_UpdateTexture(tex, NULL, sim_fb, SIM_W * (int)sizeof(uint32_t));
        }
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);

        for (int i = 0; i < event_cnt; i++) {
            sim_auto_event_t *e = &events[i];
            int t = (int)(now - start);
            if (e->done) continue;
            if (e->type == 0) {
                if (!e->pressed && t >= e->at_ms) {
                    e->pressed = 1;
                    sim_pointer_set(1, e->x, e->y);
                } else if (e->pressed && t >= e->at_ms + 80) {
                    sim_pointer_set(0, e->x, e->y);
                    e->done = 1;
                }
            } else if (t >= e->at_ms) {
                sim_handle_hotkey(e->key);
                e->done = 1;
            }
        }

        if (auto_shot && !auto_shot_done && (int)(now - start) >= auto_shot_delay) {
            auto_shot_done = 1;
            if (sim_fb_save_bmp(auto_shot)) printf("[SIM] auto screenshot saved: %s\n", auto_shot);
            if (auto_run_ms <= 0) running = 0;
        }
        if (auto_run_ms > 0 && (int)(now - start) >= auto_run_ms) running = 0;

        SDL_Delay(1);
    }

    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
