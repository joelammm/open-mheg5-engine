/*
 * mheg5_events.h — 事件系統與 Link 匹配
 * 對應 ISO 13522-5 事件 事件迴圈
 */
#ifndef MHEG5_EVENTS_H
#define MHEG5_EVENTS_H

#include "mheg5_objects.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 引擎事件佇列節點 */
typedef struct m5event {
    struct m5event *next;
    m5object_t *source;               /* NULL = 引擎/應用層級 */
    /* v2.9.65：群組源標記 —— mheg5_raise_group_event 填 1。舊版
     * 群組級源（is-running/UserInput/TimerFired）一律 (m5object_t*)
     * m5group_t cast，消費端（轉場清隊列等）直讀 object 欄位 =
     * 佈局錯配 type-pun（未定義行為）。有此標記後，群組源改比對
     * 指針、物件源才可安全讀 owner。 */
    int src_is_group;
    int event_type;                   /* enum mheg5_event_type */
    int64_t data_int;
    uint8_t data_octets[16]; uint32_t data_oct_len;
} m5event_t;

/* 送事件入佇列 (立即處理佇列於 tick/動作迴圈中) */
void mheg5_raise_event(m5engine_t *eng, m5object_t *src, int event_type,
                       int64_t data_int);

/* v2.9.65：群組級事件源封裝 —— 場景/應用群組作事件源時一律經此：
 * m5group_t * 以 (m5object_t*) cast 為源並標記 src_is_group，
 * 消費端毋需對群組指標直讀 m5object_t 欄位（type-pun 消滅）。 */
void mheg5_raise_group_event(m5engine_t *eng, m5group_t *g, int event_type,
                             int64_t data_int);

/* v2.9.20：變數值變更通知 —— 對變數物件 raise TestEvent(324)。
 * ISO 13522-5 / ETSI TS 101 812 事件模型：變數（Bool/Int/Oct）值被
 * SetVariable／算術動作／TestVariable 改寫 → 以該變數為源產生
 * TestEvent → 監看該變數的 Link（條件 evt=324 src=變數編號）覸發。
 * 真流實證（2026-09-20 22:17 log，svr/105.m）：場景 link 601 以
 * 7 組 Call+SetVariable 驅動、links 682/683/685 以 TestEvent
 * （src=1882/1883/1885）→ TransitionTo 推進 —— 舊版 SetVariable
 * 悄悄寫入不報事件 → 反應鏈全斷 → 場景卡死空白（Job 0 根因）。 */
void mheg5_var_changed(m5engine_t *eng, m5object_t *var);

/* 處理事件佇列: Link 匹配 → 觸發動作。回傳 1 = 有場景變更 */
int mheg5_process_events(m5engine_t *eng);

/* 啟用/停用群組內所有 Link (InitiallyActive) */
void mheg5_links_activate(m5engine_t *eng, m5group_t *g);
void mheg5_links_deactivate(m5engine_t *eng, m5group_t *g);

#ifdef __cplusplus
}
#endif
#endif /* MHEG5_EVENTS_H */
