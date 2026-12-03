// Freeze guard (2026-12-03). forge.test runs in the Palace of Twilight
// (D_MN08A room 10, D_MN08D rooms 53 and 55) stopped
// for good: no GPU stop was recorded, the log ended 4 s before the last
// picture (its SD writer runs below the game on core 0) and the forge.test
// timer, also on core 0 below the game, never ended the run. So the game
// thread kept core 0 busy. This watchdog runs on core 3 (else 2) above
// everything there, wakes every half second, and when the tick heartbeat has
// not moved for `stopSeconds` while the title is in the foreground it writes
// freeze.txt: where the game thread was (frame loop stage, process method,
// tick section) and the newest part of the log ring. In a forge.test run the
// file goes to the output folder and the title ends, so the receiver uploads
// it and the queue goes on without a power cycle.
#include "freeze_guard.hpp"
#include "bootstrap.hpp"
#include "gx_profile.hpp"
#include "release.hpp"
#include <3ds.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

extern "C" void ft_abort(const char* detail) __attribute__((weak));

namespace dusk::native {
namespace {
constexpr unsigned stopSeconds=20;
constexpr std::size_t tailBytes=48*1024;
Thread guard{};
LightEvent stopEvent;
volatile unsigned loopStage{};
int guardCore=-3;

const char* stageName(unsigned stage){
    switch(FreezeLoopStage(stage)){
    case FreezeLoopStage::outside:return "outside the frame loop";
    case FreezeLoopStage::loopStart:return "frame loop start";
    case FreezeLoopStage::input:return "input";
    case FreezeLoopStage::execute:return "fapGm_Execute (process logic and painter)";
    case FreezeLoopStage::afterExecute:return "after fapGm_Execute (frame end, pacing)";
    }
    return "?";
}

// Nothing the guard does once the game stopped may need the heap: in every
// freeze so far nothing at all reached the SD afterwards (not this record,
// not the GPU canary's, not the forge.test result), and each of those starts
// with fopen, i.e. malloc. A game thread stuck inside malloc (a damaged heap)
// holds its lock and stops every thread that allocates, so the console looks
// dead although cores 1-3 still run. A stopped FS module looks the same. So
// the helper threads, the archive and the buffers are made at start; on a
// freeze two helpers each try one thing (malloc, an SD call) and the guard
// tells which of them came back, on the bottom screen first (no SD, no heap),
// then in freeze.txt written with FS calls only. Formats are integer-only:
// newlib's float printing allocates.
constexpr std::size_t recordBytes=40*1024;
struct Helper {Thread thread{};LightEvent go;volatile bool done{};};
Helper mallocProbe,sdWriter;
volatile bool helpersStop{};
char* recordText{};std::size_t recordLength{};
FS_Archive guardArchive{};bool archiveOpen{};
char summary[220];
char sdPath[64];

void mallocProbeMain(void*){
    for(;;){
        LightEvent_Wait(&mallocProbe.go);
        if(helpersStop)return;
        void* p=std::malloc(64);
        std::free(p);
        mallocProbe.done=true;
    }
}
void sdWriterMain(void*){
    for(;;){
        LightEvent_Wait(&sdWriter.go);
        if(helpersStop)return;
        Handle file=0;
        if(archiveOpen&&R_SUCCEEDED(FSUSER_OpenFile(&file,guardArchive,fsMakePath(PATH_ASCII,sdPath),FS_OPEN_WRITE|FS_OPEN_CREATE,0))){
            u32 written=0;
            FSFILE_SetSize(file,0);
            const bool ok=R_SUCCEEDED(FSFILE_Write(file,&written,0,recordText,u32(recordLength),FS_WRITE_FLUSH))&&written==recordLength;
            FSFILE_Close(file);
            sdWriter.done=ok;
        }
    }
}
bool startHelper(Helper& helper,ThreadFunc entry,int core){
    LightEvent_Init(&helper.go,RESET_ONESHOT);
    helper.thread=threadCreate(entry,nullptr,8*1024,0x19,core,false);
    return helper.thread!=nullptr;
}
bool waitHelper(Helper& helper,unsigned seconds){
    helper.done=false;
    LightEvent_Signal(&helper.go);
    for(unsigned n=0;n<seconds*10&&!helper.done;++n)svcSleepThread(100000000LL);
    return helper.done;
}
// Bottom screen, the debug console: printf of strings and integers only.
void screenLine(unsigned row,const char* colour,const char* text){
    std::printf("\x1b[%u;1H%s %-46.46s\x1b[0m",row,colour,text);
}
void flushScreen(){GSPGPU_FlushDataCache(gfxGetFramebuffer(GFX_BOTTOM,GFX_LEFT,nullptr,nullptr),320*240*2);}

void report(unsigned heartbeat,unsigned stoppedSeconds){
    const unsigned stage=loopStage,process=freezeProcessCrumb,section=freezeSectionCrumb;
    const char* sectionName=section&&section-1<gxNamedProfiles.size()?gxNamedProfiles[section-1].name:nullptr;
    const char* kind=!process?"no process method":(process>>16)==0?"execute of":"draw of";
    const unsigned profile=process&0xffffu?(process&0xffffu)-1:0;
    char line[64];
    std::snprintf(line,sizeof(line),"FREEZE: no picture for %u s",stoppedSeconds);screenLine(1,"\x1b[41;37m",line);
    screenLine(2,"",stageName(stage));
    std::snprintf(line,sizeof(line),"%s profile %u",kind,profile);screenLine(3,"",line);
    std::snprintf(line,sizeof(line),"section: %s",sectionName?sectionName:section?"(unnamed)":"none");screenLine(4,"",line);
    screenLine(5,"\x1b[43;30m","testing malloc and the SD...");flushScreen();
    const bool heap=mallocProbe.thread&&waitHelper(mallocProbe,3);
    std::snprintf(summary,sizeof(summary),"Freeze: no tick for %u s; %s; %s profile %u; section %s; malloc %s",stoppedSeconds,stageName(stage),
        kind,profile,sectionName?sectionName:section?"(unnamed)":"none",heap?"answers":"STUCK (heap lock held)");
    if(recordText){
        int n=std::snprintf(recordText,recordBytes,"release=%s\nheartbeat=%u\nstopped_seconds=%u\nloop_stage=%u %s\nprocess_kind=%s\nprocess_profile=%d\n"
            "section_index=%d\nsection_name=%s\nsection_owner=%u\nentry_owner=%u\nguard_core=%d\nmalloc=%s\nsummary=%s\n--- newest log ---\n",
            DUSKLIGHT_RELEASE,heartbeat,stoppedSeconds,stage,stageName(stage),!process?"none":(process>>16)==0?"execute":"draw",
            process&0xffffu?int(profile):-1,section?int(section)-1:-1,sectionName?sectionName:"",unsigned(gxSectionOwner),unsigned(gxEntryOwner),
            guardCore,heap?"answers":"stuck",summary);
        if(n<0)n=0;
        if(std::size_t(n)>=recordBytes)n=int(recordBytes-1);
        recordLength=std::size_t(n)+nativeLogTail(recordText+n,recordBytes-std::size_t(n));
    }
    const bool sd=recordText&&sdWriter.thread&&waitHelper(sdWriter,5);
    std::snprintf(line,sizeof(line),"malloc %s, SD %s",heap?"answers":"STUCK",sd?"answers":"STUCK");
    screenLine(5,heap&&sd?"\x1b[42;30m":"\x1b[41;37m",line);
    logText(summary);logText("\n");
    if(!ft_abort){screenLine(6,"","freeze.txt in /3ds/DuskLight");flushScreen();return;}
    if(!sd){screenLine(6,"\x1b[41;37m","SD stopped: switch the console off");flushScreen();return;}
    screenLine(6,"","freeze.txt written; back to forge.test");flushScreen();
    if(heap)ft_abort(summary); // writes the forge.test result (fopen)
    // The heap is held: leave for the receiver without the result file.
    aptSetChainloader(0x000400000F7E5100ULL,MEDIATYPE_SD);
    aptExit();
    svcExitProcess();
}

void guardMain(void*){
    unsigned last=freezeHeartbeat;
    u64 lastChange=svcGetSystemTick();
    bool reported=false;
    while(LightEvent_WaitTimeout(&stopEvent,500000000LL)!=0){
        const unsigned now=freezeHeartbeat;
        const u64 tick=svcGetSystemTick();
        // HOME menu or sleep stops the frame loop on purpose.
        if(now!=last||!aptIsActive()||loopStage==unsigned(FreezeLoopStage::outside)){
            last=now;lastChange=tick;reported=false;continue;
        }
        const unsigned stopped=unsigned((tick-lastChange)/SYSCLOCK_ARM11);
        if(!reported&&stopped>=stopSeconds){
            reported=true;
            report(now,stopped);
        }
    }
}
}

// SD inventory (forge.test runs, once per release): the owner's card was
// never listed and the game keeps logs, dumps and tour folders there. Lists
// the folders the game writes with their sizes (FSDIR_Read gives the sizes,
// no stat per file: each SD call costs about 27 ms), the free space, and
// copies the three previous sessions' logs and the GPU and freeze records
// into the output folder, so the receiver uploads them.
namespace {
FS_Archive sdmcArchive(){
    static FS_Archive archive{};static bool opened{};
    if(!opened)opened=R_SUCCEEDED(FSUSER_OpenArchive(&archive,ARCHIVE_SDMC,fsMakePath(PATH_EMPTY,"")));
    return archive;
}
struct Inventory {std::FILE* out{};unsigned entries{};};
std::uint64_t listFolder(Inventory& inv,const char* path,unsigned depth){
    Handle archiveDir=0;
    if(R_FAILED(FSUSER_OpenDirectory(&archiveDir,sdmcArchive(),fsMakePath(PATH_ASCII,path)))){
        std::fprintf(inv.out,"%s\t(cannot open)\n",path);
        return 0;
    }
    struct Scratch {FS_DirectoryEntry batch[16];char children[24][128];};
    auto* scratch=static_cast<Scratch*>(std::malloc(sizeof(Scratch)));
    if(!scratch){FSDIR_Close(archiveDir);std::fprintf(inv.out,"%s\t(no memory)\n",path);return 0;}
    auto& batch=scratch->batch;auto& children=scratch->children;
    std::uint64_t total=0;unsigned files=0;unsigned childCount=0;
    for(;;){
        u32 read=0;
        if(R_FAILED(FSDIR_Read(archiveDir,&read,16,batch))||!read)break;
        for(u32 i=0;i<read;++i){
            char name[128]{};
            const ssize_t n=utf16_to_utf8(reinterpret_cast<std::uint8_t*>(name),batch[i].name,sizeof(name)-1);
            name[n>0&&n<ssize_t(sizeof(name))?n:0]=0;
            char full[256];std::snprintf(full,sizeof(full),"%s/%s",path,name);
            if(batch[i].attributes&FS_ATTRIBUTE_DIRECTORY){
                if(depth<4&&childCount<24)std::snprintf(children[childCount++],sizeof(children[0]),"%s",name);
                else std::fprintf(inv.out,"%s/\t(not listed)\n",full);
                continue;
            }
            total+=batch[i].fileSize;++files;++inv.entries;
            if(inv.entries<=4000)std::fprintf(inv.out,"%s\t%llu\n",full,static_cast<unsigned long long>(batch[i].fileSize));
        }
    }
    FSDIR_Close(archiveDir);
    for(unsigned c=0;c<childCount;++c){
        char full[256];std::snprintf(full,sizeof(full),"%s/%s",path,children[c]);
        total+=listFolder(inv,full,depth+1);
    }
    std::free(scratch);
    std::fprintf(inv.out,"%s/\tTOTAL %llu bytes, %u files here\n",path,static_cast<unsigned long long>(total),files);
    return total;
}
void copyCapped(const char* from,const char* to,std::size_t cap){
    std::FILE* in=std::fopen(from,"rb");
    if(!in)return;
    std::FILE* out=std::fopen(to,"wb");
    if(!out){std::fclose(in);return;}
    // The newest part of a long log: skip its beginning.
    if(std::fseek(in,0,SEEK_END)==0){const long size=std::ftell(in);std::fseek(in,size>long(cap)?size-long(cap):0,SEEK_SET);}
    constexpr std::size_t chunk=16*1024;
    if(char* buffer=static_cast<char*>(std::malloc(chunk))){
        std::size_t n;
        while((n=std::fread(buffer,1,chunk,in))>0)std::fwrite(buffer,1,n,out);
        std::free(buffer);
    }
    std::fclose(out);std::fclose(in);
}
// One-time cleanup (2026-12-03, from the inventory of the owner's card): the
// L+R+A dumps of 2026-11-26 (190 MB, already read) and the loose frame CSVs
// of old console tours. The game data, logs, tour state and other titles stay.
void sdCleanupOnce(){
    struct stat info{};
    if(!ft_abort||stat("sdmc:/3ds/forge.test/out",&info)!=0)return;
    constexpr const char* marker="sdmc:/3ds/DuskLight/sd-cleanup-1-done.txt";
    if(stat(marker,&info)==0)return;
    std::FILE* out=std::fopen("sdmc:/3ds/forge.test/out/sd-cleanup.txt","wb");
    if(!out)return;
    const Result dumps=FSUSER_DeleteDirectoryRecursively(sdmcArchive(),fsMakePath(PATH_ASCII,"/3ds/DuskLight/dumps"));
    std::fprintf(out,"/3ds/DuskLight/dumps/\tresult %08lx\n",static_cast<unsigned long>(dumps));
    Handle dir=0;unsigned removed=0;
    if(R_SUCCEEDED(FSUSER_OpenDirectory(&dir,sdmcArchive(),fsMakePath(PATH_ASCII,"/3ds/DuskLight")))){
        auto* batch=static_cast<FS_DirectoryEntry*>(std::malloc(16*sizeof(FS_DirectoryEntry)));
        char (*names)[96]=static_cast<char(*)[96]>(std::malloc(64*96));
        unsigned count=0;u32 read=0;
        while(batch&&names&&R_SUCCEEDED(FSDIR_Read(dir,&read,16,batch))&&read)
            for(u32 i=0;i<read&&count<64;++i){
                if(batch[i].attributes&FS_ATTRIBUTE_DIRECTORY)continue;
                char name[96]{};const ssize_t n=utf16_to_utf8(reinterpret_cast<std::uint8_t*>(name),batch[i].name,sizeof(name)-1);
                name[n>0&&n<ssize_t(sizeof(name))?n:0]=0;
                if(!std::strncmp(name,"frame-seconds-",14)||!std::strcmp(name,"frames.csv"))std::memcpy(names[count++],name,sizeof(name));
            }
        FSDIR_Close(dir);
        for(unsigned i=0;i<count;++i){
            char path[128];std::snprintf(path,sizeof(path),"sdmc:/3ds/DuskLight/%s",names[i]);
            const bool ok=std::remove(path)==0;removed+=ok;
            std::fprintf(out,"%s\t%s\n",path,ok?"deleted":"kept (remove failed)");
        }
        std::free(names);std::free(batch);
    }
    std::fclose(out);
    if(auto* file=std::fopen(marker,"wb")){std::fputs(DUSKLIGHT_RELEASE,file);std::fclose(file);}
    char line[96];std::snprintf(line,sizeof(line),"Native SD cleanup: dumps result %08lx, %u loose CSVs deleted\n",static_cast<unsigned long>(dumps),removed);
    logText(line);
}
void sdInventoryOnce(){
    struct stat info{};
    if(!ft_abort||stat("sdmc:/3ds/forge.test/out",&info)!=0)return;
    constexpr const char* marker="sdmc:/3ds/DuskLight/sd-inventory-done.txt";
    char done[64]{};
    if(auto* file=std::fopen(marker,"rb")){(void)std::fread(done,1,sizeof(done)-1,file);std::fclose(file);}
    if(!std::strcmp(done,DUSKLIGHT_RELEASE))return;
    const u64 start=svcGetSystemTick();
    Inventory inv;
    inv.out=std::fopen("sdmc:/3ds/forge.test/out/sd-inventory.txt","wb");
    if(!inv.out)return;
    FS_ArchiveResource space{};
    if(R_SUCCEEDED(FSUSER_GetSdmcArchiveResource(&space)))
        std::fprintf(inv.out,"release=%s\nsd_free_bytes=%llu\nsd_total_bytes=%llu\n",DUSKLIGHT_RELEASE,
            static_cast<unsigned long long>(std::uint64_t(space.clusterSize)*space.freeClusters),
            static_cast<unsigned long long>(std::uint64_t(space.clusterSize)*space.totalClusters));
    for(const char* folder:{"/3ds/DuskLight","/3ds/forge.test","/3ds"}){
        if(!std::strcmp(folder,"/3ds")){
            // Only the top level of /3ds: the size of each other title's folder is not ours to read.
            Handle dir=0;
            if(R_SUCCEEDED(FSUSER_OpenDirectory(&dir,sdmcArchive(),fsMakePath(PATH_ASCII,folder)))){
                auto* batch=static_cast<FS_DirectoryEntry*>(std::malloc(16*sizeof(FS_DirectoryEntry)));u32 read=0;
                while(batch&&R_SUCCEEDED(FSDIR_Read(dir,&read,16,batch))&&read)
                    for(u32 i=0;i<read;++i){
                        char name[128]{};const ssize_t n=utf16_to_utf8(reinterpret_cast<std::uint8_t*>(name),batch[i].name,sizeof(name)-1);
                        name[n>0&&n<ssize_t(sizeof(name))?n:0]=0;
                        std::fprintf(inv.out,"/3ds/%s%s\n",name,batch[i].attributes&FS_ATTRIBUTE_DIRECTORY?"/":"");
                    }
                std::free(batch);
                FSDIR_Close(dir);
            }
            continue;
        }
        listFolder(inv,folder,0);
    }
    std::fprintf(inv.out,"files=%u\nseconds=%.1f\n",inv.entries,double(svcGetSystemTick()-start)/SYSCLOCK_ARM11);
    std::fclose(inv.out);
    constexpr std::size_t cap=512*1024;
    copyCapped("sdmc:/3ds/DuskLight/log-1.txt","sdmc:/3ds/forge.test/out/previous-log-1.txt",cap);
    copyCapped("sdmc:/3ds/DuskLight/log-2.txt","sdmc:/3ds/forge.test/out/previous-log-2.txt",cap);
    copyCapped("sdmc:/3ds/DuskLight/log-3.txt","sdmc:/3ds/forge.test/out/previous-log-3.txt",cap);
    copyCapped("sdmc:/3ds/DuskLight/gpu-hangs.txt","sdmc:/3ds/forge.test/out/previous-gpu-hangs.txt",cap);
    copyCapped("sdmc:/3ds/DuskLight/freeze.txt","sdmc:/3ds/forge.test/out/previous-freeze.txt",cap);
    copyCapped("sdmc:/3ds/DuskLight/gx-worker-learned.txt","sdmc:/3ds/forge.test/out/previous-gx-worker-learned.txt",cap);
    if(auto* file=std::fopen(marker,"wb")){std::fputs(DUSKLIGHT_RELEASE,file);std::fclose(file);}
    char line[96];std::snprintf(line,sizeof(line),"Native SD inventory: %u files listed in %.1f s\n",inv.entries,double(svcGetSystemTick()-start)/SYSCLOCK_ARM11);
    logText(line);
}
}

void freezeGuardStage(FreezeLoopStage stage){loopStage=unsigned(stage);}

void freezeGuardStart(){
    if(guard)return;
    sdInventoryOnce();
    sdCleanupOnce();
    LightEvent_Init(&stopEvent,RESET_STICKY);
    // Joinable: freezeGuardStop joins it before libc unmaps its stack.
    for(const int core:{3,2,-2}){
        guard=threadCreate(guardMain,nullptr,8*1024,0x18,core,false);
        if(guard){guardCore=core;break;}
    }
    if(guard){
        // Everything a report needs, made now: see report().
        recordText=static_cast<char*>(std::malloc(recordBytes));
        archiveOpen=R_SUCCEEDED(FSUSER_OpenArchive(&guardArchive,ARCHIVE_SDMC,fsMakePath(PATH_EMPTY,"")));
        struct stat info{};
        std::snprintf(sdPath,sizeof(sdPath),"%s",ft_abort&&stat("sdmc:/3ds/forge.test/out",&info)==0?"/3ds/forge.test/out/freeze.txt":"/3ds/DuskLight/freeze.txt");
        startHelper(mallocProbe,mallocProbeMain,guardCore);
        startHelper(sdWriter,sdWriterMain,guardCore);
    }
    char line[96];
    std::snprintf(line,sizeof(line),guard?"Native freeze guard: on core %d, %u s without a tick\n":"Native freeze guard: refused\n",guardCore,stopSeconds);
    logText(line);
}

void freezeGuardStop(){
    loopStage=unsigned(FreezeLoopStage::outside);
    if(!guard)return;
    LightEvent_Signal(&stopEvent);
    threadJoin(guard,U64_MAX);
    threadFree(guard);
    guard=nullptr;
    helpersStop=true;
    for(Helper* helper:{&mallocProbe,&sdWriter})if(helper->thread){
        LightEvent_Signal(&helper->go);
        threadJoin(helper->thread,U64_MAX);
        threadFree(helper->thread);
        helper->thread=nullptr;
    }
    std::free(recordText);recordText=nullptr;
    if(archiveOpen){FSUSER_CloseArchive(guardArchive);archiveOpen=false;}
}
}
