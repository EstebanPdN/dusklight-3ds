#pragma once
// Name of this release: shown on the bottom screen and written into dumps.
// Alpha 32 (2026-12-09): native Link on, the close-order shutdown; both profiles.
#define DUSKLIGHT_RELEASE "Alpha 32"
#define DUSKLIGHT_RELEASE_UPPER "ALPHA 32"
#ifdef __cplusplus
// The bottom screen prints the upper-case name next to a colour code, so it is
// a literal of its own: the two cannot name different releases (Alpha 23's
// first build showed "ALPHA 22" over dumps that said Alpha 23).
namespace dusk::native::release_check {
constexpr bool sameName(const char* name,const char* upper){
    for(;*name&&*upper;++name,++upper){
        const char c=*name>='a'&&*name<='z'?char(*name-'a'+'A'):*name;
        if(c!=*upper)return false;
    }
    return !*name&&!*upper;
}
static_assert(sameName(DUSKLIGHT_RELEASE,DUSKLIGHT_RELEASE_UPPER),"DUSKLIGHT_RELEASE_UPPER must be DUSKLIGHT_RELEASE in capitals");
}
#endif
