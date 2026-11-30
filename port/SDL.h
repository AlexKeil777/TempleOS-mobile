// SDL.h - the few SDL2 declarations Aiwnios's main.c and fs.c still use.  On the
// phone there is no SDL: bm_aiwnios.c implements these on the kernel.
#pragma once
#include <stdint.h>
#define SDL_INIT_AUDIO 0x10u
#define SDL_INIT_VIDEO 0x20u
#define SDL_INIT_EVENTS 0x4000u
#define SDL_QUIT 0x100
#define SDL_MESSAGEBOX_ERROR 0x10
#define SDL_MESSAGEBOX_WARNING 0x20
#define SDL_MESSAGEBOX_INFORMATION 0x40
typedef struct SDL_QuitEvent {
  uint32_t type, timestamp;
} SDL_QuitEvent;
int SDL_Init(uint32_t flags);
void SDL_Quit(void);
void SDL_SetMainReady(void);
const char *SDL_GetError(void);
uint32_t SDL_GetTicks(void);
uint32_t SDL_RegisterEvents(int n);
int SDL_PushEvent(void *event);
int SDL_HasClipboardText(void);
char *SDL_GetClipboardText(void);
int SDL_SetClipboardText(const char *text);
void SDL_free(void *p);
int SDL_ShowSimpleMessageBox(uint32_t flags, const char *title, const char *message, void *window);
