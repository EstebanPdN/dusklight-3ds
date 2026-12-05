#pragma once
// Build identity (Beta 03 protocol F2, guard R3): a hash of the game's own
// loaded code and read-only data, from the start of .text (0x100000) up to
// __exidx_start. The game computes it from memory at start; package.py
// (Tools/3ds/build_identity.py) computes the same value from the ELF and keeps
// it beside the CIA. A run log whose `build_code` differs from the CIA's is not
// a run of that CIA. The learned worker strikes are keyed by it too: a release
// label is shared by many test builds and once turned the worker off in runs
// of other CIAs (batch 1203, 2026-12-04).
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace dusk::native::build_identity {

// FNV-1a over little-endian 32-bit words, 64-bit state. Mirrored by
// Tools/3ds/build_identity.py (code_hash); test_build_identity.py checks both.
inline std::uint64_t codeHash(const std::uint32_t* words,std::size_t count){
    std::uint64_t hash=0xcbf29ce484222325ull;
    for(std::size_t i=0;i<count;++i){hash^=words[i];hash*=0x100000001b3ull;}
    return hash;
}

inline void codeText(std::uint64_t hash,char (&text)[17]){
    std::snprintf(text,sizeof(text),"%016llx",static_cast<unsigned long long>(hash));
}

#if defined(__3DS__)
extern "C" const char __exidx_start[];
// The value of this build: computed once (about 1M words, a few ms at start).
inline const char* buildCode(){
    static char text[17]{};
    if(!text[0]){
        constexpr std::uintptr_t begin=0x100000u;
        const auto end=reinterpret_cast<std::uintptr_t>(__exidx_start)&~std::uintptr_t(3);
        codeText(codeHash(reinterpret_cast<const std::uint32_t*>(begin),(end-begin)/4),text);
    }
    return text;
}
#endif

} // namespace dusk::native::build_identity
