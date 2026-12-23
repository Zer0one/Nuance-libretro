// Aries system devices and the Samsung DVD-N501 board (see AriesBoard.h).
// Moved from libretro.cpp without changes in behaviour.

#include "AriesBoard.h"
#include "EngineLog.h"
#include "MachineScheduler.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "SamsungSally.h"
#include "video.h"
#include "comm.h"
#include "dma.h"
#include "hal_n501.h"
#include "mpe.h"
#include "pe_loader.h"
#include "PlayerDisc.h"
#include "player_rom.h"
#include "timer.h"
#include "FlashEEPROM.h"
#include "miniz.h"

#include <algorithm>
#include <bitset>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>
#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

extern NuonEnvironment nuonEnv;
extern bool bRun;

AriesAudioDma playerAudio;
AriesControllerBus playerControllers;
static std::bitset<PLAYER_REMOTE_KEYS> previousRemoteKeys;
// The player's POWER (AriesBoard.h)
static struct {
    PlayerPower state = PlayerPower::On;
    bool held = false;       // POWER held at the last poll: a press is its edge
    bool keyPending = false; // POWER not yet given to the firmware (LLE: the panel latch is busy)
    bool stored = false;     // the firmware wrote its settings after POWER
    bool powerOn = false;    // POWER in standby, for the host
    uint32 writes = 0;       // n501SettingsWrites when last looked at
    uint64 since = 0;        // machine cycle of POWER
    uint64 firstWrite = 0;   // machine cycles of the first and the last settings write after it
    uint64 lastWrite = 0;
} playerPower;
AriesRasterTimer playerRaster;
// RetroArch can request open, select and close while emulation is paused.
// Keep the first transition until MIC2 acknowledges it, then apply the last.
struct MountedDisc {
    std::shared_ptr<DiscSource> image;
    std::shared_ptr<CdMedium> cd;
    std::string path;
    // The host's number of the disc in its list, or of the empty tray
    unsigned number = 0;
    bool HasMedia() const { return image || cd; }
};
static struct : MountedDisc {
    // On the open tray: in the drive once it closes
    std::optional<MountedDisc> next;
    std::optional<bool> action;
    bool requestedOpen = false;
    bool keySent = false;
    // From a reset of the board until the player first writes on its display (a four byte message to the
    // panel) a key is lost. The tray opened during a game resets it.
    bool starting = false;
    unsigned waitFields = 0;
} playerDisk;
static unsigned mountCount;
extern std::string g_ISOPrefix;
// Told from the medium, so not in the save state
static bool discHasProgram = false;
SamsungSpb samsungSpb;
AriesTimer0 hardwareTimer0;

static SamsungSally samsungSally;
static SamsungFrontPanel samsungFrontPanel;

void TransferSamsungBoard(StateIO &io)
{
    playerAudio.TransferState(io);
    playerControllers.TransferState(io);
    playerRaster.TransferState(io);
    hardwareTimer0.TransferState(io);
    samsungSpb.TransferState(io);
    samsungSally.TransferState(io);
    samsungFrontPanel.TransferState(io);
    for (size_t key = 0; key < previousRemoteKeys.size(); ++key) {
        bool held = previousRemoteKeys[key];
        io.scalar(held);
        previousRemoteKeys[key] = held;
    }
    auto &power = playerPower;
    uint8 state = uint8(power.state);
    io.fields(state, power.held, power.keyPending, power.stored, power.powerOn, power.writes,
              power.since, power.firstWrite, power.lastWrite, n501SettingsWrites);
    if (state > uint8(PlayerPower::Off)) io.reject();
    else power.state = PlayerPower(state);
    auto &disk = playerDisk;
    io.optional(disk.action);
    io.fields(disk.requestedOpen, disk.keySent, disk.starting, disk.waitFields);
    if (disk.cd) disk.cd->TransferState(io);
    discDrive.TransferState(io);
    bool dvd = discDrive.disc != nullptr, cd = discDrive.cd != nullptr;
    io.fields(dvd, cd);
    if (!io.reading()) return;
    if (!io.good() || (dvd && !disk.image) || (cd && !disk.cd)) { io.reject(); return; }
    disk.next.reset();
    discDrive.disc = dvd ? disk.image : nullptr;
    discDrive.cd = cd ? disk.cd : nullptr;
    if (dvd && discDrive.offset && !discDrive.frame.Load(*discDrive.disc, discDrive.sector, discDrive.mediumSize)) io.reject();
}

bool PlayerAudioConsistent(const AriesBusConfig &bus) { return playerAudio.Consistent(bus); }

static bool DiscIdentity(const MountedDisc &disc, uint32 &id)
{
    id = 0;
    if (disc.cd) {
        id = disc.cd->Identity();
    } else if (disc.image) {
        std::array<uint8, 2048> volume;
        bool eof = false;
        if (disc.image->readAt(16 * volume.size(), volume.data(), volume.size(), eof) == volume.size())
            id = uint32(mz_crc32(MZ_CRC32_INIT, volume.data(), volume.size()));
    }
    return disc.HasMedia();
}

bool SamsungMediumIdentity(uint32 &id)
{
    return DiscIdentity(playerDisk, id);
}

static void (*boardNotice)(const char *text);

void SetSamsungBoardNotice(void (*notice)(const char *text))
{
    boardNotice = notice;
}

static void FirmwareNotice(const char *text)
{
    if (boardNotice) boardNotice(text);
}

static void PauseAtMissingDevice(uint32 sender, uint32 target)
{
    const MPE &mpe = nuonEnv.mpe[sender];
    EngineLogf("libretro: N501 MPE%u PC=%08x, unimplemented bus target %02x, packet %08x %08x %08x %08x, romCtrl=%08x, debugCtrl=%08x\n",
               sender, mpe.pcexec, target, mpe.commxmit[0], mpe.commxmit[1], mpe.commxmit[2], mpe.commxmit[3], nuonEnv.romCtrl, nuonEnv.debugCtrl);
    bRun = false;
    FirmwareNotice("Samsung DVD-N501: firmware paused at an unemulated board device.");
}

static unsigned samsungCs0TraceCount;

void SamsungFrontPanel::Receive(unsigned command, const uint8_t* bytes, unsigned length)
{
    if (length == 4 && command >= 0x0c && command <= 0x0e) {
        std::copy_n(bytes, numbers.size(), numbers.begin());
    } else if (length == 1) {
        switch (command) {
        case 0x00: state = bytes[0]; initialized = true; break;
        case 0x02: medium = bytes[0]; break;
        case 0x03: indicators = bytes[0]; break;
        case 0x04: repeat = bytes[0]; break;
        case 0x06: special = bytes[0]; break;
        case 0x07: speed = bytes[0]; break;
        case 0x08: intensity = bytes[0]; break;
        }
    }
}

SamsungFrontPanelView SamsungFrontPanel::View() const
{
    SamsungFrontPanelView view;
    // Owner's manual: lit while the player is plugged in and off, out once it is on
    view.standby = PlayerSwitchedOff();
    if (!initialized || state == 0 || state == 10 || state == 11 || PlayerSwitchedOff()) return view;
    view.shown = true;
    view.dim = intensity != 0;
    const bool playing = state == 4 || state == 5;
    const bool dvd = medium == 1;
    const bool music = medium == 2 || medium == 3 || medium == 4 || medium == 5;
    static const char* const discs[] = {"", "DVD", "VCD", "VCD", "CD", "SVCD"};
    if (medium < 6) view.disc = discs[medium];
    view.angle = indicators & 0x20;
    view.threeD = indicators & 0x40;
    if (repeat) view.repeat = repeat >= 4 ? "A-B" : "REPEAT";
    view.lpcm = indicators & 4;
    view.dolby = indicators & 2;
    view.dts = indicators & 8;
    view.mp3 = indicators & 0x80;
    view.mpeg = indicators & 0x10;
    if (playing && (special & 0x20) && !(numbers[0] & 1)) {
        std::snprintf(view.text, sizeof(view.text), "  HDCD");
    } else if (playing) {
        const unsigned minutes = numbers[1], seconds = numbers[0];
        char prefix[5] = "    ";
        if (dvd) {
            view.title = view.chapter = true;
            std::snprintf(prefix, sizeof(prefix), "%02u%02u", numbers[3] % 100u, numbers[2] % 100u);
        } else if (music) {
            view.track = true;
            // On CD-DA the firmware sends index in byte 2 and track in byte 3.
            const unsigned track = medium == 4 ? numbers[3] : numbers[2];
            std::snprintf(prefix, sizeof(prefix), "  %02u", track % 100u);
        }
        std::snprintf(view.text, sizeof(view.text), "%s%u%02u%02u", prefix, minutes / 60, minutes % 60, seconds % 60);
        view.clock = true;
    } else {
        const char* message = nullptr;
        switch (state) {
        case 1: message = "CLOSE"; break;
        case 2: message = "OPEN"; break;
        case 3: message = "STOP"; break;
        case 6: message = "MENU"; break;
        case 7: message = "LOAD"; break;
        case 8: message = "SETUP"; break;
        }
        if (message) std::snprintf(view.text, sizeof(view.text), "  %s", message);
    }
    if (state == 5) view.symbol = SamsungFrontPanelView::Symbol::Pause;
    else if (state == 4) view.symbol = speed & 0x80 ? SamsungFrontPanelView::Symbol::Reverse : SamsungFrontPanelView::Symbol::Play;
    return view;
}

static bool PlayerReportedOpen()
{
    return playerDisk.action ? playerDisk.requestedOpen : discDrive.trayOpen;
}

bool SamsungTraySetEjectState(bool open)
{
    if (!PlayerFirmwareRunning()) return false;
    playerDisk.requestedOpen = open;
    if (!playerDisk.action && open != discDrive.trayOpen) playerDisk.action = open;
    return true;
}

bool SamsungTrayReportedOpen()
{
    return PlayerReportedOpen();
}

static std::optional<MountedDisc> OpenDisc(const std::string &path, unsigned number)
{
    MountedDisc mounted;
    mounted.path = path;
    mounted.number = number;
    if (path.empty()) return mounted;
    PlayerDisc disc = OpenPlayerDisc(path);
    if (!disc) return {};
    mounted.cd = std::move(disc.cd);
    // The HLE player's own files and streams come from the image as the host reads it (PE_SetDiscImage)
    mounted.image = disc.dvd && !nuonEnv.executePlayerFlash ? DiscSource::open(path.c_str()) : std::move(disc.dvd);
    return mounted;
}

static void PutInDrive(MountedDisc &&disc)
{
    static_cast<MountedDisc &>(playerDisk) = std::move(disc);
    ++mountCount;
    playerDisk.next.reset();
    if (nuonEnv.executePlayerFlash) discHasProgram = HasNuonProgram({playerDisk.image, playerDisk.cd}, playerDisk.path);
    else PlayerROM_ChangeDisc(playerDisk.path, playerDisk.cd);
    // The audio clock, as at the board reset
    if (playerDisk.HasMedia()) playerAudio.sampleRate = playerDisk.cd ? 44100 : AriesAudioDma::Rate;
}

unsigned SamsungDiscNumber()
{
    return playerDisk.next ? playerDisk.next->number : playerDisk.number;
}

void SamsungSetDiscNumber(const std::string &path, unsigned number)
{
    playerDisk.path = path;
    playerDisk.number = number;
}

bool SamsungSelectDisc(const std::string &path, unsigned number)
{
    if (!PlayerFirmwareRunning() || !PlayerReportedOpen()) return false;
    // The disc still in the drive goes back in as it is
    if (number == playerDisk.number && path == playerDisk.path) {
        playerDisk.next.reset();
        return true;
    }
    auto disc = OpenDisc(path, number);
    if (!disc) return false;
    playerDisk.next = std::move(disc);
    return true;
}

static void LoadDrive()
{
    discDrive.disc = playerDisk.image;
    discDrive.cd = playerDisk.cd;
    if (!nuonEnv.executePlayerFlash) discDrive.halModel = playerDisk.HasMedia();
}

bool SamsungMountDisc(const std::string &path, unsigned number)
{
    auto disc = OpenDisc(path, number);
    if (!disc) return false;
    PutInDrive(std::move(*disc));
    LoadDrive();
    return true;
}

unsigned SamsungMountCount() { return mountCount; }

struct SamsungDiscKeeper::Kept {
    MountedDisc disc;
    std::optional<MountedDisc> next;
    bool halModel;
    unsigned sampleRate;
    std::string prefix;
};
SamsungDiscKeeper::SamsungDiscKeeper() = default;
SamsungDiscKeeper::~SamsungDiscKeeper() = default;

void SamsungDiscKeeper::Keep()
{
    kept.reset(new Kept{playerDisk, playerDisk.next, discDrive.halModel, playerAudio.sampleRate, g_ISOPrefix});
}

void SamsungDiscKeeper::PutBack()
{
    if (!kept) return;
    PutInDrive(std::move(kept->disc));
    LoadDrive();
    playerDisk.next = std::move(kept->next);
    discDrive.halModel = kept->halModel;
    playerAudio.sampleRate = kept->sampleRate;
    g_ISOPrefix = kept->prefix;
    kept.reset();
}

bool SamsungDiscIdentity(const std::string &path, uint32 &id)
{
    const auto disc = OpenDisc(path, 0);
    id = 0;
    return disc && DiscIdentity(*disc, id);
}

bool IsDiscPlaylist(const std::string &path)
{
    return path.size() > 4 && !strcasecmp(path.c_str() + path.size() - 4, ".m3u");
}

static std::vector<std::string> ReadDiscPlaylist(const std::string &path)
{
    std::vector<std::string> discs;
    FILE *file = fopen(path.c_str(), "rb");
    if (!file) return discs;
    std::string text;
    char buffer[4096];
    for (size_t n; (n = fread(buffer, 1, sizeof(buffer), file)) != 0;) text.append(buffer, n);
    fclose(file);
    if (!text.compare(0, 3, "\xef\xbb\xbf")) text.erase(0, 3);
    const size_t slash = path.find_last_of("/\\");
    const std::string folder = slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find_first_of("\r\n", at), text.size());
        std::string line = text.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && isspace((unsigned char)line.back())) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const bool absolute = line[0] == '/' || line[0] == '\\' || (line.size() > 1 && line[1] == ':');
        discs.push_back(absolute ? line : folder + line);
    }
    return discs;
}

bool SamsungDiscList::Open(const std::string &content)
{
    discs.clear();
    if (IsDiscPlaylist(content)) discs = ReadDiscPlaylist(content);
    else if (!content.empty()) discs.push_back(content);
    return !discs.empty() || content.empty();
}

unsigned SamsungDiscList::Index() const
{
    return std::min(SamsungDiscNumber(), Count());
}

std::string SamsungDiscList::Path(unsigned index) const
{
    return index < discs.size() ? discs[index] : std::string();
}

std::string SamsungDiscList::Label(unsigned index) const
{
    std::string name = Path(index);
    name.erase(0, name.find_last_of("/\\") + 1);
    return name.substr(0, name.find_last_of('.'));
}

bool SamsungDiscList::Select(unsigned index)
{
    index = std::min(index, Count());
    const std::string path = Path(index);
    return SamsungSelectDisc(path, path.empty() ? ~0u : index);
}

bool SamsungDiscList::Add(const std::string &path)
{
    uint32 volume;
    if (!SamsungDiscIdentity(path, volume)) return false;
    discs.push_back(path);
    return true;
}

// The front panel MCU sends the remote's keys to the firmware as codes, which
// the HAL turns into key numbers with its table at $80777C5C. Its inverse:
// the code for each key number, 0xff for a key without one. Code 0x0c is the
// tray key, 13 or 14 for the HAL (TrayKey).
static const std::array<uint8, PLAYER_REMOTE_KEYS> panelCodes = [] {
    std::array<uint8, PLAYER_REMOTE_KEYS> codes;
    codes.fill(0xff);
    static constexpr uint8 table[][2] = { // code, key number
        {0x0a,0x0b},{0x0b,0x0c},{0x0c,PLAYER_TRAY_KEY},{0x0e,0x0f},{0x0f,0x10},{0x11,0x11},{0x12,0x12},
        {0x13,0x13},{0x14,0x14},{0x16,0x19},{0x17,0x1a},{0x18,0x1b},{0x19,0x1c},
        {0x1a,0x1d},{0x1b,0x1e},{0x1c,0x1f},{0x1d,0x20},{0x1e,0x21},{0x1f,0x22},
        {0x20,0x23},{0x21,0x24},{0x22,0x25},{0x23,0x26},{0x25,0x29},{0x26,0x2a},
        {0x27,0x46},{0x28,0x2c},{0x29,0x2d},{0x2a,0x2e},{0x2b,0x28},{0x30,0x18},
        {0x31,0x2f},{0x32,0x34},{0x33,0x35},{0x34,0x36},{0x3e,0x47},
    };
    for (uint8 digit = 0; digit < 10; ++digit) codes[digit] = digit;
    for (const auto &entry : table) codes[entry[1]] = entry[0];
    return codes;
}();

// The OPEN/CLOSE key: the HAL turns the panel's code 0x0c into key number 14 with the tray
// closed and 13 with it open ($8076AE92, after TRAYGETSTATUS).
static uint8 TrayKey()
{
    return discDrive.trayOpen ? 13 : 14;
}

PlayerPower PlayerPowerState()
{
    return playerPower.state;
}

bool PlayerSwitchedOff()
{
    return playerPower.state == PlayerPower::Off;
}

void PlayerPowerOn()
{
    // POWER still held from switching the player on is not a new press
    const bool held = playerPower.held;
    playerPower = {};
    playerPower.held = held;
}

bool TakePlayerPowerOn()
{
    return std::exchange(playerPower.powerOn, false);
}

static void PressPlayerPower()
{
    if (playerPower.state == PlayerPower::Off) {
        playerPower.powerOn = true;
    } else if (playerPower.state == PlayerPower::On) {
        playerPower.state = PlayerPower::SwitchingOff;
        playerPower.keyPending = true;
        playerPower.stored = false;
        playerPower.writes = n501SettingsWrites;
        playerPower.since = MachineCycle();
        EngineLog("Samsung DVD-N501: POWER, the player switches off\n");
    }
}

// LLE: the front panel sends the key's code once its latch is free. HLE: the HAL model's queue.
static void DeliverPlayerPower()
{
    if (!playerPower.keyPending) return;
    if (!nuonEnv.executePlayerFlash) {
        playerPower.keyPending = !RemotePress(uint8(PLAYER_POWER_KEY));
    } else if (!(samsungSally.status & 8) && samsungSally.ReceivePanel(0, panelCodes[PLAYER_POWER_KEY])) {
        playerPower.keyPending = false;
    }
}

// The firmware starts storing its settings within a tenth of a second of POWER (0.01 to 0.07 s of
// machine time in the menus and during CD and DVD playback, LLE and HLE); in LLE the EEPROM's page
// writes go on for about 0.2 s. A program that does not answer POWER, such as a NUON game the player
// started, stores nothing: the player goes off half a second after POWER, as when its power is cut.
static void AdvancePlayerPower(bool notify)
{
    if (playerPower.state != PlayerPower::SwitchingOff) return;
    constexpr uint64 answerCycles = MACHINE_CLOCK_HZ / 2, quietCycles = MACHINE_CLOCK_HZ / 2, limitCycles = MACHINE_CLOCK_HZ * 10;
    const uint64 now = MachineCycle();
    if (n501SettingsWrites != playerPower.writes) {
        playerPower.writes = n501SettingsWrites;
        if (!playerPower.stored) playerPower.firstWrite = now;
        playerPower.stored = true;
        playerPower.lastWrite = now;
    }
    if (playerPower.stored ? now - playerPower.lastWrite < quietCycles && now - playerPower.since < limitCycles
                           : now - playerPower.since < answerCycles)
        return;
    playerPower.state = PlayerPower::Off;
    playerPower.keyPending = false;
    const double seconds = double(now - playerPower.since) / MACHINE_CLOCK_HZ;
    if (playerPower.stored)
        EngineLogf("Samsung DVD-N501: switched off %.2f s after POWER, settings stored from %.2f s\n", seconds,
                   double(playerPower.firstWrite - playerPower.since) / MACHINE_CLOCK_HZ);
    else
        EngineLogf("Samsung DVD-N501: switched off %.2f s after POWER, no settings stored\n", seconds);
    if (!playerPower.stored && notify)
        FirmwareNotice("Samsung DVD-N501: switched off without storing its settings.");
}

bool SwitchPlayerOffBeforeClose(bool (*runField)(), double maxSeconds)
{
    if (!PlayerFirmwareRunning() || playerPower.state == PlayerPower::Off) return true;
    if (playerPower.state == PlayerPower::On) PressPlayerPower();
    // A firmware that stopped running freely (unemulated device, wrong code) must not hold the host
    const uint64 limit = MachineCycle() + uint64(maxSeconds * MACHINE_CLOCK_HZ);
    const uint64 hostLimit = useconds_since_start() + uint64(maxSeconds * 1e6);
    while (playerPower.state == PlayerPower::SwitchingOff && MachineCycle() < limit && useconds_since_start() < hostLimit) {
        DeliverPlayerPower();
        if (!runField()) break;
        AdvancePlayerPower(false);
    }
    if (playerPower.state != PlayerPower::Off)
        EngineLogf("Samsung DVD-N501: closed %.2f s after POWER, before the player was off%s\n",
                   double(MachineCycle() - playerPower.since) / MACHINE_CLOCK_HZ, playerPower.stored ? "" : ", the settings not stored");
    return playerPower.stored;
}

void PollPlayerRemote(const std::bitset<PLAYER_REMOTE_KEYS> &held)
{
    // POWER goes by the player's power state; a player switching off or off takes no other key.
    if (held[PLAYER_POWER_KEY] && !playerPower.held) PressPlayerPower();
    playerPower.held = held[PLAYER_POWER_KEY];
    DeliverPlayerPower();
    AdvancePlayerPower(true);
    if (playerPower.state != PlayerPower::On) {
        previousRemoteKeys = held;
        return;
    }
    std::bitset<PLAYER_REMOTE_KEYS> pressed = held;
    pressed.reset(PLAYER_POWER_KEY);
    // A tray request from the frontend goes to the player as its OPEN/CLOSE key, and waits for the
    // tray command: MIC2 command 07 or 08 in Full, TRAYOPEN or TRAYCLOSE to the HAL model in Fast.
    if (playerDisk.action && !playerDisk.starting) {
        if (++playerDisk.waitFields > 10 * VIDEO_HZ) {
            FirmwareNotice("Samsung DVD-N501: the player did not respond to the tray command.");
            if (!discDrive.trayOpen) playerDisk.next.reset();
            playerDisk.action.reset();
            playerDisk.keySent = false;
            playerDisk.waitFields = 0;
        } else if (!playerDisk.keySent && !nuonEnv.executePlayerFlash) {
            RemotePress(TrayKey());
            playerDisk.keySent = true;
        } else if (!playerDisk.keySent && !(samsungSally.status & 8)) {
            // NIC11 maps panel code 0x0c to its state-dependent tray event.
            playerDisk.keySent = samsungSally.ReceivePanel(0, 0x0c);
        }
    }
    if (!nuonEnv.executePlayerFlash) {
        // Fast: the HAL model queues the key numbers (hal_n501.cpp).
        for (unsigned key = 0; key < pressed.size(); ++key)
            if (pressed[key] && !previousRemoteKeys[key]) RemotePress(key == PLAYER_TRAY_KEY ? TrayKey() : uint8(key));
        previousRemoteKeys = pressed;
        return;
    }
    // A held key sends one press. Keep a held new press eligible until the
    // front panel can deliver it through Sally's receive latch.
    previousRemoteKeys &= pressed;
    for (unsigned key = 0; key < pressed.size(); ++key) {
        if (!pressed[key] || previousRemoteKeys[key]) continue;
        if (panelCodes[key] == 0xff) {
            previousRemoteKeys.set(key);
            continue;
        }
        if (!(samsungSally.status & 8) && samsungSally.ReceivePanel(0, panelCodes[key]))
            previousRemoteKeys.set(key);
        break;
    }
}

void PollPlayerRemoteKeys(const int *vkeys, unsigned count, uint16 padButtons)
{
    constexpr int numpad0 = 0x60; // VK_NUMPAD0
    std::bitset<PLAYER_REMOTE_KEYS> held;
    for (unsigned i = 0; i < count; ++i) {
        const int vkey = vkeys[i] >= '0' && vkeys[i] <= '9' ? numpad0 + (vkeys[i] - '0') : vkeys[i];
        const int key = RemoteKeyForVKey(vkey);
        if (key >= 0 && unsigned(key) < held.size()) held.set(key);
    }
    static constexpr struct { uint16 button; uint8 key; } arrows[] = {
        {CTRLR_DPAD_UP, 25}, {CTRLR_DPAD_DOWN, 26}, {CTRLR_DPAD_LEFT, 27}, {CTRLR_DPAD_RIGHT, 28},
    };
    for (const auto &arrow : arrows)
        if (padButtons & arrow.button) held.reset(arrow.key);
    PollPlayerRemote(held);
}

AriesControllerBus::Input &AriesControllerInput(unsigned port)
{
    return playerControllers.inputs[port];
}

void SetPlayerTray(bool open)
{
    if (playerDisk.action == open) {
        playerDisk.action.reset();
        if (playerDisk.requestedOpen != open) playerDisk.action = playerDisk.requestedOpen;
        playerDisk.keySent = false;
        playerDisk.waitFields = 0;
    }
    if (discDrive.trayOpen == open) return;
    if (!open) {
        if (playerDisk.next) PutInDrive(MountedDisc(std::move(*playerDisk.next)));
        LoadDrive();
    }
    discDrive.SetTray(open, MachineCycle());
    EngineLogf("libretro: N501 tray command, DVD tray %s\n", open ? "open" : "closed");
}

bool SamsungCs0Access(uint32 mpe, uint32 pc, uint32 flags, uint32 address, uint32 &value, bool scalar)
{
    static const bool trace = getenv("NUANCE_PERF_EVENTS") != nullptr;
    const bool read = (flags & (1u << 13)) != 0;
    const bool handled = scalar && samsungSally.Access(read, address - 0x90000000u, value);
    if (handled && !read && address == 0x90000010 && (samsungSally.count & 8) && samsungSally.txSize == 4)
        playerDisk.starting = false;
    if (handled && !read && address == 0x90000010 && (samsungSally.count & 8))
        samsungFrontPanel.Receive(samsungSally.frontPanelMode, samsungSally.tx, samsungSally.txSize);
    if (handled && !read && address == 0x90000010 && !(samsungSally.count & 8) &&
        discDrive.cd && !discDrive.trayOpen && samsungSally.txSize == 4 &&
        samsungSally.tx[0] == 0x0b) {
        const auto* msf = samsungSally.tx+1;
        discDrive.PlayCd(msf[0]*4500u + msf[1]*75u + msf[2], MachineCycle());
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 1 && discDrive.cd && !discDrive.trayOpen) {
        if (samsungSally.tx[0] == 0x01 || samsungSally.tx[0] == 0x06)
            discDrive.StopCd();
        if (samsungSally.tx[0] == 0x43) samsungSally.ReceivePosition(discDrive.cd->PositionQ());
        if (samsungSally.tx[0] == 0x41) discDrive.cd->RewindToc();
        if (samsungSally.tx[0] == 0x42 && !samsungSally.receiveCount && !(samsungSally.status & 1))
            samsungSally.ReceiveDriveStatus(discDrive.cd->ReadToc());
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 1 &&
        samsungSally.tx[0] == 0x40 && !samsungSally.receiveCount && !(samsungSally.status & 1)) {
        const auto reply = discDrive.Status(MachineCycle());
        samsungSally.ReceiveDriveStatus(reply);
        if (trace)
            EngineLogf("libretro: N501 drive status RX %02x %02x %02x %02x %02x, DVD sectors read=%u\n",
                       reply[0], reply[1], reply[2], reply[3], reply[4], discDrive.sectorsRead);
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 1) {
        if (samsungSally.tx[0] == 7) SetPlayerTray(true);
        if (samsungSally.tx[0] == 8) SetPlayerTray(false);
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 5 && samsungSally.tx[0] == 5) {
        discDrive.RequestSector(samsungSally.tx + 1, MachineCycle());
        static const bool traceSeeks = getenv("NUANCE_TRACE_DVD_SEEKS") != nullptr;
        if ((trace || traceSeeks) && discDrive.requestedSector)
            EngineLogf("libretro: N501 drive command 05 queued physical sector %08x, CDI command=%u, filter=%06x\n",
                       *discDrive.requestedSector, nuonEnv.busConfig.cdiCommand, nuonEnv.busConfig.cdiSectorId);
    }
    if (trace && handled && !read && address == 0x90000010) {
        EngineLogf("libretro: N501 Sally TX %s mode=%u bytes=%u buffer=%02x %02x %02x %02x %02x\n",
                   (samsungSally.count & 8) ? "panel" : "drive", samsungSally.frontPanelMode,
                   samsungSally.txSize, samsungSally.tx[0], samsungSally.tx[1], samsungSally.tx[2],
                   samsungSally.tx[3], samsungSally.tx[4]);
    }
    if (!handled || (trace && samsungCs0TraceCount < 24)) {
        ++samsungCs0TraceCount;
        EngineLogf("libretro: N501 CS0 MPE%u PC=%08x flags=%08x address=%08x data=%08x %s\n",
                   mpe, pc, flags, address, value, handled ? "completed" : "pending");
    }
    if (!handled) {
        bRun = false;
        FirmwareNotice("Samsung DVD-N501: firmware paused at an unemulated CS0 board operation.");
    }
    return handled;
}

bool LoadSamsungEeprom(const std::string &path)
{
    samsungSpb = {};
    static_assert(sizeof(samsungSpb.eeprom.bytes) == N501_EEPROM_SIZE);
    const bool read = N501ReadSettings(path, samsungSpb.eeprom.bytes.data());
    samsungSpb.eeprom.present = true;
    // The chip's copy; it goes to the settings file when the firmware writes a page
    N501ApplyEepromSettings(samsungSpb.eeprom.bytes.data());
    return read;
}

void StoreSamsungEeprom()
{
    if (!samsungSpb.eeprom.written) return;
    samsungSpb.eeprom.written = false;
    static bool told; // once, not for every page of the same change
    if (N501WriteSettingsFile(samsungSpb.eeprom.bytes.data())) told = false;
    else if (!std::exchange(told, true))
        FirmwareNotice("Samsung DVD-N501: the player settings file could not be written.");
}

bool LoadSamsungSettings(const char *system)
{
    return LoadSamsungEeprom(system && *system ? std::string(system) + "/nuance/dvd-n501_xaa_ver1.2.nic5" : std::string());
}

SamsungFlashRead ReadSamsungFlash(const std::string &path, std::vector<uint8> &image)
{
    FILE *file = path.empty() ? nullptr : fopen(path.c_str(), "rb");
    if (!file) return SamsungFlashRead::Missing;
    image.resize(DEFAULT_EEPROM_SIZE);
    const bool valid = fread(image.data(), 1, image.size(), file) == image.size() &&
                       fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (!valid || mz_crc32(MZ_CRC32_INIT, image.data(), image.size()) != 0x0285411eu) {
        image.clear();
        return SamsungFlashRead::Invalid;
    }
    return SamsungFlashRead::Ok;
}

uint32 BeginSamsungBoardReset(bool chipReset, const std::string &frontendContentPath, const std::vector<uint8> &n501Flash)
{
    samsungCs0TraceCount = 0;
    const uint32 debugConfig = nuonEnv.debugCtrl & NuonEnvironment::DebugCtrlConfigMask;
    if (chipReset) {
        // The drive is outside Aries. Drop the chip-side stream and keep
        // the mounted medium and the last position reported by the pickup.
        discDrive.nextPacket = DiscDrive::Never;
        discDrive.offset = 0;
        discDrive.continuing = false;
        discDrive.readGeneration = 0;
        discDrive.mediaSince = 0;
        playerDisk.keySent = false;
        playerDisk.waitFields = 0;
    } else {
        PlayerPowerOn();
        samsungSally = {};
        samsungFrontPanel = {};
        discDrive = {};
        const unsigned number = playerDisk.number;
        playerDisk = {};
        playerDisk.number = number;
        playerDisk.path = frontendContentPath;
        PlayerDisc disc = OpenPlayerDisc(frontendContentPath);
        discHasProgram = HasNuonProgram(disc, frontendContentPath);
        discDrive.disc = std::move(disc.dvd);
        discDrive.cd = std::move(disc.cd);
        playerDisk.image = discDrive.disc;
        playerDisk.cd = discDrive.cd;
    }
    playerDisk.starting = true;
    playerAudio = {};
    if (discDrive.cd) playerAudio.sampleRate=44100;
    if (getenv("NUANCE_TRACE_IEC958")) {
        playerAudio.digitalSink = [](unsigned index, uint32 left, uint32 right) {
            if (index == 0)
                EngineLogf("libretro: N501 IEC 958 block start: control=%08x left=%08x right=%08x\n",
                           nuonEnv.busConfig.iecControl, left, right);
        };
    }
    playerControllers = {};
    previousRemoteKeys.reset();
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
        // The flash copy gets the DVD region and the TV systems; the file is never written
        N501PatchFirmware(nuonEnv.flashEEPROM.GetBasePointer(), uint32(n501Flash.size()));
    }
    return debugConfig;
}

void FinishSamsungBoardReset(bool chipReset, uint32 debugConfig)
{
    if (chipReset) nuonEnv.debugCtrl = debugConfig;
    nuonEnv.busConfig.mainDma.memory = 0;
    nuonEnv.executePlayerFlash = true;
    RestoreCommTransmitter(0);
    onMissingCommDevice = PauseAtMissingDevice;
    // Model the internal loader handoff. NIC11 supplies the subsequent ODMA
    // commands and branch addresses. No stage-two data is preloaded.
    MPE &cpu = nuonEnv.mpe[0];
    DMALinear(cpu, (32u << 16) | (1u << 13), ROM_BIOS_BASE, MPE_IRAM_BASE);
    cpu.Go();
    bRun = true;
    EngineLogf("libretro: N501 reset: MPE0 PC=%08x, 128-byte NIC11 bootstrap\n", cpu.pcexec);
}

void SamsungDriveMediaLoaded()
{
    const unsigned number = playerDisk.number;
    const std::string path = playerDisk.path;
    playerDisk = {};
    playerDisk.number = number;
    playerDisk.path = path;
    playerDisk.image = discDrive.disc;
    playerDisk.cd = discDrive.cd;
    // The audio clock, as at the board reset
    playerAudio.sampleRate = discDrive.cd ? 44100 : AriesAudioDma::Rate;
}

void ClearSamsungMedia()
{
    discDrive = {};
    playerDisk = {};
    // Idle devices are never due: the scheduler runs them without asking for the mode
    playerAudio = {};
    playerControllers = {};
    playerRaster = {};
}

bool SamsungDiscHasProgram() { return discHasProgram; }

bool PlayerFirmwareRunning()
{
    return nuonEnv.executePlayerFlash || PlayerROM_IsPlayerRunning();
}

bool PlayerDrivesAriesDevices()
{
    return nuonEnv.executePlayerFlash || (PlayerROM_IsPlayerRunning() && PE_IsLoaded());
}

void AdvancePlayerRaster(uint64 cycle)
{
    const uint64 deadline = playerRaster.next;
    if (!playerRaster.Advance(cycle)) return;
    nuonEnv.TriggerVideoInterrupt();
    static const bool trace = getenv("NUANCE_TRACE_RASTER") != nullptr;
    if (trace)
        EngineLogf("libretro: VDG compare line %u tick %u due %llu delivered %llu\n",
                   playerRaster.vertical, playerRaster.horizontal,
                   (unsigned long long)deadline, (unsigned long long)cycle);
}

void WriteAriesRasterTiming(uint32 reg, uint32 data)
{
    const uint64 cycle = MachineCycle();
    AdvancePlayerRaster(cycle);
    playerRaster.Write(reg, data, cycle);
    // The output follows the raster the firmware programs, in either register form
    if (reg == 0x0c && (data == 525 || data == 625) && n501PalRaster != (data == 625)) {
        n501PalRaster = data == 625;
        // The field timer of the emulator's BIOS (HLE) follows it too
        if (nuonEnv.timer_rate[2] > 0) TimerInit(2, 1000000 / VIDEO_HZ);
    }
}

void StopPlayerRaster()
{
    playerRaster = {};
}

void StopPlayerTimer()
{
    hardwareTimer0 = {};
}

void StopPlayerAudio()
{
    AriesAudioDma idle;
    idle.sampleRate = playerAudio.sampleRate;
    playerAudio = idle;
}


bool WriteAriesAudioDma(uint32 reg, uint32 data)
{
    return playerAudio.Configure(nuonEnv, reg, data, MachineCycle());
}

bool StartAriesControllers(uint32 word)
{
    return playerControllers.Start(nuonEnv.busConfig, word, MachineCycle());
}

uint32 AriesControllerStatus()
{
    return MachineCycle() < playerControllers.sent && playerControllers.next != AriesControllerBus::Never ? 1u << 31 : 0;
}

uint32 ReadAriesAudioPointer() { return playerAudio.pointer; }

void AdvanceAriesTimer0(uint64 cycle)
{
    if (hardwareTimer0.Advance(cycle))
        nuonEnv.ScheduleInterrupt(INT_SYSTIMER0);
}

bool AccessAriesTimer0(uint32 reg, bool write, uint32 &value)
{
    if (reg > 1 || (write && value > (reg ? 0xfffffu : 0xffu))) return false;
    const uint64 cycle = MachineCycle();
    AdvanceAriesTimer0(cycle);
    if (write) {
        hardwareTimer0.Write(reg, value);
        if (!reg) nuonEnv.busConfig.timerPrescale = value;
        // One timer: the emulator's BIOS's model of it (HLE) stops while the bus programs the chip's
        if (nuonEnv.timer_rate[0] > 0) nuonEnv.timer_rate[0] = 0;
    } else {
        value = hardwareTimer0.Read(reg, cycle);
    }
    return true;
}

unsigned AriesAudioRate()
{
    return playerAudio.sampleRate;
}

unsigned DrainAriesAudio(int16_t *dst, unsigned maximum)
{
    const unsigned frames = playerAudio.Drain(dst, maximum);
    if (PlayerSwitchedOff()) std::fill_n(dst, 2 * frames, int16_t(0)); // in standby: no sound
    return frames;
}

void SamsungFrontPanelReceive(uint8_t command, const uint8_t *bytes, unsigned length)
{
    samsungFrontPanel.Receive(command, bytes, length);
}

void SamsungFrontPanelClear()
{
    samsungFrontPanel = {};
}

const SamsungFrontPanel *SamsungFrontPanelState()
{
    return samsungFrontPanel.initialized ? &samsungFrontPanel : nullptr;
}
