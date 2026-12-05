#ifndef JKRDVDFILE_H
#define JKRDVDFILE_H

#include "JSystem/JKernel/JKRFile.h"
#include <dvd.h>
#include <os.h>
#include <os.h>

struct OSThread;

class JKRADCommand;
class JKRAramBlock;
class JSUFileInputStream;

/**
 * @ingroup jsystem-jkernel
 * 
 */
class JKRDvdFile : public JKRFile {
public:
    JKRDvdFile();
    JKRDvdFile(const char*);
    JKRDvdFile(s32);
    virtual ~JKRDvdFile();

    void initiate(void);
    s32 sync(void);

    u32 getFileID() const { return mFileInfo.startAddr; }
    DVDFileInfo* getFileInfo() { return &mFileInfo; }
    int getStatus() const { return DVDGetCommandBlockStatus(&mFileInfo.cb); }

public:
    /* vt[03] */ virtual bool open(const char*);               /* override */
    /* vt[04] */ virtual void close(void);                     /* override */
    /* vt[05] */ virtual s32 readData(void*, s32, s32);        /* override */
    /* vt[06] */ virtual s32 writeData(const void*, s32, s32); /* override */
    /* vt[07] */ virtual s32 getFileSize(void) const;          /* override */
    /* vt[08] */ virtual bool open(s32);

// private:
    /* 0x00 */  // vtable
    /* 0x04 */  // JKRFile
    /* 0x1C */ OSMutex mMutex1;
    /* 0x34 */ OSMutex mMutex2;
    /* 0x4C */ JKRAramBlock* mBlock;
    /* 0x50 */ OSThread* field_0x50;
    /* 0x54 */ JSUFileInputStream* mFileStream;
    /* 0x58 */ u32 field_0x58;
    /* 0x5C */ DVDFileInfo mFileInfo;
    /* 0x98 */ JKRDvdFile* mDvdFile;
    /* 0x9C */ OSMessageQueue mMessageQueue1;
    /* 0xBC */ OSMessage mMessage1;
    /* 0xC0 */ OSMessageQueue mMessageQueue2;
    /* 0xE0 */ OSMessage mMessage2;
    /* 0xE4 */ JSULink<JKRDvdFile> mDvdLink;
    /* 0xF4 */ OSThread* mOSThread;

public:
    static void doneProcess(s32, DVDFileInfo*);

    static JSUList<JKRDvdFile>& getDvdList() { return sDvdList; }

#if defined(DUSK_TARGET_3DS)
    // Native New 3DS (I-THR-23): files are opened and closed by the game
    // thread, JASTaskThread (archive mounts) and the DVD thread on core 2 at
    // the same time; an unguarded append or remove broke sDvdList (console
    // data abort in JSUPtrList::remove, Faron Woods, 2026-12-04). A leaf
    // lock: nothing else is taken while it is held.
    static void lockDvdList();
    static void unlockDvdList();
#endif

private:
    static DUSK_GAME_DATA JSUList<JKRDvdFile> sDvdList;
};

#endif /* JKRDVDFILE_H */
