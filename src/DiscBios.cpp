#include "DiscBios.h"
#include "CdSector.h"
#include "LibretroStateIO.h"
#include "comm.h"
#include "Bios.h"
#include "coff.h"
#include "joystick.h"
#include "NuonEnvironment.h"
#include "byteswap.h"
#include "iso9660.h"
#include "video.h"
#ifdef NUANCE_DVD_PLAYBACK
#include "DvdPresentation.h"
#include "miniz.h"
#endif

#include <algorithm>
#include <map>
#include <utility>

extern NuonEnvironment nuonEnv;
extern std::string g_ISOPath, g_ISOPrefix;

namespace DiscBios {
namespace {
constexpr uint32 SectorSize = 2048;
ISO9660Reader disc;
std::string mounted;
Program pending;
uint16 buttonsDown, pressed;
bool pollingEvents, presentingCell;
bool mainPermitted = true;
#ifdef NUANCE_DVD_PLAYBACK
uint8 cellStillSeconds;
uint32 cellStillStart;
bool timingCellStill;
std::string dvdGamePath;
uint32 dvdGameCrc;
bool dvdReturnPending;
bool dvdMenuRequested;

bool CellStillDone(uint32 field)
{
    if (DvdPresentation::IsPlaying() || cellStillSeconds == 0xff) return false;
    if (!cellStillSeconds) return true;
    if (!timingCellStill) {
        timingCellStill = true;
        cellStillStart = field;
    }
    return field - cellStillStart >= uint32(cellStillSeconds) * VIDEO_HZ;
}
#endif

uint32 managerSector, managerSize;
struct Ifo { uint32 sector, size, address; };
std::map<uint32, Ifo> tables;

bool Mount()
{
    if (g_ISOPath.empty()) return false;
    if (mounted == g_ISOPath) return true;
    Reset();
    if (!disc.open(g_ISOPath.c_str())) return false;
    mounted = g_ISOPath;
    disc.findFile("VIDEO_TS/VIDEO_TS.IFO", managerSector, managerSize);
    return true;
}

uint32 Available(uint32 address)
{
    if (address - MAIN_BUS_BASE < MAIN_BUS_SIZE) return MAIN_BUS_SIZE - (address - MAIN_BUS_BASE);
    if (address - SYSTEM_BUS_BASE < SYSTEM_BUS_SIZE) return SYSTEM_BUS_SIZE - (address - SYSTEM_BUS_BASE);
    if (address - MPE_ADDR_SPACE_BASE < MPE_LOCAL_MEMORY_SIZE) return MPE_LOCAL_MEMORY_SIZE - (address - MPE_ADDR_SPACE_BASE);
    return 0;
}

void *Guest(MPE &mpe, uint32 address, uint32 size)
{
    if (!size || size > Available(address)) return nullptr;
    return nuonEnv.GetPointerToMemory(mpe.mpeIndex, address, false);
}

bool String(MPE &mpe, uint32 address, std::string &out)
{
    const uint32 max = std::min(Available(address), 4096u);
    const auto *s = static_cast<const char *>(Guest(mpe, address, max));
    const auto *end = s ? static_cast<const char *>(memchr(s, 0, max)) : nullptr;
    if (!end) return false;
    out.assign(s, end);
    return true;
}

void Store(void *dst, uint32 value)
{
    value = SwapBytes(value);
    memcpy(dst, &value, sizeof(value));
}

uint32 Word(const uint8 *ptr)
{
    uint32 value;
    memcpy(&value, ptr, sizeof(value));
    return SwapBytes(value);
}

bool Read(MPE &mpe, uint32 dest, uint64 sector, uint32 count)
{
    if (!count || count > Available(dest) / SectorSize) return false;
    return disc.readAt(sector, Guest(mpe, dest, count * SectorSize), count * SectorSize);
}

bool FindIfo(uint32 titleSet, uint32 &sector, uint32 &size)
{
    if (titleSet > 99) return false;
    char path[40] = "VIDEO_TS/VIDEO_TS.IFO";
    if (titleSet) snprintf(path, sizeof(path), "VIDEO_TS/VTS_%02u_0.IFO", titleSet);
    return disc.findFile(path, sector, size);
}

// The player keeps pointers into an IFO while navigating its program chains.
// Retain each table in guest RAM until the disc or the guest allocator resets.
uint32 IfoPointer(uint32 titleSet, uint32 relative)
{
    auto it = tables.find(titleSet);
    if (it == tables.end()) {
        uint32 sector, size;
        if (!FindIfo(titleSet, sector, size) || !size || size > MAIN_BUS_SIZE ||
            sector < managerSector || relative < sector - managerSector ||
            uint64(relative - (sector - managerSector)) * SectorSize >= size) return 0;
        uint32 address = nuonEnv.nuonMemoryManager.Alloc(size, 512, kMemSDRAM);
        if (!address) return 0;
        if (!disc.readAt(sector, nuonEnv.GetPointerToMemory(3, address), size)) {
            nuonEnv.nuonMemoryManager.Free(address);
            return 0;
        }
        it = tables.emplace(titleSet, Ifo{sector, size, address}).first;
    }
    const Ifo &ifo = it->second;
    const uint64 absolute = uint64(managerSector) + relative;
    if (absolute < ifo.sector || (absolute - ifo.sector) * SectorSize >= ifo.size) return 0;
    return ifo.address + uint32(absolute - ifo.sector) * SectorSize;
}
}

namespace {
// Separate from BIOS and PE dispatch addresses patched into the guest RAM.
constexpr uint32 DriveTrap = 0xf0010000;
constexpr uint32 Detect = 0x338, MediaType = 0x378, Status = 0x350;
constexpr uint32 Configure = 0x340, Seek = 0x320, Stop = 0x330, Freeze = 0x388;
constexpr uint32 Control = 0x358;
bool cdEnabled, cdLeadOut;
uint32 cdFrame, cdOffset, driveStatus;
uint64 nextCdPacket;
CdSector::Frame cdSector;

bool FillCdFrame()
{
    if (cdFrame < CdSector::LeadIn || cdFrame >= 100 * 60 * 75 ||
        !disc.readAt(cdFrame - CdSector::LeadIn, cdSector.data() + CdSector::Payload, SectorSize))
        return false;
    CdSector::Encode(cdSector, cdFrame);
    return true;
}
}

bool cdStreaming;

// A stopped but configured drive accepts a seek without another Configure.
bool HasCdDriveState() { return cdEnabled || driveStatus != 0; }

void WriteCdDrive(StateIO &io)
{
    io.fields(cdEnabled, driveStatus, cdStreaming);
    if (cdStreaming) {
        io.fields(cdFrame, cdOffset, nextCdPacket, cdLeadOut);
        io.bytes(cdSector.data(), cdSector.size());
    }
}

class PreparedCdDrive {
public:
    bool enabled = false, streaming = false, leadOut = false;
    uint32 status = 0, frame = 0, offset = 0;
    uint64 nextPacket = 0;
    CdSector::Frame sector{};
    ISO9660Reader image;
    std::string path;
};

CdDrive PrepareCdDrive(StateIO &io)
{
    auto state = std::make_shared<PreparedCdDrive>();
    io.fields(state->enabled, state->status, state->streaming);
    if (state->streaming) {
        io.fields(state->frame, state->offset, state->nextPacket, state->leadOut);
        io.bytes(state->sector.data(), state->sector.size());
        if (!state->enabled || state->frame < CdSector::LeadIn ||
            state->offset > state->sector.size() || state->offset % 16) return {};
    }
    if (!io.good()) return {};
    if (state->enabled) {
        state->path = g_ISOPath;
        uint32 sector = 0, size = 0;
        if (state->path.empty() || !state->image.open(state->path.c_str()) ||
            (state->image.findFile("VIDEO_TS/VIDEO_TS.IFO", sector, size) && size)) return {};
    }
    return state;
}

void InstallCdDrive(CdDrive state)
{
    cdEnabled = state && state->enabled;
    cdStreaming = state && state->streaming;
    driveStatus = state ? state->status : 0;
    if (cdEnabled) {
        disc.swap(state->image);
        mounted.swap(state->path);
        managerSector = managerSize = 0;
    }
    if (cdStreaming) {
        cdFrame = state->frame;
        cdOffset = state->offset;
        nextCdPacket = state->nextPacket;
        cdLeadOut = state->leadOut;
        cdSector = state->sector;
    }
}

void InstallDriveHandlers()
{
    for (const uint32 slot : {Detect, MediaType, Status, Configure, Seek, Stop, Freeze, Control})
        PatchJumptable(HAL_JUMPTABLE_START + slot, DriveTrap + slot);
}

bool HandleDrive(MPE &mpe, uint32 address)
{
    if (address < DriveTrap || address >= DriveTrap + 0x400) return false;
    auto &r = mpe.regs;
    switch (address - DriveTrap) {
    case Detect:
        driveStatus = Mount() ? 0 : uint32(-2);
        r[0] = driveStatus;
        break;
    case MediaType:
        r[0] = Mount() ? (managerSize ? 0 : 2) : uint32(-2);
        break;
    case Status: r[0] = driveStatus; break;
    case Control:
        if (r[0] == 1 && !r[1]) cdStreaming = false; // disable drive
        r[0] = 0;
        break;
    case Configure:
        cdEnabled = Mount() && !managerSize && r[0] == 1;
        cdStreaming = false;
        r[0] = 0;
        break;
    case Seek:
        cdFrame = r[1];
        cdOffset = 0;
        cdLeadOut = false;
        nextCdPacket = 0;
        cdStreaming = cdEnabled && FillCdFrame();
        driveStatus = cdStreaming ? 0 : uint32(-1);
        r[0] = driveStatus;
        break;
    case Stop: case Freeze:
        cdStreaming = false;
        r[0] = 0;
        break;
    default: return false;
    }
    return true;
}

void AdvanceCd(uint64_t cycle)
{
    if (cycle < nextCdPacket) return;
    // Samsung N50x routes CDI data to the guest demultiplexer on MPE 1.
    MPE &cpu = nuonEnv.mpe[1];
    if (!(cpu.mpectl & MPECTRL_MPEGO) ||
        (cpu.commctl & (COMM_DISABLED_BITS | COMM_RECV_BUFFER_FULL_BIT))) return;
    if (cdOffset == cdSector.size()) {
        cdOffset = 0;
        if (!cdLeadOut) ++cdFrame;
        if (!cdLeadOut && !FillCdFrame()) {
            if (!disc.atEndOfImage()) { driveStatus = uint32(-1); cdStreaming = false; return; }
            // The serial port continues clocking in the lead-out. The guest
            // demux consumes another packet to acknowledge its last DMA.
            cdSector.fill(0);
            cdLeadOut = true;
        }
    }
    for (unsigned word = 0; word < 4; ++word)
        cpu.commrecv[word] = Word(cdSector.data() + cdOffset + 4 * word);
    cdOffset += 16;
    cpu.comminfo &= 0xffu; // plain sixteen-byte data packet
    cpu.commctl = (cpu.commctl & ~COMM_SOURCE_ID_BITS) | COMM_RECV_BUFFER_FULL_BIT | (0x4au << 16);
    cpu.TriggerInterrupt(INT_COMMRECV);
    nextCdPacket = cycle + 54000000u * 16u / (75u * cdSector.size());
}

Program TakeProgram() { return std::exchange(pending, {}); }

#ifdef NUANCE_DVD_PLAYBACK
uint32_t DvdSlotIdentity()
{
    ISO9660Reader image;
    uint32 sector = 0, bytes = 0;
    if (g_ISOPath.empty() || !image.open(g_ISOPath.c_str()) ||
        !image.findFile("VIDEO_TS/VIDEO_TS.IFO", sector, bytes) || !bytes) return 0;
    // Use the logical volume descriptor and the disc's authored navigation.
    // These are independent of filename, container and extraction directory.
    std::array<uint8, 32768> buffer;
    if (!image.readAt(16, buffer.data(), SectorSize)) return 0;
    mz_ulong crc = mz_crc32(MZ_CRC32_INIT, buffer.data(), SectorSize);
    for (unsigned title = 0; title <= 99; ++title) {
        char path[40] = "VIDEO_TS/VIDEO_TS.IFO";
        if (title) snprintf(path, sizeof(path), "VIDEO_TS/VTS_%02u_0.IFO", title);
        if (!image.findFile(path, sector, bytes)) continue;
        for (uint32 offset = 0; offset < bytes;) {
            const uint32 chunk = std::min<uint32>(bytes - offset, buffer.size());
            if (!image.readAt(uint64(sector) + offset / SectorSize, buffer.data(), chunk)) return 0;
            crc = mz_crc32(crc, buffer.data(), chunk);
            offset += chunk;
        }
    }
    return crc ? uint32(crc) : 1;
}

bool CanTransferDvdState()
{
    return !cdEnabled && !cdStreaming && !dvdReturnPending && pending.image.empty();
}

class PreparedNavigation {
public:
    ISO9660Reader image;
    std::string path, gamePath, prefix;
    uint32 sector = 0, size = 0, gameCrc = 0;
    decltype(tables) ifos;
    uint16 buttons = 0, edges = 0;
    bool polling = false, presenting = false, main = false, timing = false, menu = false;
    uint8 still = 0;
    uint32 start = 0, status = 0;
};

bool WriteNavigation(StateIO &io)
{
    bool opened = !mounted.empty();
    io.fields(opened, buttonsDown, pressed, pollingEvents, presentingCell, mainPermitted,
              timingCellStill, dvdMenuRequested, cellStillSeconds, cellStillStart, driveStatus);
    uint32 count = uint32(tables.size());
    io.scalar(count);
    for (auto &[key, ifo] : tables) {
        uint32 title = key;
        io.fields(title, ifo.sector, ifo.size, ifo.address);
    }
    return io.good();
}

// Player slots end after the DVD presentation. Gameplay slots add the
// launched program path so a fresh process can restore its disc directory.
bool WriteLaunchedProgram(StateIO &io)
{
    if (!dvdGamePath.empty()) {
        io.blob(dvdGamePath, 4096);
        io.scalar(dvdGameCrc);
    }
    return io.good();
}

bool PrepareLaunchedProgram(StateIO &io, Navigation &s)
{
    if (!io.remaining()) return true;
    io.blob(s->gamePath, 4096);
    uint32 sector = 0, bytes = 0;
    if (!io.good() || s->gamePath.empty() || s->gamePath.find_first_of("\\") != std::string::npos ||
        s->gamePath.find('\0') != std::string::npos ||
        !s->image.findFile(s->gamePath.c_str(), sector, bytes) || !bytes ||
        bytes > MAIN_BUS_SIZE + SYSTEM_BUS_SIZE + MPE_LOCAL_MEMORY_SIZE) return false;
    std::array<uint8, 32768> buffer;
    mz_ulong crc = MZ_CRC32_INIT;
    for (uint32 offset = 0; offset < bytes;) {
        const auto count = std::min<uint32>(bytes - offset, buffer.size());
        if (!s->image.readAt(uint64(sector) + offset / SectorSize, buffer.data(), count)) return false;
        crc = mz_crc32(crc, buffer.data(), count);
        offset += count;
    }
    s->gameCrc = uint32(crc);
    // The original DVD slot format recorded only the path on the matched disc.
    if (io.remaining()) {
        uint32 savedCrc = 0;
        io.scalar(savedCrc);
        if (!io.good() || savedCrc != s->gameCrc) return false;
    }
    const auto slash = s->gamePath.rfind('/');
    s->prefix = slash == std::string::npos ? "" : s->gamePath.substr(0, slash);
    return true;
}

Navigation PrepareNavigation(StateIO &io, const std::string &bootPrefix)
{
    auto s = std::make_shared<PreparedNavigation>();
    s->prefix = bootPrefix;
    bool opened = false;
    uint32 count = 0;
    io.fields(opened, s->buttons, s->edges, s->polling, s->presenting, s->main, s->timing,
              s->menu, s->still, s->start, s->status, count);
    if (!io.good() || count > 100 || (!opened && count)) return {};
    if (opened) {
        s->path = g_ISOPath;
        if (!s->image.open(s->path.c_str()) ||
            !s->image.findFile("VIDEO_TS/VIDEO_TS.IFO", s->sector, s->size)) return {};
    }
    for (uint32 i = 0; i < count; ++i) {
        Ifo ifo{};
        uint32 title = 0, sector = 0, size = 0;
        io.fields(title, ifo.sector, ifo.size, ifo.address);
        char path[40] = "VIDEO_TS/VIDEO_TS.IFO";
        if (title) snprintf(path, sizeof(path), "VIDEO_TS/VTS_%02u_0.IFO", title);
        if (!io.good() || title > 99 || !ifo.size || ifo.address - MAIN_BUS_BASE >= MAIN_BUS_SIZE ||
            Available(ifo.address) < ifo.size || !s->image.findFile(path, sector, size) ||
            sector != ifo.sector || size != ifo.size || !s->ifos.emplace(title, ifo).second) return {};
    }
    return s;
}

void InstallNavigation(Navigation s)
{
    dvdGamePath.swap(s->gamePath);
    dvdGameCrc = s->gameCrc;
    g_ISOPrefix.swap(s->prefix);
    disc.swap(s->image);
    mounted.swap(s->path);
    tables.swap(s->ifos);
    managerSector = s->sector;
    managerSize = s->size;
    buttonsDown = s->buttons;
    pressed = s->edges;
    pollingEvents = s->polling;
    presentingCell = s->presenting;
    mainPermitted = s->main;
    timingCellStill = s->timing;
    dvdMenuRequested = s->menu;
    cellStillSeconds = s->still;
    cellStillStart = s->start;
    driveStatus = s->status;
}

void DvdGameStarted(const Program &program)
{
    if (!Mount() || !managerSize) return;
    dvdGamePath = program.path;
    dvdGameCrc = uint32(mz_crc32(MZ_CRC32_INIT, program.image.data(), program.image.size()));
}

void ExitDvdGame(const MPE &mpe)
{
    if (mpe.mpeIndex == 3 && !dvdGamePath.empty())
        dvdReturnPending = true;
}

bool TakeDvdReturn() { return std::exchange(dvdReturnPending, false); }

void OpenDvdMenu(uint16_t buttons, bool haveCookie)
{
    // With a cookie the disc script chooses the menu and its selection.
    dvdMenuRequested = Mount() && managerSize && !haveCookie;
    // The button used to leave the game must not select a DVD menu item.
    buttonsDown = buttons;
}
#endif

void LoadGame(MPE &mpe)
{
    std::string path;
    const bool valid = String(mpe, mpe.regs[0], path) && !strncasecmp(path.c_str(), "/udf/", 5);
    mpe.regs[0] = uint32(-1);
    uint32 sector, size;
    if (!valid || !pending.image.empty() || !Mount() || !disc.findFile(path.c_str() + 5, sector, size) ||
        size < 24 || size > MAIN_BUS_SIZE + SYSTEM_BUS_SIZE + MPE_LOCAL_MEMORY_SIZE) return;
    Program program;
#ifdef NUANCE_DVD_PLAYBACK
    program.fromDvdMenu = !dvdGamePath.empty() || (managerSize && pollingEvents);
#endif
    program.path = path.substr(5);
    program.image.resize(size);
    if (!disc.readAt(sector, program.image.data(), size)) return;
    const auto *data = program.image.data();
    if (!memcmp(data, "Bles", 4)) {
        if (size < 0x54 || data[4] != 0 || data[5] != 1) return;
        program.offset = (uint32(data[0x52]) << 8) | data[0x53];
    }
    if (program.offset >= size || !LoadCoffImage(3, data + program.offset, size - program.offset, true, true)) return;
    pending = std::move(program);
    mpe.regs[0] = 0;
    mpe.Halt();
}

#ifdef NUANCE_DVD_PLAYBACK
// Latch DVD inputs in the unused bits of the existing input words.
constexpr uint16 DvdDisplayInput = CTRLR_UNUSED_1;
constexpr uint16 DvdSetupInput = CTRLR_UNUSED_2;
#endif

void SetButtons(uint16 buttons, [[maybe_unused]] bool dvdDisplay, [[maybe_unused]] bool dvdSetup)
{
#ifdef NUANCE_DVD_PLAYBACK
    if (dvdDisplay) buttons |= DvdDisplayInput;
    if (dvdSetup) buttons |= DvdSetupInput;
#endif
    uint16 edges = buttons & ~buttonsDown;
    buttonsDown = buttons;
    if (!pollingEvents) return;
#ifdef NUANCE_DVD_PLAYBACK
    if (edges & CTRLR_BUTTON_NUON) {
        const uint16 shoulders = buttons & (CTRLR_BUTTON_L | CTRLR_BUTTON_R);
        if (shoulders == CTRLR_BUTTON_L)
            edges = (edges & ~CTRLR_BUTTON_NUON) | DvdDisplayInput;
        else if (shoulders == CTRLR_BUTTON_R)
            edges = (edges & ~CTRLR_BUTTON_NUON) | DvdSetupInput;
    }
#endif
    pressed |= edges;
}

static bool GetEvent(MPE &mpe)
{
    pollingEvents = true;
    auto *out = static_cast<uint8 *>(Guest(mpe, mpe.regs[0], 16));
    if (!out || !pressed) return false;
    struct Key { uint16 mask; uint32 event, data; };
    static constexpr Key keys[] = {
        {CTRLR_BUTTON_START, 0x0f, 0}, {CTRLR_BUTTON_NUON, 0x0d, 0},
        {CTRLR_DPAD_UP, 0x19, 1u << 16}, {CTRLR_DPAD_DOWN, 0x19, 2u << 16},
        {CTRLR_DPAD_LEFT, 0x19, 4u << 16}, {CTRLR_DPAD_RIGHT, 0x19, 8u << 16},
        {CTRLR_BUTTON_A, 0x1d, 0}, {CTRLR_BUTTON_B, 0x11, 0},
#ifdef NUANCE_DVD_PLAYBACK
        {DvdDisplayInput, 0x06, 0}, // Display
        {DvdSetupInput, 0x05, 0}, // Setup
        {CTRLR_BUTTON_C_UP, 0x0b, 0}, // Next chapter
        {CTRLR_BUTTON_C_DOWN, 0x0c, 0}, // Previous chapter
        {CTRLR_BUTTON_C_LEFT, 0x08, 0}, // Fast reverse
        {CTRLR_BUTTON_C_RIGHT, 0x07, 0}, // Fast forward
#endif
    };
    for (const Key &key : keys) {
        if (!(pressed & key.mask)) continue;
        pressed &= ~key.mask;
        memset(out, 0, 8);
        Store(out + 8, key.event);
        Store(out + 12, key.data);
        return true;
    }
    pressed = 0;
    return false;
}

bool CanSaveGameplay()
{
#ifdef NUANCE_DVD_PLAYBACK
    if (!dvdGamePath.empty() || dvdReturnPending || dvdMenuRequested) return false;
#endif
    return !presentingCell && !pollingEvents && tables.empty() && pending.image.empty();
}

bool UsesPlayerOSD() { return presentingCell; }
bool ShowDecodedVideo() { return !presentingCell || mainPermitted; }

void Reset()
{
#ifdef NUANCE_DVD_PLAYBACK
    DvdPresentation::ResetDisplayWindow();
    timingCellStill = false;
    cellStillSeconds = 0;
    dvdGamePath.clear();
    dvdGameCrc = 0;
    dvdReturnPending = dvdMenuRequested = false;
#endif
    cdEnabled = cdStreaming = false;
    driveStatus = 0;
    mainPermitted = true;
    pending = {};
    buttonsDown = pressed = 0;
    pollingEvents = presentingCell = false;
    for (const auto &t : tables) nuonEnv.nuonMemoryManager.Free(t.second.address);
    tables.clear();
    disc.close();
    mounted.clear();
    managerSector = managerSize = 0;
}

void FindName(MPE &mpe)
{
    auto &r = mpe.regs;
    std::string path, name;
    int error = 0;
    if (!String(mpe, r[0], path)) error = EFAULT;
    else if (path.empty() || path.front() != '/' || int32(r[1]) < 0 || int32(r[3]) < 0) error = EINVAL;
    else if (path == "/") {
        if (r[1] == 0 && Mount()) name = "udf/";
    } else {
        while (path.size() > 1 && path.back() == '/') path.pop_back();
        if (strncasecmp(path.c_str(), "/udf", 4) || (path.size() > 4 && path[4] != '/') || !Mount()) error = ENOENT;
        else {
            std::vector<ISO9660Entry> entries;
            if (!disc.listDir(path.c_str() + 4, entries)) error = ENOENT;
            else if (r[1] < entries.size()) {
                const auto &entry = entries[r[1]];
                name = entry.name;
                if (entry.isDir) name += '/';
            }
        }
    }
    const uint32 required = uint32(name.size() + 1);
    if (!error && required > r[3]) { r[0] = required; return; }
    void *dst = Guest(mpe, r[2], required);
    if (!error && !dst) error = EFAULT;
    if (error) {
        if (void *err = Guest(mpe, r[4], 4)) Store(err, error);
        r[0] = uint32(-1);
        return;
    }
    memcpy(dst, name.c_str(), required);
    r[0] = 0;
}

bool HandlePresentation(MPE &mpe, uint32 address)
{
    if (!Mount() || !managerSize) return false;
    auto &r = mpe.regs;
    const auto field = [] { return Word(&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]); };
    switch (address & 0xffffu) {
    case 0x8148: r[0] = 4; break; // DVD-Video disc
    case 0x8160: r[0] = 1; break; // media present
    case 0x8398: case 0x83b8: case 0x83d0: // closed, stationary tray with a disc
    case 0x8110: case 0x8118: // no host console input
    case 0x8080: // not an audio CD
    case 0x9ca8: // no preallocated OSD buffer; the guest allocates its pixmap
        r[0] = 0; break;
    case 0x8360: r[0] = GetEvent(mpe); break;
    case 0x80e0: r[0] = uint32(uint64(field()) * 1000 / VIDEO_HZ); break;
    case 0x9dc8: r[0] = field(); break;
    case 0x8270: { // FindUDFFile(workspace, path, sectorOut, lengthOut)
        std::string path;
        uint32 sector, length;
        void *first = Guest(mpe, r[2], 4), *bytes = Guest(mpe, r[3], 4);
        const bool ok = first && bytes && String(mpe, r[1], path) && disc.findFile(path.c_str(), sector, length);
        if (ok) { Store(first, sector); Store(bytes, length); }
        r[0] = ok;
        break;
    }
    case 0x8268: { // LSN_To_PSN: flat optical image, one logical layer
        void *sector = Guest(mpe, r[1], 4), *layer = Guest(mpe, r[2], 4);
        if (sector && layer) { Store(sector, r[0]); Store(layer, 0); }
        r[0] = sector && layer;
        break;
    }
    case 0x81d0: r[0] = r[1] == 0 && Read(mpe, r[2], r[0], r[3]); break;
    case 0x8390: { // Read the remaining sectors of a multi-sector IFO table.
        uint32 sector, size;
        const uint64 first = uint64(managerSector) + r[2];
        r[0] = FindIfo(r[0], sector, size) && first >= sector &&
               (first - sector + r[3]) * SectorSize <= size && Read(mpe, r[1], first, r[3]);
        break;
    }
    case 0x8170: r[0] = IfoPointer(r[0], r[1]); break;
    case 0x82e8: r[0] = Read(mpe, r[0], uint64(managerSector) + r[1], 1); break;
    case 0x8c50: r[0] = 1; break; // forward playback
#ifndef NUANCE_DVD_PLAYBACK
    case 0x8c70: r[0] = 0; break;
#endif
    case 0x9cc0: case 0x9cf8: { // OSD and main display pixmaps
        const bool overlay = (address & 0xffffu) == 0x9cc0;
        const uint32 type = (r[0] >> 4) & 15;
        const uint32 bytes = type == 3 ? 1 : type == 4 ? 4 : type == 2 ? 2 : 0;
        if (!bytes || !r[2] || !r[3] || r[2] > VIDEO_WIDTH || r[3] > VIDEO_HEIGHT ||
            r[1] < MAIN_BUS_BASE || r[1] - MAIN_BUS_BASE >= MAIN_BUS_SIZE ||
            !Guest(mpe, r[1], bytes * r[2] * r[3])) { r[0] = 0; break; }
        if (!overlay) presentingCell = false;
        SetPresentationPixmap(overlay, r[0], r[1], r[2], r[3]);
        if (!mainPermitted || presentingCell) ShowPresentationMain(false);
        r[0] = 1;
        break;
    }
    case 0x9d58: // PermitMain gates both MPEG video and the player bitmap.
        mainPermitted = r[0] != 0;
        ShowPresentationMain(mainPermitted && !presentingCell);
        break;
    case 0x9cd0: // OSD transparency; 15 hides the plane
        ShowPresentationOverlay(r[0] < 15);
        break;
    case 0x9ce0: {
        const uint32 count = std::min(r[1], 256u);
        const void *colors = Guest(mpe, r[0], count * 4);
        if (colors) SetPresentationPalette(colors, count);
        r[0] = colors != nullptr;
        break;
    }
#ifdef NUANCE_DVD_PLAYBACK
    case 0x9c98: DvdPresentation::ResetDisplayWindow(); break;
    case 0x9ca0: DvdPresentation::SetDisplayWindow(int32(r[0]), int32(r[1]), int32(r[2]), int32(r[3])); break;
    case 0x8cb0: // CellStillDone: the DVD cell's still time follows playback.
        if (!presentingCell) return false;
        r[0] = CellStillDone(field());
        break;
    case 0x8cb8: r[0] = DvdPresentation::ProhibitedOperations(); break;
    case 0x8df8: r[0] = DvdPresentation::UnitHasVideo(); break;
    case 0x8d18: // ProgramChange interrupts playback before another disc read
        if (presentingCell && r[0]) DvdPresentation::Stop();
        r[0] = 0;
        break;
    case 0x8c98: { // PresentCell: VOB base and a DVD cell_playback record
        const auto *cell = static_cast<const uint8 *>(Guest(mpe, r[1], 24));
        presentingCell = cell && DvdPresentation::StartDiscCell(uint64(managerSector) + r[0],
                                                                Word(cell + 8), Word(cell + 20));
        if (presentingCell) {
            cellStillSeconds = cell[2];
            timingCellStill = false;
            ShowPresentationMain(false);
            // Once the player starts its first cell, request its authored root
            // menu instead of replaying the disc's opening presentation.
            if (std::exchange(dvdMenuRequested, false))
                pressed |= CTRLR_BUTTON_START;
        }
        r[0] = presentingCell;
        break;
    }
#endif
    default: return false;
    }
    return true;
}
}
