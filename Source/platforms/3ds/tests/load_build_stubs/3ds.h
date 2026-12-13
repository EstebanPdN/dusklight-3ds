#pragma once
// Host stand-in for <3ds.h> used by the load_build tests (Tools/3ds/test_load_build.py).
// It declares only the FS service, LightEvent, threadCreate and the system
// tick, with libctru's signatures and constants: a production file compiled
// against it that calls anything else (GSP, the GPU, another service) does
// not compile. Each test defines the functions it uses.
#include <cstddef>
#include <cstdint>

typedef std::uint8_t u8;
typedef std::uint16_t u16;
typedef std::uint32_t u32;
typedef std::uint64_t u64;
typedef std::int32_t s32;
typedef std::int64_t s64;
typedef s32 Result;
typedef u32 Handle;
#define R_SUCCEEDED(res) ((Result)(res) >= 0)
#define R_FAILED(res) ((Result)(res) < 0)

typedef enum { ARCHIVE_SDMC = 0x00000009 } FS_ArchiveID;
typedef enum { PATH_INVALID = 0, PATH_EMPTY = 1, PATH_BINARY = 2, PATH_ASCII = 3, PATH_UTF16 = 4 } FS_PathType;
typedef struct { FS_PathType type; u32 size; const void* data; } FS_Path;
enum { FS_OPEN_READ = 1u << 0, FS_OPEN_WRITE = 1u << 1, FS_OPEN_CREATE = 1u << 2 };
enum { FS_WRITE_FLUSH = 1u << 0, FS_WRITE_UPDATE_TIME = 1u << 8 };
FS_Path fsMakePath(FS_PathType type, const void* path);
Result FSUSER_OpenFileDirectly(Handle* out, FS_ArchiveID archiveId, FS_Path archivePath, FS_Path filePath, u32 openFlags,
                               u32 attributes);
Result FSFILE_Read(Handle handle, u32* bytesRead, u64 offset, void* buffer, u32 size);
Result FSFILE_Write(Handle handle, u32* bytesWritten, u64 offset, const void* buffer, u32 size, u32 flags);
Result FSFILE_GetSize(Handle handle, u64* size);
Result FSFILE_SetSize(Handle handle, u64 size);
Result FSFILE_Close(Handle handle);

typedef enum { RESET_ONESHOT = 0, RESET_STICKY = 1, RESET_PULSE = 2 } ResetType;
typedef struct { void* impl; } LightEvent;
void LightEvent_Init(LightEvent* event, ResetType reset);
void LightEvent_Wait(LightEvent* event);
void LightEvent_Signal(LightEvent* event);
typedef struct Thread_tag* Thread;
typedef void (*ThreadFunc)(void*);
Thread threadCreate(ThreadFunc entry, void* arg, std::size_t stackSize, int prio, int coreId, bool detached);
#define CUR_THREAD_HANDLE 0xFFFF8000
Result svcGetThreadPriority(s32* out, Handle handle);
u64 svcGetSystemTick(void);
#define SYSCLOCK_ARM11 268111856ull
