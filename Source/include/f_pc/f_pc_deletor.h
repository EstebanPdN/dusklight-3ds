
#ifndef F_PC_DELETOR_H_
#define F_PC_DELETOR_H_

#include <types.h>

typedef struct base_process_class base_process_class;

BOOL fpcDt_IsComplete();
int fpcDt_deleteMethod(base_process_class* i_proc);
int fpcDt_ToDeleteQ(base_process_class* i_proc);
int fpcDt_ToQueue(base_process_class* i_proc);
void fpcDt_Handler();
#if defined(DUSK_TARGET_3DS)
void fpcDt_HandleWithNativeGx();
void fpcDt_CollectMarksAfterGpu();
#endif
int fpcDt_Delete(void* i_proc);

#endif
