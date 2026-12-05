#ifndef JKRFILELOADER_H
#define JKRFILELOADER_H

#include "JSystem/JKernel/JKRDisposer.h"

class JKRFileFinder;

/**
 * @ingroup jsystem-jkernel
 * 
 */
class JKRFileLoader : public JKRDisposer {
public:
    JKRFileLoader(void);
    virtual ~JKRFileLoader();

    bool isMounted() { return this->mIsMounted; }
    u32 getVolumeType() { return this->mVolumeType; }

public:
    /* vt[03] */ virtual void unmount(void);
    /* vt[04] */ virtual bool becomeCurrent(const char*) = 0;
    /* vt[05] */ virtual void* getResource(const char*) = 0;
    /* vt[06] */ virtual void* getResource(u32, const char*) = 0;
    /* vt[07] */ virtual u32 readResource(void*, u32, const char*) = 0;
    /* vt[08] */ virtual u32 readResource(void*, u32, u32, const char*) = 0;
    /* vt[09] */ virtual void removeResourceAll(void) = 0;
    /* vt[10] */ virtual bool removeResource(void*) = 0;
    /* vt[11] */ virtual bool detachResource(void*) = 0;
    /* vt[12] */ virtual u32 getResSize(const void*) const = 0;
    /* vt[13] */ virtual u32 countFile(const char*) const = 0;
    /* vt[14] */ virtual JKRFileFinder* getFirstFile(const char*) const = 0;

protected:
    /* 0x00 */  // vtable
    /* 0x04 */  // JKRDisposer
    /* 0x18 */ JSULink<JKRFileLoader> mFileLoaderLink;
    /* 0x28 */ const char* mVolumeName;
    /* 0x2C */ u32 mVolumeType;
    /* 0x30 */ bool mIsMounted;
    /* 0x31 */ u8 field_0x31[3];
    /* 0x34 */ u32 mMountCount;

public:
    static void* getGlbResource(const char*);
    static void* getGlbResource(const char*, JKRFileLoader*);
    static bool removeResource(void*, JKRFileLoader*);
    static bool detachResource(void*, JKRFileLoader*);
    static JKRFileLoader* findVolume(const char**);
    static const char* fetchVolumeName(char*, s32, const char*);

    static JKRFileLoader* getCurrentVolume() { return sCurrentVolume; }
    static void setCurrentVolume(JKRFileLoader* fileLoader) { sCurrentVolume = fileLoader; }
    static JSUList<JKRFileLoader>& getVolumeList() { return sVolumeList; }

    static DUSK_GAME_DATA JKRFileLoader* sCurrentVolume;
    static DUSK_GAME_DATA JSUList<JKRFileLoader> sVolumeList;
#if defined(DUSK_TARGET_3DS)
    // Native New 3DS: one more after every change of sVolumeList (each mount
    // and unmount, JKR_NOTE_VOLUME_LIST_CHANGE at every prepend and remove),
    // so a cache of global name lookups (d_timer.cpp digit images) also sees
    // an archive unmounted and another mounted at the same address, which
    // leaves the list's head and length as they were (I-LOGIC-24).
    static DUSK_GAME_DATA u32 sVolumeListChanges;
    // Native New 3DS (I-THR-23): sVolumeList is changed by every mount and
    // unmount and walked by every global lookup, from more than one thread at
    // a time on this port (the game thread, JASTaskThread running
    // mDoDvdThd_mountArchive_c, the DVD thread on core 2). The GameCube ran
    // them on one core where a list operation was never cut in two. Every
    // change and every walk holds this recursive lock (JKR_VOLUME_LIST_GUARD).
    // It is a leaf lock: nothing is called while it is held but the list's
    // own operations and plain comparisons. A walk that calls into the loaders
    // (getResource, removeResource, detachResource) works on a copy made under
    // the lock (snapshotVolumeList) with the lock released, because loaders
    // take heap locks and a heap destroys its loaders (removing them from the
    // list) with its own lock held (JKRExpHeap::do_freeAll -> callAllDisposer):
    // holding this lock across a loader call deadlocked the console (case 93).
    static void lockVolumeList();
    static void unlockVolumeList();
    // Copies the loaders of sVolumeList, in list order, under the lock and
    // returns how many; more than `capacity` mounted volumes is an OSPanic
    // (the game mounts a few dozen).
    static int snapshotVolumeList(JKRFileLoader** out, int capacity);
    static constexpr int kVolumeSnapshotCapacity = 256;
#endif
};

#if defined(DUSK_TARGET_3DS)
struct JKRVolumeListGuard {
    JKRVolumeListGuard() { JKRFileLoader::lockVolumeList(); }
    ~JKRVolumeListGuard() { JKRFileLoader::unlockVolumeList(); }
    JKRVolumeListGuard(const JKRVolumeListGuard&) = delete;
    JKRVolumeListGuard& operator=(const JKRVolumeListGuard&) = delete;
};
#define JKR_VOLUME_LIST_GUARD() JKRVolumeListGuard duskVolumeListGuard
#else
#define JKR_VOLUME_LIST_GUARD() ((void)0)
#endif

#if defined(DUSK_TARGET_3DS)
#define JKR_NOTE_VOLUME_LIST_CHANGE() (JKRFileLoader::sVolumeListChanges++)
#else
#define JKR_NOTE_VOLUME_LIST_CHANGE() ((void)0)
#endif

inline bool JKRDetachResource(void* resource, JKRFileLoader* fileLoader) {
    return JKRFileLoader::detachResource(resource, fileLoader);
}

inline void* JKRGetNameResource(const char* name, JKRFileLoader* loader) {
    return JKRFileLoader::getGlbResource(name, loader);
}

inline void* JKRGetResource(const char* name) {
    return JKRFileLoader::getGlbResource(name);
}

#endif /* JKRFILELOADER_H */
