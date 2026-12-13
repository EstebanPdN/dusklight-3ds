#include "companion_pages.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

#include "JSystem/JKernel/JKRArchive.h"
#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_player.h"
#include "d/d_com_inf_game.h"
#include "d/d_item_data.h"
#include "d/d_menu_collect.h"
#include "d/d_meter2_info.h"
#include "dusk/version.hpp"
#include "m_Do/m_Do_audio.h"

// COLLECTION page, game side (game thread). Reads the save into s.collect for
// the painter, fetches and wraps the texts once per opened section or entry,
// decodes the page's archive art, runs the grow animations at the game's 30 Hz,
// and turns touches into the page's actions. Port of companion_collect.cpp,
// companion_touch.cpp:233-293, 478-551, 895-920, 1015-1215 and companion.cpp:1136-1200.
namespace dusk::companion {
using namespace collect;

namespace {
// ------------------------------------------------------------ tables
// Hidden skills in the ougi menu's display order (dMenu_Skill_c::read_open_init).
constexpr int SKILL_EVENT[7] = {339, 338, 340, 341, 342, 343, 344};  // saveBitLabels index
constexpr u32 SKILL_NAME[7] = {1709, 1708, 1710, 1711, 1712, 1713, 1714};
constexpr u32 SKILL_TEXT[7] = {1716, 1715, 1717, 1718, 1719, 1720, 1721};
constexpr const char* SKILL_ORDINAL[7] = {"Skill One",  "Skill Two", "Skill Three", "Skill Four",
                                          "Skill Five", "Skill Six", "Last Skill"};  // msg 1701 + i
// Species names in SAVE order (getFishNum index), as d_menu_fishing.cpp's name_id[].
constexpr u32 FISH_NAME[6] = {0x59E, 0x59D, 0x59B, 0x599, 0x59A, 0x59C};
constexpr u32 TITLE_MSG[5] = {0, 0x5BA, 0x5A1, 0x6A4, 0};
constexpr const char* TITLE_FALLBACK[5] = {"", "Golden Bugs", "Fish Journal", "Hidden Skills", "Mail"};
constexpr const char* SCENT_TEX[5] = {"ni_nioi_medicin.bti", "ni_nioi_child.bti", "ni_nioi_fish.bti",
                                      "ni_nioi_iria.bti", "ni_nioi_pou.bti"};

// Render-rate eases of the PC (0.30 open, 0.70 close at 60 Hz) per 30 Hz game frame.
constexpr float OPEN_RATE = 0.51f, CLOSE_DECAY = 0.49f, DONE = 0.97f, ZERO = 0.03f;

// ------------------------------------------------------------ texts
// A message walk is too heavy for every frame: each string is fetched once,
// latched on success, retried a few times if the archive answered empty.
constexpr int FETCH_TRIES = 8, RETRY_GAP = 10;  // game frames apart
struct Fetch {
    std::uint8_t tries, wait;
    bool done;
};
template <int N> struct Text {
    char s[N];
    Fetch f;
};
struct Texts {
    char player[24];  // the name the texts were fetched under (letters quote it)
    Text<32> title[5];
    Text<16> ordinal[7];
    Text<24> skillName[7];
    Text<24> fishName[6];
    Text<32> scentName[5];
    Text<40> subject[COLLECT_MAIL_MAX];
    Text<20> sender[COLLECT_MAIL_MAX];
} gText;
void dropTexts() { std::memset(&gText, 0, sizeof(gText)); }

// Labels are one line: icon pairs dropped, control bytes as spaces, runs collapsed.
void oneLine(char* s) {
    char* w = s;
    bool space = true;
    for (const char* r = s; *r; ++r) {
        if (*r == 0x02 && r[1]) {
            ++r;
            continue;
        }
        const char ch = std::uint8_t(*r) < 0x20 ? ' ' : *r;
        if (ch == ' ') {
            if (space) {
                continue;
            }
            space = true;
        } else {
            space = false;
        }
        *w++ = ch;
    }
    if (w > s && w[-1] == ' ') {
        --w;
    }
    *w = 0;
}
void getLine(u32 id, char* out, int cap) {
    out[0] = 0;
    dMeter2Info_getStringFull(id, out, cap);
    oneLine(out);
}
template <int N> void fetch(Text<N>& t, u32 id, const char* fallback) {
    if (t.f.done) {
        return;
    }
    if (t.f.wait > 0) {
        --t.f.wait;
        return;
    }
    getLine(id, t.s, N);
    if (t.s[0] || ++t.f.tries >= FETCH_TRIES) {
        t.f.done = true;
    } else {
        t.f.wait = RETRY_GAP;
    }
    if (!t.s[0] && fallback) {
        std::snprintf(t.s, N, "%s", fallback);
    }
}
template <int N, int M> void put(char (&dst)[M], const Text<N>& t) { std::snprintf(dst, M, "%s", t.s); }

// The reader's entry, fetched and wrapped once per open. The raw text only
// lives on the heap for that moment (the longest letter is under 500 bytes).
struct ReaderFetch {
    int view, entry;
    Fetch f;
} gReaderFetch = {-1, -1, {}};
constexpr int BODY_RAW = 4096;

// ------------------------------------------------------------ archive art
// Copied into a scratch buffer (readResource), never through the archive's
// cache; decoded once, then handed to the extra icon keys for the whole run.
constexpr u32 ART_BUFFER = 8 * 1024;  // the largest of these textures is about 3 KB
std::uint32_t gArtDone = 0;
std::uint8_t gArtTries[ART_COUNT];
std::uint32_t gBugsWanted = 0;

JKRArchive* artArchive(int n) {
    if ((n >= ART_QUIVER && n < ART_MSG) || n == ART_MSG + COLLECT_MSG_ITEMICON_SLOT) {
        return dComIfGp_getItemIconArchive();
    }
    return n >= ART_MSG ? dComIfGp_getMain2DArchive() : dComIfGp_getCollectResArchive();
}
void artName(int n, char* out, int cap) {
    if (n == ART_FISH) {
        std::snprintf(out, cap, "ni_item_icon_fish.bti");
    } else if (n == ART_SCROLL) {
        std::snprintf(out, cap, "ni_item_icon_makimono.bti");  // the clctres copy is the upright 32x80
    } else if (n == ART_LETTER) {
        std::snprintf(out, cap, "ni_item_icon_letter.bti");
    } else if (n < ART_QUIVER) {
        std::snprintf(out, cap, "%s", SCENT_TEX[n - ART_SCENT]);
    } else if (n < ART_MSG) {
        std::snprintf(out, cap, "ni_yadutu%d_48.bti", n - ART_QUIVER + 1);  // RAWICON_YADUTU1..3
    } else {
        std::snprintf(out, cap, "%s.bti", COLLECT_MSG_TEX[n - ART_MSG]);
    }
}
void needArt(CollectSnapshot& c, int n) {
    if (n < 0 || n >= ART_COUNT) {
        return;
    }
    const std::uint32_t bit = 1u << n;
    if (gArtDone & bit) {
        c.art |= bit;
        return;
    }
    JKRArchive* arc = artArchive(n);
    if (!arc || gArtTries[n] >= 3) {
        return;  // not mounted yet: again next frame
    }
    ++gArtTries[n];
    char name[48];
    artName(n, name, sizeof(name));
    void* buffer = memalign(32, ART_BUFFER);
    if (!buffer) {
        return;
    }
    lower::Image image;
    if (arc->readResource(buffer, ART_BUFFER, 'TIMG', name) != 0) {
        image = lower::decodeTimg(buffer);
    }
    std::free(buffer);
    if (image.valid() && n == ART_SCROLL) {
        lower::Image tilted = collectTiltScroll(image);
        lower::freeScratchImage(image);
        image = tilted;
    }
    if (!image.valid()) {
        return;
    }
    setExtraIcon(COLLECT_ART_KEY + n, image);
    gArtDone |= bit;
    c.art |= bit;
}
// The inline icons a reader body names.
void needMessageArt(CollectSnapshot& c, const char* body) {
    for (const char* p = body; *p; ++p) {
        if (*p == 0x02 && p[1]) {
            const int idx = std::uint8_t(p[1]) - 1;
            if (idx >= 0 && idx < COLLECT_MSG_ICONS && COLLECT_MSG_SLOT[idx] >= 0) {
                needArt(c, ART_MSG + COLLECT_MSG_SLOT[idx]);
            }
            ++p;
        }
    }
}

// ------------------------------------------------------------ state
struct Gesture {
    bool active, body, dragging;
    float lastY, downX, downY;
    int cand;  // row id that opens on release while the finger stays put
    float candRect[4];
} gGesture = {};
int gPrevLife = -1;

bool menuOpen() { return dComIfGp_isPauseFlag() || dMeter2Info_getWindowStatus() != 0; }
bool zoomActive(const CollectSnapshot& c) { return c.zoomT < 1 && c.zoomFrom[2] > c.zoomFrom[0]; }
bool readerActive(const CollectSnapshot& c) { return c.reader >= 0 && c.readerT < 1 && c.readerFrom[2] > c.readerFrom[0]; }
bool inRect(float x, float y, float x0, float y0, float x1, float y1, float grace = 0) {
    return x >= x0 - grace && x <= x1 + grace && y >= y0 - grace && y <= y1 + grace;
}

void clearReaderText(CollectSnapshot& c) {
    c.readerTitle[0] = 0;
    c.readerCorner[0] = 0;
    collectWrapBody(nullptr, c);
}
void closeReader(CollectSnapshot& c) {
    c.reader = -1;
    c.readerT = 1;
    c.readerClosing = false;
    c.bodyScroll = 0;
    clearReaderText(c);
    gReaderFetch.view = -1;
}
// Straight back to the overview, no animation (damage, leaving the game).
void closeAll(CollectSnapshot& c) {
    closeReader(c);
    c.view = COLLECT_OVERVIEW;
    c.zoomT = 1;
    c.zoomClosing = false;
    c.listScroll = 0;
    c.pressRow = -1;
    gGesture = {};
}

float listMaxScroll(const CollectSnapshot& c) {
    const float content = c.view == COLLECT_SKILLS ? listContentH(7, SKILL_ROW_H, SKILL_GAP)
                                                   : listContentH(c.mailCount, MAIL_ROW_H, MAIL_GAP);
    return std::max(0.0f, content - LIST_VIEW_H);
}
float bodyMaxScroll(const CollectSnapshot& c) {
    return std::max(0.0f, float(c.bodyLines) * READER_LINE_H - READER_VIEW_H);
}

// ------------------------------------------------------------ gear (companion_touch.cpp:233-293, 685)
u8 gearItemFor(int i) {
    switch (i) {
    case 0:
        // The wooden sword holds the box until the Ordon Sword, unless it was
        // given to Talo on the third day (F_0026), as in the pause menu (d_menu_collect.cpp:690).
        return !dComIfGs_isItemFirstBit(dItemNo_SWORD_e) && dComIfGs_isItemFirstBit(dItemNo_WOOD_STICK_e) &&
                       !dComIfGs_isEventBit(0x302)
                   ? dItemNo_WOOD_STICK_e
                   : dItemNo_SWORD_e;
    case 1: return dComIfGs_isItemFirstBit(dItemNo_LIGHT_SWORD_e) ? dItemNo_LIGHT_SWORD_e : dItemNo_MASTER_SWORD_e;
    case 2:
        return dComIfGs_isItemFirstBit(dItemNo_WOOD_SHIELD_e) && !dComIfGs_isItemFirstBit(dItemNo_SHIELD_e)
                   ? dItemNo_WOOD_SHIELD_e
                   : dItemNo_SHIELD_e;
    case 3: return dItemNo_HYLIA_SHIELD_e;
    case 4: return dItemNo_WEAR_KOKIRI_e;
    case 5: return dItemNo_WEAR_ZORA_e;
    default: return dItemNo_ARMOR_e;
    }
}
// Swords are a save write (the actor swaps its loaded models each frame);
// shields and clothes ask the actor to reload, which its execute loop pumps.
void equipGear(int i) {
    const u8 item = gearItemFor(i);
    if (!dComIfGs_isItemFirstBit(item)) {
        return;
    }
    // Worn already: nothing to do, as in the pause menu. The PC equipped again,
    // which for clothes means reloading Link's whole archive.
    if (item == dComIfGs_getSelectEquipSword() || item == dComIfGs_getSelectEquipShield() ||
        item == dComIfGs_getSelectEquipClothes()) {
        return;
    }
    if (menuOpen()) {
        companionMessage("Can't change gear while a menu is open", 75, true);
        companionSound(Z2SE_SYS_ERROR);
        return;
    }
    daPy_py_c* player = daPy_getPlayerActorClass();
    if (!player) {
        return;
    }
    if (player->checkWolf()) {
        companionMessage("Can't change gear as a wolf", 75, true);
        companionSound(Z2SE_SYS_ERROR);
        return;
    }
    if (player->getSwordChangeWaitTimer() != 0 || player->getShieldChangeWaitTimer() != 0 ||
        player->getClothesChangeWaitTimer() != 0) {
        return;  // the previous swap is still reloading
    }
    if (i < 2) {
        dMeter2Info_setSword(item, false);
    } else if (i < 4) {
        dMeter2Info_setShield(item, false);
        if (daAlink_c* alink = daAlink_getAlinkActorClass()) {
            alink->setShieldChange();
        }
    } else {
        dMeter2Info_setCloth(item, false);
        player->setClothesChange(0);
    }
    char name[40], text[64];
    getLine(0x165 + item, name, sizeof(name));
    std::snprintf(text, sizeof(text), "Equipped %s", name[0] ? name : "gear");
    companionMessage(text, 60, false);
    companionSound(Z2SE_SY_ITEM_SET_X);
}

// ------------------------------------------------------------ reads
// Scent art slot (0 medicine .. 4 Poe) and the item that names it (companion_collect.cpp:1194).
int scentSlot(u8 smell, u8& nameItem) {
    nameItem = smell;
    switch (smell) {
    case dItemNo_SMELL_MEDICINE_e: return 0;
    case dItemNo_SMELL_CHILDREN_e: return 1;
    case dItemNo_SMELL_FISH_e: return 2;
    case dItemNo_SMELL_YELIA_POUCH_e:
    case dItemNo_SMELL_PUMPKIN_e: nameItem = dItemNo_SMELL_YELIA_POUCH_e; return 3;  // both are Ilia's trail
    case dItemNo_SMELL_POH_e: return 4;
    default: return -1;
    }
}

// Prepare the twelve overview icons one per frame while another page is
// visible. Keep all archive reads on the game thread. Opening early still
// resolves missing assets synchronously, including gear changed since boot.
unsigned warmIndex = 0;
void warmOverview(CollectSnapshot& c) {
    if (warmIndex >= 12 || !dComIfGp_getItemIconArchive() || !dComIfGp_getCollectResArchive()) return;
    const int slot = int(warmIndex++);
    if (slot < 7) {
        c.gearItem[slot] = gearItemFor(slot);
        companionWantIcon(c.gearItem[slot]);
    } else if (slot < 10) {
        needArt(c, ART_FISH + slot - 7);
    } else if (slot == 10) {
        u8 item = 0;
        const int scent = scentSlot(dComIfGs_getCollectSmell(), item);
        c.scent = scent >= 0 ? std::uint8_t(scent) : 0xFF;
        needArt(c, ART_SCENT + std::max(0, scent));
    } else {
        const int arrows = dComIfGs_getArrowMax();
        c.quiver = arrows >= 100 ? 2 : arrows >= 60 ? 1 : 0;
        needArt(c, ART_QUIVER + c.quiver);
    }
}

void readOverview(Snapshot& s) {
    CollectSnapshot& c = s.collect;
    const u8 sword = dComIfGs_getSelectEquipSword(), shield = dComIfGs_getSelectEquipShield();
    const u8 clothes = dComIfGs_getSelectEquipClothes();
    std::uint8_t owned = 0, worn = 0;
    for (int i = 0; i < 7; ++i) {
        const u8 item = gearItemFor(i);
        c.gearItem[i] = item;
        owned |= dComIfGs_isItemFirstBit(item) ? 1 << i : 0;
        worn |= item == sword || item == shield || item == clothes ? 1 << i : 0;
        companionWantIcon(item);
    }
    c.gearOwned = owned;
    c.gearWorn = worn;
    const int arrowMax = dComIfGs_getArrowMax();
    c.arrowMax = std::uint8_t(arrowMax);
    c.hasBow = dComIfGs_isItemFirstBit(dItemNo_BOW_e) != 0;
    c.quiver = std::uint8_t(arrowMax >= 100 ? 2 : arrowMax >= 60 ? 1 : 0);
    std::uint32_t bugs = 0;
    for (int i = 0; i < 24; ++i) {
        bugs |= dComIfGs_isItemFirstBit(u8(dItemNo_M_BEETLE_e + i)) ? 1u << i : 0;
    }
    c.bugs = bugs;
    std::uint8_t skills = 0;
    for (int i = 0; i < 7; ++i) {
        skills |= dComIfGs_isEventBit(dSv_event_flag_c::saveBitLabels[SKILL_EVENT[i]]) ? 1 << i : 0;
    }
    c.skills = skills;
    int species = 0;
    for (int i = 0; i < 6; ++i) {
        species += dComIfGs_getFishNum(u8(i)) > 0 ? 1 : 0;
    }
    c.fish = std::uint8_t(species);
    c.letters = dMeter2Info_getRecieveLetterNum();
    u8 nameItem = 0;
    const int scent = scentSlot(dComIfGs_getCollectSmell(), nameItem);
    c.scent = scent >= 0 ? std::uint8_t(scent) : 0xFF;
    if (scent >= 0) {
        fetch(gText.scentName[scent], 0x165 + nameItem, "-");
        put(c.scentName, gText.scentName[scent]);
    } else {
        c.scentName[0] = 0;
    }
    // Fused Shadows, or Mirror Shards once the mirror stage begins (companion_collect.cpp:264-305).
    const u8 mask = std::min<u8>(dMenu_Collect3D_c::getMaskMdlVisible(), 2);
    int have = 0, total = 3;
    if (mask == 2) {
        have = dMenu_Collect3D_c::getMirrorNum();
        total = 4;
    } else if (mask == 1) {
        have = dMenu_Collect3D_c::getCrystalNum();
    }
    c.mask = mask;
    c.maskHave = std::uint8_t(std::min(have, total));
    c.maskTotal = std::uint8_t(total);
    needArt(c, ART_FISH);
    needArt(c, ART_SCROLL);
    needArt(c, ART_LETTER);
    needArt(c, ART_SCENT + (scent >= 0 ? scent : 0));
    needArt(c, ART_QUIVER + c.quiver);
}

void readTitle(CollectSnapshot& c) {
    if (TITLE_MSG[c.view] != 0) {
        fetch(gText.title[c.view], TITLE_MSG[c.view], TITLE_FALLBACK[c.view]);
        put(c.title, gText.title[c.view]);
    } else {
        std::snprintf(c.title, sizeof(c.title), "%s", TITLE_FALLBACK[c.view]);
    }
}

void readBugs(CollectSnapshot& c) {
    // Decoded a few a frame: the first visit would otherwise stall on 24 icons.
    for (int i = 0, budget = 4; i < 24 && budget > 0; ++i) {
        if (!(gBugsWanted >> i & 1)) {
            companionWantIcon(dItemNo_M_BEETLE_e + i);
            gBugsWanted |= 1u << i;
            --budget;
        }
    }
    c.bugArt = gBugsWanted;
}

void readFish(CollectSnapshot& c) {
    // The record in inches for PAL English, centimetres otherwise (d_menu_fishing.cpp:142-160).
#if TARGET_PC || VERSION == VERSION_GCN_PAL
    const bool inches = dusk::version::isRegionPal() &&
                        dComIfGs_getPalLanguage() == dSv_player_config_c::LANGUAGE_ENGLISH;
#else
    const bool inches = false;
#endif
    for (int i = 0; i < 6; ++i) {
        const int num = dComIfGs_getFishNum(u8(i)), size = dComIfGs_getFishSize(u8(i));
        c.fishNum[i] = std::uint16_t(num);
        c.fishSize[i] = num > 0 ? std::uint16_t(inches ? int(float(size) / 2.54f) : size) : 0;
        fetch(gText.fishName[i], FISH_NAME[i], "-");
        put(c.fishName[i], gText.fishName[i]);
    }
}

void readSkills(CollectSnapshot& c) {
    for (int i = 0; i < 7; ++i) {
        fetch(gText.ordinal[i], 1701 + i, SKILL_ORDINAL[i]);
        fetch(gText.skillName[i], SKILL_NAME[i], nullptr);
        put(c.skillOrdinal[i], gText.ordinal[i]);
        put(c.skillName[i], gText.skillName[i]);
    }
}

// Received letters, newest first: the save's receive order read backwards
// (companion_collect.cpp:1012-1033).
int sortedLetters(std::uint8_t* out) {
    const int n = dMeter2Info_getRecieveLetterNum();
    int count = 0;
    for (int i = 0; i < n && count < COLLECT_MAIL_MAX; ++i) {
        const int v = dComIfGs_getGetNumber(n - i - 1);
        if (v > 0 && v - 1 < COLLECT_MAIL_MAX) {
            out[count++] = std::uint8_t(v - 1);
        }
    }
    if (count == 0) {  // older saves without the order table: flag order
        for (int i = 0; i < COLLECT_MAIL_MAX; ++i) {
            if (dComIfGs_isLetterGetFlag(i)) {
                out[count++] = std::uint8_t(i);
            }
        }
    }
    return count;
}

void readMail(CollectSnapshot& c) {
    std::uint8_t letters[COLLECT_MAIL_MAX];
    const int n = sortedLetters(letters);
    c.mailCount = std::uint8_t(n);
    int budget = 6;  // message walks per frame
    for (int i = 0; i < COLLECT_MAIL_MAX; ++i) {
        if (i >= n) {
            c.mailLetter[i] = 0;
            c.mailSubject[i][0] = 0;
            c.mailSender[i][0] = 0;
            continue;
        }
        const int li = letters[i];
        c.mailLetter[i] = letters[i];
        Text<40>& subject = gText.subject[li];
        Text<20>& sender = gText.sender[li];
        if (budget > 0 && !subject.f.done) {
            fetch(subject, dMenu_Letter::getLetterSubject(li), nullptr);
            --budget;
        }
        if (budget > 0 && !sender.f.done) {
            fetch(sender, dMenu_Letter::getLetterName(li), nullptr);
            --budget;
        }
        put(c.mailSubject[i], subject);
        put(c.mailSender[i], sender);
    }
    c.listScroll = std::clamp(c.listScroll, 0.0f, listMaxScroll(c));
}

// Title, corner and wrapped body of the open entry, once per open.
void readReader(CollectSnapshot& c) {
    if (c.reader < 0 || c.readerClosing) {
        return;
    }
    if (gReaderFetch.view != c.view || gReaderFetch.entry != c.reader) {
        gReaderFetch = {c.view, c.reader, {}};
        clearReaderText(c);
    }
    Fetch& f = gReaderFetch.f;
    if (f.done) {
        return;
    }
    if (f.wait > 0) {
        --f.wait;
        return;
    }
    const bool skill = c.view == COLLECT_SKILLS && c.reader < 7;
    if (!skill && !(c.view == COLLECT_MAIL && c.reader < COLLECT_MAIL_MAX)) {
        closeReader(c);
        return;
    }
    char* raw = static_cast<char*>(std::malloc(BODY_RAW));
    if (!raw) {
        f.wait = RETRY_GAP;  // the heap is short this moment: try again shortly
        return;
    }
    raw[0] = 0;
    if (skill) {
        const int i = c.reader;  // "Skill One" left, the technique right
        fetch(gText.ordinal[i], 1701 + i, SKILL_ORDINAL[i]);
        put(c.readerTitle, gText.ordinal[i]);
        getLine(SKILL_NAME[i], c.readerCorner, sizeof(c.readerCorner));
        dMeter2Info_getStringFull(SKILL_TEXT[i], raw, BODY_RAW);
    } else {
        const int li = c.reader;  // the subject left, the sender right
        getLine(dMenu_Letter::getLetterSubject(li), c.readerTitle, sizeof(c.readerTitle));
        getLine(dMenu_Letter::getLetterName(li), c.readerCorner, sizeof(c.readerCorner));
        dMeter2Info_getStringFull(dMenu_Letter::getLetterText(li), raw, BODY_RAW);
    }
    if (raw[0] || ++f.tries >= FETCH_TRIES) {
        collectWrapBody(raw, c, dComIfGs_getPlayerName());
        needMessageArt(c, raw);
        c.bodyScroll = std::clamp(c.bodyScroll, 0.0f, bodyMaxScroll(c));
        f.done = true;
    } else {
        f.wait = RETRY_GAP;  // the message archive is not resident yet
    }
    std::free(raw);
}

// Section grow and reader pop, eased per game frame (companion.cpp:493-530).
void animate(CollectSnapshot& c) {
    if (c.view != COLLECT_OVERVIEW) {
        if (c.zoomClosing) {
            c.zoomT *= CLOSE_DECAY;
            if (c.zoomT < ZERO) {
                closeAll(c);
            }
        } else if (c.zoomT < 1) {
            c.zoomT += (1 - c.zoomT) * OPEN_RATE;
            if (c.zoomT > DONE) {
                c.zoomT = 1;
            }
        }
    }
    if (c.reader >= 0) {
        if (c.readerClosing) {
            c.readerT *= CLOSE_DECAY;
            if (c.readerT < ZERO) {
                closeReader(c);
            }
        } else if (c.readerT < 1) {
            c.readerT += (1 - c.readerT) * OPEN_RATE;
            if (c.readerT > DONE) {
                c.readerT = 1;
            }
        }
    }
}

// ------------------------------------------------------------ touch helpers
void openSection(CollectSnapshot& c, std::uint8_t view, const float cell[4]) {
    closeReader(c);
    c.view = view;
    std::memcpy(c.zoomFrom, cell, sizeof(c.zoomFrom));
    c.zoomT = 0;
    c.zoomClosing = false;
    c.listScroll = 0;
    c.pressRow = -1;
    companionSound(Z2SE_SY_MENU_CHANGE_WINDOW);
}

bool overviewTouch(CollectSnapshot& c, float x, float y) {
    const Overview o = overview(X0, TOP, X1);
    constexpr std::uint8_t CELLS[4][2] = {
        {CELL_BUGS, COLLECT_BUGS}, {CELL_FISH, COLLECT_FISH}, {CELL_SKILLS, COLLECT_SKILLS}, {CELL_MAIL, COLLECT_MAIL}};
    for (const auto& cell : CELLS) {
        float r[4];
        counterCell(o, cell[0], r);
        if (inRect(x, y, r[0], r[1], r[2], r[3])) {
            openSection(c, cell[1], r);
            return true;
        }
    }
    for (int i = 0; i < 7; ++i) {
        float bx, by;
        gearBox(o, i, bx, by);
        if (inRect(x, y, bx, by, bx + GEAR_S, by + GEAR_S, 4)) {  // 2 px of grace
            equipGear(i);
            return true;
        }
    }
    return false;
}

// The list row under (x, y): skill row (learned ones only) or save letter index.
int rowAt(const CollectSnapshot& c, float x, float y, float rect[4]) {
    if (x < X0 || x > X1 - ROWS_RIGHT) {
        return -1;
    }
    const bool skills = c.view == COLLECT_SKILLS;
    const int n = skills ? 7 : c.mailCount;
    const float rowH = skills ? SKILL_ROW_H : MAIL_ROW_H, gap = skills ? SKILL_GAP : MAIL_GAP;
    for (int i = 0; i < n; ++i) {
        if (skills && !(c.skills >> i & 1)) {
            continue;
        }
        const float ry = LIST_TOP + float(i) * (rowH + gap) - c.listScroll;
        const float vy0 = std::max(ry, LIST_TOP), vy1 = std::min(ry + rowH, Y1);
        if (vy1 - vy0 > ROW_MIN_SHOWN && y >= vy0 && y <= vy1) {
            rect[0] = X0;
            rect[1] = vy0;
            rect[2] = X1 - ROWS_RIGHT;
            rect[3] = vy1;
            return skills ? i : c.mailLetter[i];
        }
    }
    return -1;
}
}  // namespace

void readCollection(Snapshot& s) {
    CollectSnapshot& c = s.collect;
    // Taking a hit yanks the page back to the overview (companion.cpp:1136-1165).
    const int life = dComIfGs_getLife();
    if (gPrevLife >= 0 && life < gPrevLife && s.ui.page == Page::collection &&
        (c.view != COLLECT_OVERVIEW || c.reader >= 0)) {
        closeAll(c);
    }
    gPrevLife = life;
    animate(c);
    const bool shown = s.ui.page == Page::collection || (s.ui.prevPage == Page::collection && s.ui.pageT < 1);
    if (!shown) {
        warmOverview(c);
        s.overviewReady = warmIndex == 12;
        return;
    }
    const char* player = dComIfGs_getPlayerName();
    if (std::strncmp(player, gText.player, sizeof(gText.player) - 1) != 0) {
        dropTexts();  // another file: its letters may quote another name
        std::snprintf(gText.player, sizeof(gText.player), "%s", player);
        gReaderFetch.view = -1;
    }
    readOverview(s);
    if (c.view > COLLECT_MAIL) {
        closeAll(c);
    }
    if (c.view != COLLECT_OVERVIEW) {
        readTitle(c);
    }
    switch (c.view) {
    case COLLECT_BUGS: readBugs(c); break;
    case COLLECT_FISH: readFish(c); break;
    case COLLECT_SKILLS: readSkills(c); break;
    case COLLECT_MAIL: readMail(c); break;
    default: break;
    }
    readReader(c);
}

bool collectModalTouch(Snapshot&, float, float) { return false; }

bool collectTouchDown(Snapshot& s, float x, float y) {
    CollectSnapshot& c = s.collect;
    gGesture = {};
    gGesture.cand = -1;
    c.pressRow = -1;
    if (c.view == COLLECT_OVERVIEW) {
        return overviewTouch(c, x, y);
    }
    if (zoomActive(c) || readerActive(c)) {
        return true;  // nothing is tappable while a view travels
    }
    if (c.reader >= 0) {
        if (inRect(x, y, BACK_X0, BACK_Y0, BACK_X0 + BACK_W, BACK_Y0 + BACK_H, 4)) {
            c.readerClosing = true;  // shrinks back into its row (one level up)
            companionSound(Z2SE_SY_CURSOR_CANCEL);
            return true;
        }
        gGesture.body = true;
    } else if (c.view != COLLECT_SKILLS && c.view != COLLECT_MAIL) {
        return false;
    } else {
        gGesture.cand = rowAt(c, x, y, gGesture.candRect);
        c.pressRow = std::int8_t(gGesture.cand);
    }
    gGesture.active = true;
    gGesture.downX = x;
    gGesture.downY = y;
    gGesture.lastY = y;
    return true;
}

// A vertical drag scrolls the list or the reader body. It starts once the
// finger leaves the tap slop, so the resistive panel's jitter neither scrolls
// nor cancels a tap.
void collectTouchMove(Snapshot& s, float x, float y) {
    CollectSnapshot& c = s.collect;
    if (!gGesture.active) {
        return;
    }
    if (!gGesture.dragging) {
        const float dx = x - gGesture.downX, dy = y - gGesture.downY;
        if (dx * dx + dy * dy <= TAP_SLOP * TAP_SLOP) {
            return;
        }
        gGesture.dragging = true;
        gGesture.cand = -1;
        c.pressRow = -1;
        gGesture.lastY = y;
        return;
    }
    const float dy = y - gGesture.lastY;
    gGesture.lastY = y;
    if (gGesture.body) {
        c.bodyScroll = std::clamp(c.bodyScroll - dy, 0.0f, bodyMaxScroll(c));
    } else {
        c.listScroll = std::clamp(c.listScroll - dy, 0.0f, listMaxScroll(c));
    }
}

void collectTouchUp(Snapshot& s, float, float) {
    CollectSnapshot& c = s.collect;
    const Gesture g = gGesture;
    gGesture = {};
    c.pressRow = -1;
    if (!g.active || g.dragging || g.body || g.cand < 0 || c.reader >= 0 || zoomActive(c)) {
        return;
    }
    // A still tap on a row opens its entry, popping out of the row.
    closeReader(c);
    c.reader = std::int8_t(g.cand);
    std::memcpy(c.readerFrom, g.candRect, sizeof(c.readerFrom));
    c.readerT = 0;
    companionSound(Z2SE_SY_CURSOR_OK);
}

// "< Overview": home from any depth; an open reader closes with its section,
// which shrinks back into its overview cell (companion_touch.cpp:901-920).
void collectContextTap(Snapshot& s) {
    CollectSnapshot& c = s.collect;
    if (c.view == COLLECT_OVERVIEW) {
        companionSound(Z2SE_SYS_ERROR);
        return;
    }
    closeReader(c);
    c.pressRow = -1;
    c.listScroll = 0;
    gGesture = {};
    if (c.zoomFrom[2] > c.zoomFrom[0]) {
        c.zoomClosing = true;
    } else {
        closeAll(c);
    }
    companionSound(Z2SE_SY_CURSOR_CANCEL);
}

void collectPageChanged(Snapshot& s) {
    gGesture = {};
    s.collect.pressRow = -1;
}

void collectLeaveGameplay(Snapshot& s) {
    CollectSnapshot& c = s.collect;
    closeAll(c);
    c.zoomFrom[0] = c.zoomFrom[2] = 0;
    dropTexts();
    gReaderFetch = {-1, -1, {}};
    gPrevLife = -1;
    warmIndex = 0;
    s.overviewReady = false;
}

}  // namespace dusk::companion
