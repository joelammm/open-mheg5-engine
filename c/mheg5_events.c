/*
 * mheg5_events.c — 事件佇列與 Link 匹配
 * 對應 ISO 13522-5 Link/Event 事件迴圈
 */
#include "mheg5_events.h"
#include "mheg5_engine.h"
#include "mheg5_actions.h"
#include "mheg5_render.h"
#include "mheg5_util.h"
#include <string.h>
#include <stdlib.h>

static void raise_event_ex(m5engine_t *eng, m5object_t *src, int event_type,
                           int64_t data_int, int src_is_group)
{
    if (!eng) return;
    m5event_t *ev = (m5event_t *)calloc(1, sizeof(*ev));
    if (!ev) return;
    ev->source = src;
    /* v2.9.65：群組源標記 —— 群組 cast 之源經 mheg5_raise_group_event
     * 入此（src_is_group=1），消費端毋需 type-pun 判定。 */
    ev->src_is_group = src_is_group;
    ev->event_type = event_type;
    ev->data_int = data_int;
    /* v2.9.37：GetLastAnchorFired 追溯 —— AnchorFired(308) 過隊列
     * 前先記低（事件出隊後即 free，動作端攞唔返）。 */
    if (event_type == MHEG5_EVT_ANCHOR_FIRED)
        eng->last_anchor_id = data_int;
    /* 佇列尾接 */
    if (eng->evq_tail) eng->evq_tail->next = ev;
    else eng->evq_head = ev;
    eng->evq_tail = ev;
    m5_log(eng, 3, "event raised type=%d data=%lld", event_type,
           (long long)data_int);
}

void mheg5_raise_event(m5engine_t *eng, m5object_t *src, int event_type,
                       int64_t data_int)
{
    raise_event_ex(eng, src, event_type, data_int, 0);
}

/* v2.9.65：群組級事件源封裝 —— 引擎內五處 (m5object_t *)群組 cast
 * raise（FirstPresented/IsRunning/UserInput/TimerFired）集中此入口，
 * 標記 src_is_group 供轉場清隊列安全分流。 */
void mheg5_raise_group_event(m5engine_t *eng, m5group_t *g, int event_type,
                             int64_t data_int)
{
    if (!g) return;
    raise_event_ex(eng, (m5object_t *)g, event_type, data_int, 1);
}

void mheg5_var_changed(m5engine_t *eng, m5object_t *var)
{
    if (!eng || !var) return;
    /* v2.9.23：值變更唔再報 TestEvent（標準 ETSI ES 202 184：TestEvent
     * 由 TestVariable 測試動作產生，EventData＝測試結果；寫入動作
     * 〔SetVariable/GSI/算術〕唔產生任何事件）。舊版 v2.9.20「值變更
     * → TestEvent」假事件模型：① 資料寫入與測試事件混淆（值恰等於
     * 條件 data 時假路由）；② v2.9.22 誤移除測試事件後全斷。
     * 保留函數供回寫點統一診斷（level 3）。 */
    m5_log(eng, 3, "var %d 值已變（無事件 — 標準語義）", var->obj_num);
}

/* Link 條件匹配 (延遲解析: 編號比較)。
 * v2.9.19：加入 link 擁有群組 —— src_num==0 (條件源=INT 0 = 所屬群組
 * 本身，ISO 13522-5 ObjectReference 0=group) 精確對表。舊版「src==scene
 * 或 src==app 皆中」過寬：app 級 is-running link 會被場景級 is-running
 * 事件重複觸發（若兩者都聽 305 → 場景重載循環風險）。 */
static int cond_match(m5engine_t *eng, m5group_t *owner,
                      const m5event_cond_t *cond,
                      m5object_t *src, int evt_type, int64_t data)
{
    if (cond->event_type != evt_type) return 0;
    /* 事件源比對:
     *   src_num == -1 → 任意源
     *   src_num == 0  → 條件所屬群組 (v2.9.19 起以 owner 精確比對)
     *   src_num > 0   → 事件源物件編號 */
    if (cond->src_num == 0) {
        if (owner != NULL) {
            if (src != (m5object_t *)owner) return 0;
        } else {
            /* 擁有者不詳 → 舊寬鬆行為 (scene/app 皆中) */
            if (src != NULL &&
                src != (m5object_t *)eng->scene &&
                src != (m5object_t *)eng->app)
                return 0;
        }
    } else if (cond->src_num > 0) {
        /* v2.9.18: UserInput 由 send_key 以「場景級源」raise —— 條件
         * EventSource 指向具體物件編號時唔能以此否決（手機虛擬色鍵
         * 必經路徑；鍵碼比對喺下方 has_data 段把關）。
         * 物件級 UserInput（SendEvent 動作產生）照舊嚴格比對。 */
        int scene_level_userinput =
            (evt_type == MHEG5_EVT_USER_INPUT &&
             src == (m5object_t *)eng->scene);
        if (!scene_level_userinput) {
            if (!src || src->obj_num != cond->src_num) return 0;
            /* 跨群組: 條件帶 gid 時比對（v2.9.40 正規化——真流 gid
             * 帶前導斜線〔"/inews/s/100.m"〕vs 群組 id 無斜線
             * 〔VFS 路徑剝 :// 而得〕：舊版 raw memcmp 首字節即 miss
             * → link 1016（303 src=101 帶 gid）從未 fire → 股票
             * 資料鏈整條死。詳見 mheg5_util.c m5_gid_norm_cmp。） */
            if (cond->src_gid_len) {
                m5group_t *own = src->owner;
                if (!own) return 0;
                if (!m5_gid_norm_cmp(own->group_id, own->group_len,
                                     cond->src_gid,
                                     cond->src_gid_len)) {
                    /* v2.9.41 寬鬆回退：同群組內部引用（link 與事件源
                     * 同屬一群組）→ 照樣接受 —— gid 視為冗餘/對不準資訊
                     * （真流編碼器對同場景引用都可能帶 NUL-padding/
                     * 二進制 GroupID；單一活躍場景引擎語義下無誤配
                     * 風險 —— 跨群組 link 掃描根本唔會撈到呢個事件源）。
                     * 跨群組（link 喺 app、源喺場景或反向）照舊嚴格。
                     * 獨立審計 P0-2 殘餘形態由此全覆蓋。 */
                    if (own != owner) {
                        m5_log(eng, 3,
                               "link %d gid 失配（源群組 != link 群組）"
                               "—— 拒絕匹配", cond->src_num);
                        return 0;
                    }
                }
            }
        }
    }
    /* src_num == -1 → 不限源 */
    /* v2.9.41：[236] 間接 EventData —— 匹配一刻解變數現值對表
     * （舊版「略」→ has_data=1 而 data_int=0 → 任意鍵誤觸發）。 */
    int64_t cond_data = cond->data_int;
    if (cond->data_var_num != 0) {
        m5object_t *dv = mheg5_lookup(eng, cond->data_var_num, NULL, 0);
        if (dv && dv->cls == MHEG5_CLS_INTVAR)
            cond_data = dv->u.var.v_int;
        else if (dv && dv->cls == MHEG5_CLS_BOOLVAR)
            cond_data = dv->u.var.v_bool ? 1 : 0;
    }
    /* UserInput: EventData 為鍵碼 (0 = 任意鍵) */
    if (evt_type == MHEG5_EVT_USER_INPUT && cond->has_data && cond_data != 0) {
        if (cond_data != data) return 0;
    }
    /* v2.9.19：TimerFired: EventData = TimerIdentifier（ISO 13522-5）——
     * 條件帶 data（0 = 任意 timer）時對表 timer 編號（引擎端 v2.9.19
     * 起以 timer obj_num 為 data raise）。真流 link 1014 evt=309 data=1。 */
    if (evt_type == MHEG5_EVT_TIMER_FIRED && cond->has_data && cond_data != 0) {
        if (cond_data != data) return 0;
    }
    /* AnchorFired: anchor id 匹配 (0 = 任意) */
    if (evt_type == MHEG5_EVT_ANCHOR_FIRED && cond->has_data && cond_data != 0) {
        if (cond_data != data) return 0;
    }
    /* v2.9.27：TestEvent 條件匹配——恢復「data=0＝任意」相容語義。
     * 真流 svr/105.m links 682/683/685（evt=324 src=1882/1883/1885
     * data=0）以「測試結果任意都接力」撰寫（TVB 共享輪播路由場景：
     * GSI 注入 sid=83 → TestVariable 1882/1883/1885 != 0 → 結果=1
     * → links 682/683/685 應接力 TransitionTo ch85／inews）。v2.9.23
     * 改嚴格對表（data=0＝「測試為假」）→ 測試為真時 link 唔 fire
     * → 路由鏈全斷 → 場景卡死空白 → 紅鍵 send_key 全送達零反應
     * （用戶實報 v2.9.26 真機 log）。恢復與 UserInput 一致嘅寬鬆
     * 語義：data=0＝任意（相容舊場景）；data≠0＝精確對表。
     * 若日後需 if-else 階梯鏈嚴格語義，可引入新欄位 has_data_strict
     * 標記，唔好用 data=0 多義。 */
    if (evt_type == MHEG5_EVT_TEST_EVENT && cond->has_data && cond_data != 0) {
        if (cond_data != data) return 0;
    }
    return 1;
}

/* ---------- v2.9.28：TestEvent 服務路由仲裁 ---------- */

/* 抽取 link 動作鏈內首個 TransitionTo 之目標路徑（與
 * mheg5_run_action MHEG5_ACT_TRANSITIONTO 同款四形式抽取），
 * 對服務路由表做前綴歸類。回傳：匹配之 route sid；無 TransitionTo
 * 或配唔到 route → -1（未歸類）。 */
static int link_route_sid_of(m5engine_t *eng, m5object_t *o)
{
    if (!o || o->cls != MHEG5_CLS_LINK) return -1;
    for (m5action_t *a = o->u.link.actions; a; a = a->next) {
        if (a->tag != MHEG5_ACT_TRANSITIONTO) continue;
        char path[600] = {0};
        if (a->p[0].kind == M5_VAL_CONTREF && a->p[0].contref[0])
            m5_strlcpy(path, a->p[0].contref, sizeof(path));
        else if (a->p[0].kind == M5_VAL_OCTETS && a->p[0].octets)
            m5_strlcpy(path, (char *)a->p[0].octets, sizeof(path));
        else if (a->p[0].kind == M5_VAL_OBJREF && a->p[0].gid_len > 0) {
            int n = a->p[0].gid_len;
            if (n >= (int)sizeof(path)) n = (int)sizeof(path) - 1;
            memcpy(path, a->p[0].gid, (size_t)n);
            path[n] = 0;
        } else if (a->target_gid_len > 0 && a->target_gid[0]) {
            int n = a->target_gid_len;
            if (n >= (int)sizeof(path)) n = (int)sizeof(path) - 1;
            memcpy(path, a->target_gid, (size_t)n);
            path[n] = 0;
        }
        if (!path[0]) continue;
        const char *p = path;
        while (*p == '/') p++;
        for (int r = 0; r < eng->route_count; r++) {
            size_t pl = strlen(eng->route_prefix[r]);
            if (strncmp(p, eng->route_prefix[r], pl) == 0
                && (p[pl] == 0 || p[pl] == '/'))
                return (int)eng->route_sids[r];
        }
        return -1;   /* 有 TransitionTo 但配唔到 route —— 已揭盅，唔再掃 */
    }
    return -1;
}

/* v2.9.28：判定「讓道模式」是否生效 —— 現行＋佇列中待處理 TestEvent
 * 所對應之寬鬆匹配（data=0／無 data）links 當中，存在至少一條其
 * TransitionTo 目標可歸類為現行服務（sid 吻合 route 表）。
 *
 * 病徵背景（用戶 2026-09-22 實報「目前有TVBar激活了」）：真流
 * svr/105.m links 682/683/685 條件全 data=0 —— v2.9.27 寬鬆語義下
 * 三條全 match，事件 FIFO 首個（682，src=1882）永遠先 fire，
 * TransitionTo 後 transitioning 棄掉剩餘事件 → 683/685 永遠冇機會
 * → 無論 82 定 83 開 MHEG 都行 682 嗰條路＝兩台齊行 TVBar
 * （83 NEWS BAR 應行 inews）。
 *
 * 讓道模式：歸類為其他服務（sid≠現行）或未歸類嘅寬鬆 link 讓路，
 * 確保共享輪播路由喺寬鬆語義下仍能按現行服務分岔。data≠0 精確
 * 匹配（標準 if-else 階梯）不受影響 —— 讓道只作用於寬鬆分支。
 *
 * v2.9.29：掃描範圍擴闊 —— 舊版收集「現行＋佇列待處理 TestEvent
 * 之源變數」，局限於 FIFO 競逐模型。配合 TestVariable 即報即分發
 * （mheg5_actions.c v2.9.29），路由器首個測試（如 1882）分發時，
 * 後續測試（1883/1885）尚未入佇列 → 舊邏輯仲裁唔生效 → 682 錯誤
 * 先 fire（sid=83 時直插 ch85）。新邏輯：只要場景＋app 內存在任一
 * 啟用中寬鬆 TestEvent link（帶具體源）其 TransitionTo 歸類==現行
 * sid → 讓道模式生效。路由場景（svr/105.m）行為不變；股票場景
 * （inews/s/100.m —— listener links 無 TransitionTo → 永遠歸類 -1）
 * 仲裁唔生效 → armed-listener 照常 fire（恒指鏈）。 */
static int route_arbit_active(m5engine_t *eng, m5object_t *cur_src)
{
    if (!eng || eng->route_count <= 0 || !eng->svc_sid_set) return 0;
    (void)cur_src;                    /* v2.9.29：源參數退役（全場掃描） */

    /* 掃描啟用中 links：寬鬆 TestEvent 條件（無 data 或 data=0）＋
     * 具體源 → TransitionTo 目標歸類 == 現行 sid？ */
    m5group_t *groups[2] = { eng->scene, eng->app };
    for (int gi = 0; gi < 2; gi++) {
        m5group_t *g = groups[gi];
        if (!g) continue;
        for (uint32_t i = 0; i < g->obj_count; i++) {
            m5object_t *o = g->objs[i];
            if (o->cls != MHEG5_CLS_LINK || !o->initially_active) continue;
            for (m5link_cond_node_t *cn = o->u.link.conds; cn; cn = cn->next) {
                if (cn->cond.event_type != MHEG5_EVT_TEST_EVENT) continue;
                if (cn->cond.has_data && cn->cond.data_int != 0) continue;
                if (cn->cond.src_num <= 0) continue;   /* 任意源 — 非路由分岔 */
                if (link_route_sid_of(eng, o) == (int)eng->svc_sid)
                    return 1;                          /* 現行服務之 link 在場 → 讓道 */
            }
        }
    }
    return 0;
}

int mheg5_process_events(m5engine_t *eng)
{
    int dirty = 0;
    int guard = 0;
    while (eng->evq_head && guard++ < 512) {
        /* 取出 */
        m5event_t *ev = eng->evq_head;
        eng->evq_head = ev->next;
        if (!eng->evq_head) eng->evq_tail = NULL;

        /* v2.9.28：TestEvent 服務路由仲裁預算（每事件計一次） */
        int is_test_evt = (ev->event_type == MHEG5_EVT_TEST_EVENT);
        int arbit = is_test_evt ? route_arbit_active(eng, ev->source) : 0;

        /* v2.9.28：TestEvent 兩段式匹配 —— 精確臂（條件 data≠0）優先；
         * 寬鬆臂（data=0／無 data）僅喺同事件無任何精確 link 命中時先
         * fire。修復 v2.9.27 遺留缺陷：flag.m 型 if-else 真假雙臂場景
         * （真臂 data=1／假臂 data=0）喺寬鬆語義下同一事件兩臂齊 fire
         * —— 假臂 TransitionTo 覆寫真臂路由（原版 v2.9.27 對
         * fixtures23 T5 實測重現：E(1885,1) 令 685 真臂＋682 假臂先後
         * fire，最終錯落 inews）。非 TestEvent 事件（UserInput 等）
         * 單段式照舊 —— 多 link 同 fire 行為不變（零回歸）。 */
        int fired_precise = 0;
        int passes = is_test_evt ? 2 : 1;
        for (int pass = 0; pass < passes; pass++) {
            if (pass == 1 && fired_precise) break;      /* 精確已命中 —— 寬鬆讓路 */

            /* 掃描 Application + Scene 群組內所有啟用中 Link */
            m5group_t *groups[2] = { eng->scene, eng->app };
            for (int gi = 0; gi < 2; gi++) {
                m5group_t *g = groups[gi];
                if (!g) continue;
                for (uint32_t i = 0; i < g->obj_count; i++) {
                    m5object_t *o = g->objs[i];
                    if (o->cls != MHEG5_CLS_LINK || !o->initially_active) continue;
                    for (m5link_cond_node_t *cn = o->u.link.conds; cn; cn = cn->next) {
                        if (!cond_match(eng, o->owner, &cn->cond, ev->source,
                                        ev->event_type, ev->data_int))
                            continue;
                        /* v2.9.28：TestEvent 分段 —— 精確（data≠0）only
                         * pass 0；寬鬆 only pass 1（非 TestEvent 兩段
                         * 皆可）。 */
                        int precise_cond = (is_test_evt && cn->cond.has_data
                                            && cn->cond.data_int != 0);
                        if (precise_cond != (pass == 0) && is_test_evt) continue;
                        /* v2.9.28：讓道模式 —— 寬鬆 TestEvent link 競逐時，
                         * 歸類為其他服務／未歸類嘅 link 不 fire，留路畀
                         * 歸類==現行 sid 嘅 link（其事件緊隨處理）。 */
                        if (arbit && link_route_sid_of(eng, o) != (int)eng->svc_sid) {
                            m5_log(eng, 2,
                                   "link %d 服務路由讓道（TestEvent 競逐 — "
                                   "目標非現行 sid=%d 之 app；不 fire）",
                                   o->obj_num, eng->svc_sid);
                            break;
                        }
                        /* 命中 → 執行 Link 動作 */
                        m5_log(eng, 2, "link %d fired (evt %d)", /* v2.9.13 升 info — 黑屏診斷關鍵 */
                               o->obj_num, ev->event_type);
                        /* v2.9.39：UserInput 消費旗標 —— 供 Java 層
                         * 「receiver 層紅鍵語義」fallback 判定（零消費
                         * → 重啟互動服務）。 */
                        if (ev->event_type == MHEG5_EVT_USER_INPUT)
                            eng->last_userinput_fired = 1;
                        if (precise_cond) fired_precise = 1;
                        if (o->u.link.actions) {
                            /* v2.9.28：TestEvent 路由 link 動作執行期間標記
                             * 服務上下文 —— 裸相對路徑 TransitionTo 以現行
                             * 服務 app 目錄優先解析（transition_to_ex）。 */
                            int was_ctx = eng->route_ctx_active;
                            if (is_test_evt)
                                eng->route_ctx_active = 1;
                            dirty |= mheg5_run_actions(eng, o->u.link.actions);
                            eng->route_ctx_active = was_ctx;
                        }
                        break;
                    }
                }
            }
            /* 場景切換中 —— 本事件餘下 link 唔好再 fire（場景將卸載） */
            if (eng->transitioning) break;
        }
        free(ev);
        /* 場景切換中 → 丟棄殘餘事件（v2.9.41：app 級事件源保留 ——
         * 舊版連 app 範圍 link 應收嘅事件一齊丟（獨立審計 P0-4）：
         * app 唔會隨場景卸載，佢嘅事件冇理由陪葬。源無 owner
         * （引擎級/虛擬 timer）同樣保留。） */
        if (eng->transitioning) {
            /* v2.9.65：type-pun 消除 —— 舊版對全部事件源直讀
             * m5object_t::owner，但群組級源實為 (m5object_t*)m5group_t
             * cast（佈局錯配 = 未定義行為）。改以 raise 時 src_is_group
             * 標記分流：群組源比對指針（== 現行場景群組者清）、物件源
             * 才安全讀 owner（語義與舊版一致：app 級／引擎級事件留低）。 */
            m5event_t **pp = &eng->evq_head;
            while (*pp) {
                m5event_t *e = *pp;
                int from_scene = 0;
                if (e->src_is_group)
                    from_scene = (e->source == (m5object_t *)eng->scene);
                else if (e->source)
                    from_scene = (e->source->owner == eng->scene);
                if (from_scene) {
                    *pp = e->next;
                    free(e);
                } else {
                    pp = &e->next;
                }
            }
            eng->evq_tail = NULL;
            for (m5event_t *e = eng->evq_head; e; e = e->next)
                eng->evq_tail = e;
            break;
        }
    }
    return dirty;
}

void mheg5_links_activate(m5engine_t *eng, m5group_t *g)
{
    (void)eng;
    if (!g) return;
    /* v2.9.19：重啟用還原 decode 時 InitiallyActive 快照 —— 舊版 no-op：
     * 場景停用（links_deactivate 全清 0）後 TransitionTo 返同場景（LRU
     * 快取命中）→ link 全滅＝「返過去的場景控制不到」隱性根因。 */
    for (uint32_t i = 0; i < g->obj_count; i++) {
        m5object_t *o = g->objs[i];
        if (o->cls == MHEG5_CLS_LINK)
            o->initially_active = o->u.link.initial_active;
    }
}

void mheg5_links_deactivate(m5engine_t *eng, m5group_t *g)
{
    (void)eng;
    if (!g) return;
    for (uint32_t i = 0; i < g->obj_count; i++) {
        if (g->objs[i]->cls == MHEG5_CLS_LINK) g->objs[i]->initially_active = 0;
    }
}
