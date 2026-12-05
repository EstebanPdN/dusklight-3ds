#include "helpers/native_thread.h"
#include "os_thread.hpp"
#include <3ds.h>
#include <cstdio>
#include <cstring>
#include <dolphin/os.h>

namespace dusk::native {
namespace {
// Written at boot and read by suspended-start worker creation sites. Restored
// only after the managed worker barrier has joined every user of the policy.
bool useSystemCore{};
char selectedRole[8]{};
u32 previousLimit{};
bool changedLimit{};
}

void configureLoaderCore() {
    auto* file = std::fopen("sdmc:/3ds/DuskLight/loader-core.txt", "rb");
    if (!file) return;
    char words[64]{};
    const auto read = std::fread(words, 1, sizeof(words) - 1, file);
    const bool complete = !std::ferror(file) && std::feof(file);
    std::fclose(file);
    unsigned core{}, percent{};
    char tail{};
    const int fields = std::sscanf(words, "%u %u %7s %c", &core, &percent, selectedRole, &tail);
    if (!complete || std::memchr(words, 0, read) || fields < 2 || fields > 3 || core != 1 ||
        percent < 5 || percent > 80 ||
        (fields == 3 && std::strcmp(selectedRole, "dvd") && std::strcmp(selectedRole, "decomp") &&
         std::strcmp(selectedRole, "audio") && std::strcmp(selectedRole, "aram"))) {
        OSReport("Native loader: invalid loader-core.txt (expected 1, percent 5-80, optional dvd/decomp/audio/aram)\n");
        return;
    }
    // libctru documents a single application thread on core 1. Give an
    // explicit audio mixer request precedence over these loading helpers.
    if (auto* audio = std::fopen("sdmc:/3ds/DuskLight/audio-core.txt", "rb")) {
        char choice{};
        const bool mixerAsked = std::fscanf(audio, " %c", &choice) == 1 && choice == '1';
        std::fclose(audio);
        if (mixerAsked) {
            OSReport("Native loader: audio mixer requested core 1, keeping original loader cores\n");
            return;
        }
    }
    const Result got = APT_GetAppCpuTimeLimit(&previousLimit);
    if (R_FAILED(got)) {
        OSReport("Native loader: cannot read APT CPU time limit (%08lx)\n", static_cast<unsigned long>(u32(got)));
        return;
    }
    const u32 limit = previousLimit > percent ? previousLimit : percent;
    const Result set = APT_SetAppCpuTimeLimit(limit);
    if (R_FAILED(set)) {
        OSReport("Native loader: APT CPU time limit %lu refused (%08lx)\n",
            static_cast<unsigned long>(limit), static_cast<unsigned long>(u32(set)));
        return;
    }
    changedLimit = limit != previousLimit;
    useSystemCore = true;
    OSReport("Native loader: requesting core 1 for %s, APT share %lu%% (was %lu%%)\n",
        selectedRole[0] ? selectedRole : "all loaders", static_cast<unsigned long>(limit),
        static_cast<unsigned long>(previousLimit));
}

bool createLoaderThread(const char* role, OSThread* record, void* (*entry)(void*), void* argument,
                        void* stackTop, std::uint32_t size, int priority, std::uint16_t attr, int fallback) {
    if (useSystemCore && (!selectedRole[0] || !std::strcmp(selectedRole, role))) {
        if (createThreadOnCore(record, entry, argument, stackTop, size, priority, attr, 1)) {
            OSReport("Native loader: %s accepted on core 1, priority %d\n", role, priority);
            return true;
        }
        OSReport("Native loader: %s refused on core 1, trying original placement\n", role);
    }
    if (fallback != -2 && createThreadOnCore(record, entry, argument, stackTop, size, priority, attr, fallback)) {
        OSReport("Native loader: %s core %d, priority %d\n", role, fallback, priority);
        return true;
    }
    const bool created = createThreadOnCore(record, entry, argument, stackTop, size, priority, attr, -2);
    OSReport("Native loader: %s %s, priority %d\n", role, created ? "title core" : "thread creation failed", priority);
    return created;
}

void restoreLoaderCore() {
    if (!changedLimit) return;
    const auto limit = previousLimit < 5 ? 5u : previousLimit;
    const Result restored = APT_SetAppCpuTimeLimit(limit);
    OSReport("Native loader: restored APT CPU time limit to %lu%% (result %08lx)\n",
        static_cast<unsigned long>(limit), static_cast<unsigned long>(u32(restored)));
    changedLimit = false;
}
}
