//doomgeneric for cross-platform development library 'Simple DirectMedia Layer'

#include "doomkeys.h"
#include "m_argv.h"
#include "doomgeneric.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>

#include <stdbool.h>
#include <SDL.h>

#ifdef VOS_DESKTOP_EMBEDDED
#include <fcntl.h>
#ifdef _WIN32
#define boolean vos_windows_boolean
#include <windows.h>
#undef boolean
#else
#include <sys/mman.h>
#endif
#include <os/doom_frame.h>

static vos_doom_shared_frame_t *shared_frame;
#ifdef _WIN32
static HANDLE input_pipe = INVALID_HANDLE_VALUE;
#else
static int input_fd = -1;
#endif
#else
SDL_Window* window = NULL;
SDL_Renderer* renderer = NULL;
SDL_Texture* texture;
#endif

#ifndef VOS_DESKTOP_EMBEDDED
#define KEYQUEUE_SIZE 16
static unsigned short s_KeyQueue[KEYQUEUE_SIZE];
static unsigned int s_KeyQueueWriteIndex = 0;
static unsigned int s_KeyQueueReadIndex = 0;
#endif

static unsigned char convertToDoomKey(unsigned int key){
  switch (key)
    {
    case SDLK_RETURN:
      key = KEY_ENTER;
      break;
    case SDLK_ESCAPE:
      key = KEY_ESCAPE;
      break;
    case SDLK_LEFT:
      key = KEY_LEFTARROW;
      break;
    case SDLK_RIGHT:
      key = KEY_RIGHTARROW;
      break;
    case SDLK_UP:
      key = KEY_UPARROW;
      break;
    case SDLK_DOWN:
      key = KEY_DOWNARROW;
      break;
    case SDLK_LCTRL:
    case SDLK_RCTRL:
      key = KEY_FIRE;
      break;
    case SDLK_SPACE:
      key = KEY_USE;
      break;
    case SDLK_LSHIFT:
    case SDLK_RSHIFT:
      key = KEY_RSHIFT;
      break;
    case SDLK_LALT:
    case SDLK_RALT:
      key = KEY_LALT;
      break;
    case SDLK_F2:
      key = KEY_F2;
      break;
    case SDLK_F3:
      key = KEY_F3;
      break;
    case SDLK_F4:
      key = KEY_F4;
      break;
    case SDLK_F5:
      key = KEY_F5;
      break;
    case SDLK_F6:
      key = KEY_F6;
      break;
    case SDLK_F7:
      key = KEY_F7;
      break;
    case SDLK_F8:
      key = KEY_F8;
      break;
    case SDLK_F9:
      key = KEY_F9;
      break;
    case SDLK_F10:
      key = KEY_F10;
      break;
    case SDLK_F11:
      key = KEY_F11;
      break;
    case SDLK_EQUALS:
    case SDLK_PLUS:
      key = KEY_EQUALS;
      break;
    case SDLK_MINUS:
      key = KEY_MINUS;
      break;
    default:
      key = tolower(key);
      break;
    }

  return key;
}

#ifndef VOS_DESKTOP_EMBEDDED
static void addKeyToQueue(int pressed, unsigned int keyCode){
  unsigned char key = convertToDoomKey(keyCode);

  unsigned short keyData = (pressed << 8) | key;

  s_KeyQueue[s_KeyQueueWriteIndex] = keyData;
  s_KeyQueueWriteIndex++;
  s_KeyQueueWriteIndex %= KEYQUEUE_SIZE;
}
static void handleKeyInput(){
  SDL_Event e;
  while (SDL_PollEvent(&e)){
    if (e.type == SDL_QUIT){
      puts("Quit requested");
      atexit(SDL_Quit);
      exit(1);
    }
    if (e.type == SDL_KEYDOWN) {
      //KeySym sym = XKeycodeToKeysym(s_Display, e.xkey.keycode, 0);
      //printf("KeyPress:%d sym:%d\n", e.xkey.keycode, sym);
      addKeyToQueue(1, e.key.keysym.sym);
    } else if (e.type == SDL_KEYUP) {
      //KeySym sym = XKeycodeToKeysym(s_Display, e.xkey.keycode, 0);
      //printf("KeyRelease:%d sym:%d\n", e.xkey.keycode, sym);
      addKeyToQueue(0, e.key.keysym.sym);
    }
  }
}
#endif

void DG_Init(){
#ifdef VOS_DESKTOP_EMBEDDED
  setvbuf(stdout, NULL, _IONBF, 0);
  setvbuf(stderr, NULL, _IONBF, 0);
#ifdef _WIN32
  const char *frame_text = getenv("VOS_DOOM_FRAME_HANDLE");
  const char *input_text = getenv("VOS_DOOM_INPUT_HANDLE");
  if (!frame_text || !input_text) {
    fprintf(stderr, "Missing embedded Doom IPC handles\n");
    exit(1);
  }
  HANDLE mapping = (HANDLE)(uintptr_t)_strtoui64(frame_text, NULL, 10);
  input_pipe = (HANDLE)(uintptr_t)_strtoui64(input_text, NULL, 10);
  shared_frame = MapViewOfFile(
      mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(*shared_frame));
  if (!shared_frame) {
    fprintf(stderr, "Could not map embedded Doom framebuffer: %lu\n",
            (unsigned long)GetLastError());
    exit(1);
  }
  if (SDL_Init(SDL_INIT_AUDIO | SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0) {
    fprintf(stderr, "Could not initialize SDL audio: %s\n", SDL_GetError());
    exit(1);
  }
#else
  const char *frame_fd_text = getenv("VOS_DOOM_FRAME_FD");
  const char *input_fd_text = getenv("VOS_DOOM_INPUT_FD");
  if (!frame_fd_text || !input_fd_text) {
    fprintf(stderr, "Missing embedded Doom IPC descriptors\n");
    exit(1);
  }
  int frame_fd = atoi(frame_fd_text);
  input_fd = atoi(input_fd_text);
  shared_frame = mmap(
      NULL,
      sizeof(*shared_frame),
      PROT_READ | PROT_WRITE,
      MAP_SHARED,
      frame_fd,
      0);
  if (shared_frame == MAP_FAILED) {
    shared_frame = NULL;
    perror("Could not map embedded Doom framebuffer");
    exit(1);
  }
  int input_flags = fcntl(input_fd, F_GETFL);
  if (input_flags < 0 ||
      fcntl(input_fd, F_SETFL, input_flags | O_NONBLOCK) < 0) {
    perror("Could not configure embedded Doom input");
    exit(1);
  }
  if (SDL_Init(SDL_INIT_AUDIO | SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0) {
    fprintf(stderr, "Could not initialize SDL audio: %s\n", SDL_GetError());
    exit(1);
  }
#endif
#else
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
    fprintf(stderr, "Could not initialize SDL video: %s\n", SDL_GetError());
    exit(1);
  }

  window = SDL_CreateWindow("DOOM",
                            SDL_WINDOWPOS_UNDEFINED,
                            SDL_WINDOWPOS_UNDEFINED,
                            DOOMGENERIC_RESX,
                            DOOMGENERIC_RESY,
                            SDL_WINDOW_SHOWN
                            );
  if (window == NULL) {
    fprintf(stderr, "Could not create Doom window: %s\n", SDL_GetError());
    exit(1);
  }

  renderer = SDL_CreateRenderer(
      window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
  if (renderer == NULL)
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
  if (renderer == NULL) {
    fprintf(stderr, "Could not create Doom renderer: %s\n", SDL_GetError());
    exit(1);
  }

  SDL_RenderClear(renderer);
  SDL_RenderPresent(renderer);

  texture = SDL_CreateTexture(
      renderer,
      SDL_PIXELFORMAT_RGB888,
      SDL_TEXTUREACCESS_STREAMING,
      DOOMGENERIC_RESX,
      DOOMGENERIC_RESY);
  if (texture == NULL) {
    fprintf(stderr, "Could not create Doom texture: %s\n", SDL_GetError());
    exit(1);
  }
#endif
}

void DG_DrawFrame()
{
#ifdef VOS_DESKTOP_EMBEDDED
#ifdef _WIN32
  uint32_t sequence = (uint32_t)InterlockedCompareExchange(
      (volatile LONG *)&shared_frame->sequence, 0, 0);
  if (sequence & 1U)
    sequence++;
  InterlockedExchange(
      (volatile LONG *)&shared_frame->sequence, (LONG)(sequence + 1U));
  MemoryBarrier();
  memcpy(
      shared_frame->pixels,
      DG_ScreenBuffer,
      VOS_DOOM_FRAME_PIXEL_COUNT * sizeof(uint32_t));
  MemoryBarrier();
  InterlockedExchange(
      (volatile LONG *)&shared_frame->sequence, (LONG)(sequence + 2U));
#else
  uint32_t sequence = __atomic_load_n(&shared_frame->sequence, __ATOMIC_RELAXED);
  if (sequence & 1U)
    sequence++;
  __atomic_store_n(&shared_frame->sequence, sequence + 1U, __ATOMIC_RELEASE);
  memcpy(
      shared_frame->pixels,
      DG_ScreenBuffer,
      VOS_DOOM_FRAME_PIXEL_COUNT * sizeof(uint32_t));
  __atomic_store_n(&shared_frame->sequence, sequence + 2U, __ATOMIC_RELEASE);
#endif
#else
  SDL_UpdateTexture(texture, NULL, DG_ScreenBuffer, DOOMGENERIC_RESX*sizeof(uint32_t));

  SDL_RenderClear(renderer);
  SDL_RenderCopy(renderer, texture, NULL, NULL);
  SDL_RenderPresent(renderer);

  handleKeyInput();
#endif
}

void DG_SleepMs(uint32_t ms)
{
  SDL_Delay(ms);
}

uint32_t DG_GetTicksMs()
{
  return SDL_GetTicks();
}

int DG_GetKey(int* pressed, unsigned char* doomKey)
{
#ifdef VOS_DESKTOP_EMBEDDED
#ifdef _WIN32
  DWORD available = 0;
  if (!PeekNamedPipe(input_pipe, NULL, 0, NULL, &available, NULL) ||
      available < sizeof(vos_doom_key_event_t))
    return 0;
  vos_doom_key_event_t event;
  DWORD received = 0;
  if (!ReadFile(input_pipe, &event, sizeof(event), &received, NULL) ||
      received != sizeof(event))
    return 0;
  *pressed = event.pressed != 0;
  *doomKey = convertToDoomKey(event.keycode);
  return 1;
#else
  vos_doom_key_event_t event;
  ssize_t received = read(input_fd, &event, sizeof(event));
  if (received == (ssize_t)sizeof(event)) {
    *pressed = event.pressed != 0;
    *doomKey = convertToDoomKey(event.keycode);
    return 1;
  }
  return 0;
#endif
#else
  if (s_KeyQueueReadIndex == s_KeyQueueWriteIndex){
    //key queue is empty
    return 0;
  }else{
    unsigned short keyData = s_KeyQueue[s_KeyQueueReadIndex];
    s_KeyQueueReadIndex++;
    s_KeyQueueReadIndex %= KEYQUEUE_SIZE;

    *pressed = keyData >> 8;
    *doomKey = keyData & 0xFF;

    return 1;
  }

  return 0;
#endif
}

void DG_SetWindowTitle(const char * title)
{
#ifndef VOS_DESKTOP_EMBEDDED
  if (window != NULL){
    SDL_SetWindowTitle(window, title);
  }
#else
  (void)title;
#endif
}

int main(int argc, char **argv)
{
    doomgeneric_Create(argc, argv);

    for (int i = 0; ; i++)
    {
        doomgeneric_Tick();
    }
    

    return 0;
}