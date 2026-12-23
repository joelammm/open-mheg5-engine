/*
 * mheg5_engine.h — 引擎內部結構 (公開 API 見 mheg5.h)
 */
#ifndef MHEG5_ENGINE_H
#define MHEG5_ENGINE_H

#include "mheg5.h"
#include "mheg5_objects.h"
#include "mheg5_events.h"

#ifdef __cplusplus
extern "C" {
#endif

struct m5engine {
    /* host 回呼 */
    m5host_t host;

    /* 座標系 */
    int width, height;

    /* 應用程式 (Application 群組) */
    m5group_t *app;

    /* 目前場景 */
    m5group_t *scene;

    /* 群組快取 (LRU; 僅 Scene; Application 恆留) */
    m5group_t *groups;                 /* 最近載入在前 */

    /* 事件佇列 */
    m5event_t *evq_head, *evq_tail;
    /* v2.9.29：TestVariable 即報即分發（同步 dispatch）嵌套深度 ——
     * listener link 動作再含 TestVariable 時防無限遞迴（上限 8）。 */
    int ev_dispatch_depth;
    /* v2.9.65（audit P1）：動作槽遞迴深度 —— CALL/FORK/
     * CALLACTIONSLOT 目標動作槽再含 CALL 時防無限遞迴（兩條互
     * CALL 之 Link 即 stack overflow）；上限 32，超限 log＋跳過。 */
    int call_depth;
    /* v2.9.65（audit P1）：quitting 活旗標 —— OnCloseDown 內含
     * :Quit 時 mheg5_engine_quit 無限遞迴防禦（進入即鎖、重入
     * 即返）；quit 完成時一併清 transitioning/pending_scene/
     * deferred_key 防死後復活。 */
    int quitting;

    /* 延遲載入 (TransitionTo 進行中) */
    int transitioning;
    char pending_scene[512];
    /* v2.9.22：相對路徑回退鍵 —— TransitionTo 帶相對場景名時，主鍵＝
     * 場景目錄解析（svr/105.m + "sub1.m" → svr/sub1.m），miss 時回退
     * alt＝根路徑（舊行為）。杜絕 VFS 後綴兜底亂撳跨 app 目錄
     * （ch85/sub1.m 混入新聞台路由 —— 用戶實報「識別錯台」成分之一）。 */
    char pending_scene_alt[512];
    /* v2.9.28：第三回退鍵 —— 服務路由上下文生效時：主鍵＝服務 app
     * 目錄、alt＝場景目錄、alt2＝根路徑（三級回退鏈）。 */
    char pending_scene_alt2[512];

    /* v2.9.22：現行服務資訊（:GSI 居民程式資料源 — Java boot 前注入） */
    int svc_sid, svc_onid, svc_tsid, svc_lcn;
    int svc_sid_set;                 /* 1 = 已注入（0 → GSI 容錯略過） */

    /* v2.9.28：服務路由提示（Java 注入，mheg5_set_service_routes）——
     * 共享輪播「app 目錄 ↔ sid」映射（82 TVB Plus→"ch85" 前 SID85
     * TVBAR／83 無綫新聞台→"inews" NEWS BAR）。兩個用途：
     *   ① mheg5_events.c TestEvent 路由 link 競逐仲裁（寬鬆 data=0
     *      條件下揀屬現行服務嘅 link，其餘讓道）；
     *   ② mheg5_engine.c transition_to_ex 裸相對路徑以服務 app 目錄
     *      優先解析（僅 route_ctx_active 期間 —— 即 TestEvent 路由
     *      link 之動作執行中）。 */
#define M5_MAX_ROUTES 8
    int32_t route_sids[M5_MAX_ROUTES];
    char   route_prefix[M5_MAX_ROUTES][24];
    int    route_count;
    int    route_ctx_active;          /* TestEvent link 動作執行期間＝1 */

    /* 繪製清單緩衝 (draw-ops, mheg5_render.c 維護) */
    uint8_t *draw_buf;
    uint32_t draw_len, draw_cap;
    int dirty;

    /* v2.9.67（2026-11-07 578MHz 真流實證）：hub 自動面板跳轉（82 TVBar）
     * —— Java 經 mheg5_set_hub_panel 注入：hub 場景（ch85/sub1_1.m）到場
     * 後 auto_panel_ms 內無鍵消費 → 自動 TransitionTo auto_panel_path
     * （例如 u/100.m 下一個節目 first panel）。黃鍵 82 股票原路唔受
     * 影響：任何鍵消費即刻解除。 */
    int     auto_panel_on;                 /* 注入有否效（0 = 未設） */
    char    auto_panel_scene[256];         /* hub 場景匹配路徑 */
    char    auto_panel_path[256];          /* 跳轉目標 */
    uint32_t auto_panel_ms;                /* 延遲 */
    uint32_t auto_panel_t;                 /* hub 到場計時 (ms 累計) */
    int     auto_panel_fired;              /* 本輪已跳（防重） */
    int     auto_panel_retries;            /* v2.9.67（B1）：auto panel 轉場連續載入失敗計數 —— ≥5 永久放棄本輪 */

    /* v2.9.67：82 黃鍵零消費 fallback —— send_key(102) 在 82 任何面板
     * 零 link 消費 → 引擎自動 TransitionTo 黃鍵原本目標 ch85/s/100.m
     * （實證 u/w/n 面板冇 102 link，而 83 嘅 inews 面板有原生 link 唔用）。 */
    int     yellow_fallback_on;            /* 82 注入 route 時自動開 */
    char    yellow_fallback_path[256];

    /* v2.9.34：全檔讀取 scratch 緩衝（m5_engine_read_full）—— 舊版
     * 預載/SetData(CONTREF) 用固定 2048B 楼緩衝，配 JNI「全讀或敗」
     * 語義 → 165KB/217KB 級輪播股票資料檔一次都讀唔到（rr=-1 →
     * 預載靜靜失敗 → ContentAvailable 永不報 → 成條股票鏈斷頭）。
     * scratch 按需增長（malloc；容量制重用）。 */
    uint8_t *scratch;
    uint32_t scratch_cap;

    /* v2.9.34：內容補載輪詢 —— 場景啟用時輪播檔未齊（miss）之
     * Text/Button，每 24 tick（~0.4 秒 @60fps）重試一次；成功 →
     * ContentAvailable。 Bitmap 有 Java 端每幀重讀重試，Text 舊版
     * 預載一次 miss 即死 —— 輪播後到齊檔都唔會再試（夾具 VFS
     * 齊檔開機 → 測試覆蓋唔到嘅真流差異）。 */
    uint32_t content_poll_tick;

    /* NVM 暫存 (nvm:/ 讀寫狀態) */
    int nvm_enabled;

    /* v2.9.37：LockScreen/UnlockScreen 動作 —— 畫面凍結計數（ISO 13522-5：
     * LockScreen 暫停螢幕更新、UnlockScreen 恢復並重繪）。build_draw_ops
     * 見計數 >0 即返（保留最後一次 draw-ops —— 轉場期間 app 連環改動
     * 內容唔會逐幀閃爍）。計數制：嵌套 Lock/Unlock 對沖。 */
    int screen_locked;

    /* v2.9.37：GetLastAnchorFired 動作 —— 最近一次 AnchorFired(308)
     * 事件之 anchor id（mheg5_raise_event 記錄）。HK 互動 app 用佢做
     * 「上一個入口」追溯（返回導航）。初始 0 = 無 anchor 曾觸發。 */
    int64_t last_anchor_id;

    /* v2.9.38：ListGroup 互動焦點 —— SetInteractionStatus(true) 之
     * 列表捕獲方向鍵/OK（send_key 路由；ISO 13522-5 互動語義：
     * 有焦點列表時 UP/DOWN 移動 selected_idx（連帶捲動）、
     * SELECT 選取並報 ItemSelected）。DEACTIVATE/InteractStatus(false)
     * 釋放；轉場（activate_scene）一律清 —— 舊場景指標失效。 */
    m5object_t *focus_list;

    /* 記憶體統計 */
    uint32_t stat_groups_loaded;

    /* 錯誤 */
    char last_error[256];
    int log_level;                     /* 0=off 1=error 2=info 3=debug */
    m5group_t *ops_logged_scene;       /* v2.9.15: draw-ops 尺寸 log — 每場景一次 */
    /* v2.9.39：send_key 消費旗標 —— mheg5_send_key 進入時清零，
     * process_events 內任何 UserInput(307) link fire 時置 1；返回後
     * Java 層查詢（JNI nativeLastKeyFired）→ 零消費時實施「receiver
     * 層紅鍵語義」fallback（重啟互動服務 → TVBar 重現 —— 真電視
     * 紅鍵=互動入口慣例；TVB 82 台 ch85 app 全場景鏈無紅鍵 link，
     * 真機 v2.9.37 實證 TVBar 期按紅鍵零反應）。 */
    int last_userinput_fired;
    /* v2.9.46：轉場暫存鍵 —— send_key 於 transitioning 窗口收到嘅鍵
     * 唔再棄掉（freemheg 語義），改為單槽暫存：tick 內新場景激活
     * 完成後以 UserInput 交付新場景。背景：Java 補發鍵（82 紅／83 黃
     * 入口）boot 後 600ms 交付，撞上 DSM://a → svr/105.m → banner
     * 轉場鏈即靜默消失 —— 用戶實報 82/83 紅黃鍵「仍然混淆」嘅間歇
     * 性根因（時序競態：鍵落在邊個場景全憑運氣）。真機 STB 引擎
     * 常駐，鍵等新場景接手係等效語義。單槽後鍵覆寫前鍵（連按只取
     * 最新）；0 = 無暫存。 */
    int deferred_key;
    /* v2.9.39：測試專用 —— 下一個 tick 場景 activate 後吞掉全部事件
     * （模擬真機 v2.9.37「首輪 303 丟失」病徵）。 */
    int test_drop_next;

    /* v2.9.51： halt_timers —— 用戶 job ①「CH82 MHEG still have problem」
     * CH82 boot 後自然落喺 ch85/sub1.m（TVBar），但 sub1.m 有 SetTimer
     * 自動 1 秒後 TransitionTo sub2.m → s/100.m（股票場景）—— 用戶要
     * CH82 留喺 TVBar。設 halt_timers=1 後，timer processing 跳過所有
     * TimerFired 事件 → sub1.m 唔會自動 advance；用戶可撳 RED 入 1234
     * 選單（如果場景支援）。僅 CH82 sid 設 true；CH83 保持 false（照舊
     * auto-advance 到 inews/s/100.m 股票）。 */
    int halt_timers;
};

/* 內部: 命令列輸出 */
void m5_log(m5engine_t *eng, int level, const char *fmt, ...);
void m5_set_error(m5engine_t *eng, const char *fmt, ...);

/* 內部: 群組載入 (含快取查找) */
m5group_t *mheg5_engine_load_group(m5engine_t *eng, const char *path);

/* 內部: 場景切換 (TransitionTo)。
 * v2.9.22：relative ≠ 0 → 相對參考：以現場景所屬目錄解析主路徑，
 * 原根路徑入 alt（載入 miss 時回退 —— 相容未知目錄結構）。 */
int mheg5_transition_to(m5engine_t *eng, const char *scene_path);
int mheg5_transition_to_ex(m5engine_t *eng, const char *scene_path,
                            int relative);

/* 內部: 應用離開 (:Quit) */
void mheg5_engine_quit(m5engine_t *eng);

/* 內部（v2.9.34）：全檔讀取 —— host.read_file 直接讀入引擎 scratch
 * 緩衝（按需增長；回傳指標僅喺下次 m5_engine_read_full 前有效）。
 * 回傳 0 成功（*len>0）；-1 失敗/空檔。內部呼叫者：activate_scene
 * 預載、SetData(CONTREF)、內容補載輪詢。 */
int m5_engine_read_full(m5engine_t *eng, const char *path,
                        const uint8_t **data, uint32_t *len);

#ifdef __cplusplus
}
#endif
#endif /* MHEG5_ENGINE_H */
