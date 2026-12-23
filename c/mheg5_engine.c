/*
 * mheg5_engine.c — 引擎生命週期、啟動程序、心跳與鍵盤輸入
 * 對應 MHEG-5: engine_init / event_loop / tick
 */
#include "mheg5_engine.h"
#include "mheg5_actions.h"
#include "mheg5_render.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>

/* v2.9.67：版本字串綁定 app 版本 —— 真機 log 一睇就知行緊邊個 build。
 * 舊字串 "1.0 (ISO-13522-5…)" 自 v2.9.11 起不變，令 16:03 複測 log 實為
 * 舊引擎輸出卻無從判斷（詳見 CHANGES-v2.9.14.md §2 證據鏈）。 */
#define MHEG5_VERSION_STR "Mheg5Android 1.2 (DTV v2.9.67 hub-panel)"

/* v2.9.67：前向宣告 —— hub auto panel ＋ 黃鍵 fallback helpers
 * （mheg5_set_service_routes 內會調用 enable_yellow_fallback）。 */
static void auto_panel_reset(m5engine_t *eng);
static void auto_panel_abort(m5engine_t *eng);
static int  hub_scene_matches(const m5engine_t *eng, const m5group_t *sc);
void        mheg5_enable_yellow_fallback(m5engine_t *eng, const char *path);
void        mheg5_set_hub_panel(m5engine_t *eng, const char *hub_scene,
                                const char *panel_path, uint32_t delay_ms);

const char *mheg5_version(void) { return MHEG5_VERSION_STR; }

/* v2.9.24：LRU 群組快取上限 —— 舊版無限增長：每次場景切換都載入
 * 新 m5group_t（pool＋objs 陣列，每群組可達數十 KB），長時間挺台／
 * 換台 session 無限累積 → native 記憶體單向增長（STB 久跑 OOM＝
 * 「唔穩定」直接根源）。封頂 16 群組，安全點（事件佇列清空、
 * 非轉場中）淘汰 LRU 尾——恆留 eng->app／eng->scene。
 * 淘汰安全性：動作/條件延遲解析存編號非指標；mheg5_lookup 只查
 * app/scene；事件佇列已清空（ev->source 指針無殘留）。 */
#define M5_GROUP_CACHE_MAX 16

/* v2.9.65：前置宣告 —— evict_lru 改複用 destroy_group 全套釋放
 * （定義見下，原檔 169-193）。 */
static void destroy_group(m5group_t *g);

static void evict_lru(m5engine_t *eng)
{
    if (!eng || eng->transitioning || eng->evq_head) return;
    uint32_t count = 0;
    for (m5group_t *g = eng->groups; g; g = g->next_recent) count++;
    while (count > M5_GROUP_CACHE_MAX) {
        /* 單次掃描揀「最尾非保護節點」（app／scene 恆留） */
        m5group_t *cand = NULL, *cand_prev = NULL;
        m5group_t *walk = eng->groups, *walk_prev = NULL;
        while (walk) {
            if (walk != eng->app && walk != eng->scene) {
                cand = walk;
                cand_prev = walk_prev;
            }
            walk_prev = walk;
            walk = walk->next_recent;
        }
        if (!cand) break;                      /* 可淘汰者已清零 */
        /* v2.9.65（audit §2.6）：複用 destroy_group 全套釋放 ——
         * 舊版淨係 drain pool＋free objs 陣列，漏釋 u.text.entry_big
         * （Text/EntryField 大內容，真流 165-217KB 級）與
         * u.tgroup.items/item_sel（ListGroup 動態陣列）→ 真流每換
         * 一景漏 ~200KB，長 session OOM。拆鏈順序不變：上方已先自
         * LRU 鏈 unlink、ops_logged_scene 已清零 —— 此處僅指派
         * 全套釋放（destroy_group 內 entry_big/tgroup 釋放＋pool
         * drain＋objs 陣列＋群組本體）。 */
        if (cand_prev) cand_prev->next_recent = cand->next_recent;
        else eng->groups = cand->next_recent;
        if (eng->ops_logged_scene == cand) eng->ops_logged_scene = NULL;
        m5_log(eng, 3, "LRU evict: %s", cand->vfs_path);
        destroy_group(cand);
        count--;
    }
}

/* v2.9.19 核心演算法保護（Job ③）：MHEG5_LOG_CEILING 由 CMake Release
 * 注入（=1 —— 只出 error 級）。引擎診斷 log（成分結構／link 條件／
 * 檔案 hex dump）會揭盅核心解碼器內部結構與廣播輪播內容 —— release
 * 編譯期截斷（零成本、唔受 runtime setLogLevel 影響）；debug build
 * 不注入 → 上限 3（全部放行，runtime log_level 照常過濾）。
 * 層級：1=error 2=info 3=verbose 診斷。 */
#ifndef MHEG5_LOG_CEILING
#define MHEG5_LOG_CEILING 3
#endif

void m5_log(m5engine_t *eng, int level, const char *fmt, ...)
{
#if MHEG5_LOG_CEILING < 3
    if (level > MHEG5_LOG_CEILING) return;
#endif
    if (!eng || level > eng->log_level || !eng->host.log) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    eng->host.log(eng->host.user, level, buf);
}

void m5_set_error(m5engine_t *eng, const char *fmt, ...)
{
    if (!eng) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(eng->last_error, sizeof(eng->last_error), fmt, ap);
    va_end(ap);
    m5_log(eng, 1, "ERROR: %s", eng->last_error);
}

const char *mheg5_last_error(m5engine_t *eng)
{
    return eng ? eng->last_error : "no engine";
}

void mheg5_set_log_level(m5engine_t *eng, int level)
{
    if (eng) eng->log_level = level;
}

/* v2.9.51：halt_timers 開關 —— 見 mheg5.h 文檔。 */
void mheg5_set_halt_timers(m5engine_t *eng, int halt)
{
    if (eng) {
        eng->halt_timers = halt ? 1 : 0;
        m5_log(eng, 2, "halt_timers=%d（%s）",
               eng->halt_timers, eng->halt_timers ? "暫停 timer firing" : "正常 timer firing");
    }
}

/* v2.9.22：注入現行服務資訊（:GSI 資料源）—— Java 層 boot 前叫。 */
void mheg5_set_service_info(m5engine_t *eng, int sid, int onid, int tsid,
                            int lcn)
{
    if (!eng) return;
    eng->svc_sid = sid;
    eng->svc_onid = onid;
    eng->svc_tsid = tsid;
    eng->svc_lcn = lcn;
    eng->svc_sid_set = 1;
    m5_log(eng, 2,
           "服務資訊注入：sid=%d lcn=%d onid=%d tsid=%d（:GSI 資料源就緒）",
           sid, lcn, onid, tsid);
}

/* v2.9.28：注入服務路由提示 —— 共享輪播（TVB PID 1001 同時服務
 * sid 0x52/0x53）之「app 目錄 ↔ 服務」映射。用戶 2026-09-22 實報：
 * MHEG5 82（前 SID85）＝ TVBAR（ch85/）；NEWS BAR＝83（inews/）。
 * 用途見 mheg5.h 註 —— TestEvent link 競逐仲裁＋裸相對路徑服務上下文。
 * 冇注入 → route_count=0 → 引擎行為與 v2.9.27 完全一致。 */
void mheg5_set_service_routes(m5engine_t *eng, const int32_t *sids,
                              const char *const *prefixes, int count)
{
    if (!eng) return;
    eng->route_count = 0;
    if (count > M5_MAX_ROUTES) count = M5_MAX_ROUTES;
    for (int i = 0; i < count; i++) {
        if (!prefixes[i] || !prefixes[i][0]) continue;
        eng->route_sids[eng->route_count] = sids[i];
        size_t l = strlen(prefixes[i]);
        if (l >= sizeof(eng->route_prefix[0]))
            l = sizeof(eng->route_prefix[0]) - 1;
        memcpy(eng->route_prefix[eng->route_count], prefixes[i], l);
        eng->route_prefix[eng->route_count][l] = 0;
        eng->route_count++;
    }
    m5_log(eng, 2, "服務路由提示注入：%d 條（TestEvent 仲裁＋裸相對路徑"
           "服務上下文 —— v2.9.28）", eng->route_count);
    for (int i = 0; i < eng->route_count; i++)
        m5_log(eng, 2, "  sid=%d → app 目錄 %s/",
               (int)eng->route_sids[i], eng->route_prefix[i]);
    /* v2.9.67：現行服務 = 82（J2）且 fallback 路徑未設 → 開啟黃鍵零消費
     * fallback 至 ch85/s/100.m（82 股票查詢 panel —— u/w/n root panels
     * 無 102 link，真流實證）。83 嘅 inews 面板有原生黃鍵 link，唔使。 */
    if (eng->svc_sid_set && eng->svc_sid == 82 && !eng->yellow_fallback_on) {
        mheg5_enable_yellow_fallback(eng, "DSM://ch85/s/100.m");
    }
}

/* v2.9.67：hub 自動面板跳轉 —— 見 mheg5.h 文檔（82 落 sub1_1 hub 嘅
 * 自動 u/100.m 下一個節目 panel；黃鍵 82 股票原路不受影響）。 */
void mheg5_set_hub_panel(m5engine_t *eng, const char *hub_scene,
                         const char *panel_path, uint32_t delay_ms)
{
    if (!eng) return;
    if (!hub_scene || !hub_scene[0] || !panel_path || !panel_path[0]) {
        eng->auto_panel_on = 0;
        auto_panel_reset(eng);
        m5_log(eng, 2, "hub 自動面板：清除規則");
        return;
    }
    snprintf(eng->auto_panel_scene, sizeof(eng->auto_panel_scene),
             "%s", hub_scene);
    snprintf(eng->auto_panel_path, sizeof(eng->auto_panel_path),
             "%s", panel_path);
    eng->auto_panel_ms = delay_ms ? delay_ms : 1000;
    eng->auto_panel_on = 1;
    auto_panel_reset(eng);
    m5_log(eng, 2,
           "hub 自動面板注入：scene≈%s → %s @%ums（鍵消費/場景變更即解除）",
           eng->auto_panel_scene, eng->auto_panel_path, eng->auto_panel_ms);
}

/* v2.9.67：auto-panel helper —— 重置計時/已跳旗 */
static void auto_panel_reset(m5engine_t *eng)
{
    eng->auto_panel_t = 0;
    eng->auto_panel_fired = 0;
}

static void auto_panel_abort(m5engine_t *eng)
{
    eng->auto_panel_t = 0;
    eng->auto_panel_fired = 1;   /* 已跳/鍵消費 — 本輪唔再自動跳 */
}

/* v2.9.67：黃鍵 fallback 規則注入（82 專用 — u/w/n 面板冇 102 link）*/
void mheg5_enable_yellow_fallback(m5engine_t *eng, const char *path)
{
    if (!eng) return;
    if (!path || !path[0]) {
        eng->yellow_fallback_on = 0;
        m5_log(eng, 2, "82 黃鍵 fallback：清除");
        return;
    }
    snprintf(eng->yellow_fallback_path, sizeof(eng->yellow_fallback_path),
             "%s", path);
    eng->yellow_fallback_on = 1;
    m5_log(eng, 2, "82 黃鍵 fallback：零消費→%s", eng->yellow_fallback_path);
}

/* v2.9.67：hub field 名匹配（"DSM://x" 帶前綴自動 normalize）。*/
static int hub_scene_matches(const m5engine_t *eng, const m5group_t *sc)
{
    if (!sc) return 0;
    const char *p = sc->vfs_path;
    if (strncmp(p, "DSM://", 6) == 0) p += 6;
    const char *hub = eng->auto_panel_scene;
    if (strncmp(hub, "DSM://", 6) == 0) hub += 6;
    while (*hub == '/') hub++;
    if (strncmp(p, hub, strlen(hub)) != 0) return 0;
    /* 精確等長（避免 ch85/sub1_1.mCh 誤中） */
    if (p[strlen(hub)] != 0) return 0;
    return 1;
}

m5engine_t *mheg5_engine_create(const m5host_t *host, int width, int height)
{
    if (!host || !host->read_file) return NULL;
    m5engine_t *eng = (m5engine_t *)calloc(1, sizeof(*eng));
    if (!eng) return NULL;
    eng->host = *host;
    eng->width = (width > 0) ? width : 720;
    eng->height = (height > 0) ? height : 576;
    eng->log_level = 2;
    m5_log(eng, 2, "%s created %dx%d", MHEG5_VERSION_STR, eng->width, eng->height);
    return eng;
}

static void destroy_group(m5group_t *g)
{
    if (!g) return;
    /* v2.9.34：Text/EntryField 大內容緩衝（malloc —— 非 pool 記憶體，
     * drain 唔會釋放；唔清 = 每場景 LRU 淘汰/銷毀漏 entry_big）。 */
    for (uint32_t i = 0; i < g->obj_count; i++) {
        m5object_t *o = g->objs[i];
        if (o && (o->cls == MHEG5_CLS_TEXT || o->cls == MHEG5_CLS_ENTRYFIELD ||
                  o->cls == MHEG5_CLS_HYPERTEXT)
            && o->u.text.entry_big) {
            free(o->u.text.entry_big);
            o->u.text.entry_big = NULL;
        }
        /* v2.9.38：ListGroup/TokenGroup 項目陣列（malloc —— 同上）*/
        if (o && (o->cls == MHEG5_CLS_LISTGROUP ||
                  o->cls == MHEG5_CLS_TOKENGROUP)) {
            free(o->u.tgroup.items);
            free(o->u.tgroup.item_sel);
            o->u.tgroup.items = NULL;
            o->u.tgroup.item_sel = NULL;
        }
    }
    m5_pool_drain(&g->pool);
    free(g->objs);
    free(g);
}

void mheg5_engine_destroy(m5engine_t *eng)
{
    if (!eng) return;
    /* 釋放群組鏈 */
    m5group_t *g = eng->groups;
    while (g) {
        m5group_t *n = g->next_recent;
        if (g != eng->app) destroy_group(g);
        g = n;
    }
    destroy_group(eng->app);
    /* 事件佇列 */
    while (eng->evq_head) {
        m5event_t *e = eng->evq_head;
        eng->evq_head = e->next;
        free(e);
    }
    free(eng->draw_buf);
    free(eng->scratch);              /* v2.9.34：全檔讀取緩衝 */
    free(eng);
}

/* ---------- 群組載入 ---------- */
m5group_t *mheg5_engine_load_group(m5engine_t *eng, const char *path)
{
    /* 快取查找 */
    m5group_t *prev = NULL;
    for (m5group_t *g = eng->groups; g; prev = g, g = g->next_recent) {
        if (strcmp(g->vfs_path, path) == 0) {
            /* LRU 前移 */
            if (prev) {
                prev->next_recent = g->next_recent;
                g->next_recent = eng->groups;
                eng->groups = g;
            }
            return g;
        }
    }
    /* VFS 讀取 */
    uint8_t *buf = (uint8_t *)malloc(2 * 1024 * 1024);
    if (!buf) { m5_set_error(eng, "oom"); return NULL; }
    uint32_t got = 0;
    int r = eng->host.read_file(eng->host.user, path, buf, 2 * 1024 * 1024, &got);
    if (r < 0 || got == 0) {
        free(buf);
        m5_set_error(eng, "VFS read failed: %s", path);
        return NULL;
    }
    m5group_t *g = mheg5_decode_group(eng, buf, got, path);
    free(buf);
    if (!g) return NULL;
    /* 連入 LRU 鏈 */
    g->next_recent = eng->groups;
    eng->groups = g;
    eng->stat_groups_loaded++;
    m5_log(eng, 2, "group loaded: %s (cls=%d objs=%u)", path, g->cls, g->obj_count);
    return g;
}

int mheg5_load_group(m5engine_t *eng, const char *path)
{
    if (!eng || !path) return MHEG5_ERR_PARAM;
    m5group_t *g = mheg5_engine_load_group(eng, path);
    if (!g) return MHEG5_ERR_DECODE;
    if (g->cls == MHEG5_CLS_APPLICATION) {
        eng->app = g;
        return MHEG5_OK;
    }
    if (g->cls == MHEG5_CLS_SCENE) {
        eng->scene = g;
        eng->dirty = 1;
        return MHEG5_OK;
    }
    return MHEG5_OK;
}

/* ---------- v2.9.34：全檔讀取（scratch 緩衝） ----------
 * 舊版固定緩衝讀取（預載 2048B 栈緩衝）配 JNI「全讀或敗」語義：
 * 165KB/217KB 真流股票資料檔 → host_read_file 見 n > buf_size 即
 * 回 -1 → 預載靜靜失敗（content_ready=0）→ ContentAvailable 永不
 * 報 → link 1016→1020→GetTextData 成條資料鏈斷頭 —— 「股票報價
 * 仍然失效」頭號根因（夾具 200B 細檔永調唔到）。
 * 讀取策略：增長重試 —— 64KB 起步，讀滿成個緩衝（檔案可能更大）
 * 就 ×4 重試，短讀（got < buf_size）即 EOF 完成；8MB 上限防病態
 * 檔。兼容部分填充／全讀或敗修復後嘅 JNI host。 */
int m5_engine_read_full(m5engine_t *eng, const char *path,
                        const uint8_t **data, uint32_t *len)
{
    if (!eng || !path || !data || !len || !eng->host.read_file) return -1;
    uint32_t try_cap = 64 * 1024;
    for (;;) {
        if (eng->scratch_cap < try_cap) {
            uint8_t *nb = (uint8_t *)malloc(try_cap + 1);
            if (!nb) return -1;
            free(eng->scratch);
            eng->scratch = nb;
            eng->scratch_cap = try_cap;
        }
        uint32_t got = 0;
        int r = eng->host.read_file(eng->host.user, path, eng->scratch,
                                    try_cap, &got);
        if (r < 0 || got == 0) return -1;
        if (got < try_cap || try_cap >= 8 * 1024 * 1024) {
            eng->scratch[got] = 0;
            *data = eng->scratch;
            *len = got;
            return 0;                   /* 短讀 = EOF（8MB 封頂＝病態檔截斷）*/
        }
        try_cap *= 4;                   /* 讀滿緩衝 —— 檔案可能更大 */
    }
}

/* ---------- 場景切換 ---------- */
int mheg5_transition_to(m5engine_t *eng, const char *scene_path)
{
    return mheg5_transition_to_ex(eng, scene_path, 0);
}

int mheg5_transition_to_ex(m5engine_t *eng, const char *scene_path,
                            int relative)
{
    if (!eng || !scene_path) return MHEG5_ERR_PARAM;
    eng->pending_scene_alt[0] = 0;
    eng->pending_scene_alt2[0] = 0;

    /* v2.9.28：服務路由上下文 —— TestEvent 路由 link 動作執行中
     * （route_ctx_active，mheg5_events.c 設定）＋裸相對路徑（無目錄層）
     * → 以現行服務之 app 目錄為主鍵。用戶 2026-09-22 實報映射：
     * sid=82（TVB Plus，前 SID85）→ ch85/＝TVBAR；sid=83 → inews/＝
     * NEWS BAR。真流 svr/105.m link 682 之 TransitionTo 目標實證為
     * 裸相對 "sub1.m" —— 兩台共用同一條路由 link，分岔全靠「現行
     * 服務嘅 app 目錄」；v2.9.22 場景目錄語義下兩台齊落 svr/sub1.m
     * 共享 splash → v2.9.27 實報「兩台都係 TVBar 激活」。
     * 帶目錄層嘅目標（"ch85/x.m"/"/inews/x.m"）意圖明確 —— 不做
     * 服務上下文（由 mheg5_events.c TestEvent 仲裁把關）。 */
    char svc_cand[512];
    svc_cand[0] = 0;
    if (relative && eng->route_ctx_active && eng->svc_sid_set) {
        for (int r = 0; r < eng->route_count; r++) {
            if (eng->route_sids[r] != (int32_t)eng->svc_sid) continue;
            const char *rest = scene_path;
            if (strncmp(rest, "DSM://", 6) == 0) rest += 6;
            while (*rest == '/') rest++;
            if (!rest[0] || strchr(rest, '/')) break;   /* 帶目錄層 — 意圖明確 */
            size_t pl = strlen(eng->route_prefix[r]);
            size_t rl = strlen(rest);
            if (6 + pl + 1 + rl < sizeof(svc_cand)) {
                memcpy(svc_cand, "DSM://", 6);
                size_t o = 6;
                memcpy(svc_cand + o, eng->route_prefix[r], pl);
                o += pl;
                svc_cand[o++] = '/';
                memcpy(svc_cand + o, rest, rl);
                o += rl;
                svc_cand[o] = 0;
            }
            break;                                       /* 一個 sid 一個 prefix */
        }
    }

    if (relative && eng->scene && eng->scene->vfs_path[0]) {
        /* v2.9.22：相對參考 → 現場景所屬目錄（ISO 13522-5 相對路徑語義）。
         * 真流實證：svr/105.m（路由場景）TransitionTo "sub1.m" —— 意圖
         * = svr/sub1.m（共享 splash）；舊版直落根路徑 → VFS 後綴兜底
         * 撳中 ch85/sub1.m（TreeMap 首位）→ TVB Plus 場景混入新聞台
         * 路由（「無綫新聞臺開啟 MHEG 識別 TVB Plus」直接成因）。
         * v2.9.28：服務上下文生效時三級回退 —— 服務 app 目錄 →
         * 場景目錄（本鍵）→ 根路徑。 */
        const char *vp = eng->scene->vfs_path;      /* "DSM://svr/105.m" */
        const char *slash = strrchr(vp, '/');
        if (slash && slash > vp + 6) {              /* 有目錄層（非根檔） */
            /* v2.9.22 修正：scene_path 已帶 DSM:// 前綴（動作層統一補）
             * —— 剝前綴＋前導斜線先拼，避免 "DSM://svr/DSM://sub2.m"
             * 雙前綴（首版實測症狀）。 */
            const char *rest = scene_path;
            if (strncmp(rest, "DSM://", 6) == 0) rest += 6;
            while (*rest == '/') rest++;
            size_t dirl = (size_t)(slash - vp) + 1; /* 含尾 '/' */
            size_t rest_len = strlen(rest);
            if (dirl + rest_len < sizeof(eng->pending_scene)) {
                char resolved[512];
                memcpy(resolved, vp, dirl);
                memcpy(resolved + dirl, rest, rest_len + 1);
                if (svc_cand[0]) {
                    m5_log(eng, 2,
                           "TransitionTo %s（服務路由 sid=%d → %s；miss → "
                           "%s；再 miss → %s）",
                           scene_path, eng->svc_sid, svc_cand, resolved,
                           scene_path);
                    m5_strlcpy(eng->pending_scene, svc_cand,
                               sizeof(eng->pending_scene));
                } else {
                    m5_log(eng, 2, "TransitionTo %s（相對 → %s；miss 回退 %s）",
                           scene_path, resolved, scene_path);
                    m5_strlcpy(eng->pending_scene, resolved,
                               sizeof(eng->pending_scene));
                }
                m5_strlcpy(eng->pending_scene_alt, resolved,
                           sizeof(eng->pending_scene_alt));
                m5_strlcpy(eng->pending_scene_alt2, scene_path,
                           sizeof(eng->pending_scene_alt2));
                eng->transitioning = 1;
                return MHEG5_OK;
            }
        }
    }
    /* 無場景目錄層（根場景）但服務上下文可用 —— 服務目錄 → 根路徑 */
    if (svc_cand[0]) {
        m5_log(eng, 2, "TransitionTo %s（服務路由 sid=%d → %s；miss 回退 %s）",
               scene_path, eng->svc_sid, svc_cand, scene_path);
        m5_strlcpy(eng->pending_scene, svc_cand, sizeof(eng->pending_scene));
        m5_strlcpy(eng->pending_scene_alt, scene_path,
                   sizeof(eng->pending_scene_alt));
        eng->transitioning = 1;
        return MHEG5_OK;
    }
    m5_log(eng, 2, "TransitionTo %s", scene_path);
    m5_strlcpy(eng->pending_scene, scene_path, sizeof(eng->pending_scene));
    eng->transitioning = 1;
    return MHEG5_OK;
}

/* v2.9.22：pending 場景載入（主鍵 miss → alt 回退）
 * v2.9.28：三級回退鏈 —— 主鍵（服務 app 目錄或場景目錄）→ alt
 * （場景目錄）→ alt2（根路徑）。服務上下文未生效時 alt2 恆空 ——
 * 行為與 v2.9.22/27 完全一致（零回歸）。 */
static m5group_t *load_pending_scene(m5engine_t *eng)
{
    m5group_t *sc = mheg5_engine_load_group(eng, eng->pending_scene);
    if (!sc && eng->pending_scene_alt[0]) {
        m5_log(eng, 2, "路徑 miss → 回退 %s", eng->pending_scene_alt);
        sc = mheg5_engine_load_group(eng, eng->pending_scene_alt);
        if (sc) m5_strlcpy(eng->pending_scene, eng->pending_scene_alt,
                           sizeof(eng->pending_scene));
    }
    if (!sc && eng->pending_scene_alt2[0]) {
        m5_log(eng, 2, "再 miss → 回退根路徑 %s", eng->pending_scene_alt2);
        sc = mheg5_engine_load_group(eng, eng->pending_scene_alt2);
        if (sc) m5_strlcpy(eng->pending_scene, eng->pending_scene_alt2,
                           sizeof(eng->pending_scene));
    }
    return sc;
}

static void activate_scene(m5engine_t *eng, m5group_t *g)
{
    eng->scene = g;
    /* v2.9.38：轉場清互動焦點 —— 舊場景 ListGroup 指標失效
     * （新場景同編號物件唔等義），指標懸空會喺 send_key 踩壞。 */
    eng->focus_list = NULL;
    mheg5_group_activate(eng, g);
    /* 建立顯示堆疊 (依 items 順序 = 繪製順序) */
    m5_list_init(&g->display_stack);
    for (uint32_t i = 0; i < g->obj_count; i++) {
        m5object_t *o = g->objs[i];
        if (!o->visible_cls) continue;
        /* 依 items 反序壓入 (清單頭 = 最上層) */
        m5_list_push_front(&g->display_stack, o, &o->stack_node);
    }
    /* 預載文字內容（v2.9.34：全檔讀取 —— 165KB/217KB 級輪播資料檔
     * 舊版 2048B 栈緩衝 + JNI 全讀或敗 → 預載必敗 → 股票鏈斷頭）*/
    for (uint32_t i = 0; i < g->obj_count; i++) {
        m5object_t *o = g->objs[i];
        if ((o->cls == MHEG5_CLS_TEXT || o->cls == MHEG5_CLS_ENTRYFIELD ||
             o->cls == MHEG5_CLS_PUSHBUTTON || o->cls == MHEG5_CLS_HYPERTEXT)
            && o->content.path[0]) {   /* v2.9.37：HyperText 預載（内容檔形式） */
            char path[600];
            if (strncmp(o->content.path, "ram:", 4) == 0 ||
                strncmp(o->content.path, "DSM:", 4) == 0 ||
                o->content.path[0] == '/' || strstr(o->content.path, "://"))
                m5_strlcpy(path, o->content.path, sizeof(path));
            else
                snprintf(path, sizeof(path), "DSM://%s", o->content.path);
            const uint8_t *data = NULL; uint32_t got = 0;
            int rr = m5_engine_read_full(eng, path, &data, &got);
            /* v2.9.39：preload 結果升 info 級 —— 真機診斷第一手證據
             * （v2.9.37 首輪 303 丟失根因未明，下輪 log 直接對表
             * rr/got 與後續 link 1016 fire 之因果）。 */
            m5_log(eng, 2, "preload obj=%d path=%s rr=%d got=%u",
                   o->obj_num, path, rr, got);
            if (rr == 0 && got > 0) {
                if (o->cls == MHEG5_CLS_PUSHBUTTON)
                    m5_strlcpy(o->u.button.label, (char *)data,
                               sizeof(o->u.button.label));
                else
                    (void)mheg5_text_set(o, data, got);
                o->content_ready = 1;
                /* v2.9.39：保底重報預算 —— 首輪 303 之外，poll 週期再報
                 * 3 次（~1.2 秒窗口）接通資料鏈（真機 v2.9.37 實證首輪
                 * raise 後 link 1016 從未 fire；夾具同構全 PASS —— 環境
                 * 差異防禦）。 */
                o->content_evt_retry = 3;
                /* v2.9.29：預載成功 → ContentAvailable(303)。
                 * 根因（2026-09-22 真機 log 實證）：真流股票場景
                 * inews/s/100.m Text 101（內容 '/inews/s/t/100a.txt'）
                 * 載入後 link 1016（evt=303 src=101 → [115 ACTIVATE]）
                 * 永不觸發 —— 舊版引擎從未 raise 過 content-available
                 * 事件（tags 表有定義、全碼零呼叫）→ 資料就緒鏈首環
                 * 即斷（「恒生指數顯示不能使用」成分之一）。事件源=
                 * 該成分物件（條件 src=101 精確對表）。 */
                mheg5_raise_event(eng, o, MHEG5_EVT_CONTENT_AVAILABLE, 0);
            }
            /* v2.9.34：miss 唔再「一次定生死」—— content_ready 留 0，
             * tick 内內容補載輪詢（poll_pending_contents）每 ~0.4 秒
             * 重試（輪播後到齊檔 → ContentAvailable 遲到都報）。 */
        } else if ((o->cls == MHEG5_CLS_TEXT || o->cls == MHEG5_CLS_ENTRYFIELD ||
                    o->cls == MHEG5_CLS_PUSHBUTTON ||
                    o->cls == MHEG5_CLS_HYPERTEXT) &&
                   o->content_ready && !o->content.path[0]) {
            /* v2.9.44：行內內容（included content）—— 解碼期已入
             * u.text/label（mheg5_objects.c OCONTENT 行內分支），
             * path 清空＋content_ready=1 係佢嘅指紋。呢度補報
             * ContentAvailable(303)（與檔案預載同款：保底重報預算
             * ＋事件源＝物件自身）→ 等住呢件物件 303 嘅 link 接通。 */
            o->content_evt_retry = 3;
            m5_log(eng, 2, "inline-content obj=%d 就緒（報 303）", o->obj_num);
            mheg5_raise_event(eng, o, MHEG5_EVT_CONTENT_AVAILABLE, 0);
        }
    }
    eng->dirty = 1;
    /* v2.9.15: 場景成分清單 — 每次啟動場景 log（下輪直接睇到場景內容） */
    {
        uint32_t cnt[35]; uint32_t vis = 0;
        memset(cnt, 0, sizeof(cnt));
        for (uint32_t i = 0; i < g->obj_count; i++) {
            int c = g->objs[i]->cls;
            if (c >= 0 && c < 35) cnt[c]++;
            if (g->objs[i]->visible_cls) vis++;
        }
        static const char *const kN[35] = {
            "App", "Scene", "StdID", "StdVer", "ObjInfo", "OnStartUp",
            "OnCloseDown", "GCPrio", "Items", "Resident", "Remote",
            "InterPrg", "Palette", "Font", "Cursor", "BoolVar", "IntVar",
            "OctVar", "ObjVar", "ContVar", "Link", "Stream", "Bitmap",
            "Line", "DLA", "Rect", "Hotspot", "SwBtn", "Btn", "Text",
            "Entry", "Hyper", "Slider", "TokenGrp", "ListGrp"
        };
        char inv[400]; size_t il = 0;
        inv[0] = 0;
        for (int c = 0; c < 35; c++) {
            if (cnt[c] && il + 32 < sizeof(inv)) {
                int m = snprintf(inv + il, sizeof(inv) - il, "%s%s×%u",
                                 il ? " " : "", kN[c], cnt[c]);
                if (m > 0) il += (size_t)m;
            }
        }
        m5_log(eng, 2, "場景成分：%u 個（可見 %u）— %s",
               g->obj_count, vis, inv[0] ? inv : "（無）");
    }
    /* 場景啟動動作 */
    if (g->on_start_up) mheg5_run_actions(eng, g->on_start_up);
    /* FirstPresented 事件（v2.9.65：群組源經 raise_group_event 標記）*/
    mheg5_raise_group_event(eng, g, MHEG5_EVT_FIRST_PRESENTED, 0);
    /* v2.9.19：Scene is-running（ISO 13522-5：場景經 TransitionTo 啟用即
     * running —— app 級 boot 對應事件已有；場景級舊版無 → 場景內
     * evt=305 link（真流 link 1013 is-running→SetTimer）永不觸發 →
     * timer 鏈死。條件源對表交由 cond_match owner 精確匹配（無循環風險）。 */
    mheg5_raise_group_event(eng, g, MHEG5_EVT_IS_RUNNING, 0);
}

/* ---------- v2.9.13: 無初始場景之自動掃描 ---------- */
static uint32_t act_count(const m5action_t *a)
{
    uint32_t n = 0;
    for (; a; a = a->next) n++;
    return n;
}

static int split_names(char *names, char *arr[], int max)
{
    int n = 0;
    char *p = names;
    while (p && *p && n < max) {
        char *end = strchr(p, '\n');
        if (end) *end = 0;
        if (*p) arr[n++] = p;
        p = end ? end + 1 : NULL;
    }
    return n;
}

/* 掃描一層目錄: 檔案條目 peek 首字節（0xA1/0xA3=場景）→ 載入驗證 */
static int scan_dir_for_scene(m5engine_t *eng, uint8_t *peek,
                              uint32_t peek_size, const char *dir)
{
    if (!eng->host.list_dir) return 0;
    char names[4096];
    int n = eng->host.list_dir(eng->host.user, dir, names, sizeof(names));
    if (n <= 0) return 0;
    char *arr[256];
    int cnt = split_names(names, arr, 256);

    const char *rel = dir;
    const char *p3 = strstr(dir, "://");
    if (p3) rel = p3 + 3;
    while (*rel == '/') rel++;
    size_t rl = strlen(rel);

    int files = 0;
    for (int i = 0; i < cnt; i++) {
        const char *name = arr[i];
        size_t l = strlen(name);
        if (l == 0 || name[l - 1] == '/') continue;      /* 目錄 — 下輪再入 */
        files++;
        char path[600];
        snprintf(path, sizeof(path), "DSM://%s%s%s", rel, rl ? "/" : "", name);
        uint32_t got = 0;
        if (eng->host.read_file(eng->host.user, path, peek, peek_size, &got) < 0
            || got < 1)
            continue;
        if (peek[0] != 0xA1 && peek[0] != 0xA3)          /* 只認場景標籤 */
            continue;
        m5_log(eng, 2, "autoboot 場景候選: %s（首字節 %02X）", path, peek[0]);
        m5group_t *g = mheg5_engine_load_group(eng, path);
        if (g && g->cls == MHEG5_CLS_SCENE) {
            activate_scene(eng, g);
            return 1;
        }
    }
    m5_log(eng, 2, "autoboot 掃描 %s: %d 個檔案條目皆非場景", dir, files);
    return 0;
}

static int boot_fallback_scan(m5engine_t *eng)
{
    if (!eng->host.list_dir) {
        m5_log(eng, 2, "autoboot: host 無 list_dir — 跳過自動掃描");
        return 0;
    }
    uint32_t peek_size = 2 * 1024 * 1024;
    uint8_t *peek = (uint8_t *)malloc(peek_size);
    if (!peek) return 0;
    int found = scan_dir_for_scene(eng, peek, peek_size, "DSM://");
    if (!found) {
        /* root 無場景檔 → 目錄逐個再入一層（上限 8 個目錄） */
        char names[4096];
        int n = eng->host.list_dir(eng->host.user, "DSM://", names, sizeof(names));
        if (n > 0) {
            char *arr[256];
            int cnt = split_names(names, arr, 256);
            int tried = 0;
            for (int i = 0; i < cnt && tried < 8 && !found; i++) {
                size_t l = strlen(arr[i]);
                if (l == 0 || arr[i][l - 1] != '/') continue;
                arr[i][l - 1] = 0;                        /* 去尾 '/' */
                char dir[600];
                snprintf(dir, sizeof(dir), "DSM://%s", arr[i]);
                tried++;
                found = scan_dir_for_scene(eng, peek, peek_size, dir);
            }
        }
    }
    free(peek);
    return found;
}

/* ---------- 啟動 ---------- */
int mheg5_boot(m5engine_t *eng, const char *startup_path)
{
    if (!eng) return MHEG5_ERR_PARAM;
    const char *boot = startup_path ? startup_path : "DSM://startup";
    m5group_t *app = mheg5_engine_load_group(eng, boot);
    if (!app) {
        m5_set_error(eng, "boot: cannot load %s", boot);
        return MHEG5_ERR_VFS;
    }
    if (app->cls != MHEG5_CLS_APPLICATION) {
        /* 若 boot 檔直接是 Scene (無 Application) → 直接播放 */
        if (app->cls == MHEG5_CLS_SCENE) {
            eng->app = NULL;
            activate_scene(eng, app);
            mheg5_process_events(eng);
            return MHEG5_OK;
        }
        m5_set_error(eng, "boot: %s is not Application/Scene", boot);
        return MHEG5_ERR_DECODE;
    }
    eng->app = app;
    mheg5_group_activate(eng, app);

    /* Application :OnStartUp 常含 TransitionTo 首場景 */
    if (app->on_start_up) mheg5_run_actions(eng, app->on_start_up);

    /* v2.9.13: Application is-running 事件 — 真實 app 常以 app 級
     * Link（is-running → TransitionTo）驅動首場景，此前引擎從未發出。
     * （v2.9.65：群組源經 raise_group_event 標記。） */
    mheg5_raise_group_event(eng, app, MHEG5_EVT_IS_RUNNING, 0);
    mheg5_process_events(eng);

    if (eng->transitioning && eng->pending_scene[0]) {
        m5group_t *sc = load_pending_scene(eng);
        if (sc && sc->cls == MHEG5_CLS_SCENE) {
            eng->transitioning = 0;
            eng->pending_scene[0] = 0;
            eng->pending_scene_alt[0] = 0;
            eng->pending_scene_alt2[0] = 0;
            activate_scene(eng, sc);
        } else {
            m5_set_error(eng, "boot: first scene %s missing", eng->pending_scene);
            eng->transitioning = 0;
            eng->pending_scene_alt[0] = 0;
            eng->pending_scene_alt2[0] = 0;
        }
    }

    /* v2.9.13: 仍無場景 → 自動掃描（host list_dir — root 檔案優先） */
    if (!eng->scene) {
        m5_log(eng, 2, "boot: 無初始場景（:OnStartUp %u 動作）— 自動掃描場景檔",
               act_count(app->on_start_up));
        boot_fallback_scan(eng);
    }
    m5_log(eng, 2, "boot 完成: scene=%s",
           eng->scene ? eng->scene->vfs_path : "（無 — 將黑屏）");
    mheg5_process_events(eng);
    evict_lru(eng);                 /* v2.9.24：安全點封頂淘汰 */
    return MHEG5_OK;
}

/* ---------- 使用者輸入 ---------- */

/* v2.9.46：鍵交付核心 —— 由 mheg5_send_key 原主體抽出（不含轉場
 * 防護／旗標重置），供兩個入口共用：
 *   ① mheg5_send_key（正常路徑 —— 場景穩定時）；
 *   ② mheg5_tick 轉場完成後嘅「轉場暫存鍵」交付（deferred_key）。
 * 內容不變：ListGroup 焦點路由 → 場景級 UserInput raise → 即時
 * process_events（與舊版行為逐位元組等效 —— 零回歸）。 */
static int mheg5_deliver_key(m5engine_t *eng, int key_code)
{
    /* v2.9.38：ListGroup 互動焦點先路由（ISO 13522-5 互動語義——
     * 焦點列表獨佔方向鍵/OK，消費後唔再報場景級 UserInput）。
     * 實證考量：真流 app 以 SetInteractionStatus 開列表導航後，
     * 自家 UserInput link 不再收到 UP/DOWN —— 呢個正係 ISO 模型
     * （freemheg 同款）；無焦點時行為與舊版完全一致（零回歸）。 */
    m5object_t *fl = eng->focus_list;
    if (fl && fl->cls == MHEG5_CLS_LISTGROUP &&
        (fl->owner == eng->scene || fl->owner == eng->app) &&
        (key_code == 1 || key_code == 2 || key_code == 3 ||
         key_code == 4 || key_code == 15)) {        /* UP/DOWN/L/R/SELECT */
        m5objref_t *items = fl->u.tgroup.items;
        uint32_t count = fl->u.tgroup.item_count;
        int consumed = 0;
        if (count && items) {
            if (key_code == 15) {                    /* SELECT → 選取＋事件 */
                int32_t si = fl->u.tgroup.selected_idx;
                if (si < 0) si = fl->u.tgroup.first_visible;
                if (si >= 0 && (uint32_t)si < count) {
                    if (!fl->u.tgroup.multiple_selection && fl->u.tgroup.item_sel)
                        for (uint32_t i = 0; i < count; i++)
                            fl->u.tgroup.item_sel[i] = 0;
                    if (fl->u.tgroup.item_sel)
                        fl->u.tgroup.item_sel[si] = 1;
                    mheg5_raise_event(eng, fl, MHEG5_EVT_ITEM_SELECTED,
                                      items[si].obj_num);
                    m5_log(eng, 2, "列表 SELECT idx=%d obj=%d（ItemSelected）",
                           si, items[si].obj_num);
                    consumed = 1;
                }
            } else if (key_code == 1 || key_code == 2) {   /* UP/DOWN 移動 */
                int32_t si = fl->u.tgroup.selected_idx;
                if (si < 0) si = fl->u.tgroup.first_visible;
                if (si < 0) si = 0;
                si += (key_code == 2) ? 1 : -1;
                if (si < 0) si = 0;
                if ((uint32_t)si >= count) si = (int32_t)count - 1;
                fl->u.tgroup.selected_idx = si;
                /* 焦點移出可見窗 → 連帶捲動（選取格保持可見）*/
                int32_t fv = fl->u.tgroup.first_visible;
                int32_t ch = fl->u.tgroup.cell_h_cache;
                if (ch <= 0) ch = 30;
                int32_t n_cells = fl->box.h > 0
                    ? (int32_t)((uint32_t)fl->box.h / (uint32_t)ch) : 0;
                if (n_cells < 1) n_cells = 1;
                if (si < fv) fv = si;
                if (si >= fv + n_cells) fv = si - n_cells + 1;
                if (fv < 0) fv = 0;
                fl->u.tgroup.first_visible = fv;
                m5_log(eng, 2, "列表 %s → selected=%d first=%d（%u 項）",
                       key_code == 1 ? "UP" : "DOWN", si, fv, count);
                consumed = 1;
            }
            /* LEFT/RIGHT：列表唔消費（橫向焦點屬 app 自理——
             * 報返場景級 UserInput 俾 link 接手）*/
        }
        if (consumed) {
            eng->dirty = 1;
            int dirty = mheg5_process_events(eng);
            eng->dirty |= dirty;
            return MHEG5_OK;
        }
    }
    /* v2.9.18：鍵輸入診斷（info）—— 紅鍵斷鏈排查嘅第一手證據。
     * （Java 層另以鍵名 log；此處引擎端對表鍵碼。） */
    m5_log(eng, 2, "send_key %d (UserInput evt=%d → 場景級)",
           key_code, MHEG5_EVT_USER_INPUT);
    /* UserInput 事件 (源=場景；v2.9.65：群組源經 raise_group_event) */
    mheg5_raise_group_event(eng, eng->scene, MHEG5_EVT_USER_INPUT,
                            key_code);
    int dirty = mheg5_process_events(eng);
    eng->dirty |= dirty;
    return MHEG5_OK;
}

static void maybe_post_key_hooks(m5engine_t *eng, int key_code)
{
    if (eng->last_userinput_fired && eng->auto_panel_on && eng->scene &&
            hub_scene_matches(eng, eng->scene)) {
        auto_panel_abort(eng);
    }
    if (key_code == 100 && eng->svc_sid_set && eng->svc_sid == 82
            && !eng->last_userinput_fired && !eng->quitting
            && !eng->transitioning && eng->scene) {
        const char *scn = eng->scene->vfs_path;
        const char *p = (strncmp(scn, "DSM://", 6) == 0) ? scn + 6 : scn;
        if (strstr(p, "u/100.m") == NULL) {
            m5_log(eng, 2, "紅鍵零消費 — 82 TVBar 入口 → DSM://u/100.m");
            eng->transitioning = 1;
            eng->last_userinput_fired = 1;
            eng->pending_scene_alt[0] = 0;
            eng->pending_scene_alt2[0] = 0;
            snprintf(eng->pending_scene, sizeof(eng->pending_scene),
                     "DSM://u/100.m");
            auto_panel_abort(eng);
            return;
        }
    }
    if (key_code == 102 && eng->yellow_fallback_on
            && !eng->last_userinput_fired && !eng->quitting
            && !eng->transitioning && eng->scene) {
        const char *scn = eng->scene->vfs_path;
        const char *p = (strncmp(scn, "DSM://", 6) == 0) ? scn + 6 : scn;
        if (strstr(p, "s/100.m") == NULL) {
            m5_log(eng, 2, "黃鍵零消費 — 股票查詢入口 → %s",
                   eng->yellow_fallback_path);
            eng->transitioning = 1;
            eng->last_userinput_fired = 1;
            eng->pending_scene_alt[0] = 0;
            eng->pending_scene_alt2[0] = 0;
            snprintf(eng->pending_scene, sizeof(eng->pending_scene),
                     "%s", eng->yellow_fallback_path);
            auto_panel_abort(eng);      /* 鍵消費類路徑 — 面板自動跳解除 */
        }
    }
}

int mheg5_send_key(m5engine_t *eng, int key_code)
{
    if (!eng || !eng->scene) return MHEG5_ERR_STATE;
    /* v2.9.46：消費旗標改喺進入點重置 —— 舊版喺轉場棄鍵早退路徑
     * 【之後】先清零：撞轉場被棄嘅鍵會殘留上一次調用嘅舊值（可能
     * =1）→ Java 補發重試查 lastKeyFired 誤判「已消費」→ 重試鏈
     * 提前止步、pending 鍵靜默流失（82/83 紅黃鍵殘餘混淆嘅另一
     * 根因）。任何路徑（交付／暫存）一律先歸零 —— 查詢語義「最近
     * 一次 send_key 有否消費」自此成立。 */
    eng->last_userinput_fired = 0;
    /* v2.9.41（審計 P2-3）→v2.9.46 修訂：轉場窗口鍵 —— 轉場期收到的
     * 鍵單槽暫存（tick 轉場完成後交付 — 真機常駐引擎語義）。 */
    if (eng->transitioning) {
        eng->deferred_key = key_code;
        m5_log(eng, 2, "send_key %d 轉場窗口 → 暫存（新場景激活後交付）",
               key_code);
        return MHEG5_OK;
    }
    /* 交付（ListGroup 焦點路由＋場景級 UserInput＋即時分發）。 */
    mheg5_deliver_key(eng, key_code);
    maybe_post_key_hooks(eng, key_code);
    eng->dirty = 1;
    return MHEG5_OK;
}

/* v2.9.39：UserInput 消費旗標查詢（send_key 進入清零／307 fire 置 1
 * —— mheg5_events.c）。供 JNI→Java「receiver 層紅鍵語義」fallback。 */
int mheg5_last_userinput_fired(m5engine_t *eng)
{
    return (eng && eng->last_userinput_fired) ? 1 : 0;
}

/* ---------- 引擎離開 ---------- */
void mheg5_engine_quit(m5engine_t *eng)
{
    if (!eng) return;
    /* v2.9.65（audit §2.6）：quitting 活旗標 —— OnCloseDown 內含
     * :Quit 動作時，quit → run_actions(CloseDown) → :Quit → quit…
     * 舊版無限遞迴 stack overflow。進入即鎖、重入直接返回。 */
    if (eng->quitting) return;
    eng->quitting = 1;
    m5_log(eng, 2, "application quit");
    if (eng->scene && eng->scene->on_close_down)
        mheg5_run_actions(eng, eng->scene->on_close_down);
    if (eng->app && eng->app->on_close_down)
        mheg5_run_actions(eng, eng->app->on_close_down);
    eng->scene = NULL;
    eng->dirty = 1;
    /* v2.9.65：死後復活清理 —— quit 後轉場狀態全部作廢：tick 內
     * pending_scene 再載入會令已 quit 引擎「復活」到新場景、
     * deferred_key 殘留會喺新場景誤交付鍵。 */
    eng->transitioning = 0;
    eng->pending_scene[0] = 0;
    eng->pending_scene_alt[0] = 0;
    eng->pending_scene_alt2[0] = 0;
    eng->deferred_key = 0;
    if (eng->host.on_quit) eng->host.on_quit(eng->host.user);
}

/* v2.9.39：測試專用 —— 設定「下一個 tick 場景 activate 後吞掉全部
 * 事件」旗標（模擬真機 v2.9.37 病徵：Text 101 預載命中而 link 1016
 * 四次載入均未 fire —— 首輪 303 之去向為環境層懸案）。夾具以本鉤
 * 子重現病徵、驗證 poll 保底重報接通。 */
void mheg5_test_drop_queue(m5engine_t *eng)
{
    if (eng) eng->test_drop_next = 1;
}

static void drop_all_events(m5engine_t *eng)
{
    while (eng->evq_head) {
        m5event_t *e = eng->evq_head;
        eng->evq_head = e->next;
        free(e);
    }
    eng->evq_tail = NULL;
}

/* ---------- v2.9.34：內容補載輪詢 ----------
 * 場景啟用時輪播檔未齊（VFS miss）之 Text/EntryField/PushButton：
 * 舊版預載一次 miss 即死（content_ready 永遠 0）—— Bitmap 反而有
 * Java 端每幀 path 重讀重試（v2.9.17 log 實證 pull 模型）。真流開
 * MHEG 時輪播未必齊（用戶等待期）→ 股票場景 Text 101 内容檔
 * 遲到 → 舊版成條鏈靜默死亡。呢度每 24 tick（~0.4 秒 @60fps）重
 * 試未就緒內容；成功 → mheg5_text_set ＋ ContentAvailable(303)
 * （遲到事件照樣觸發 link 1016 → 1020 資料鏈）。 */
#define M5_CONTENT_POLL_TICKS 24
static void poll_pending_contents(m5engine_t *eng)
{
    m5group_t *g = eng->scene;
    if (!g) return;
    for (uint32_t i = 0; i < g->obj_count; i++) {
        m5object_t *o = g->objs[i];
        if ((o->cls != MHEG5_CLS_TEXT && o->cls != MHEG5_CLS_ENTRYFIELD &&
             o->cls != MHEG5_CLS_PUSHBUTTON && o->cls != MHEG5_CLS_HYPERTEXT)
            || !o->content.path[0] || o->content_ready)
            continue;   /* v2.9.37：HyperText 補載輪詢同路 */
        char path[600];
        if (strncmp(o->content.path, "ram:", 4) == 0 ||
            strncmp(o->content.path, "DSM:", 4) == 0 ||
            o->content.path[0] == '/' || strstr(o->content.path, "://"))
            m5_strlcpy(path, o->content.path, sizeof(path));
        else
            snprintf(path, sizeof(path), "DSM://%s", o->content.path);
        const uint8_t *data = NULL; uint32_t got = 0;
        if (m5_engine_read_full(eng, path, &data, &got) != 0 || got == 0)
            continue;
        if (o->cls == MHEG5_CLS_PUSHBUTTON)
            m5_strlcpy(o->u.button.label, (char *)data,
                       sizeof(o->u.button.label));
        else
            (void)mheg5_text_set(o, data, got);
        o->content_ready = 1;
        eng->dirty = 1;
        m5_log(eng, 2, "內容補載 ✓ obj=%d path=%s（%uB）",
               o->obj_num, path, got);
        mheg5_raise_event(eng, o, MHEG5_EVT_CONTENT_AVAILABLE, 0);
    }
    /* v2.9.39：ContentAvailable 保底重報 —— 已就緒（content_ready）
     * 但首輪 303 未接通資料鏈之内容（content_evt_retry > 0），每個
     * poll 週期補報。真機 v2.9.37 鐵證：Text 101 預載命中（draw-ops
     * 165167B）而 link 1016（303 src=101）四次載入均未 fire —— 股票
     * 資料鏈（1016 → ACTIVATE 1020 → GetTextData/SetData 填充八欄）
     * 整條死。重報合併入 poll 節奏（0.4 秒/次 ×3）—— 重複 fire 對
     * TVB 場景無害（1020 查詢例程可重入：同資料重灌）；夾具層面
     * 保持單次（首輪已接通 —— retry 預算喺 fire 後自然耗盡）。 */
    for (uint32_t i = 0; i < g->obj_count; i++) {
        m5object_t *o = g->objs[i];
        if ((o->cls != MHEG5_CLS_TEXT && o->cls != MHEG5_CLS_ENTRYFIELD &&
             o->cls != MHEG5_CLS_PUSHBUTTON && o->cls != MHEG5_CLS_HYPERTEXT)
            || !o->content.path[0] || !o->content_ready
            || o->content_evt_retry <= 0)
            continue;
        o->content_evt_retry--;
        m5_log(eng, 2, "ContentAvailable 保底重報 obj=%d（retry 剩 %d）",
               o->obj_num, o->content_evt_retry);
        mheg5_raise_event(eng, o, MHEG5_EVT_CONTENT_AVAILABLE, 0);
    }
}

/* ---------- 心跳 ---------- */
int mheg5_tick(m5engine_t *eng, int elapsed_ms)
{
    if (!eng) return 0;
    /* v2.9.67：hub 到場 auto panel —— Java set_hub_panel 設定（82 落
     * sub1_1 hub 後 1.2s 自動跳 u/100.m 下一個節目 panel）。任何鍵
     * 消費／場景已轉 → 即解除（黃鍵股票原路同 red-key DR 不受影響）。 */
    if (eng->auto_panel_on && !eng->auto_panel_fired) {
        m5group_t *sc = eng->scene;
        if (sc && hub_scene_matches(eng, sc)) {
            eng->auto_panel_t += (uint32_t)elapsed_ms;
            if (eng->auto_panel_t >= eng->auto_panel_ms
                    && !eng->transitioning && !eng->quitting) {
                eng->auto_panel_fired = 1;
                eng->auto_panel_retries = 0;   /* v2.9.67（B1）：每次 fire 重新起算 */
                m5_log(eng, 2, "hub auto panel → %s（%lums）",
                       eng->auto_panel_path,
                       (unsigned long)eng->auto_panel_t);
                eng->transitioning = 1;
                eng->pending_scene_alt[0] = 0;
                eng->pending_scene_alt2[0] = 0;
                snprintf(eng->pending_scene, sizeof(eng->pending_scene),
                         "%s", eng->auto_panel_path);
            }
        } else {
            eng->auto_panel_t = 0;
        }
    } else if (eng->auto_panel_on && eng->auto_panel_fired
            && eng->scene && !hub_scene_matches(eng, eng->scene)) {
        /* 離開 hub 後重置，之後如再返 hub 唔會留喺空白畫面 */
        auto_panel_reset(eng);
    }

    int dirty = 0;

    /* 場景切換進行中 */
    if (eng->transitioning && eng->pending_scene[0]) {
        m5group_t *sc = load_pending_scene(eng);
        if (sc && sc->cls == MHEG5_CLS_SCENE) {
            /* 舊場景: 停用 + CloseDown */
            if (eng->scene) {
                if (eng->scene->on_close_down)
                    mheg5_run_actions(eng, eng->scene->on_close_down);
                mheg5_group_deactivate(eng, eng->scene);
            }
            eng->transitioning = 0;
            eng->pending_scene[0] = 0;
            eng->pending_scene_alt[0] = 0;
            eng->pending_scene_alt2[0] = 0;   /* v2.9.28：三級鏈殘鍵清理 */
            activate_scene(eng, sc);
            /* v2.9.39：測試鉤子 —— 場景 activate（含首輪 303 raise）
             * 後、事件處理前吞掉全部 —— 重現真機 v2.9.37 病徵。 */
            if (eng->test_drop_next) {
                eng->test_drop_next = 0;
                drop_all_events(eng);
            }
            dirty = 1;
        } else {
            /* v2.9.67（B1）：auto panel 轉場載入失敗一次即永久啞 —— 舊版
             * error 分支清 pending_scene／transitioning=0，但 auto_panel_fired
             * 保持 1 → 永遠唔會重跳。呢度喺清 pending_scene 前精確字串比對
             * pending_scene == auto_panel_path 判定失敗成因係 auto panel
             * 轉場 → 重置計時/fired 令下一輪重試（防無限重試：連續 ≥5 次
             * 即永久放棄本輪）。abort（主動退出）則不計入 retries。 */
            int ap_fail = (eng->auto_panel_on
                           && strcmp(eng->pending_scene, eng->auto_panel_path) == 0);
            m5_set_error(eng, "tick: scene missing %s", eng->pending_scene);
            eng->transitioning = 0;
            eng->pending_scene[0] = 0;
            eng->pending_scene_alt[0] = 0;
            eng->pending_scene_alt2[0] = 0;   /* v2.9.28：三級鏈殘鍵清理 */
            if (ap_fail) {
                eng->auto_panel_retries++;
                if (eng->auto_panel_retries >= 5) {
                    eng->auto_panel_fired = 1;   /* 永久放棄本輪 */
                    m5_log(eng, 2, "auto panel 重試超限 — 停止（%s）",
                           eng->auto_panel_path);
                } else {
                    auto_panel_reset(eng);      /* t=0, fired=0 → 下一輪重試 */
                    m5_log(eng, 2, "auto panel 轉場失敗 — 重試 %d/5",
                           eng->auto_panel_retries);
                }
            }
        }
    }

    /* v2.9.46：轉場暫存鍵交付 —— 轉場窗口收到嘅鍵（mheg5_send_key
     * 單槽暫存）喺新場景激活完成後交付（_UserInput 事件排喺場景
     * 自身激活事件之後 —— FIFO 自然次序：場景就緒先到用戶輸入）。
     * 淨場景 miss（錯誤分支）時 eng->scene 仍係舊場景（未卸載）——
     * 照樣交付（無轉場進行中＝鍵有歸屬）。交付走 mheg5_deliver_key
     * 同一路徑（ListGroup 焦點路由＋場景級 UserInput＋即時分發）。 */
    if (eng->deferred_key && !eng->transitioning && eng->scene) {
        int dk = eng->deferred_key;
        eng->deferred_key = 0;
        m5_log(eng, 2, "轉場暫存鍵交付: %d → 場景 %s", dk,
               eng->scene->vfs_path);
        eng->last_userinput_fired = 0;
        mheg5_deliver_key(eng, dk);
        maybe_post_key_hooks(eng, dk);
        dirty = 1;
    }

    /* 計時器 (虛擬 Timer 物件: cls == -1) */
    m5group_t *g = eng->scene;
    if (g && !eng->halt_timers) {   /* v2.9.51：halt_timers=1 跳過全部 timer firing */
        for (uint32_t i = 0; i < g->obj_count; i++) {
            m5object_t *o = g->objs[i];
            if (o->cls != -1 || !o->u.timer.running) continue;
            o->u.timer.remaining_ms -= elapsed_ms;
            if (o->u.timer.remaining_ms <= 0) {
                o->u.timer.remaining_ms = 0;
                o->u.timer.running = 0;
                /* v2.9.19：EventData = TimerIdentifier（ISO 13522-5）——
                 * TimerFired 條件帶 data（如真流 link 1014 evt=309 data=1）
                 * 依規範對表 timer 編號。事件源 = timer 所屬群組（規範：
                 * timer 屬群組，TimerFired 由群組報事件 —— 條件源 INT 0
                 * = 所屬群組同表）。舊版源=timer 物件+data 0 → 帶 src/data
                 * 條件永遠對不上。（v2.9.65：群組源經 raise_group_event） */
                mheg5_raise_group_event(eng, g, MHEG5_EVT_TIMER_FIRED,
                                        o->obj_num);
            }
        }
    }

    /* v2.9.34：內容補載輪詢 —— 未就緒之 Text 内容每 ~0.4 秒重試
     * （先於 process_events —— 本 tick 内補載成功之 ContentAvailable
     * 即時分發）。 */
    eng->content_poll_tick++;
    if ((eng->content_poll_tick % M5_CONTENT_POLL_TICKS) == 0)
        poll_pending_contents(eng);

    dirty |= mheg5_process_events(eng);
    eng->dirty |= dirty;
    evict_lru(eng);                 /* v2.9.24：事件清空後＝安全淘汰點 */
    int ret = eng->dirty;
    eng->dirty = 0;
    return ret;
}

int mheg5_get_draw_ops(m5engine_t *eng, uint8_t **buf, uint32_t *size)
{
    if (!eng || !buf || !size) return MHEG5_ERR_PARAM;
    int r = mheg5_build_draw_ops(eng);
    if (r != MHEG5_OK) return r;
    *buf = eng->draw_buf;
    *size = eng->draw_len;
    return MHEG5_OK;
}
