// Wait loops (see WaitLoop.h).

#include "WaitLoop.h"
#include "Bios.h"
#include "comm.h"
#include "DmaTiming.h"
#include "Handlers.h"
#include "InstructionCache.h"
#include "LibretroTiming.h"
#include "MachineScheduler.h"
#include "MpeClock.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "media.h"
#include "mpe.h"
#include "mpeg_hw.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

extern NuonEnvironment nuonEnv;
extern NuonBiosHandler BiosJumpTable[];

uint32 waitLoopActive = 0;
uint64 perf_skippedPackets[4] = {};
uint32 waitLoopRunning = 4;
uint64 waitLoopTurnCycle = 0;
uint64 waitLoopLimit = UINT64_MAX, waitLoopDevicesDue = 0;

namespace {
// NUANCE_WAIT_LOOPS=0 in the environment: every turn is executed, to compare the two.
const bool skipping = [] {
    const char *const choice = std::getenv("NUANCE_WAIT_LOOPS");
    return !choice || std::atoi(choice) != 0;
}();

constexpr uint32 NO_MPE = 4;          // no MPE's turn: the devices
constexpr uint32 WOKEN = 1 << 4, LOOKED_AT = 1 << 8; // in waitLoopActive
// Of one iteration. A send loop ends its turns at each send as well as at the end of a slice, and comes
// back to the same place in a slice only after many: Jjanggu's MPE3 after 64 sends, in 70 turns.
constexpr uint32 MAX_TURNS = 512;
constexpr uint32 MAX_PACKETS = 4096;
constexpr uint32 MAX_READS = 16;      // words an iteration may read outside local memory
constexpr uint32 MAX_WRITES = 32;     // words an iteration may write
constexpr uint32 MIN_TURNS = 8;       // a shorter wait is not worth parking
constexpr uint32 MAX_PAUSE = 32;      // clock checks without a search, after searches that were no use
constexpr uint32 NO_PC = ~0u;
constexpr uint32 CODE_BYTES = 128;    // decoding a packet looks at no more than this

// Everything that a turn changes in the MPE itself, except local memory and the copy of the registers
// that a packet reads (tempreg_union), set at its start
struct MpeState {
    uint32 registers[48];
    uint32 sp, pcexec, ecuSkipCounter, interpretNextPacket;
    uint32 pcroute, pcfetchnext;
};

// What the caches of MPE0 and MPE3 hold decides how long the program waits (MemoryWaits.h)
struct CacheState {
    uint32 lastWay;
    uint32 tags[MpeCache::MAX_TAGS];
};

struct Turn {
    MpeState state;             // before the turn
    uint32 written[MAX_WRITES]; // and the local memory that the loop writes
    uint32 packets, cycles, packetsBefore; // before it: in the iteration
    uint32 time;                // from the start of the iteration, in parts of a cycle (MpeClock.h)
    bool sent;                  // a send loop: the turn ends with the packet sent again
    CacheState data, code;      // before the turn
};

struct DecodedPacket {
    uint8 code[CODE_BYTES];
    InstructionCacheEntry entry;
    int memory; // the nuance that uses memory, or one of these
};
constexpr int NO_MEMORY = -1, NOT_REPEATABLE = -2;
constexpr uint32 DECODED_PACKETS = 256;

enum class Phase { Search, Pause, Record, Parked };

struct Loop {
    Phase phase = Phase::Search;
    uint32 pc = NO_PC, turnsLeft = 0; // what to look at: the place of the reference state, or that many turns gone
    uint32 turns = 0, packets = 0;  // of an iteration
    uint32 limit = 1;               // Search: turns from this reference state to the next
    uint64 packetsAtReference = 0;
    MpeState reference;
    uint32 referenceSlicePlace = 0; // where in its slice the turn after the reference state begins
    uint32 failures = 0, pause = 0; // searches without use since the last useful one; Pause: clock checks left

    uint32 recorded = 0, attempts = 0;
    uint32 recordSlicePlace = 0;
    const uint32 *reads[MAX_READS];
    uint32 values[MAX_READS];
    uint32 readCount = 0;
    uint32 *writes[MAX_WRITES];
    uint32 writeCount = 0;

    uint64 start = 0;               // Parked: machine time of the first turn that is not executed, in parts of a cycle
    uint32 period = 0;              // of an iteration, in the same parts
    uint64 turnLimit = 0;           // this turn, from the start, must be executed
    uint64 limitCycle = UINT64_MAX; // at this cycle
    // A sender whose comm packet the target refuses (its receive buffer is full) and that sends it
    // again: commctl as each failure leaves it, and the target
    bool comm = false;
    uint32 commctl = 0, commTarget = 0;
    std::vector<Turn> turn;         // as many as the longest iteration recorded
    std::unique_ptr<DecodedPacket[]> decoded;
};
Loop loops[4];
MpeSchedulerState *scheduler = nullptr;
uint32 parked = 0;                  // bit n: MPE n
uint64 wokenNext = UINT64_MAX;      // next turn of the MPEs woken after their place in the round

template<class T> void copy(T &to, const T &from) { std::memcpy(&to, &from, sizeof(T)); }

// Where in its slice of the clock the next turn of an MPE begins, in parts of a cycle. A turn ends at the
// first jump past the end of its slice (MachineScheduler.cpp), so turns repeat only from the same place.
uint32 SlicePlace(const uint32 index)
{
    return uint32((scheduler->nextMpeCycle[index] * MPE_TIME_PARTS + scheduler->mpeFraction[index]) % (MPE_SLICE_CYCLES * MPE_TIME_PARTS));
}

void Capture(MpeState &s, const MPE &m)
{
    copy(s.registers, m.reg_union);
    s.sp = m.sp;
    s.pcexec = m.pcexec;
    s.ecuSkipCounter = m.ecuSkipCounter;
    s.interpretNextPacket = m.interpretNextPacket;
    s.pcroute = m.pcroute;
    s.pcfetchnext = m.pcfetchnext;
}

void Restore(MPE &m, const MpeState &s)
{
    copy(m.reg_union, s.registers);
    m.sp = s.sp;
    m.pcexec = s.pcexec;
    m.ecuSkipCounter = s.ecuSkipCounter;
    m.interpretNextPacket = s.interpretNextPacket;
    m.pcroute = s.pcroute;
    m.pcfetchnext = s.pcfetchnext;
}

void Capture(CacheState &s, const MpeCache &c)
{
    s.lastWay = c.lastWay;
    copy(s.tags, c.tags);
}

void Restore(MpeCache &c, const CacheState &s)
{
    copy(c.tags, s.tags);
    c.SetLastWay(s.lastWay);
}

bool Same(const MpeCache &c, const CacheState &s)
{
    return c.lastWay == s.lastWay && !std::memcmp(c.tags, s.tags, sizeof(s.tags));
}

// Between two turns at the same place, is the program where it was?
bool SameProgramState(const MPE &m, const MpeState &s)
{
    return m.sp == s.sp && m.ecuSkipCounter == s.ecuSkipCounter && m.interpretNextPacket == s.interpretNextPacket &&
           (!s.ecuSkipCounter || m.pcfetchnext == s.pcfetchnext) && !std::memcmp(m.reg_union, s.registers, sizeof(s.registers));
}

// ---------------------------------------------------------------------------
// Can the iteration be repeated without executing it? It is interpreted once
// from its first state, and undone. Register work can; memory is read and
// written as noted in the loop. What else a packet can do (DMA, sending or
// taking a packet, starting a device, pixels, a BIOS call) cannot.

uint32 firstValues[MAX_WRITES];            // of the local memory that it writes
struct { uint32 *word, value; } ram[8];   // what the packet writes in RAM, before it
uint32 ramCount;

// A send loop (Loop::comm): the iteration is interpreted from the end of the turn that sent the
// packet, and each send fails at once, as the comm bus fails it after the turn (DoCommBusController).
bool commMode = false, sending = false;
uint32 commFailed = 0; // commctl after a failure

constexpr uint32 COMM_XMIT_STATUS = COMM_XMIT_BUFFER_FULL_BIT | COMM_XMIT_FAILED_BIT;

// Will the bus fail the packet that this MPE has just sent, and every one it sends again, until
// something the loop watches changes? Only its own request is pending, to another MPE whose
// receive buffer is full and has been for longer than a packet's transfer, without retry or lock.
bool CommSendFails(const MPE &m)
{
    const uint32 ctl = m.commctl, target = ctl & COMM_TARGET_ID_BITS;
    if (!(ctl & COMM_XMIT_BUFFER_FULL_BIT) || (ctl & (COMM_XMIT_RETRY_BIT | COMM_LOCKED_BIT)) || target >= 4 || target == m.mpeIndex)
        return false;
    if (nuonEnv.pendingCommRequests != 1) return false; // no other request, no device reply held
    for (uint32 i = 0; i < 4; ++i)
        if (i != m.mpeIndex && (nuonEnv.mpe[i].commctl & COMM_XMIT_BUFFER_FULL_BIT)) return false;
    if (nuonEnv.mpe[GetCommTransmitter()].commctl & COMM_LOCKED_BIT) return false;
    if (!(nuonEnv.mpe[target].commctl & COMM_DISABLED_BITS)) return false;
    return CommRecvReadyCycle(target, MachineCycle()) == MachineCycle();
}

bool InLocalMemory(const MPE &m, const void *p)
{
    return static_cast<const uint8 *>(p) >= m.dtrom && static_cast<const uint8 *>(p) < m.dtrom + sizeof(m.dtrom);
}

bool NoteRead(Loop &l, const uint32 *word)
{
    for (uint32 i = 0; i < l.readCount; ++i)
        if (l.reads[i] == word) return true;
    if (l.readCount == MAX_READS) return false;
    l.reads[l.readCount++] = word;
    return true;
}

// Local memory changes only by this MPE or through WaitLoopSync.
bool Read(Loop &l, const MPE &m, const void *from, uint32 size)
{
    if (InLocalMemory(m, from)) return true;
    const uintptr_t end = reinterpret_cast<uintptr_t>(from) + size;
    for (uintptr_t word = reinterpret_cast<uintptr_t>(from) & ~uintptr_t(3); word < end; word += 4)
        if (!NoteRead(l, reinterpret_cast<const uint32 *>(word))) return false;
    return true;
}

bool Write(Loop &l, MPE &m, void *to, uint32 size)
{
    uint32 *word = reinterpret_cast<uint32 *>(reinterpret_cast<uintptr_t>(to) & ~uintptr_t(3));
    const bool local = InLocalMemory(m, to);
    if (local && static_cast<uint8 *>(to) - m.dtrom >= MPE_IROM_OFFSET) return false; // code, tags, registers
    for (const uint32 *end = reinterpret_cast<uint32 *>(static_cast<uint8 *>(to) + size); word < end; ++word) {
        // RAM that the loop writes must stay as the loop writes it, as if read.
        if (!local) {
            if (!NoteRead(l, word)) return false;
            ram[ramCount++] = {word, *word};
            continue;
        }
        uint32 i = 0;
        while (i < l.writeCount && l.writes[i] != word) ++i;
        if (i < l.writeCount) continue;
        if (l.writeCount == MAX_WRITES) return false;
        firstValues[l.writeCount] = *word;
        l.writes[l.writeCount++] = word;
    }
    return true;
}

bool ReadControl(Loop &l, MPE &m, uint32 offset)
{
    const uint32 reg = offset >> 4;
    switch (reg) {
        case 0x7E: return NoteRead(l, &m.comminfo);
        case 0x7F: return commMode || NoteRead(l, &m.commctl); // a send loop: compared apart (WaitLoopCompare)
        case 0x80: return NoteRead(l, &m.commxmit[(offset & 15) >> 2]);
        case 0x81: return (offset & 15) != 12 && NoteRead(l, &m.commrecv[(offset & 15) >> 2]); // commrecv3 takes the packet
        case 0xFF: return true;
        // The end of a transfer is too near to park the MPE until then; afterwards only the MPE itself changes them
        case 0x50: return DmaIdle(m, DmaBus::Other);
        case 0x60: return DmaIdle(m, DmaBus::Main);
        case 0x110: return NoteRead(l, &m.vdmactla);
        case 0x111: return NoteRead(l, &m.vdmactlb);
        case 0x112: return NoteRead(l, &m.vdmaptra);
        case 0x113: return NoteRead(l, &m.vdmaptrb);
    }
    // Registers that only the MPE itself changes, or that every wait watches
    return reg <= 0x13 || (reg >= 0x1E && reg <= 0x51) || reg == 0x61;
}

// A store to a control register that holds only state: intctl. The loop may store to it when the
// store leaves it as it was, as with RAM (the interrupts that it enables are seen before each packet).
bool StoreControl(Loop &l, MPE &m, uint32 offset)
{
    const uint32 reg = offset >> 4;
    if (commMode && reg == 0x7F) { // the target of the packet, as it was
        ram[ramCount++] = {&m.commctl, m.commctl};
        return true;
    }
    uint32 *const word = reg == 0xF ? &m.intctl : commMode && reg == 0x7E ? &m.comminfo : nullptr;
    if (!word || !NoteRead(l, word)) return false;
    ram[ramCount++] = {word, *word};
    return true;
}

// A send loop sends its packet again: the same four words.
bool StoreVectorControl(MPE &m, uint32 offset)
{
    if (!commMode || offset != 0x800) return false;
    for (uint32 i = 0; i < 4; ++i) ram[ramCount++] = {&m.commxmit[i], m.commxmit[i]};
    sending = true;
    return true;
}

// The memory access of a packet, before the packet.
bool NoteMemory(Loop &l, MPE &m, uint32 handler, const Nuance &n)
{
    const auto address = [&](unsigned field) { return m.reg_union[n.fields[field]]; };
    const auto at = [&](uint32 a) { return nuonEnv.GetPointerToMemory(m.mpeIndex, a, false); };
    void *const fixed = reinterpret_cast<void *>(n.fields[FIELD_MEM_POINTER]);
    const auto control = [](uint32 a) { return a >= MPE_CTRL_BASE && a < MPE_RESV_BASE; };
    const auto storable = [](uint32 a) { return a < MPE_ITAGS_BASE || a >= MPE_RESV_BASE; };
    const auto stack = [&](uint32 sp) { return &m.dtrom[sp & MPE_VALID_MEMORY_MASK]; };
    uint32 a;
    switch (handler) {
        case Handler_Mirror:
        case Handler_MV_SImmediate:
        case Handler_MV_SScalar:
        case Handler_MV_V:
        case Handler_PopVector:
        case Handler_PopVectorRz:
        case Handler_PopScalarRzi1:
        case Handler_PopScalarRzi2:
            return true;
        case Handler_PushVector:
        case Handler_PushVectorRz:
        case Handler_PushScalarRzi1:
        case Handler_PushScalarRzi2:
            return Write(l, m, stack(m.sp - 16), 16);
        case Handler_LoadScalarLinear:
            a = address(FIELD_MEM_FROM);
            return control(a) ? ReadControl(l, m, a - MPE_CTRL_BASE) : Read(l, m, at(a & ~3u), 4);
        case Handler_LoadScalarControlRegisterAbsolute:
            return ReadControl(l, m, uint32(n.fields[FIELD_MEM_FROM]) - MPE_CTRL_BASE);
        case Handler_LoadByteAbsolute: return Read(l, m, fixed, 1);
        case Handler_LoadWordAbsolute: return Read(l, m, fixed, 2);
        case Handler_LoadScalarAbsolute: return Read(l, m, fixed, 4);
        case Handler_LoadShortVectorAbsolute: return Read(l, m, fixed, 10); // as it is read
        case Handler_LoadVectorAbsolute: return Read(l, m, fixed, 16);
        case Handler_LoadByteLinear: return Read(l, m, at(address(FIELD_MEM_FROM)), 1);
        case Handler_LoadWordLinear: return Read(l, m, at(address(FIELD_MEM_FROM) & ~1u), 2);
        case Handler_LoadShortVectorLinear: return Read(l, m, at(address(FIELD_MEM_FROM) & ~7u), 10);
        case Handler_LoadVectorLinear:
            a = address(FIELD_MEM_FROM);
            return !control(a) && Read(l, m, at(a & ~15u), 16);
        case Handler_StoreScalarAbsolute:
        case Handler_StoreScalarImmediate: return Write(l, m, fixed, 4);
        case Handler_StoreShortVectorAbsolute: return Write(l, m, fixed, 8);
        case Handler_StoreVectorAbsolute: return Write(l, m, fixed, 16);
        case Handler_StoreScalarLinear:
            a = address(FIELD_MEM_TO);
            if (control(a)) return StoreControl(l, m, (a & ~3u) - MPE_CTRL_BASE);
            return storable(a) && Write(l, m, at(a & ~3u), 4);
        case Handler_StoreVectorControlRegisterAbsolute:
            return StoreVectorControl(m, uint32(n.fields[FIELD_MEM_TO]) - MPE_CTRL_BASE);
        case Handler_StoreScalarControlRegisterAbsolute:
        case Handler_StoreScalarControlRegisterImmediate:
            return StoreControl(l, m, uint32(n.fields[FIELD_MEM_TO]) - MPE_CTRL_BASE);
        case Handler_StoreShortVectorLinear: return Write(l, m, at(address(FIELD_MEM_TO) & ~7u), 8);
        case Handler_StoreVectorLinear:
            a = address(FIELD_MEM_TO);
            return storable(a) && Write(l, m, at(a & ~15u), 16);
    }
    return false;
}

const DecodedPacket *Decode(Loop &l, MPE &m, uint32 pc)
{
    const uint32 mask = (pc >> 28) == (ROM_BIOS_BASE >> 28) ? DEFAULT_EEPROM_SIZE - 1 : MPE_VALID_MEMORY_MASK;
    if ((pc & mask) + CODE_BYTES > mask) return nullptr;
    const uint8 *const code = m.GetPointerToMemoryBank(pc);
    if (!l.decoded) {
        l.decoded.reset(new DecodedPacket[DECODED_PACKETS]);
        for (uint32 i = 0; i < DECODED_PACKETS; ++i) l.decoded[i].entry.pcexec = ~0u;
    }
    DecodedPacket &d = l.decoded[(pc >> 1) % DECODED_PACKETS];
    if (d.entry.pcexec == pc && !std::memcmp(d.code, code, CODE_BYTES)) return &d;
    std::memcpy(d.code, code, CODE_BYTES);
    d.entry.pcexec = pc;
    m.DecodeMappedPacket(d.entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST);
    d.memory = d.entry.packetInfo & PACKETINFO_BREAKPOINT ? NOT_REPEATABLE : NO_MEMORY;
    if (!(d.entry.packetInfo & PACKETINFO_NOP))
        for (uint32 i = 0; i < d.entry.nuanceCount; ++i) {
            const uint32 handler = d.entry.handlers[i];
            if (handler == Handler_Halt || (handler >= Handler_RTI1Conditional && handler <= Handler_RTI2Conditional_NOP) ||
                handler > Handler_StoreScalarImmediate)
                d.memory = NOT_REPEATABLE;
            else if (handler >= Handler_Mirror && d.memory == NO_MEMORY)
                d.memory = int(i);
        }
    return &d;
}

bool Interpret(Loop &l, MPE &m, const MpeState &first)
{
    bool sent = false; // the last packet sent the packet again
    for (uint32 n = 0; n < l.packets; ++n) {
        // The program goes to the handler, and back to the same state: its work must be done.
        if (!m.ecuSkipCounter && m.InterruptDue()) return false;
        // Back at the start before the end: a shorter loop, which a turn runs through several times.
        if (n && m.pcexec == first.pcexec && SameProgramState(m, first)) {
            bool same = true;
            for (uint32 i = 0; same && i < l.writeCount; ++i) same = *l.writes[i] == firstValues[i];
            if (same) return !commMode || sent;
        }
        sent = false;
        const uint32 pc = m.pcexec & ~1u;
        if (pc >= ROM_BIOS_BASE && !(nuonEnv.executePlayerFlash && pc - ROM_BIOS_BASE < DEFAULT_EEPROM_SIZE)) {
            if (pc >= ROM_PE_BASE || !IsCacheBiosHandler(BiosJumpTable[(pc >> 1) & 0xFF])) return false;
            BiosJumpTable[(pc >> 1) & 0xFF](m);
            m.pcexec = m.rz;
        } else {
            const DecodedPacket *const d = Decode(l, m, pc);
            if (!d || d->memory == NOT_REPEATABLE) return false;
            ramCount = 0;
            sending = false;
            if (d->memory != NO_MEMORY &&
                !NoteMemory(l, m, d->entry.handlers[d->memory], reinterpret_cast<const Nuance &>(d->entry.nuances[FIXED_FIELD(d->memory, 0)])))
                return false;
            m.pcexec = m.pcroute = d->entry.pcroute;
            m.ExecuteNuances(d->entry);
            if (sending) { // the request, and its failure
                if (m.commctl != ((commFailed & ~COMM_XMIT_STATUS) | COMM_XMIT_BUFFER_FULL_BIT)) return false;
                m.commctl = commFailed;
                --nuonEnv.pendingCommRequests;
                sent = true;
            }
            // The other MPEs see RAM: writing it must not change it.
            bool changed = false;
            for (uint32 i = 0; i < ramCount; ++i) {
                changed |= *ram[i].word != ram[i].value;
                *ram[i].word = ram[i].value;
            }
            if (changed) return false;
        }
        if (m.ecuSkipCounter && --m.ecuSkipCounter == 0) m.pcexec = m.pcfetchnext;
    }
    return !commMode || sent;
}

bool IterationRepeats(Loop &l, MPE &m, const MpeState &first)
{
    l.readCount = l.writeCount = 0;
    NoteRead(l, &m.intsrc);
    NoteRead(l, &m.mpectl);
    NoteRead(l, &m.excepsrc);
    CacheState data, code;
    Capture(data, m.dataCache);
    Capture(code, m.codeCache);
    const uint32 waits = m.waitCycles;
    // A send loop, at the end of the turn that sent: the bus fails the packet before the next turn.
    l.comm = commMode = CommSendFails(m);
    const uint32 commctl = m.commctl, pending = nuonEnv.pendingCommRequests;
    if (commMode) {
        l.commctl = commFailed = (commctl & ~COMM_XMIT_STATUS) | COMM_XMIT_FAILED_BIT;
        l.commTarget = commctl & COMM_TARGET_ID_BITS;
        m.commctl = commFailed;
        --nuonEnv.pendingCommRequests;
        const uint32 *const read = reinterpret_cast<const uint32 *>(&CommRecvReadCycles()[l.commTarget]);
        NoteRead(l, &nuonEnv.mpe[l.commTarget].commctl);
        NoteRead(l, read);
        NoteRead(l, read + 1);
    }
    bool repeats = Interpret(l, m, first);
    if (commMode) {
        m.commctl = commctl;
        nuonEnv.pendingCommRequests = pending;
        commMode = false;
    }
    if (repeats) {
        m.interpretNextPacket = first.interpretNextPacket; // only tells the JIT how to go on
        repeats = m.pcexec == first.pcexec && SameProgramState(m, first);
    }
    // Back to the start, where the memory has to be by itself.
    for (uint32 i = 0; i < l.writeCount; ++i) {
        repeats = repeats && *l.writes[i] == firstValues[i];
        *l.writes[i] = firstValues[i];
    }
    Restore(m, first);
    Restore(m.dataCache, data);
    Restore(m.codeCache, code);
    m.waitCycles = waits;
    for (uint32 i = 0; i < l.readCount; ++i) l.values[i] = *l.reads[i];
    return repeats;
}

// ---------------------------------------------------------------------------

void LookAt(Loop &l, uint32 index, uint32 pc, uint32 turns)
{
    l.pc = pc;
    l.turnsLeft = turns;
    waitLoopActive |= LOOKED_AT << index;
}

void SetReference(Loop &l, const MPE &m)
{
    Capture(l.reference, m);
    l.referenceSlicePlace = SlicePlace(m.mpeIndex);
    l.packetsAtReference = perf_packets[m.mpeIndex];
    LookAt(l, m.mpeIndex, m.pcexec, l.limit);
}

void Search(Loop &l, const MPE &m)
{
    l.phase = Phase::Search;
    l.limit = 1;
    SetReference(l, m);
}

void Pause(Loop &l, const MPE &m)
{
    l.phase = Phase::Pause;
    l.pause = std::min(1u << std::min(l.failures++, 8u), MAX_PAUSE);
    waitLoopActive &= ~(LOOKED_AT << m.mpeIndex);
}

void CaptureTurn(Loop &l, const MPE &m)
{
    Turn &t = l.turn[l.recorded];
    Capture(t.state, m);
    if (m.HasCaches()) {
        Capture(t.data, m.dataCache);
        Capture(t.code, m.codeCache);
    }
    for (uint32 i = 0; i < l.writeCount; ++i) t.written[i] = *l.writes[i];
}

void Record(Loop &l, MPE &m)
{
    if (l.turn.size() < l.turns) l.turn.resize(l.turns);
    l.phase = Phase::Record;
    l.recorded = 0;
    l.recordSlicePlace = SlicePlace(m.mpeIndex);
    CaptureTurn(l, m);
    LookAt(l, m.mpeIndex, NO_PC, 1);
    m.bTurnNotRepeatable = false;
    waitLoopActive |= 1u << m.mpeIndex;
}

// The program is in the state it was in l.turns turns ago.
void Found(Loop &l, MPE &m)
{
    if (!l.packets || l.packets > MAX_PACKETS || m.breakpointAddress || !(m.mpectl & MPECTRL_MPEGO) ||
        (m.mpeIndex == 3 && nuonEnv.MPE3wait_fieldCounter) || MediaCallbackDue(m.mpeIndex)) {
        Pause(l, m);
        return;
    }
    MpeState first;
    Capture(first, m);
    if (!IterationRepeats(l, m, first)) {
        Pause(l, m);
        return;
    }
    l.attempts = 0;
    Record(l, m);
}

void SetLimit(Loop &l)
{
    l.limitCycle = l.turnLimit == UINT64_MAX ? UINT64_MAX
        : (l.start + l.turnLimit / l.turns * l.period + l.turn[l.turnLimit % l.turns].time) / MPE_TIME_PARTS;
    waitLoopLimit = std::min(waitLoopLimit, l.limitCycle);
}

void Park(Loop &l, MPE &m)
{
    const auto length = [&](const Turn &t) { return t.cycles * MpeCyclePartsAt(m.pcexec); };
    uint32 time = 0, packets = 0;
    for (uint32 i = 0; i < l.turns; ++i) {
        Turn &t = l.turn[i];
        t.time = time;
        t.packetsBefore = packets;
        time += length(t);
        packets += t.packets;
    }
    l.packets = packets;
    l.period = time;
    // Found from the same place in a slice, so the period is whole slices, unless the clock rate of the
    // code changed on the way (MPE Clock Scope)
    if (l.period % (MPE_SLICE_CYCLES * MPE_TIME_PARTS)) {
        waitLoopActive &= ~(1u << m.mpeIndex);
        Pause(l, m);
        return;
    }
    const uint64 startCycle = scheduler->nextMpeCycle[m.mpeIndex];
    l.start = startCycle * MPE_TIME_PARTS + scheduler->mpeFraction[m.mpeIndex];
    l.turnLimit = UINT64_MAX;
    // MPE2's turns count the MPEG hardware's work down: the one that ends it must be executed.
    if (m.mpeIndex == 2 && mpegBduInUse && mpegHwBusy) {
        const uint64 toEvent = (startCycle + MpegHW_CyclesToEvent()) * MPE_TIME_PARTS - l.start;
        const uint64 iterations = (toEvent - 1) / l.period, rest = toEvent - iterations * l.period;
        uint32 i = 0;
        while (l.turn[i].time + length(l.turn[i]) < rest) ++i;
        l.turnLimit = iterations * l.turns + i;
        if (l.turnLimit < MIN_TURNS) {
            waitLoopActive &= ~(1u << m.mpeIndex);
            Pause(l, m);
            return;
        }
    }
    l.phase = Phase::Parked;
    SetLimit(l);
    scheduler->nextMpeCycle[m.mpeIndex] = UINT64_MAX;
    parked |= 1u << m.mpeIndex;
    waitLoopActive &= ~(LOOKED_AT << m.mpeIndex);
}

struct Position { uint64 iterations; uint32 turn; uint64 time; };

// The first turn of a parked MPE at or after a cycle. All its turns that begin within a cycle
// count as run in its place in the round of that cycle.
Position FirstTurn(const Loop &l, uint64 cycle)
{
    const uint64 from = cycle * MPE_TIME_PARTS;
    if (from <= l.start) return {0, 0, l.start};
    Position p;
    p.iterations = (from - l.start) / l.period;
    const uint32 rest = uint32((from - l.start) % l.period);
    p.turn = 0;
    while (p.turn < l.turns && l.turn[p.turn].time < rest) ++p.turn;
    if (p.turn == l.turns) {
        p.turn = 0;
        ++p.iterations;
    }
    p.time = l.start + p.iterations * l.period + l.turn[p.turn].time;
    return p;
}

// Something that the loop depends on changes now: in the turn of MPE
// `waitLoopRunning`, or in the devices' part of a round. Turns go from MPE3 to MPE0.
// A turn is run whole in its place in the round, at the cycle where it began, so the
// change is seen from there, whichever of its steps makes it.
void Unpark(Loop &l, uint32 index)
{
    MPE &m = nuonEnv.mpe[index];
    const uint64 now = waitLoopRunning < 4 ? waitLoopTurnCycle : scheduler->schedulerCycle;
    const Position p = FirstTurn(l, now + (waitLoopRunning < index));
    const uint64 turns = p.iterations * l.turns + p.turn, cycle = p.time / MPE_TIME_PARTS;
    const Turn &t = l.turn[p.turn];
    const uint64 packets = p.iterations * l.packets + t.packetsBefore;
    waitLoopActive &= ~(1u << index);
    parked &= ~(1u << index);
    Restore(m, t.state);
    if (m.HasCaches()) {
        Restore(m.dataCache, t.data);
        Restore(m.codeCache, t.code);
    }
    for (uint32 i = 0; i < l.writeCount; ++i) *l.writes[i] = t.written[i];
    m.cycleCounter = l.turn[(p.turn ? p.turn : l.turns) - 1].packets;
    // A send loop woken in the round of a turn that it did not execute, after its place: the packet
    // of that turn waits for the bus.
    if (l.comm && turns && waitLoopRunning < index) {
        const uint32 last = (p.turn ? p.turn : l.turns) - 1;
        const uint64 before = (p.turn ? p.iterations : p.iterations - 1) * l.period + l.turn[last].time;
        if (l.turn[last].sent && (l.start + before) / MPE_TIME_PARTS == now) {
            m.commctl = (m.commctl & ~COMM_XMIT_STATUS) | COMM_XMIT_BUFFER_FULL_BIT;
            ++nuonEnv.pendingCommRequests;
        }
    }
    if (index == 2 && mpegBduInUse && mpegHwBusy) MpegHW_Tick(uint32(cycle - l.start / MPE_TIME_PARTS));
    perf_packets[index] += packets;
    perf_skippedPackets[index] += packets;
    scheduler->nextMpeCycle[index] = cycle;
    scheduler->mpeFraction[index] = uint32(p.time % MPE_TIME_PARTS);
    if (waitLoopRunning < index) {
        wokenNext = std::min(wokenNext, cycle);
        waitLoopActive |= WOKEN;
    }
    if (turns >= MIN_TURNS) {
        l.failures = 0;
        Search(l, m);
    } else
        Pause(l, m);
}

void LookAtTurn(Loop &l, MPE &m, const uint32 packets, const uint32 cycles)
{
    switch (l.phase) {
        case Phase::Search:
            // Brent's cycle detection: the reference state moves on after 1, 2, 4 ... turns.
            if (m.pcexec == l.pc) {
                --l.turnsLeft;
                if (SameProgramState(m, l.reference) && SlicePlace(m.mpeIndex) == l.referenceSlicePlace) {
                    l.turns = l.limit - l.turnsLeft;
                    l.packets = uint32(perf_packets[m.mpeIndex] - l.packetsAtReference);
                    Found(l, m);
                    break;
                }
                if (l.turnsLeft) break;
            }
            if (l.limit == MAX_TURNS)
                Pause(l, m);
            else {
                l.limit *= 2;
                SetReference(l, m);
            }
            break;
        case Phase::Record: {
            l.turn[l.recorded].sent = (m.commctl & COMM_XMIT_BUFFER_FULL_BIT) != 0;
            l.turn[l.recorded].packets = packets;
            l.turn[l.recorded++].cycles = cycles;
            if (l.recorded < l.turns) {
                CaptureTurn(l, m);
                l.turnsLeft = 1;
                break;
            }
            Turn &first = l.turn[0];
            MpeState now;
            Capture(now, m);
            bool same = now.pcexec == first.state.pcexec && SameProgramState(m, first.state) && SlicePlace(m.mpeIndex) == l.recordSlicePlace;
            for (uint32 i = 0; same && i < l.writeCount; ++i) same = *l.writes[i] == first.written[i];
            if (!same) {
                waitLoopActive &= ~(1u << m.mpeIndex);
                Search(l, m);
            } else if (m.bTurnNotRepeatable) { // the JIT was still compiling it
                waitLoopActive &= ~(1u << m.mpeIndex);
                Pause(l, m);
            } else if (std::memcmp(&now, &first.state, sizeof(now)) ||
                       (m.HasCaches() && !(Same(m.dataCache, first.data) && Same(m.codeCache, first.code)))) {
                // Only values that are set before each use and the caches differ; they settle in one iteration.
                if (++l.attempts < 3)
                    Record(l, m);
                else {
                    waitLoopActive &= ~(1u << m.mpeIndex);
                    Pause(l, m);
                }
            } else
                Park(l, m);
            break;
        }
        default:
            break;
    }
}
} // namespace

void WaitLoopWake(const uint32 index)
{
    if (index == waitLoopRunning) return; // its own turn, while it is being recorded
    Loop &l = loops[index];
    if (l.phase == Phase::Parked)
        Unpark(l, index);
    else { // in the middle of a recording
        waitLoopActive &= ~(1u << index);
        Pause(l, nuonEnv.mpe[index]);
    }
}

void WaitLoopWakeWriter(const uint32 index)
{
    if (loops[index].writeCount) WaitLoopWake(index);
}

void WaitLoopEnter(MpeSchedulerState &state)
{
    scheduler = &state;
    waitLoopRunning = NO_MPE;
    waitLoopActive = parked = 0;
    wokenNext = waitLoopLimit = UINT64_MAX;
    for (Loop &l : loops) l.phase = Phase::Pause;
}

void WaitLoopLeave()
{
    waitLoopRunning = NO_MPE;
    WaitLoopSyncAll();
    waitLoopActive = 0;
}

void WaitLoopCheckLimits()
{
    waitLoopLimit = UINT64_MAX;
    for (uint32 i = 0; i < 4; ++i)
        if (!((parked >> i) & 1))
            continue;
        else if (loops[i].limitCycle <= scheduler->schedulerCycle)
            WaitLoopWake(i);
        else
            waitLoopLimit = std::min(waitLoopLimit, loops[i].limitCycle);
}

void WaitLoopCompare()
{
    for (uint32 i = 0; i < 4; ++i) {
        if (!((waitLoopActive >> i) & 1) || i == waitLoopRunning) continue;
        const Loop &l = loops[i];
        uint32 changed = 0;
        for (uint32 k = 0; k < l.readCount; ++k) changed |= *l.reads[k] ^ l.values[k];
        // A send loop: only its own request may be pending, the one that the bus has still to fail
        if (l.comm) {
            const uint32 ctl = nuonEnv.mpe[i].commctl;
            changed |= ((ctl ^ l.commctl) & ~COMM_XMIT_STATUS) | (nuonEnv.pendingCommRequests != ((ctl & COMM_XMIT_BUFFER_FULL_BIT) ? 1u : 0u));
        }
        if (changed) WaitLoopWake(i);
    }
}

void WaitLoopLook(MPE &m, const uint32 packets, const uint32 cycles)
{
    Loop &l = loops[m.mpeIndex];
    if ((waitLoopActive & LOOKED_AT << m.mpeIndex) && (m.pcexec == l.pc || --l.turnsLeft == 0)) LookAtTurn(l, m, packets, cycles);
    if (waitLoopActive & WAIT_LOOP_WATCHED) WaitLoopCompare();
}

uint64 WaitLoopNextTurn(uint64 nextCycle, const uint64 dueCycle)
{
    waitLoopRunning = NO_MPE;
    waitLoopDevicesDue = dueCycle;
    nextCycle = std::min(nextCycle, wokenNext);
    wokenNext = UINT64_MAX;
    waitLoopActive &= ~WOKEN;
    const uint64 from = std::max(scheduler->schedulerCycle + 1, dueCycle);
    for (uint32 i = 0; i < 4; ++i)
        if ((parked >> i) & 1) {
            nextCycle = std::min(nextCycle, loops[i].limitCycle);
            if (from < nextCycle) nextCycle = std::min(nextCycle, FirstTurn(loops[i], from).time / MPE_TIME_PARTS);
        }
    return nextCycle;
}

void WaitLoopClockAdvanced()
{
    for (uint32 i = 0; i < 4; ++i) {
        Loop &l = loops[i];
        const bool runs = nuonEnv.mpe[i].mpectl & MPECTRL_MPEGO;
        if (l.phase == Phase::Parked) {
            if (MediaCallbackDue(i)) WaitLoopWake(i);
        } else if (l.phase == Phase::Pause) {
            if (l.pause > 1)
                --l.pause;
            else if (runs && skipping)
                Search(l, nuonEnv.mpe[i]);
        } else if (l.phase == Phase::Search && !runs) {
            Pause(l, nuonEnv.mpe[i]); // until it is started
            l.pause = l.failures = 0;
        }
    }
    if (waitLoopActive & WAIT_LOOP_WATCHED) WaitLoopCompare();
}

void WaitLoopClockJumped(const uint64 from, const uint64 to)
{
    for (uint32 i = 0; i < 4; ++i)
        if ((parked >> i) & 1) {
            // The turn that is due then comes late, and the others after it.
            const uint64 next = FirstTurn(loops[i], from).time / MPE_TIME_PARTS;
            if (next < to) {
                loops[i].start += (to - next) * MPE_TIME_PARTS;
                SetLimit(loops[i]);
            }
        }
}
