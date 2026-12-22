#include "LibretroMachineState.h"
#include "NuonEnvironment.h"
#include "comm.h"
#include "Syscall.h"
#include <cstring>
#include <type_traits>

extern uint32 mpeFlags[4];

namespace {
// Memory goes by pages of 4 KB, each behind a byte: 0, the page follows; 1, every byte of the page
// has the value of the next byte. Memory that nothing wrote holds $CD (init_nuon_mem): most of the
// four MPEs' local address spaces, 8 MB each, and parts of the main and system bus RAM.
constexpr size_t PAGE = 4096;
// The value of every byte of the page, or -1
int uniformPage(const uint8 *page)
{
    uint64 first;
    std::memcpy(&first, page, 8);
    if (first != 0x0101010101010101ull * (first & 0xff)) return -1;
    uint64 diff = 0;
    for (size_t i = 8; i < PAGE; i += 8) {
        uint64 v;
        std::memcpy(&v, page + i, 8);
        diff |= v ^ first;
    }
    return diff ? -1 : int(first & 0xff);
}

// Stops at the end of its room: then good is false and the section is not complete
struct Write {
    uint8 *next, *end;
    bool good = true;
    bool room(size_t count) {
        good = good && size_t(end - next) >= count;
        return good;
    }
    void bytes(uint8 *source, size_t count) {
        if (!room(count)) return;
        std::memcpy(next, source, count);
        next += count;
    }
    void pages(uint8 *source, size_t count) {
        for (size_t i = 0; i < count && good; i += PAGE) {
            const int value = uniformPage(source + i);
            if (!room(value < 0 ? 1 + PAGE : 2)) return;
            *next++ = value < 0 ? 0 : 1;
            if (value < 0) bytes(source + i, PAGE);
            else *next++ = uint8(value);
        }
    }
};

// Goes through a section without changing the machine: whether it fits its size
struct Check {
    const uint8 *next, *end;
    bool good = true;
    bool take(size_t count) {
        good = good && size_t(end - next) >= count;
        if (good) next += count;
        return good;
    }
    void bytes(uint8 *, size_t count) { take(count); }
    void pages(uint8 *, size_t count) {
        for (size_t i = 0; i < count && take(1); i += PAGE) {
            const uint8 kind = next[-1];
            good = good && kind <= 1;
            take(kind ? 1 : PAGE);
        }
    }
};

struct Read {
    const uint8 *next;
    void bytes(uint8 *dest, size_t count) {
        std::memcpy(dest, next, count);
        next += count;
    }
    void pages(uint8 *dest, size_t count) {
        for (size_t i = 0; i < count; i += PAGE) {
            if (*next++) std::memset(dest + i, *next++, PAGE);
            else bytes(dest + i, PAGE);
        }
    }
};

// Encode numeric registers little endian. RAM already contains the guest bytes.
template<class Stream, class T>
void word(Stream &stream, T &value)
{
    uint8 bytes[sizeof(T)];
    if constexpr (std::is_same_v<Stream, Write>) {
        for (size_t i = 0; i < sizeof(T); ++i)
            bytes[i] = static_cast<uint8>(value >> (i * 8));
    }
    stream.bytes(bytes, sizeof(bytes));
    if constexpr (std::is_same_v<Stream, Read>) {
        value = 0;
        for (size_t i = 0; i < sizeof(T); ++i)
            value |= T(bytes[i]) << (i * 8);
    }
}

template<class Stream, class... T>
void words(Stream &stream, T &...values)
{
    (word(stream, values), ...);
}

template<class Stream, size_t N>
void registers(Stream &stream, uint32 (&bank)[N])
{
    for (auto &value : bank)
        word(stream, value);
}

template<class Stream>
void transfer(Stream &s, NuonEnvironment &machine)
{
    uint32 transmitter = GetCommTransmitter();
    uint32 interrupts = static_cast<uint32>(machine.schedule_intsrc);
    words(s, machine.cycleCounter, machine.pendingCommRequests, transmitter,
          interrupts, machine.MPE3wait_fieldCounter);
    for (uint64 &cycle : CommRecvReadCycles()) words(s, cycle);
    for (auto &reply : machine.commReplies) {
        registers(s, reply.data);
        words(s, reply.comminfo, reply.receiver, reply.held);
    }
    registers(s, mpeFlags);
    if constexpr (std::is_same_v<Stream, Read>) {
        RestoreCommTransmitter(transmitter);
        machine.schedule_intsrc = static_cast<LONG>(interrupts);
    }
    s.pages(machine.mainBusDRAM, sizeof(machine.mainBusDRAM));
    s.pages(machine.systemBusDRAM, sizeof(machine.systemBusDRAM));
    for (MPE &m : machine.mpe) {
        uint32 wait = GetInterruptWaitMask(m.mpeIndex);
        word(s, wait);
        if constexpr (std::is_same_v<Stream, Read>)
            RestoreInterruptWaitMask(m.mpeIndex, wait);
        s.pages(m.dtrom, sizeof(m.dtrom));
        registers(s, m.reg_union);
        // tempreg_union is the copy of the registers that a packet reads while it changes them: set
        // at the start of each packet that needs it, and of no use between packets. The engines keep
        // it differently, so it is not part of the machine.
        if constexpr (std::is_same_v<Stream, Read>)
            std::memcpy(m.tempreg_union, m.reg_union, sizeof(m.tempreg_union));
        // pcfetchnext is the target of a branch that is still to be taken, and of no use when none is
        // (ecuSkipCounter 0): what is left there differs from engine to engine.
        uint32 branchTarget = m.ecuSkipCounter ? m.pcfetchnext : 0;
        words(s, m.mpectl, m.excepsrc, m.excepclr, m.excephalten,
              m.pcfetch, m.pcroute, m.pcexec, branchTarget,
              m.intvec1, m.intvec2, m.intsrc, m.intclr, m.intctl, m.inten1,
              m.inten1set, m.inten1clr, m.inten2sel, m.xybase, m.uvbase,
              m.linpixctl, m.clutbase, m.sp, m.dabreak, m.odmactl, m.odmacptr,
              m.mdmactl, m.mdmacptr, m.comminfo, m.commctl);
        registers(s, m.commxmit);
        registers(s, m.commrecv);
        words(s, m.configa, m.configb, m.dcachectl, m.icachectl, m.vdmactla,
              m.vdmactlb, m.vdmaptra, m.vdmaptrb, m.ecuSkipCounter,
              m.interpretNextPacket, m.cycleCounter);
        if constexpr (std::is_same_v<Stream, Read>)
            m.pcfetchnext = branchTarget;
        if (m.HasCaches()) {
            if constexpr (std::is_same_v<Stream, Read>) m.CachesFromRegisters();
            for (MpeCache *cache : {&m.dataCache, &m.codeCache}) {
                word(s, cache->lastWay);
                registers(s, cache->tags);
                if constexpr (std::is_same_v<Stream, Read>)
                    cache->SetLastWay(cache->lastWay < cache->ways ? cache->lastWay : 0);
            }
        }
    }
}

void discardDecodedCode(MPE &m)
{
    m.InvalidateICache();
    m.nativeCodeCache.Flush();
    // Overlay IDs refer to the current process's compiled blocks. Recompute
    // the ID from the restored IRAM on the next local instruction fetch.
    m.invalidateRegionStart = MPE_IRAM_BASE;
    m.invalidateRegionEnd = MPE_IRAM_BASE + MPE::overlayLengths[m.mpeIndex] - 1;
    m.bInvalidateInstructionCaches = m.bInvalidateInterpreterCache = false;
    m.interpreterInvalidateRegionStart = UINT32_MAX;
    m.interpreterInvalidateRegionEnd = 0;
}
} // namespace

size_t SaveProcessorMemory(NuonEnvironment &machine, void *data, size_t capacity)
{
    if (!data) return 0;
    Write stream{static_cast<uint8 *>(data), static_cast<uint8 *>(data) + capacity};
    transfer(stream, machine);
    return stream.good ? size_t(stream.next - static_cast<uint8 *>(data)) : 0;
}

bool ProcessorMemoryFits(NuonEnvironment &machine, const void *data, size_t size)
{
    if (!data) return false;
    const auto *begin = static_cast<const uint8 *>(data);
    Check stream{begin, begin + size};
    transfer(stream, machine);
    return stream.good && stream.next == stream.end;
}

bool LoadProcessorMemory(NuonEnvironment &machine, const void *data, size_t size)
{
    if (!ProcessorMemoryFits(machine, data, size))
        return false;
    Read stream{static_cast<const uint8 *>(data)};
    transfer(stream, machine);
    for (MPE &m : machine.mpe)
        discardDecodedCode(m);
    return true;
}
