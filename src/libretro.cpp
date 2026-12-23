// NuanceResurrection libretro core
// Wraps the NUON emulator for use in RetroArch

#include "libretro.h"
#ifdef NUANCE_DVD_PLAYBACK
#include "DvdPresentation.h"
#endif
#include "basetypes.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>
#include "gl_headers.h"
// GL/gl.h not needed; the header above already brings in every entry point
// this file calls, whether that is GLEW on the desktop or the platform's own
// GLES headers.
#include <thread>
#include <atomic>
#include <mutex>
#if defined(__APPLE__)
#include <pthread/qos.h>
#endif
#include <cstdarg>
#ifdef _WIN32
#include <direct.h>     // _mkdir
#include <windows.h>    // GetModuleHandleEx / GetModuleFileName
#else
#include <dlfcn.h>      // dladdr / Dl_info
#endif

#include "byteswap.h"
#include "Utility.h"
#include "comm.h"
#include "AriesBoard.h"
#include "EngineLog.h"
#include "MachineScheduler.h"
#include "dma.h"
#include "audio.h"
#include "mpe.h"
#include "media.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "joystick.h"
#include "video.h"
#include "ExecuteMEM.h"
#include "LibretroTiming.h"
#include "TimingHud.h"
#include "SamsungFrontPanel.h"
#include "PlayerDisc.h"
#include <chrono>
#include "LibretroSlot.h"
#include "file.h"
#include "Bios.h"
#include "archive.h"
#include "iso9660.h"
#include "player_rom.h"
#include "hal_n501.h"
#include "pe_loader.h"
#include "coff.h"
#include "NativeCodeCache.h"
#include "miniz.h"
#include "DiscSpeed.h"
#include "MpeClock.h"
#include "LibretroSaveFile.h"
#include "WaitLoop.h"

extern TimingHud::BufferedPicture BufferedGamePicture();
extern unsigned perfVidSyncCalls, perfVidChangeBaseCalls, perfVidSyncFields; // video.cpp
static uint64_t perfAudioFrames = 0;

// Emulation thread state (see "Emulation thread" below).
static std::thread emuThread;
static bool emuThreaded = false;
static bool emuThreadWanted = false;
static bool fastForward = false;
enum class StateResume { Running, PresentSavedPicture, ResumeClock };
static StateResume stateResume = StateResume::Running;
static bool slotNoRoomNoticed = false; // a slot did not fit, the player was told
// Frames since Run-Ahead or netplay last loaded a state. Meanwhile the frontend runs more fields than
// host time allows and paces them itself: the machine runs as in an unlimited fast forward.
static unsigned framesSinceFrontendLoad = ~0u;
constexpr unsigned FRONTEND_LOAD_FRAMES = 8;

static void CancelStateResume()
{
    if (stateResume != StateResume::Running) {
        SetFrameClock(fastForward || emuThreadWanted);
        stateResume = StateResume::Running;
    }
}

static double fastClockRate = 1.0;
enum class WorkerRequest { Idle, Field, Stop };
static std::atomic<WorkerRequest> workerRequest{WorkerRequest::Idle};
static uint64 lastWorkerFieldUs = 0;
static void StopEmuThread();
static void FirmwareNotice(const char *text);
// Notices from the emulated machine, which can run on the emulation thread: shown by retro_run
static std::mutex engineNoticeLock;
static std::vector<std::string> engineNotices;
static void QueueNotice(const char *text)
{
    std::lock_guard<std::mutex> lock(engineNoticeLock);
    engineNotices.emplace_back(text);
}

// GLWindow stubs for libretro (no windowing needed)
#include "GLWindow.h"
GLWindow::GLWindow() : bFullScreen(false), bVisible(false), keyDownHandler(nullptr), keyUpHandler(nullptr),
    paintHandler(nullptr), resizeHandler(nullptr), applyControllerState(nullptr), inputManager(nullptr),
    clientWidth(720), clientHeight(480), x(0), y(0), width(720), height(480),
    fullScreenWidth(1920), fullScreenHeight(1080), hInstance(nullptr), hWnd(nullptr), hDC(nullptr), hRC(nullptr),
    windowStyle(0), windowExtendedStyle(0), fullScreenWindowStyle(0), fullScreenWindowExtendedStyle(0),
    threadHandle(0), threadID(0), restoreWidth(720), restoreHeight(480), restoreX(0), restoreY(0) {}
GLWindow::~GLWindow() {}
void GLWindow::UpdateRestoreValues() {}
void GLWindow::ToggleFullscreen() {}
bool GLWindow::ChangeScreenResolution(int,int) { return false; }
bool GLWindow::CreateWindowGL() { return false; }
void GLWindow::CleanUp() {}
bool GLWindow::RegisterWindowClass() { return false; }
bool GLWindow::Create() { return false; }
void GLWindow::MessagePump() {}
void GLWindow::OnResize(int,int) {}
unsigned GLWindow::GLWindowMain(void*) { return 0; }
GLWindow display;

// Globals
NuonEnvironment nuonEnv;
bool bQuit = false;
bool bRun = false;
std::string g_ISOPath;
std::string g_ISOPrefix;
static std::string mountedBootPath;
static std::string mountedBootPrefix;

extern ControllerData *controller;
extern VidChannel structMainChannel, structOverlayChannel;
extern bool bOverlayChannelActive, bMainChannelActive;
extern vidTexInfo videoTexInfo;

// Libretro callbacks
static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_hw_render_callback hw_render;

static bool gl_initialized = false;
static bool game_loaded = false;
static bool samsungHleSelectedAtLoad = false;
static std::string frontendContentPath;
static std::vector<uint8> n501Flash;

// Audio buffer
#define AUDIO_BUFFER_SIZE 4096
static int16_t audio_buffer[AUDIO_BUFFER_SIZE];

// Software framebuffers. The frontend defaults to 0RGB1555 until it accepts XRGB8888.
#define FB_WIDTH VIDEO_WIDTH
#define FB_HEIGHT VIDEO_HEIGHT
static bool useSoftwareVideo = false;
static bool softwareFallbackNoticePending = false;
static bool softwareXrgb8888 = false;
static uint32_t framebuffer[FB_WIDTH * ALLOCATED_TEXTURE_HEIGHT];
static uint16_t framebuffer1555[FB_WIDTH * ALLOCATED_TEXTURE_HEIGHT];

// Into the frontend's log when it has one - stderr goes nowhere for a
// RetroArch started from a Windows desktop, so a report from there carried
// none of these lines - and to stderr otherwise.
static retro_log_printf_t log_cb = nullptr;

static void log_printf(const char* fmt, ...) {
    char line[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    // NUANCE_LOG_FILE=<path>: also append to a file of the core's own. RetroArch
    // closes its --log-file when it reloads its configuration for a core override,
    // which is what happens when a game is started from the menu.
    static FILE* const ownLog = getenv("NUANCE_LOG_FILE") ? fopen(getenv("NUANCE_LOG_FILE"), "a") : nullptr;
    if (ownLog)
    {
        fputs(line, ownLog);
        fflush(ownLog);
    }
    if (log_cb)
        log_cb(RETRO_LOG_INFO, "%s", line);
    else
        fputs(line, stderr);
}

// For the rest of the core: a shader that does not compile, and the like.
void libretro_log_info(const char* text)
{
    log_printf("libretro: %s\n", text);
}

static void EngineLogLine(const char* line)
{
    log_printf("%s", line);
}

void libretro_log_message(const char* caption, const char* text)
{
    if (log_cb)
        log_cb(RETRO_LOG_ERROR, "libretro: %s: %s\n", caption ? caption : "message", text ? text : "");
    else
        fprintf(stderr, "[%s] %s\n", caption ? caption : "message", text ? text : "");
}

// Stub functions needed by other modules
void StopEmulation(int) { bRun = false; }

// InputManager stubs for libretro (input handled by retro_input_state)
#include "InputManager.h"
InputManager::~InputManager() {}
InputManager* InputManager::Create() { return nullptr; }
bool InputManager::StrToInputType(const char* str, InputType* type) {
    if (!strcasecmp("KEY", str)) { *type = KEY; return true; }
    if (!strcasecmp("JOYBUT", str)) { *type = JOYBUT; return true; }
    if (!strcasecmp("JOYAXIS", str)) { *type = JOYAXIS; return true; }
    if (!strcasecmp("JOYPOV", str)) { *type = JOYPOV; return true; }
    return false;
}
const char* InputManager::InputTypeToStr(InputType type) {
    switch (type) { case KEY: return "KEY"; case JOYBUT: return "JOYBUT"; case JOYAXIS: return "JOYAXIS"; case JOYPOV: return "JOYPOV"; default: return ""; }
}

static uint16 GetInputButtons(unsigned port)
{
    uint16 buttons = 0;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP))    buttons |= CTRLR_DPAD_UP;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN))  buttons |= CTRLR_DPAD_DOWN;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT))  buttons |= CTRLR_DPAD_LEFT;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT)) buttons |= CTRLR_DPAD_RIGHT;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A))     buttons |= CTRLR_BUTTON_A;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B))     buttons |= CTRLR_BUTTON_B;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START)) buttons |= CTRLR_BUTTON_START;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT))buttons |= CTRLR_BUTTON_NUON;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L))     buttons |= CTRLR_BUTTON_L;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R))     buttons |= CTRLR_BUTTON_R;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X))     buttons |= CTRLR_BUTTON_C_UP;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y))     buttons |= CTRLR_BUTTON_C_LEFT;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2))    buttons |= CTRLR_BUTTON_C_DOWN;
    if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2))    buttons |= CTRLR_BUTTON_C_RIGHT;

    if (port != 0) return buttons;

    // NUANCE_AUTOPRESS=<frames>[,<buttons>]: hold the named buttons (START if
    // none are named; any of start a b left right up down, separated by '+')
    // for ten frames out of every <frames>, so an unattended run gets past
    // title and prompt screens and into a game. For benchmarking and
    // automated checks; nobody plays like this.
    static int autoPress = -1;
    static uint16 autoButtons = 0;
    if (autoPress < 0) {
        const char* const spec = getenv("NUANCE_AUTOPRESS");
        autoPress = spec ? atoi(spec) : 0;
        const char* const names = spec ? strchr(spec, ',') : nullptr;
        if (!names) autoButtons = CTRLR_BUTTON_START;
        else {
            if (strstr(names, "start")) autoButtons |= CTRLR_BUTTON_START;
            if (strstr(names, "left"))  autoButtons |= CTRLR_DPAD_LEFT;
            if (strstr(names, "right")) autoButtons |= CTRLR_DPAD_RIGHT;
            if (strstr(names, "up"))    autoButtons |= CTRLR_DPAD_UP;
            if (strstr(names, "down"))  autoButtons |= CTRLR_DPAD_DOWN;
            if (strstr(names, "+a") || strstr(names, ",a")) autoButtons |= CTRLR_BUTTON_A;
            if (strstr(names, "+b") || strstr(names, ",b")) autoButtons |= CTRLR_BUTTON_B;
        }
    }
    if (autoPress > 10) {
        // NUANCE_AUTOPRESS_START_UNTIL=<frame>: leave START out after that many
        // polls. START gets a run into a game, but in the game it is the pause
        // button, and a run that keeps pressing it measures a game that is
        // paused half the time.
        static const int startUntil = getenv("NUANCE_AUTOPRESS_START_UNTIL") ? atoi(getenv("NUANCE_AUTOPRESS_START_UNTIL")) : 0;
        static int autoPressFrame = 0;
        if ((++autoPressFrame % autoPress) < 10)
            buttons |= (startUntil && autoPressFrame > startUntil) ? (autoButtons & ~CTRLR_BUTTON_START) : autoButtons;
    }
    return buttons;
}

static void context_reset(void)
{
#if defined(NUANCE_GLES)
    log_printf("libretro: GLES context, no loader needed\n");
#else
    glewExperimental = GL_TRUE;
    GLenum glew_err = glewInit();
    // GLEW often reports GLEW_ERROR_NO_GL_VERSION on core/forward-compatible contexts
    // because glGetString(GL_VERSION) is unavailable; the function pointers still load.
    if (glew_err != GLEW_OK && glew_err != 4 /* GLEW_ERROR_NO_GL_VERSION */) {
        log_printf("libretro: glewInit failed: %s\n", glewGetErrorString(glew_err));
        gl_initialized = false;
        return;
    }
    const bool coreProfile = hw_render.context_type == RETRO_HW_CONTEXT_OPENGL_CORE;
    if (coreProfile)
        glGetError(); // GLEW may probe a legacy enum while initializing a core context.
    VideoSetCoreProfile(coreProfile);
    log_printf("libretro: GL context reset OK (GL %s)\n", (const char*)glGetString(GL_VERSION));
#endif

    gl_initialized = true;
    TimingHud::ResetContext();

    // The GL context was just (re)created. RetroArch can call context_reset more
    // than once per session (e.g. it tears down and rebuilds the GL context on a
    // windowed->fullscreen switch, which happens when its primary video driver is
    // Vulkan). All GL object names from the previous context are now dead, so tell
    // the video module to rebuild its textures/shaders; otherwise it keeps the
    // one-time-init guards set and renders with stale handles -> black screen.
    VideoInvalidateGLState();

    // Setup GL state
    glViewport(0, 0, FB_WIDTH, FB_HEIGHT);
#if !defined(NUANCE_GLES)
    // The matrix stack is only still here for the no-shader fallback: the
    // shader path gets the same projection through the u_mvp uniform, and GLES
    // has no fixed-function matrices at all.
    if (!coreProfile) {
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0.0, 1.0, 0.0, 1.0, -1.0, 1.0);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
    }
#endif
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glClearColor(0, 0, 0, 1);
}

static void context_destroy(void)
{
    if (gl_initialized) TimingHud::DestroyContext();
    gl_initialized = false;
    // GL objects die with the context; make sure they are rebuilt after the next
    // context_reset rather than reused with stale handles.
    VideoInvalidateGLState();
}

extern unsigned perfVidSyncTotal;       // video.cpp: game frames drawn
extern "C" __attribute__((visibility("default"))) unsigned nuance_game_frame_count(void) { return perfVidSyncTotal; }
enum { CONTROL_DPAD, CONTROL_STICK, CONTROL_NUON_ANALOG };
static int controlMode = CONTROL_DPAD;
static float spinnerSensitivity = 1.0f; // 1 = full stick is the fastest the game moves the claw
static float spinnerInertia = 0.85f;    // 0 = stops with the stick, 1 = coasts for over a second, 2 = for nearly four; the option's 100% is 0.85
static float spinnerDirection = 1.0f;
struct SpinnerState {
    float flywheelSpeed = 0.0f;
    double mouseOwed = 0.0;
    double turnOwed = 0.0;
    double spinnerCount = 0.0;
    unsigned turnGameFrame = perfVidSyncTotal;
    int spinnerIdleFrames = 1000;

    bool Present() const { return spinnerIdleFrames < 15; }
    void Turn(unsigned port, float x, bool dpadHeld);
    void HandOver(float share, double limit);
    void Apply(unsigned port, ControllerData &pad);
    void ApplyToBus(unsigned port, AriesControllerBus::Input &input);
};
static std::array<SpinnerState, MAX_PLAYERS> spinners;

static float LeftStick(unsigned port, unsigned axis)
{
    return std::clamp(input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, axis) / 32767.0f, -1.0f, 1.0f);
}

// Once a field: the knob follows the stick and the mouse.
void SpinnerState::Turn(unsigned port, float x, bool bDpadHeld)
{
    // Dead zone, then a squared response: half stick is a quarter speed.
    constexpr float deadZone = 0.12f;
    float drive = 0.0f;
    if (x > deadZone || x < -deadZone) {
        const float mag = ((x < 0 ? -x : x) - deadZone) / (1.0f - deadZone);
        drive = (x < 0 ? -1.0f : 1.0f) * mag * mag;
    }

    constexpr float kFullStickCountsPerGameFrame = 14.0f; // just past where the game's response tops out
    const float target = drive * kFullStickCountsPerGameFrame * spinnerSensitivity * spinnerDirection;
    // The weight runs from 0 to 1.7 (the option's 0% to 200%), default 0.85. Past 1 both scales
    // taper (t goes 0 to 1, eased so the last steps change least).
    const float over = spinnerInertia > 1.0f ? (spinnerInertia > 2.0f ? 1.0f : spinnerInertia - 1.0f) : 0.0f;
    const float taper = 1.0f - (1.0f - over) * (1.0f - over);
    if (drive != 0.0f) {
        // Driven: the flywheel is brought up to speed, slower when heavier:
        // all of the gap each frame at 0, 15% of it at 1, 6% at 2.
        const float grip = (spinnerInertia <= 1.0f) ? 1.0f - 0.85f * spinnerInertia : 0.15f - 0.09f * taper;
        flywheelSpeed += (target - flywheelSpeed) * grip;
    } else {
        // Coasting: friction only. The share of its speed the flywheel keeps
        // each frame: 60% to 87% up to 0.7, 94% at 1, and tapering to 97.5%
        // at 2, where it rolls from full speed for nearly four seconds and
        // then stops. A wheel that never stopped would be the truer model
        // and no use for playing.
        const float keep = (spinnerInertia <= 0.0f) ? 0.0f
            : (spinnerInertia <= 0.7f) ? 0.60f + 0.39f * spinnerInertia
            : (spinnerInertia <= 1.0f) ? 0.873f + (spinnerInertia - 0.7f) * (0.94f - 0.873f) / 0.3f
            : 0.94f + 0.035f * taper;
        flywheelSpeed *= keep;
        if (flywheelSpeed > -0.05f && flywheelSpeed < 0.05f)
            flywheelSpeed = 0.0f;
    }

    // With the Nuance BIOS the spinner is only "plugged in" while it is being turned. With a
    // spinner present the game takes it and ignores the d-pad on some screens
    // (choosing the starting level, entering a name for the high-score table),
    // so a controller that always showed one made those screens unusable from
    // the d-pad. The game looks at what the controller has every time it reads
    // it, so the spinner can come and go without the game's "controller
    // configuration has changed" screen. It stays for a quarter of a second
    // after the flywheel stops, so that it does not flicker in and out.
    const float mouseNow = input_state_cb(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X) * 0.25f * spinnerSensitivity * spinnerDirection;
    // The d-pad wins: pressing left or right on it stops the flywheel dead and
    // takes the spinner away at once, so the d-pad is in charge on every screen.
    if (bDpadHeld) {
        flywheelSpeed = 0.0f;
        turnOwed = 0.0;
        mouseOwed = 0.0;
        spinnerIdleFrames = 1000;
    } else if (drive != 0.0f || flywheelSpeed != 0.0f || mouseNow != 0.0f)
        spinnerIdleFrames = 0;
    else if (spinnerIdleFrames < 1000)
        spinnerIdleFrames++;

    // Mouse or trackpad: straight onto the knob, no flywheel of ours.
    if (!bDpadHeld) mouseOwed += mouseNow;
}

// The counts turned since the last time go to the game: `share` of the flywheel's speed, at most `limit`.
void SpinnerState::HandOver(float share, double limit)
{
    turnOwed += flywheelSpeed * share + mouseOwed;
    mouseOwed = 0.0;
    // What the game cannot take in one read is not kept for later: a knob
    // that carried on turning after the hand had stopped would feel wrong.
    turnOwed = std::clamp(turnOwed, -limit, limit);
    const double counts = (double)(long long)turnOwed; // whole counts; the fraction stays owed
    turnOwed -= counts;
    spinnerCount += counts;
}

constexpr uint16 kDpad = CTRLR_DPAD_LEFT | CTRLR_DPAD_RIGHT | CTRLR_DPAD_UP | CTRLR_DPAD_DOWN;

void SpinnerState::Apply(unsigned port, ControllerData &pad)
{
    if (controlMode == CONTROL_DPAD)
        return;
    const float x = LeftStick(port, RETRO_DEVICE_ID_ANALOG_X);
    if (controlMode == CONTROL_NUON_ANALOG) {
        pad.d1.xAxis = (int8)(x * 127.0f);
        pad.d2.yAxis = (int8)(-LeftStick(port, RETRO_DEVICE_ID_ANALOG_Y) * 127.0f);
        return;
    }
    Turn(port, x, (SwapBytes(pad.buttons) & kDpad) != 0);
    const uint32 config = SwapBytes(pad.config);
    if (!(config & CONTROLLER_CHANGED_BIT)) { // not while the game has yet to notice the controller at all
        const uint32 wanted = (uint32)CONTROLLER_STATUS_BIT | KEYBOARD_JOYSTICK_PROPERTIES | (Present() ? CTRLR_QUADSPINNER1 : 0);
        if (config != wanted) pad.config = SwapBytes(wanted);
    }
    if (perfVidSyncTotal != turnGameFrame) {
        turnGameFrame = perfVidSyncTotal;
        HandOver(1.0f, 100.0);
        pad.d5.spinner1 = (int8)(uint8)((long long)spinnerCount & 0xFF);
    }
}

// The Samsung firmware reads the count every field, and the game takes the difference between two of
// its frames. The speed is in counts per frame of a game at 30 frames a second; the limit keeps the
// difference within the counter's 8 bits down to 20 frames a second.
void SpinnerState::ApplyToBus(unsigned port, AriesControllerBus::Input &input)
{
    Turn(port, LeftStick(port, RETRO_DEVICE_ID_ANALOG_X), (input.buttons & kDpad) != 0);
    HandOver(0.5f, 40.0);
    input.spinner = (uint8)((long long)spinnerCount & 0xFF);
}

static bool configScanlines;

static constexpr uint32_t tempestBootCrc = 0x2d3e38d0;
static bool tempest3000Loaded;
static SlotContent slotContent;
static bool slotContentIdentified;

static bool IdentifySlotContent(const std::string &path)
{
    slotContent = {};
    if (!n501Flash.empty()) {
        slotContent.system = SlotContent::SamsungLle;
        slotContent.boot = uint32_t(mz_crc32(MZ_CRC32_INIT, n501Flash.data(), n501Flash.size()));
        slotContent.disc = SamsungMediumIdentity(slotContent.volume);
        return true;
    }
    FILE *boot = fopen(path.c_str(), "rb");
    if (!boot) return false;
    std::array<unsigned char, 32768> buffer;
    mz_ulong crc = MZ_CRC32_INIT;
    size_t bytes = 0;
    for (size_t n; (n = fread(buffer.data(), 1, buffer.size(), boot)) != 0;) {
        crc = mz_crc32(crc, buffer.data(), n);
        bytes += n;
    }
    const bool ok = !ferror(boot) && bytes != 0;
    fclose(boot);
    if (!ok) return false;
    slotContent.boot = uint32_t(crc);
    // Only the Tempest 3000 high score option depends on the title.
    tempest3000Loaded = bytes == 5294842 && crc == tempestBootCrc;
    if (PlayerROM_IsPlayerRunning()) {
        slotContent.system = SlotContent::SamsungHle;
        slotContent.disc = SamsungMediumIdentity(slotContent.volume);
    } else if (!g_ISOPath.empty()) {
        ISO9660Reader disc;
        if (!disc.open(g_ISOPath.c_str()) || !disc.readAt(16, buffer.data(), 2048)) return false;
        slotContent.disc = true;
        slotContent.volume = uint32_t(mz_crc32(MZ_CRC32_INIT, buffer.data(), 2048));
    }
    return true;
}

// Tempest 3000 (USA, Europe) keeps its scores and display text in volatile
// system RAM. Keep Jake Smith's T3KSCR01 layout for existing sidecar files.
namespace t3kScores {
constexpr uint32 kTextAddress = 0x8010C3A0U;
constexpr uint32 kScoresAddress = 0x80113420U;
constexpr size_t kScoresSize = 8 * sizeof(uint32);
constexpr char kMagic[] = "T3KSCR01";
constexpr char kTitle[] = "_^Mtempest 3000/ /^Phigh scorers/ / / /";
constexpr char kInitialText[] =
    "_^Mtempest 3000/ /^Phigh scorers/ / / /"
    "^P1:^N yak           ^M10000     / / /^P2:^A flossie       ^M9000      / / /"
    "^P3:^B shaggy        ^M8000      / / /^P4:^C amber         ^M7000      / / /"
    "^P5:^D copper        ^M6000      / / /^P6:^E beefman       ^M5000      / / /"
    "^P7:^F mooyork       ^M4000      / / /^P8:^G goaty         ^M3000      ";
constexpr size_t kMagicSize = sizeof(kMagic) - 1;
constexpr size_t kTextSize = sizeof(kInitialText) - 1;
constexpr size_t kScoresOffset = kMagicSize + kTextSize;
constexpr unsigned kSaveInterval = 300;
using ScoreFile = std::array<uint8, kScoresOffset + kScoresSize>;
static_assert(kTextSize == 338 && sizeof(ScoreFile) == 378);

enum class ReadResult { Missing, Valid, Rejected };

static std::string savePath;
static ScoreFile lastSaved;
static bool ready;
static bool fileOnDisk;
static unsigned framesUntilSave;

static bool IsScoreText(const uint8* text)
{
    return memcmp(text, kTitle, sizeof(kTitle) - 1) == 0 && !memchr(text, '\0', kTextSize);
}

static ReadResult Read(ScoreFile& file)
{
    FILE* input = fopen(savePath.c_str(), "rb");
    if (!input)
        return errno == ENOENT ? ReadResult::Missing : ReadResult::Rejected;

    const bool complete = fread(file.data(), 1, file.size(), input) == file.size()
                       && fgetc(input) == EOF && !ferror(input);
    fclose(input);
    return complete && memcmp(file.data(), kMagic, kMagicSize) == 0 && IsScoreText(file.data() + kMagicSize)
        ? ReadResult::Valid : ReadResult::Rejected;
}

static void Open(const std::string& path)
{
    savePath = path;
    ready = false;
    fileOnDisk = false;
    if (savePath.empty())
        return;

    const ReadResult result = Read(lastSaved);
    fileOnDisk = result == ReadResult::Valid;
    if (result == ReadResult::Rejected) {
        log_printf("libretro: could not read Tempest 3000 high scores, leaving %s intact\n", savePath.c_str());
        savePath.clear();
    }
}

// The caller holds the emulation thread or has already stopped it.
static bool Capture(ScoreFile& current, bool force)
{
    if (savePath.empty())
        return false;

    uint8* text = &nuonEnv.systemBusDRAM[kTextAddress & SYSTEM_BUS_VALID_MEMORY_MASK];
    uint8* scores = &nuonEnv.systemBusDRAM[kScoresAddress & SYSTEM_BUS_VALID_MEMORY_MASK];
    if (!ready) {
        // Wait until the game has initialized the default table before restoring it.
        if (memcmp(text, kInitialText, kTextSize) != 0)
            return false;
        if (fileOnDisk) {
            memcpy(text, lastSaved.data() + kMagicSize, kTextSize);
            memcpy(scores, lastSaved.data() + kScoresOffset, kScoresSize);
            log_printf("libretro: Tempest 3000 high scores restored from %s\n", savePath.c_str());
        } else {
            memcpy(lastSaved.data(), kMagic, kMagicSize);
            memcpy(lastSaved.data() + kMagicSize, text, kTextSize);
            memcpy(lastSaved.data() + kScoresOffset, scores, kScoresSize);
        }
        ready = true;
        framesUntilSave = kSaveInterval;
        return false;
    }

    if (!force && --framesUntilSave != 0)
        return false;
    framesUntilSave = kSaveInterval;
    if (!IsScoreText(text))
        return false;

    memcpy(current.data(), kMagic, kMagicSize);
    memcpy(current.data() + kMagicSize, text, kTextSize);
    memcpy(current.data() + kScoresOffset, scores, kScoresSize);
    return current != lastSaved;
}

static void Save(const ScoreFile& current)
{
    ScoreFile onDisk;
    const ReadResult result = Read(onDisk);
    const bool unchanged = fileOnDisk ? result == ReadResult::Valid && onDisk == lastSaved
                                      : result == ReadResult::Missing;
    if (!unchanged) {
        log_printf("libretro: Tempest 3000 high-score file changed on disk, leaving %s intact\n", savePath.c_str());
        savePath.clear();
        return;
    }

    if (!WriteLibretroSaveFile(savePath, current.data(), current.size())) {
        log_printf("libretro: could not write Tempest 3000 high scores to %s\n", savePath.c_str());
        return;
    }

    lastSaved = current;
    fileOnDisk = true;
    log_printf("libretro: Tempest 3000 high scores saved to %s\n", savePath.c_str());
}

static void Close()
{
    ScoreFile current;
    if (Capture(current, true))
        Save(current);
    savePath.clear();
}
} // namespace t3kScores

static const char* CoreOption(const char* key, const char* fallback)
{
    retro_variable variable{ key, nullptr };
    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &variable) && variable.value)
        return variable.value;
    return fallback;
}

static void ResetSpinners(unsigned players)
{
    for (unsigned player = 0; player < spinners.size(); ++player)
        if (players & (1u << player)) spinners[player] = {};
}

static void ApplyInputOptions()
{
    ResetSpinners(SetConnectedControllers((unsigned)std::clamp(atoi(CoreOption("nuance_players", "1")), 1, (int)MAX_PLAYERS)));
    extern bool nuonControllerAnnounceAtBoot;
    nuonControllerAnnounceAtBoot = strcmp(CoreOption("nuance_skip_controller_message", "disabled"), "enabled") != 0;
    const char* value = CoreOption("nuance_controller", "d-pad only");
    const int wanted = (!strcmp(value, "analog stick") || !strcmp(value, "spinner")) ? CONTROL_STICK
        : (!strncmp(value, "NUON analog", 11) ? CONTROL_NUON_ANALOG : CONTROL_DPAD);
    // The analog axes are part of the controller. With the Nuance BIOS the quadrature
    // spinner is advertised only while moving so the game still accepts the D-pad.
    // On the controller bus it is always there: the Samsung firmware asks for the kind
    // of pad only when it finds one, and a game stops at a pad that was changed.
    const uint32 properties = KEYBOARD_JOYSTICK_PROPERTIES | (wanted == CONTROL_NUON_ANALOG ? CTRLR_ANALOG1 : 0);
    if (wanted != controlMode || properties != nuonControllerProperties) {
        controlMode = wanted;
        nuonControllerProperties = properties;
        nuonControllerSpinner = wanted == CONTROL_STICK;
        spinners = {};
        for (unsigned player = 0; controller && player < MAX_PLAYERS; ++player) {
            if (PlayerConnected(player)) {
                ControllerData &pad = controller[PlayerSlot(player)];
                pad.d1.xAxis = pad.d2.yAxis = pad.d5.spinner1 = 0;
                pad.config = SwapBytes((uint32)CONTROLLER_CHANGED_BIT | properties);
            }
        }
    }
    const int sensitivity = atoi(CoreOption("nuance_spinner_sensitivity", "100%"));
    const int inertia = atoi(CoreOption("nuance_spinner_inertia", "100%"));
    spinnerSensitivity = std::clamp(sensitivity, 10, 400) / 100.0f;
    spinnerInertia = std::clamp(inertia, 0, 200) / 100.0f * 0.85f;
    spinnerDirection = !strcmp(CoreOption("nuance_spinner_invert", "normal"), "reversed") ? -1.0f : 1.0f;
}

static void ApplyOverlayOptions()
{
    TimingHud::Configure(CoreOption("nuance_timing_overlay", "disabled"));
    samsungPanelOptions.Configure(CoreOption("nuance_n501_display", "off"),
                                 CoreOption("nuance_n501_display_position", "top_right"),
                                 CoreOption("nuance_n501_display_opacity", "80"));
}

// Maximum game frame rate, [MaxFrameRate] in nuance.cfg, as in the official
// core: "config file" keeps the nuance.cfg value, a rate limits every game.
// nuonEnv.Init() reloads nuance.cfg, so the limit is applied again after each
// guest init, possibly on the emulation thread: ApplyVideoOptions reads the
// option on the frontend thread.
static std::string frameRateOption = "config file";
static uint32 configMaxFps; // nuance.cfg [MaxFrameRate] after the last Init()

static void ApplyFrameRateLimit()
{
    if (frameRateOption == "config file") {
        SetVideoFrameRateLimit(configMaxFps);
        return;
    }
    const int fps = atoi(frameRateOption.c_str()); // "unlimited" reads as 0
    SetVideoFrameRateLimit(fps > 0 && fps < 60 ? uint32(fps) : 0);
}

// Call right after nuonEnv.Init().
static void CaptureConfigFrameRate()
{
    configMaxFps = nuonEnv.maxGameFps;
}

// They apply at once: to every disc reader, and to the MPEs from the next field. nuance.cfg's [DiscDriveSpeed],
// [DiscAccessMode], [MpeClock] and [MpeClockScope] are the app's
static void ApplyMachineOptions()
{
    mpeClock = MpeClockFromName(CoreOption("nuance_mpe_clock", "100"));
    mpeClockAllCode = MpeClockAllCodeFromName(CoreOption("nuance_n501_mpe_clock_scope", "game_code_only"));
    discSpeed = DiscSpeedFromName(CoreOption("nuance_disc_drive_speed", "native"));
    discAccessEmulatedDrive = !strcmp(CoreOption("nuance_disc_access_mode", "direct"), "emulated_drive");
}

static void ApplyVideoOptions()
{
#ifdef NUANCE_DVD_PLAYBACK
    nuonEnv.ffmpegVideo = !strcmp(CoreOption("nuance_n501_video_decoder", "hardware"), "ffmpeg");
#endif
    ApplyOverlayOptions();
    const char* scanlines = CoreOption("nuance_scanlines", "config file");
    const bool wanted = !strcmp(scanlines, "config file") ? configScanlines : !strcmp(scanlines, "enabled");
    if (wanted != nuonEnv.bUseCRTshader) {
        nuonEnv.bUseCRTshader = wanted;
        VideoReinstallShaders();
    }
    frameRateOption = CoreOption("nuance_max_fps", "config file");
    ApplyFrameRateLimit();
}

// The keyboard as the DVD player's remote, with the standalone's keys
// (RemoteKey in hal_n501.h, Windows virtual key codes); the digits also on
// the main keyboard.
// The remote's keys are polled in retro_run. Registering a keyboard callback
// tells RetroArch that the core takes the keyboard, so Auto Game Focus set to
// Detect turns Game Focus on and the hotkeys and the keyboard's RetroPad binds
// leave the remote's keys alone.
static void KeyboardEvent(bool, unsigned, uint32_t, uint16_t) {}

static void RequestKeyboard()
{
    static const retro_keyboard_callback callback = { KeyboardEvent };
    environ_cb(RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK, (void*)&callback);
}

// The keys of the standalone app's remote, as Windows virtual-key codes.
static void PollRemoteKeys(uint16 padButtons)
{
    static const struct { unsigned id; int vkey; } keys[] = {
        { RETROK_RETURN, 0x0D }, { RETROK_BACKSPACE, 0x08 }, { RETROK_SPACE, 0x20 },
        { RETROK_HOME, 0x24 }, { RETROK_m, 'M' }, { RETROK_END, 0x23 },
        { RETROK_PAGEUP, 0x21 }, { RETROK_PAGEDOWN, 0x22 }, { RETROK_LEFTBRACKET, 0xDB },
        { RETROK_RIGHTBRACKET, 0xDD }, { RETROK_u, 'U' }, { RETROK_l, 'L' }, { RETROK_g, 'G' },
        { RETROK_i, 'I' }, { RETROK_z, 'Z' }, { RETROK_p, 'P' }, { RETROK_c, 'C' },
        { RETROK_o, 'O' }, { RETROK_j, 'J' }, { RETROK_n, 'N' }, { RETROK_UP, 0x26 }, { RETROK_DOWN, 0x28 },
        { RETROK_LEFT, 0x25 }, { RETROK_RIGHT, 0x27 }, { RETROK_PERIOD, 0xBE }, { RETROK_b, 'B' },
        { RETROK_v, 'V' }, { RETROK_F10, 0x79 }, { RETROK_MINUS, 0xBD }, { RETROK_EQUALS, 0xBB },
        { RETROK_SLASH, 0xBF }, { RETROK_BACKSLASH, 0xDC }, { RETROK_SEMICOLON, 0xBA },
    };
    int held[std::size(keys) + 12];
    unsigned count = 0;
    for (const auto &k : keys)
        if (input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, k.id)) held[count++] = k.vkey;
    // R3 is the player's POWER (AriesBoard.h), as the keyboard's O
    if (PlayerConnected(0) && input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3))
        held[count++] = 'O';
    // L3 is its DISC MENU, as the keyboard's M
    if (PlayerConnected(0) && input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3))
        held[count++] = 'M';
    for (unsigned digit = 0; digit < 10; ++digit)
        if (input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, RETROK_0 + digit) ||
            input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, RETROK_KP0 + digit))
            held[count++] = '0' + int(digit);
    PollPlayerRemoteKeys(held, count, padButtons);
}

static void ApplyFrontendInput(const std::array<uint16, MAX_PLAYERS> &buttons, bool optionsChanged)
{
    if (optionsChanged) {
        ApplyInputOptions();
        ApplyVideoOptions();
        ApplyMachineOptions();
    }
    if (PlayerFirmwareRunning())
        PollRemoteKeys(buttons[0]);
    for (unsigned player = 0; player < buttons.size(); ++player)
        SetGamepadButtons(player, buttons[player]);
    if (nuonEnv.executePlayerFlash) {
        // Players 1 and 2: one pad on each port of the controller bus
        for (unsigned port = 0; port < NUON_GAMEPAD_PORTS; ++port) {
            auto &input = AriesControllerInput(port);
            if (PlayerConnected(port) && controlMode == CONTROL_NUON_ANALOG) {
                auto axis = [&](unsigned id) -> uint8 {
                    const int value = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, id);
                    return uint8((value + 32768) >> 8);
                };
                input.x = axis(RETRO_DEVICE_ID_ANALOG_X);
                input.y = axis(RETRO_DEVICE_ID_ANALOG_Y);
            }
            if (PlayerConnected(port) && controlMode == CONTROL_STICK)
                spinners[port].ApplyToBus(port, input);
        }
        return;
    }
    for (unsigned player = 0; controller && player < buttons.size(); ++player) {
        if (PlayerConnected(player)) {
            ControllerData &pad = controller[PlayerSlot(player)];
            spinners[player].Apply(player, pad);
        }
    }
}

#if defined(USE_A64_JIT) || defined(USE_ASMJIT) || defined(__i386__) || defined(_M_IX86)
#define NUANCE_CORE_CPU_OPTION
#endif

// The labels of the BIOS option, which the notices name too
#define BIOS_GAME_ONLY "Nuance BIOS (Game Only)"
#define BIOS_SAMSUNG_PLAYER "Nuance BIOS + Samsung Player"
#define BIOS_SAMSUNG_N501 "Samsung DVD-N501 (Full Player Experience)"
#define DISC_ACCESS_MODE "Nuance BIOS: Disc Access Mode"
#define PLAYERS_OPTION "Number of controllers connected"
// The default value of the option: the original firmware. Without its dump the content is refused
#define BIOS_DEFAULT "n501"

static void RegisterCoreOptions(retro_environment_t cb)
{
    static retro_core_option_v2_category categories[] = {
        { "system", "System", "Configure emulation and game-specific options." },
        { "video", "Video", "Configure the renderer, frame rate and CRT filter." },
        { "input", "Input", "Configure the NUON controller and spinner." },
        {},
    };
    static retro_core_option_v2_definition options[] = {
        { "nuance_system", "BIOS (Restart)", nullptr,
          "Samsung DVD-N501 runs the original firmware from reset and plays every disc. Nuance BIOS (Game Only) runs NUON games without a dump. Nuance BIOS + Samsung Player runs the player's software on the emulator's BIOS and HAL. The two with the player need nuance/dvd-n501_xaa_ver1.2.nic11 in the system directory; without it Nuance BIOS (Game Only) runs. Restart to apply.",
          nullptr, "system",
          {{ "n501", BIOS_SAMSUNG_N501 }, { "nuon", BIOS_GAME_ONLY }, { "nuon_player", BIOS_SAMSUNG_PLAYER }}, BIOS_DEFAULT },
        // Not shown: the former Firmware Emulation, read once from saved options (ConvertSavedBiosOption)
        { "nuance_n501_firmware", "Firmware Emulation (Former Option)", nullptr,
          "Replaced by BIOS.", nullptr, "system", {{ "lle", "LLE" }, { "hle", "HLE" }}, "lle" },
        { "nuance_n501_video_system", "Samsung DVD-N501: DVD Video System (Restart)", nullptr,
          "PAL enables PAL and NTSC discs and selects 576-line, 50 Hz output on the Samsung player. Not used by Nuance BIOS (Game Only).",
          nullptr, "system", {{ "firmware", "Firmware Default" }, { "pal", "PAL (50 Hz)" }}, "firmware" },
        { "nuance_n501_dvd_region", "Samsung DVD-N501: DVD Region (Restart)", nullptr,
          "Select the Samsung player's DVD-Video region. Region Free enables all DVD regions. Not used by Nuance BIOS (Game Only).",
          nullptr, "system", {{ "firmware", "Firmware Default" }, { "all", "Region Free" },
          { "1", "Region 1 (US, Canada, US Territories)" }, { "2", "Region 2 (Europe, Japan, Middle East, South Africa)" }, { "3", "Region 3 (Southeast Asia, South Korea, Taiwan, Hong Kong)" }, { "4", "Region 4 (Latin America, Caribbean, Oceania)" },
          { "5", "Region 5 (Russia, South Asia, Much of Africa)" }, { "6", "Region 6 (Mainland China)" }, { "7", "Region 7 (Reserved)" }, { "8", "Region 8 (International Airlines and Ships)" }}, "firmware" },
        { "nuance_n501_disc_region", "Samsung DVD-N501: NUON Disc Region (Restart)", nullptr,
          "NUON programs are signed, and the player knows only the key of US and European discs. Auto also starts discs signed for another region, such as Korean ones, and still checks the rest. USA and Europe (Default) keeps the player's own check alone. Allow Foreign Region lets the player load discs from regions other than its own; the program's content is still checked, so a modified program is still refused. Only Samsung DVD-N501 (Full Player Experience) checks the disc.",
          nullptr, "system", {{ "auto", "Auto" }, { "firmware", "USA and Europe (Default)" }, { "allow_foreign", "Allow Foreign Region" }}, "auto" },
        { "nuance_n501_firmware_fixes", "Samsung DVD-N501: Firmware Fixes (Restart)", nullptr,
          "Corrects faults of the Samsung player's own firmware, in memory only: a power on that now and then stops on the logo or on a black screen, a game's start that brings the player back to its menu, and an audio CD that stays silent when it resumes in the pause before a track. Aggressive also corrects the same fault in nine more disc commands, where it has not been seen to do harm. Disabled runs the original code with its faults. Not used by Nuance BIOS (Game Only).",
          nullptr, "system", {{ "enabled", "Enabled (Default)" }, { "aggressive", "Aggressive (All Disc Commands)" }, { "disabled", "Disabled (Original Firmware)" }}, "enabled" },
#ifdef NUANCE_CORE_CPU_OPTION
        { "nuance_cpu_engine", "CPU Engine (Reload Content)", nullptr,
          "Select how the NUON processors execute code. Automatic uses the configured engine; it takes the interpreter where the JIT fails its self-test and, outside Apple silicon, for the Samsung DVD-N501 firmware. Reload content to apply.",
          nullptr, "system",
          {{ "auto", "Automatic" }, { "interpreter", "Interpreter" }, { "jit", "JIT" }}, "auto" },
#endif
        { "nuance_mpe_clock", "MPE Clock (Overclock)", nullptr,
          "Speed of the four NUON processors and of their waits for memory. Video, audio, timers, DMA transfers and the disc drive keep their real speed. Above 100%, games that do not wait for the display (Doom, The Next Tetris) run smoother but also play faster, some games may not start or may misbehave, and the host needs more power. Applies at once.",
          nullptr, "system",
          {{ "100", "100% (Native)" }, { "125", "125%" }, { "150", "150%" }, { "200", "200%" }}, "100" },
        { "nuance_n501_mpe_clock_scope", "Samsung DVD-N501: MPE Clock Scope", nullptr,
          "What MPE Clock speeds up with Samsung DVD-N501 (Full Player Experience). Game Code Only speeds up NUON games and keeps the player's resident firmware at its real speed, so games that stream through it keep working; DVD-Video, Video CDs and audio CDs play at the real speed. All Code (Game + BIOS) speeds up everything, the firmware and those discs too: faster for programs that call it often (Doom), but some games may not start. Applies at once.",
          nullptr, "system",
          {{ "game_code_only", "Game Code Only" }, { "all_code", "All Code (Game + BIOS)" }}, "game_code_only" },
        { "nuance_disc_drive_speed", "Disc Drive Speed", nullptr,
          "How fast the disc drive reads data. Native is the medium's own speed: DVD 1x, CD data 2x; 2x, 4x and 8x multiply it. Immediate delivers data as soon as the game takes it, without seek time. CD audio always plays at 1x.",
          nullptr, "system",
          {{ "native", "Native" }, { "2x", "2x" }, { "4x", "4x" }, { "8x", "8x" }, { "immediate", "Immediate" }}, "native" },
        { "nuance_disc_access_mode", DISC_ACCESS_MODE, nullptr,
          "How the Nuance BIOS reads a game's files. Direct takes them from the file or the disc image, each request on its own. Emulated Drive reads their sectors through the emulated disc drive, one request after another, with its waits. Disc Drive Speed applies to both. Not used by Samsung DVD-N501 (Full Player Experience).",
          nullptr, "system",
          {{ "direct", "Direct (Nuance)" }, { "emulated_drive", "Emulated Drive" }}, "direct" },
        { "nuance_t3k_high_scores", "Tempest 3000: High Score Save Hack", nullptr,
          "Keeps Tempest 3000 (USA, Europe) high scores between sessions. Takes effect when content is loaded.",
          nullptr, "system",
          {{ "disabled", "Disabled" }, { "keep", "Enabled" }}, "disabled" },
        { "nuance_renderer", "Renderer (Reload Content)", nullptr,
          "On macOS, Automatic tries gl first only when it is configured in the frontend. Otherwise it starts with glcore. If neither context is available, Software uses the current frontend driver. Reload content to apply.",
          nullptr, "video",
          {{ "auto", "Automatic" }, { "opengl", "OpenGL" }, { "software", "Software" }}, "auto" },
#ifdef NUANCE_DVD_PLAYBACK
        { "nuance_n501_video_decoder", "Samsung DVD-N501: DVD Video Decoder", nullptr,
          "MPEG Hardware emulates the Samsung player's decoder. FFmpeg is faster and replaces it for the film's pictures only; the firmware still runs menus, sound and subtitles. Not used by Nuance BIOS (Game Only).",
          nullptr, "system", {{ "hardware", "MPEG Hardware" }, { "ffmpeg", "FFmpeg (Faster)" }}, "hardware" },
#endif
        { "nuance_n501_display", "Samsung DVD-N501: Front Display", nullptr,
          "Show the Samsung firmware's front panel at full or half size. Not used by Nuance BIOS (Game Only).", nullptr, "video",
          {{ "off", "OFF" }, { "overlay", "ON (100%)" }, { "overlay_half", "ON (50%)" }}, "off" },
        { "nuance_n501_display_position", "Samsung DVD-N501: Display Position", nullptr,
          "Choose the corner for the front display. Not used by Nuance BIOS (Game Only).", nullptr, "video",
          {{ "top_left", "Top Left" }, { "top_right", "Top Right" }, { "bottom_right", "Bottom Right" },
           { "bottom_left", "Bottom Left" }}, "top_right" },
        { "nuance_n501_display_opacity", "Samsung DVD-N501: Display Background Opacity", nullptr,
          "Adjust the display background while keeping the lit segments opaque. Not used by Nuance BIOS (Game Only).", nullptr, "video",
          {{ "0", "0%" }, { "10", "10%" }, { "20", "20%" }, { "30", "30%" }, { "40", "40%" }, { "50", "50%" }, { "60", "60%" }, { "70", "70%" }, { "80", "80%" }, { "90", "90%" }, { "100", "100%" }}, "80" },
        { "nuance_timing_overlay", "Timing / FPS Overlay", nullptr,
          "Show 61-frame timing averages, actual frontend FPS and estimated processing capacity. NUON counters show completed fields, speed, repeats and measurable game FPS. Auto uses 13 px.",
          nullptr, "video", {{ "disabled", "Off" }, { "auto", "Auto" }, { "11", "On (11 px)" },
          { "12", "On (12 px)" }, { "13", "On (13 px)" }, { "14", "On (14 px)" }}, "disabled" },
        { "nuance_scanlines", "CRT Filter", nullptr,
          "Apply the Nuance CRT shader when using the OpenGL renderer.", nullptr, "video",
          {{ "config file", "Configuration File" }, { "enabled", "Enabled" }, { "disabled", "Disabled" }}, "config file" },
        { "nuance_max_fps", "Maximum game frame rate", nullptr,
          "Caps how fast every game draws. Configuration File uses [MaxFrameRate] in nuance.cfg. Not used by Samsung DVD-N501 (Full Player Experience).",
          nullptr, "video",
          {{ "config file", "Configuration File" }, { "unlimited", "Unlimited" }, { "30", "30 FPS" },
           { "24", "24 FPS" }, { "20", "20 FPS" }, { "15", "15 FPS" }}, "config file" },
        { "nuance_controller", "Controller Profile Type", nullptr,
          "Use the D-pad, emulate a spinner with the left stick or mouse, or use the native NUON analog axes. With Samsung DVD-N501 (Full Player Experience) the spinner is always connected: Tempest 3000 then takes only the spinner, not the D-pad, for the starting level and the initials.", nullptr, "input",
          {{ "d-pad only", "D-Pad" }, { "analog stick", "Spinner (Stick or Mouse)" },
           { "NUON analog stick (not for Tempest 3000)", "NUON Analog Stick" }}, "d-pad only" },
        { "nuance_players", PLAYERS_OPTION, nullptr,
          "Set how many controllers are plugged into the player. Players 2 to 4 use ports 2 to 4; the third and fourth controllers are on a multi-controller adapter in the first port. Samsung DVD-N501 (Full Player Experience) takes up to 2, one on each port, and its firmware slows games down with the second. Applies at once. Controls > Port > Device Type > None still unplugs a controller.",
          nullptr, "input", {{ "1", "1" }, { "2", "2" }, { "3", "3" }, { "4", "4" }}, "1" },
        { "nuance_skip_controller_message", "Skip Controller Change Message", nullptr,
          "Report connected controllers as already present at boot. Takes effect at the next boot.",
          nullptr, "input", {{ "disabled", "Disabled" }, { "enabled", "Enabled" }}, "disabled" },
        { "nuance_n501_remote", "Samsung DVD-N501: Infrared Remote (Restart)", nullptr,
          "The Samsung firmware counts the player's infrared remote as a controller, in the first entry of the list that games read, so a game that counts controllers sees one more: Merlin Racing offers a second player with one gamepad. Not Connected leaves that entry empty, as with the Nuance BIOS. The remote's keys still work the player. Takes effect at Restart.",
          nullptr, "input", {{ "connected", "Connected (Default)" }, { "not_connected", "Not Connected" }}, "connected" },
        { "nuance_spinner_sensitivity", "Spinner Sensitivity", nullptr,
          "Adjust spinner movement from the analog stick and mouse.", nullptr, "input",
          {{ "100%" }, { "10%" }, { "20%" }, { "30%" }, { "40%" }, { "50%" }, { "60%" }, { "70%" },
           { "80%" }, { "90%" }, { "110%" }, { "120%" }, { "130%" }, { "150%" }, { "200%" }, { "300%" }, { "400%" }}, "100%" },
        { "nuance_spinner_inertia", "Spinner Inertia", nullptr,
          "Adjust how long the spinner coasts after releasing the analog stick.", nullptr, "input",
          {{ "100%" }, { "0%" }, { "10%" }, { "20%" }, { "30%" }, { "40%" }, { "50%" }, { "60%" },
           { "70%" }, { "80%" }, { "90%" }, { "110%" }, { "120%" }, { "130%" }, { "150%" }, { "175%" }, { "200%" }}, "100%" },
        { "nuance_spinner_invert", "Spinner Direction", nullptr,
          "Reverse the spinner direction for both the analog stick and mouse.", nullptr, "input",
          {{ "normal", "Normal" }, { "reversed", "Reversed" }}, "normal" },
        {},
    };
    unsigned version = 0;
    if (cb(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version) && version >= 2) {
        retro_core_options_v2 registration{ categories, options };
        cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &registration);
        retro_core_option_display formerOption{ "nuance_n501_firmware", false };
        cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &formerOption);
        return;
    }

    static retro_variable legacy[] = {
        { "nuance_system", "BIOS (Restart); n501|nuon|nuon_player" },
        { "nuance_n501_video_system", "Samsung DVD-N501: DVD Video System (Restart); firmware|pal" },
        { "nuance_n501_dvd_region", "Samsung DVD-N501: DVD Region (Restart); firmware|all|1|2|3|4|5|6|7|8" },
        { "nuance_n501_disc_region", "Samsung DVD-N501: NUON Disc Region (Restart); auto|firmware|allow_foreign" },
        { "nuance_n501_firmware_fixes", "Samsung DVD-N501: Firmware Fixes (Restart); enabled|aggressive|disabled" },
        { "nuance_n501_remote", "Samsung DVD-N501: Infrared Remote (Restart); connected|not_connected" },
#ifdef NUANCE_DVD_PLAYBACK
        { "nuance_n501_video_decoder", "Samsung DVD-N501: DVD Video Decoder; hardware|ffmpeg" },
#endif
#ifdef NUANCE_CORE_CPU_OPTION
        { "nuance_cpu_engine", "CPU Engine (Reload Content); auto|interpreter|jit" },
#endif
        { "nuance_mpe_clock", "MPE Clock (Overclock); 100|125|150|200" },
        { "nuance_n501_mpe_clock_scope", "Samsung DVD-N501: MPE Clock Scope; game_code_only|all_code" },
        { "nuance_disc_drive_speed", "Disc Drive Speed; native|2x|4x|8x|immediate" },
        { "nuance_disc_access_mode", DISC_ACCESS_MODE "; direct|emulated_drive" },
        { "nuance_renderer", "Renderer (Reload Content); auto|opengl|software" },
        { "nuance_scanlines", "CRT Filter; config file|enabled|disabled" },
        { "nuance_controller", "Controller Profile Type; d-pad only|analog stick|NUON analog stick (not for Tempest 3000)" },
        { "nuance_players", PLAYERS_OPTION "; 1|2|3|4" },
        { "nuance_skip_controller_message", "Skip Controller Change Message; disabled|enabled" },
        { "nuance_spinner_sensitivity", "Spinner Sensitivity; 100%|10%|20%|30%|40%|50%|60%|70%|80%|90%|110%|120%|130%|150%|200%|300%|400%" },
        { "nuance_spinner_inertia", "Spinner Inertia; 100%|0%|10%|20%|30%|40%|50%|60%|70%|80%|90%|110%|120%|130%|150%|175%|200%" },
        { "nuance_spinner_invert", "Spinner Direction; normal|reversed" },
        { "nuance_n501_display", "Samsung DVD-N501: Front Display; off|overlay|overlay_half" },
        { "nuance_n501_display_position", "Samsung DVD-N501: Display Position; top_right|top_left|bottom_right|bottom_left" },
        { "nuance_n501_display_opacity", "Samsung DVD-N501: Display Background Opacity; 80|0|10|20|30|40|50|60|70|90|100" },
        { "nuance_timing_overlay", "Timing / FPS Overlay; disabled|auto|11|12|13|14" },
        { "nuance_max_fps", "Maximum game frame rate; config file|unlimited|30|24|20|15" },
        { "nuance_t3k_high_scores", "Tempest 3000: High Score Save Hack; disabled|keep" },
        {},
    };
    cb(RETRO_ENVIRONMENT_SET_VARIABLES, legacy);
}

// --- Libretro API ---

// The names that Quick Menu -> Controls shows: the pad's buttons and, with the Samsung player on port 1,
// what its firmware does with them. L3 and R3 are keys of the remote (PollRemoteKeys).
static void SetInputDescriptors(retro_environment_t cb, bool player)
{
    static const struct { unsigned id; const char *pad, *player; } buttons[] = {
        { RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up", "D-Pad Up (Up)" },
        { RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down", "D-Pad Down (Down)" },
        { RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left", "D-Pad Left (Left)" },
        { RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right", "D-Pad Right (Right)" },
        { RETRO_DEVICE_ID_JOYPAD_A, "A", "A (Enter)" },
        { RETRO_DEVICE_ID_JOYPAD_B, "B", "B (Return)" },
        { RETRO_DEVICE_ID_JOYPAD_START, "Start", "Start (Play/Pause)" },
        { RETRO_DEVICE_ID_JOYPAD_SELECT, "NUON", "NUON (Menu, Select+L+R: Open/Close)" },
        { RETRO_DEVICE_ID_JOYPAD_L, "L Shoulder", "L (Select+L: Display)" },
        { RETRO_DEVICE_ID_JOYPAD_R, "R Shoulder", "R (Select+R: Setup Menu)" },
        { RETRO_DEVICE_ID_JOYPAD_X, "C-Up", "C-Up (Next Chapter)" },
        { RETRO_DEVICE_ID_JOYPAD_Y, "C-Left", "C-Left (Search Back)" },
        { RETRO_DEVICE_ID_JOYPAD_L2, "C-Down", "C-Down (Prev Chapter)" },
        { RETRO_DEVICE_ID_JOYPAD_R2, "C-Right", "C-Right (Search Fwd)" },
    };
    static std::array<retro_input_descriptor, MAX_PLAYERS * std::size(buttons) + 3> desc;
    desc = {};
    size_t count = 0;
    for (unsigned port = 0; port < MAX_PLAYERS; ++port)
        for (const auto &button : buttons)
            desc[count++] = { port, RETRO_DEVICE_JOYPAD, 0, button.id, player && port == 0 ? button.player : button.pad };
    if (player) {
        desc[count++] = { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Disc Menu" };
        desc[count++] = { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "DVD Power" };
    }
    cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, desc.data());
}

void retro_set_environment(retro_environment_t cb)
{
    environ_cb = cb;
    struct retro_log_callback logging;
    if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging))
        log_cb = logging.log;
    bool no_game = true;
    cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
    RegisterCoreOptions(cb);

    static const retro_controller_description gamepad[] = {{"NUON Gamepad", RETRO_DEVICE_JOYPAD}};
    static const retro_controller_info ports[] = {{gamepad, 1}, {gamepad, 1}, {gamepad, 1}, {gamepad, 1}, {nullptr, 0}};
    static_assert(std::size(ports) == MAX_PLAYERS + 1, "a port for each player");
    cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void *)ports);

    SetInputDescriptors(cb, true);
}

void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t) {}
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { input_poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_state_cb = cb; }

unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_get_system_info(struct retro_system_info *info)
{
    memset(info, 0, sizeof(*info));
    info->library_name = "Nuance";
    info->library_version = "0.6.7";
    info->valid_extensions = "run|cof|nuon|cd|iso|img|chd|m3u";
    info->need_fullpath = true;
    info->block_extract = false; // let RetroArch extract ZIPs for us
}

static double VideoTargetHz()
{
    const auto period = VideoFieldPeriodUs();
    // BIOS integer microseconds truncate the nominal 50 or 60 Hz interval.
    return period == 1000000u / VIDEO_HZ ? double(VIDEO_HZ) : 1000000.0 / period;
}

static double reportedTargetHz = VIDEO_HZ;
static unsigned reportedHeight = FB_HEIGHT;
static unsigned reportedAudioRate = 32000;
static unsigned OutputAudioRate()
{
    // The board's audio DMA: always in LLE, while the player's PE runs in HLE
    if (!n501Flash.empty() || PlayerDrivesAriesDevices()) return AriesAudioRate();
    if (samsungHleSelectedAtLoad) {
#ifdef NUANCE_DVD_PLAYBACK
        if (DvdPresentation::IsPlaying()) return 32000;
#endif
        if (nuonEnv.nuonAudioPlaybackRate) return nuonEnv.nuonAudioPlaybackRate;
        if (PlayerROM_IsPlayerRunning()) return SamsungDriveCd() ? 44100 : AriesAudioDma::Rate;
    }
    return 32000;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
    info->geometry.base_width = FB_WIDTH;
    info->geometry.base_height = reportedHeight = FB_HEIGHT;
    info->geometry.max_width = FB_WIDTH;
    info->geometry.max_height = ALLOCATED_TEXTURE_HEIGHT;
    info->geometry.aspect_ratio = 4.0f / 3.0f;
    info->timing.fps = game_loaded ? VideoTargetHz() : double(VIDEO_HZ);
    info->timing.sample_rate = OutputAudioRate();
}

static void RegisterDiskControl(bool player);

void retro_init(void)
{
    log_printf("libretro: retro_init start\n");
    SetEngineLogHandlers(libretro_log_info, EngineLogLine);

    SetSamsungBoardNotice(FirmwareNotice);
    SetEngineNoticeHandler(QueueNotice);
    // The player's settings are the board's EEPROM, in one settings file (PrepareSamsungSettings)
    n501BoardSettings = true;
    fflush(stderr);
    // Before the content: the frontend gives the disc to start with
    RegisterDiskControl(true);
    // Defer heavy init to retro_load_game
    log_printf("libretro: retro_init done\n");
    fflush(stderr);
}

void retro_deinit(void)
{
    TimingHud::Shutdown();
    CancelStateResume();
    StopEmuThread();
    onMissingCommDevice = nullptr;
    n501Flash.clear();
    ClearSamsungMedia();
    if (game_loaded) SetFrameClock(false);
    fastForward = false;
#ifdef NUANCE_DVD_PLAYBACK
    DvdPresentation::Stop();
#endif
    t3kScores::Close();
    if (!nuonEnv.flashEEPROM.SaveIfChanged())
        log_printf("libretro: could not write flash save\n");
    log_printf("libretro: retro_deinit\n");
    InstallGuestFiles({});
    MediaResetForReload();
    CleanupArchives();
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
    if (port >= MAX_PLAYERS)
        return;
    ResetSpinners(SetGamepadPort(port, device == RETRO_DEVICE_JOYPAD || device == RETRO_DEVICE_ANALOG));
}

static void InitGuestWithSelectedEngine(bool bootMiniBios)
{
    // A previous content's explicit engine must not become Automatic's default.
    const CompilerOptions defaults;
    nuonEnv.compilerOptions.bAllowCompile = defaults.bAllowCompile;
    nuonEnv.compilerOptions.bArm64NativeCode = defaults.bArm64NativeCode;
    nuonEnv.Init(bootMiniBios);

#if !defined(USE_A64_JIT) || !defined(__APPLE__)
    // Full firmware execution has been validated with the Apple ARM64 backend only: elsewhere
    // Automatic runs the Samsung firmware with the interpreter, as its info text says; CPU Engine
    // JIT runs the JIT, as selected.
    if (!bootMiniBios
#ifdef NUANCE_CORE_CPU_OPTION
        && strcmp(CoreOption("nuance_cpu_engine", "auto"), "jit")
#endif
        ) {
        nuonEnv.compilerOptions.bAllowCompile = false;
        nuonEnv.compilerOptions.bArm64NativeCode = false;
        log_printf("libretro: CPU engine: Interpreter\n");
        return;
    }
#endif
#ifdef NUANCE_CORE_CPU_OPTION
    const char* engine = CoreOption("nuance_cpu_engine", "auto");
    if (!strcmp(engine, "interpreter") || !strcmp(engine, "jit")) {
        const bool jit = !strcmp(engine, "jit");
        nuonEnv.compilerOptions.bAllowCompile = jit;
#ifdef USE_A64_JIT
        nuonEnv.compilerOptions.bArm64NativeCode = jit;
#endif
    }
#endif
#ifdef USE_A64_JIT
    // The Arm64 emitter is opt-in. When asked for, prove on this machine that
    // generated code can be written, made executable and run before any game
    // code depends on it; otherwise stay with the interpreter.
    if (const char* const chain = getenv("NUANCE_A64_CHAIN"))
        a64ChainPackets = (unsigned)atoi(chain);
    if (const char* const v = getenv("NUANCE_A64_IRAM_THRESHOLD"))
        a64IramThreshold = (unsigned)atoi(v);
    if (const char* const v = getenv("NUANCE_A64_SLOT_BRANCHES"))
        a64CompileSlotBranches = (unsigned)atoi(v);
    if (const char* const v = getenv("NUANCE_A64_NESTED_BRANCHES"))
        a64CompileNested = (unsigned)atoi(v);
    if (const char* const v = getenv("NUANCE_A64_SLOT_ALWAYS"))
        a64CompileSlotAlways = (unsigned)atoi(v);
    if (const char* const v = getenv("NUANCE_A64_SLOT_MEMORY"))
        a64CompileSlotMemory = (unsigned)atoi(v);
    if (const char* const v = getenv("NUANCE_A64_LINK_BLOCKS"))
        a64LinkBlocks = (unsigned)atoi(v);
    a64PerfSampleInterpreted = getenv("NUANCE_PERF") != nullptr;
    if (const char* const v = getenv("NUANCE_A64_RECOMPILE_MARKED"))
        a64RecompileMarked = (unsigned)atoi(v);
    if (nuonEnv.compilerOptions.bArm64NativeCode) {
        char selfTest[256];
        const bool passed = A64_JitSelfTest(selfTest, sizeof(selfTest));
        log_printf("libretro: Arm64 JIT self-test: %s\n", selfTest);
        if (!passed) {
            // Only Automatic gets here: LoadContent refuses CPU Engine JIT on such a machine
            nuonEnv.compilerOptions.bArm64NativeCode = false;
            static bool told;
            if (!told) QueueNotice("JIT not supported on this machine (self-test failed): CPU Engine Automatic uses the Interpreter");
            told = true;
        } else if (const char* const diffTest = getenv("NUANCE_A64_DIFFTEST")) {
            // <trials>[,<seed>]: check the emitter against the interpreter on random code.
            unsigned trials = 0, seed = 1;
            sscanf(diffTest, "%u,%u", &trials, &seed);
            A64_DiffTest(trials, seed);
        }
    } else {
        log_printf("libretro: Arm64 JIT off\n");
    }
#endif

    log_printf("libretro: CPU engine: %s\n", nuonEnv.compilerOptions.CanCompile() ? "JIT" : "Interpreter");
}

// Recreate the guest while retaining the mounted image, its save namespace
// and the frontend's renderer and input configuration.
static void ResetGuest(bool bootMiniBios = true, bool preserveExternalRam = false)
{
    CancelStateResume();
#ifdef NUANCE_DVD_PLAYBACK
    DvdPresentation::Stop();
#endif
    InstallGuestFiles({});
    MediaResetForReload();
    nuonEnv.CloseAudio();
    VideoReset();
    controller = nullptr;
    spinners = {};
    StartNewClockEpoch();
    lastWorkerFieldUs = 0;
    nuonEnv.MPE3wait_fieldCounter = 0;
    if (!bootMiniBios && !preserveExternalRam) {
        // Cold board reset: apply the same CPU selection as a new game.
        InitGuestWithSelectedEngine(false);
    } else {
        // A guest reset keeps the engine already selected for this content.
        const bool allowCompile = nuonEnv.compilerOptions.bAllowCompile;
        const bool arm64Native = nuonEnv.compilerOptions.bArm64NativeCode;
        nuonEnv.Init(bootMiniBios, preserveExternalRam);
        nuonEnv.compilerOptions.bAllowCompile = allowCompile;
        nuonEnv.compilerOptions.bArm64NativeCode = arm64Native;
    }
    configScanlines = nuonEnv.bUseCRTshader;
    CaptureConfigFrameRate();
    ApplyFrameRateLimit();
    ApplyMachineOptions();
}

static bool LoadMountedProgram()
{
    g_ISOPrefix = mountedBootPrefix;
    const char* path = mountedBootPath.c_str();
    if (!nuonEnv.mpe[3].LoadNuonRomFile(path) && !nuonEnv.mpe[3].LoadCoffFile(path))
        return false;
    nuonEnv.SetDVDBaseFromFileName(path);
    return true;
}

static bool LoadContent(std::string path, bool restarting);
static void UnloadContent(bool releaseRenderer);
static void SwitchSamsungPlayerOff(const char *before);

// Set while content loads: the selected BIOS needs the Samsung firmware's dump and there is none, so
// Nuance BIOS (Game Only) runs, with a notice. The only fallback; the saved option stays.
static bool samsungFlashMissing = false;

// Nuance BIOS + Samsung Player (HLE): the emulator's BIOS and HAL under the firmware's PE and player
static bool HleSelected()
{
    return !samsungFlashMissing && !strcmp(CoreOption("nuance_system", BIOS_DEFAULT), "nuon_player");
}

// The player runs: Nuance BIOS + Samsung Player (HLE) or Samsung DVD-N501 (LLE, from reset)
static bool SamsungSystemSelected()
{
    return HleSelected() || (!samsungFlashMissing && !strcmp(CoreOption("nuance_system", BIOS_DEFAULT), "n501"));
}

// Options saved before the single BIOS option: System Samsung DVD-N501 with Firmware Emulation HLE
// becomes Nuance BIOS + Samsung Player. The former option goes back to its default, so it counts once.
static void ConvertSavedBiosOption()
{
    if (strcmp(CoreOption("nuance_n501_firmware", "lle"), "hle")) return;
    if (!strcmp(CoreOption("nuance_system", BIOS_DEFAULT), "n501")) {
        retro_variable bios{ "nuance_system", "nuon_player" };
        if (!environ_cb(RETRO_ENVIRONMENT_SET_VARIABLE, &bios)) {
            log_printf("libretro: saved Firmware Emulation HLE not converted: the frontend does not let the core set options\n");
            return;
        }
        log_printf("libretro: saved options converted to BIOS: " BIOS_SAMSUNG_PLAYER "\n");
    }
    retro_variable former{ "nuance_n501_firmware", "lle" };
    environ_cb(RETRO_ENVIRONMENT_SET_VARIABLE, &former);
}

static bool PalProfileSelected()
{
    return SamsungSystemSelected() && !strcmp(CoreOption("nuance_n501_video_system", "firmware"), "pal");
}

static uint16 SelectedDvdRegion()
{
    const char* value = CoreOption("nuance_n501_dvd_region", "firmware");
    if (!strcmp(value, "all")) return 0xff;
    if (*value >= '1' && *value <= '8' && !value[1]) return uint16(1u << (*value - '1'));
    return 0;
}

static N501PlayerSettings SelectedPlayerSettings()
{
    N501PlayerSettings settings;
    if (SamsungSystemSelected()) {
        settings.regionMask = SelectedDvdRegion();
        settings.pal = PalProfileSelected();
        const char* discRegion = CoreOption("nuance_n501_disc_region", "auto");
        settings.discAccept = !strcmp(discRegion, "firmware") ? 0 : !strcmp(discRegion, "allow_foreign") ? 2 : 1;
        const char* fixes = CoreOption("nuance_n501_firmware_fixes", "enabled");
        settings.fixes = !strcmp(fixes, "disabled") ? 0 : !strcmp(fixes, "aggressive") ? 2 : 1;
        settings.remote = strcmp(CoreOption("nuance_n501_remote", "connected"), "not_connected") != 0;
    }
    return settings;
}

static std::string SamsungFlashPath()
{
    const char* system = nullptr;
    environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system);
    return system && *system ? std::string(system) + "/nuance/dvd-n501_xaa_ver1.2.nic11" : std::string();
}

static void CheckSamsungFlash()
{
    samsungFlashMissing = false;
    if (!SamsungSystemSelected()) return;
    FILE *file = fopen(SamsungFlashPath().c_str(), "rb");
    samsungFlashMissing = !file;
    if (file) fclose(file);
}

static std::string SamsungEepromPath()
{
    const char* system = nullptr;
    environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system);
    return system && *system ? std::string(system) + "/nuance/dvd-n501_xaa_ver1.2.nic5" : std::string();
}

// A notification in RetroArch's overlay, with the same text in the log. "Not supported" notices
// are brief (3 s); messages that name a file to put somewhere stay longer.
static void Notice(retro_log_level level, const char *text, unsigned durationMs = 3000)
{
    log_printf("libretro: %s\n", text);
    unsigned version = 0;
    if (environ_cb(RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION, &version) && version >= 1) {
        retro_message_ext message{text, durationMs, level >= RETRO_LOG_ERROR ? 2u : 1u, level,
                                  RETRO_MESSAGE_TARGET_OSD, RETRO_MESSAGE_TYPE_NOTIFICATION, -1};
        if (environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &message)) return;
    }
    retro_message message{text, (durationMs * 60 + 999) / 1000};
    environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
}

// "<function> not supported with BIOS: Nuance BIOS (Game Only)"
static void NoticeNotSupported(const char *function, const char *bios)
{
    char text[256];
    snprintf(text, sizeof(text), "%s not supported with BIOS: %s", function, bios);
    Notice(RETRO_LOG_WARN, text);
}

// The options that apply only to the Samsung player: changed while a NUON game runs, they are
// said to be not supported, once per change
static const struct { const char *key, *label; } samsungOnlyOptions[] = {
    { "nuance_n501_video_system", "DVD Video System" },
    { "nuance_n501_dvd_region", "DVD Region" }, { "nuance_n501_disc_region", "NUON Disc Region" },
    { "nuance_n501_firmware_fixes", "Firmware Fixes" }, { "nuance_n501_remote", "Infrared Remote" },
    { "nuance_n501_video_decoder", "DVD Video Decoder" },
    { "nuance_n501_display", "Front Display" }, { "nuance_n501_display_position", "Display Position" },
    { "nuance_n501_display_opacity", "Display Background Opacity" },
};
// The opposite: not used by the original firmware, whose BIOS reads through the drive
static std::string discAccessModeValue;
static std::string playersValue;
static std::string samsungOnlyValues[sizeof(samsungOnlyOptions) / sizeof(samsungOnlyOptions[0])];
static bool samsungSystemAtLoad;

static void CaptureSamsungOnlyOptions()
{
    for (size_t i = 0; i < std::size(samsungOnlyOptions); ++i)
        samsungOnlyValues[i] = CoreOption(samsungOnlyOptions[i].key, "");
    discAccessModeValue = CoreOption("nuance_disc_access_mode", "");
    playersValue = CoreOption("nuance_players", "");
}

// The Samsung firmware talks to one controller on each port of the controller bus
static void NoticePlayersOnBus()
{
    const int players = atoi(CoreOption("nuance_players", "1"));
    if (!nuonEnv.executePlayerFlash || players <= (int)NUON_GAMEPAD_PORTS) return;
    const std::string function = std::string(PLAYERS_OPTION ": ") + std::to_string(players);
    NoticeNotSupported(function.c_str(), BIOS_SAMSUNG_N501);
}

static void NoticeSamsungOnlyOptions()
{
    for (size_t i = 0; i < std::size(samsungOnlyOptions); ++i) {
        const char *value = CoreOption(samsungOnlyOptions[i].key, "");
        if (samsungOnlyValues[i] == value) continue;
        samsungOnlyValues[i] = value;
        if (samsungSystemAtLoad) continue;
        const std::string function = std::string("Samsung DVD-N501: ") + samsungOnlyOptions[i].label;
        NoticeNotSupported(function.c_str(), BIOS_GAME_ONLY);
    }
    const char *access = CoreOption("nuance_disc_access_mode", "");
    if (discAccessModeValue != access) {
        discAccessModeValue = access;
        if (nuonEnv.executePlayerFlash) NoticeNotSupported(DISC_ACCESS_MODE, BIOS_SAMSUNG_N501);
    }
    const char *players = CoreOption("nuance_players", "");
    if (playersValue != players) {
        playersValue = players;
        NoticePlayersOnBus();
    }
}

// The frontend offers the same slots for a disc whatever the BIOS option is
static void NoticeOtherSlot(uint32_t saved, uint32_t running)
{
    static const char *const names[] = { BIOS_GAME_ONLY, BIOS_SAMSUNG_PLAYER, BIOS_SAMSUNG_N501 };
    const std::string function = std::string("Save State from ") + names[saved];
    NoticeNotSupported(function.c_str(), names[running]);
}

// Missing or wrong files, and the board's own notices
static void FirmwareNotice(const char *text)
{
    Notice(RETRO_LOG_ERROR, text, 5000);
}

static bool ReadSamsungFlash(std::vector<uint8> &image)
{
    if (ReadSamsungFlash(SamsungFlashPath(), image) == SamsungFlashRead::Ok) return true;
    FirmwareNotice("Samsung DVD-N501: incorrect NIC11 flash image (expected XAA v1.2).");
    return false;
}

// Disc Control: the content's discs, one or those of an .m3u, and those the frontend adds. An index past
// the last one is the empty tray. The disc in the drive changes when the player closes its tray.
static std::string contentPath; // the .m3u, or the disc itself: it names the save files
static SamsungDiscList discList;
static unsigned initialDisc;
static std::string initialDiscPath;

// The disc to start with: the first one, or the one the frontend remembers
static bool OpenContent(const std::string &path)
{
    contentPath = path;
    if (!discList.Open(path)) {
        const std::string text = "No disc in " + path.substr(path.find_last_of("/\\") + 1);
        Notice(RETRO_LOG_ERROR, text.c_str(), 5000);
        return false;
    }
    if (initialDisc >= discList.discs.size() || discList.discs[initialDisc] != initialDiscPath) initialDisc = 0;
    return true;
}

static unsigned DiscIndex()
{
    return discList.Index();
}

static std::string DiscPath(unsigned index)
{
    return discList.Path(index);
}

static void SetLoadedDisc(unsigned index)
{
    const std::string path = DiscPath(index);
    SamsungSetDiscNumber(path, path.empty() ? ~0u : index);
    initialDisc = index;
}

static void NoticeNotADisc(const std::string &path)
{
    const std::string text = "Not a disc for the player: " + path.substr(path.find_last_of("/\\") + 1);
    Notice(RETRO_LOG_ERROR, text.c_str(), 5000);
}

static bool SelectDisc(unsigned index)
{
    if (discList.Select(index)) return true;
    if (SamsungTrayReportedOpen()) NoticeNotADisc(DiscPath(std::min(index, discList.Count())));
    return false;
}

static bool ReplaceDisc(unsigned index, const retro_game_info *game)
{
    if (index >= discList.discs.size() || !SamsungTrayReportedOpen()) return false;
    const unsigned current = DiscIndex();
    if (game && game->path) {
        uint32 volume;
        if (!SamsungDiscIdentity(game->path, volume)) {
            NoticeNotADisc(game->path);
            // The place add_image_index made for it
            if (discList.discs[index].empty()) discList.discs.erase(discList.discs.begin() + index);
            return false;
        }
        discList.discs[index] = game->path;
        return index != current || SelectDisc(index);
    }
    discList.discs.erase(discList.discs.begin() + index);
    if (current < index) return true;
    return SelectDisc(current == index ? unsigned(discList.discs.size()) : current - 1);
}

static bool CopyDiscText(const std::string &text, char *out, size_t size)
{
    if (text.empty() || !out || !size) return false;
    snprintf(out, size, "%s", text.c_str());
    return true;
}

static retro_disk_control_ext_callback playerDiskControl = {
    SamsungTraySetEjectState,
    SamsungTrayReportedOpen,
    DiscIndex,
    SelectDisc,
    [] { return discList.Count(); },
    ReplaceDisc,
    [] { discList.discs.emplace_back(); return true; },
    [](unsigned index, const char *path) {
        initialDisc = index;
        initialDiscPath = path ? path : "";
        return true;
    },
    [](unsigned index, char *path, size_t size) { return CopyDiscText(DiscPath(index), path, size); },
    [](unsigned index, char *label, size_t size) { return CopyDiscText(discList.Label(index), label, size); }
};

// Only the player has a tray: without it the frontend gets an interface that does nothing
static void RegisterDiskControl(bool player)
{
    unsigned version = 0;
    if (!environ_cb(RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION, &version)) version = 0;
    static retro_disk_control_ext_callback none;
    retro_disk_control_ext_callback *control = player ? &playerDiskControl : &none;
    // The older structure is the first part of this one
    environ_cb(version ? RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE : RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, control);
}

static void LoadSamsungSettings()
{
    const char *system = nullptr;
    if (!environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system)) system = nullptr;
    LoadSamsungSettings(system);
}

// The player's settings file, which both firmware emulations read and write: the firmware's name with
// .nv, in nuance/ in the frontend's save directory, or beside the firmware without one. The first start
// makes it from the .nic5, which is never written, or without a valid one from the factory settings.
static std::string SamsungSettingsPath()
{
    const char *save = nullptr;
    if (!environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &save)) save = nullptr;
    if (save && *save) return std::string(save) + "/nuance/dvd-n501_xaa_ver1.2.nic11.nv";
    const std::string firmware = SamsungFlashPath();
    return firmware.empty() ? std::string() : firmware + ".nv";
}

static void PrepareSamsungSettings()
{
    const std::string file = SamsungSettingsPath();
    switch (N501PrepareSettingsFile(file, SamsungEepromPath())) {
    case N501SettingsFile::Kept:
        break;
    case N501SettingsFile::FromImage:
        log_printf("libretro: Samsung DVD-N501: player settings made from the .nic5 in %s\n", file.c_str());
        break;
    case N501SettingsFile::Factory:
        log_printf("libretro: Samsung DVD-N501: player settings made in %s\n", file.c_str());
        Notice(RETRO_LOG_WARN, "Samsung DVD-N501: no valid nuance/dvd-n501_xaa_ver1.2.nic5, factory settings in use.", 5000);
        break;
    case N501SettingsFile::Unusable: {
        const std::string text = "Samsung DVD-N501: player settings file " + file + " not usable, settings not saved.";
        Notice(RETRO_LOG_WARN, text.c_str(), 5000);
        break;
    }
    }
}

// Init reads the BIOS files and nuance.cfg from the working directory.
static void EnterSystemDirectory()
{
    const char* sysDir = nullptr;
    environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &sysDir);
    if (!sysDir) return;
    const std::string dir = std::string(sysDir) + "/nuance";
    if (access((dir + "/bios.cof").c_str(), F_OK) == 0) {
        chdir(dir.c_str());
        log_printf("libretro: bios dir: %s\n", dir.c_str()); fflush(stderr);
    }
}

// The comm bus requests that the BIOS start leaves; one that waits for an MPE stays for the first field.
static void DrainStartupCommRequests()
{
    for (uint32 before = nuonEnv.pendingCommRequests + 1; nuonEnv.pendingCommRequests && nuonEnv.pendingCommRequests < before;) {
        before = nuonEnv.pendingCommRequests;
        DoCommBusController();
    }
}

static void ResetSamsungPlayer(bool chipReset = false)
{
    const uint32 debugConfig = BeginSamsungBoardReset(chipReset, frontendContentPath, n501Flash);
    if (!chipReset) {
        EnterSystemDirectory();
        ApplyInputOptions();
    }
    const bool crtFilter = nuonEnv.bUseCRTshader;
    ResetGuest(false, chipReset);
    FinishSamsungBoardReset(chipReset, debugConfig);
    // A chip reset can come on the emulation thread: it keeps what the options have set.
    if (chipReset) nuonEnv.bUseCRTshader = crtFilter;
    else ApplyVideoOptions();
    emuThreadWanted = false;
    // Fast-forward goes on through the reset, and it runs on the frame clock
    SetFrameClock(fastForward);
}

void retro_reset(void)
{
    if (!game_loaded)
        return;
    // Restart is the player's POWER off and on: the firmware stores its settings first
    SwitchSamsungPlayerOff("restart");

    CheckSamsungFlash();
    // The disc on the tray goes in with the restart
    const unsigned disc = PlayerFirmwareRunning() ? DiscIndex() : initialDisc;
    if (PlayerFirmwareRunning()) frontendContentPath = DiscPath(disc);
    const bool runningSamsung = !n501Flash.empty();
    if (samsungHleSelectedAtLoad || HleSelected() || SamsungSystemSelected() != runningSamsung || n501Settings != SelectedPlayerSettings()) {
        if (LoadContent(frontendContentPath, true)) {
            SetLoadedDisc(disc);
            retro_system_av_info av{};
            retro_get_system_av_info(&av);
            environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av);
        }
        return;
    }
    StopEmuThread();
    if (runningSamsung) {
        ResetSamsungPlayer();
        SetLoadedDisc(disc);
        return;
    }
    const std::string scoresPath = t3kScores::savePath;
    t3kScores::Close();
    if (!nuonEnv.flashEEPROM.SaveIfChanged())
        log_printf("libretro: could not write flash save during restart\n");
    nuonEnv.flashEEPROM.Reset();
    ResetGuest();

    bRun = LoadMountedProgram();
    tempest3000Loaded = false;
    slotContentIdentified = bRun && IdentifySlotContent(mountedBootPath);
    ApplyVideoOptions();
    ApplyInputOptions();
    if (!bRun) {
        log_printf("libretro: could not restart %s\n", mountedBootPath.c_str());
        Notice(RETRO_LOG_ERROR, "Nuance: Could not restart the mounted content.", 4000);
        return;
    }

    t3kScores::Open(scoresPath);
    nuonEnv.mpe[3].Go();
    DrainStartupCommRequests();
    log_printf("libretro: restarted mounted program %s\n", mountedBootPath.c_str());
}

static bool RequestHardwareContext(retro_hw_context_type type, unsigned major, unsigned minor)
{
    hw_render = {};
    hw_render.context_type = type;
    hw_render.version_major = major;
    hw_render.version_minor = minor;
    hw_render.context_reset = context_reset;
    hw_render.context_destroy = context_destroy;
    hw_render.bottom_left_origin = true;
    hw_render.cache_context = true;

    if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render)) {
        log_printf("libretro: frontend rejected OpenGL context type %d\n", type);
        return false;
    }
    return true;
}

static bool RequestOpenGLContext(bool forceOpenGL)
{
#if defined(NUANCE_GLES)
    // The pixel textures require sized formats and two channels from ES 3.
    (void)forceOpenGL;
    return RequestHardwareContext(RETRO_HW_CONTEXT_OPENGLES3, 3, 0);
#else
    auto preferred = RETRO_HW_CONTEXT_DUMMY;
    // Frontends can report a driver preference even if they cannot switch.
    const bool canSwitch = environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);
    const bool noPreference = preferred == RETRO_HW_CONTEXT_DUMMY;

#if defined(__APPLE__)
    // RetroArch can switch to glcore with a legacy context when gl isn't
    // configured. Only try OpenGL 2.1 if the frontend actually reports gl.
    if (preferred == RETRO_HW_CONTEXT_OPENGL) {
        const bool accepted = RequestHardwareContext(RETRO_HW_CONTEXT_OPENGL, 2, 1);
        if (accepted || forceOpenGL)
            return accepted;
    }
    if (noPreference || preferred == RETRO_HW_CONTEXT_OPENGL_CORE || canSwitch)
        return RequestHardwareContext(RETRO_HW_CONTEXT_OPENGL_CORE, 3, 2);
#else
    if (preferred == RETRO_HW_CONTEXT_OPENGL || noPreference) {
        if (RequestHardwareContext(RETRO_HW_CONTEXT_OPENGL, 2, 1))
            return true;
        return (canSwitch || noPreference) && RequestHardwareContext(RETRO_HW_CONTEXT_OPENGL_CORE, 3, 2);
    }

    // A legacy request from Vulkan can select glcore with the wrong profile.
    if (preferred == RETRO_HW_CONTEXT_OPENGL_CORE ||
        (canSwitch && (preferred == RETRO_HW_CONTEXT_VULKAN || forceOpenGL)))
        return RequestHardwareContext(RETRO_HW_CONTEXT_OPENGL_CORE, 3, 2);
#endif

    log_printf("libretro: keeping frontend driver (preferred context %d)\n", preferred);
    return false;
#endif
}

static bool SelectVideoRenderer()
{
    const char* choice = CoreOption("nuance_renderer", "auto");
    const bool forceSoftware = !strcmp(choice, "software");
    const bool requireOpenGL = !strcmp(choice, "opengl");
    useSoftwareVideo = false;
    softwareFallbackNoticePending = false;
    if (!forceSoftware) {
        if (RequestOpenGLContext(requireOpenGL)) {
            log_printf("libretro: video renderer: OpenGL%s\n",
                       hw_render.context_type == RETRO_HW_CONTEXT_OPENGL_CORE ? " Core" : "");
            return true;
        }
        if (requireOpenGL) {
            Notice(RETRO_LOG_WARN, "Renderer OpenGL not supported with the frontend's video driver");
            return false;
        }
        softwareFallbackNoticePending = true;
    }

    useSoftwareVideo = true;
    auto format = RETRO_PIXEL_FORMAT_XRGB8888;
    softwareXrgb8888 = environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format);
    log_printf("libretro: video renderer: Software (%s)\n", softwareXrgb8888 ? "XRGB8888" : "0RGB1555");
    return true;
}

static bool LoadContent(std::string path, bool restarting)
{
#if defined(NUANCE_CORE_CPU_OPTION) && defined(USE_A64_JIT)
    // CPU Engine JIT is used as selected or not at all
    if (!strcmp(CoreOption("nuance_cpu_engine", "auto"), "jit")) {
        char selfTest[256];
        if (!A64_JitSelfTest(selfTest, sizeof(selfTest))) {
            log_printf("libretro: Arm64 JIT self-test: %s\n", selfTest);
            Notice(RETRO_LOG_WARN, "CPU Engine JIT not supported on this machine (self-test failed)");
            return false;
        }
    }
#endif
    std::vector<uint8> flash;
    CheckSamsungFlash();
    if (samsungFlashMissing) {
        const bool player = !strcmp(CoreOption("nuance_system", BIOS_DEFAULT), "nuon_player");
        log_printf("libretro: no Samsung firmware dump: %s\n", SamsungFlashPath().c_str());
        Notice(RETRO_LOG_WARN, player ? BIOS_SAMSUNG_PLAYER " requires a BIOS dump. Using BIOS: " BIOS_GAME_ONLY
                                      : "Samsung DVD-N501 requires a BIOS dump. Using BIOS: " BIOS_GAME_ONLY, 5000);
    }
    const bool hle = HleSelected();
    if (SamsungSystemSelected()) {
        // The same image and the same check in LLE and HLE; HLE boots the player from the file
        if (!ReadSamsungFlash(flash)) return false;
        if (hle) flash.clear();
    } else if (path.empty()) {
        NoticeNotSupported("Start without a disc", BIOS_GAME_ONLY);
        return false;
    }
    if (!flash.empty() && !path.empty() && !OpenPlayerDisc(path)) {
        NoticeNotSupported("Program without a disc", BIOS_SAMSUNG_N501);
        return false;
    }
    if (restarting) StopEmuThread();
    if (!nuonEnv.flashEEPROM.SaveIfChanged()) {
        log_printf("libretro: could not write previous flash save\n");
        return false;
    }

    if (SamsungSystemSelected()) PrepareSamsungSettings();
    else n501SettingsFile.clear();
    PlayerPowerOn();
    samsungSystemAtLoad = SamsungSystemSelected();
    SetInputDescriptors(environ_cb, samsungSystemAtLoad);
    CaptureSamsungOnlyOptions();
    if (restarting) UnloadContent(false);
    frontendContentPath = path;
    samsungHleSelectedAtLoad = hle;
    // With the Samsung firmware the keyboard is the player's remote
    if (SamsungSystemSelected()) RequestKeyboard();
    RegisterDiskControl(SamsungSystemSelected());
    n501Settings = SelectedPlayerSettings();
    n501PalRaster = n501Settings.pal;
    nuonEnv.playerROMFile = hle ? SamsungFlashPath() : std::string();
    nuonEnv.playerEEPROMFile = hle ? SamsungEepromPath() : std::string();
    log_printf("libretro: loading %s\n", path.c_str()); fflush(stderr);
    if (!restarting && !SelectVideoRenderer())
        return false;

    static bool cpuTablesInitialized = false;
    if (!cpuTablesInitialized) {
        init_supported_CPU_extensions();
        GenerateMirrorLookupTable();
        GenerateSaturateColorTables();
        cpuTablesInitialized = true;
    }

    if (!flash.empty()) {
        n501Flash.swap(flash);
        LoadSamsungSettings();
        ResetSamsungPlayer();
        NoticePlayersOnBus();
        slotContentIdentified = IdentifySlotContent({});
        game_loaded = true;
        reportedTargetHz = VideoTargetHz();
        reportedAudioRate = OutputAudioRate();
        return true;
    }
    // Find game file
    log_printf("libretro: ResolveGameFile(%s)...\n", path.c_str()); fflush(stderr);
    std::string gamePath;
    // HLE: the drive takes a CD as LLE does, a data CD (Doom) too, which the player reads itself
    auto cd = hle && !path.empty() ? OpenPlayerDisc(path).cd : nullptr;
    if (cd) {
        PlayerROM_SetDisc(path, std::move(cd));
        gamePath = SamsungFlashPath();
    } else if (path.empty()) {
        PlayerROM_SetDisc({});
        gamePath = SamsungFlashPath();
    } else {
        gamePath = ResolveGameFile(path.c_str());
        if (hle && !gamePath.empty() && !g_ISOPath.empty()) {
            PlayerROM_SetDisc(g_ISOPath);
            gamePath = SamsungFlashPath();
        }
    }
    log_printf("libretro: ResolveGameFile returned: '%s'\n", gamePath.c_str()); fflush(stderr);
    if (!SamsungSystemSelected()) {
        // Nuance BIOS (Game Only) plays NUON games only: the DVD player's discs are refused, never sent elsewhere
        const char *kind = gamePath.empty() ? PlayerOnlyDiscKind(path.c_str())
                         : IsEnhancedMovieProgram(gamePath) ? "NUON Enhanced DVD" : nullptr;
        if (kind) {
            const std::string function = std::string(kind) + " Playback";
            NoticeNotSupported(function.c_str(), BIOS_GAME_ONLY);
            CleanupArchives();
            g_ISOPath.clear();
            g_ISOPrefix.clear();
            return false;
        }
    }
    if (gamePath.empty()) {
        const size_t slash = path.find_last_of("/\\");
        const std::string text = "No NUON program found in " + path.substr(slash == std::string::npos ? 0 : slash + 1);
        Notice(RETRO_LOG_ERROR, text.c_str(), 5000);
        CleanupArchives();
        return false;
    }

    log_printf("libretro: game file found: %s\n", gamePath.c_str()); fflush(stderr);

    // Initialize emulator
    EnterSystemDirectory();
    // Also check build directory (for development)
    if (access("bios.cof", F_OK) != 0) {
        // Try the directory containing the core library
        std::string soDir;
#ifdef _WIN32
        HMODULE hm = nullptr;
        char modPath[MAX_PATH];
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)(void*)retro_init, &hm) &&
            GetModuleFileNameA(hm, modPath, sizeof(modPath))) {
            soDir = modPath;
            size_t pos = soDir.find_last_of("/\\");
            if (pos != std::string::npos) soDir = soDir.substr(0, pos);
            else soDir.clear();
        }
#else
        Dl_info dl_info;
        if (dladdr((void*)retro_init, &dl_info) && dl_info.dli_fname) {
            soDir = dl_info.dli_fname;
            size_t pos = soDir.rfind('/');
            if (pos != std::string::npos) soDir = soDir.substr(0, pos);
            else soDir.clear();
        }
#endif
        if (!soDir.empty() && access((soDir + "/bios.cof").c_str(), F_OK) == 0) {
            chdir(soDir.c_str());
            log_printf("libretro: bios dir (from core lib): %s\n", soDir.c_str()); fflush(stderr);
        }
    }

    // Without the BIOS files InitBios() carries on with nothing loaded and
    // the first game crashes (iPad, #84): say which files go where instead
    static const char* const bios_files[] = { "bios.cof", "minibios.cof", "minibiosX.cof" };
    for (const char* f : bios_files) {
        if (access(f, F_OK) != 0) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Nuance: %s is missing. Put bios.cof, minibios.cof and minibiosX.cof in the system folder's nuance/ subfolder.", f);
            Notice(RETRO_LOG_ERROR, msg, 10000);
            CleanupArchives();
            g_ISOPath.clear();
            g_ISOPrefix.clear();
            return false;
        }
    }

    log_printf("libretro: nuonEnv.Init()...\n"); fflush(stderr);
    StartNewClockEpoch();
    lastWorkerFieldUs = 0;
    nuonEnv.MPE3wait_fieldCounter = 0;
    VideoReset();
    controller = nullptr;
    spinners = {};
    ApplyInputOptions();
    const char* saveDir = nullptr;
    environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &saveDir);
    std::string contentName = contentPath.empty() ? "Samsung DVD-N501" : contentPath;
    const size_t slash = contentName.find_last_of("/\\");
    if (slash != std::string::npos) contentName.erase(0, slash + 1);
    const size_t dot = contentName.find_last_of('.');
    if (dot != std::string::npos && dot > 0) contentName.resize(dot);
    char workingDir[4096];
    const std::string legacyFlash = std::string(getcwd(workingDir, sizeof(workingDir)) ? workingDir : ".") + "/FlashEEPROM.bin";
    const std::string savePrefix = saveDir && *saveDir ? std::string(saveDir) + "/" + contentName : std::string();
    const std::string flashPath = savePrefix.empty() ? legacyFlash : savePrefix + ".nuonsave";
    if (!nuonEnv.flashEEPROM.UseSaveFile(flashPath.c_str(), legacyFlash.c_str()))
        log_printf("libretro: flash save could not be read; leaving it intact\n");
    InitGuestWithSelectedEngine(true);
    configScanlines = nuonEnv.bUseCRTshader;
    CaptureConfigFrameRate();
    SetVideoFrameRateLimit(0);
    ApplyMachineOptions(); // after Init, which reads nuance.cfg
    log_printf("libretro: nuonEnv.Init() done\n"); fflush(stderr);


    // Load game
    nuonEnv.playerROMFile = hle ? SamsungFlashPath() : std::string();
    nuonEnv.playerEEPROMFile = hle ? SamsungEepromPath() : std::string();
    bool ok = nuonEnv.mpe[3].LoadNuonRomFile(gamePath.c_str());
    if (!ok) ok = nuonEnv.mpe[3].LoadCoffFile(gamePath.c_str());
    if (!ok) {
        log_printf("libretro: failed to load %s\n", gamePath.c_str());
        nuonEnv.flashEEPROM.DiscardSaveFile();
        CleanupArchives();
        g_ISOPath.clear();
        g_ISOPrefix.clear();
        return false;
    }

    mountedBootPath = gamePath;
    mountedBootPrefix = g_ISOPrefix;
    tempest3000Loaded = false;
    slotContentIdentified = IdentifySlotContent(gamePath);
    const bool keepHighScores = tempest3000Loaded && !savePrefix.empty()
        && strcmp(CoreOption("nuance_t3k_high_scores", "disabled"), "keep") == 0;
    t3kScores::Open(keepHighScores ? savePrefix + ".hiscores" : std::string());
    ApplyVideoOptions();
    nuonEnv.SetDVDBaseFromFileName(gamePath.c_str());
    for(int i=0;i<4;i++) log_printf("libretro: mpe%d inten1=%08X inten2sel=%u intsrc=%08X intctl=%08X mpectl=%08X\n", i, nuonEnv.mpe[i].inten1, nuonEnv.mpe[i].inten2sel, nuonEnv.mpe[i].intsrc, nuonEnv.mpe[i].intctl, nuonEnv.mpe[i].mpectl); fflush(stderr);
    nuonEnv.mpe[3].Go();
    // Process any pending comm requests from BIOS init before starting emulation
    DrainStartupCommRequests();
    bRun = true;
    game_loaded = true;
    reportedTargetHz = VideoTargetHz();
    reportedAudioRate = OutputAudioRate();

    {
        bool bWantThread = false;
#ifdef USE_A64_JIT
        bWantThread = nuonEnv.compilerOptions.CanCompile();
#endif
        if (const char* const choice = getenv("NUANCE_EMU_THREAD"))
            bWantThread = (atoi(choice) != 0);
        // Started by the first retro_run, not here: a host that only loads a
        // game (the differential test's) never needs it.
        emuThreadWanted = bWantThread;
        lastWorkerFieldUs = 0;
        SetFrameClock(emuThreadWanted);
    }

    log_printf("libretro: game loaded successfully\n");
    return true;
}

bool retro_load_game(const struct retro_game_info *game)
{
    slotNoRoomNoticed = false;
    ConvertSavedBiosOption();
    if (!OpenContent(game && game->path ? game->path : "")) return false;
    if (!LoadContent(DiscPath(initialDisc), false)) return false;
    SetLoadedDisc(initialDisc);
    return true;
}

bool retro_load_game_special(unsigned, const struct retro_game_info*, size_t) { return false; }

static void UnloadContent(bool releaseRenderer)
{
    CancelStateResume();
    StopEmuThread();
    if (game_loaded) SetFrameClock(false);
    fastForward = false;
#ifdef NUANCE_DVD_PLAYBACK
    DvdPresentation::Stop();
#endif
    t3kScores::Close();
    if (!nuonEnv.flashEEPROM.SaveIfChanged())
        log_printf("libretro: could not write flash save\n");
    bRun = false;
    game_loaded = false;
    controller = nullptr;
    slotContentIdentified = false;
    tempest3000Loaded = false;
    SetVideoFrameRateLimit(0);
    n501Flash.clear();
    ClearSamsungMedia();
    onMissingCommDevice = nullptr;
    frontendContentPath.clear();
    if (releaseRenderer && !useSoftwareVideo && gl_initialized)
        VideoCleanup();
    nuonEnv.CloseAudio();
    InstallGuestFiles({});
    MediaResetForReload();
    PE_Reset();
    PlayerROM_Reset();
    PlayerROM_SetDisc({});
    samsungHleSelectedAtLoad = false;
    n501Settings = {};
    n501PalRaster = false;
    CleanupArchives();
    g_ISOPath.clear();
    g_ISOPrefix.clear();
    mountedBootPath.clear();
    mountedBootPrefix.clear();
}

// The Samsung player stores its settings only when switched off: before its content closes or restarts,
// the core presses POWER and runs the player until it is off (AriesBoard.h), at most 10 s of machine time.
static void SwitchSamsungPlayerOff(const char *before)
{
    if (!game_loaded || !PlayerFirmwareRunning() || PlayerSwitchedOff()) return;
    StopEmuThread();
    const uint64 start = useconds_since_start();
    const bool stored = SwitchPlayerOffBeforeClose([] {
        MachineFieldOptions options;
        options.fastForward = true; // as fast as the host runs it
        options.fastClockRate = 1000.0;
        return RunMachineField(options) == MachineFieldEnd::Field;
    }, 10.0);
    log_printf("libretro: Samsung DVD-N501 switched off before %s in %.2f s of host time%s\n", before,
               (useconds_since_start() - start) / 1e6, stored ? "" : ", its settings not stored");
}

void retro_unload_game(void)
{
    SwitchSamsungPlayerOff("close");
    UnloadContent(true);
}

static bool WorkerStopRequested()
{
    return workerRequest.load(std::memory_order_relaxed) == WorkerRequest::Stop;
}

// A disc player that the host cannot run in real time: its fields take longer
// than the frontend's frames. retro_run then returns on time in the middle of a
// field, shows the last picture again, and gives what a finished field leaves of
// the frame to the next one. Set only while the worker is idle; 0 otherwise.
static uint64 playerBudgetUs = 0;

// Of each frontend frame, the host time left for what the frontend does outside
// retro_run (shaders, display): it grows while calls come later than the frame
// rate asks for and shrinks while they are on time.
static struct FrontendReserve {
    double us = 2000;
    uint64 lastCallUs = 0; // 0: the call before was not of a late player
    void Called(uint64 nowUs, double periodUs)
    {
        const double lateUs = double(nowUs - lastCallUs) - periodUs;
        if (lastCallUs && lateUs < 4 * periodUs) // longer: a pause
            us = std::clamp(us + std::clamp(lateUs, -1000.0, 1000.0) / 8 - 1, 500.0, periodUs / 2);
        lastCallUs = nowUs;
    }
} frontendReserve;

// Run the machine up to the next video field. The frontend and the
// dedicated worker use the same field boundary.
static void RunEmulation(const bool bThreaded)
{
    MachineFieldOptions options;
    options.threaded = bThreaded;
    options.fastForward = fastForward;
    options.fastClockRate = fastClockRate;
    options.stopRequested = bThreaded ? WorkerStopRequested : nullptr;
    options.playerBudgetUs = playerBudgetUs;
    if (RunMachineField(options) == MachineFieldEnd::SystemReset)
        ResetSamsungPlayer(true);
}

// The frontend requests one field and waits for its completion. The worker
// stays idle throughout rendering, audio delivery and any frontend pause.
static void EmuThreadMain()
{
#if defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    for (;;) {
        workerRequest.wait(WorkerRequest::Idle);
        if (workerRequest.load() == WorkerRequest::Stop) return;

        const uint64 now = useconds_since_start();
        const uint64 fieldPeriod = VideoFieldPeriodUs();
        // Include ordinary presentation time in the paced clock. After a
        // missed field, resume at the saved guest time without a timer burst.
        if (lastWorkerFieldUs && now >= lastWorkerFieldUs && now - lastWorkerFieldUs < fieldPeriod)
            AdvanceFrameClock(now - lastWorkerFieldUs);
        SetFrameClock(false);
        RunEmulation(true);
        SetFrameClock(true);
        lastWorkerFieldUs = useconds_since_start();

        auto expected = WorkerRequest::Field;
        workerRequest.compare_exchange_strong(expected, WorkerRequest::Idle);
        workerRequest.notify_all();
    }
}

static void RunWorkerField()
{
    if (!emuThreaded) {
        workerRequest.store(WorkerRequest::Idle);
        lastWorkerFieldUs = 0;
        emuThread = std::thread(EmuThreadMain);
        emuThreaded = true;
        log_printf("libretro: emulation runs on its own thread\n");
    }
    workerRequest.store(WorkerRequest::Field);
    workerRequest.notify_one();
    workerRequest.wait(WorkerRequest::Field);
}

static void StopEmuThread()
{
    if (!emuThreaded) return;
    workerRequest.store(WorkerRequest::Stop);
    workerRequest.notify_all();
    emuThread.join();
    emuThreaded = false;
    lastWorkerFieldUs = 0;
}

// A frontend that quits without unloading the game (RetroArch's Quit menu
// item calls exit()) would otherwise reach the destructor of a std::thread
// that is still running, which aborts the process. This object is defined
// after the emulation's own globals, so it is destroyed, and the thread
// stopped, before they are.
static struct EmuThreadAtExit {
    ~EmuThreadAtExit()
    {
        StopEmuThread();
        t3kScores::Close();
        if (!nuonEnv.flashEEPROM.SaveIfChanged())
            fprintf(stderr, "libretro: could not write flash save\n");
    }
} emuThreadAtExit;

#if defined(USE_A64_JIT) && NUANCE_PERF_COUNTERS
// NUANCE_PERF in a NUANCE_PERF_COUNTERS build: each MPE's busiest start
// addresses (native blocks and interpreted packets) and whether each is in a
// wait loop by the Dolphin/Supermodel rule: a branch back to the loop's head
// within 24 packets, whose body (the packets from the head to the branch and
// its delay slots) stores nothing and calls nothing. The loop is found by
// walking the instruction cache from the address and from the branch target;
// the disassembly decides what a packet does. Only for measuring.
static bool A64WaitLoopWalk(MPE &mpe, uint32 from, uint32 to, unsigned delaySlots, unsigned &packets, bool &stores, bool &calls)
{
    char text[1024];
    uint32 a = from;
    unsigned after = 0;
    for (unsigned n = 0; n < 32; n++) {
        bool valid;
        const InstructionCacheEntry *e = mpe.instructionCache->FindInstructionCacheEntry(a, valid);
        if (!valid || e->pcexec != a) return false;
        mpe.PrintInstructionCachePacket(text, sizeof(text), *e);
        packets++;
        if (strstr(text, "st_") || strstr(text, "push")) stores = true;
        if (strstr(text, "jsr") || strstr(text, "BIOS:")) calls = true;
        if (a == to || after) { if (after++ == delaySlots) return true; }
        a = e->pcroute; // the next packet in memory
    }
    return false;
}

static void A64ReportWaitLoops(double secs)
{
    for (unsigned m = 0; m < 4; m++) {
        A64PcPackets top[8];
        unsigned long long total = 0;
        const unsigned n = A64_TopPcs(m, top, 8, &total);
        if (!total) continue;
        MPE &mpe = nuonEnv.mpe[m];
        unsigned long long pure = 0;
        std::string list;
        for (unsigned k = 0; k < n; k++) {
            // Walk from the address to the first branch back to it or before it.
            char text[1024], line[160];
            uint32 a = top[k].address, head = 0, branch = 0;
            unsigned slots = 0;
            for (unsigned p = 0; p < 24 && !head; p++) {
                bool valid;
                const InstructionCacheEntry *e = mpe.instructionCache->FindInstructionCacheEntry(a, valid);
                if (!valid || e->pcexec != a) break;
                mpe.PrintInstructionCachePacket(text, sizeof(text), *e);
                for (const char *b : {"bra ", "jmp "}) {
                    const char *at = strstr(text, b);
                    const char *dollar = at ? strchr(at, '$') : nullptr;
                    if (!dollar || dollar - at > 16) continue;
                    const uint32 target = (uint32)strtoul(dollar + 1, nullptr, 16);
                    if (target <= a && target + 0x100 >= top[k].address && target <= top[k].address + 0x100) {
                        head = target; branch = a;
                        slots = strstr(dollar, ", nop") ? 0 : 2;
                    }
                }
                a = e->pcroute; // the next packet in memory
            }
            const char *kind = "no loop";
            unsigned packets = 0;
            if (head) {
                bool stores = false, calls = false;
                if (!A64WaitLoopWalk(mpe, head, branch, slots, packets, stores, calls)) kind = packets < 32 ? "loop, body not all in the cache" : "loop over 32 packets";
                else if (calls) kind = "loop with calls";
                else if (stores) kind = "loop with stores";
                else { kind = "wait loop"; pure += top[k].packets; }
            }
            snprintf(line, sizeof(line), "%s%08X %.1f%% %s", k ? "; " : "", top[k].address, 100.0 * top[k].packets / total, kind);
            list += line;
            if (head) {
                snprintf(line, sizeof(line), " %08X-%08X (%u packets)", head, branch, packets);
                list += line;
            }
        }
        log_printf("libretro: perf: MPE%u %.0f packets/s; in wait loops (top 8 addresses) %.1f%%: %s\n", m, total / secs, 100.0 * pure / total, list.c_str());
    }
}
#endif

void retro_run(void)
{
    if (!game_loaded) return;
    const bool measure = TimingHud::Enabled();
    const auto stamp = [measure]() -> uint64_t {
        return measure ? std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count() : 0;
    };
    const auto runStart = stamp();
    const uint64 callStartUs = useconds_since_start();
    TimingHud::FrameTimes times{};

    if (softwareFallbackNoticePending) {
        softwareFallbackNoticePending = false;
        Notice(RETRO_LOG_WARN, "OpenGL not supported by the frontend's video driver: Renderer Automatic uses Software");
    }
    {
        std::vector<std::string> notices;
        {
            std::lock_guard<std::mutex> lock(engineNoticeLock);
            notices.swap(engineNotices);
        }
        for (const std::string &text : notices)
            Notice(RETRO_LOG_WARN, text.c_str());
    }

    // Input
    input_poll_cb();
    std::array<uint16, MAX_PLAYERS> buttons{};
    for (unsigned player = 0; player < buttons.size(); ++player)
        if (PlayerConnected(player))
            buttons[player] = GetInputButtons(player);
    static bool optionsPending = false; // the picture of a loaded state comes first
    bool optionsChanged = false;
    environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &optionsChanged);
    if (optionsChanged) NoticeSamsungOnlyOptions();
    optionsPending |= optionsChanged;
    bool frontendFastForward = false;
    if (!environ_cb(RETRO_ENVIRONMENT_GET_FASTFORWARDING, &frontendFastForward))
        frontendFastForward = false;
    const bool frontendLoads = framesSinceFrontendLoad < FRONTEND_LOAD_FRAMES;
    if (framesSinceFrontendLoad < FRONTEND_LOAD_FRAMES) ++framesSinceFrontendLoad;
    const bool requestedFastForward = frontendFastForward || frontendLoads;
    const bool presentSavedPicture = stateResume == StateResume::PresentSavedPicture;
    if (stateResume == StateResume::ResumeClock) {
        SetFrameClock(requestedFastForward || emuThreadWanted);
        stateResume = StateResume::Running;
    }
    if (requestedFastForward != fastForward) {
        StopEmuThread();
        if (!presentSavedPicture) SetFrameClock(requestedFastForward || emuThreadWanted);
        fastForward = requestedFastForward;
    }
    if (fastForward && !frontendFastForward) {
        fastClockRate = 0.0;
    } else if (fastForward) {
        retro_throttle_state throttle{};
        fastClockRate = environ_cb(RETRO_ENVIRONMENT_GET_THROTTLE_STATE, &throttle) &&
            throttle.mode == RETRO_THROTTLE_FAST_FORWARD && throttle.rate >= 0
            ? throttle.rate / VideoTargetHz() : 1.0;
    }
    if (!presentSavedPicture) {
        ApplyFrontendInput(buttons, optionsPending);
        optionsPending = false;
    }
    // POWER in standby: the player starts again, as at power on
    if (TakePlayerPowerOn()) {
        retro_reset();
        if (!game_loaded) return;
    }

    // NUANCE_PERF=1 in the environment: every 300 frames, log how many packets
    // each MPE executed per second of wall time. The one number that says how
    // fast the CPU emulation is, whatever the game happens to be drawing.
    static const bool perf_enabled = getenv("NUANCE_PERF") != nullptr;
    static uint64 perf_last_time = useconds_since_start();
    static unsigned perf_frames = 0;
    if (perf_enabled && ++perf_frames == 300) {
        const uint64 now = useconds_since_start();
        const double secs = (double)(now - perf_last_time) / 1e6;
        static unsigned lastSyncs, lastFlips;
        const unsigned syncs = perfVidSyncCalls - lastSyncs;
        const unsigned flips = perfVidChangeBaseCalls - lastFlips;
        lastSyncs = perfVidSyncCalls;
        lastFlips = perfVidChangeBaseCalls;
        // VidSync: how often the game asks for the next frame, and how many
        // 60 Hz fields it asks to wait each time. 60 divided by the second is
        // the frame rate the game is aiming for; the first falls short of
        // that when the emulation cannot keep up.
        log_printf("libretro: perf: packets/s MPE0 %.0f MPE1 %.0f MPE2 %.0f MPE3 %.0f total %.0f; game VidSync %.1f/s waiting %.1f fields each, VidChangeBase %.1f/s\n",
            perf_packets[0] / secs, perf_packets[1] / secs, perf_packets[2] / secs, perf_packets[3] / secs,
            (perf_packets[0] + perf_packets[1] + perf_packets[2] + perf_packets[3]) / secs,
            syncs / secs, syncs ? (double)perfVidSyncFields / syncs : 0.0, flips / secs);
        perfVidSyncFields = 0;
        log_printf("libretro: perf: of these, counted in wait loops without executing them: MPE0 %.0f MPE1 %.0f MPE2 %.0f MPE3 %.0f\n",
            perf_skippedPackets[0] / secs, perf_skippedPackets[1] / secs, perf_skippedPackets[2] / secs, perf_skippedPackets[3] / secs);
        for (uint64 &skipped : perf_skippedPackets) skipped = 0;
        // The machine clock against host time: 100% when a disc plays on time.
        {
            static uint64 lastCycle;
            const uint64 cycle = MachineCycle();
            if (cycle > lastCycle)
                log_printf("libretro: perf: machine clock at %.1f%% of real time\n",
                    (cycle - lastCycle) / (MACHINE_CLOCK_HZ * secs) * 100);
            lastCycle = cycle;
        }
        // Audio handed to the frontend against what continuous playback
        // needs. Less than the nominal rate means the game did not refill its
        // buffer in time and there are gaps in the sound.
        {
            log_printf("libretro: perf: audio %.0f frames/s delivered, %.0f needed for continuous sound\n", perfAudioFrames / secs, (double)reportedAudioRate);
            perfAudioFrames = 0;
        }
#ifdef USE_A64_JIT
        if (nuonEnv.compilerOptions.bArm64NativeCode) {
            char stats[1024];
            A64_FormatStats(stats, sizeof(stats));
            log_printf("libretro: perf: Arm64 JIT %s\n", stats);
            {
                A64InterpretedPacket top[12];
                const unsigned n = A64_TopInterpretedPackets(top, 12);
                for (unsigned k = 0; k < n; k++) {
                    char text[1024];
                    nuonEnv.mpe[top[k].mpeIndex].PrintInstructionCachePacket(text, sizeof(text), top[k].address);
                    for (char* c = text; *c; c++) if (*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
                    log_printf("libretro: perf: interpreted %.0f/s MPE%u %08X%s: %s\n", top[k].count * 16 / secs, top[k].mpeIndex, top[k].address,
                        (top[k].packetInfo & PACKETINFO_NEVERCOMPILE) ? " (never compiled)" : "", text);
                }
            }
            for (int i = 0; i < 4; i++) {
                log_printf("libretro: perf: MPE%d per second: %.0f runs of native blocks (%.1f packets each), %.0f packets in blocks that another went on to, %.0f packets interpreted, %.0f of them never compilable\n", i,
                    a64PerfNativeBlocks[i] / secs,
                    a64PerfNativeBlocks[i] ? (double)(perf_packets[i] - a64PerfInterpreted[i]) / a64PerfNativeBlocks[i] : 0.0,
                    a64PerfLinkedPackets[i] / secs, a64PerfInterpreted[i] / secs, a64PerfNeverCompile[i] / secs);
                log_printf("libretro: perf: MPE%d compilable but interpreted, per second: %.0f in a delay slot, %.0f newly decoded, %.0f compiled for another overlay, %.0f below the threshold\n", i,
                    a64PerfWhy[i][0] / secs, a64PerfWhy[i][1] / secs, a64PerfWhy[i][2] / secs, a64PerfWhy[i][3] / secs);
                {
                    static uint64 lastNative[4], lastInterp[4], lastFind[4];
                    MPE& m = nuonEnv.mpe[i];
                    log_printf("libretro: perf: MPE%d per second: %.0f overlay lookups, %.0f native cache flushes, %.0f interpreter cache flushes; %u overlays in use, %u KB of code\n", i,
                        (m.a64OverlayLookups - lastFind[i]) / secs, (m.numNativeCodeCacheFlushes - lastNative[i]) / secs, (m.numInterpreterCacheFlushes - lastInterp[i]) / secs, m.overlayManager.GetOverlaysInUse(), m.nativeCodeCache.GetUsedCodeBufferSize() / 1024);
                    lastFind[i] = m.a64OverlayLookups; lastNative[i] = m.numNativeCodeCacheFlushes; lastInterp[i] = m.numInterpreterCacheFlushes;
                }
                a64PerfWhy[i][0] = a64PerfWhy[i][1] = a64PerfWhy[i][2] = a64PerfWhy[i][3] = 0;
                a64PerfNativeBlocks[i] = a64PerfLinkedPackets[i] = a64PerfInterpreted[i] = a64PerfNeverCompile[i] = 0;
            }
#if NUANCE_PERF_COUNTERS
            A64ReportWaitLoops(secs);
#endif
        }
#endif
        perf_packets[0] = perf_packets[1] = perf_packets[2] = perf_packets[3] = 0;
        perf_last_time = now;
        perf_frames = 0;
    }

#ifdef USE_A64_JIT
    // NUANCE_A64_WATCHDOG=1: if retro_run stops being called for five seconds
    // while the native emitter is on, say which block was running and stop.
    // Generated code that never returns leaves no other trace.
    static volatile unsigned watchdog_frames = 0;
    static bool watchdog_started = false;
    if (!watchdog_started && getenv("NUANCE_A64_WATCHDOG") && nuonEnv.compilerOptions.bArm64NativeCode) {
        watchdog_started = true;
        std::thread([]() {
            unsigned last = watchdog_frames, stalled = 0;
            for (;;) {
                usleep(1000000);
                const unsigned now = watchdog_frames;
                stalled = (now == last) ? stalled + 1 : 0;
                last = now;
                if (stalled >= 5) {
                    // Two looks, a moment apart: the same block still running
                    // both times is a block that does not return.
                    for (int look = 0; look < 2; look++) {
                        log_printf("libretro: Arm64 JIT watchdog: no frame for 5 s; %s native block MPE%u at %08X; pcexec %08X %08X %08X %08X\n",
                            a64DebugBlockRunning ? "inside" : "last",
                            (unsigned)a64DebugBlockMpe, (unsigned)a64DebugBlockPc,
                            nuonEnv.mpe[0].pcexec, nuonEnv.mpe[1].pcexec, nuonEnv.mpe[2].pcexec, nuonEnv.mpe[3].pcexec);
                        usleep(200000);
                    }
                    abort();
                }
            }
        }).detach();
    }
    watchdog_frames = watchdog_frames + 1;
#endif

    const auto runMachine = [&] {
        const auto machineStart = stamp();
        if (emuThreadWanted && !fastForward)
            RunWorkerField();
        else
            RunEmulation(false);
        times.machine += stamp() - machineStart;
    };
    // Host time left in this frontend frame.
    const auto frameTimeLeft = [&]() -> uint64 {
        const uint64 end = callStartUs + uint64(1e6 / VideoTargetHz() - frontendReserve.us);
        const uint64 now = useconds_since_start();
        return end > now ? end - now : 0;
    };
    static bool fieldNotShown = false;
    bool playerLate = false;
    if (presentSavedPicture) {
        stateResume = StateResume::ResumeClock;
    } else {
        playerLate = !fastForward && PlayerBehindHostTime();
        if (playerLate)
            frontendReserve.Called(callStartUs, 1e6 / VideoTargetHz());
        else
            frontendReserve.lastCallUs = 0;
        playerBudgetUs = playerLate ? std::max<uint64>(1, frameTimeLeft()) : 0;
        runMachine();
        playerBudgetUs = 0;
    }
    const bool repeatPicture = playerLate && !nuonEnv.trigger_render_video && !fieldNotShown;
    fieldNotShown = false;
    // Once the picture is drawn and before the frontend may wait for its display.
    const auto useTimeLeft = [&] {
        playerBudgetUs = playerLate && !repeatPicture ? frameTimeLeft() : 0;
        if (!playerBudgetUs) return;
        runMachine();
        playerBudgetUs = 0;
        fieldNotShown = nuonEnv.trigger_render_video;
    };

    static uint64 traceAudioFrames;
    static const bool traceTiming = getenv("NUANCE_TRACE_TIMING") != nullptr;
    if (traceTiming) {
        static uint64 sampleHost = 0, sampleGuest = 0;
        static uint32 sampleField, lastField, submissions, freshFields;
        static uint32 sampleFlips, sampleSyncs;
        static uint64 sampleAudio;
        static unsigned sampleEpoch = ~0u;
        static bool sampleFastForward;
        const uint64 now = useconds_since_start();
        const uint64 guest = GuestTimeUs(now);
        const uint32 field = SwapBytes(*reinterpret_cast<const uint32 *>(
            &nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]));
        const bool sameWindow = sampleEpoch == ClockEpoch() && sampleFastForward == fastForward;
        if (sameWindow) {
            ++submissions;
            if (field != lastField)
                ++freshFields;
        }
        lastField = field;
        if (!sameWindow || now - sampleHost >= 2000000) {
            if (sameWindow)
                log_printf("libretro: timing FF=%d host_us=%llu guest_us=%llu fields=%u submissions=%u new_field_samples=%u VidChangeBase=%u VidSync=%u pcm=%llu\n",
                    int(fastForward), (unsigned long long)(now - sampleHost),
                    (unsigned long long)(guest - sampleGuest), field - sampleField,
                    submissions, freshFields, perfVidChangeBaseCalls - sampleFlips,
                    perfVidSyncCalls - sampleSyncs, (unsigned long long)(traceAudioFrames - sampleAudio));
            sampleEpoch = ClockEpoch();
            sampleFastForward = fastForward;
            sampleHost = now;
            sampleGuest = guest;
            sampleField = field;
            sampleFlips = perfVidChangeBaseCalls;
            sampleSyncs = perfVidSyncCalls;
            sampleAudio = traceAudioFrames;
            submissions = freshFields = 0;
        }
    }
    t3kScores::ScoreFile highScores;
    const bool saveHighScores = t3kScores::Capture(highScores, false);
#ifdef NUANCE_DVD_PLAYBACK
    const auto dvdStart = stamp();
    if (!presentSavedPicture) DvdPresentation::Advance();
    const bool playingDvd = DvdPresentation::IsPlaying();
    const uint8_t* dvdVideo = DvdPresentation::Video();
    const auto dvdAudioStart = stamp();
    times.video = dvdAudioStart - dvdStart;
    uint32 dvdAudioFrames = 0;
    if (playingDvd && !presentSavedPicture) {
        nuonEnv.DrainAudioRing(audio_buffer, AUDIO_BUFFER_SIZE / 2);
        dvdAudioFrames = DvdPresentation::ReadAudio(audio_buffer, AUDIO_BUFFER_SIZE / 2);
        times.audio = stamp() - dvdAudioStart;
    }
#endif

    // A discarded host frame still advances all guest video, DMA and audio.
    int avFlags = 0;
    const bool omitPicture = fastForward && environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &avFlags) &&
                             !(avFlags & RETRO_AV_ENABLE_VIDEO);
    const double targetHz = VideoTargetHz();
    const unsigned audioRate = OutputAudioRate();
    if (targetHz != reportedTargetHz || audioRate != reportedAudioRate || FB_HEIGHT != reportedHeight) {
        reportedTargetHz = targetHz;
        reportedAudioRate = audioRate;
        reportedHeight = FB_HEIGHT;
        retro_system_av_info av{};
        retro_get_system_av_info(&av);
        environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av);
    }
    const SamsungFrontPanel* panel = (!n501Flash.empty() || PlayerROM_IsPlayerRunning()) && samsungPanelOptions.size
        ? SamsungFrontPanelState() : nullptr;
    const auto videoStart = stamp();
    if (omitPicture || repeatPicture) {
        video_cb(nullptr, FB_WIDTH, FB_HEIGHT, 0);
    } else if (useSoftwareVideo) {
#ifdef NUANCE_DVD_PLAYBACK
        if (playingDvd)
            RenderSoftwareDvdVideo(framebuffer, dvdVideo);
        else
#endif
            RenderSoftwareVideo(framebuffer);
        if (panel || TimingHud::Enabled()) TimingHud::DrawSoftware(framebuffer, FB_WIDTH, FB_HEIGHT, panel);
        useTimeLeft();
        if (softwareXrgb8888) {
            video_cb(framebuffer, FB_WIDTH, FB_HEIGHT, FB_WIDTH * sizeof(framebuffer[0]));
        } else {
            std::transform(std::begin(framebuffer), std::end(framebuffer), framebuffer1555, [](uint32_t rgb) {
                return ((rgb >> 9) & 0x7C00) | ((rgb >> 6) & 0x03E0) | ((rgb >> 3) & 0x001F);
            });
            video_cb(framebuffer1555, FB_WIDTH, FB_HEIGHT, FB_WIDTH * sizeof(framebuffer1555[0]));
        }
    } else if (gl_initialized) {
        glBindFramebuffer(GL_FRAMEBUFFER, hw_render.get_current_framebuffer());
        glViewport(0, 0, FB_WIDTH, FB_HEIGHT);
        // Once: what a black screen comes down to is in these.
        static bool reported = false;
        const GLenum fbStatus = reported ? GL_FRAMEBUFFER_COMPLETE : glCheckFramebufferStatus(GL_FRAMEBUFFER);
#ifdef NUANCE_DVD_PLAYBACK
        if (playingDvd)
            RenderDvdVideo(FB_WIDTH, FB_HEIGHT, dvdVideo);
        else
#endif
            RenderVideo(FB_WIDTH, FB_HEIGHT);
        if (!reported) {
            reported = true;
            log_printf("libretro: first frame: GL %s on %s, framebuffer %u (status 0x%04X), GL error 0x%04X\n",
                (const char*)glGetString(GL_VERSION), (const char*)glGetString(GL_RENDERER),
                (unsigned)hw_render.get_current_framebuffer(), (unsigned)fbStatus, (unsigned)glGetError());
        }
        // A few times once the game runs: whether the Nuon has a picture,
        // whether drawing it raised a GL error, and what landed in
        // RetroArch's framebuffer - which of the three a black screen is
        // (#79). At about 5, 20 and 60 seconds.
        {
            static unsigned frames = 0;
            ++frames;
            if (frames == 300 || frames == 1200 || frames == 3600) {
                char state[256];
                VideoDebugState(state, sizeof(state));
                const GLenum err = glGetError();
                unsigned char px[3][4] = {};
                glReadPixels(FB_WIDTH / 2, FB_HEIGHT / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[0]);
                glReadPixels(FB_WIDTH / 4, FB_HEIGHT / 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[1]);
                glReadPixels(FB_WIDTH * 3 / 4, FB_HEIGHT * 3 / 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[2]);
                log_printf("libretro: frame %u: %s; GL error 0x%04X; framebuffer %u pixels %02X%02X%02X %02X%02X%02X %02X%02X%02X\n",
                    frames, state, (unsigned)err, (unsigned)hw_render.get_current_framebuffer(),
                    px[0][0], px[0][1], px[0][2], px[1][0], px[1][1], px[1][2], px[2][0], px[2][1], px[2][2]);
            }
        }
        // RetroArch's gl driver binds its input on the current texture unit.
        glActiveTexture(GL_TEXTURE0);
        if (panel || TimingHud::Enabled()) TimingHud::DrawGL(FB_WIDTH, FB_HEIGHT, hw_render.context_type == RETRO_HW_CONTEXT_OPENGL_CORE, panel);
        useTimeLeft();
        video_cb(RETRO_HW_FRAME_BUFFER_VALID, FB_WIDTH, FB_HEIGHT, 0);
    } else {
        // The frontend accepted hardware rendering. Wait for context_reset
        // before submitting a new frame through that context.
        video_cb(nullptr, FB_WIDTH, FB_HEIGHT, 0);
    }

    const auto audioStart = stamp();
    times.video += audioStart - videoStart;

    // Audio: drain the host audio ring. DrainAudioRing emits native-endian s16
    // (the ring holds little-endian samples; swapped only on big-endian hosts),
    // so what audio_batch_cb expects
#ifdef NUANCE_DVD_PLAYBACK
    uint32 frames = playingDvd ? dvdAudioFrames : nuonEnv.DrainAudioRing(audio_buffer, AUDIO_BUFFER_SIZE / 2);
#else
    uint32 frames = nuonEnv.DrainAudioRing(audio_buffer, AUDIO_BUFFER_SIZE / 2);
#endif
    if (PlayerDrivesAriesDevices())
        frames = DrainAriesAudio(audio_buffer, AUDIO_BUFFER_SIZE / 2);
    perfAudioFrames += frames;
    if (traceTiming) traceAudioFrames += frames;
    const auto submitStart = stamp();
    times.audio += submitStart - audioStart;
    if (frames) {
        audio_batch_cb(audio_buffer, frames);
        times.audioSubmit = stamp() - submitStart;
    }
    if (saveHighScores)
        t3kScores::Save(highScores);
    if (measure && TimingHud::Enabled()) {
        auto image = BufferedGamePicture();
#ifdef NUANCE_DVD_PLAYBACK
        if (playingDvd) image = {};
#endif
        const auto now = stamp();
        times.run = now - runStart;
        TimingHud::Sample(now, CompletedVideoFields(), ClockEpoch(), targetHz, fastForward,
                          !omitPicture && !repeatPicture && (useSoftwareVideo || gl_initialized), image, times);
    }
}

// A presentation engine of its own (a program's clips without the player) has no save states
static bool canTransferSlot()
{
    return slotContentIdentified && (PlayerFirmwareRunning() || !PE_IsLoaded());
}

size_t retro_serialize_size(void)
{
    return game_loaded ? GameplaySlotSize() : 0;
}

// A slot belongs to the disc in the player's drive, which Disc Control changes
static void IdentifyPlayerDisc()
{
    static unsigned identified;
    if (slotContent.system == SlotContent::Nuance || identified == SamsungMountCount()) return;
    slotContent.disc = SamsungMediumIdentity(slotContent.volume);
    identified = SamsungMountCount();
}

// A slot of another disc of the content takes that disc into the drive. False if there is none.
static bool MountSlotDisc(const SlotDisc &wanted)
{
    if (!wanted.disc) return SamsungMountDisc({}, ~0u);
    for (unsigned i = 0; i < discList.discs.size(); ++i) {
        uint32 volume = 0;
        if (SamsungDiscIdentity(discList.discs[i], volume) && volume == wanted.volume)
            return SamsungMountDisc(discList.discs[i], i);
    }
    return false;
}

bool retro_serialize(void *data, size_t size)
{
    if (!game_loaded || !canTransferSlot()) return false;
    IdentifyPlayerDisc();
    SlotInput input{};
    for (size_t i = 0; i < spinners.size(); ++i) {
        const auto &p = spinners[i];
        input.spinner[i] = {p.flywheelSpeed, p.mouseOwed, p.turnOwed, p.spinnerCount,
                            perfVidSyncTotal - p.turnGameFrame, p.spinnerIdleFrames};
    }
    input.controllerReady = controller != nullptr;
    for (unsigned player = 0; player < MAX_PLAYERS; ++player)
        input.gamepadConnected[player] = PlayerConnected(player);
    input.scoresReady = t3kScores::ready;
    SlotWrite written = SlotWrite::Failed;
    try {
        written = WriteGameplaySlot(data, size, input, slotContent);
    } catch (const std::bad_alloc &) {
    }
    // Once per content: Rewind saves every frame
    if (written == SlotWrite::NoRoom && !slotNoRoomNoticed) {
        slotNoRoomNoticed = true;
        const std::string text = "Save State: the machine does not fit in the " + std::to_string(GameplaySlotSize() >> 20) +
                                 " MB of a slot, nothing saved";
        Notice(RETRO_LOG_ERROR, text.c_str(), 5000);
    }
    return written == SlotWrite::Written;
}

bool retro_unserialize(const void *data, size_t size)
{
    if (!game_loaded || !canTransferSlot()) return false;
    if (const auto system = GameplaySlotSystem(data, size); system && *system != slotContent.system)
        NoticeOtherSlot(*system, slotContent.system);
    IdentifyPlayerDisc();
    SamsungDiscKeeper previous;
    if (const auto disc = GameplaySlotDisc(data, size); disc && slotContent.system != SlotContent::Nuance &&
        GameplaySlotSystem(data, size) == slotContent.system &&
        (disc->disc != slotContent.disc || disc->volume != slotContent.volume)) {
        previous.Keep();
        if (!MountSlotDisc(*disc)) return false;
        IdentifyPlayerDisc();
    }
    SlotInput input{};
    bool read = false;
    try {
        read = ReadGameplaySlot(data, size, input, slotContent, mountedBootPrefix);
    } catch (const std::bad_alloc &) {
    }
    if (!read) {
        previous.PutBack();
        IdentifyPlayerDisc();
        return false;
    }
    for (size_t i = 0; i < spinners.size(); ++i) {
        const auto &p = input.spinner[i];
        spinners[i] = {p.speed, p.mouse, p.turn, p.count,
                       perfVidSyncTotal - p.framesSinceTurn, p.idle};
    }
    // A paused frontend can wait arbitrarily long before asking for the next
    // picture. Keep the saved clock and the worker stopped until presentation.
    // Run-Ahead and netplay load a state and go on at once: the next frame is the next field, and
    // the worker, idle between fields, keeps running
    int context = RETRO_SAVESTATE_CONTEXT_NORMAL;
    if (!environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context))
        context = RETRO_SAVESTATE_CONTEXT_NORMAL;
    const bool goOn = context != RETRO_SAVESTATE_CONTEXT_NORMAL;
    if (goOn) lastWorkerFieldUs = 0;
    if (goOn) framesSinceFrontendLoad = 0;
    else StopEmuThread();
    bRun = true; // also after a firmware that stopped at an unemulated device
    SetFrameClock(true);
    stateResume = goOn ? StateResume::ResumeClock : StateResume::PresentSavedPicture;
    controller = input.controllerReady ? static_cast<ControllerData *>(
        nuonEnv.GetPointerToMemory(3, CONTROLLER_ADDRESS)) : nullptr;
    ResetSpinners(ReconcileLoadedGamepads(input.gamepadConnected));
    t3kScores::ready = input.scoresReady;
    t3kScores::framesUntilSave = t3kScores::kSaveInterval;
    return true;
}
void retro_cheat_reset(void) {}
void retro_cheat_set(unsigned, bool, const char*) {}
unsigned retro_get_region(void) { return VIDEO_MODE == VIDEO_MODE_PAL ? RETRO_REGION_PAL : RETRO_REGION_NTSC; }
void *retro_get_memory_data(unsigned) { return nullptr; }
size_t retro_get_memory_size(unsigned) { return 0; }

// Swap buffers stub for video.cpp
void SDL2_SwapWindow() {}
