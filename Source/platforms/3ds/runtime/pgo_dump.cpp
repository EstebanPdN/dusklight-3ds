#include "pgo.hpp"
// GCC's gcov.h declares C functions without a C++ linkage guard.
extern "C" {
#include <gcov.h>
}
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" void OSReport(const char* format,...);
// The linker's bounds of the section GCC lists every object's counts in
// (-fprofile-info-section=duskgcov: a C name, so ld defines them).
extern "C" {
extern const struct gcov_info* const __start_duskgcov[];
extern const struct gcov_info* const __stop_duskgcov[];
}
namespace dusk::native::pgo {
namespace {
// An SD write call costs tens of milliseconds whatever its size: the stream
// is written in large pieces.
constexpr unsigned pieceBytes=256*1024;
struct Sink {
    std::FILE* file{};
    unsigned char* piece{};
    unsigned used{};
    unsigned long long bytes{};
    bool failed{};
    void flush(){
        if(used&&std::fwrite(piece,1,used,file)!=used)failed=true;
        bytes+=used;used=0;
    }
};
void write(const void* data,unsigned bytes,void* arg){
    auto& sink=*static_cast<Sink*>(arg);
    auto* from=static_cast<const unsigned char*>(data);
    while(bytes){
        const unsigned part=bytes<pieceBytes-sink.used?bytes:pieceBytes-sink.used;
        std::memcpy(sink.piece+sink.used,from,part);
        sink.used+=part;from+=part;bytes-=part;
        if(sink.used==pieceBytes)sink.flush();
    }
}
void name(const char* file,void* arg){__gcov_filename_to_gcfn(file,write,arg);}
// Only value counters need memory, and this build has none (arcs only).
void* allocate(unsigned bytes,void*){return std::malloc(bytes);}
}
bool dump(const char* directory){
    Sink sink;
    char path[160];std::snprintf(path,sizeof(path),"%s/pgo.gcfn",directory);
    sink.piece=static_cast<unsigned char*>(std::malloc(pieceBytes));
    sink.file=sink.piece?std::fopen(path,"wb"):nullptr;
    if(!sink.file){
        OSReport("Native PGO: cannot write %s\n",path);
        std::free(sink.piece);
        return false;
    }
    std::setvbuf(sink.file,nullptr,_IONBF,0);
    unsigned objects=0;
    for(auto* info=__start_duskgcov;info!=__stop_duskgcov;++info,++objects)
        __gcov_info_to_gcda(*info,name,write,allocate,&sink);
    sink.flush();
    if(std::fclose(sink.file))sink.failed=true;
    std::free(sink.piece);
    OSReport("Native PGO: %u objects, %llu bytes to %s%s\n",objects,sink.bytes,path,sink.failed?" (WRITE FAILED)":"");
    return !sink.failed;
}
}
