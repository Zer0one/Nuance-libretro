#include "gl_headers.h"
#include <SDL.h>
#include <cstdio>
#include <set>

#include "GLWindow.h"
#include "NuanceMain.h"
#include "NuanceMac.h"
#include "NuanceUI.h"
#include "video.h"

extern bool Load(const char* file);
extern vidTexInfo videoTexInfo;

static SDL_Window* window = nullptr;
static SDL_GLContext context = nullptr;
static std::set<int16> heldKeys;

GLWindow::GLWindow()
  : hInstance(nullptr), hWnd(nullptr), hDC(nullptr), hRC(nullptr),
    x(0), y(0), width(VIDEO_WIDTH), height(VIDEO_HEIGHT),
    clientWidth(width), clientHeight(height), fullScreenWidth(0), fullScreenHeight(0),
    bVisible(false), bFullScreen(false), keyDownHandler(nullptr), keyUpHandler(nullptr),
    resizeHandler(nullptr), paintHandler(nullptr), applyControllerState(nullptr), inputManager(nullptr)
{
}

GLWindow::~GLWindow() = default;

void GLWindow::OnResize(int newWidth, int newHeight)
{
  if (newWidth <= 0 || newHeight <= 0 || (newWidth == clientWidth && newHeight == clientHeight))
    return;
  clientWidth = newWidth;
  clientHeight = newHeight;
  videoTexInfo.bUpdateDisplayList = true;
  videoTexInfo.bUpdateTextureStates = true;
  if (resizeHandler)
    resizeHandler(static_cast<uint16>(clientWidth), static_cast<uint16>(clientHeight));
}

void GLWindow::ToggleFullscreen()
{
  if (SDL_SetWindowFullscreen(window, bFullScreen ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP) == 0)
    bFullScreen = !bFullScreen;
}

bool GLWindow::Create()
{
  SDL_SetMainReady();
  if (SDL_Init(SDL_INIT_VIDEO) != 0) {
    fprintf(stderr, "Could not initialize SDL video: %s\n", SDL_GetError());
    return false;
  }

  // The standalone renderer still has a fixed-function fallback.
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  window = SDL_CreateWindow("Nuance", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
    width, height, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
  if (window)
    context = SDL_GL_CreateContext(window);
  if (!context) {
    fprintf(stderr, "Could not create the Nuance OpenGL window: %s\n", SDL_GetError());
    CleanUp();
    return false;
  }

  glewExperimental = GL_TRUE;
  const GLenum result = glewInit();
  if (result != GLEW_OK) {
    fprintf(stderr, "Could not initialize GLEW: %s\n", glewGetErrorString(result));
    CleanUp();
    return false;
  }
  fprintf(stderr, "Nuance standalone: %s, OpenGL %s\n",
    glGetString(GL_RENDERER), glGetString(GL_VERSION));

  SDL_GL_SetSwapInterval(0);
  SDL_GL_GetDrawableSize(window, &clientWidth, &clientHeight);
  inputManager = InputManager::Create();
  if (!inputManager->Init(nullptr)) {
    CleanUp();
    return false;
  }

  InstallMacOpenMenu();
  bVisible = true;
  return true;
}

void GLWindow::CleanUp()
{
  heldKeys.clear();
  delete inputManager;
  inputManager = nullptr;
  if (context)
    SDL_GL_DeleteContext(context);
  if (window)
    SDL_DestroyWindow(window);
  context = nullptr;
  window = nullptr;
  bVisible = false;
  SDL_Quit();
}

static int16 MapKey(const SDL_Keysym &keysym)
{
  const SDL_Keycode key = keysym.sym;
  if (key >= SDLK_a && key <= SDLK_z)
    return 'A' + (key - SDLK_a);
  if (key >= SDLK_0 && key <= SDLK_9)
    return '0' + (key - SDLK_0);
  if (key >= SDLK_KP_1 && key <= SDLK_KP_9)
    return 0x61 + (key - SDLK_KP_1); // VK_NUMPAD1..9
  // Windows virtual-key codes, for the Samsung DVD-N501 remote (hal_n501.cpp)
  switch (key) {
    case SDLK_KP_0: return 0x60;         // VK_NUMPAD0
    case SDLK_BACKSPACE: return 0x08;    // VK_BACK
    case SDLK_HOME: return 0x24;         // VK_HOME
    case SDLK_END: return 0x23;          // VK_END
    case SDLK_PAGEUP: return 0x21;       // VK_PRIOR
    case SDLK_PAGEDOWN: return 0x22;     // VK_NEXT
    case SDLK_F10: return 0x79;          // VK_F10
    case SDLK_UP: return VK_UP;
    case SDLK_DOWN: return VK_DOWN;
    case SDLK_LEFT: return VK_LEFT;
    case SDLK_RIGHT: return VK_RIGHT;
    case SDLK_RETURN: return VK_RETURN;
    case SDLK_SPACE: return VK_SPACE;
    default: break;
  }
  // The punctuation by its place on a US keyboard, as RetroArch does: other layouts have letters there
  switch (keysym.scancode) {
    case SDL_SCANCODE_LEFTBRACKET: return 0xDB;  // VK_OEM_4
    case SDL_SCANCODE_RIGHTBRACKET: return 0xDD; // VK_OEM_6
    case SDL_SCANCODE_PERIOD: return 0xBE;       // VK_OEM_PERIOD
    case SDL_SCANCODE_MINUS: return 0xBD;        // VK_OEM_MINUS
    case SDL_SCANCODE_EQUALS: return 0xBB;       // VK_OEM_PLUS
    case SDL_SCANCODE_SLASH: return 0xBF;        // VK_OEM_2
    case SDL_SCANCODE_BACKSLASH: return 0xDC;    // VK_OEM_5
    case SDL_SCANCODE_SEMICOLON: return 0xBA;    // VK_OEM_1
    default: return 0;
  }
}

void GLWindow::MessagePump()
{
  SDL_Event event;
  while (SDL_PollEvent(&event)) {
    switch (event.type) {
      case SDL_QUIT:
        bQuit = true;
        return;
      case SDL_DROPFILE:
        if (event.drop.file)
          Load(event.drop.file);
        SDL_free(event.drop.file);
        break;
      case SDL_WINDOWEVENT:
        if (event.window.event == SDL_WINDOWEVENT_CLOSE) {
          bQuit = true;
          return;
        } else if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
          int drawableWidth, drawableHeight;
          SDL_GL_GetDrawableSize(window, &drawableWidth, &drawableHeight);
          OnResize(drawableWidth, drawableHeight);
        } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
          for (int16 key : heldKeys)
            inputManager->keyUp(applyControllerState, key);
          heldKeys.clear();
        }
        break;
      case SDL_KEYDOWN:
        if (event.key.repeat || (event.key.keysym.mod & KMOD_GUI))
          break;
        if (event.key.keysym.sym == SDLK_F1 || (event.key.keysym.sym == SDLK_ESCAPE && bFullScreen)) {
          ToggleFullscreen();
        } else if (event.key.keysym.sym == SDLK_F2) {
          OpenMacGame();
        } else if (const int16 key = MapKey(event.key.keysym)) {
          heldKeys.insert(key);
          inputManager->keyDown(applyControllerState, key);
        }
        break;
      case SDL_KEYUP:
        if (const int16 key = MapKey(event.key.keysym); heldKeys.erase(key))
          inputManager->keyUp(applyControllerState, key);
        break;
    }
  }
  inputManager->UpdateState(applyControllerState, nullptr, nullptr);
}

unsigned MacHeldKeys(int *keys, unsigned size)
{
  unsigned count = 0;
  for (int16 key : heldKeys)
    if (count < size)
      keys[count++] = key;
  return count;
}

void SDL2_SwapWindow()
{
  SDL_GL_SwapWindow(window);
}

void NuanceUI_UpdateTitle(int kcs, int fps)
{
  static Uint64 nextUpdate = 0;
  const Uint64 now = SDL_GetTicks64();
  if (now < nextUpdate)
    return;
  nextUpdate = now + 500;

  char title[128];
  snprintf(title, sizeof(title), "Nuance — %d Kc/s · %d FPS", kcs, fps);
  SDL_SetWindowTitle(window, title);
}
