/*
 * mheg5_actions.h — 動作解譯器介面
 */
#ifndef MHEG5_ACTIONS_H
#define MHEG5_ACTIONS_H

#include "mheg5_objects.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 執行動作鏈 (循序)。回傳 1 = 場景已變更 */
int mheg5_run_actions(m5engine_t *eng, m5action_t *act);

/* 執行單一動作 */
int mheg5_run_action(m5engine_t *eng, m5action_t *act);

#ifdef __cplusplus
}
#endif
#endif /* MHEG5_ACTIONS_H */
