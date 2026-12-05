#include "JSystem/JSystem.h" // IWYU pragma: keep

#include "JSystem/JKernel/JKRFileLoader.h"

#define MSL_USE_INLINES 1  // needed to inline tolower call. not inlined elsewhere in the repo

#include <cctype>
#include <cstring>
#include <string>
#include "JSystem/JKernel/JKRHeap.h"
#include <dolphin/os.h>
#include "helpers/string.hpp"
#include "global.h"

DUSK_GAME_DATA JKRFileLoader* JKRFileLoader::sCurrentVolume;
DUSK_GAME_DATA JSUList<JKRFileLoader> JKRFileLoader::sVolumeList;
#if defined(DUSK_TARGET_3DS)
DUSK_GAME_DATA u32 JKRFileLoader::sVolumeListChanges;
namespace {
// Initialised by a static initialiser, before main and before any thread.
OSMutex sVolumeListMutex;
[[maybe_unused]] const bool sVolumeListMutexReady = (OSInitMutex(&sVolumeListMutex), true);
}
void JKRFileLoader::lockVolumeList() { OSLockMutex(&sVolumeListMutex); }
void JKRFileLoader::unlockVolumeList() { OSUnlockMutex(&sVolumeListMutex); }
int JKRFileLoader::snapshotVolumeList(JKRFileLoader** out, int capacity) {
    int count = 0;
    {
    JKR_VOLUME_LIST_GUARD();
    for (JSUListIterator<JKRFileLoader> iterator = sVolumeList.getFirst(); iterator != sVolumeList.getEnd(); ++iterator) {
        if (count < capacity) {
            out[count] = iterator.getObject();
        }
        count++;
    }
    }
    if (count > capacity) {
        OSPanic(__FILE__, __LINE__, "JKR volume list: %d mounted volumes, more than the %d a lookup copies", count, capacity);
    }
    return count;
}
#endif

JKRFileLoader::JKRFileLoader(void)
    : mFileLoaderLink(this), mVolumeName(NULL), mVolumeType(0), mMountCount(0) {}

JKRFileLoader::~JKRFileLoader() {
    if (sCurrentVolume == this) {
        sCurrentVolume = NULL;
    }
}

void JKRFileLoader::unmount(void) {
    if (mMountCount != 0) {
        if (--mMountCount == 0) {
            JKR_DELETE(this);
        }
    }
}

void* JKRFileLoader::getGlbResource(const char* name) {
    JKRFileLoader* fileLoader = findVolume(&name);
    void* resource;
    if (fileLoader == NULL) {
        return NULL;
    } else {
        resource = fileLoader->getResource(name);
        return resource;
    }
}

void* JKRFileLoader::getGlbResource(const char* name, JKRFileLoader* fileLoader) {
    void* resource = NULL;
    if (fileLoader) {
        resource = fileLoader->getResource(0, name);
    } else {
#if defined(DUSK_TARGET_3DS)
        // I-THR-23: the loaders are called with the list lock released (see lockVolumeList).
        JKRFileLoader* loaders[kVolumeSnapshotCapacity];
        const int count = snapshotVolumeList(loaders, kVolumeSnapshotCapacity);
        for (int i = 0; i < count && !resource; i++) {
            resource = loaders[i]->getResource(0, name);
        }
#else
        for (JSUListIterator<JKRFileLoader> iterator = sVolumeList.getFirst(); iterator != sVolumeList.getEnd(); ++iterator) {
            resource = iterator->getResource(0, name);
            if (resource)
                break;
        }
#endif
    }
    return resource;
}

bool JKRFileLoader::removeResource(void* resource, JKRFileLoader* fileLoader) {
    if (fileLoader) {
        return fileLoader->removeResource(resource);
    }

#if defined(DUSK_TARGET_3DS)
    // I-THR-23: the loaders are called with the list lock released (see lockVolumeList).
    JKRFileLoader* loaders[kVolumeSnapshotCapacity];
    const int count = snapshotVolumeList(loaders, kVolumeSnapshotCapacity);
    for (int i = 0; i < count; i++) {
        if (loaders[i]->removeResource(resource)) {
            return true;
        }
    }
#else
    for (JSUListIterator<JKRFileLoader> iterator = sVolumeList.getFirst(); iterator != sVolumeList.getEnd(); ++iterator) {
        if (iterator->removeResource(resource)) {
            return true;
        }
    }
#endif

    return false;
}

bool JKRFileLoader::detachResource(void* resource, JKRFileLoader* fileLoader) {
    if (fileLoader) {
        return fileLoader->detachResource(resource);
    }

#if defined(DUSK_TARGET_3DS)
    // I-THR-23: the loaders are called with the list lock released (see lockVolumeList).
    JKRFileLoader* loaders[kVolumeSnapshotCapacity];
    const int count = snapshotVolumeList(loaders, kVolumeSnapshotCapacity);
    for (int i = 0; i < count; i++) {
        if (loaders[i]->detachResource(resource)) {
            return true;
        }
    }
#else
    for (JSUListIterator<JKRFileLoader> iterator = sVolumeList.getFirst(); iterator != sVolumeList.getEnd(); ++iterator) {
        if (iterator->detachResource(resource)) {
            return true;
        }
    }
#endif

    return false;
}

JKRFileLoader* JKRFileLoader::findVolume(const char** volumeName) {
    if (*volumeName[0] != '/') {
        return sCurrentVolume;
    }

    char volumeNameBuffer[0x101];
    *volumeName = fetchVolumeName(volumeNameBuffer, ARRAY_SIZEU(volumeNameBuffer), *volumeName);

    JKR_VOLUME_LIST_GUARD();
    for (JSUListIterator<JKRFileLoader> iterator = sVolumeList.getFirst(); iterator != sVolumeList.getEnd(); ++iterator) {
        if (strcmp(volumeNameBuffer, iterator->mVolumeName) == 0) {
            return iterator.getObject();
        }
    }

    return NULL;
}

const char* JKRFileLoader::fetchVolumeName(char* buffer, s32 bufferSize, const char* path) {
    static char rootPath[2] = "/";

    if (strcmp(path, "/") == 0) {
        SAFE_STRCPY_BOUNDED(buffer, bufferSize, rootPath);
        return rootPath;
    }

    path++;
    while (*path != 0 && *path != '/') {
        if (1 < bufferSize) {
            *buffer = tolower(*path);
            buffer++;
            bufferSize--;
        }
        path++;
    }

    *buffer = '\0';
    if (*path == '\0') {
        path = rootPath;
    }

    return path;
}
