#include "JSystem/JSystem.h" // IWYU pragma: keep

#include "JSystem/JKernel/JKRAramPiece.h"
#include "JSystem/JKernel/JKRAram.h"
#include "JSystem/JKernel/JKRDecomp.h"
#include "JSystem/JUtility/JUTException.h"
#include <os.h>
#if defined(DUSK_TARGET_3DS)
#include "../../../../platforms/3ds/runtime/aram_scratch.hpp"
#endif

JKRAMCommand* JKRAramPiece::prepareCommand(int direction, uintptr_t src, uintptr_t dst, u32 length,
                                           JKRAramBlock* block,
                                           JKRAMCommand::AsyncCallback callback) {
    JKRAMCommand* command = JKR_NEW_ARGS (JKRGetSystemHeap(), -4) JKRAMCommand;
    command->mTransferDirection = direction;
    command->mSrc = src;
    command->mDst = dst;
    command->mAramBlock = block;
    command->mDataLength = length;
    command->mCallback = callback;
    return command;
}

void JKRAramPiece::sendCommand(JKRAMCommand* command) {
    startDMA(command);
}

DUSK_GAME_DATA JSUList<JKRAMCommand> JKRAramPiece::sAramPieceCommandList;

DUSK_GAME_DATA OSMutex JKRAramPiece::mMutex;

#if DEBUG && TARGET_PC
DUSK_GAME_DATA volatile u8 forceRead;
#endif

JKRAMCommand* JKRAramPiece::orderAsync(int direction, uintptr_t source, uintptr_t destination, u32 length,
                                       JKRAramBlock* block, JKRAMCommand::AsyncCallback callback) {
    lock();
#if !TARGET_PC
    if ((source & 0x1f) != 0 || (destination & 0x1f) != 0) {
        OSReport("direction = %x\n", direction);
        OSReport("source = %x\n", source);
        OSReport("destination = %x\n", destination);
        OSReport("length = %x\n", length);
        JUTException::panic(__FILE__, 108, "illegal address. abort.");
    }
#endif

    JKRAramCommand* message = JKR_NEW_ARGS (JKRGetSystemHeap(), -4) JKRAramCommand;
    JKRAMCommand* command =
        JKRAramPiece::prepareCommand(direction, source, destination, length, block, callback);
    message->setting(JKRAramCommand::ownedTransfer, command);

#if DEBUG && TARGET_PC
    if (direction == ARAM_DIR_MRAM_TO_ARAM) {
        forceRead = *reinterpret_cast<u8*>(source);
    }
#endif

#if defined(DUSK_TARGET_3DS)
    dusk::native::aram_scratch::pendingTransfers.fetch_add(1, std::memory_order_relaxed);
    if (!OSSendMessage(&JKRAram::sMessageQueue, message, OS_MESSAGE_BLOCK)) {
        dusk::native::aram_scratch::pendingTransfers.fetch_sub(1, std::memory_order_release);
        JKR_DELETE(message);
        JKR_DELETE(command);
        unlock();
        return NULL;
    }
#else
    OSSendMessage(&JKRAram::sMessageQueue, message, OS_MESSAGE_BLOCK);
#endif
    if (command->mCallback != NULL) {
        sAramPieceCommandList.append(&command->mPieceLink);
    }

    unlock();
    return command;
}

BOOL JKRAramPiece::sync(JKRAMCommand* command, int is_non_blocking) {
    OSMessage message;

    lock();
    if (is_non_blocking == 0) {
        OSReceiveMessage(&command->mMessageQueue, &message, OS_MESSAGE_BLOCK);
        sAramPieceCommandList.remove(&command->mPieceLink);
        unlock();
        return TRUE;
    }

    if (!OSReceiveMessage(&command->mMessageQueue, &message, OS_MESSAGE_NOBLOCK)) {
        unlock();
        return FALSE;
    }

    sAramPieceCommandList.remove(&command->mPieceLink);
    unlock();
    return TRUE;
}

BOOL JKRAramPiece::orderSync(int direction, uintptr_t source, uintptr_t destination, u32 length,
                             JKRAramBlock* block) {
    lock();

#if defined(DUSK_TARGET_3DS)
    if (dusk::native::aram_scratch::enabled.load(std::memory_order_relaxed)) {
        JKRAMCommand command;
        command.mTransferDirection = direction;
        command.mSrc = source;
        command.mDst = destination;
        command.mAramBlock = block;
        command.mDataLength = length;
        using namespace dusk::native;
        if (aram_scratch::pendingTransfers.load(std::memory_order_acquire) == 0) {
            // ARQ on the 3DS performs the copy before returning. The mutex
            // still excludes new queue submissions until it completes.
            startDMA(&command);
            aram_scratch::directTransfers.fetch_add(1, std::memory_order_relaxed);
            unlock();
            return TRUE;
        }
        JKRAramCommand message;
        message.setting(JKRAramCommand::borrowedTransfer, &command);
        // Keep FIFO ordering with older asynchronous transfers. The caller
        // retains both records until the original DMA callback signals it.
        OSMessage completion;
        aram_scratch::pendingTransfers.fetch_add(1, std::memory_order_relaxed);
        if (!OSSendMessage(&JKRAram::sMessageQueue, &message, OS_MESSAGE_BLOCK)) {
            aram_scratch::pendingTransfers.fetch_sub(1, std::memory_order_release);
            unlock();
            return FALSE;
        }
        const BOOL done = OSReceiveMessage(&command.mMessageQueue, &completion, OS_MESSAGE_BLOCK);
        if (done)
            dusk::native::aram_scratch::stackTransfers.fetch_add(1, std::memory_order_relaxed);
        unlock();
        return done;
    }
#endif
    JKRAMCommand* command =
        JKRAramPiece::orderAsync(direction, source, destination, length, block, NULL);
#if defined(DUSK_TARGET_3DS)
    if (!command) {
        unlock();
        return FALSE;
    }
#endif
    BOOL result = JKRAramPiece::sync(command, 0);
#if defined(DUSK_TARGET_3DS)
    dusk::native::aram_scratch::release = dusk::native::aram_scratch::Release::synchronousCommand;
#endif
    JKR_DELETE(command);
#if defined(DUSK_TARGET_3DS)
    dusk::native::aram_scratch::release = dusk::native::aram_scratch::Release::other;
#endif

    unlock();
    return result;
}

void JKRAramPiece::startDMA(JKRAMCommand* command) {
    if (command->mTransferDirection == 1) {
        DCInvalidateRange((void*)command->mDst, command->mDataLength);
    } else {
        DCStoreRange((void*)command->mSrc, command->mDataLength);
    }

    ARQPostRequest(&command->mRequest, 0, command->mTransferDirection, 0, command->mSrc,
                   command->mDst, command->mDataLength, JKRAramPiece::doneDMA);
}

void JKRAramPiece::doneDMA(uintptr_t requestAddress) {
    JKRAMCommand* command = (JKRAMCommand*)requestAddress;

    if (command->mTransferDirection == 1) {
        DCInvalidateRange((void*)command->mDst, command->mDataLength);
    }

    if (command->field_0x60 != 0) {
        if (command->field_0x60 == 2) {
            JKRDecompress_SendCommand(command->mDecompCommand);
        }
        return;
    }

    if (command->mCallback) {
        (*command->mCallback)(requestAddress);
    } else if (command->field_0x5C) {
        OSSendMessage(command->field_0x5C, command, OS_MESSAGE_NOBLOCK);
    } else {
        OSSendMessage(&command->mMessageQueue, command, OS_MESSAGE_NOBLOCK);
    }
}

JKRAMCommand::JKRAMCommand() : mPieceLink(this), field_0x30(this) {
    OSInitMessageQueue(&mMessageQueue, &mMessage, 1);
    mCallback = NULL;
    field_0x5C = NULL;
    field_0x60 = 0;
    field_0x8C = NULL;
    field_0x90 = NULL;
    field_0x94 = NULL;
}

JKRAMCommand::~JKRAMCommand() {
    if (field_0x8C)
        JKR_DELETE(field_0x8C);
    if (field_0x90)
        JKR_DELETE(field_0x90);

    if (field_0x94)
        JKRFree(field_0x94);
}
