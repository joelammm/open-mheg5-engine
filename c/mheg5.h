/*
 * mheg5.h — MHEG-5 引擎公開 API 與基礎型別
 * ==========================================
 * 架構映射（ISO/IEC 13522-5 / UK D-Book / Hong Kong OFCA MHEG-5 Profile Clean-Room Engine）:
 *
 *   MHEG-5 標準模組                本引擎對應
 *   ─────────────────────────      ─────────────────────────
 *   itkporting (OS/執行緒/計時)  →  mheg5_engine (事件迴圈/tick)
 *   fpa1_* / ASN.1 解碼器       →  mheg5_asn1 + mheg5_objects
 *   MHG 物件模型/方法分派表      →  mheg5_objects (Ingredient ops)
 *   動作處理器 (ActionClass)     →  mheg5_actions
 *   Link/事件系統 (sendEvent)    →  mheg5_events
 *   dfsa/mhegfs 虛擬檔案系統     →  mheg5_vfs (DSM:// nvm:/ ram:/)
 *   MHEG-NVM                     →  mheg5_nvm (host 回呼)
 *   gstb 繪圖/字型/輸入          →  mheg5_render (draw-ops 清單) + JNI host
 */
#ifndef MHEG5_H
#define MHEG5_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- 狀態碼 ---------- */
#define MHEG5_OK            0
#define MHEG5_ERR_PARAM    -1
#define MHEG5_ERR_MEMORY   -2
#define MHEG5_ERR_DECODE   -3
#define MHEG5_ERR_VFS      -4
#define MHEG5_ERR_STATE    -5
#define MHEG5_ERR_NOT_IMPL -6

/* ---------- 幾何/色彩 ---------- */
typedef int32_t m5pos_t;                 /* MHEG 座標 (通常 720x576/576i 空間) */

typedef struct m5rect {
    m5pos_t x, y, w, h;
} m5rect_t;

typedef union m5colour {
    uint32_t argb;                       /* 0xAARRGGBB */
    struct { uint8_t b, g, r, a; } ch;
} m5colour_t;

/* 顏色: Integer = palette index (間接), OctetString = 直接色
 * 本引擎統一轉為 ARGB。 直接色編碼 (MHEG-5): 3 bytes R,G,B 或 4 bytes RGBA */
typedef struct m5color_val {
    int      is_index;                   /* 1=palette index, 0=direct */
    int32_t  index;
    m5colour_t direct;
    uint8_t  alpha;                      /* 0=不透明(滿), 255=全透明 */
} m5color_val_t;

/* ---------- 物件參考 ---------- */
typedef struct m5objref {
    uint8_t  group_id[24];               /* v2.9.22: DSM-CC GroupID 24B（舊 12B 截斷 "/inews/sub1.m" 13B 形式長路徑 → TransitionTo 撳錯檔） */
    uint8_t  group_len;
    int32_t  obj_num;                    /* 0=群組本身, >0=成分 */
} m5objref_t;

/* 內部參考: 只有 obj_num (同群組內) */
typedef struct m5internal_ref {
    int32_t obj_num;
} m5internal_ref_t;

/* ---------- 內容參考 ---------- */
typedef struct m5content_ref {
    char     path[512];                  /* "DSM://..." / "ram:..." / "nvm:..." / "http..." */
    uint32_t len;
} m5content_ref_t;

/* ---------- 前置宣告（typedef 唯一來源；結構定義見各模組標頭，定義處不再 typedef —— v2.9.12 起 C99 純淨） ---------- */
typedef struct m5engine   m5engine_t;
typedef struct m5group    m5group_t;
typedef struct m5scene    m5scene_t;
typedef struct m5object   m5object_t;
typedef struct m5action   m5action_t;
typedef struct m5asn1node m5asn1node_t;

/* ---------- host 回呼 (由 JNI/Android 端實作) ----------
 * 對應 iTK 的 itkporting_* 介面層 */
typedef struct m5host {
    /* 檔案系統回呼 (dfsa 模組對應): 讀取 VFS 檔案內容。
     * 回傳: >=0 資料長度; <0 失敗。buffer_size 由引擎給定。 */
    int (*read_file)(void *user, const char *path, uint8_t *buf,
                     uint32_t buf_size, uint32_t *out_size);
    /* 查詢檔案是否存在 */
    int (*file_exists)(void *user, const char *path);
    /* NVM 讀寫 (MHEG-NVM 對應): 讀取 = 回傳 >=0 長度; 寫入 = 回傳 0 成功 */
    int (*nvm_read)(void *user, const char *key, uint8_t *buf,
                    uint32_t buf_size, uint32_t *out_size);
    int (*nvm_write)(void *user, const char *key, const uint8_t *data, uint32_t len);
    /* 日誌 */
    void (*log)(void *user, int level, const char *msg);
    /* 引擎事件通知 (如應用結束) */
    void (*on_quit)(void *user);
    void *user;

    /* v2.9.13: 目錄枚舉（boot 無初始場景時之自動場景掃描）。
     * out 填換行分隔條目（目錄名帶尾 '/'）；回傳條目數，<0 = 不支援。
     * 可為 NULL（舊 host 相容 — 引擎跳過自動掃描）。 */
    int (*list_dir)(void *user, const char *path, char *out, uint32_t out_size);
} m5host_t;

/* ---------- 引擎生命週期 ---------- */

/* 建立/銷毀引擎。解析度以 MHEG 標準座標系為準 (預設 720x576) */
m5engine_t *mheg5_engine_create(const m5host_t *host, int width, int height);
void        mheg5_engine_destroy(m5engine_t *eng);

/* 載入群組檔 (Application/Scene/ResolvedGroup 二進位 ASN.1)。
 * path: VFS 路徑 (如 "DSM://a" 或 "startup")。
 * 內部會: 解碼 → 建物件 → 若為 Scene 則啟用。 */
int mheg5_load_group(m5engine_t *eng, const char *path);

/* 啟動應用程式: 載入 boot 檔 (通常 "DSM://startup" → Application 物件),
 * 執行 Application :OnStartUp。 */
int mheg5_boot(m5engine_t *eng, const char *startup_path);

/* 使用者輸入 (RC 鍵碼, 見 mheg5_render.h 之 M5KEY_*) */
int mheg5_send_key(m5engine_t *eng, int key_code);

/* v2.9.39：最近一次 mheg5_send_key 有否 UserInput link 消費
 * （send_key 進入時清零、任何 307 link fire 時置 1）—— 供 Java 層
 * 「receiver 層紅鍵語義」fallback 判定（零消費 → 重啟互動服務）。 */
int mheg5_last_userinput_fired(m5engine_t *eng);

/* v2.9.22：注入現行服務資訊 —— :GSI（GetServiceInfo）居民程式之資料源。
 * boot 前由 Java 層設定（sid/lcn 來自現行頻道；onid/tsid 可 0）。
 * 未注入 → GSI 容錯略過（保留 v2.9.21 前行為）。 */
void mheg5_set_service_info(m5engine_t *eng, int sid, int onid, int tsid,
                            int lcn);

/* v2.9.28：注入服務路由提示 —— 共享輪播（TVB PID 1001 同時服務兩台）
 * 之「app 目錄 ↔ 服務」映射。用戶 2026-09-22 實報：
 *   MHEG5 82（前 SID85）＝ TVBAR（ch85/ 目錄）；NEWS BAR＝83（inews/）。
 * 引擎據此做兩件事：
 *   ① TestEvent 路由 link 競逐仲裁 —— 真流 svr/105.m links 682/683/685
 *      條件全 data=0（寬鬆＝任意結果），v2.9.27 寬鬆語義下 FIFO 首個
 *      （682）永遠先 fire、轉場棄餘 → 兩台齊行 TVBar。注入路由後，
 *      揀 TransitionTo 目標屬現行服務嗰條 fire，其餘讓道。
 *   ② TestEvent link 之裸相對路徑（無目錄層，如 "sub1.m"）以現行
 *      服務之 app 目錄優先解析（82 → ch85/sub1.m TVBar／83 →
 *      inews/sub1.m News Bar）；miss 回退場景目錄（v2.9.22 語義）、
 *      再 miss 回退根路徑。
 * 未注入 → 引擎行為與 v2.9.27 完全一致（全部既有回歸零改動）。 */
void mheg5_set_service_routes(m5engine_t *eng, const int32_t *sids,
                              const char *const *prefixes, int count);

/* 引擎心跳: 處理計時器/延遲事件。elapsed_ms = 距上次 tick 毫秒數。
 * 回傳 1 = 場景已變更需重繪, 0 = 無變更 */
int mheg5_tick(m5engine_t *eng, int elapsed_ms);

/* 取得繪製清單 (顯示樹之線性化 draw-ops) */
int mheg5_get_draw_ops(m5engine_t *eng, uint8_t **buf, uint32_t *size);

/* 除錯/狀態 */
const char *mheg5_version(void);
const char *mheg5_last_error(m5engine_t *eng);
void        mheg5_set_log_level(m5engine_t *eng, int level);

/* v2.9.51：halt_timers 開關 —— 設 true 後 mheg5_tick 內 timer processing
 * 跳過全部 TimerFired 事件（sub1.m 嘅 SetTimer 唔會自動 advance）。
 * 用途：CH82 sid 開 MHEG 後设 true → TVBar（ch85/sub1.m）保持顯示；
 * CH83 保持 false（auto-advance 到 inews/s/100.m 股票場景）。
 * 預設 0（不 halt）。 */
void        mheg5_set_halt_timers(m5engine_t *eng, int halt);

/* v2.9.67（用戶 2026-11-07 實證 job ①／②）：hub 自動面板跳轉 ——
 * 578MHz TVB 共享輪播實證：J2（82）嘅自然鏈 banner（ch85/sub1.m 5s）
 * → ch85/sub1_1.m（hub，3 Link 零視覺 — SetTimer 3600s 停留）——
 * 真機 MHEG 按鍵面板（下一個節目 u／天氣 w／新聞 n／股票 s root panels）
 * 呢條 hub 之後冇任何自然出口，D-pad／數字鍵／色鍵全部唔會去 panels。
 * 本 API 讓 Java 注入「hub 落場自動跳 default panel」規則：
 *   hub_scene  — hub 場景 VFS 路徑（如 "ch85/sub1_1.m"）；
 *   panel_path — 自動跳轉目標（如 "u/100.m" = 下一個節目 first panel）；
 *   delay_ms   — hub 到場後幾多 ms 自動跳（600-1500 建議）。
 * 守衛：任何用戶鍵消費（last_userinput_fired）／場景已轉離 hub →
 *       跳轉即刻解除（黃鍵股票原路完全唔受影響）。 */
void        mheg5_set_hub_panel(m5engine_t *eng, const char *hub_scene,
                                const char *panel_path, uint32_t delay_ms);

/* v2.9.67：82 黃鍵零消費 fallback 注入 —— path = 黃鍵原本目標（如
 * "DSM://ch85/s/100.m" 股票查詢 panel）。u/w/n root panels 冇 102
 * link（真流實證），撞呢啲場景按黃鍵 → 引擎自動跳 path（原語義）。 */
void        mheg5_enable_yellow_fallback(m5engine_t *eng, const char *path);

#ifdef __cplusplus
}
#endif
#endif /* MHEG5_H */
