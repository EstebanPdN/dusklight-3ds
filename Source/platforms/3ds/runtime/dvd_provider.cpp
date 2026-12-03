#include "dvd_provider.hpp"
#include "boot_options.hpp"
#include "bootstrap.hpp"
#include "tour_load_cost.hpp"
#include <dolphin/dvd.h>
#include <dolphin/os.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#if defined(__3DS__)
#include <3ds.h>
#include <malloc.h>
#endif

namespace {
std::atomic_flag providerClaim = ATOMIC_FLAG_INIT;
thread_local dusk::native::DvdProvider* activeProvider = nullptr;
std::atomic<dusk::native::DvdProvider*> sharedProvider{};
struct ServiceMutex {OSMutex value;ServiceMutex(){OSInitMutex(&value);}};
OSMutex* serviceMutex(){static ServiceMutex value;return &value.value;}
// The registry lock covers handles, names and directory cursors in the cached
// FST. The I/O lock serializes file position, commands, callbacks and close.
// A command may take the registry lock briefly. Registry operations never
// acquire the I/O lock or perform a payload read.
struct RegistryAccess {
    OSMutex* mutex{};
    RegistryAccess(){
        if(sharedProvider.load(std::memory_order_acquire)){
            static ServiceMutex registry;
            mutex=&registry.value;
            OSLockMutex(mutex);
        }
    }
    ~RegistryAccess(){if(mutex)OSUnlockMutex(mutex);}
};
struct DvdCall {
    bool shared = sharedProvider.load(std::memory_order_acquire) != nullptr;
    DvdCall([[maybe_unused]] const char* operation=__builtin_FUNCTION()){
        if(!shared)return;
#if defined(__3DS__)
        const auto start=dusk::native::tourGameLoadStart();
#endif
        OSLockMutex(serviceMutex());
#if defined(__3DS__)
        dusk::native::finishTourDvdLock(start,operation);
#endif
    }
    ~DvdCall(){if(shared)OSUnlockMutex(serviceMutex());}
};
dusk::native::DvdProvider* currentProvider(){auto* shared=sharedProvider.load(std::memory_order_acquire);return shared?shared:activeProvider;}
std::atomic<s32> driveStatus{DVD_STATE_NO_DISK};
void publishDrive(dusk::native::DiscStatus status){
    using dusk::native::DiscStatus;
    const s32 state=status==DiscStatus::ready?DVD_STATE_END:
                    status==DiscStatus::missing?DVD_STATE_NO_DISK:
                    status==DiscStatus::unsupported?DVD_STATE_WRONG_DISK:DVD_STATE_FATAL_ERROR;
    driveStatus.store(state,std::memory_order_release);
}
#if defined(__3DS__)
// Who reads the disc: the game code that asked (the return address of the DVD
// call) on the thread it ran on, per report interval. Written under the
// service lock, one reader at a time; the game thread's report takes the
// counts with exchanges and never waits for that lock.
constexpr unsigned readerSlots=24,readSizeClasses=7; // <=64 B, <=1 KiB, <=8 KiB, <=16 KiB, <=32 KiB, <=128 KiB, larger
struct Reader {
    std::atomic<std::uintptr_t> caller{},thread{};
    std::atomic<std::uint32_t> reads{},bytes{},sequential{},sourceCalls{};
    std::atomic<std::uint32_t> sizes[readSizeClasses]{};
};
Reader readers[readerSlots];
unsigned readSizeClass(std::uint32_t n){return n<=64?0:n<=1024?1:n<=8192?2:n<=16384?3:n<=32768?4:n<=131072?5:6;}
void noteReader(const void* caller,std::uint32_t bytes,bool sequential,std::uint32_t sourceCalls){
    const auto key=caller?reinterpret_cast<std::uintptr_t>(caller):std::uintptr_t(1);
    const auto thread=reinterpret_cast<std::uintptr_t>(OSGetCurrentThread());
    Reader* slot=&readers[readerSlots-1]; // whatever finds no slot of its own
    for(unsigned i=0;i+1<readerSlots;++i){
        const auto seen=readers[i].caller.load(std::memory_order_relaxed);
        if(!seen){readers[i].thread.store(thread,std::memory_order_relaxed);readers[i].caller.store(key,std::memory_order_release);slot=&readers[i];break;}
        if(seen==key&&readers[i].thread.load(std::memory_order_relaxed)==thread){slot=&readers[i];break;}
    }
    slot->reads.fetch_add(1,std::memory_order_relaxed);slot->bytes.fetch_add(bytes,std::memory_order_relaxed);
    if(sequential)slot->sequential.fetch_add(1,std::memory_order_relaxed);
    slot->sourceCalls.fetch_add(sourceCalls,std::memory_order_relaxed);
    slot->sizes[readSizeClass(bytes)].fetch_add(1,std::memory_order_relaxed);
}
// disc-trace.txt: every delivered read with a checksum of its bytes, appended
// to disc-trace.bin at each report, so two sessions (read-ahead on and off)
// can be compared read by read and the windows replayed on the Mac
// (Tools/3ds/test_disc_read_ahead.py --trace). Emulator use: it writes the SD.
struct TraceRecord {
    // interval: the report the read was written out with, the log's N-th
    // "Native disc reads" interval (scene changes are logged between them).
    std::uint32_t milliseconds,interval,caller,thread,entry,fileStart,fileBytes,offset,bytes,checksum;
    std::uint16_t sourceCalls;std::uint8_t gameThread,flags;
};
static_assert(sizeof(TraceRecord)==44);
constexpr unsigned traceCapacity=16384;
TraceRecord* traceRecords{};      // written under the service lock
TraceRecord* traceStaging{};      // the report's copy
std::uint32_t traceCount{},traceDropped{},traceInterval{};
bool traceStarted{};
std::uint32_t checksum(const unsigned char* p,std::size_t n){
    std::uint32_t h=2166136261u;
    std::size_t i=0;
    for(;i+4<=n;i+=4){std::uint32_t w;std::memcpy(&w,p+i,4);h=(h^w)*16777619u;h^=h>>15;}
    for(;i<n;++i)h=(h^p[i])*16777619u;
    return h;
}
void traceRead(const void* caller,std::int32_t entry,const dusk::native::DiscFile& file,std::uint32_t offset,
               const void* output,std::uint32_t bytes,std::uint32_t sourceCalls){
    if(!traceRecords)return;
    if(traceCount==traceCapacity){++traceDropped;return;}
    auto& r=traceRecords[traceCount++];
    r.milliseconds=static_cast<std::uint32_t>(svcGetSystemTick()/(SYSCLOCK_ARM11/1000));
    r.interval=traceInterval;
    r.caller=static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(caller));
    r.thread=static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(OSGetCurrentThread()));
    r.entry=static_cast<std::uint32_t>(entry);r.fileStart=file.discOffset();r.fileBytes=file.size();
    r.offset=offset;r.bytes=bytes;r.checksum=checksum(static_cast<const unsigned char*>(output),bytes);
    r.sourceCalls=static_cast<std::uint16_t>(sourceCalls>0xffff?0xffff:sourceCalls);
    r.gameThread=threadGetCurrent()?0:1;r.flags=0;
}
#endif
}
namespace dusk::native {
DvdProvider::DvdProvider(Disc& input) : disc(input) {
    if(disc.currentStatus()!=DiscStatus::ready)return;
    if (activeProvider || providerClaim.test_and_set(std::memory_order_acquire)) return;
    if (!found(disc.findDirectory("/", currentDirectory))) {
        providerClaim.clear(std::memory_order_release); return;
    }
    currentPath[0] = '/';
    owner = OSGetCurrentThread(); activeProvider = this; result = DvdStatus::ready;
    disc.observeState(publishDrive);
}
bool DvdProvider::bound() const { return owner && ((owner == OSGetCurrentThread() && activeProvider == this)||sharedProvider.load(std::memory_order_acquire)==this); }
bool DvdProvider::shareWithGameWorkers(){if(!bound())return false;dusk::native::DvdProvider* empty=nullptr;(void)serviceMutex();return sharedProvider.compare_exchange_strong(empty,this,std::memory_order_release);}
bool DvdProvider::found(DiscFileStatus status) {
    result = status == DiscFileStatus::ready ? DvdStatus::ready :
             status == DiscFileStatus::notFound ? DvdStatus::notFound :
             status == DiscFileStatus::invalidPath ? DvdStatus::invalidArgument : DvdStatus::ioError;
    return status == DiscFileStatus::ready;
}
bool DvdProvider::absolutePath(const char* path, std::array<char, 1024>& output, bool directory) {
    output.fill(0); result = DvdStatus::invalidArgument;
    if (!path) return false;
    std::size_t size = 0;
    while (size < output.size() && path[size]) ++size;
    if (!size || size == output.size()) return false;
    if (directory && size > 1 && path[size - 1] == '/') {
        if (path[size - 2] == '/') return false;
        --size;
    }
    std::size_t prefix = 0;
    if (path[0] != '/') {
        RegistryAccess access;
        if (!disc.directoryValid(currentDirectory)) { result = DvdStatus::ioError; return false; }
        prefix = std::strlen(currentPath.data());
        std::memcpy(output.data(), currentPath.data(), prefix);
        if (prefix > 1) output[prefix++] = '/';
    }
    if (size >= output.size() - prefix) return false;
    std::memcpy(output.data() + prefix, path, size);
    return true;
}
DvdProvider::~DvdProvider() {
    if (!owner) return;
    if (!bound()) fatal("DVD provider destroyed outside its loading worker\n");
    // Do not dereference caller-owned records during teardown; every outstanding
    // record becomes invalid because the scope-local registry disappears.
    auto* shared=this;
    sharedProvider.compare_exchange_strong(shared,nullptr,std::memory_order_acq_rel);
    disc.observeState(nullptr);driveStatus.store(DVD_STATE_NO_DISK,std::memory_order_release);
    activeProvider = nullptr; owner = nullptr; providerClaim.clear(std::memory_order_release);
}
bool DvdProvider::open(const char* path, DVDFileInfo* info) {
    RegistryAccess access;
    if (!bound()) return false;
    result = DvdStatus::invalidArgument;
    if (!path || !info) return false;
    for (const auto& slot : slots) if (slot.info == info) return false;
    std::array<char, 1024> resolved{};
    if (!absolutePath(path, resolved, false)) return false;
    DiscFile file;
    if (!found(disc.findFile(resolved.data(), file))) return false;
    if (file.size() > std::numeric_limits<std::int32_t>::max()) { result = DvdStatus::unsupported; return false; }
    auto slot = std::find_if(slots.begin(), slots.end(), [](const auto& value) { return !value.info; });
    if (slot == slots.end()) {
        result = DvdStatus::exhausted;
        OSReport("Native DVD open exhausted: %u retained file records\n",fileCapacity);
        return false;
    }
    slot->file = file; slot->info = info;
    std::strcpy(slot->path.data(), resolved.data());
    *info = {}; info->length = file.size(); info->startAddr=file.discOffset(); info->cb.state = DVD_STATE_END;
    result = DvdStatus::ready;
    return true;
}
bool DvdProvider::close(DVDFileInfo* info) {
    RegistryAccess access;
    if (!bound()) return false;
    result = DvdStatus::invalidArgument;
    if (!info) return false;
    for (auto& slot : slots) if (slot.info == info) {
        slot.info = nullptr; *info = {}; info->cb.state = DVD_STATE_END;
        result = DvdStatus::ready; return true;
    }
    return false;
}
bool DvdProvider::openEntry(std::int32_t entry,DVDFileInfo* info) {
    RegistryAccess access;
    if(!bound())return false;
    result=DvdStatus::invalidArgument;
    if(entry<0 || !info)return false;
    for(const auto& slot:slots)if(slot.info==info)return false;
    DiscFile file;
    const auto found=disc.openFile(static_cast<std::uint32_t>(entry),file);
    if(found!=DiscFileStatus::ready) {
        result=found==DiscFileStatus::notFound?DvdStatus::notFound:DvdStatus::ioError;
        return false;
    }
    if(file.size()>INT32_MAX){result=DvdStatus::unsupported;return false;}
    auto slot=std::find_if(slots.begin(),slots.end(),[](const auto& value){return !value.info;});
    if(slot==slots.end()){
        result=DvdStatus::exhausted;
        OSReport("Native DVD entry %ld exhausted: %u retained file records\n",static_cast<long>(entry),fileCapacity);
        return false;
    }
    slot->file=file;slot->info=info;slot->path.fill(0);
    *info={};info->length=file.size();info->startAddr=file.discOffset();info->cb.state=DVD_STATE_END;
    result=DvdStatus::ready;return true;
}
std::int32_t DvdProvider::fileStatus(const DVDFileInfo* info) const {
    return info ? commandStatus(&info->cb) : DVD_STATE_FATAL_ERROR;
}
std::int32_t DvdProvider::commandStatus(const DVDCommandBlock* block) const {
    RegistryAccess access;
    if (!bound() || !block) return DVD_STATE_FATAL_ERROR;
    for (const auto& slot : slots) {
        if (slot.info && &slot.info->cb == block && disc.readFile(slot.file, 0, nullptr, 0))
            return block->state;
    }
    return DVD_STATE_FATAL_ERROR;
}
std::int32_t DvdProvider::read(DVDFileInfo* info, void* output, std::int32_t length, std::int32_t offset,
                               [[maybe_unused]] const void* caller) {
    if (!bound()) return DVD_RESULT_FATAL_ERROR;
    result = DvdStatus::invalidArgument;
    if (!info || length < 0 || offset < 0 || (length && !output)) return DVD_RESULT_FATAL_ERROR;
    DiscFile file;
    std::uint32_t count;
    [[maybe_unused]] bool sequential;
    {
        RegistryAccess access;
        const auto slot = std::find_if(slots.begin(), slots.end(),
            [info](const Slot& value) { return value.info == info; });
        if (slot == slots.end()) return DVD_RESULT_FATAL_ERROR;
        file = slot->file;
        if (std::uint32_t(offset) > file.size()) return DVD_RESULT_FATAL_ERROR;
        count = std::min(std::uint32_t(length), file.size() - std::uint32_t(offset));
        sequential = slot->nextOffset == std::uint32_t(offset);
        slot->nextOffset = std::uint32_t(offset) + count;
        info->cb.state = DVD_STATE_BUSY;
        info->cb.command=DVD_COMMAND_READ;
        info->cb.offset = offset; info->cb.length = length; info->cb.addr = output;
        info->cb.currTransferSize = info->cb.transferredSize = 0;
    }
    [[maybe_unused]] const auto sourceBefore = disc.sourceReads();
    const bool success = disc.readFile(file, offset, output, count);
#if defined(__3DS__)
    if (success && count) {
        const auto sourceCalls = static_cast<std::uint32_t>(disc.sourceReads() - sourceBefore);
        noteReader(caller, count, sequential, sourceCalls);
        traceRead(caller, static_cast<std::int32_t>(file.entryIndex()), file, std::uint32_t(offset), output, count, sourceCalls);
    }
#endif
    RegistryAccess completed;
    if (!success) {
        info->cb.state = DVD_STATE_FATAL_ERROR; result = DvdStatus::ioError;
        return DVD_RESULT_FATAL_ERROR;
    }
    // A synchronous read reports only logical bytes, as original archive
    // overlay callers require for their aligned request lengths. No callback.
    info->cb.currTransferSize = info->cb.transferredSize = count;
    info->cb.state = DVD_STATE_END; result = DvdStatus::ready;
    return static_cast<std::int32_t>(count);
}
bool DvdProvider::entryPath(std::int32_t entry, char* output, std::uint32_t capacity) {
    if (!bound()) return false;
    result = DvdStatus::invalidArgument;
    if (entry < 0 || !output || !capacity) return false;
    output[0] = '\0';
    RegistryAccess access;
    for (const auto& slot : slots) if (slot.path[0] && slot.file.entryIndex() == std::uint32_t(entry)) {
        if (!disc.readFile(slot.file, 0, nullptr, 0)) { result = DvdStatus::ioError; return false; }
        const auto bytes = std::strlen(slot.path.data()) + 1;
        if (bytes > capacity) return false;
        std::memcpy(output, slot.path.data(), bytes); result = DvdStatus::ready; return true;
    }
    result = DvdStatus::unsupported;
    return false;
}
std::int32_t DvdProvider::pathEntry(const char* path) {
    if(!bound())return -1;
    if(path && path[0]=='/'){
        // Absolute names depend only on the validated, immutable FST. The
        // process-owned disc stays mounted until every game worker has exited.
        std::uint32_t index;
        return found(disc.findEntry(path,index)) ? static_cast<std::int32_t>(index) : -1;
    }
    std::array<char, 1024> resolved{};
    if (!absolutePath(path, resolved, false)) return -1;
    std::uint32_t index = 0;
    if (!found(disc.findEntry(resolved.data(), index))) return -1;
    result=DvdStatus::ready;return static_cast<std::int32_t>(index);
}
bool DvdProvider::changeDirectory(const char* path) {
    if (!bound()) return false;
    std::array<char, 1024> resolved{};
    if (!absolutePath(path, resolved, true)) return false;
    DiscDirectory directory;
    if (!found(disc.findDirectory(resolved.data(), directory))) return false;
    RegistryAccess access;
    currentDirectory = directory; currentPath = resolved; return true;
}
bool DvdProvider::currentDirectoryPath(char* output, std::uint32_t capacity) {
    if (!bound()) return false;
    result = DvdStatus::invalidArgument;
    if (!output || !capacity) return false;
    output[0] = 0;
    if (!disc.directoryValid(currentDirectory)) { result = DvdStatus::ioError; return false; }
    const auto bytes = std::min<std::size_t>(std::strlen(currentPath.data()), capacity - 1);
    std::memcpy(output, currentPath.data(), bytes); output[bytes] = 0;
    result = DvdStatus::ready; return true;
}
bool DvdProvider::directoryMatches(const DirectorySlot& slot, const DVDDir* info) const {
    return slot.info == info && info && disc.directoryValid(slot.directory) &&
           info->entryNum == slot.directory.entryIndex() && info->location == slot.directory.location() &&
           info->next == slot.directory.next();
}
bool DvdProvider::openDirectory(const char* path, DVDDir* info) {
    if (!bound()) return false;
    std::array<char, 1024> resolved{};
    if (!absolutePath(path, resolved, true)) return false;
    std::uint32_t index = 0;
    if (!found(disc.findEntry(resolved.data(), index))) return false;
    return openDirectoryEntry(index, info);
}
bool DvdProvider::openDirectoryEntry(std::int32_t index, DVDDir* info) {
    if (!bound()) return false;
    result = DvdStatus::invalidArgument;
    if (index < 0 || !info) return false;
    for (const auto& slot : directories) if (slot.info == info) return false;
    DiscDirectory directory;
    if (!found(disc.openDirectory(index, directory))) return false;
    auto slot = std::find_if(directories.begin(), directories.end(), [](const auto& value) { return !value.info; });
    if (slot == directories.end()) { result = DvdStatus::exhausted; return false; }
    slot->info = info; slot->directory = directory; slot->entry = {};
    *info = {directory.entryIndex(), directory.location(), directory.next()};
    result = DvdStatus::ready; return true;
}
bool DvdProvider::readDirectory(DVDDir* info, DVDDirEntry* output) {
    if (!bound()) return false;
    result = DvdStatus::invalidArgument;
    if (!info || !output) return false;
    *output = {};
    for (auto& slot : directories) if (slot.info == info) {
        if (!directoryMatches(slot, info)) { result = DvdStatus::ioError; return false; }
        if (!found(disc.readDirectory(slot.directory, slot.entry))) return false;
        info->location = slot.directory.location();
        *output = {slot.entry.index, slot.entry.directory, slot.entry.name.data()};
        return true;
    }
    return false;
}
bool DvdProvider::rewindDirectory(DVDDir* info) {
    if (!bound()) return false;
    result = DvdStatus::invalidArgument;
    for (auto& slot : directories) if (directoryMatches(slot, info)) {
        if (!disc.rewindDirectory(slot.directory)) { result = DvdStatus::ioError; return false; }
        slot.entry = {}; info->location = slot.directory.location();
        result = DvdStatus::ready; return true;
    }
    return false;
}
bool DvdProvider::closeDirectory(DVDDir* info) {
    if (!bound()) return false;
    result = DvdStatus::invalidArgument;
    if (!info) return false;
    for (auto& slot : directories) if (slot.info == info) {
        slot = {}; *info = {}; result = DvdStatus::ready; return true;
    }
    return false;
}
bool DvdProvider::diskID(DVDDiskID* output) {
    static_assert(sizeof(DVDDiskID)==32);
    if(!bound())return false;
    DVDDiskID actual{};
    if(!disc.read(0,&actual,sizeof(actual))){result=DvdStatus::ioError;return false;}
    if(output)*output=actual;
    result=DvdStatus::ready;return true;
}
}
// The drive state is one atomic published by the disc observer: reading it
// needs no service lock. The audio mixer reads it in every subframe, inside
// the JAS lock (JASAramStream::dvdErrorCheck); behind the service lock it
// waited for every disc read of the loader thread (up to hundreds of ms) and
// for the game thread's directory walks (Alpha 12 console, F_SP00 minigame:
// the mixer busy as long as the game's update, 9.5 ms of each 16.7 ms block).
extern "C" s32 DVDGetDriveStatus(){ return driveStatus.load(std::memory_order_acquire);}
extern "C" BOOL DVDCheckDisk(){ return DVDGetDriveStatus()==DVD_STATE_END;}
extern "C" BOOL DVDLowReadDiskID(DVDDiskID* output,DVDLowCallback callback) { DvdCall call;
    if(!currentProvider() || !currentProvider()->diskID(output))return false;
    if(callback)callback(0); // Same successful completion code as pinned Aurora.
    return true;
}
extern "C" s32 DVDConvertPathToEntrynum(const char* path) {
    auto* provider=currentProvider();
    return provider?provider->pathEntry(path):-1;
}
extern "C" BOOL DVDOpen(const char* path, DVDFileInfo* info) {
    return currentProvider() && currentProvider()->open(path, info);
}
extern "C" BOOL DVDChangeDir(const char* path) { RegistryAccess access;
    return currentProvider() && currentProvider()->changeDirectory(path);
}
extern "C" BOOL DVDGetCurrentDir(char* output, u32 capacity) { RegistryAccess access;
    return currentProvider() && currentProvider()->currentDirectoryPath(output, capacity);
}
extern "C" BOOL DVDFastOpenDir(s32 entry, DVDDir* info) { RegistryAccess access;
    return currentProvider() && entry >= 0 && std::uint64_t(entry) <= INT32_MAX &&
           currentProvider()->openDirectoryEntry(static_cast<std::int32_t>(entry), info);
}
extern "C" int DVDOpenDir(const char* path, DVDDir* info) { RegistryAccess access;
    return currentProvider() && currentProvider()->openDirectory(path, info);
}
extern "C" int DVDReadDir(DVDDir* info, DVDDirEntry* output) { RegistryAccess access;
    return currentProvider() && currentProvider()->readDirectory(info, output);
}
extern "C" int DVDCloseDir(DVDDir* info) { RegistryAccess access;
    return currentProvider() && currentProvider()->closeDirectory(info);
}
extern "C" void DVDRewindDir(DVDDir* info) { RegistryAccess access;
    if (currentProvider()) currentProvider()->rewindDirectory(info);
}
extern "C" BOOL DVDFastOpen(s32 entry,DVDFileInfo* info) {
    if(!currentProvider() || entry<0 || std::uint64_t(entry)>INT32_MAX)return false;
    return currentProvider()->openEntry(static_cast<std::int32_t>(entry),info);
}
extern "C" s32 DVDGetFileInfoStatus(const DVDFileInfo* info) {
    return currentProvider()?currentProvider()->fileStatus(info):DVD_STATE_FATAL_ERROR;
}
extern "C" s32 DVDGetCommandBlockStatus(const DVDCommandBlock* block) {
    return currentProvider()?currentProvider()->commandStatus(block):DVD_STATE_FATAL_ERROR;
}
extern "C" s32 DVDCancel(volatile DVDCommandBlock* block){ DvdCall call;
    // This provider finishes reads before returning/invoking callbacks. A
    // registered completed command has nothing in flight to cancel. Invalid
    // or another thread's records must not be reported as cancelled.
    if(!currentProvider()||currentProvider()->commandStatus(const_cast<const DVDCommandBlock*>(block))!=DVD_STATE_END)return DVD_RESULT_FATAL_ERROR;
    return DVD_RESULT_GOOD;
}
extern "C" BOOL DVDClose(DVDFileInfo* info) { DvdCall call;
    return currentProvider() && currentProvider()->close(info);
}
namespace {
s32 readFor(const void* caller, DVDFileInfo* info, void* output, s32 length, s32 offset) { DvdCall call("DVDReadPrio");
    if (!currentProvider() || length < 0 || offset < 0 ||
        std::uint64_t(length) > INT32_MAX || std::uint64_t(offset) > INT32_MAX) return DVD_RESULT_FATAL_ERROR;
    return currentProvider()->read(info, output, static_cast<std::int32_t>(length), static_cast<std::int32_t>(offset), caller);
}
}
extern "C" s32 DVDReadPrio(DVDFileInfo* info, void* output, s32 length, s32 offset, s32) {
    return readFor(__builtin_return_address(0), info, output, length, offset);
}
extern "C" BOOL DVDReadAsyncPrio(DVDFileInfo* info,void* output,s32 length,s32 offset,DVDCallback callback,s32) { DvdCall call;
    // Finish registry/state updates before invoking user code. The callback may
    // read another file or close this record; nothing touches info afterward.
    const auto count=readFor(__builtin_return_address(0),info,output,length,offset);
    if(count<0)return false;
    info->callback=callback;
    if(callback)callback(count,info);
    return true;
}
extern "C" BOOL DVDConvertEntrynumToPath(s32 entry, char* output, u32 capacity) {
    if (!currentProvider() || entry < 0 || std::uint64_t(entry) > INT32_MAX) return false;
    return currentProvider()->entryPath(static_cast<std::int32_t>(entry), output, capacity);
}

namespace dusk::native {
namespace {
// Chosen by replaying two emulator sessions (title and twelve zones, 8,446
// game reads) through the windows: 2 x 256 KiB with a first fill of 128 KiB
// made 749 SD calls where the game made 8,446 reads, for 1 % fewer bytes than
// it asked (no fill passes a file's end); a third or fourth window changed
// nothing there, the second is for music streamed while an archive loads.
struct ReadAheadChoice { unsigned windows=2; unsigned windowKiB=256; unsigned firstKiB=128; bool on=true; bool trace=false; };
ReadAheadChoice readAheadChoice(const BootOptions* options){
    ReadAheadChoice choice;
    if(!options)return choice;
    if(options->present("disc-readahead-off.txt"))choice.on=false;
    if(auto* file=options->open("disc-readahead.txt")){
        // "windows=4 window=128 first=32" (KiB); anything else keeps the default.
        char text[96]{};const auto n=std::fread(text,1,sizeof(text)-1,file);std::fclose(file);text[n]=0;
        unsigned value;
        if(const char* at=std::strstr(text,"windows=");at&&std::sscanf(at+8,"%u",&value)==1)choice.windows=value;
        if(const char* at=std::strstr(text,"window=");at&&std::sscanf(at+7,"%u",&value)==1)choice.windowKiB=value;
        if(const char* at=std::strstr(text,"first=");at&&std::sscanf(at+6,"%u",&value)==1)choice.firstKiB=value;
    }
    choice.trace=options->present("disc-trace.txt");
    return choice;
}
}
bool initializeOriginalDisc(const BootOptions* options){
    // Retained through process exit: no FILE/FST destruction can race a worker.
    auto* disc=new Disc;
    // The windows live as long as the Disc (never freed): a loader still
    // inside a read at exit can never copy from released memory.
    const auto choice=readAheadChoice(options);
    if(choice.on){
        const std::size_t window=std::size_t(choice.windowKiB)*1024,bytes=window*choice.windows;
#if defined(__3DS__)
        auto* storage=bytes&&bytes<=4u*1024*1024?static_cast<unsigned char*>(memalign(64,bytes)):nullptr;
#else
        auto* storage=bytes&&bytes<=4u*1024*1024?static_cast<unsigned char*>(std::malloc(bytes)):nullptr;
#endif
        const bool configured=storage&&disc->configureReadAhead(storage,bytes,choice.windows,window,std::size_t(choice.firstKiB)*1024);
        if(!configured)std::free(storage);
        unbufferedSdReads=configured;
        OSReport(configured?"Native disc read-ahead: on, %u windows of %u KiB (first fill %u KiB), %u KiB of the process heap; disc-readahead-off.txt turns it off\n"
                           :"Native disc read-ahead: off, %u windows of %u KiB (first fill %u KiB) refused or no memory\n",
                 choice.windows,choice.windowKiB,choice.firstKiB,static_cast<unsigned>(bytes/1024));
    }else OSReport("Native disc read-ahead: off (disc-readahead-off.txt)\n");
#if defined(__3DS__)
    if(choice.trace){
        traceRecords=static_cast<TraceRecord*>(std::malloc(sizeof(TraceRecord)*traceCapacity));
        traceStaging=static_cast<TraceRecord*>(std::malloc(sizeof(TraceRecord)*traceCapacity));
        if(!traceRecords||!traceStaging){std::free(traceRecords);std::free(traceStaging);traceRecords=traceStaging=nullptr;}
        OSReport("Native disc trace: %s (disc-trace.bin)\n",traceRecords?"on":"no memory");
    }
#endif
    if(disc->open(gameImagePath)!=DiscStatus::ready){delete disc;return false;}
    auto* provider=new DvdProvider(*disc);
    if(!provider->bound()||!provider->shareWithGameWorkers()){delete provider;delete disc;return false;}
    return true;
}
}
#if defined(__3DS__)
namespace dusk::native {
void reportDiscReaders(unsigned pictures){
    for(auto& r:readers){
        if(!r.caller.load(std::memory_order_acquire))continue;
        const auto reads=r.reads.exchange(0,std::memory_order_relaxed);
        if(!reads)continue;
        const auto bytes=r.bytes.exchange(0,std::memory_order_relaxed),seq=r.sequential.exchange(0,std::memory_order_relaxed),
                   calls=r.sourceCalls.exchange(0,std::memory_order_relaxed);
        std::uint32_t sizes[readSizeClasses];
        for(unsigned i=0;i<readSizeClasses;++i)sizes[i]=r.sizes[i].exchange(0,std::memory_order_relaxed);
        OSReport("Native disc reader %08lx on %08lx, last %u pictures: reads %lu (%lu KiB, sequential %lu, SD calls %lu) by size <=64B/1K/8K/16K/32K/128K/larger %lu/%lu/%lu/%lu/%lu/%lu/%lu\n",
            static_cast<unsigned long>(r.caller.load(std::memory_order_relaxed)),static_cast<unsigned long>(r.thread.load(std::memory_order_relaxed)),
            pictures,static_cast<unsigned long>(reads),static_cast<unsigned long>(bytes/1024),static_cast<unsigned long>(seq),static_cast<unsigned long>(calls),
            static_cast<unsigned long>(sizes[0]),static_cast<unsigned long>(sizes[1]),static_cast<unsigned long>(sizes[2]),static_cast<unsigned long>(sizes[3]),
            static_cast<unsigned long>(sizes[4]),static_cast<unsigned long>(sizes[5]),static_cast<unsigned long>(sizes[6]));
    }
    if(const auto* provider=sharedProvider.load(std::memory_order_acquire)){
        const auto& ahead=provider->image().readAheadState();
        if(ahead.enabled()){
            const auto& st=ahead.stats();
            static std::uint32_t last[9];
            const std::uint32_t now[9]={st.reads.get(),st.readBytes.get(),st.fromMemory.get(),st.partly.get(),st.fills.get(),
                                        st.fillBytes.get(),st.direct.get(),st.directBytes.get(),st.fallbacks.get()};
            std::uint32_t d[9];for(unsigned i=0;i<9;++i){d[i]=now[i]-last[i];last[i]=now[i];}
            if(d[0])OSReport("Native disc read-ahead, last %u pictures: game reads %lu (%lu KiB) from memory %lu, partly %lu; SD fills %lu (%lu KiB), direct %lu (%lu KiB), failed fills %lu\n",
                pictures,static_cast<unsigned long>(d[0]),static_cast<unsigned long>(d[1]/1024),static_cast<unsigned long>(d[2]),
                static_cast<unsigned long>(d[3]),static_cast<unsigned long>(d[4]),static_cast<unsigned long>(d[5]/1024),
                static_cast<unsigned long>(d[6]),static_cast<unsigned long>(d[7]/1024),static_cast<unsigned long>(d[8]));
        }
    }
    if(traceRecords){
        std::uint32_t taken,dropped;
        OSLockMutex(serviceMutex());
        taken=traceCount;dropped=traceDropped;
        std::memcpy(traceStaging,traceRecords,sizeof(TraceRecord)*taken);traceCount=0;traceDropped=0;++traceInterval;
        OSUnlockMutex(serviceMutex());
        if(auto* out=std::fopen("sdmc:/3ds/DuskLight/disc-trace.bin",traceStarted?"ab":"wb")){
            if(!traceStarted){std::fwrite("DLDTRC01",1,8,out);const std::uint32_t size=sizeof(TraceRecord);std::fwrite(&size,4,1,out);traceStarted=true;}
            std::fwrite(traceStaging,sizeof(TraceRecord),taken,out);std::fclose(out);
        }
        if(dropped)OSReport("Native disc trace: %lu reads not recorded (the buffer was full)\n",static_cast<unsigned long>(dropped));
    }
}
}
#endif
extern "C" void DVDInit(){DvdCall call;if(!currentProvider()||!currentProvider()->bound())OSPanic(__FILE__,__LINE__,"Original DVD startup requires validated native disc service");}
