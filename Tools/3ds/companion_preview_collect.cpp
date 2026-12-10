#include "companion_preview.hpp"
#include "companion_pages.hpp"
#include "companion_view.hpp"
#include <cstdio>
#include <cstring>
#include <string>

// COLLECTION page scenes for the Mac preview: the overview (mid-game and a new
// file), each section, both readers, and the two grow animations halfway.
using namespace dusk::companion;
namespace lower = dusk::native::lower;

namespace {
void loadArt() {
    const std::pair<int, const char*> items[] = {
        {0x28, "tt_sword_48"}, {0x29, "ni_mastersword_48"}, {0x49, "ni_mastersword_48"},
        {0x2A, "tt_wood_shield_48"}, {0x2B, "ni_kinotate_48"}, {0x2C, "ni_hairianotate_48"},
        {0x2F, "tt_itumonofuku_s3tc"}, {0x30, "ni_magicarmor_48"}, {0x31, "ni_zouranofuku_48"},
        {0xE0, "ni_item_icon_pou"},
        // Golden bugs, M_BEETLE (0xC0) .. F_MAYFLY (0xD7), male then female.
        {0xC0, "kabuto_osu_00"}, {0xC1, "kabuto_mesu_00"}, {0xC2, "chocho_osu_00"}, {0xC3, "chocho_mesu_00"},
        {0xC4, "kuwagata_osu_00"}, {0xC5, "kuwagata_mesu_00"}, {0xC6, "batta_osu_00"}, {0xC7, "batta_mesu_00"},
        {0xC8, "nanahushi_osu_00"}, {0xC9, "nanahushi_mesu_00"}, {0xCA, "dangomushi_osu_00"},
        {0xCB, "dangomushi_mesu_00"}, {0xCC, "kamakiri_osu_00"}, {0xCD, "kamakiri_mesu_00"},
        {0xCE, "tentomushi_osu_00"}, {0xCF, "tentomushi_mesu_00"}, {0xD0, "katatumuri_osu_00"},
        {0xD1, "katatumuri_mesu_00"}, {0xD2, "tonbo_osu_00"}, {0xD3, "tonbo_mesu_00"}, {0xD4, "ari_osu_00"},
        {0xD5, "ari_mesu_00"}, {0xD6, "kagero_osu_00"}, {0xD7, "kagero_mesu_00"}};
    for (auto& [item, name] : items) setIcon(item, bti(name));
    const char* art[ART_MSG] = {"ni_item_icon_fish", nullptr, "ni_item_icon_letter", "ni_nioi_medicin",
                                "ni_nioi_child", "ni_nioi_fish", "ni_nioi_iria", "ni_nioi_pou",
                                "ni_yadutu1_48", "ni_yadutu2_48", "ni_yadutu3_48"};
    for (int n = 0; n < ART_MSG; ++n) {
        if (art[n]) setIcon(COLLECT_ART_KEY + n, bti(art[n]));
    }
    lower::Image scroll = bti("clct_ni_item_icon_makimono");  // the clctres copy is the 32x80 one
    setIcon(COLLECT_ART_KEY + ART_SCROLL, collectTiltScroll(scroll));
    lower::freeImage(scroll);
    for (int t = 0; t < COLLECT_MSG_TEXTURES; ++t) setIcon(COLLECT_ART_KEY + ART_MSG + t, bti(COLLECT_MSG_TEX[t]));
    Assets& a = assets();
    for (int i = 0; i < 4; ++i) {
        a.heartPart[i] = bti(("zelda_heart_parts_iwasawa_ver2_parts" + std::to_string(i + 1)).c_str());
    }
}

void copy(char* dst, std::size_t cap, const char* src) { std::snprintf(dst, cap, "%s", src); }
template <std::size_t N> void copy(char (&dst)[N], const char* src) { copy(dst, N, src); }

void midGame(CollectSnapshot& c) {
    const std::uint8_t gear[7] = {0x28, 0x29, 0x2B, 0x2C, 0x2F, 0x31, 0x30};
    std::memcpy(c.gearItem, gear, sizeof(gear));
    c.gearOwned = 0x3F;           // everything but the Magic Armor
    c.gearWorn = 1 << 1 | 1 << 3 | 1 << 4;
    c.hasBow = true;
    c.arrowMax = 60;
    c.quiver = 1;
    c.bugs = 0x00F3A5;
    c.skills = 0x0B;
    c.fish = 4;
    c.letters = 9;
    c.scent = 2;
    copy(c.scentName, "Reekfish Scent");
    c.mask = 1;
    c.maskHave = 2;
    c.maskTotal = 3;
    c.art = 0xFFFFFFFFu;
    c.bugArt = 0xFFFFFF;
}

const char* const SKILL_ORD[7] = {"Skill One", "Skill Two", "Skill Three", "Skill Four", "Skill Five", "Skill Six",
                                  "Last Skill"};
const char* const SKILL_NAME[7] = {"Ending Blow", "Shield Attack", "Back Slice", "Helm Splitter", "Mortal Draw",
                                   "Jump Strike", "Great Spin"};
const char* const FISH_NAME[6] = {"Hylian Bass", "Hylian Loach", "Hyrule Bass", "Ordon Catfish", "Reekfish",
                                  "Greengill"};
const char* const MAIL[12][2] = {
    {"Bombs in stock!", "Barnes"},       {"Notice of a new shop", "Malo Mart"}, {"Welcome to Telma's", "Telma"},
    {"Hey, kid!", "Fyer"},               {"Important notice", "Postman"},       {"About the arrows", "Hena"},
    {"To my dear hero", "Agitha"},       {"A letter of thanks", "Ilia"},        {"Gift card", "Purlo"},
    {"Kakariko Village news", "Renado"}, {"Re: the sword", "Rusl"},             {"Invitation", "Jovani"}};

const char SKILL_BODY[] =
    "When an enemy is knocked down,\n"
    "lock on with \x02\x04 and press \x02\x01 to leap\n"
    "high and finish it with a single\n"
    "thrust of your sword.\n"
    "\n"
    "\x02\x2b It works on most enemies that\n"
    "have been knocked to the ground.\n"
    "\x02\x2b Draw your sword with \x02\x02 first.\n"
    "\n"
    "Press \x02\x06 or \x02\x07 to use an item while\n"
    "you wait for the next foe.";

// Paragraphs as single source lines (the game's own are hard-wrapped by pixel
// width, which a hand-written sample cannot match); "Water Bombs" is a heading
// the wrap keeps on its own line.
const char LETTER_BODY[] =
    "Hey there!\n"
    "\n"
    "This is Barnes, of Barnes Bombs in Kakariko Village. I finally have bombs in stock again!\n"
    "\n"
    "I always say there's nothing quite like the sound of a bomb going off in the morning. Or at night. "
    "Or any time, really.\n"
    "\n"
    "Water Bombs\n"
    "Also available, but only for my most loyal customers. You'll need a bomb bag to carry them, and I "
    "happen to know where you can get one of those, too!\n"
    "\n"
    "Come by the shop any time. Don't forget your rupees!\n"
    "\n"
    "Barnes";

void save(const Snapshot& s, const std::string& out, const char* name) {
    drawDashboard(s);
    ::save(out + "/" + name + ".ppm");
}

void sectionStrings(CollectSnapshot& c) {
    for (int i = 0; i < 7; ++i) {
        copy(c.skillOrdinal[i], SKILL_ORD[i]);
        copy(c.skillName[i], SKILL_NAME[i]);
    }
    const std::uint16_t num[6] = {3, 0, 12, 1, 0, 5}, size[6] = {18, 0, 21, 27, 0, 9};
    for (int i = 0; i < 6; ++i) {
        copy(c.fishName[i], FISH_NAME[i]);
        c.fishNum[i] = num[i];
        c.fishSize[i] = size[i];
    }
    c.mailCount = 9;
    for (int i = 0; i < c.mailCount; ++i) {
        c.mailLetter[i] = std::uint8_t(15 - i);
        copy(c.mailSubject[i], MAIL[i][0]);
        copy(c.mailSender[i], MAIL[i][1]);
    }
}
}  // namespace

void previewCollectScenes(Snapshot base, const std::string& out) {
    loadArt();
    Snapshot s = base;
    s.ui.page = s.ui.prevPage = Page::collection;
    s.ui.pageT = 1;
    s.ui.tabRaise[0] = 8;
    s.ui.tabRaise[1] = s.ui.tabRaise[2] = 0;
    s.ui.leftPage = LeftPage::place;
    s.poes = 12;
    s.heartPieces = 3;
    CollectSnapshot& c = s.collect;
    midGame(c);
    sectionStrings(c);
    save(s, out, "collect-overview");

    // Equip feedback, Mirror Shards stage, no scent.
    copy(s.ui.message, "Equipped Hylian Shield");
    s.ui.messageFrames = 40;
    c.mask = 2;
    c.maskHave = 3;
    c.maskTotal = 4;
    c.scent = 0xFF;
    c.quiver = 2;
    c.arrowMax = 100;
    s.heartPieces = 4;
    save(s, out, "collect-overview-mirror");
    s.ui.messageFrames = 0;
    s.ui.message[0] = 0;

    {  // A new file: nothing owned yet.
        Snapshot n = s;
        CollectSnapshot& e = n.collect;
        e.gearOwned = e.gearWorn = 0;
        e.hasBow = false;
        e.arrowMax = 0;
        e.quiver = 0;
        e.bugs = 0;
        e.skills = 0;
        e.fish = 0;
        e.letters = 0;
        e.mask = 0;
        e.scent = 0xFF;
        n.poes = 0;
        n.heartPieces = 0;
        save(n, out, "collect-overview-new");
    }

    midGame(c);
    const collect::Overview o = collect::overview(collect::X0, collect::TOP, collect::X1);
    auto open = [&](std::uint8_t view, const char* title) {
        c.view = view;
        copy(c.title, title);
        c.zoomT = 1;
        c.zoomClosing = false;
        collect::counterCell(o, collect::sectionCell(view), c.zoomFrom);
        c.reader = -1;
        c.listScroll = c.bodyScroll = 0;
        c.pressRow = -1;
    };
    open(COLLECT_BUGS, "Golden Bugs");
    save(s, out, "collect-bugs");
    c.zoomT = 0.51f;
    save(s, out, "collect-zoom-mid");
    c.zoomT = 0.24f;
    save(s, out, "collect-zoom-early");
    open(COLLECT_FISH, "Fish Journal");
    save(s, out, "collect-fish");
    open(COLLECT_SKILLS, "Skills");  // msg 0x6A4 in the US archive
    c.pressRow = 1;
    save(s, out, "collect-skills");
    open(COLLECT_MAIL, "Mail");
    save(s, out, "collect-mail");
    c.mailCount = 12;
    c.letters = 12;
    for (int i = 0; i < 12; ++i) {
        c.mailLetter[i] = std::uint8_t(15 - i);
        copy(c.mailSubject[i], MAIL[i][0]);
        copy(c.mailSender[i], MAIL[i][1]);
    }
    c.listScroll = 140;
    c.pressRow = c.mailLetter[5];
    save(s, out, "collect-mail-scrolled");
    {
        Snapshot n = s;
        n.collect.mailCount = 0;
        n.collect.letters = 0;
        save(n, out, "collect-mail-empty");
    }

    // Skill reader (inline button icons, bullets), then a letter reader.
    open(COLLECT_SKILLS, "Skills");  // msg 0x6A4 in the US archive
    c.reader = 0;
    copy(c.readerTitle, SKILL_ORD[0]);
    copy(c.readerCorner, SKILL_NAME[0]);
    collectWrapBody(SKILL_BODY, c);
    save(s, out, "collect-reader-skill");
    {
        Snapshot n = s;
        n.collect.art &= ~(((1u << COLLECT_MSG_TEXTURES) - 1) << ART_MSG);  // icons not decoded yet
        save(n, out, "collect-reader-skill-letters");
    }

    open(COLLECT_MAIL, "Mail");
    c.listScroll = 0;
    c.reader = 15;
    copy(c.readerTitle, MAIL[0][0]);
    copy(c.readerCorner, MAIL[0][1]);
    collectWrapBody(LETTER_BODY, c);
    save(s, out, "collect-reader-letter");
    c.bodyScroll = 120;
    save(s, out, "collect-reader-letter-scrolled");
    c.bodyScroll = 0;
    // Halfway out of the second row.
    const float ry = collect::LIST_TOP + (collect::MAIL_ROW_H + collect::MAIL_GAP);
    c.readerFrom[0] = collect::X0;
    c.readerFrom[1] = ry;
    c.readerFrom[2] = collect::X1 - collect::ROWS_RIGHT;
    c.readerFrom[3] = ry + collect::MAIL_ROW_H;
    c.readerT = 0.5f;
    save(s, out, "collect-reader-zoom");
    for (const char* label : {"< COLLECTION", "< Collection", "< Overview", "< Home"}) {
        std::printf("collect: \"%s\" is %.1f wide at 8 px (context room 80)\n", label, lower::textWidth(label, TEXT_S));
    }
    std::printf("collect: letter body %d lines, %zu bytes\n", c.bodyLines, std::strlen(c.body));
}
