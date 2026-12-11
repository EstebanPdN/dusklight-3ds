/**
 * f_pc_deletor.cpp
 * Framework - Process Deletor
 */

#include "f_pc/f_pc_deletor.h"
#include "SSystem/SComponent/c_list_iter.h"
#include "f_pc/f_pc_creator.h"
#include "f_pc/f_pc_executor.h"
#include "f_pc/f_pc_load.h"
#include "f_pc/f_pc_node.h"
#include "f_pc/f_pc_debug_sv.h"
#include "JSystem/JUtility/JUTAssert.h"
#if defined(DUSK_TARGET_3DS)
#include "f_pc/f_pc_name.h"
#include "os_report.h"
#include "../../platforms/3ds/runtime/gx_heap_overlap.hpp"
#include "../../platforms/3ds/runtime/perf_features.hpp"
#endif

BOOL fpcDt_IsComplete() {
    return fpcDtTg_IsEmpty();
}

int fpcDt_deleteMethod(base_process_class* i_proc) {
    fpc_ProcID id = i_proc->id;
    layer_class* layer = i_proc->delete_tag.layer;
    s16 profname = i_proc->profname;

    fpcLy_SetCurrentLayer(layer);
    fpcLnTg_QueueTo(&i_proc->line_tag_);

    if (fpcBs_Delete(i_proc) == 1) {
        fpcLy_DeletedMesg(layer);
        fpcLd_Free(profname);
        return 1;
    }

    return 0;
}

void fpcDt_Handler() {
#if DEBUG
    if (g_fpcDbSv_service[6] != NULL) {
        g_fpcDbSv_service[6](&g_fpcDtTg_Queue.mSize);
    }
#endif
    cLsIt_Method(&g_fpcDtTg_Queue, (cNdIt_MethodFunc)fpcDtTg_Do, (void*)fpcDt_deleteMethod);
}

#if defined(DUSK_TARGET_3DS)
namespace {
// Delete tags normally count down from one to zero. A due mark already left
// the executable and drawable process lists; the negative timer delays its
// destructor until GX stops reading its private J3D model and solid heap.
constexpr s16 gxRetiredMark=-1;
bool hasRetiredMarks{};
unsigned collectedMarks{};
delete_tag_class& deleteTag(node_class* node){
    return *reinterpret_cast<delete_tag_class*>(node);
}
bool isMark(const delete_tag_class& tag){
    return static_cast<const base_process_class*>(tag.base.mpTagData)->profname==fpcNm_WMARK_e;
}
}

void fpcDt_HandleWithNativeGx(){
    using namespace dusk::native;
    if(g_fpcDtTg_Queue.mSize&&features::on(features::More::markRetire)&&gxGameThreadOverlap()){
        auto* node=g_fpcDtTg_Queue.mpHead;
        while(node&&isMark(deleteTag(node)))node=node->mpNextNode;
        if(!node){
            for(auto* mark=g_fpcDtTg_Queue.mpHead;mark;mark=mark->mpNextNode){
                auto& timer=deleteTag(mark).timer;
                if(timer>0) --timer;
                else {timer=gxRetiredMark;hasRetiredMarks=true;}
            }
            return;
        }
    }
    if(g_fpcDtTg_Queue.mSize)dusk::native::syncGxOverlap(2);
    fpcDt_Handler();
}

void fpcDt_CollectMarksAfterGpu(){
    if(!hasRetiredMarks)return;
    hasRetiredMarks=false;
    auto* savedLayer=fpcLy_CurrentLayer();
    cLsIt_Method(&g_fpcDtTg_Queue, +[](node_class* node,void*){
        auto& tag=deleteTag(node);
        if(tag.timer==gxRetiredMark&&isMark(tag)){
            tag.timer=0;
            if(fpcDtTg_Do(&tag,+[](void* process){return fpcDt_deleteMethod(static_cast<base_process_class*>(process));})){
                if(++collectedMarks==1||(collectedMarks%16)==0)
                    OSReport("Native GX retired ground marks: %u\n",collectedMarks);
            }
        }
        return 1;
    },nullptr);
    fpcLy_SetCurrentLayer(savedLayer);
}
#endif

int fpcDt_ToQueue(base_process_class* i_proc) {
    if (i_proc->unk_0xA != 1 && fpcBs_IsDelete(i_proc) == 1) {
        if (fpcPi_IsInQueue(&i_proc->priority) == 1) {
            fpcPi_Delete(&i_proc->priority);
        }

        i_proc->delete_tag.layer = i_proc->layer_tag.layer;
        fpcDtTg_ToDeleteQ(&i_proc->delete_tag);
        fpcLy_DeletingMesg(i_proc->layer_tag.layer);
#if DEBUG
        i_proc->delete_tag.unk_0x1c = 60;
#endif
        return 1;
    }

    return 0;
}

int fpcDt_ToDeleteQ(base_process_class* i_proc) {
    if (i_proc->unk_0xA == 1) {
        return 0;
    }

    if (cTg_IsUse(&i_proc->delete_tag.base)) {
        return 1;
    }

    if (fpcBs_Is_JustOfType(g_fpcNd_type, i_proc->subtype)) {
        if (fpcNd_IsDeleteTiming((process_node_class*)i_proc) == 0) {
            return 0;
        }

        layer_class* layer = &((process_node_class*)i_proc)->layer;
        
        if (fpcLy_Cancel(layer) == 0) {
            JUT_ASSERT(196, FALSE);
        }

        if (fpcLyIt_OnlyHereLY(layer, (fpcLyIt_OnlyHereFunc)fpcDt_ToDeleteQ, NULL) == 0)
        {
            return 0;
        }
    }

    if (fpcDt_ToQueue(i_proc) == 1) {
        if (fpcEx_IsExist(i_proc->id) == 1) {
            if (fpcEx_ExecuteQTo(i_proc) == 0) {
                return 0;
            }
        } else {
            if (fpcCt_Abort(i_proc) == 0) {
                return 0;
            }
        }

        i_proc->state.init_state = 3;
        return 1;
    }

    return 0;
}

int fpcDt_Delete(void* i_proc) {
    if (i_proc != NULL) {
#if DEBUG
        if (!fpcBs_Is_JustOfType(g_fpcBs_type, ((base_process_class*)i_proc)->type)) {
            if (g_fpcDbSv_service[12] != NULL) {
                g_fpcDbSv_service[12](i_proc);
            }

            return 0;
        }
#endif
        if (fpcCt_IsDoing((base_process_class*)i_proc) == TRUE)
            return 0;

        if (((base_process_class*)i_proc)->state.init_state == 3)
            return 0;

        int ret = fpcDt_ToDeleteQ((base_process_class*)i_proc);
#if DEBUG
        if (ret == 0) {
            if (g_fpcDbSv_service[5] != NULL) {
                g_fpcDbSv_service[5](i_proc);
            }
        }
#endif
        return ret;
    }

    return 1;
}
