#pragma once
#include "gx_commands.hpp"
#include <array>

namespace dusk::native::gx {
// Trimmed state key of a recorded J3D shape (features.txt `keytrim`, C3 of the
// batch 1203 paint analysis; gx_command_draw.cpp nativeStateKey). The full
// key hashes every BP word outside the replayed constants: also words no
// planner of a record reads, which a draw before it may leave behind with
// another value in every picture (the indirect matrices and scales of a water
// surface, the TEV words of stages past the material's count, the copy and
// load registers, the texture coordinate scales, the maps no stage samples, the
// TLUT loads no sampled map selects). A shape after such a draw then missed its
// record every picture and was planned again.
//
// The trimmed bp and texture components hash only what the BP side of the
// retained proof reads (nativeTranslationId: "the BP state actually read by
// the raster/material decoders", checked by retained-verify.txt): the
// generation mode, each used stage's colour and alpha words, indirect command,
// order and konst selection halves, the swap tables, scissor, scissor offset,
// depth, blend, constant alpha, pixel control, alpha compare, Z environment,
// fog type and projection kind; and, for each map a used stage samples (every
// map when the material has indirect stages), its seven image registers and the
// TLUT loads its TLUT register can select. Each word carries its valid bit.
// TEV colours, fog and every XF row stay as the full key has them (replayed or
// keyed by the full key's cp and xf components). Proof of the rule:
// tests/record_key_property_test.cpp (Tools/3ds/test_record_key.py).
//
// `Skip` (tests only): a BP register left out, for the negative control.
struct TrimmedKey {std::uint32_t bp{},texture{};};
// Built for size on the console (one call per state change of a shape).
#if defined(__GNUC__)&&!defined(__clang__)
#define DUSK_TRIMMED_KEY_SIZE [[gnu::optimize("Os")]]
#else
#define DUSK_TRIMMED_KEY_SIZE
#endif
template<unsigned Skip=0x100>
DUSK_TRIMMED_KEY_SIZE inline TrimmedKey trimmedKeyParts(const CommandRegisters& r){
    TrimmedKey k{2166136261u^0x6b657974u,2166136261u^0x74726d78u};
    const auto mix=[](std::uint32_t& h,std::uint32_t v){h=(h^v)*16777619u;};
    const auto word=[&](std::uint32_t& h,unsigned reg,std::uint32_t mask=0xffffffu){
        if(reg!=Skip)mix(h,(r.bp[reg]&mask)|(std::uint32_t(r.bpValid[reg])<<24));
    };
    word(k.bp,0);
    const unsigned stages=((r.bp[0]>>10)&15)+1;
    unsigned maps=(r.bp[0]>>16)&7?0xffu:0u;
    for(unsigned i=0;i<stages;++i){
        const unsigned shift=12*(i&1);
        word(k.bp,0xc0+2*i);word(k.bp,0xc1+2*i);word(k.bp,0x10+i);
        word(k.bp,0x28+i/2,0x3ffu<<shift);word(k.bp,0xf6+i/2,0x3ffu<<(4+10*(i&1)));
        const auto order=r.bp[0x28+i/2]>>shift;
        if(order&64)maps|=1u<<(order&7);
    }
    for(unsigned reg=0xf6;reg<=0xfd;++reg)word(k.bp,reg,15);
    for(const unsigned reg:{0x20u,0x21u,0x59u,0x40u,0x41u,0x42u,0x43u,0xf3u,0xf5u})word(k.bp,reg);
    word(k.bp,0xf1,0xf00000u);
    // The sampled maps' image registers, then the TLUT loads their TLUT
    // registers select (loops with run-time trip counts: one copy of each).
    std::array<unsigned,8> offsets{},selects{};
    unsigned used=0;
    for(unsigned map=0;map<8;++map)if(maps&(1u<<map)){
        offsets[used]=(map/4)*32+map%4;selects[used]=r.bp[0x98+offsets[used]]&1023;++used;
        mix(k.texture,map);
    }
    static constexpr unsigned images[7]{0x80,0x84,0x88,0x8c,0x90,0x94,0x98};
    for(unsigned n=0;n<7*used;++n)word(k.texture,images[n%7]+offsets[n/7]);
    for(const auto& load:r.tluts){
        if(!load.entries)continue;
        bool selected=false;
        for(unsigned n=0;n<used;++n)selected|=load.offset==selects[n];
        if(selected){mix(k.texture,load.token);mix(k.texture,load.offset^(load.entries<<16));}
    }
    mix(k.texture,r.tlutOverflow);
    return k;
}
#undef DUSK_TRIMMED_KEY_SIZE
}
