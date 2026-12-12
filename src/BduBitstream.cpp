#include "BduBitstream.h"
#include "pe_loader.h"
#include "player_rom.h"
#include "BduMacroblock.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"

extern NuonEnvironment nuonEnv;

namespace {
constexpr uint32 active = 1u << 24;
struct BitShifter {
  uint64 bits = 0;
  unsigned count = 0;
  unsigned channel = 0;
  uint32 control = 0;
  uint32 command = 0;
  bool searching = false;
  bool found = false;
} shifter;
Bdu::Decoder decoder;
uint32 errors = 0;
struct OutputBanks {
  Bdu::Macroblock data[2]{};
  bool fieldDct[2]{};
  unsigned first = 0, count = 0;
  Bdu::Macroblock prediction{};
  bool hasPrediction[6][2]{};
  bool waitingForBank = false;
} output;
static void completeMacroblock() {
  MPE& mpe = nuonEnv.mpe[2];
  const unsigned bank = (output.first + output.count) % 2;
  output.data[bank] = decoder.samples;
  output.fieldDct[bank] = (decoder.config & 256) != 0;
  ++output.count;
  mpe.TriggerInterrupt(INT_BDUMBDONE | INT_MCUDCTDONE);
}

struct QuantMatrices {
  uint16 coefficients[64] = {};
  uint8 weights[2][64] = {};
  unsigned command = 0;
  unsigned index = 0;
  bool valid = false;
} matrices;

bool fetchWord()
{
  MPE& source = nuonEnv.mpe[1];
  if (!((source.vdmactla | source.vdmactlb) & active)) return false;
  if (!((shifter.channel ? source.vdmactlb : source.vdmactla) & active))
    shifter.channel ^= 1;
  uint32& descriptor = shifter.channel ? source.vdmactlb : source.vdmactla;
  uint32& ptr = shifter.channel ? source.vdmaptrb : source.vdmaptra;
  if (!(descriptor & 0xffffe)) return false;
  const uint8* bytes = source.GetPointerToMemoryBank(MPE_DTROM_BASE + ptr);
  shifter.bits = (shifter.bits << 16) | (uint32(bytes[0]) << 8) | bytes[1];
  shifter.count += 16;
  ptr = (ptr + 2) & MPE_VALID_MEMORY_MASK;
  descriptor -= 2;
  if (descriptor == active) {
    descriptor = 0;
    shifter.channel ^= 1;
    source.TriggerInterrupt(INT_VDMADONE | INT_VDMAREADY);
  }
  return true;
}

uint32 peek(unsigned n)
{
  return uint32(shifter.bits >> (shifter.count - n)) & ((1u << n) - 1);
}
}

bool UseBiosBitstream()
{
  return !PE_IsLoaded() && !PlayerROM_IsPlayerRunning();
}

void BduReset()
{
  shifter = {};
  matrices = {};
  decoder = {};
  errors = 0;
  output = {};
}

// VM Labs architecture rev. 26, DZZ/IQ communication bus, target 73.
// A matrix write consists of a command packet followed by four data packets.
// A DZZ write sends four 12-bit values per packet for sixteen packets.
void BduReceivePacket(const uint32 words[4])
{
  if (!matrices.command) {
    const unsigned command = words[0] & 7;
    matrices.index = 0;
    if (command == 1 || command == 2 || command == 4) {
      matrices.command = command;
    } else if (command == 5 || command == 6) {
      // The DZZ transfer restores MPEG scan order to raster order before
      // the inverse quantizer indexes weights by coefficient position.
      for (unsigned i = 0; i < 64; ++i)
        matrices.weights[command - 5][Bdu::zigzag[i]] = uint8(matrices.coefficients[i]);
      matrices.valid = true;
    }
    return;
  }

  for (unsigned i = 0; i < 4; ++i) {
    if (matrices.command == 4) {
      matrices.coefficients[matrices.index++] = words[i] & 0xfff;
    } else {
      for (int shift = 24; shift >= 0; shift -= 8)
        matrices.weights[matrices.command - 1][matrices.index++] = uint8(words[i] >> shift);
    }
  }
  if (matrices.index == 64) {
    if (matrices.command != 4) matrices.valid = true;
    matrices.command = 0;
  }
}

void BduService()
{
  MPE& consumer = nuonEnv.mpe[2];
  // Latch the first active descriptor even when the shifter has enough bits.
  // Otherwise two queued descriptors can be consumed in reverse order.
  const MPE& source = nuonEnv.mpe[1];
  if ((source.vdmactla ^ source.vdmactlb) & active)
    shifter.channel = (source.vdmactlb & active) ? 1 : 0;

  if (shifter.control & 2) {
    for (;;) {
      if (output.waitingForBank) {
        if (output.count == 2) break;
        output.waitingForBank = false;
        decoder.start();
        if (!decoder.busy) completeMacroblock();
      }
      while (shifter.count < 28 && fetchWord()) {}
      if (decoder.busy && shifter.count >= 28) {
        const unsigned used = decoder.step(peek(28),matrices.weights);
        if (!used) {
          errors |= decoder.intra() && decoder.position < 0 ? 2u : 1u;
          decoder.busy = false;
          consumer.TriggerInterrupt(INT_BDUERROR);
          break;
        }
        shifter.count -= used;
        if (!decoder.busy) completeMacroblock();
        continue;
      }
      if (!shifter.searching || !(shifter.control & 1) || shifter.count < 24)
        break;
      if (peek(24) == 1) {
        shifter.count -= 24;
        shifter.searching = false;
        shifter.found = true;
      } else {
        shifter.count -= 8;
      }
    }
  }
  BduRefreshFlags(consumer);
}

void BduRefreshFlags(MPE& consumer)
{
  // An interrupt return can restore an older CC word while the BDU has
  // already refilled its window. The coprocessor lines remain live.
  if (!shifter.control) return;
  consumer.cc &= ~(CC_COPROCESSOR0 | CC_COPROCESSOR1);
  if (!output.waitingForBank && !decoder.busy && (shifter.control & 2) && shifter.count >= 28) consumer.cc |= CC_COPROCESSOR0;
  if (shifter.found) consumer.cc |= CC_COPROCESSOR1;
}

// Motion predictor DMA uses half-sample coordinates. NUON keeps luma and
// interleaved chroma in separate maps, addressed independently by the guest.
void BduMotionDma(uint32 flags, uint32 base, uint32 x, uint32 y)
{
  const unsigned plane = (flags >> 3) & 3;
  const unsigned stride = ((flags >> 16) & 255) * 16;
  if (!stride || plane == 2 || (flags & 0x800) || base >> 28 != 4) return;

  const bool luma = plane == 0;
  const bool read = (flags & (1u << 13)) != 0;
  const unsigned format = flags & 7;
  const bool field = format >= 2;
  const int parity = field && (base & 128) ? 1 : 0;
  if (field) base &= ~128u;
  const int size = luma ? 16 : 8;
  const int rows = format >= 4 ? size/2 : size;
  const int step = field ? 2 : 1;
  const int px = int16_t(x) >> 1;
  const int py = (int16_t(y) >> 1) / step;
  const auto address = [&](int col, int row) {
    // Extend a reference picture at its left/top edges for half-sample prediction.
    col = std::clamp(col, 0, int(stride)/(luma ? 1 : 2) - 1);
    return (base + (std::max(0,row)*step+parity)*stride +
            (luma ? col : 2*col+(plane==3))) & MAIN_BUS_VALID_MEMORY_MASK;
  };
  const unsigned bank = output.first;
  const int firstBlock = luma ? 0 : plane == 1 ? 5 : 4;
  const int endBlock = luma ? 4 : firstBlock + 1;
  if (!read && !output.count && !output.hasPrediction[firstBlock][0] &&
      !output.hasPrediction[firstBlock][1]) return;
  for (int row=0; row<rows; ++row) {
    const int by = format>=4 ? 2*row + (format&1) : row;
    for (int col=0; col<size; ++col) {
      const int block = luma ? 2*(by/8)+col/8 : plane==1 ? 5 : 4;
      const int idx = (by%8)*8+col%8;
      const unsigned addr = address(px+col,py+row);
      if (read) {
        const int fx=x&1, fy=y&1;
        const auto* mem=nuonEnv.mainBusDRAM;
        const int pred=(int(mem[addr])+mem[address(px+col+fx,py+row)]
                          +mem[address(px+col,py+row+fy)]+mem[address(px+col+fx,py+row+fy)]+2)/4;
        auto& previous = output.prediction[block][idx];
        previous = int16_t(output.hasPrediction[block][by&1] ? (previous+pred+1)/2 : pred);
      } else {
        const int residualBlock = luma && output.fieldDct[bank] ? 2*(by&1)+col/8 : block;
        const int residualIdx = luma && output.fieldDct[bank] ? (by/2)*8+col%8 : idx;
        const int residual = output.count ? output.data[bank][residualBlock][residualIdx] : 0;
        // For a skipped block the guest can request a prediction without
        // updating the BDU's previous intra/inter setting.
        const int pred = output.hasPrediction[block][by&1]
                           ? output.prediction[block][idx] : 0;
        nuonEnv.mainBusDRAM[addr] = uint8(std::clamp(pred+residual,0,255));
      }
    }
  }
  if (read) {
    for (int block=firstBlock; block<endBlock; ++block) {
      if (format>=4) output.hasPrediction[block][format&1]=true;
      else output.hasPrediction[block][0]=output.hasPrediction[block][1]=true;
    }
  } else if (!(flags & (1u << 30))) {
    if (output.count) { output.first ^= 1; --output.count; }
    for (auto& valid : output.hasPrediction) valid[0] = valid[1] = false;
    if (output.count) nuonEnv.mpe[2].TriggerInterrupt(INT_MCUDCTDONE);
    if (output.waitingForBank) BduService();
  }
}

uint32 BduRead(uint32 reg)
{
  switch (reg) {
    case 0x130: return errors | (matrices.valid ? 1u << 7 : 0);
    case 0x131: return shifter.count >= 28 ? peek(28) : 0;
    case 0x132: {
      const uint32 window = shifter.count >= 28 ? peek(28) : 0;
      unsigned zeros = 0;
      while (zeros < 15 && !(window & (1u << (27 - zeros)))) ++zeros;
      return zeros;
    }
    case 0x133: return (decoder.mode << 13) | (decoder.cbp << 7) | shifter.control;
    case 0x134: return (shifter.command << 9) | decoder.config;
    case 0x135: return shifter.count << 25;
    default: return 0;
  }
}

void BduWrite(uint32 reg, uint32 value)
{
  switch (reg) {
    case 0x120:
      shifter.command = value & 7;
      switch (shifter.command) {
        case 1:
          // Input is supplied in whole words. Discard a partial byte before scanning.
          shifter.count -= shifter.count % 8;
          shifter.found = false;
          shifter.searching = true;
          break;
        case 2: decoder.resetDc(); break;
        case 4: BduReset(); nuonEnv.mpe[2].cc &= ~(CC_COPROCESSOR0|CC_COPROCESSOR1); break;
        case 5: output.waitingForBank = true; break;
        case 6: errors = 0; break;
        case 3:
          shifter.count = 0;
          shifter.searching = shifter.found = false;
          break;
      }
      break;
    case 0x121: decoder.mode = value & 255; return;
    case 0x122: decoder.config = value & 511; return;
    case 0x123: decoder.cbp = value & 63; return;
    case 0x124:
      value &= 31;
      if (value <= 28 && value <= shifter.count) shifter.count -= value;
      break;
    case 0x126: matrices.valid = false; return;
    case 0x125:
      shifter.control = value & 3;
      if (!shifter.control) nuonEnv.mpe[2].cc &= ~(CC_COPROCESSOR0|CC_COPROCESSOR1);
      break;
    default: return;
  }
  BduService();
}

#ifdef LIBRETRO
#include "LibretroStateIO.h"

void TransferBduState(StateIO &io, bool apply)
{
  auto shift = shifter;
  auto dec = decoder;
  auto out = output;
  auto quant = matrices;
  auto err = errors;
  io.fields(shift.bits, shift.count, shift.channel, shift.control, shift.command, shift.searching, shift.found, err);
  io.fields(dec.mode, dec.config, dec.cbp, dec.block, dec.position, dec.parity, dec.busy);
  io.values(dec.dc);
  io.values(dec.coeff);
  for (auto &block : dec.samples) io.values(block);
  for (auto &bank : out.data) for (auto &block : bank) io.values(block);
  io.values(out.fieldDct);
  io.fields(out.first, out.count, out.waitingForBank);
  for (auto &block : out.prediction) io.values(block);
  for (auto &flags : out.hasPrediction) io.values(flags);
  io.values(quant.coefficients);
  for (auto &weights : quant.weights) io.values(weights);
  io.fields(quant.command, quant.index, quant.valid);
  if (shift.count > 64 || shift.channel > 1 || out.first > 1 || out.count > 2 ||
      dec.block > 6 || (dec.busy && dec.block >= 6) ||
      (quant.command && (quant.index >= 64 ||
       (quant.command != 1 && quant.command != 2 && quant.command != 4)))) io.reject();
  if (apply && io.good()) {
    shifter = shift; decoder = dec; output = out; matrices = quant; errors = err;
  }
}
#endif
