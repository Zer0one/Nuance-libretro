#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>

// A command can span multiple VLD DMA transfers. Keep the coefficient position
// and predictors until six 8x8 blocks have been reconstructed or a VLC fails.
namespace Bdu {
struct Code { uint16_t prefix; uint8_t length; int8_t run, level; };
#include "BduVlcTables.h"
constexpr uint8_t zigzag[64] = {
  0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
  35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63
};
constexpr uint8_t alternate[64] = {
  0,8,16,24,1,9,2,10,17,25,32,40,48,56,57,49,41,33,26,18,3,11,4,12,19,27,34,42,50,58,35,43,
  51,59,20,28,5,13,6,14,21,29,36,44,52,60,37,45,53,61,22,30,7,15,23,31,38,46,54,62,39,47,55,63
};
inline int clampCoeff(int x) { return std::max(-2048, std::min(2047, x)); }
using Block = std::array<int16_t,64>;
using Macroblock = std::array<Block,6>;

inline void inverseDct(const Block& coeff, Block& output)
{
  static const auto basis = [] {
    std::array<std::array<double,8>,8> b{};
    for (int u=0; u<8; ++u)
      for (int x=0; x<8; ++x)
        b[u][x] = (u ? 0.5 : std::sqrt(0.125)) * std::cos((2*x+1)*u*3.14159265358979323846/16);
    return b;
  }();
  double tmp[8][8]{};
  for (int v=0; v<8; ++v)
    for (int u=0; u<8; ++u)
      if (coeff[v*8+u])
        for (int x=0; x<8; ++x) tmp[v][x] += coeff[v*8+u] * basis[u][x];
  for (int y=0; y<8; ++y)
    for (int x=0; x<8; ++x) {
      double sum=0;
      for (int v=0; v<8; ++v) sum += tmp[v][x] * basis[v][y];
      output[y*8+x] = int16_t(std::max(-256L, std::min(255L, std::lround(sum))));
    }
}

struct Decoder {
  unsigned mode=0, config=0, cbp=0;
  int dc[3]={1024,1024,1024}; // scaled DCT coefficients, independent of precision
  unsigned block=0;
  int position=-1, parity=0;
  bool busy=false;
  Block coeff{};
  Macroblock samples{};
  bool intra() const { return (config & 128) != 0; }
  void resetDc() { std::fill_n(dc,3,1024); }
  void skipUncoded() {
    while (block<6 && !(cbp & (32u>>block))) ++block;
    busy=block<6;
  }
  void start() {
    block=0; position=-1; parity=0; coeff={}; samples={}; skipUncoded();
  }
  void finishBlock() {
    if (!(mode&128) && !(parity&1)) coeff[63]^=1;
    inverseDct(coeff,samples[block]);
    ++block; coeff={}; position=-1; parity=0; skipUncoded();
  }
  // The lookahead always contains 28 right-justified bits. Return consumed
  // bits, or zero on invalid input. Each symbol including escape fits in 28.
  unsigned step(uint32_t bits, const uint8_t weights[2][64]) {
    unsigned used=0;
    auto take=[&](unsigned n) {
      used+=n;
      return int((bits>>(28-used)) & ((1u<<n)-1));
    };
    if (intra() && position<0) {
      const unsigned plane=block<4 ? 0 : block-3;
      for (const auto& c: (plane ? dcChroma : dcLuma)) {
        if (bits>>(28-c.length) != c.prefix) continue;
        used=c.length;
        const int size=c.level;
        int delta=take(size);
        if (size && delta<(1<<(size-1))) delta-= (1<<size)-1;
        const int scale=(mode>>3)&15;
        dc[plane]=clampCoeff(dc[plane]+delta*scale);
        coeff[0]=int16_t(dc[plane]); parity=coeff[0]; position=0;
        return used;
      }
      return 0;
    }
    int run=0, level=0;
    if (!intra() && position<0 && (bits&(1u<<27))) {
      used=1; level=take(1)?-1:1;
    } else {
      const bool tableOne=intra() && (mode&1);
      // Prefixes are at most sixteen bits. Build the index once for both VLC tables.
      static const auto indices=[] {
        std::array<std::array<uint8_t,65536>,2> lut{};
        for (unsigned t=0;t<2;++t) {
          const auto& codes=t?coeffOne:coeffZero;
          for (unsigned i=0;i<113;++i) {
            const unsigned count=1u<<(16-codes[i].length);
            std::fill_n(lut[t].begin()+codes[i].prefix*count,count,uint8_t(i+1));
          }
        }
        return lut;
      }();
      const unsigned index=indices[tableOne][bits>>12];
      if (!index) return 0;
      const auto& c=(tableOne?coeffOne:coeffZero)[index-1];
      used=c.length; run=c.run; level=c.level;
      if (run==-2) { if (position<0) return 0; finishBlock(); return used; }
      if (run==-1) {
        run=take(6);
        if (mode&128) {
          level=take(8);
          if (!level) level=take(8);
          else if (level==128) level=take(8)-256;
          else if (level>128) level-=256;
        } else {
          level=take(12); if (level&2048) level-=4096;
        }
        if (!level || level==-2048) return 0;
      } else if (take(1)) level=-level;
    }
    position+=run+1;
    if (position>=64) return 0;
    const unsigned k=((mode&4)?alternate:zigzag)[position];
    const int q=(2*std::abs(level)+(intra()?0:1))*(config&127)*weights[intra()?0:1][k]/32;
    int value=(mode&128) && q ? ((q-1)|1) : q;
    value=clampCoeff(level<0?-value:value);
    coeff[k]=int16_t(value); parity^=value;
    return used;
  }
};
}
