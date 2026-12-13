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
#include "AriesAudioDma.h"
#include "AriesControllerBus.h"
#include "SamsungSpb.h"
#include "dma.h"
#include "audio.h"
#include "mpe.h"
#include "media.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "joystick.h"
#include "video.h"
#include "ExecuteMEM.h"
#include "SamsungSally.h"
#include "SamsungDvdDrive.h"
#include "AriesTimer0.h"
#include "AriesRasterTimer.h"
#include "LibretroTiming.h"
#include "TimingHud.h"
#include "SamsungFrontPanel.h"
#include <chrono>
#include "LibretroSlot.h"
#include "file.h"
#include "Bios.h"
#include "archive.h"
#include "iso9660.h"
#include "DiscBios.h"
#include "player_rom.h"
#include "hal_n501.h"
#include "pe_loader.h"
#include "coff.h"
#include "NativeCodeCache.h"
#include "miniz.h"
#include "LibretroSaveFile.h"

extern TimingHud::BufferedPicture BufferedGamePicture();
extern unsigned perfVidSyncCalls, perfVidChangeBaseCalls, perfVidSyncFields; // video.cpp
static uint64_t perfAudioFrames = 0;
static uint64 perf_packets[4] = {}; // packets executed per MPE since the last NUANCE_PERF report

// Emulation thread state (see "Emulation thread" below).
static std::thread emuThread;
static bool emuThreaded = false;
static bool emuThreadWanted = false;
static bool fastForward = false;
enum class StateResume { Running, PresentSavedPicture, ResumeClock };
static StateResume stateResume = StateResume::Running;

static void CancelStateResume()
{
    if (stateResume != StateResume::Running) {
        SetFrameClock(fastForward || emuThreadWanted);
        stateResume = StateResume::Running;
    }
}

static double fastClockRate = 1.0;
// Only changed while the emulation thread is stopped.
static unsigned emuClockEpoch = 0;
enum class WorkerRequest { Idle, Field, Stop };
static std::atomic<WorkerRequest> workerRequest{WorkerRequest::Idle};
static uint64 lastWorkerFieldUs = 0;
// Incremented only at the emulated video interrupt. The worker is parked before sampling.
static uint64 completedVideoFields = 0;
static void StopEmuThread();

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
static bool samsungFastSelectedAtLoad = false;
static std::string frontendContentPath;
static std::vector<uint8> n501Flash;
static AriesAudioDma playerAudio;
static AriesControllerBus playerControllers;
static void PollPlayerRemote();
static unsigned previousRemoteKeys;
static AriesRasterTimer playerRaster;
static MpeSchedulerState scheduler;
uint64 PlayerSchedulerCycle() { return scheduler.schedulerCycle; }
static SamsungDvdDrive playerDrive;
CdMedium* SamsungDriveCd() { return playerDrive.trayOpen ? nullptr : playerDrive.cd.get(); }
// RetroArch can request open, select and close while emulation is paused.
// Keep the first transition until MIC2 acknowledges it, then apply the last.
static struct {
    std::shared_ptr<DiscSource> image;
    std::shared_ptr<CdMedium> cd;
    bool HasMedia() const { return image || cd; }
    unsigned index = 0;
    std::optional<bool> action;
    bool requestedOpen = false;
    bool keySent = false;
    unsigned waitFields = 0;
} playerDisk;
SamsungSpb samsungSpb;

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

    void Apply(unsigned port, ControllerData &pad);
};
static std::array<SpinnerState, NUON_GAMEPAD_PORTS> spinners;

void SpinnerState::Apply(unsigned port, ControllerData &pad)
{
    if (controlMode == CONTROL_DPAD)
        return;

    float x = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X) / 32767.0f;
    float y = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y) / 32767.0f;
    x = x < -1.0f ? -1.0f : (x > 1.0f ? 1.0f : x);
    y = y < -1.0f ? -1.0f : (y > 1.0f ? 1.0f : y);

    if (controlMode == CONTROL_NUON_ANALOG) {
        pad.d1.xAxis = (int8)(x * 127.0f);
        pad.d2.yAxis = (int8)(-y * 127.0f);
        return;
    }

    // Dead zone, then a squared response: half stick is a quarter speed.
    constexpr float deadZone = 0.12f;
    float drive = 0.0f;
    if (x > deadZone || x < -deadZone) {
        const float mag = ((x < 0 ? -x : x) - deadZone) / (1.0f - deadZone);
        drive = (x < 0 ? -1.0f : 1.0f) * mag * mag;
    }

    constexpr float kFullStickCountsPerGameFrame = 14.0f; // just past where the game's response tops out
    constexpr double kMaxCountsPerRead = 100.0;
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

    // The spinner is only "plugged in" while it is being turned. With a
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
    const bool bDpadHeld = (SwapBytes(pad.buttons) & (CTRLR_DPAD_LEFT | CTRLR_DPAD_RIGHT | CTRLR_DPAD_UP | CTRLR_DPAD_DOWN)) != 0;
    if (bDpadHeld) {
        flywheelSpeed = 0.0f;
        turnOwed = 0.0;
        mouseOwed = 0.0;
        spinnerIdleFrames = 1000;
    } else if (drive != 0.0f || flywheelSpeed != 0.0f || mouseNow != 0.0f)
        spinnerIdleFrames = 0;
    else if (spinnerIdleFrames < 1000)
        spinnerIdleFrames++;
    const bool bSpinnerPresent = spinnerIdleFrames < 15;
    {
        const uint32 config = SwapBytes(pad.config);
        if (!(config & CONTROLLER_CHANGED_BIT)) { // not while the game has yet to notice the controller at all
            const uint32 wanted = (uint32)CONTROLLER_STATUS_BIT | KEYBOARD_JOYSTICK_PROPERTIES | (bSpinnerPresent ? CTRLR_QUADSPINNER1 : 0);
            if (config != wanted) pad.config = SwapBytes(wanted);
        }
    }

    // Mouse or trackpad: straight onto the knob, no flywheel of ours.
    if (!bDpadHeld) mouseOwed += mouseNow;

    if (perfVidSyncTotal != turnGameFrame) {
        turnGameFrame = perfVidSyncTotal;
        turnOwed += flywheelSpeed + mouseOwed;
        mouseOwed = 0.0;
        // What the game cannot take in one read is not kept for later: a knob
        // that carried on turning after the hand had stopped would feel wrong.
        if (turnOwed > kMaxCountsPerRead) turnOwed = kMaxCountsPerRead;
        if (turnOwed < -kMaxCountsPerRead) turnOwed = -kMaxCountsPerRead;
        const double counts = (double)(long long)turnOwed; // whole counts; the fraction stays owed
        turnOwed -= counts;
        spinnerCount += counts;
        pad.d5.spinner1 = (int8)(uint8)((long long)spinnerCount & 0xFF);
    }
}

static bool configScanlines;
static constexpr uint32_t tempestBootCrc = 0x2d3e38d0;
static bool tempest3000Loaded;
static SlotContent slotContent;
static bool slotContentIdentified;

static bool IdentifySlotContent(const std::string &path)
{
    slotContent = {};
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
    // Only the two Tempest options depend on the title.
    tempest3000Loaded = bytes == 5294842 && crc == tempestBootCrc;
    if (!g_ISOPath.empty()) {
        ISO9660Reader disc;
        if (!disc.open(g_ISOPath.c_str()) || !disc.readAt(16, buffer.data(), 2048)) return false;
        slotContent.disc = true;
        slotContent.volume = uint32_t(mz_crc32(MZ_CRC32_INIT, buffer.data(), 2048));
#ifdef NUANCE_DVD_PLAYBACK
        slotContent.dvd = DiscBios::DvdSlotIdentity();
#endif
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

static void ApplyInputOptions()
{
    extern bool nuonControllerAnnounceAtBoot;
    nuonControllerAnnounceAtBoot = strcmp(CoreOption("nuance_skip_controller_message", "disabled"), "enabled") != 0;
    const char* value = CoreOption("nuance_controller", "d-pad only");
    const int wanted = (!strcmp(value, "analog stick") || !strcmp(value, "spinner")) ? CONTROL_STICK
        : (!strncmp(value, "NUON analog", 11) ? CONTROL_NUON_ANALOG : CONTROL_DPAD);
    // The analog axes are part of the controller. The quadrature spinner is
    // advertised only while moving so the game still accepts the D-pad.
    const uint32 properties = KEYBOARD_JOYSTICK_PROPERTIES | (wanted == CONTROL_NUON_ANALOG ? CTRLR_ANALOG1 : 0);
    if (wanted != controlMode || properties != nuonControllerProperties) {
        controlMode = wanted;
        nuonControllerProperties = properties;
        spinners = {};
        for (unsigned port = 0; controller && port < NUON_GAMEPAD_PORTS; ++port) {
            if (nuonGamepadConnected[port]) {
                ControllerData &pad = controller[NuonGamepadSlot(port)];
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

static void ApplyVideoOptions()
{
    ApplyOverlayOptions();
    const char* scanlines = CoreOption("nuance_scanlines", "config file");
    const bool wanted = !strcmp(scanlines, "config file") ? configScanlines : !strcmp(scanlines, "enabled");
    if (wanted != nuonEnv.bUseCRTshader) {
        nuonEnv.bUseCRTshader = wanted;
        VideoReinstallShaders();
    }
    const int fps = atoi(CoreOption("nuance_max_fps", "unlimited"));
    SetVideoFrameRateLimit(tempest3000Loaded && fps > 0 && fps < 60 ? (uint32)fps : 0);
}

static void ApplyFrontendInput(const std::array<uint16, NUON_GAMEPAD_PORTS> &buttons, bool optionsChanged)
{
    if (optionsChanged) {
        ApplyInputOptions();
        ApplyVideoOptions();
    }
#ifdef NUANCE_DVD_PLAYBACK
    const bool dvdDisplay = nuonGamepadConnected[0] &&
        input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3);
    const bool dvdSetup = nuonGamepadConnected[0] &&
        input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3);
    DiscBios::SetButtons(buttons[0], dvdDisplay, dvdSetup);
#else
    DiscBios::SetButtons(buttons[0]);
#endif
    if (nuonEnv.executePlayerFlash) {
        PollPlayerRemote();
        for (unsigned port = 0; port < buttons.size(); ++port) {
            auto &input = playerControllers.inputs[port];
            input = {};
            input.buttons = buttons[port];
            if (nuonGamepadConnected[port] && controlMode == CONTROL_NUON_ANALOG) {
                auto axis = [&](unsigned id) -> uint8 {
                    const int value = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, id);
                    return uint8((value + 32768) >> 8);
                };
                input.x = axis(RETRO_DEVICE_ID_ANALOG_X);
                input.y = axis(RETRO_DEVICE_ID_ANALOG_Y);
            }
        }
        return;
    }
    for (unsigned port = 0; controller && port < buttons.size(); ++port) {
        if (nuonGamepadConnected[port]) {
            ControllerData &pad = controller[NuonGamepadSlot(port)];
            pad.buttons = SwapBytes(buttons[port]);
            spinners[port].Apply(port, pad);
        }
    }
}

#if defined(USE_A64_JIT) || defined(USE_ASMJIT) || defined(__i386__) || defined(_M_IX86)
#define NUANCE_CORE_CPU_OPTION
#endif

static bool startModeVisible;
static bool startModeVisibilityKnown;
static bool UpdateStartModeVisibility()
{
    retro_core_option_display display{"nuance_start_mode", !strcmp(CoreOption("nuance_bios", "nuance"), "n501")};
    if (startModeVisibilityKnown && display.visible == startModeVisible) return false;
    if (!environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display)) return false;
    display.key = "nuance_n501_dvd_region";
    if (!environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display)) return false;
    display.key = "nuance_n501_video_system";
    if (!environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display)) return false;
    startModeVisibilityKnown = true;
    startModeVisible = display.visible;
    return true;
}

static void RegisterCoreOptions(retro_environment_t cb)
{
    static retro_core_option_v2_category categories[] = {
        { "system", "System", "Configure emulation and game-specific options." },
        { "video", "Video", "Configure the renderer, frame rate and CRT filter." },
        { "input", "Input", "Configure the NUON controller and spinner." },
        {},
    };
    static retro_core_option_v2_definition options[] = {
        { "nuance_bios", "BIOS (Restart)", nullptr,
          "Select the firmware used at the next restart.",
          nullptr, "system",
          {{ "nuance", "Nuance BIOS" }, { "n501", "Samsung DVD-N501" }}, "nuance" },
        { "nuance_start_mode", "Start Mode", nullptr,
          "Fast starts the Samsung player application directly. Full starts the board from reset. Restart to apply.",
          nullptr, "system", {{ "fast", "Fast" }, { "full", "Full" }}, "fast" },
        { "nuance_n501_video_system", "DVD Video System (Restart)", nullptr,
          "PAL enables PAL and NTSC discs and selects 576-line, 50 Hz output on the Samsung player.",
          nullptr, "system", {{ "firmware", "Firmware Default" }, { "pal", "PAL (50 Hz)" }}, "firmware" },
        { "nuance_n501_dvd_region", "DVD Region (Restart)", nullptr,
          "Select the Samsung player's DVD-Video region. Region Free enables all DVD regions.",
          nullptr, "system", {{ "firmware", "Firmware Default" }, { "all", "Region Free" },
          { "1", "Region 1 (US, Canada, US Territories)" }, { "2", "Region 2 (Europe, Japan, Middle East, South Africa)" }, { "3", "Region 3 (Southeast Asia, South Korea, Taiwan, Hong Kong)" }, { "4", "Region 4 (Latin America, Caribbean, Oceania)" },
          { "5", "Region 5 (Russia, South Asia, Much of Africa)" }, { "6", "Region 6 (Mainland China)" }, { "7", "Region 7 (Reserved)" }, { "8", "Region 8 (International Airlines and Ships)" }}, "firmware" },
#ifdef NUANCE_CORE_CPU_OPTION
        { "nuance_cpu_engine", "CPU Engine (Reload Content)", nullptr,
          "Select how the NUON processors execute code. Automatic uses the configured engine. Reload content to apply.",
          nullptr, "system",
          {{ "auto", "Automatic" }, { "interpreter", "Interpreter" }, { "jit", "JIT" }}, "auto" },
#endif
        { "nuance_t3k_high_scores", "Tempest 3000: High Score Save Hack", nullptr,
          "Keeps Tempest 3000 (USA, Europe) high scores between sessions. Takes effect when content is loaded.",
          nullptr, "system",
          {{ "disabled", "Disabled" }, { "keep", "Enabled" }}, "disabled" },
        { "nuance_renderer", "Renderer (Reload Content)", nullptr,
          "On macOS, Automatic tries gl first only when it is configured in the frontend. Otherwise it starts with glcore. If neither context is available, Software uses the current frontend driver. Reload content to apply.",
          nullptr, "video",
          {{ "auto", "Automatic" }, { "opengl", "OpenGL" }, { "software", "Software" }}, "auto" },
        { "nuance_n501_display", "Samsung DVD-N501 Front Display", nullptr,
          "Show the Samsung firmware's front panel at full or half size.", nullptr, "video",
          {{ "off", "OFF" }, { "overlay", "ON (100%)" }, { "overlay_half", "ON (50%)" }}, "off" },
        { "nuance_n501_display_position", "Samsung DVD-N501 Display Position", nullptr,
          "Choose the corner for the front display.", nullptr, "video",
          {{ "top_left", "Top Left" }, { "top_right", "Top Right" }, { "bottom_right", "Bottom Right" },
           { "bottom_left", "Bottom Left" }}, "top_right" },
        { "nuance_n501_display_opacity", "Samsung DVD-N501 Display Background Opacity", nullptr,
          "Adjust the display background while keeping the lit segments opaque.", nullptr, "video",
          {{ "0", "0%" }, { "10", "10%" }, { "20", "20%" }, { "30", "30%" }, { "40", "40%" }, { "50", "50%" }, { "60", "60%" }, { "70", "70%" }, { "80", "80%" }, { "90", "90%" }, { "100", "100%" }}, "80" },
        { "nuance_timing_overlay", "Timing / FPS Overlay", nullptr,
          "Show 61-frame timing averages, actual frontend FPS and estimated processing capacity. NUON counters show completed fields, speed, repeats and measurable game FPS. Auto uses 13 px.",
          nullptr, "video", {{ "disabled", "Off" }, { "auto", "Auto" }, { "11", "On (11 px)" },
          { "12", "On (12 px)" }, { "13", "On (13 px)" }, { "14", "On (14 px)" }}, "disabled" },
        { "nuance_scanlines", "CRT Filter", nullptr,
          "Apply the Nuance CRT shader when using the OpenGL renderer.", nullptr, "video",
          {{ "config file", "Configuration File" }, { "enabled", "Enabled" }, { "disabled", "Disabled" }}, "config file" },
        { "nuance_max_fps", "Tempest 3000: Frame Rate Hack", nullptr,
          "Limits how quickly Tempest 3000 (USA, Europe) draws to slow gameplay. Disabled by default.",
          nullptr, "video",
          {{ "unlimited", "Disabled" }, { "30", "30 FPS" }, { "24", "24 FPS" },
           { "20", "20 FPS" }, { "15", "15 FPS" }}, "unlimited" },
        { "nuance_controller", "Controller Profile Type", nullptr,
          "Use the D-pad, emulate a spinner with the left stick or mouse, or use the native NUON analog axes.", nullptr, "input",
          {{ "d-pad only", "D-Pad" }, { "analog stick", "Spinner (Stick or Mouse)" },
           { "NUON analog stick (not for Tempest 3000)", "NUON Analog Stick" }}, "d-pad only" },
        { "nuance_skip_controller_message", "Skip Controller Change Message", nullptr,
          "Report connected controllers as already present at boot. Takes effect at the next boot.",
          nullptr, "input", {{ "disabled", "Disabled" }, { "enabled", "Enabled" }}, "disabled" },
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
        return;
    }

    static retro_variable legacy[] = {
        { "nuance_bios", "BIOS (Restart); nuance|n501" },
        { "nuance_start_mode", "Start Mode; fast|full" },
        { "nuance_n501_video_system", "DVD Video System (Restart); firmware|pal" },
        { "nuance_n501_dvd_region", "DVD Region (Restart); firmware|all|1|2|3|4|5|6|7|8" },
#ifdef NUANCE_CORE_CPU_OPTION
        { "nuance_cpu_engine", "CPU Engine (Reload Content); auto|interpreter|jit" },
#endif
        { "nuance_renderer", "Renderer (Reload Content); auto|opengl|software" },
        { "nuance_scanlines", "CRT Filter; config file|enabled|disabled" },
        { "nuance_controller", "Controller Profile Type; d-pad only|analog stick|NUON analog stick (not for Tempest 3000)" },
        { "nuance_skip_controller_message", "Skip Controller Change Message; disabled|enabled" },
        { "nuance_spinner_sensitivity", "Spinner Sensitivity; 100%|10%|20%|30%|40%|50%|60%|70%|80%|90%|110%|120%|130%|150%|200%|300%|400%" },
        { "nuance_spinner_inertia", "Spinner Inertia; 100%|0%|10%|20%|30%|40%|50%|60%|70%|80%|90%|110%|120%|130%|150%|175%|200%" },
        { "nuance_spinner_invert", "Spinner Direction; normal|reversed" },
        { "nuance_n501_display", "Samsung DVD-N501 Front Display; off|overlay|overlay_half" },
        { "nuance_n501_display_position", "Samsung DVD-N501 Display Position; top_right|top_left|bottom_right|bottom_left" },
        { "nuance_n501_display_opacity", "Samsung DVD-N501 Display Background Opacity; 80|0|10|20|30|40|50|60|70|90|100" },
        { "nuance_timing_overlay", "Timing / FPS Overlay; disabled|auto|11|12|13|14" },
        { "nuance_max_fps", "Tempest 3000: Frame Rate Hack; unlimited|30|24|20|15" },
        { "nuance_t3k_high_scores", "Tempest 3000: High Score Save Hack; disabled|keep" },
        {},
    };
    cb(RETRO_ENVIRONMENT_SET_VARIABLES, legacy);
}

// --- Libretro API ---

void retro_set_environment(retro_environment_t cb)
{
    environ_cb = cb;
    struct retro_log_callback logging;
    if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging))
        log_cb = logging.log;
    bool no_game = true;
    cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
    startModeVisibilityKnown = false;
    RegisterCoreOptions(cb);
    retro_core_options_update_display_callback updateDisplay{UpdateStartModeVisibility};
    cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK, &updateDisplay);
    UpdateStartModeVisibility();

    static const retro_controller_description gamepad[] = {{"NUON Gamepad", RETRO_DEVICE_JOYPAD}};
    static const retro_controller_info ports[] = {{gamepad, 1}, {gamepad, 1}, {nullptr, 0}};
    cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void *)ports);

    static const retro_input_descriptor padButtons[] = {
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up (DVD Up)" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down (DVD Down)" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left (DVD Left)" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right (DVD Right)" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A (DVD Enter)" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B (DVD Return)" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start (DVD Title Menu)" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "NUON (DVD NUON Menu)" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L Shoulder" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R Shoulder" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "C-Up" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "C-Left" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "C-Down" },
        { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "C-Right" },
    };
    constexpr size_t padDescriptorCount = NUON_GAMEPAD_PORTS * std::size(padButtons);
#ifdef NUANCE_DVD_PLAYBACK
    static std::array<retro_input_descriptor, padDescriptorCount + 3> desc{};
    desc[padDescriptorCount] = {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "DVD Display"};
    desc[padDescriptorCount + 1] = {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "DVD Setup"};
#else
    static std::array<retro_input_descriptor, padDescriptorCount + 1> desc{};
#endif
    static const char *const gameLabels[] = {
        "D-Pad Up", "D-Pad Down", "D-Pad Left", "D-Pad Right", "A", "B", "Start", "NUON"
    };
    for (unsigned port = 0; port < NUON_GAMEPAD_PORTS; ++port) {
        for (unsigned i = 0; i < std::size(padButtons); ++i) {
            auto &button = desc[port * std::size(padButtons) + i];
            button = padButtons[i];
            button.port = port;
            if (port != 0 && i < std::size(gameLabels))
                button.description = gameLabels[i];
#ifdef NUANCE_DVD_PLAYBACK
            if (port == 0 && button.id == RETRO_DEVICE_ID_JOYPAD_L)
                button.description = "L Shoulder (DVD Display with NUON)";
            else if (port == 0 && button.id == RETRO_DEVICE_ID_JOYPAD_R)
                button.description = "R Shoulder (DVD Setup with NUON)";
#endif
        }
    }
    cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, desc.data());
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
    info->valid_extensions = "run|cof|nuon|cd|iso|img|chd";
    info->need_fullpath = true;
    info->block_extract = false; // let RetroArch extract ZIPs for us
}

static unsigned VideoFieldPeriodUs()
{
    const int period = nuonEnv.timer_rate[2];
    return period > 0 ? unsigned(period) : 1000000u / VIDEO_HZ;
}

static double VideoTargetHz()
{
    const auto period = VideoFieldPeriodUs();
    // BIOS integer microseconds truncate the nominal 50 or 60 Hz interval.
    return period == 1000000u / VIDEO_HZ ? double(VIDEO_HZ) : 1000000.0 / period;
}

static double reportedTargetHz = VIDEO_HZ;
static unsigned reportedAudioRate = 32000;
static unsigned OutputAudioRate()
{
    if (!n501Flash.empty()) return playerAudio.sampleRate;
    if (samsungFastSelectedAtLoad) {
#ifdef NUANCE_DVD_PLAYBACK
        if (DvdPresentation::IsPlaying()) return 32000;
#endif
        if (nuonEnv.nuonAudioPlaybackRate) return nuonEnv.nuonAudioPlaybackRate;
        if (PlayerROM_IsPlayerRunning()) return PlayerROM_Cd() ? 44100 : AriesAudioDma::Rate;
    }
    return 32000;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
    info->geometry.base_width = FB_WIDTH;
    info->geometry.base_height = FB_HEIGHT;
    info->geometry.max_width = FB_WIDTH;
    info->geometry.max_height = ALLOCATED_TEXTURE_HEIGHT;
    info->geometry.aspect_ratio = 4.0f / 3.0f;
    info->timing.fps = game_loaded ? VideoTargetHz() : double(VIDEO_HZ);
    info->timing.sample_rate = OutputAudioRate();
}

void retro_init(void)
{
    log_printf("libretro: retro_init start\n");
    fflush(stderr);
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
    playerDrive = {};
    playerDisk = {};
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
    if (port >= NUON_GAMEPAD_PORTS)
        return;
    const bool connected = device == RETRO_DEVICE_JOYPAD || device == RETRO_DEVICE_ANALOG;
    if (nuonGamepadConnected[port] == connected)
        return;
    nuonGamepadConnected[port] = connected;
    spinners[port] = {};
    if (game_loaded && controller) {
        ControllerData &pad = controller[NuonGamepadSlot(port)];
        pad = {};
        pad.config = SwapBytes((uint32)CONTROLLER_CHANGED_BIT | (connected ? nuonControllerProperties : 0u));
    }
}

static void InitGuestWithSelectedEngine(bool bootMiniBios)
{
    // A previous content's explicit engine must not become Automatic's default.
    const CompilerOptions defaults;
    nuonEnv.compilerOptions.bAllowCompile = defaults.bAllowCompile;
    nuonEnv.compilerOptions.bArm64NativeCode = defaults.bArm64NativeCode;
    nuonEnv.Init(bootMiniBios);

#if !defined(USE_A64_JIT) || !defined(__APPLE__)
    // Full firmware execution has been validated with the Apple ARM64 backend.
    if (!bootMiniBios) {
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
    if (const char* const v = getenv("NUANCE_A64_SLOT_MEMORY"))
        a64CompileSlotMemory = (unsigned)atoi(v);
    // The libretro scheduler charges each block its retired packets. A hot
    // packet compiled for another IRAM overlay still needs its own native entry.
    a64RecompileMarked = 1;
    a64PerfSampleInterpreted = getenv("NUANCE_PERF") != nullptr;
    if (const char* const v = getenv("NUANCE_A64_RECOMPILE_MARKED"))
        a64RecompileMarked = (unsigned)atoi(v);
    if (nuonEnv.compilerOptions.bArm64NativeCode) {
        char selfTest[256];
        const bool passed = A64_JitSelfTest(selfTest, sizeof(selfTest));
        log_printf("libretro: Arm64 JIT self-test: %s\n", selfTest);
        if (!passed) {
            nuonEnv.compilerOptions.bArm64NativeCode = false;
            log_printf("libretro: Arm64 JIT disabled, using the interpreter\n");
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
    ++emuClockEpoch;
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
}

#ifdef NUANCE_DVD_PLAYBACK
// The player and its launched program share a 1 KiB warm-restart cookie in
// system RAM. Its guest representation is already part of every Save State.
static bool ResetDiscProgram(bool keepCookie)
{
    std::array<uint8, 1024> cookie;
    uint8 *ram = nuonEnv.systemBusDRAM + (0x8000f800u & SYSTEM_BUS_VALID_MEMORY_MASK);
    const unsigned size = (unsigned(ram[4]) << 8) | ram[5];
    bool valid = keepCookie && !memcmp(ram, "Cook", 4) && size <= cookie.size() - 8;
    if (valid) {
        uint16 checksum = 0xffff;
        for (unsigned i = 0; i < size; ++i)
            checksum -= ram[8 + i];
        valid = checksum == ((unsigned(ram[6]) << 8) | ram[7]);
    }
    if (valid) memcpy(cookie.data(), ram, size + 8);
    ResetGuest();
    if (valid) memcpy(ram, cookie.data(), size + 8);
    return valid;
}
#endif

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

static bool SamsungBiosSelected()
{
    return !strcmp(CoreOption("nuance_bios", "nuance"), "n501");
}

static bool FastStartSelected()
{
    return SamsungBiosSelected() && !strcmp(CoreOption("nuance_start_mode", "fast"), "fast");
}

static bool PalProfileSelected()
{
    return SamsungBiosSelected() && !strcmp(CoreOption("nuance_n501_video_system", "firmware"), "pal");
}

static uint16 SelectedDvdRegion()
{
    const char* value = CoreOption("nuance_n501_dvd_region", "firmware");
    if (!strcmp(value, "all")) return 0xff;
    if (*value >= '1' && *value <= '8' && !value[1]) return uint16(1u << (*value - '1'));
    return 0;
}

static std::string SamsungFlashPath()
{
    const char* system = nullptr;
    environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system);
    return system && *system ? std::string(system) + "/nuance/dvd-n501_xaa_ver1.2.nic11" : std::string();
}

static void FirmwareNotice(const char *text)
{
    log_printf("libretro: %s\n", text);
    retro_message message{text, 360};
    environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
}

static bool ReadSamsungFlash(std::vector<uint8> &image)
{
    const char *system = nullptr;
    environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system);
    const std::string path = std::string(system ? system : "") + "/nuance/dvd-n501_xaa_ver1.2.nic11";
    FILE *file = system && *system ? fopen(path.c_str(), "rb") : nullptr;
    if (!file) {
        FirmwareNotice("Samsung DVD-N501 requires nuance/dvd-n501_xaa_ver1.2.nic11 in the system directory.");
        return false;
    }
    image.resize(DEFAULT_EEPROM_SIZE);
    bool valid = fread(image.data(), 1, image.size(), file) == image.size() &&
                 fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (!valid || mz_crc32(MZ_CRC32_INIT, image.data(), image.size()) != 0x0285411eu) {
        FirmwareNotice("Samsung DVD-N501: incorrect NIC11 flash image (expected XAA v1.2).");
        return false;
    }
    return true;
}

static void PauseAtMissingDevice(uint32 sender, uint32 target)
{
    const MPE &mpe = nuonEnv.mpe[sender];
    log_printf("libretro: N501 MPE%u PC=%08x, unimplemented bus target %02x, packet %08x %08x %08x %08x, romCtrl=%08x, debugCtrl=%08x\n",
               sender, mpe.pcexec, target, mpe.commxmit[0], mpe.commxmit[1], mpe.commxmit[2], mpe.commxmit[3], nuonEnv.romCtrl, nuonEnv.debugCtrl);
    bRun = false;
    if (target == COMM_ID_SPB && !(mpe.comminfo & 0xffu) && (mpe.commxmit[0] >> 16) == 0x03a0 && !samsungSpb.eeprom.present)
        FirmwareNotice("Samsung DVD-N501 needs the 256-byte nuance/dvd-n501_xaa_ver1.2.nic5 EEPROM image for this transfer.");
    else
        FirmwareNotice("Samsung DVD-N501: firmware paused at an unemulated board device.");
}

static unsigned samsungCs0TraceCount;
static SamsungSally samsungSally;
static SamsungFrontPanel samsungFrontPanel;
static bool PlayerReportedOpen()
{
    return playerDisk.action ? playerDisk.requestedOpen : playerDrive.trayOpen;
}

static retro_disk_control_callback playerDiskControl = {
    [](bool open) {
        if (!playerDisk.HasMedia()) return false;
        playerDisk.requestedOpen = open;
        if (!playerDisk.action && open != playerDrive.trayOpen) playerDisk.action = open;
        return true;
    },
    PlayerReportedOpen,
    [] { return playerDisk.index; },
    [](unsigned index) {
        if (!playerDisk.HasMedia() || !PlayerReportedOpen()) return false;
        playerDisk.index = std::min(index, 1u);
        return true;
    },
    [] { return playerDisk.HasMedia() ? 1u : 0u; },
    [](unsigned, const retro_game_info *) { return false; },
    [] { return false; }
};

static void PollPlayerRemote()
{
    if (playerDisk.action) {
        if (++playerDisk.waitFields > 10 * VIDEO_HZ) {
            FirmwareNotice("Samsung DVD-N501: the player did not respond to the tray command.");
            if (!playerDrive.trayOpen)
                playerDisk.index = playerDrive.disc || playerDrive.cd ? 0u : 1u;
            playerDisk.action.reset();
            playerDisk.keySent = false;
            playerDisk.waitFields = 0;
        } else if (!playerDisk.keySent && !(samsungSally.status & 8)) {
            // NIC11 maps panel code 0x0c to its state-dependent tray event.
            playerDisk.keySent = samsungSally.ReceivePanel(0, 0x0c);
        }
    }
    unsigned pressed = 0;
    for (unsigned digit = 0; digit < 10; ++digit) {
        if (input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, RETROK_0 + digit) ||
            input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, RETROK_KP0 + digit))
            pressed |= 1u << digit;
    }
    // A held number sends one key. Keep a held new press eligible until
    // the front panel can deliver it through Sally's receive latch.
    previousRemoteKeys &= pressed;
    for (unsigned digit = 0; digit < 10; ++digit) {
        unsigned bit = 1u << digit;
        if ((pressed & ~previousRemoteKeys & bit) && !(samsungSally.status & 8) && samsungSally.ReceivePanel(0, uint8(digit))) {
            previousRemoteKeys |= bit;
            break;
        }
    }
}

static void SetPlayerTray(bool open)
{
    if (playerDisk.action == open) {
        playerDisk.action.reset();
        if (playerDisk.requestedOpen != open) playerDisk.action = playerDisk.requestedOpen;
        playerDisk.keySent = false;
        playerDisk.waitFields = 0;
    }
    if (playerDrive.trayOpen == open) return;
    if (!open) {
        playerDrive.disc = playerDisk.index == 0 ? playerDisk.image : nullptr;
        playerDrive.cd = playerDisk.index == 0 ? playerDisk.cd : nullptr;
    }
    playerDrive.SetTray(open, scheduler.schedulerCycle);
    log_printf("libretro: N501 MIC2 command %02x, DVD tray %s\n", open ? 7 : 8, open ? "open" : "closed");
}

bool SamsungCs0Access(uint32 mpe, uint32 pc, uint32 flags, uint32 address, uint32 &value, bool scalar)
{
    static const bool trace = getenv("NUANCE_PERF_EVENTS") != nullptr;
    const bool read = (flags & (1u << 13)) != 0;
    const bool handled = scalar && samsungSally.Access(read, address - 0x90000000u, value);
    if (handled && !read && address == 0x90000010 && (samsungSally.count & 8))
        samsungFrontPanel.Receive(samsungSally.frontPanelMode, samsungSally.tx, samsungSally.txSize);
    if (handled && !read && address == 0x90000010 && !(samsungSally.count & 8) &&
        playerDrive.cd && !playerDrive.trayOpen && samsungSally.txSize == 4 &&
        samsungSally.tx[0] == 0x0b) {
        const auto* msf = samsungSally.tx+1;
        playerDrive.sector = msf[0]*4500u + msf[1]*75u + msf[2];
        playerDrive.cd->Seek(playerDrive.sector);
        playerDrive.offset = 0;
        playerDrive.nextPacket = scheduler.schedulerCycle + 54000000/30;
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 1 && playerDrive.cd && !playerDrive.trayOpen) {
        if (samsungSally.tx[0] == 0x01 || samsungSally.tx[0] == 0x06)
            playerDrive.nextPacket = SamsungDvdDrive::Never;
        if (samsungSally.tx[0] == 0x43) samsungSally.ReceivePosition(playerDrive.cd->PositionQ());
        if (samsungSally.tx[0] == 0x41) playerDrive.cd->RewindToc();
        if (samsungSally.tx[0] == 0x42 && !samsungSally.receiveCount && !(samsungSally.status & 1))
            samsungSally.ReceiveDriveStatus(playerDrive.cd->ReadToc());
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 1 &&
        samsungSally.tx[0] == 0x40 && !samsungSally.receiveCount && !(samsungSally.status & 1) &&
        playerDisk.HasMedia()) {
        const auto reply = playerDrive.Status(scheduler.schedulerCycle);
        samsungSally.ReceiveDriveStatus(reply);
        if (trace)
            log_printf("libretro: N501 drive status RX %02x %02x %02x %02x %02x, DVD sectors read=%u\n",
                       reply[0], reply[1], reply[2], reply[3], reply[4], playerDrive.sectorsRead);
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 1) {
        if (samsungSally.tx[0] == 7) SetPlayerTray(true);
        if (samsungSally.tx[0] == 8) SetPlayerTray(false);
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 5 && samsungSally.tx[0] == 5) {
        playerDrive.RequestSector(samsungSally.tx + 1, scheduler.schedulerCycle);
        static const bool traceSeeks = getenv("NUANCE_TRACE_DVD_SEEKS") != nullptr;
        if ((trace || traceSeeks) && playerDrive.requestedSector)
            log_printf("libretro: N501 drive command 05 queued physical sector %08x, CDI command=%u, filter=%06x\n",
                       *playerDrive.requestedSector, nuonEnv.busConfig.cdiCommand, nuonEnv.busConfig.cdiSectorId);
    }
    if (trace && handled && !read && address == 0x90000010) {
        log_printf("libretro: N501 Sally TX %s mode=%u bytes=%u buffer=%02x %02x %02x %02x %02x\n",
                   (samsungSally.count & 8) ? "panel" : "drive", samsungSally.frontPanelMode,
                   samsungSally.txSize, samsungSally.tx[0], samsungSally.tx[1], samsungSally.tx[2],
                   samsungSally.tx[3], samsungSally.tx[4]);
    }
    if (!handled || (trace && samsungCs0TraceCount < 24)) {
        ++samsungCs0TraceCount;
        log_printf("libretro: N501 CS0 MPE%u PC=%08x flags=%08x address=%08x data=%08x %s\n",
                   mpe, pc, flags, address, value, handled ? "completed" : "pending");
    }
    if (!handled) {
        bRun = false;
        FirmwareNotice("Samsung DVD-N501: firmware paused at an unemulated CS0 board operation.");
    }
    return handled;
}

bool SamsungDvdHasModeledLeadIn()
{
    return playerDrive.disc && playerDrive.lastPosition.has_value();
}

static void SignalCdiReceive(MPE &receiver, unsigned tag)
{
    receiver.comminfo = (receiver.comminfo & 0xffu) | (tag << 16);
    receiver.commctl = (receiver.commctl & ~COMM_SOURCE_ID_BITS) | (COMM_ID_CDI << 16) | COMM_RECV_BUFFER_FULL_BIT;
    receiver.TriggerInterrupt(INT_COMMRECV);
}

static void DeliverCdiMasterResult()
{
    auto &bus = nuonEnv.busConfig;
    auto &receiver = nuonEnv.mpe[bus.pendingCdiReceiver];
    if ((bus.cdiConfig & (1u << 26)) || (receiver.commctl & COMM_DISABLED_BITS)) return;
    // The synthesized DVD profile has no provisioned master keys. NIC11
    // consumes the result in bits 47:32 and 23:0, including for bank B.
    std::fill_n(receiver.commrecv, 4, 0u);
    SignalCdiReceive(receiver, 0x80);
    static const bool trace = getenv("NUANCE_PERF_EVENTS") != nullptr;
    if (trace) log_printf("libretro: N501 CDI command 6 bank %c: neutral result delivered to MPE%u\n",
                          (bus.cdiCssControl & 0x10u) ? 'A' : 'B', bus.pendingCdiReceiver);
    bus.pendingCdiReceiver = AriesBusConfig::NoCdiReceiver;
}

// Both the drive and the CDI must be ready. A full guest receive register
// holds off the next transfer without overwriting an unread packet.
static void AdvanceDvdInput(uint64 cycle)
{
    auto &drive = playerDrive;
    const auto &bus = nuonEnv.busConfig;
    const unsigned dest = (bus.cdiConfig >> 5) & 0x7f;
    if (drive.cd) {
        const bool throughCdi=(bus.audioInput2Route & 4) != 0;
        const unsigned target=throughCdi ? dest : (bus.audioInput2Format>>16)&127;
        drive.nextPacket=cycle+128;
        if (drive.trayOpen || target>=4 || ((bus.audioInput2Format >> 24) & 63) == 63 ||
            (bus.audioInput2Format & 0x8000u) || (throughCdi && (bus.cdiConfig & (1u<<26)))) return;
        auto& receiver=nuonEnv.mpe[target];
        if (receiver.commctl & (COMM_DISABLED_BITS | COMM_RECV_BUFFER_FULL_BIT)) return;
        unsigned tag,period;
        if (!drive.cd->NextPacket(throughCdi,receiver.commrecv,tag,period)) {
            drive.nextPacket=SamsungDvdDrive::Never;
            return;
        }
        receiver.comminfo=(receiver.comminfo & 255) | (tag<<16);
        receiver.commctl=(receiver.commctl & ~COMM_SOURCE_ID_BITS) | COMM_RECV_BUFFER_FULL_BIT |
                         ((throughCdi ? COMM_ID_CDI : COMM_ID_AUDIO)<<16);
        receiver.TriggerInterrupt(INT_COMMRECV);
        drive.nextPacket=cycle+period;
        return;
    }
    if (drive.readGeneration != bus.cdiReadGeneration) {
        drive.readGeneration = bus.cdiReadGeneration;
        drive.continuing = false;
        if (drive.offset) {
            drive.SkipSector(cycle);
            return;
        }
    }
    if ((bus.cdiConfig & 0x1f) != 6 || (bus.cdiConfig & (1u << 26)) ||
        bus.cdiCommand != AriesBusConfig::CdiReadSector || dest >= 4 ||
        bus.cdiPostFilter != 4 || (bus.cdiCssControl & 0x81)) {
        drive.SkipSector(cycle);
        return;
    }
    if (!drive.offset && !drive.continuing && !(bus.cdiCssControl & 8u) && drive.sector != bus.cdiSectorId) {
        drive.SkipSector(cycle);
        return;
    }
    auto &receiver = nuonEnv.mpe[dest];
    if (receiver.commctl & COMM_DISABLED_BITS) {
        drive.nextPacket = cycle + 16;
        return;
    }
    if (!drive.offset && !drive.frame.Load(*drive.disc, drive.sector, drive.mediumSize)) {
        drive.nextPacket = SamsungDvdDrive::Never;
        return;
    }
    for (unsigned i = 0; i < 4; ++i) {
        const auto *p = drive.frame.bytes.data() + drive.offset + i * 4;
        receiver.commrecv[i] = (uint32(p[0]) << 24) | (uint32(p[1]) << 16) | (uint32(p[2]) << 8) | p[3];
    }
    const unsigned tag = drive.offset ? 0 : 0x20; // First byte of a new pack
    SignalCdiReceive(receiver, tag);
    drive.offset += 16;
    drive.nextPacket = cycle + SamsungDvdDrive::CyclesPerSector / (drive.frame.bytes.size() / 16);
    if (drive.offset == drive.frame.bytes.size()) {
        static const bool trace = getenv("NUANCE_PERF_EVENTS") != nullptr;
        static const bool traceSectors = getenv("NUANCE_TRACE_DVD_SEEKS") != nullptr;
        if (traceSectors || (trace && (drive.sector == *drive.requestedSector || drive.sector == DvdPhysicalFrame::DataStart)))
            log_printf("libretro: N501 DVD physical sector %06x delivered to MPE%u (%u bytes)\n", drive.sector, dest, drive.offset);
        drive.Advance();
        drive.offset = 0;
        drive.continuing = (bus.cdiCssControl & 4u) != 0;

    }
}

static void LoadSamsungSettings()
{
    samsungSpb = {};
    const char *system = nullptr;
    if (environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system) && system && *system) {
        const auto path = std::string(system) + "/nuance/dvd-n501_xaa_ver1.2.nic5";
        if (FILE *file = fopen(path.c_str(), "rb")) {
            samsungSpb.eeprom.present = fread(samsungSpb.eeprom.bytes.data(), 1, samsungSpb.eeprom.bytes.size(), file) == samsungSpb.eeprom.bytes.size() &&
                                    fgetc(file) == EOF && !ferror(file);
            fclose(file);
        }
    }
}

static void ResetSamsungPlayer(bool chipReset = false)
{
    samsungCs0TraceCount = 0;
    const uint32 debugConfig = nuonEnv.debugCtrl & NuonEnvironment::DebugCtrlConfigMask;
    if (chipReset) {
        // The drive is outside Aries. Drop the chip-side stream and keep
        // the mounted medium and the last position reported by the pickup.
        playerDrive.nextPacket = SamsungDvdDrive::Never;
        playerDrive.offset = 0;
        playerDrive.continuing = false;
        playerDrive.readGeneration = 0;
        playerDrive.mediaSince = 0;
    } else {
        samsungSally = {};
        samsungFrontPanel = {};
        playerDrive = {};
        playerDisk = {};
        playerDrive.disc = DiscSource::openDvd(frontendContentPath.c_str());
        if (!playerDrive.disc && !frontendContentPath.empty())
            playerDrive.cd = CdMedium::Open(frontendContentPath.c_str());
        playerDisk.image = playerDrive.disc;
        playerDisk.cd = playerDrive.cd;
        if (playerDisk.HasMedia())
            environ_cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, &playerDiskControl);
    }
    playerAudio = {};
    if (playerDrive.cd) playerAudio.sampleRate=44100;
    if (getenv("NUANCE_TRACE_IEC958")) {
        playerAudio.digitalSink = [](unsigned index, uint32 left, uint32 right) {
            if (index == 0)
                log_printf("libretro: N501 IEC 958 block start: control=%08x left=%08x right=%08x\n",
                           nuonEnv.busConfig.iecControl, left, right);
        };
    }
    playerControllers = {};
    previousRemoteKeys = 0;
    playerRaster = {};
    samsungSpb.command = {};
    samsungSpb.completed = false;
    if (!chipReset) samsungSpb.encoderRegisters = {};
    samsungSpb.encoderNext.reset();
    samsungSpb.eeprom.command = {};
    if (!chipReset) samsungSpb.eeprom.pointer = 0;
    samsungSpb.eeprom.pending.reset();
    ResetAriesScanout();
    if (!chipReset) {
        nuonEnv.flashEEPROM.DiscardSaveFile();
        nuonEnv.flashEEPROM.Reset();
        memcpy(nuonEnv.flashEEPROM.GetBasePointer(), n501Flash.data(), n501Flash.size());
    }
    ResetGuest(false, chipReset);
    if (chipReset) nuonEnv.debugCtrl = debugConfig;
    nuonEnv.busConfig.mainDma.memory = 0;
    nuonEnv.executePlayerFlash = true;
    RestoreCommTransmitter(0);
    onMissingCommDevice = PauseAtMissingDevice;
    // Model the internal loader handoff. NIC11 supplies the subsequent ODMA
    // commands and branch addresses. No stage-two data is preloaded.
    MPE &cpu = nuonEnv.mpe[0];
    DMALinear(cpu, (32u << 16) | (1u << 13), ROM_BIOS_BASE, MPE_IRAM_BASE);
    emuThreadWanted = false;
    SetFrameClock(false);
    cpu.Go();
    bRun = true;
    log_printf("libretro: N501 reset: MPE0 PC=%08x, 128-byte NIC11 bootstrap\n", cpu.pcexec);
}

void retro_reset(void)
{
    if (!game_loaded)
        return;

    const bool runningSamsung = !n501Flash.empty();
    if (samsungFastSelectedAtLoad || FastStartSelected() || SamsungBiosSelected() != runningSamsung || n501PalProfile != PalProfileSelected()) {
        if (LoadContent(frontendContentPath, true)) {
            retro_system_av_info av{};
            retro_get_system_av_info(&av);
            environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av);
        }
        return;
    }
    StopEmuThread();
    if (runningSamsung) {
        n501DvdRegionMask = SelectedDvdRegion();
        ResetSamsungPlayer();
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
        retro_message message{"Nuance: Could not restart the mounted content.", 240};
        environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
        return;
    }

    t3kScores::Open(scoresPath);
    nuonEnv.mpe[3].Go();
    while (nuonEnv.pendingCommRequests)
        DoCommBusController();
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
        if (requireOpenGL)
            return false;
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
    std::vector<uint8> flash;
    const bool fastStart = FastStartSelected();
    if (SamsungBiosSelected() && !fastStart) {
        if (!ReadSamsungFlash(flash)) return false;
    } else if (fastStart && !PlayerROM_IsImage(SamsungFlashPath().c_str())) {
        FirmwareNotice("Samsung DVD-N501 requires a valid NIC11 firmware image.");
        return false;
    } else if (!fastStart && path.empty()) {
        FirmwareNotice("Nuance BIOS requires a game. Load content to start.");
        return false;
    }
    if (restarting) StopEmuThread();
    if (!nuonEnv.flashEEPROM.SaveIfChanged()) {
        log_printf("libretro: could not write previous flash save\n");
        return false;
    }

    if (restarting) UnloadContent(false);
    frontendContentPath = path;
    samsungFastSelectedAtLoad = fastStart;
    n501PalProfile = PalProfileSelected();
    n501DvdRegionMask = SamsungBiosSelected() ? SelectedDvdRegion() : 0;
    nuonEnv.playerROMFile = fastStart ? SamsungFlashPath() : std::string();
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
        ApplyOverlayOptions();
        LoadSamsungSettings();
        ResetSamsungPlayer();
        game_loaded = true;
        reportedTargetHz = VideoTargetHz();
        reportedAudioRate = OutputAudioRate();
        return true;
    }
    // Find game file
    log_printf("libretro: ResolveGameFile(%s)...\n", path.c_str()); fflush(stderr);
    std::string gamePath;
    auto cd = fastStart && !path.empty() ? CdMedium::Open(path.c_str()) : nullptr;
    if (cd) {
        PlayerROM_SetDisc(path, std::move(cd));
        gamePath = SamsungFlashPath();
    } else if (path.empty()) {
        PlayerROM_SetDisc({});
        gamePath = SamsungFlashPath();
    } else {
        gamePath = ResolveGameFile(path.c_str());
        if (fastStart && !gamePath.empty() && !g_ISOPath.empty()) {
            PlayerROM_SetDisc(g_ISOPath);
            gamePath = SamsungFlashPath();
        }
    }
    log_printf("libretro: ResolveGameFile returned: '%s'\n", gamePath.c_str()); fflush(stderr);
    if (gamePath.empty()) {
        log_printf("libretro: cannot find NUON game in %s\n", path.c_str());
        CleanupArchives();
        return false;
    }

    log_printf("libretro: game file found: %s\n", gamePath.c_str()); fflush(stderr);

    // Initialize emulator
    // Find bios files - check system directory BEFORE Init (bios.cof is loaded during Init)
    const char* sysDir = nullptr;
    environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &sysDir);
    if (sysDir) {
        std::string biosPath = std::string(sysDir) + "/nuance/bios.cof";
        if (access(biosPath.c_str(), F_OK) == 0) {
            chdir((std::string(sysDir) + "/nuance").c_str());
            log_printf("libretro: bios dir: %s/nuance\n", sysDir); fflush(stderr);
        }
    }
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
            log_printf("libretro: %s\n", msg);
            struct retro_message rmsg = { msg, 600 };
            environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &rmsg);
            CleanupArchives();
            g_ISOPath.clear();
            g_ISOPrefix.clear();
            return false;
        }
    }

    log_printf("libretro: nuonEnv.Init()...\n"); fflush(stderr);
    ++emuClockEpoch;
    lastWorkerFieldUs = 0;
    nuonEnv.MPE3wait_fieldCounter = 0;
    VideoReset();
    controller = nullptr;
    spinners = {};
    ApplyInputOptions();
    const char* saveDir = nullptr;
    environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &saveDir);
    std::string contentName = path.empty() ? "Samsung DVD-N501" : path;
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
    SetVideoFrameRateLimit(0);
    log_printf("libretro: nuonEnv.Init() done\n"); fflush(stderr);


    // Load game
    nuonEnv.playerROMFile = fastStart ? SamsungFlashPath() : std::string();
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
    while (nuonEnv.pendingCommRequests) {
        log_printf("libretro: processing %d pending comm requests from init\n", nuonEnv.pendingCommRequests); fflush(stderr);
        DoCommBusController();
    }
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
    return LoadContent(game && game->path ? game->path : "", false);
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
    slotContentIdentified = false;
    tempest3000Loaded = false;
    SetVideoFrameRateLimit(0);
    n501Flash.clear();
    playerDrive = {};
    playerDisk = {};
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
    samsungFastSelectedAtLoad = false;
    n501DvdRegionMask = 0;
    n501PalProfile = false;
    CleanupArchives();
    g_ISOPath.clear();
    g_ISOPrefix.clear();
    mountedBootPath.clear();
    mountedBootPrefix.clear();
}

void retro_unload_game(void)
{
    UnloadContent(true);
}

static AriesTimer0 hardwareTimer0;

static void AdvancePlayerRaster(uint64 cycle)
{
    const uint64 deadline = playerRaster.next;
    if (!playerRaster.Advance(cycle)) return;
    nuonEnv.TriggerVideoInterrupt();
    static const bool trace = getenv("NUANCE_TRACE_RASTER") != nullptr;
    if (trace)
        log_printf("libretro: VDG compare line %u tick %u due %llu delivered %llu\n",
                   playerRaster.vertical, playerRaster.horizontal,
                   (unsigned long long)deadline, (unsigned long long)cycle);
}

void WriteAriesRasterTiming(uint32 reg, uint32 data)
{
    const uint64 cycle = scheduler.schedulerCycle;
    AdvancePlayerRaster(cycle);
    playerRaster.Write(reg, data, cycle);
}


bool WriteAriesAudioDma(uint32 reg, uint32 data)
{
    return playerAudio.Configure(nuonEnv, reg, data, scheduler.schedulerCycle);
}

bool StartAriesControllers(uint32 word)
{
    return playerControllers.Start(nuonEnv.busConfig, word, scheduler.schedulerCycle);
}

uint32 AriesControllerStatus()
{
    return scheduler.schedulerCycle < playerControllers.next && playerControllers.next != AriesControllerBus::Never ? 1u << 31 : 0;
}

uint32 ReadAriesAudioPointer() { return playerAudio.pointer; }

static void AdvanceAriesTimer0(uint64 cycle)
{
    if (hardwareTimer0.Advance(cycle))
        nuonEnv.ScheduleInterrupt(INT_SYSTIMER0);
}

bool AccessAriesTimer0(uint32 reg, bool write, uint32 &value)
{
    if (reg > 1 || (write && value > (reg ? 0xfffffu : 0xffu))) return false;
    const uint64 cycle = scheduler.schedulerCycle;
    AdvanceAriesTimer0(cycle);
    if (write) {
        hardwareTimer0.Write(reg, value);
        if (!reg) nuonEnv.busConfig.timerPrescale = value;
    } else {
        value = hardwareTimer0.Read(reg, cycle);
    }
    return true;
}
static unsigned schedulerEpoch = ~0u;
static uint64 lastHostTimingCheck;

static void EnsureSchedulerStarted(uint64 guestNow)
{
    if (schedulerEpoch == emuClockEpoch)
        return;
    scheduler = {};
    hardwareTimer0 = {};
    scheduler.lastTimer0Us = scheduler.lastTimer1Us = scheduler.lastVideoUs = scheduler.lastAudioUs = guestNow;
    scheduler.mpeCreditTime = guestNow;
    scheduler.mpeCredit = 1;
    schedulerEpoch = emuClockEpoch;
    lastHostTimingCheck = 0;
}

// timerPre=53 divides the Aries 54 MHz clock to one tick per microsecond.
bool WriteAriesTimer0(uint32 reload)
{
    if (reload > 0xfffffu) return false;
    const int period = reload ? int(reload + 1) : -1;
    if (nuonEnv.timer_rate[0] == period) return true;
    // A changed reload for a running hardware counter takes effect only at
    // rollover. Leave that operation pending until this path models it.
    if (nuonEnv.timer_rate[0] > 0) return false;
    const uint64 now = GuestTimeUs(useconds_since_start());
    EnsureSchedulerStarted(now);
    scheduler.lastTimer0Us = now;
    nuonEnv.timer_rate[0] = period;
    return true;
}

EmulationTimingState CaptureEmulationTiming()
{
    const auto clock = CaptureGuestClock(useconds_since_start());
    EnsureSchedulerStarted(clock.elapsedUs);
    return {clock, scheduler, {nuonEnv.timer_rate[0], nuonEnv.timer_rate[1], nuonEnv.timer_rate[2]}};
}

void RestoreEmulationTiming(const EmulationTimingState &state)
{
    RestoreGuestClock(state.clock, useconds_since_start());
    scheduler = state.scheduler;
    std::copy(state.timerRates.begin(), state.timerRates.end(), nuonEnv.timer_rate);
    schedulerEpoch = ++emuClockEpoch;
    lastHostTimingCheck = 0;
}

// Run the four MPEs, communication bus and devices up to the next video
// field. The frontend and the dedicated worker use the same field boundary.
static void RunEmulation(const bool bThreaded)
{
    nuonEnv.trigger_render_video = false;
    uint32 cycles = 0;
    const uint64 frame_budget_start = useconds_since_start();
    const uint64 guestStart = GuestTimeUs(frame_budget_start);
    EnsureSchedulerStarted(guestStart);
    auto &[last_time0, last_time1, last_time2, last_time3, mpeCredit, schedulerCycle,
           nextMpeCycle, mpeCreditTime, cycleFraction, init_frames] = scheduler;
    // Give the BIOS more execution time during the first 100 frames.
    const uint64 frame_budget_us = (init_frames < 100) ? 50000 : (n501PalProfile ? VideoFieldPeriodUs() : 16000u);
    if (init_frames < 100)
        ++init_frames;
    // No MPE runs faster than the real one: an Aries MPE executes at most one
    // packet per cycle of its 54 MHz clock. Games that do not wait for the
    // display, Tempest 3000 among them, otherwise play too fast once the host
    // can outrun the hardware. Elapsed host time supplies a common cycle budget
    // for the four processors. NUANCE_MPE_HZ=<packets per second>
    // changes the rate; 0 removes the limit.
    static const int64_t mpeHz = getenv("NUANCE_MPE_HZ") ? atoll(getenv("NUANCE_MPE_HZ")) : 54000000;
    const bool unlimited = fastForward && fastClockRate == 0.0;
    const uint64 clockHz = mpeHz > 0 ? uint64(mpeHz) : 54000000;
    uint64 clockCycle = schedulerCycle;
    if (!unlimited)
        cycleFraction = 0;
    while (bRun && !nuonEnv.trigger_render_video)
    {
        cycles++;

        // A native block can contain many packets. Schedule the MPE's next
        // turn at the end of that block so peers can run in the meantime.
        uint32 packetsThisRound = 0;
        if (unlimited || !mpeHz || mpeCredit > 0) {
            uint64 nextCycle = UINT64_MAX;
            for (int i = 3; i >= 0; --i) {
                MPE &mpe = nuonEnv.mpe[i];
                if (!(mpe.mpectl & MPECTRL_MPEGO) || (i == 3 && nuonEnv.MPE3wait_fieldCounter))
                    continue;
                if (nextMpeCycle[i] <= schedulerCycle) {
                    mpe.FetchDecodeExecute();
                    const uint32 packets = mpe.cycleCounter;
                    perf_packets[i] += packets;
                    packetsThisRound += packets;
                    nextMpeCycle[i] = schedulerCycle + std::max(1u, packets);
                }
                nextCycle = std::min(nextCycle, nextMpeCycle[i]);
            }
            if (nextCycle != UINT64_MAX) {
                if (!unlimited && mpeHz)
                    mpeCredit -= static_cast<int64_t>(nextCycle - schedulerCycle);
                schedulerCycle = nextCycle;
            } else if (unlimited) {
                // No runnable MPE. Let the devices reach their next interrupt.
                schedulerCycle += std::max<uint64>(1, clockHz * 16 / 1000000);
            } else if ((nuonEnv.bPEPump && PlayerROM_IsPlayerRunning()) ||
                       (nuonEnv.executePlayerFlash &&
                        std::min({hardwareTimer0.nextInterrupt, playerAudio.next, playerControllers.next, playerRaster.next, playerDrive.nextPacket}) != AriesTimer0::Never)) {
                // A halted MPE may be waiting for this timer. Let its clock
                // run even when there are no instruction packets to execute.
                const auto nextDevice = std::min({hardwareTimer0.nextInterrupt, playerAudio.next, playerControllers.next, playerRaster.next, playerDrive.nextPacket});
                uint64 idleCycles = std::min<uint64>(864, nextDevice > schedulerCycle ? nextDevice - schedulerCycle : 1);
                if (mpeHz) {
                    idleCycles = std::min<uint64>(idleCycles, mpeCredit);
                    mpeCredit -= static_cast<int64_t>(idleCycles);
                }
                schedulerCycle += idleCycles;
            }
        }
        const bool bIdleRound = (unlimited || mpeHz) && packetsThisRound == 0;

        if (schedulerCycle >= hardwareTimer0.nextInterrupt)
            AdvanceAriesTimer0(schedulerCycle);

        if (nuonEnv.executePlayerFlash && schedulerCycle >= playerRaster.next)
            AdvancePlayerRaster(schedulerCycle);
        if (nuonEnv.executePlayerFlash && schedulerCycle >= playerControllers.next)
            playerControllers.Advance(nuonEnv, schedulerCycle);
        if (nuonEnv.executePlayerFlash && schedulerCycle >= playerAudio.next)
            playerAudio.Advance(nuonEnv, schedulerCycle);
        if (nuonEnv.pendingCommRequests)
            DoCommBusController();

        if (nuonEnv.executePlayerFlash && (nuonEnv.debugCtrl & NuonEnvironment::SystemReset)) {
            log_printf("libretro: N501 Aries system reset requested by firmware\n");
            ResetSamsungPlayer(true);
            return; // The next field starts a fresh scheduler epoch.
        }

        if (nuonEnv.executePlayerFlash && nuonEnv.busConfig.pendingCdiReceiver != AriesBusConfig::NoCdiReceiver)
            DeliverCdiMasterResult();
        if (nuonEnv.executePlayerFlash && schedulerCycle >= playerDrive.nextPacket)
            AdvanceDvdInput(schedulerCycle);
        if (DiscBios::cdStreaming) DiscBios::AdvanceCd(schedulerCycle);

        if ((cycles % 5000) == 0 || bIdleRound ||
            (nuonEnv.IsAudioSampleInterruptEnabled() && (cycles & 127u) == 0))
        {
            if (bIdleRound && bThreaded)
                usleep(50);
            const uint64 hostNow = useconds_since_start();
            if (unlimited) {
                // A zero frontend rate means run freely. Retired scheduler
                // cycles advance every peripheral on the same virtual clock.
                // Keep sub-microsecond precision across checks and fields.
                cycleFraction += (schedulerCycle - clockCycle) * 1000000;
                AdvanceFrameClock(cycleFraction / clockHz);
                cycleFraction %= clockHz;
                clockCycle = schedulerCycle;
            } else if (fastForward) {
                // Timers still run while a busy MPE executes. Compress idle
                // waits, and use the frontend's target rate for busy periods.
                // Keep fractions by measuring from the start of this call.
                const uint64 due = guestStart + uint64((hostNow - frame_budget_start) * fastClockRate);
                const uint64 current = GuestTimeUs(hostNow);
                if (due > current)
                    AdvanceFrameClock(due - current);
                else if (bIdleRound || !mpeHz)
                    AdvanceFrameClock(16);
            }
            const uint64 new_time = GuestTimeUs(hostNow);
            {
                // NUANCE_PERF: report any gap of more than 20 ms between two looks
                // at the clock - the emulation stood still for that long.
                static const bool bStalls = getenv("NUANCE_PERF") != nullptr;
                if (bStalls && lastHostTimingCheck && hostNow - lastHostTimingCheck > 20000)
                    log_printf("libretro: perf: emulation stalled for %.0f ms (MPE pcs %08X %08X %08X %08X)\n", (hostNow - lastHostTimingCheck) / 1000.0,
                        nuonEnv.mpe[0].pcexec, nuonEnv.mpe[1].pcexec, nuonEnv.mpe[2].pcexec, nuonEnv.mpe[3].pcexec);
                lastHostTimingCheck = hostNow;
            }
            if (unlimited) {
                // Resume paced execution without accumulating catch-up credit.
                mpeCreditTime = new_time;
                mpeCredit = 1;
            } else if (mpeHz) {
                // At most 4 ms of credit, so a stall is not followed by a burst.
                const int64_t earned = (int64_t)((new_time - mpeCreditTime) * (uint64)mpeHz / 1000000);
                const int64_t most = (int64_t)mpeHz / 250;
                mpeCredit = std::min(most, mpeCredit + earned);
                mpeCreditTime = new_time;
            }
            // Keep shutdown and input responsive if a field takes unusually long.
            if (bThreaded && workerRequest.load(std::memory_order_relaxed) == WorkerRequest::Stop)
                break;
            if ((hostNow - frame_budget_start) >= ((unlimited || bThreaded) ? 300000 : frame_budget_us)) {
                static int flog = 0;
                if (flog < 5) { fprintf(stderr, "FRAME[%u]: %u cycles in %lums budget=%lums\n", init_frames, cycles, (unsigned long)(hostNow - frame_budget_start)/1000, (unsigned long)frame_budget_us/1000); flog++; }
                break;
            }

            PollSystemTimer2(new_time);

            if (nuonEnv.timer_rate[0] > 0 && new_time >= last_time0 + (uint64)nuonEnv.timer_rate[0]) {
                nuonEnv.ScheduleInterrupt(INT_SYSTIMER0); last_time0 = new_time;
            } else if (nuonEnv.timer_rate[0] <= 0) last_time0 = new_time;

            if (nuonEnv.timer_rate[1] > 0 && new_time >= last_time1 + (uint64)nuonEnv.timer_rate[1]) {
                nuonEnv.ScheduleInterrupt(INT_SYSTIMER1); last_time1 = new_time;
            } else if (nuonEnv.timer_rate[1] <= 0) last_time1 = new_time;

            {
                const uint64 vidRate = VideoFieldPeriodUs();
                if (new_time >= last_time2 + vidRate) {
                    IncrementVideoFieldCounter();
                    ++completedVideoFields;
                    if (!nuonEnv.executePlayerFlash || !playerRaster.configured)
                        nuonEnv.TriggerVideoInterrupt();
                    nuonEnv.trigger_render_video = true;
                    const uint32 fieldCounter = SwapBytes(*((uint32*)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]));
                    if (nuonEnv.MPE3wait_fieldCounter)
                        MediaAdvanceVideoWait(vidRate);
                    if (fieldCounter >= nuonEnv.MPE3wait_fieldCounter)
                        nuonEnv.MPE3wait_fieldCounter = 0;
                    // Keep the field phase across ordinary polling lateness. A
                    // long stall starts a new interval rather than creating
                    // a burst of guest interrupts for missed fields.
                    last_time2 += vidRate;
                    if (new_time - last_time2 >= vidRate)
                        last_time2 = new_time;
                }
            }

            // Audio: feed the host audio ring (RetroArch drains it via
            // DrainAudioRing below). Push one Nuon audio period when the game has
            // re-armed its HALF/WRAP interrupt and INT_AUDIO is not already
            // pending. The pacing interval is the period's TRUE playback duration
            // at the Nuon rate (AudioPeriodIntervalUs), not the 60Hz video field:
            // a period is half the game-chosen DMA buffer (1K..64K), so pacing on
            // the field overproduces for >4K buffers (RetroArch audio_sync then
            // throttles the whole frontend -> slowdown) and underruns for <4K.
            const uint64 audioIntervalUs = nuonEnv.AudioPeriodIntervalUs();
            if (audioIntervalUs > 0) {
                if (!nuonEnv.IsSampleAudioActive() && nuonEnv.pNuonAudioBuffer &&
                    (new_time >= last_time3 + audioIntervalUs) &&
                    ((nuonEnv.nuonAudioChannelMode & ENABLE_AUDIO_DMA && nuonEnv.IsAudioSampleInterruptEnabled()) ||
                     ((nuonEnv.nuonAudioChannelMode ^ nuonEnv.oldNuonAudioChannelMode) & (ENABLE_WRAP_INT | ENABLE_HALF_INT))) &&
                    ((((nuonEnv.mpe[0].intsrc & nuonEnv.mpe[0].inten1) | (nuonEnv.mpe[1].intsrc & nuonEnv.mpe[1].inten1) | (nuonEnv.mpe[2].intsrc & nuonEnv.mpe[2].inten1) | (nuonEnv.mpe[3].intsrc & nuonEnv.mpe[3].inten1)) & INT_AUDIO) == 0)) {
                    if (nuonEnv.TryPushAudioPeriod()) {
                        // Keep to the schedule, not to when this check happened to run:
                        // the check is only made every few thousand emulation steps and
                        // not at all between retro_run calls, so restarting the interval
                        // from "now" made every period a little late and delivered less
                        // audio than playback consumes - audible as gaps. If the game has
                        // fallen a whole period behind there is nothing to catch up to,
                        // so start again from here.
                        last_time3 += audioIntervalUs;
                        if (new_time - last_time3 >= audioIntervalUs)
                            last_time3 = new_time;
                    }
                }
            } else last_time3 = new_time;
            if (!nuonEnv.executePlayerFlash) nuonEnv.PumpSampleAudio(new_time);
        }

        nuonEnv.TriggerScheduledInterrupts();
    }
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

void retro_run(void)
{
    if (!game_loaded) return;
    const bool measure = TimingHud::Enabled();
    const auto stamp = [measure]() -> uint64_t {
        return measure ? std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count() : 0;
    };
    const auto runStart = stamp();
    TimingHud::FrameTimes times{};

    if (softwareFallbackNoticePending) {
        softwareFallbackNoticePending = false;
        retro_message message{ "Nuance: OpenGL unavailable. Using the software renderer.", 4 * VIDEO_HZ };
        environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
    }

    // Input
    input_poll_cb();
    std::array<uint16, NUON_GAMEPAD_PORTS> buttons{};
    for (unsigned port = 0; port < buttons.size(); ++port)
        if (nuonGamepadConnected[port])
            buttons[port] = GetInputButtons(port);
    bool optionsChanged = false;
    environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &optionsChanged);
    if (optionsChanged) UpdateStartModeVisibility();
    bool requestedFastForward = false;
    if (!environ_cb(RETRO_ENVIRONMENT_GET_FASTFORWARDING, &requestedFastForward))
        requestedFastForward = false;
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
    if (fastForward) {
        retro_throttle_state throttle{};
        fastClockRate = environ_cb(RETRO_ENVIRONMENT_GET_THROTTLE_STATE, &throttle) &&
            throttle.mode == RETRO_THROTTLE_FAST_FORWARD && throttle.rate >= 0
            ? throttle.rate / VideoTargetHz() : 1.0;
    }
    if (!presentSavedPicture)
        ApplyFrontendInput(buttons, optionsChanged);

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
        // Audio handed to the frontend against what continuous playback
        // needs. Less than the nominal rate means the game did not refill its
        // buffer in time and there are gaps in the sound.
        {
            log_printf("libretro: perf: audio %.0f frames/s delivered, %.0f needed for continuous sound\n", perfAudioFrames / secs, (double)nuonEnv.nuonAudioPlaybackRate);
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
                log_printf("libretro: perf: MPE%d per second: %.0f native blocks (%.1f packets each), %.0f packets interpreted, %.0f of them never compilable\n", i,
                    a64PerfNativeBlocks[i] / secs,
                    a64PerfNativeBlocks[i] ? (double)(perf_packets[i] - a64PerfInterpreted[i]) / a64PerfNativeBlocks[i] : 0.0,
                    a64PerfInterpreted[i] / secs, a64PerfNeverCompile[i] / secs);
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
                a64PerfNativeBlocks[i] = a64PerfInterpreted[i] = a64PerfNeverCompile[i] = 0;
            }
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

    const auto machineStart = stamp();
    if (presentSavedPicture)
        stateResume = StateResume::ResumeClock;
    else if (emuThreadWanted && !fastForward)
        RunWorkerField();
    else
        RunEmulation(false);
    times.machine = stamp() - machineStart;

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
        const bool sameWindow = sampleEpoch == emuClockEpoch && sampleFastForward == fastForward;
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
            sampleEpoch = emuClockEpoch;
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
    auto program = DiscBios::TakeProgram();
#ifdef NUANCE_DVD_PLAYBACK
    const bool returnToDvdMenu = DiscBios::TakeDvdReturn();
#else
    const bool returnToDvdMenu = false;
#endif
    if (!program.image.empty() || returnToDvdMenu) {
        // Switch at a frame boundary, after the guest's BIOS call has returned.
        // The disc remains mounted and retains its original save namespace.
        const std::string dvdBase = nuonEnv.GetDVDBase();
        t3kScores::Close();
#ifdef NUANCE_DVD_PLAYBACK
        const bool returningWithCookie = ResetDiscProgram(returnToDvdMenu || program.fromDvdMenu);
#else
        ResetGuest();
#endif
        uint32 entry = 0;
#ifdef NUANCE_DVD_PLAYBACK
        if (returnToDvdMenu) {
            if (LoadMountedProgram()) {
                entry = nuonEnv.mpe[3].pcexec;
                DiscBios::OpenDvdMenu(buttons[0], returningWithCookie);
            }
        } else
#endif
        {
            entry = LoadCoffImage(3, program.image.data() + program.offset,
                                  uint32(program.image.size()) - program.offset, true, false);
            const size_t slash = program.path.rfind('/');
            g_ISOPrefix = slash == std::string::npos ? "" : program.path.substr(0, slash);
            nuonEnv.SetDVDBaseFromFileName((dvdBase + program.path.substr(slash == std::string::npos ? 0 : slash + 1)).c_str());
#ifdef NUANCE_DVD_PLAYBACK
            if (entry && program.fromDvdMenu)
                DiscBios::DvdGameStarted(program);
#endif
        }
        tempest3000Loaded = false;
        ApplyVideoOptions();
        ApplyInputOptions();
        if (entry) {
            nuonEnv.mpe[3].pcexec = entry;
            nuonEnv.mpe[3].Go();
            while (nuonEnv.pendingCommRequests) DoCommBusController();
            if (returnToDvdMenu)
                log_printf("libretro: restarted DVD player after game exit\n");
            else
                log_printf("libretro: disc launcher started %s at %08x\n", program.path.c_str(), entry);
        } else {
            log_printf("libretro: could not start the disc program\n");
        }
    }
    t3kScores::ScoreFile highScores;
    const bool saveHighScores = t3kScores::Capture(highScores, false);
#ifdef NUANCE_DVD_PLAYBACK
    const auto dvdStart = stamp();
    if (!presentSavedPicture) DvdPresentation::Advance();
    const bool playingDvd = DvdPresentation::IsPlaying();
    const bool displayDvd = playingDvd && DiscBios::ShowDecodedVideo();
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
    if (targetHz != reportedTargetHz || audioRate != reportedAudioRate) {
        reportedTargetHz = targetHz;
        reportedAudioRate = audioRate;
        retro_system_av_info av{};
        retro_get_system_av_info(&av);
        environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av);
    }
    const SamsungFrontPanel* panel = !n501Flash.empty() && samsungPanelOptions.size && samsungFrontPanel.initialized
        ? &samsungFrontPanel : nullptr;
    const auto videoStart = stamp();
    if (omitPicture) {
        video_cb(nullptr, FB_WIDTH, FB_HEIGHT, 0);
    } else if (useSoftwareVideo) {
#ifdef NUANCE_DVD_PLAYBACK
        if (displayDvd)
            RenderSoftwareDvdVideo(framebuffer, dvdVideo, DiscBios::UsesPlayerOSD());
        else
#endif
            RenderSoftwareVideo(framebuffer);
        if (panel || TimingHud::Enabled()) TimingHud::DrawSoftware(framebuffer, FB_WIDTH, FB_HEIGHT, panel);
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
        if (displayDvd)
            RenderDvdVideo(FB_WIDTH, FB_HEIGHT, dvdVideo, DiscBios::UsesPlayerOSD());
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
    if (nuonEnv.executePlayerFlash)
        frames = playerAudio.Drain(audio_buffer, AUDIO_BUFFER_SIZE / 2);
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
        if (displayDvd) image = {};
#endif
        const auto now = stamp();
        times.run = now - runStart;
        TimingHud::Sample(now, completedVideoFields, emuClockEpoch, targetHz, fastForward,
                          !omitPicture && (useSoftwareVideo || gl_initialized), image, times);
    }
}

static bool canTransferSlot()
{
    if (!slotContentIdentified || PlayerROM_IsPlayerRunning() || PE_IsLoaded()) return false;
#ifdef NUANCE_DVD_PLAYBACK
    if (slotContent.dvd) return DiscBios::CanTransferDvdState();
#endif
    return DiscBios::CanSaveGameplay();
}

size_t retro_serialize_size(void)
{
    return game_loaded && n501Flash.empty() ? GameplaySlotSize() : 0;
}

bool retro_serialize(void *data, size_t size)
{
    if (!retro_serialize_size()) return false;
    if (!canTransferSlot()) return false;
    SlotInput input{};
    for (size_t i = 0; i < spinners.size(); ++i) {
        const auto &p = spinners[i];
        input.spinner[i] = {p.flywheelSpeed, p.mouseOwed, p.turnOwed, p.spinnerCount,
                            perfVidSyncTotal - p.turnGameFrame, p.spinnerIdleFrames};
    }
    input.controllerReady = controller != nullptr;
    input.scoresReady = t3kScores::ready;
    try {
        return WriteGameplaySlot(data, size, input, slotContent);
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool retro_unserialize(const void *data, size_t size)
{
    if (!retro_serialize_size()) return false;
    if (!canTransferSlot()) return false;
    SlotInput input{};
    try {
        if (!ReadGameplaySlot(data, size, input, slotContent, mountedBootPrefix)) return false;
    } catch (const std::bad_alloc &) {
        return false;
    }
    for (size_t i = 0; i < spinners.size(); ++i) {
        const auto &p = input.spinner[i];
        spinners[i] = {p.speed, p.mouse, p.turn, p.count,
                       perfVidSyncTotal - p.framesSinceTurn, p.idle};
    }
    // A paused frontend can wait arbitrarily long before asking for the next
    // picture. Keep the saved clock and the worker stopped until presentation.
    StopEmuThread();
    SetFrameClock(true);
    stateResume = StateResume::PresentSavedPicture;
    controller = input.controllerReady ? static_cast<ControllerData *>(
        nuonEnv.GetPointerToMemory(3, CONTROLLER_ADDRESS)) : nullptr;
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
