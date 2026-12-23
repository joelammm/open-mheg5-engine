/*
 * mheg5_actions.c — MHEG-5 基本動作解譯器
 * ==========================================
 * 實作 UK MHEG Profile (ETSI ES 202 184 / ISO 13522-5) 核心動作集。
 * 對應 MHEG-5 標準引擎之 ActionClass 處理模組。
 */
#include "mheg5_actions.h"
#include "mheg5_engine.h"
#include "mheg5_events.h"
#include "mheg5_render.h"
#include <stdio.h>
#include <string.h>

/* ---------- 參數求值 ---------- */
static int64_t val_int(const m5val_t *v)
{
    if (!v) return 0;
    switch (v->kind) {
    default:
        return v->i;
    }
}

/* v2.9.23：間接值解值 —— :GInteger :IndirectRef n（val_from_node 保留
 * kind=INDIRECT＋obj_num）→ 求值一刻解到所指變數現值（IntVar/BoolVar）。
 * 舊版 val_int 對間接引用攞 obj_num 當常數 → TestVariable 比較值／
 * 算術運算元指向變數時全錯。非間接 kind 照舊回字面值。 */
static int64_t val_int_r(m5engine_t *eng, const m5val_t *v)
{
    if (!v) return 0;
    if (v->kind != M5_VAL_INDIRECT && v->kind != M5_VAL_OBJREF)
        return v->i;
    m5object_t *src = mheg5_val_obj(eng, v);
    if (!src) return v->i;                 /* 解唔到 → 退化字面值（容錯） */
    if (src->cls == MHEG5_CLS_INTVAR) return src->u.var.v_int;
    if (src->cls == MHEG5_CLS_BOOLVAR) return src->u.var.v_bool ? 1 : 0;
    return v->i;
}

/* v2.9.43：octets 十進字串 → int64（帶符號；前導空白容錯）。
 * 用途：①TestVariable 比較值 g-octets（TVB 編碼器將數字比較值編成
 * 十進字串 OCTET —— "-1"/"6"）；②TestVariable OctVar 目標現值
 * （link 1020 動作[20]-[22] 將 SES 位置游標字串化寫入比較 OctVar）。
 * 非數字內容 → 0（容錯，維持舊版行為）。 */
static int64_t octets_to_int(const uint8_t *s, uint32_t len)
{
    if (!s || len == 0) return 0;
    uint32_t i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    int neg = 0;
    if (i < len && (s[i] == '-' || s[i] == '+')) {
        neg = (s[i] == '-');
        i++;
    }
    int64_t v = 0;
    uint32_t digits = 0;
    for (; i < len && s[i] >= '0' && s[i] <= '9'; i++) {
        if (v < (INT64_MAX - 9) / 10) v = v * 10 + (s[i] - '0');
        digits++;
    }
    if (digits == 0) return 0;              /* 無數字 → 容錯 0 */
    return neg ? -v : v;
}

/* 前置宣告（定義於後） */
static int var_set_int(m5object_t *var, int64_t v);

/* v2.9.20：變數寫入（含變更偵測）→ TestEvent 通知。
 * 回傳 1 = 值有變（caller 已 var_changed）。Job 0 根因對症：
 * 真流 svr/105.m links 682/683/685 以 TestEvent(src=1882/1883/1885)
 * → TransitionTo 推進；舊版 SetVariable 悄悄寫入不報事件 → 反應鏈
 * 全斷 → 場景卡死空白（「連 MHEG5 也壞了」）。 */
static int var_write_int(m5engine_t *eng, m5object_t *var, int64_t v)
{
    if (!var) return 0;
    int changed = 0;
    switch (var->cls) {
    case MHEG5_CLS_INTVAR:
        changed = (var->u.var.v_int != v);
        var->u.var.v_int = v;
        break;
    case MHEG5_CLS_BOOLVAR:
        changed = (var->u.var.v_bool != (v != 0));
        var->u.var.v_bool = (v != 0);
        break;
    default:
        changed = var_set_int(var, v);
        break;
    }
    if (changed) mheg5_var_changed(eng, var);
    return changed;
}

/* 延遲解析: 參數 → 物件 (via 引擎) */
static m5object_t *val_obj(m5engine_t *eng, const m5val_t *v)
{
    return mheg5_val_obj(eng, v);
}

/* 變數寫入（原始值形式 — 回傳 1 = 有變） */
static int var_set_int(m5object_t *var, int64_t v)
{
    if (!var) return 0;
    int changed = 0;
    switch (var->cls) {
    case MHEG5_CLS_INTVAR:
        changed = (var->u.var.v_int != v);
        var->u.var.v_int = v;
        break;
    case MHEG5_CLS_BOOLVAR:
        changed = (var->u.var.v_bool != (v != 0));
        var->u.var.v_bool = (v != 0);
        break;
    case MHEG5_CLS_OCTVAR:
        if (!var->u.var.v_octets) break;
        {
            char tmp[32];
            int n = snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
            if (n > (int)sizeof(tmp)) n = (int)sizeof(tmp) - 1;
            /* v2.9.29：cap 取 v_oct_cap（容量），非 v_oct_len（現值）
             * v2.9.65：全檔統一「容量 = v_oct_cap 可用位元組，緩衝
             * 實配 cap+1（結尾 NUL）」慣例 —— 各分配點（[67] 解碼
             * alen+1／var_write_octets 懶分配與增長 ncap+1／Append
             * cur+add2+1）一律 +1，本處與 READPERSISTENT 以 n ≤ cap
             * 截斷後寫 v_octets[n]=0 常在界內（舊版 var_write_octets
             * 懶分配/增長配 ncap 而 cap=ncap → n==cap 時 [cap]=0 踐界
             * 1 byte —— audit P2）。 */
            uint32_t cap = var->u.var.v_oct_cap
                           ? var->u.var.v_oct_cap
                           : (var->u.var.v_oct_len ? var->u.var.v_oct_len : 16);
            if ((uint32_t)n > cap) n = (int)cap;
            changed = (memcmp(var->u.var.v_octets, tmp, (size_t)n) != 0 ||
                       var->u.var.v_octets[n] != 0);
            memcpy(var->u.var.v_octets, tmp, (size_t)n);
            var->u.var.v_octets[n] = 0;
            var->u.var.v_oct_len = (uint32_t)n;
        }
        break;
    default: break;
    }
    return changed;
}

/* OctVar 位元組串寫入（v2.9.29：容量不足時 pool 重配增長；v2.9.41：
 * [67] 缺席之 OctVar 懶分配）→ 有變回 1（caller var_changed） */
static int var_write_octets(m5engine_t *eng, m5object_t *var,
                            const uint8_t *src, uint32_t n)
{
    if (!var || var->cls != MHEG5_CLS_OCTVAR || !src) return 0;
    /* v2.9.41：懶分配 —— 無 :OriginalValue 之 OctVar（v_octets==NULL）
     * 舊版靜默 no-op（獨立審計 P1-7）：GetTextData/SetData 回寫全部
     * 跳過 → 八欄永空（1016 fire 咗都冇字嘅後半病）。 */
    if (!var->u.var.v_octets) {
        m5group_t *g = var->owner;
        if (!g) return 0;
        uint32_t ncap = n + 4096;
        /* v2.9.65：ncap+1 —— 統一「容量 = v_oct_cap，實配 cap+1
         * （結尾 NUL）」慣例；舊版配 ncap 而 cap=ncap，其後 n==cap
         * 寫 v_octets[cap]=0 踐界 1 byte（audit P2）。 */
        uint8_t *nb = (uint8_t *)m5_pool_alloc(&g->pool, ncap + 1);
        if (!nb) return 0;
        var->u.var.v_octets = nb;
        var->u.var.v_oct_cap = ncap;
        var->u.var.v_oct_len = 0;
        var->u.var.v_octets[0] = 0;
    }
    uint32_t cap = var->u.var.v_oct_cap ? var->u.var.v_oct_cap
                    : (var->u.var.v_oct_len ? var->u.var.v_oct_len : 16);
    if (n > cap) {
        /* v2.9.29：超出容量 —— 池内重配（零截斷）。舊版硬截至 cap
         * （GETTEXTDATA 抽 2048B 輪播股票資料 → 跌剩初始長度）。
         * v2.9.34：遲滯增長（cap = n + 4096）—— 直播資料反覆重灌
         * 下尺寸微升微跌（217003↔217009）會令 pool 每次微增長新
         * 區塊（64KB/塊）無限添食；+4KB 餘裕令增長步數有界。 */
        m5group_t *g = var->owner;
        if (!g) return 0;
        uint32_t ncap = n + 4096;
        /* v2.9.65：ncap+1 —— 同上（容量/實配 +1 結尾 NUL 統一慣例）。 */
        uint8_t *nb = (uint8_t *)m5_pool_alloc(&g->pool, ncap + 1);
        if (!nb) return 0;
        memcpy(nb, src, n);
        nb[n] = 0;
        var->u.var.v_octets = nb;
        var->u.var.v_oct_cap = ncap;
        var->u.var.v_oct_len = n;
        mheg5_var_changed(eng, var);
        return 1;
    }
    int changed = (memcmp(var->u.var.v_octets, src, (size_t)n) != 0 ||
                   var->u.var.v_octets[n] != 0);
    memcpy(var->u.var.v_octets, src, (size_t)n);
    var->u.var.v_octets[n] = 0;
    var->u.var.v_oct_len = n;
    if (changed) mheg5_var_changed(eng, var);
    return changed;
}

/* v2.9.22：:GSI（GetServiceInfo）居民程式 —— 服務識別路由斷鏈修復。
 * ==================================================================
 * 真流實證（2026-09-20 23:37/23:38 兩個真機 session，v2.9.21）：
 *   boot a → svr/105.m（TVB 共享路由場景）→ link 601 6 組
 *   Call(:GSI, item 1500, SEQ{[99]"rec://svc/cur", [98]{[108] 結果變數}})
 *   → SetVariable/TestVariable 比較 → links 682/683/685
 *   （TestEvent src=1882/1883/1885）→ TransitionTo 各自 app。
 *
 * 舊版 :GSI「未實作—容錯略過」→ 結果變數全空 → 兩台（sid 0x52 TVB
 * Plus／0x53 無綫新聞）跌入同一條路由 → 用戶實報：「無綫新聞臺開啟
 * MHEG 識別 TVB Plus，相反亦然」。
 *
 * 修復語義（雙形式容錯）：
 *   ① 服務參考帶具體編號（"rec://svc/82" 等）→ 回寫比對旗標
 *      （1 = 現行服務就係佢／0 = 唔係）；
 *   ② 服務參考 = "rec://svc/cur"（現行，真流 call₁ 實證）→ 回寫
 *      現行服務識別值 sid —— app 自家嘅 TestVariable 比較鏈分岔
 *      （sid 於本 mux 恰與台號一致：82 TVB Plus／83 新聞台）。
 *   結果回寫 [226]/[236] 結果變數 —— v2.9.23 起 TestVariable 測試
 *   即報 TestEvent（EventData＝結果），路由鏈由測試事件接力。 */
static void run_resident_gsi(m5engine_t *eng, m5object_t *res, m5action_t *a)
{
    int64_t item = val_int(&a->p[0]);
    const char *svc = a->svc_ref;

    /* 服務參考尾段編號：
     *   - "dvb://onid.tsid.sid"（ETSI DVB URI，sid 為 16 進制，如 52=82 / 53=83 / 55=85）
     *   - "rec://svc/NN"（十進制服務號） */
    int64_t svc_num = -1;
    if (strncmp(svc, "dvb://", 6) == 0) {
        const char *dot = strrchr(svc + 6, '.');
        if (dot && dot[1]) {
            char *endp = NULL;
            long v = strtol(dot + 1, &endp, 16);
            if (endp && endp != dot + 1 && v > 0) svc_num = (int64_t)v;
        }
    } else {
        size_t l = a->svc_ref[0] ? strlen(svc) : 0;
        size_t i = l;
        while (i > 0 && svc[i - 1] >= '0' && svc[i - 1] <= '9') i--;
        if (i < l && l - i <= 9) {
            int64_t v = 0;
            for (size_t k = i; k < l; k++) v = v * 10 + (svc[k] - '0');
            if (v > 0) svc_num = v;
        }
    }

    if (!eng->svc_sid_set) {
        m5_log(eng, 2,
               "call GSI 物件=%d item=%lld svc='%s'（服務資訊未注入 — "
               "Java 層 setServiceInfo；容錯略過）",
               res->obj_num, (long long)item,
               svc[0] ? svc : "(無參考)");
        return;
    }

    int64_t value;
    if (svc_num > 0)
        /* ① 具體服務參考（"rec://svc/NN"）→ 比對旗標 */
        value = (svc_num == (int64_t)eng->svc_sid) ? 1 : 0;
    else
        /* ② "cur" 無前綴編號 → 識別值直寫（app 自家比較鏈接手） */
        value = (int64_t)eng->svc_sid;

    if (a->res_var_count == 0) {
        m5_log(eng, 2,
               "call GSI 物件=%d item=%lld svc='%s' → %lld（[226]/[236] 結果"
               "變數缺失 — 參數結構未解出；容錯略過）",
               res->obj_num, (long long)item,
               svc[0] ? svc : "(無參考)", (long long)value);
        return;
    }

    for (int i = 0; i < a->res_var_count; i++) {
        m5object_t *var = mheg5_lookup(eng, a->res_vars[i], NULL, 0);
        if (!var) {
            m5_log(eng, 2, "call GSI：結果變數 %d 不在場景（容錯略過）",
                   (int)a->res_vars[i]);
            continue;
        }
        var_write_int(eng, var, value);
        m5_log(eng, 2,
               "call GSI 物件=%d item=%lld svc='%s' sid=%d → 變數 %d ← %lld",
               res->obj_num, (long long)item,
               svc[0] ? svc : "(無參考)", eng->svc_sid,
               (int)a->res_vars[i], (long long)value);
    }
}

/* v2.9.43：:SES 居民程式 —— Search & Extract Substring。
 * 真流語義（ch83 inews / ch85 s/100.m link 1020 7 連 CALL 位元組級重構）：
 *   SES(旗標變數, 資料變數, 位置, 定界字串, 輸出欄位變數, 輸出位置變數)
 * 喺資料 OctVar 之 octets 內、自「位置」（1-based；≤1 從頭）起搵定界
 * 字串：
 *   搵到 → 輸出欄位 ← data[位置..匹配前)、輸出位置 ← 匹配尾之 1-based
 *           位置（下一個呼叫 from 即啱啱跳過定界）、旗標 ← true
 *   搵唔到 → 輸出欄位 ← 空、輸出位置 ← -1、旗標 ← false
 * 八欄報價用法：①VAR704 鍵（"@F"+代碼+"|"，link 515 SELECT 時
 * APPEND 拼製）定位記錄；②③「|」逐欄切 field → SETDATA 八欄。
 * 失敗路徑：位置 -1 經 SETVARIABLE 寫入 39999 等比較 OctVar →
 * TESTVARIABLE(≠"-1") 分枝 → 「找不到資料」Text（場景 hex 實證）。 */
static void run_resident_ses(m5engine_t *eng, m5object_t *res, m5action_t *a)
{
    /* 資料來源 */
    m5object_t *data_var = a->ses_data_var
        ? mheg5_lookup(eng, a->ses_data_var, NULL, 0) : NULL;
    if (!data_var || data_var->cls != MHEG5_CLS_OCTVAR ||
        !data_var->u.var.v_octets) {
        m5_log(eng, 2,
               "call SES 物件=%d 資料變數 %d 缺席/空（容錯敗 → pos=-1）",
               res->obj_num, (int)a->ses_data_var);
        goto fail;
    }
    const uint8_t *data = data_var->u.var.v_octets;
    uint32_t dlen = data_var->u.var.v_oct_len;

    /* 位置：間接變數現值或字面（1-based；≤1 視為從頭） */
    int64_t pos = a->ses_pos_var;
    if (a->ses_pos_var) {
        m5object_t *pv = mheg5_lookup(eng, a->ses_pos_var, NULL, 0);
        if (pv && pv->cls == MHEG5_CLS_INTVAR) pos = pv->u.var.v_int;
        else if (pv && pv->cls == MHEG5_CLS_BOOLVAR) pos = pv->u.var.v_bool;
        else pos = a->ses_pos_lit;
    } else {
        pos = a->ses_pos_lit;
    }
    /* v2.9.43（夾具實證修訂）：pos<0＝上游失敗游標（-1）—— 直接
     * 傳播失敗；clamp 返頭會令後續呼叫「奇蹟復活」由頭重抽 → 垃圾
     * 欄位＋最終游標 >0 → TESTVARIABLE(≠-1) 失敗分枝全錯。 */
    if (pos < 0) {
        m5_log(eng, 2,
               "call SES 物件=%d 位置=%lld（上游 -1 游標 → 傳播失敗）",
               res->obj_num, (long long)pos);
        goto fail;
    }
    if (pos < 1) pos = 1;
    uint32_t off = (uint64_t)pos - 1 <= dlen ? (uint32_t)(pos - 1) : dlen;

    /* 定界字串：字面（"|"）或變數（±gid —— 704 鍵喺 app 群組） */
    const uint8_t *needle = (const uint8_t *)a->ses_search_lit;
    uint32_t nlen = (uint32_t)strlen(a->ses_search_lit);
    char varname[32];
    if (a->ses_search_var) {
        m5object_t *sv = mheg5_lookup(eng, a->ses_search_var,
                                      a->ses_search_gid, a->ses_search_gid_len);
        if (!sv && a->ses_search_gid_len)
            sv = mheg5_lookup(eng, a->ses_search_var, NULL, 0);
        if (!sv || sv->cls != MHEG5_CLS_OCTVAR || !sv->u.var.v_octets) {
            snprintf(varname, sizeof(varname), "變數 %d", (int)a->ses_search_var);
            m5_log(eng, 2,
                   "call SES 物件=%d 定界%s 缺席/空（容錯敗 → pos=-1）",
                   res->obj_num, varname);
            goto fail;
        }
        needle = sv->u.var.v_octets;
        nlen = sv->u.var.v_oct_len;
    }
    if (nlen == 0) {
        m5_log(eng, 2, "call SES 物件=%d 定界空串（容錯敗 → pos=-1）",
               res->obj_num);
        goto fail;
    }

    /* 搜尋（二進制安全子串搜尋） */
    const uint8_t *found = NULL;
    if (nlen <= dlen && off <= dlen - nlen) {
        for (const uint8_t *p = data + off;
             p + nlen <= data + dlen; p++) {
            if (p[0] == needle[0] && memcmp(p, needle, nlen) == 0) {
                found = p;
                break;
            }
        }
    }

    m5object_t *out_var = a->ses_out_var
        ? mheg5_lookup(eng, a->ses_out_var, NULL, 0) : NULL;
    m5object_t *outpos_var = a->ses_outpos_var
        ? mheg5_lookup(eng, a->ses_outpos_var, NULL, 0) : NULL;
    m5object_t *flag_var = a->ses_flag_var
        ? mheg5_lookup(eng, a->ses_flag_var, NULL, 0) : NULL;

    if (found) {
        if (out_var && out_var->cls == MHEG5_CLS_OCTVAR)
            (void)var_write_octets(eng, out_var, data + off,
                                   (uint32_t)(found - (data + off)));
        if (outpos_var)
            (void)var_write_int(eng, outpos_var,
                                (int64_t)(found - data) + (int64_t)nlen + 1);
        if (flag_var)
            (void)var_write_int(eng, flag_var, 1);
        m5_log(eng, 2,
               "call SES 物件=%d 資料=%uB 位置=%lld 定界[%uB] → "
               "欄位 var %d ← %uB、位置 var %d ← %lld、旗標 var %d ← 1",
               res->obj_num, dlen, (long long)pos, nlen,
               (int)a->ses_out_var, (uint32_t)(found - (data + off)),
               (int)a->ses_outpos_var,
               (long long)((int64_t)(found - data) + (int64_t)nlen + 1),
               (int)a->ses_flag_var);
        return;
    }

    m5_log(eng, 2,
           "call SES 物件=%d 資料=%uB 位置=%lld 定界[%uB] → "
           "唔中（pos=-1）",
           res->obj_num, dlen, (long long)pos, nlen);

fail:
    if (a->ses_out_var) {
        m5object_t *ov = mheg5_lookup(eng, a->ses_out_var, NULL, 0);
        if (ov && ov->cls == MHEG5_CLS_OCTVAR)
            (void)var_write_octets(eng, ov, (const uint8_t *)"", 0);
    }
    if (a->ses_outpos_var) {
        m5object_t *opv = mheg5_lookup(eng, a->ses_outpos_var, NULL, 0);
        if (opv) (void)var_write_int(eng, opv, -1);
    }
    if (a->ses_flag_var) {
        m5object_t *fv = mheg5_lookup(eng, a->ses_flag_var, NULL, 0);
        if (fv) (void)var_write_int(eng, fv, 0);
    }
}

/* ---------- 動作執行主體 ---------- */
int mheg5_run_action(m5engine_t *eng, m5action_t *a)
{
    if (!a) return 0;
    int dirty = 0;
    m5object_t *t = mheg5_action_target(eng, a);

    /* v2.9.41：target_num==0（群組本身）寫欄位動作統一守衛（獨立審計
     * P1-6）—— 舊版 SETPOSITION/SETBOXSIZE/MOVE/SETTRANSPARENCY/
     * SETLINEWIDTH 等直寫 t->box/…（t 實為群組指標 type-punning）→
     * 寫壞 m5group_t 記憶體。ACTIVATE/DEACTIVATE 早有零號守衛照舊。 */
    if (t && a->target_num == 0) {
        switch (a->tag) {
        case MHEG5_ACT_SETPOSITION:
        case MHEG5_ACT_SETBOXSIZE:
        case MHEG5_ACT_MOVE:
        case MHEG5_ACT_MOVETO:
        case MHEG5_ACT_SETTRANSPARENCY:
        case MHEG5_ACT_SETLINEWIDTH:
        case MHEG5_ACT_SETLINESTYLE:
        case MHEG5_ACT_SETFILLCOLOUR:
        case MHEG5_ACT_SETLINECOLOUR:
        case MHEG5_ACT_SETCURSORPOSITION:
        case MHEG5_ACT_SETENTRYPOINT:
            m5_log(eng, 3,
                   "動作 %d 目標=群組本身 —— 跳過（防寫壞群組記憶體）",
                   a->tag);
            return 0;
        default:
            break;
        }
    }

    switch (a->tag) {
    /* ---- 可見性/狀態 ---- */
    case MHEG5_ACT_ACTIVATE:
        /* v2.9.20：target_num==0（群組本身）跳過 —— group 結構與
         * m5object 佈局不同，直寫欄位會踩壞群組記憶體；且場景啟用
         * 一路由 activate_scene 負責（否則 evt=305 link 重觸發循環）。 */
        if (t && a->target_num != 0) {
            t->is_activated = 1;
            t->is_running = 1;
            if (t->cls == MHEG5_CLS_LINK) t->initially_active = 1;
            /* v2.9.35：ACTIVATE → 可用（MHEG-5：可見物件可用＝顯示）。
             * 舊版唔更新 is_available → 動態顯示（Activate 隱藏物件）
             * 失效 —— 配合渲染層可用性過濾先真正生效。 */
            t->is_available = 1;
            /* v2.9.20：進入 running → IsRunning（源=目標物件）。
             * 真流 svr/105.m 實證：link 602 條件 evt=305 src=602
             * （自身 IsRunning）—— 唯一合理觸發源係 link 601 效果
             * 末端 [115] ACTIVATE(602)：「喚醒 + 自報 running」手動
             * 觸發模式。舊版 ACTIVATE 不報事件 → link 602 永不觸發
             * → 3 組 TestVariable（路由分發）全滅。 */
            m5_log(eng, 3, "ACTIVATE 物件=%d → IsRunning", t->obj_num);
            mheg5_raise_event(eng, t, MHEG5_EVT_IS_RUNNING, 0);
        }
        break;
    case MHEG5_ACT_DEACTIVATE:
        if (t && a->target_num != 0) {
            if (t->cls == MHEG5_CLS_LINK) t->initially_active = 0;
            t->is_activated = 0;
            t->is_running = 0;
            /* v2.9.35：DEACTIVATE → 不可用（隱藏 —— MHEG-5 顯示語義）。
             * Link 嘅 is_available 唔參與渲染/事件路徑（links 用
             * initially_active），寫埋無害。 */
            t->is_available = 0;
            /* v2.9.38：焦點列表被停用 → 釋放互動焦點 */
            if (eng->focus_list == t) eng->focus_list = NULL;
        }
        break;

    /* ---- 位置/尺寸 ---- */
    case MHEG5_ACT_SETPOSITION:
        if (t) {
            t->box.x = (m5pos_t)val_int(&a->p[0]);
            t->box.y = (m5pos_t)val_int(&a->p[1]);
            dirty = 1;
        }
        break;
    case MHEG5_ACT_SETBOXSIZE:
        if (t) {
            t->box.w = (m5pos_t)val_int(&a->p[0]);
            t->box.h = (m5pos_t)val_int(&a->p[1]);
            dirty = 1;
        }
        break;
    case MHEG5_ACT_MOVE:
    case MHEG5_ACT_MOVETO:
        if (t) {
            if (a->tag == MHEG5_ACT_MOVE) {
                t->box.x += (m5pos_t)val_int(&a->p[0]);
                t->box.y += (m5pos_t)val_int(&a->p[1]);
            } else {
                t->box.x = (m5pos_t)val_int(&a->p[0]);
                t->box.y = (m5pos_t)val_int(&a->p[1]);
            }
            dirty = 1;
        }
        break;

    /* ---- 堆疊順序 ---- */
    case MHEG5_ACT_BRINGTOFRONT:
        if (t && t->owner) { mheg5_stack_to_front(t->owner, t); dirty = 1; }
        break;
    case MHEG5_ACT_SENDTOBACK:
        if (t && t->owner) { mheg5_stack_to_back(t->owner, t); dirty = 1; }
        break;
    case MHEG5_ACT_PUTBEFORE: {
        m5object_t *ref = val_obj(eng, &a->p[0]);
        /* v2.9.65（audit P2）：跨群組守衛 —— ref 屬另一群組時其
         * stack_node 串喺另一群組之 display_stack，直 put 會把兩條
         * 雙鏈交駁（遍歷即崩/重複計數）。 */
        if (t && ref && t->owner && ref->owner == t->owner) {
            mheg5_stack_put_before(t->owner, t, ref);
            dirty = 1;
        } else if (t && ref) {
            m5_log(eng, 3, "PutBefore ref 跨群組 — 跳過（防雙鏈交駁）");
        }
        break;
    }
    case MHEG5_ACT_PUTBEHIND: {
        m5object_t *ref = val_obj(eng, &a->p[0]);
        /* v2.9.65：跨群組守衛 —— 同 PutBefore。 */
        if (t && ref && t->owner && ref->owner == t->owner) {
            mheg5_stack_put_behind(t->owner, t, ref);
            dirty = 1;
        } else if (t && ref) {
            m5_log(eng, 3, "PutBehind ref 跨群組 — 跳過（防雙鏈交駁）");
        }
        break;
    }

    /* ---- 透明度/色彩 ---- */
    case MHEG5_ACT_SETTRANSPARENCY:
        if (t) { t->transparency = (int)val_int(&a->p[0]); dirty = 1; }
        break;
    case MHEG5_ACT_SETFILLCOLOUR:
        if (t && (t->cls == MHEG5_CLS_RECTANGLE || t->cls == MHEG5_CLS_LINE ||
                  t->cls == MHEG5_CLS_DYNLINEART)) {
            t->u.shape.fill_colour = a->p[0].kind ? a->p[0].colour : t->u.shape.fill_colour;
            dirty = 1;
        }
        break;
    case MHEG5_ACT_SETLINECOLOUR:
        if (t && (t->cls == MHEG5_CLS_RECTANGLE || t->cls == MHEG5_CLS_LINE ||
                  t->cls == MHEG5_CLS_DYNLINEART)) {
            t->u.shape.line_colour = a->p[0].kind ? a->p[0].colour : t->u.shape.line_colour;
            dirty = 1;
        }
        break;
    case MHEG5_ACT_SETLINEWIDTH:
        if (t && (t->cls == MHEG5_CLS_RECTANGLE || t->cls == MHEG5_CLS_LINE ||
                  t->cls == MHEG5_CLS_DYNLINEART)) {
            t->u.shape.line_width = (int32_t)val_int(&a->p[0]); dirty = 1;
        }
        break;
    case MHEG5_ACT_SETLINESTYLE:
        if (t && (t->cls == MHEG5_CLS_RECTANGLE || t->cls == MHEG5_CLS_LINE ||
                  t->cls == MHEG5_CLS_DYNLINEART)) {
            t->u.shape.line_style = (int)val_int(&a->p[0]); dirty = 1;
        }
        break;
    case MHEG5_ACT_SETTEXTCOLOUR:
        if (t && a->p[0].kind == M5_VAL_COLOUR) {
            if (t->cls == MHEG5_CLS_TEXT || t->cls == MHEG5_CLS_ENTRYFIELD ||
                t->cls == MHEG5_CLS_HYPERTEXT) {
                t->u.text.text_colour = a->p[0].colour; dirty = 1;
            } else if (t->cls == MHEG5_CLS_PUSHBUTTON || t->cls == MHEG5_CLS_SWITCHBUTTON) {
                t->u.button.text_colour = a->p[0].colour; dirty = 1;
            }
        }
        break;
    case MHEG5_ACT_SETBACKGROUNDCOLOUR:
        if (t && (t->cls == MHEG5_CLS_TEXT || t->cls == MHEG5_CLS_ENTRYFIELD ||
                  t->cls == MHEG5_CLS_HYPERTEXT)) {
            if (a->p[0].kind == M5_VAL_COLOUR) { t->u.text.bg_colour = a->p[0].colour; dirty = 1; }
        }
        break;
    case MHEG5_ACT_SETDESKTOPCOLOUR:
        if (eng->app && a->p[0].kind == M5_VAL_COLOUR) {
            eng->app->desktop_colour = a->p[0].colour;
            dirty = 1;
        }
        break;

    /* ---- 文字/內容 ---- */
    case MHEG5_ACT_SETDATA: {
        /* SetData(target, NewContent) — 文字內容更新
         * v2.9.34：三形式一律經 mheg5_text_set（雙軌：細内嵌/大 malloc）
         * —— 舊版直寫 entry_text（2048B 上限）令大內容形式（CONTREF
         * 大檔／長字面／大緩衝變數）硬截斷。 */
        if (t && (t->cls == MHEG5_CLS_TEXT || t->cls == MHEG5_CLS_ENTRYFIELD ||
                  t->cls == MHEG5_CLS_PUSHBUTTON || t->cls == MHEG5_CLS_HYPERTEXT)) {
            if (a->p[0].kind == M5_VAL_CONTREF && a->p[0].contref[0]) {
                /* 內容參考 → VFS 全檔讀取（v2.9.34：read_full —— 舊版
                 * 2048B 栈緩衝讀大檔必敗/截斷；直播資料更新鏈主路）
                 * v2.9.41：①nvm: 前綴容容錯（獨立審計 P1-2——舊版誤拼
                 * "DSM://nvm:x");②內容有變 → raise 303（源=目標物件）
                 * —— 直播週期 SetData 重灌後聽 303 嘅重解析鏈接力。 */
                char path[600];
                if (strncmp(a->p[0].contref, "ram:", 4) == 0 ||
                    strncmp(a->p[0].contref, "nvm:", 4) == 0 ||
                    strncmp(a->p[0].contref, "DSM:", 4) == 0 ||
                    a->p[0].contref[0] == '/') {
                    m5_strlcpy(path, a->p[0].contref, sizeof(path));
                } else {
                    snprintf(path, sizeof(path), "DSM://%s", a->p[0].contref);
                }
                const uint8_t *data = NULL; uint32_t got = 0;
                if (m5_engine_read_full(eng, path, &data, &got) == 0
                        && got > 0) {
                    if (t->cls == MHEG5_CLS_PUSHBUTTON)
                        m5_strlcpy(t->u.button.label, (char *)data,
                                   sizeof(t->u.button.label));
                    else
                        dirty |= mheg5_text_set(t, data, got);
                    t->content_ready = 1;
                    mheg5_raise_event(eng, t, MHEG5_EVT_CONTENT_AVAILABLE, 0);
                }
            } else if (a->p[0].kind == M5_VAL_OCTETS && a->p[0].octets) {
                if (t->cls == MHEG5_CLS_PUSHBUTTON)
                    m5_strlcpy(t->u.button.label, (char *)a->p[0].octets,
                               sizeof(t->u.button.label));
                else
                    dirty |= mheg5_text_set(t, a->p[0].octets,
                                            a->p[0].oct_len);
            }
            /* v2.9.29：間接變數源 —— :SetData(txt, :IndirectRef bufVar)。
             * 真流股票場景（inews/s/100.m）兩大主路：①數字鍵輸入框即時
             * 顯示（link 505-514 效果 [Append→SetData(間接)→BringToFront]，
             * 2026-09-22 真機 log 實證 link 506/507 fired 但畫面零更新
             * —— 用戶實報「股票功能即時輸入數字不能使用」）；②指數/報價
             * 欄更新（link 1020 SETDATA×5＋links 39/49/59 TestEvent 接力
             * —— 「恒生指數顯示不能使用」）。舊版僅字面 OCTETS/CONTREF
             * 兩形式 → 間接源靜靜跳過 → 兩病同源。變數現值：OctVar→
             * octets 直抄；IntVar/BoolVar→十進字串。 */
            else if (a->p[0].kind == M5_VAL_INDIRECT ||
                     a->p[0].kind == M5_VAL_OBJREF) {
                m5object_t *src = mheg5_val_obj(eng, &a->p[0]);
                const char *s = NULL;
                uint32_t s_len = 0;
                char tmp[32];
                if (src) {
                    if (src->cls == MHEG5_CLS_OCTVAR && src->u.var.v_octets) {
                        s = (const char *)src->u.var.v_octets;
                        s_len = src->u.var.v_oct_len;
                    } else if (src->cls == MHEG5_CLS_INTVAR ||
                             src->cls == MHEG5_CLS_BOOLVAR) {
                        int n = snprintf(tmp, sizeof(tmp), "%lld",
                                 (long long)(src->cls == MHEG5_CLS_INTVAR
                                     ? src->u.var.v_int
                                     : (src->u.var.v_bool ? 1 : 0)));
                        s = tmp;
                        s_len = (uint32_t)n;
                    } else if (src->cls == MHEG5_CLS_TEXT ||
                               src->cls == MHEG5_CLS_ENTRYFIELD ||
                               src->cls == MHEG5_CLS_HYPERTEXT) {  /* v2.9.37 */
                        /* v2.9.34：文字→文字間接複製（大內容照抄 ——
                         * 舊版直欄位路徑只會攞到前 2047B）*/
                        s = mheg5_text_get(src);
                        s_len = mheg5_text_len(src);
                    }
                }
                if (s) {
                    if (t->cls == MHEG5_CLS_PUSHBUTTON) {
                        uint32_t cp = s_len < sizeof(t->u.button.label) - 1
                                      ? s_len : (uint32_t)(sizeof(t->u.button.label) - 1);
                        if (cp) memcpy(t->u.button.label, s, cp);
                        t->u.button.label[cp] = 0;
                        dirty = 1;
                    } else {
                        dirty |= mheg5_text_set(t, s, s_len);
                    }
                }
            }
        }
        break;
    }
    case MHEG5_ACT_SETLABEL:
        if (t && t->cls == MHEG5_CLS_PUSHBUTTON) {
            if (a->p[0].kind == M5_VAL_OCTETS && a->p[0].octets)
                m5_strlcpy(t->u.button.label, (char *)a->p[0].octets, sizeof(t->u.button.label));
            dirty = 1;
        }
        break;
    case MHEG5_ACT_APPEND: {
        /* v2.9.20：真串接（舊版 no-op）—— pool 內重配緩衝（零溢出），
         * 上限 255B；串後值變 → TestEvent。
         * v2.9.29：三源形式 —— 字面 OCTETS（舊）／GINT·BOOL（→十進
         * 字串）／間接引用（→變數現值 octets／整數）。真流數字鍵 Append
         * 帶非字面源（整數或變數間接）時舊版靜靜跳過 → 輸入緩衝永不
         * 累積（「即時輸入數字」斷鏈另一半）。 */
        if (t && t->cls == MHEG5_CLS_OCTVAR && t->owner) {
            char tmp[32];
            const uint8_t *add = NULL;
            uint32_t add_len = 0;
            switch (a->p[0].kind) {
            case M5_VAL_OCTETS:
                add = a->p[0].octets;
                add_len = a->p[0].oct_len;
                break;
            case M5_VAL_INT:
            case M5_VAL_BOOL: {
                int n = snprintf(tmp, sizeof(tmp), "%lld",
                                 (long long)a->p[0].i);
                add = (const uint8_t *)tmp;
                add_len = (uint32_t)n;
                break;
            }
            case M5_VAL_INDIRECT:
            case M5_VAL_OBJREF: {
                m5object_t *src = mheg5_val_obj(eng, &a->p[0]);
                if (src) {
                    if (src->cls == MHEG5_CLS_OCTVAR && src->u.var.v_octets) {
                        add = src->u.var.v_octets;
                        add_len = src->u.var.v_oct_len;
                    } else if (src->cls == MHEG5_CLS_INTVAR ||
                               src->cls == MHEG5_CLS_BOOLVAR) {
                        int n = snprintf(tmp, sizeof(tmp), "%lld",
                                         (long long)(src->cls == MHEG5_CLS_INTVAR
                                             ? src->u.var.v_int
                                             : (src->u.var.v_bool ? 1 : 0)));
                        add = (const uint8_t *)tmp;
                        add_len = (uint32_t)n;
                    }
                }
                break;
            }
            default:
                break;
            }
            if (add && add_len > 0) {
                /* v2.9.41：二進制安全現值長度（獨立審計 P2-7）—— 舊版
                 * strlen 對內嵌 NUL 內容錯長。 */
                uint32_t cur = t->u.var.v_octets
                               ? t->u.var.v_oct_len : 0;
                uint32_t add2 = add_len;
                if (cur + add2 > 65536) add2 = (cur < 65536) ? 65536 - cur : 0;
                if (add2 > 0) {
                    m5group_t *g = t->owner;
                    uint8_t *nb = (uint8_t *)m5_pool_alloc(&g->pool, cur + add2 + 1);
                    if (nb) {
                        if (cur) memcpy(nb, t->u.var.v_octets, cur);
                        memcpy(nb + cur, add, add2);
                        nb[cur + add2] = 0;
                        t->u.var.v_octets = nb;
                        t->u.var.v_oct_len = cur + add2;
                        if (t->u.var.v_oct_cap < cur + add2)
                            t->u.var.v_oct_cap = cur + add2;
                        mheg5_var_changed(eng, t);
                    }
                }
            }
        }
        break;
    }

    /* ---- 可用性 ---- */
    case MHEG5_ACT_PRELOAD:
    case MHEG5_ACT_RUN:
        if (t) { t->is_available = 1; t->is_running = 1; }
        /* v2.9.41：PRELOAD 假成功修復（獨立審計 P1-1）—— 舊版無條件
         * content_ready=1 但從不讀取內容 → poll_pending_contents 因
         * content_ready 跳過 → Preload→聽 303 嘅 app 鏈死（ISO：
         * Preload 應取內容、就緒報 ContentAvailable）。而家：文字類
         * 目標帶 content.path → 真讀；命中先 content_ready＋303；
         * miss 留 0 交 poll 補載輪詢。Bitmap 照舊 pull 模型（Java 端
         * 每幀 path 重讀）。 */
        if (t && a->tag == MHEG5_ACT_PRELOAD &&
            (t->cls == MHEG5_CLS_TEXT || t->cls == MHEG5_CLS_ENTRYFIELD ||
             t->cls == MHEG5_CLS_PUSHBUTTON || t->cls == MHEG5_CLS_HYPERTEXT)
            && t->content.path[0]) {
            char path[600];
            if (strncmp(t->content.path, "ram:", 4) == 0 ||
                strncmp(t->content.path, "nvm:", 4) == 0 ||
                strncmp(t->content.path, "DSM:", 4) == 0 ||
                t->content.path[0] == '/' || strstr(t->content.path, "://"))
                m5_strlcpy(path, t->content.path, sizeof(path));
            else
                snprintf(path, sizeof(path), "DSM://%s", t->content.path);
            const uint8_t *data = NULL; uint32_t got = 0;
            if (m5_engine_read_full(eng, path, &data, &got) == 0 && got > 0) {
                if (t->cls == MHEG5_CLS_PUSHBUTTON)
                    m5_strlcpy(t->u.button.label, (char *)data,
                               sizeof(t->u.button.label));
                else
                    (void)mheg5_text_set(t, data, got);
                t->content_ready = 1;
                t->content_evt_retry = 3;      /* 保底重報預算（同預載路） */
                m5_log(eng, 2, "Preload 命中 obj=%d path=%s（%uB）→ 303",
                       t->obj_num, path, got);
                mheg5_raise_event(eng, t, MHEG5_EVT_CONTENT_AVAILABLE, 0);
            } else {
                m5_log(eng, 3, "Preload miss obj=%d path=%s（交 poll 補載）",
                       t->obj_num, path);
            }
        } else if (t && a->tag == MHEG5_ACT_PRELOAD) {
            t->content_ready = 1;   /* 非文字類：維持就緒語義 */
        }
        if (a->tag == MHEG5_ACT_RUN && t)
            mheg5_raise_event(eng, t, MHEG5_EVT_IS_RUNNING, 0);
        dirty = 1;
        break;
    case MHEG5_ACT_STOP:
        if (t) { t->is_running = 0; }
        mheg5_raise_event(eng, t, MHEG5_EVT_IS_STOPPED, 0);
        dirty = 1;
        break;
    case MHEG5_ACT_UNLOAD:
        if (t) { t->is_running = 0; t->content_ready = 0; }
        dirty = 1;
        break;

    /* ---- 計時器 (虛擬 Timer 物件) ---- */
    case MHEG5_ACT_SETTIMER: {
        /* v2.9.21 根因修復（Job「互動功能按鈕只能開/關」）：
         * TimerValue 單位 = 毫秒（ISO 13522-5 相對計時器）。v2.9.19 誤當
         * 「秒」×1000 → 真流 sub1/sub2.m SetTimer(500) 變 500 秒 →
         * TimerFired 永唔到 → link 1014（evt=309 data=1 → TransitionTo
         * /u/100.m）死鏈 → 互動 app 卡喺空白 sub2.m 場景：色鍵全無反應、
         * 用戶只剩 開(互動/紅鍵)/關(BACK) 兩個掣有作用 —— 22:17 實機
         * log（v2.9.20）九個週期實證：sub2.m 載入後 link 1013 fired
         * (SetTimer) 之後再無任何 link 1014 fired。 */
        m5object_t *timer = NULL;
        if (a->p[0].kind == M5_VAL_OBJREF || a->p[0].kind == M5_VAL_INDIRECT)
            timer = val_obj(eng, &a->p[0]);
        /* TimerValue 兩形式 —— 裸 INT 或 SEQ{INT}（val_from_node 對
         * SEQ 遞迴解成 INT；OBJREF 形式值在 obj_num）。單位：ms。 */
        int64_t ms = 0;
        if (a->p[1].kind == M5_VAL_OBJREF) ms = a->p[1].obj_num;
        else if (a->p[1].kind != M5_VAL_NONE) ms = val_int(&a->p[1]);
        /* v2.9.21：雙形式 timer 編號 —
         *   真流形式（本港台實證）：(群組/0, TimerId, SEQ{INT ms})
         *     → p[0]=TimerId（link 1014 data=1 對表 1 ✓）
         *   ISO 形式：(TimerIdentifier, TimerType{0,1}, TimerValue)
         *     → p[0]=TimerType(0/1)、target_num=TimerIdentifier ——
         *     p[0] 值可疑（僅 0/1）而 target_num>0 且異於 p[0] 時，
         *     取 target_num 為編號（data=0 條件為萬用，編號無關）。 */
        int32_t tid = 0;
        if (a->p[0].kind == M5_VAL_INT || a->p[0].kind == M5_VAL_BOOL) {
            tid = (int32_t)a->p[0].i;
            if ((tid == 0 || tid == 1) && a->target_num > 0 &&
                (int32_t)a->target_num != tid)
                tid = (int32_t)a->target_num;
        }
        if (!timer && (a->p[0].kind == M5_VAL_INT ||
                       a->p[0].kind == M5_VAL_BOOL)) {
            /* 整數形式 TimerId → 於當前場景建立/復用虛擬 Timer */
            m5group_t *g = eng->scene;
            if (g) {
                timer = mheg5_group_find(g, tid);
                if (!timer) {
                    /* 建立虛擬 Timer: cls = -1 內部 */
                    timer = (m5object_t *)m5_pool_alloc(&g->pool, sizeof(m5object_t));
                    if (timer) {
                        memset(timer, 0, sizeof(*timer));
                        timer->cls = -1;                  /* 虛擬 Timer */
                        timer->obj_num = tid;
                        timer->owner = g;
                        timer->is_available = 1;
                        /* 加入群組 */
                        if (g->obj_count < g->obj_cap) {
                            g->objs[g->obj_count++] = timer;
                        } else {
                            m5object_t **narr = (m5object_t **)malloc(
                                sizeof(void *) * (g->obj_cap + 32));
                            if (narr) {
                                if (g->objs) memcpy(narr, g->objs, sizeof(void *) * g->obj_count);
                                free(g->objs);
                                g->objs = narr;
                                g->obj_cap += 32;
                                g->objs[g->obj_count++] = timer;
                            }
                        }
                    }
                }
            }
        }
        if (timer) {
            timer->u.timer.counter_pos = 0;
            timer->u.timer.counter_max = (int32_t)ms;
            timer->u.timer.remaining_ms = ms;
            timer->u.timer.running = (ms > 0);
            timer->is_running = (ms > 0);
            /* v2.9.21：診斷揭盅（下輪真機 log 直接核對 ms 值） */
            m5_log(eng, 2, "SetTimer id=%d %lldms",
                   timer->obj_num, (long long)ms);
        }
        break;
    }
    case MHEG5_ACT_SETCOUNTERPOSITION:
        if (t && t->cls == -1) { t->u.timer.counter_pos = (int32_t)val_int(&a->p[0]); }
        break;
    case MHEG5_ACT_SETCOUNTERENDPOSITION:
        if (t && t->cls == -1) { t->u.timer.counter_max = (int32_t)val_int(&a->p[0]); }
        break;
    case MHEG5_ACT_SETCOUNTERTRIGGER:
        if (t && t->cls == -1) { t->u.timer.trigger_pos = (int32_t)val_int(&a->p[0]); }
        break;

    /* ---- 變數運算 ---- */
    case MHEG5_ACT_SETVARIABLE: {
        m5object_t *var = t;
        int changed = 0;
        if (var) {
            switch (a->p[0].kind) {
            case M5_VAL_INT:
            case M5_VAL_BOOL:
                changed = var_write_int(eng, var, a->p[0].i);
                break;
            case M5_VAL_OCTETS:
                if (var->cls == MHEG5_CLS_OCTVAR && a->p[0].octets)
                    changed = var_write_octets(eng, var, a->p[0].octets,
                                               a->p[0].oct_len);
                break;
            case M5_VAL_INDIRECT:
            /* v2.9.20：M5_VAL_OBJREF 等同間接 — val_from_node 對
             * [236] 包裹之 OBJREF 解成 OBJREF 類（舊版 switch 無此
             * case → 落 default 靜靜無寫入）。「變數←變數」複製係
             * 真流 105.m 9 組 SetVariable 之常見形式。 */
            case M5_VAL_OBJREF: {
                if (var->cls == MHEG5_CLS_OBJVAR) break; /* 物件變數：存 ref（無值語義）*/
                m5object_t *src = mheg5_val_obj(eng, &a->p[0]);
                if (src) {
                    if (src->cls == MHEG5_CLS_INTVAR)
                        changed = var_write_int(eng, var, src->u.var.v_int);
                    else if (src->cls == MHEG5_CLS_BOOLVAR)
                        changed = var_write_int(eng, var, src->u.var.v_bool);
                    else if (src->cls == MHEG5_CLS_OCTVAR && var->cls == MHEG5_CLS_OCTVAR)
                        changed = var_write_octets(eng, var, src->u.var.v_octets,
                                                   src->u.var.v_oct_len);
                    /* v2.9.43：OctVar → IntVar/BoolVar 十進字串轉換
                     * （真流 s/100.m link 515 動作[6] SetVariable{
                     * 70006(IntVar) ← [236]{60017(OctVar "5556")}）
                     * —— 輸入數字緩衝字串化轉數值（動作[7] 再反向
                     * IntVar→OctVar 規格化，APPEND 拼 "@F<代碼>|" 鍵）。
                     * 舊版只配 OctVar←OctVar → 靜靜跳過 → 鍵拼唔成。 */
                    else if (src->cls == MHEG5_CLS_OCTVAR &&
                             src->u.var.v_octets &&
                             (var->cls == MHEG5_CLS_INTVAR ||
                              var->cls == MHEG5_CLS_BOOLVAR))
                        changed = var_write_int(
                            eng, var,
                            octets_to_int(src->u.var.v_octets,
                                          src->u.var.v_oct_len));
                }
                break;
            }
            default: break;
            }
            if (changed)
                m5_log(eng, 2, "SetVariable 物件=%d ← 值已寫",
                       var->obj_num);
        }
        break;
    }
    case MHEG5_ACT_ADD:
    case MHEG5_ACT_SUBTRACT:
    case MHEG5_ACT_MULTIPLY:
    case MHEG5_ACT_DIVIDE:
    case MHEG5_ACT_MODULO: {
        if (t && t->cls == MHEG5_CLS_INTVAR) {
            int64_t v = t->u.var.v_int;
            /* v2.9.23：運算元經 val_int_r —— :IndirectRef 變數運算元
             * 解現值（舊 val_int 攞 obj_num 當常數）。 */
            int64_t op = val_int_r(eng, &a->p[0]);
            switch (a->tag) {
            case MHEG5_ACT_ADD:      v += op; break;
            case MHEG5_ACT_SUBTRACT: v -= op; break;
            case MHEG5_ACT_MULTIPLY: v *= op; break;
            /* v2.9.65（audit P3）：op == -1 特例 —— v == INT64_MIN
             * 時 v / -1 與 v % -1 皆未定義行為（有符號溢出）。
             * 除法飽和為 INT64_MIN（數學值 -v 之極值化）；取模為 0
             * （數學唯一值）。 */
            case MHEG5_ACT_DIVIDE:
                if (op == 0) v = 0;
                else if (op == -1)
                    v = (v == INT64_MIN) ? INT64_MIN : -v;
                else v = v / op;
                break;
            case MHEG5_ACT_MODULO:
                if (op == 0 || op == -1) v = 0;
                else v = v % op;
                break;
            }
            var_write_int(eng, t, v);          /* v2.9.20: 值變 → TestEvent */
        }
        break;
    }
    case MHEG5_ACT_TESTVARIABLE: {
        /* v2.9.23：標準語義（ETSI ES 202 184 V1.1.1 Annex 範例實證）：
         *   :TestVariable(Target, Operator, ComparisonValue) —— 三參數、
         *   無結果變數；測試即對 Target 變數報 TestEvent，EventData＝
         *   測試結果（1=true／0=false）。Link 條件 :EventData true/false
         *   對表（「測試為真／假先接力」—— if-else 階梯鏈標準寫法）。
         * v2.9.20「測試即事件」方向正確但 EventData 硬編 0（永遠假值）；
         * v2.9.22 反向移除＋虛構「結果變數」回寫（真流 TestVariable 三參
         * 數結構，p[2] 根本唔係變數 → 無寫入無事件 → link 602 三組測試
         * 全滅 → 路由死火＝「MHEG5又壞掉了」）。 */
        if (t) {
            int op = (int)val_int(&a->p[0]);
            int res = 0;
            /* OctVar 精確字節比較（equal/notEqual）：ISO 13522-5 OctetString 語義。
             * 修正舊版將所有非數字字串轉成 0 導致 "ABC"=="XYZ" 或 "ABC"!="" 誤判；
             * 同時數字字串如 "-1"/"6" 對比 "-1"/"6" 依然完全相容。 */
            int handled_oct_eq = 0;
            if (t->cls == MHEG5_CLS_OCTVAR && (op == 0 || op == 1)) {
                const uint8_t *rbytes = NULL;
                uint32_t rlen = 0;
                int has_rbytes = 0;
                if (a->p[1].kind == M5_VAL_OCTETS) {
                    rbytes = a->p[1].octets;
                    rlen = a->p[1].oct_len;
                    has_rbytes = 1;
                } else if (a->p[1].kind == M5_VAL_INDIRECT || a->p[1].kind == M5_VAL_OBJREF) {
                    m5object_t *ro = mheg5_val_obj(eng, &a->p[1]);
                    if (ro && ro->cls == MHEG5_CLS_OCTVAR) {
                        rbytes = ro->u.var.v_octets;
                        rlen = ro->u.var.v_oct_len;
                        has_rbytes = 1;
                    }
                }
                if (has_rbytes) {
                    uint32_t llen = t->u.var.v_octets ? t->u.var.v_oct_len : 0;
                    int eq = (llen == rlen) && (llen == 0 || (t->u.var.v_octets && rbytes && memcmp(t->u.var.v_octets, rbytes, llen) == 0));
                    res = (op == 0) ? eq : !eq;
                    handled_oct_eq = 1;
                }
            }
            int64_t v = (t->cls == MHEG5_CLS_INTVAR) ? t->u.var.v_int :
                        (t->cls == MHEG5_CLS_BOOLVAR
                             ? (t->u.var.v_bool ? 1 : 0)
                             : (t->cls == MHEG5_CLS_OCTVAR
                                    ? octets_to_int(t->u.var.v_octets,
                                                    t->u.var.v_oct_len)
                                    : (int64_t)t->obj_num));
            int64_t ref = 0;
            if (!handled_oct_eq) {
                if (a->p[1].kind == M5_VAL_OCTETS && a->p[1].octets)
                    ref = octets_to_int(a->p[1].octets, a->p[1].oct_len);
                else
                    ref = val_int_r(eng, &a->p[1]);  /* 間接引用解現值 */
                switch (op) {
                case 0: res = (v == ref); break;               /* equal */
                case 1: res = (v != ref); break;               /* notEqual */
                case 2: res = (v < ref);  break;               /* less */
                case 3: res = (v <= ref); break;               /* lessOrEqual */
                case 4: res = (v > ref);  break;               /* greater */
                case 5: res = (v >= ref); break;               /* greaterOrEqual */
                default: res = 0; break;
                }
            }
            m5_log(eng, 2,
                   "TestVariable 物件=%d op=%d 值=%lld 對=%lld%s → %d"
                   "（TestEvent 已報）",
                   t->obj_num, op, (long long)v, (long long)ref,
                   (a->p[1].kind == M5_VAL_INDIRECT)
                       ? "（間接引用 var — 引擎取其現值）" : "", res);
            mheg5_raise_event(eng, t, MHEG5_EVT_TEST_EVENT, res ? 1 : 0);
            /* v2.9.29：即報即分發 —— TestVariable 報 TestEvent 後即時
             * 輪詢事件佇列（嵌套深度 guard 8）。
             * 根因（2026-09-22 真機 log 實證）：真流股票場景
             * inews/s/100.m link 1020 動作序列尾部以 DEACTIVATE×3
             * 解除 listener links（39/49/59…evt=324 data=0）武裝 ——
             * 舊版事件喺成個動作序列完成後至處理 → listener 已被解除
             * → 三個 TestEvent 全滅（「恒生指數顯示不能使用」斷鏈）。
             * 同步分發令事件喺武裝窗口內（ACTIVATE 與 DEACTIVATE
             * 之間）送達。路由器（svr/105.m links 682/683/685）行為
             * 不變 —— 讓道仲裁已擴闊至掃全場 loose TestEvent links
             * （mheg5_events.c route_arbit_active v2.9.29）。 */
            if (eng->ev_dispatch_depth < 8 && !eng->transitioning) {
                eng->ev_dispatch_depth++;
                mheg5_process_events(eng);
                eng->ev_dispatch_depth--;
            }
        }
        break;
    }

    /* ---- 事件/控制流 ---- */
    case MHEG5_ACT_SENDEVENT: {
        /* v2.9.37：參數對齊 decode_action_list 慣例 —— 第一子節點已入
         * target_num（mheg5_action_target 解析）；p[0]=EventType、
         * p[1]=EventData。舊版 p[0]/p[1]/p[2] 全部錯位一格（evt 實讀
         * data、data 讀空）→ 任何 SendEvent 都 raise 錯誤事件類型。
         * EventType 正規化：ASN.1 ENUMERATED 小值（1..31）→ 內部
         * 302..332（link 條件解碼 +301 同款映射）。 */
        m5object_t *target = t;
        int evt = (int)val_int(&a->p[0]);
        int64_t data = 0;
        if (a->p[1].kind != M5_VAL_NONE) data = val_int(&a->p[1]);
        if (evt > 0 && evt < 100) evt += 301;
        mheg5_raise_event(eng, target, evt, data);
        break;
    }
    case MHEG5_ACT_CALL:
    case MHEG5_ACT_FORK:
    case MHEG5_ACT_CALLACTIONSLOT:
        /* 呼叫另一物件的動作槽 (此處: 目標為 Link/群組 → 執行其動作)
         * v2.9.65（audit §2.6）：遞迴深度守衛 —— 動作槽再含 CALL
         * （兩條互 CALL Link）舊版即無限遞迴 stack overflow
         * （TestVariable dispatch 早有 depth<8 同款守衛，此處補齊）。
         * 上限 32：超限 log＋跳過（不中止整條動作鏈 —— 後隨動作照執行）。 */
        if (t && t->cls == MHEG5_CLS_LINK && t->u.link.actions) {
            if (eng->call_depth >= 32) {
                m5_log(eng, 1,
                       "CALL/FORK 物件=%d 遞迴超限（depth=32）— 動作槽中止",
                       t->obj_num);
            } else {
                eng->call_depth++;
                mheg5_run_actions(eng, t->u.link.actions);
                eng->call_depth--;
            }
        }
        /* v2.9.20：ResidentProgram / InterchangedProgram 呼叫 —— 診斷
         * 揭盅（物件編號＋名字＋首參數）。真流 105.m link 601 含 6 組
         * [120] Call（目標=場景內 Resident×2）：居民程式（UK profile
         * 內建副程式）可經參數回寫變數 → 測試鏈上游。現階段未實作
         * 具體居民 → 容錯略過；log 留名下輪實作對表。 */
        else if (t && (t->cls == MHEG5_CLS_RESIDENT ||
                       t->cls == MHEG5_CLS_INTERCHAN ||
                       t->cls == MHEG5_CLS_REMOTE)) {
            if (t->name[0] && strcmp(t->name, "GSI") == 0)
                run_resident_gsi(eng, t, a);
            /* v2.9.43：:SES —— 搜尋＋定界抽取（八欄報價資料鏈居民程式；
             * 語義重構自真流 link 1020 七連 CALL 位元組，見函註）。 */
            else if (t->name[0] && strcmp(t->name, "SES") == 0 &&
                     a->ses_data_var)
                run_resident_ses(eng, t, a);
            else
                m5_log(eng, 2,
                       "call resident 物件=%d 名='%s' p0=%lld（未實作—容錯略過）",
                       t->obj_num, t->name[0] ? t->name : "(匿名)",
                       (long long)val_int(&a->p[0]));
        }
        /* v2.9.29：CALL 零診斷補全 —— 真流股票場景（inews/s/100.m）
         * link 1020 含 CALL×7，舊版目標唔在場（場景內 56 物件無一可
         * 對號）／類別唔符／動作槽空時全部靜靜跳過（連 log 都冇）→
         * 資料解析鏈斷咗都無從稽考。一律 level 2 揭盅，下輪真機 log
         * 直接對表目標編號／類別。 */
        else if (t && t->cls == MHEG5_CLS_LINK) {
            m5_log(eng, 2,
                   "call link 物件=%d 動作槽空（容錯略過）", t->obj_num);
        } else if (t) {
            m5_log(eng, 2,
                   "call 物件=%d 類別=%d 非動作槽/居民程式（容錯略過）",
                   t->obj_num, t->cls);
        } else if (a->target_num >= 0) {
            m5_log(eng, 2,
                   "call 目標=%d 不在現行場景/應用（容錯略過）",
                   a->target_num);
        }
        break;

    /* ---- 場景切換 ---- */
    case MHEG5_ACT_TRANSITIONTO: {
        char path[600] = {0};
        if (a->p[0].kind == M5_VAL_CONTREF && a->p[0].contref[0])
            m5_strlcpy(path, a->p[0].contref, sizeof(path));
        else if (a->p[0].kind == M5_VAL_OCTETS && a->p[0].octets)
            m5_strlcpy(path, (char *)a->p[0].octets, sizeof(path));
        /* v2.9.19：GroupReference 形式三種 —— TransitionTo(:NewScene) 參數
         * 為 GroupReference（ObjectReference{OCTET 群組id, INT}）。動作解碼
         * 時首子節點入 target（target_gid）、其後入 p[0]（OBJREF gid）——
         * 舊版只認 CONTREF/OCTETS 兩形式，GroupReference 一律 path 空 →
         * 場景切唔走（MHEG5 控制不到根因之二）。gid 頭 12B —— 場景名
         * 實證皆短（"/sub1.m" 等），足夠。 */
        else if (a->p[0].kind == M5_VAL_OBJREF && a->p[0].gid_len > 0) {
            int n = a->p[0].gid_len;
            if (n >= (int)sizeof(path)) n = (int)sizeof(path) - 1;
            memcpy(path, a->p[0].gid, (size_t)n);
            path[n] = 0;
        }
        else if (a->target_gid_len > 0 && a->target_gid[0]) {
            int n = a->target_gid_len;
            if (n >= (int)sizeof(path)) n = (int)sizeof(path) - 1;
            memcpy(path, a->target_gid, (size_t)n);
            path[n] = 0;
        }
        if (path[0]) {
            /* v2.9.22：相對/絕對語義保留 —— 原始 path 帶前導斜線
             * （"/u/100.m"）= 輪播根絕對；無斜線（"sub1.m"）= 相對
             * 現場景目錄（ISO 13522-5）→ mheg5_transition_to_ex 主鍵
             * svr/sub1.m、alt 回退根路徑。舊版一律剝斜線落根 → VFS
             * 後綴兜底撳錯跨台場景（ch85/sub1.m）。 */
            int was_relative = (path[0] != '/');
            if (strncmp(path, "DSM:", 4) != 0 && strstr(path, "://") == NULL
                && strncmp(path, "ram:", 4) != 0
                && strncmp(path, "nvm:", 4) != 0) {
                /* v2.9.19：統一補 DSM:// 前綴 —— 含 "/xxx" 前導斜線形式
                 * （舊版 path[0]=='/' 唔補 → 同一場景兩個 VFS 鍵
                 * （"DSM://sub1.m" vs "/sub1.m"）→ LRU 快取 miss 同檔
                 * 雙載，link 狀態分叉）。前導斜線一併剝（群組 id 慣例）。 */
                char tmp[608];               /* v2.9.12: 605+3 餘裕，消除理論截斷（clang 無此警告，GCC -Wall 有） */
                const char *ps = path;
                while (*ps == '/') ps++;
                snprintf(tmp, sizeof(tmp), "DSM://%s", ps);
                m5_strlcpy(path, tmp, sizeof(path));
            }
            mheg5_transition_to_ex(eng, path, was_relative);
        }
        break;
    }
    case MHEG5_ACT_LAUNCH:
    case MHEG5_ACT_SPAWN:
    case MHEG5_ACT_QUIT:
        mheg5_engine_quit(eng);
        break;

    /* ---- 動態線藝術繪製 ---- */
    case MHEG5_ACT_DRAWLINE:
    case MHEG5_ACT_DRAWRECTANGLE:
    case MHEG5_ACT_DRAWOVAL:
    case MHEG5_ACT_DRAWARC:
    case MHEG5_ACT_DRAWSECTOR:
    case MHEG5_ACT_DRAWPOLYGON:
    case MHEG5_ACT_DRAWPOLYLINE: {
        if (t && t->cls == MHEG5_CLS_DYNLINEART && t->owner) {
            m5group_t *g = t->owner;
            m5dla_cmd_t *cmd = (m5dla_cmd_t *)m5_pool_alloc(&g->pool, sizeof(*cmd));
            if (cmd) {
                memset(cmd, 0, sizeof(*cmd));
                switch (a->tag) {
                case MHEG5_ACT_DRAWLINE: cmd->op = M5DLA_LINE; break;
                case MHEG5_ACT_DRAWRECTANGLE: cmd->op = M5DLA_RECT; break;
                case MHEG5_ACT_DRAWOVAL: cmd->op = M5DLA_OVAL; break;
                case MHEG5_ACT_DRAWARC: cmd->op = M5DLA_ARC; break;
                case MHEG5_ACT_DRAWSECTOR: cmd->op = M5DLA_SECTOR; break;
                case MHEG5_ACT_DRAWPOLYGON: cmd->op = M5DLA_POLYGON; break;
                case MHEG5_ACT_DRAWPOLYLINE: cmd->op = M5DLA_POLYLINE; break;
                }
                cmd->x1 = (int32_t)val_int(&a->p[0]);
                cmd->y1 = (int32_t)val_int(&a->p[1]);
                cmd->x2 = (int32_t)val_int(&a->p[2]);
                cmd->y2 = (int32_t)val_int(&a->p[3]);
                /* 接到鏈尾 */
                m5dla_cmd_t **pp = &t->u.shape.dla;
                while (*pp) pp = &(*pp)->next;
                *pp = cmd;
                t->u.shape.dla_count++;
                dirty = 1;
            }
        }
        break;
    }
    case MHEG5_ACT_CLEAR:
        if (t && t->cls == MHEG5_CLS_DYNLINEART) {
            t->u.shape.dla = NULL;
            t->u.shape.dla_count = 0;
            dirty = 1;
        }
        break;

    /* ---- 滑桿 ---- */
    case MHEG5_ACT_SETSLIDERVALUE:
        if (t && t->cls == MHEG5_CLS_SLIDER) {
            t->u.slider.value = (int32_t)val_int(&a->p[0]);
            dirty = 1;
        }
        break;
    case MHEG5_ACT_SETPORTION:
        if (t && t->cls == MHEG5_CLS_SLIDER) {
            t->u.slider.portion = (int32_t)val_int(&a->p[0]);
            dirty = 1;
        }
        break;

    /* ---- 互動 ---- */
    case MHEG5_ACT_SELECT:
    case MHEG5_ACT_DESELECT:
        if (t) { t->is_activated = (a->tag == MHEG5_ACT_SELECT); dirty = 1; }
        break;
    case MHEG5_ACT_SETHIGHLIGHTSTATUS:
        if (t && t->cls == MHEG5_CLS_PUSHBUTTON) {
            t->u.button.highlighted = (int)val_int(&a->p[0]);
            dirty = 1;
        }
        break;
    case MHEG5_ACT_SETINTERACTIONSTATUS:
        if (t) {
            t->is_activated = (int)val_int(&a->p[0]);
            /* v2.9.38：ListGroup 互動焦點 —— InteractStatus(true) 之
             * 列表捕獲方向鍵/OK（引擎 send_key 路由；ISO 13522-5
             * 互動語義）。false → 釋放。 */
            if (t->cls == MHEG5_CLS_LISTGROUP) {
                if (t->is_activated) {
                    eng->focus_list = t;
                    m5_log(eng, 3, "ListGroup 物件=%d 取得互動焦點", t->obj_num);
                } else if (eng->focus_list == t) {
                    eng->focus_list = NULL;
                }
            }
            dirty = 1;
        }
        break;
    case MHEG5_ACT_SETENTRYPOINT:
        if (t && t->cls == MHEG5_CLS_ENTRYFIELD) {
            t->u.text.cursor_pos = (int32_t)val_int(&a->p[0]);
            dirty = 1;
        }
        break;

    /* ---- 讀取型 (Get*) — v2.9.20: 回寫變數一律 var_write（變更 → TestEvent） ---- */
    case MHEG5_ACT_GETBOXSIZE: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && var && var->cls == MHEG5_CLS_INTVAR)
            (void)var_write_int(eng, var, t->box.w);
        m5object_t *var2 = val_obj(eng, &a->p[1]);
        if (t && var2 && var2->cls == MHEG5_CLS_INTVAR)
            (void)var_write_int(eng, var2, t->box.h);
        break;
    }
    case MHEG5_ACT_GETPOSITION: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && var && var->cls == MHEG5_CLS_INTVAR)
            (void)var_write_int(eng, var, t->box.x);
        m5object_t *var2 = val_obj(eng, &a->p[1]);
        if (t && var2 && var2->cls == MHEG5_CLS_INTVAR)
            (void)var_write_int(eng, var2, t->box.y);
        break;
    }
    case MHEG5_ACT_GETTEXTCONTENT:
    case MHEG5_ACT_GETTEXTDATA: {
        /* v2.9.40：雙形式適配 —— ISO 13522-5 標準形式
         * GetTextData(target, index, length, result-var)：自 target
         * 內容第 index 位元組起抄 length 位元組入結果變數（真流
         * 股票資料逐段抽取〔link 1020 → CALL×7 → SETDATA×5 →
         * TestEvent 迴圈〕靠 index/length 驅動；舊版完全忽略 →
         * 每段都抄全檔 165KB＝欄位內容全錯）。兼容舊兩參形式
         * GetTextData(target, result-var)（v2.9.34 夾具形式——
         * 全長直抄，回歸零改變）。
         * 判形：p[0] 可解析為 OctVar → 舊形式；p[0]/p[1] 為整數
         * （字面 GINT 或間接 IntVar）＋ p[2] 為變數 → 標準形式。 */
        m5object_t *var = NULL;
        int64_t off = 0;
        int64_t take = -1;            /* -1 = 全長（舊形式/未指定）*/
        m5object_t *p0o = val_obj(eng, &a->p[0]);
        if (!p0o && a->p[0].kind == M5_VAL_INT) {
            /* v2.9.43：舊形式裸 INT 結果變數（真流 ch83/ch85 s/100.m
             * link 1020 動作[4] GetTextData{INT 目標 101, INT 70001}
             * 位元組實證）—— val_obj 只解 OBJREF/INDIRECT 兩 kind，
             * 裸 INT 恒 NULL → 全長抄寫靜默 no-op → var 70001 永空 →
             * SES 資料鏈無源。同 v2.9.41 p[2] 修復同款回退：
             * INT 值即變數編號，限 OctVar。 */
            p0o = mheg5_lookup(eng, (int32_t)a->p[0].i, NULL, 0);
            if (p0o && p0o->cls != MHEG5_CLS_OCTVAR) p0o = NULL;
        }
        if (p0o && p0o->cls == MHEG5_CLS_OCTVAR) {
            var = p0o;                /* 舊形式：p[0] 即結果變數 */
        } else {
            /* 標準形式候選：p[0]=index, p[1]=length, p[2]=result-var
             * （index/length 常為間接 IntVar 引用——迴圈游標；
             * val_int_r 求值一刻解變數現值） */
            off = val_int_r(eng, &a->p[0]);
            if (a->p[1].kind != M5_VAL_NONE) take = val_int_r(eng, &a->p[1]);
            m5object_t *p2o = val_obj(eng, &a->p[2]);
            if (!p2o && a->p[2].kind == M5_VAL_INT) {
                /* v2.9.41：裸 INT 結果變數（鬆散編碼器形式）—— GetTextData
                 * 第 4 參依 ISO 規範必為變數，INT 值即變數編號。 */
                p2o = mheg5_lookup(eng, (int32_t)a->p[2].i, NULL, 0);
                if (p2o && p2o->cls != MHEG5_CLS_OCTVAR) p2o = NULL;
            }
            if (p2o && p2o->cls == MHEG5_CLS_OCTVAR) var = p2o;
        }
        if (t && var && var->cls == MHEG5_CLS_OCTVAR) {
            /* v2.9.41：拆 v_octets 非空門檻（獨立審計 P1-7）—— 舊版要求
             * 已有緩衝（[67] 缺席之 OctVar v_octets==NULL）→ 標準形式
             * GetTextData 靜默 no-op → 八欄永空。var_write_octets 已改
             * 懶分配 —— 門檻拆除即可通。 */
            const char *src = "";
            uint32_t slen = 0;
            if (t->cls == MHEG5_CLS_TEXT || t->cls == MHEG5_CLS_ENTRYFIELD ||
                t->cls == MHEG5_CLS_HYPERTEXT) {   /* v2.9.37：HyperText 同 Text 家族 */
                src = mheg5_text_get(t);
                slen = mheg5_text_len(t);
            }
            uint32_t from = 0, count = slen;
            if (var != p0o) {         /* 標準形式：index/length 截取 */
                if (off < 0) off = 0;
                from = ((uint64_t)off <= slen) ? (uint32_t)off : slen;
                uint32_t avail = slen - from;
                if (take < 0) count = avail;
                else count = ((uint64_t)take <= avail) ? (uint32_t)take : avail;
                m5_log(eng, 2,
                       "GetTextData 物件=%d [%u..%u)/%u → 變數 %d（標準形式）",
                       t->obj_num, from, from + count, slen, var->obj_num);
            } else {
                m5_log(eng, 2,
                       "GetTextData 物件=%d 全長 %u → 變數 %d（舊形式）",
                       t->obj_num, slen, var->obj_num);
            }
            (void)var_write_octets(eng, var, (const uint8_t *)src + from, count);
        }
        break;
    }
    case MHEG5_ACT_GETSLIDERVALUE: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && var && var->cls == MHEG5_CLS_INTVAR)
            (void)var_write_int(eng, var, t->u.slider.value);
        break;
    }
    case MHEG5_ACT_GETVOLUME: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (var && var->cls == MHEG5_CLS_INTVAR)
            (void)var_write_int(eng, var, 100);
        break;
    }
    case MHEG5_ACT_GETAVAILABILITYSTATUS: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && var && var->cls == MHEG5_CLS_BOOLVAR)
            (void)var_write_int(eng, var, t->is_available ? 1 : 0);
        break;
    }
    case MHEG5_ACT_GETRUNNINGSTATUS: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && var && var->cls == MHEG5_CLS_BOOLVAR)
            (void)var_write_int(eng, var, t->is_running ? 1 : 0);
        break;
    }

    /* ---- NVM ---- */
    case MHEG5_ACT_STOREPERSISTENT: {
        /* StorePersistent(target, key, value) */
        if (eng->host.nvm_write && a->p[0].kind == M5_VAL_OCTETS && a->p[0].octets) {
            char key[128];
            m5_strlcpy(key, (char *)a->p[0].octets, sizeof(key));
            uint8_t vbuf[512];
            uint32_t vlen = 0;
            if (a->p[1].kind == M5_VAL_OCTETS && a->p[1].octets) {
                vlen = a->p[1].oct_len; if (vlen > sizeof(vbuf)) vlen = sizeof(vbuf);
                memcpy(vbuf, a->p[1].octets, vlen);
            } else {
                int n = snprintf((char *)vbuf, sizeof(vbuf), "%lld", (long long)val_int(&a->p[1]));
                vlen = (uint32_t)n;
            }
            eng->host.nvm_write(eng->host.user, key, vbuf, vlen);
        }
        break;
    }
    case MHEG5_ACT_READPERSISTENT: {
        if (eng->host.nvm_read && t && a->p[0].kind == M5_VAL_OCTETS && a->p[0].octets) {
            char key[128];
            m5_strlcpy(key, (char *)a->p[0].octets, sizeof(key));
            uint8_t vbuf[512]; uint32_t got = 0;
            int r = eng->host.nvm_read(eng->host.user, key, vbuf, sizeof(vbuf), &got);
            if (r >= 0 && got > 0) {
                /* v2.9.24：NUL 終止 —— 舊版 nvm_read 恰好填滿 512B 時
                 * atoi()/strlcpy() 讀越界（無終止符直闖相鄰堆棧）。
                 * cap 至 511＋補 0 —— 文字/INTVAR 分支皆安全。 */
                if (got >= sizeof(vbuf)) got = sizeof(vbuf) - 1;
                vbuf[got] = 0;
                if (t->cls == MHEG5_CLS_OCTVAR) {
                    (void)var_write_octets(eng, t, vbuf, got);
                } else if (t->cls == MHEG5_CLS_INTVAR) {
                    t->u.var.v_int = atoi((char *)vbuf);
                    mheg5_var_changed(eng, t);
                } else if (t->cls == MHEG5_CLS_TEXT) {
                    dirty |= mheg5_text_set(t, vbuf, got);
                }
            }
        }
        break;
    }

    /* ---- v2.9.37：補齊常用動作（舊版全落入「not implemented」容錯略過）----
     * 針對 HK 互動 app（TVBar/NEWSBar/新聞頁）常用而引擎未實作之
     * 動作。全部按 ISO 13522-5 標準語義、只作用於對應類型目標
     * （類型不符 → 容錯跳過，同舊行為）。 */
    case MHEG5_ACT_TOGGLE:                  /* Toggle(BoolVar)：值翻轉 */
        if (t && t->cls == MHEG5_CLS_BOOLVAR) {
            t->u.var.v_bool = t->u.var.v_bool ? 0 : 1;
            m5_log(eng, 3, "TOGGLE 物件=%d → %d", t->obj_num, t->u.var.v_bool);
        }
        break;
    case MHEG5_ACT_GETLASTANCHORFIRED: {    /* 返回導航追溯 */
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (var && (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR))
            (void)var_write_int(eng, var, eng->last_anchor_id);
        break;
    }
    case MHEG5_ACT_SCALEBITMAP: {           /* ScaleBitmap(bmp, xs%, ys%) */
        if (t && t->cls == MHEG5_CLS_BITMAP) {
            int64_t xs = val_int(&a->p[0]);
            int64_t ys = val_int(&a->p[1]);
            if (xs > 0 && xs != 100)
                t->box.w = (m5pos_t)((int64_t)t->box.w * xs / 100);
            if (ys > 0 && ys != 100)
                t->box.h = (m5pos_t)((int64_t)t->box.h * ys / 100);
            dirty = 1;
        }
        break;
    }
    case MHEG5_ACT_LOCKSCREEN:              /* 畫面凍結（轉場防閃）*/
        eng->screen_locked++;
        m5_log(eng, 3, "LockScreen（%d）", eng->screen_locked);
        break;
    case MHEG5_ACT_UNLOCKSCREEN:            /* 解凍＋重繪 */
        if (eng->screen_locked > 0) eng->screen_locked--;
        if (!eng->screen_locked) { eng->dirty = 1; dirty = 1; }
        m5_log(eng, 3, "UnlockScreen（%d）", eng->screen_locked);
        break;
    case MHEG5_ACT_STEP:                    /* Step(Slider)：按步距推進 */
        if (t && t->cls == MHEG5_CLS_SLIDER) {
            int32_t v = t->u.slider.value + t->u.slider.step;
            if (v > t->u.slider.max_val) v = t->u.slider.max_val;
            if (v < t->u.slider.min_val) v = t->u.slider.min_val;
            t->u.slider.value = v;
            dirty = 1;
        }
        break;
    case MHEG5_ACT_GETPORTION: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && t->cls == MHEG5_CLS_SLIDER && var && var->cls == MHEG5_CLS_INTVAR)
            (void)var_write_int(eng, var, t->u.slider.portion);
        break;
    }
    case MHEG5_ACT_GETLABEL: {              /* GetLabel(target, OctVar) */
        m5object_t *var = val_obj(eng, &a->p[0]);
        const char *lbl = NULL;
        if (t) {
            if (t->cls == MHEG5_CLS_PUSHBUTTON || t->cls == MHEG5_CLS_SWITCHBUTTON ||
                t->cls == MHEG5_CLS_HOTSPOT)
                lbl = t->u.button.label;
            else if (t->cls == MHEG5_CLS_TEXT || t->cls == MHEG5_CLS_ENTRYFIELD ||
                     t->cls == MHEG5_CLS_HYPERTEXT)
                lbl = mheg5_text_get(t);
        }
        if (var && var->cls == MHEG5_CLS_OCTVAR && lbl)
            (void)var_write_octets(eng, var, (const uint8_t *)lbl,
                                   (uint32_t)strlen(lbl));
        break;
    }
    case MHEG5_ACT_GETINTERACTIONSTATUS: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && var && (var->cls == MHEG5_CLS_INTVAR ||
                         var->cls == MHEG5_CLS_BOOLVAR))
            (void)var_write_int(eng, var, t->is_activated ? 1 : 0);
        break;
    }
    case MHEG5_ACT_GETHIGHLIGHTSTATUS: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && t->cls == MHEG5_CLS_PUSHBUTTON && var &&
            (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR))
            (void)var_write_int(eng, var, t->u.button.highlighted ? 1 : 0);
        break;
    }
    case MHEG5_ACT_GETCURSORPOSITION:
    case MHEG5_ACT_GETENTRYPOINT: {         /* EntryField 游標讀回 */
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && t->cls == MHEG5_CLS_ENTRYFIELD && var &&
            (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR))
            (void)var_write_int(eng, var, t->u.text.cursor_pos);
        break;
    }
    case MHEG5_ACT_SETCURSORPOSITION:
        if (t && t->cls == MHEG5_CLS_ENTRYFIELD) {
            t->u.text.cursor_pos = (int32_t)val_int(&a->p[0]);
            dirty = 1;
        }
        break;
    case MHEG5_ACT_GETCOUNTERPOSITION: {    /* Timer(counter) 讀回（虛擬 cls=-1）*/
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && t->cls == -1 && var && var->cls == MHEG5_CLS_INTVAR)
            (void)var_write_int(eng, var, t->u.timer.counter_pos);
        break;
    }
    case MHEG5_ACT_GETCOUNTERMAXPOSITION: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && t->cls == -1 && var && var->cls == MHEG5_CLS_INTVAR)
            (void)var_write_int(eng, var, t->u.timer.counter_max);
        break;
    }
    case MHEG5_ACT_SETVOLUME:               /* 主音量由播放器管理 — 記錄忽略 */
        m5_log(eng, 3, "SETVOLUME=%lld（主音量由播放器管理，忽略）",
               (long long)val_int(&a->p[0]));
        break;

    /* ---- v2.9.38：ListGroup 家族（12 動作） ----
     * 舊版全數落入「not implemented」容錯略過 → 新聞頁選單／股票
     * 列表整個功能啞火。ISO 13522-5 語義；項目以 obj_num(+gid) 對表。 */
    case MHEG5_ACT_ADDITEM: {               /* AddItem(ListGroup, item-ref)
                                            * —— 動作參數：p[0]=項目參考 */
        if (t && t->cls == MHEG5_CLS_LISTGROUP &&
            (a->p[0].kind == M5_VAL_OBJREF || a->p[0].kind == M5_VAL_INDIRECT)) {
            m5objref_t ref;
            memset(&ref, 0, sizeof(ref));
            ref.obj_num = a->p[0].obj_num;
            ref.group_len = a->p[0].gid_len;
            if (ref.group_len) memcpy(ref.group_id, a->p[0].gid, ref.group_len);
            if (ref.obj_num > 0 && mheg5_list_add(t, &ref) >= 0) {
                m5_log(eng, 3, "AddItem 物件=%d → %u 項", t->obj_num,
                       t->u.tgroup.item_count);
                dirty = 1;
            }
        }
        break;
    }
    case MHEG5_ACT_DELITEM: {               /* DelItem(ListGroup, item-ref) */
        if (t && t->cls == MHEG5_CLS_LISTGROUP &&
            (a->p[0].kind == M5_VAL_OBJREF || a->p[0].kind == M5_VAL_INDIRECT)) {
            int idx = mheg5_list_find(t, a->p[0].obj_num, a->p[0].gid,
                                       a->p[0].gid_len);
            if (idx >= 0 && mheg5_list_del(t, idx)) {
                m5_log(eng, 3, "DelItem 物件=%d（idx=%d）→ %u 項",
                       t->obj_num, idx, t->u.tgroup.item_count);
                dirty = 1;
            }
        }
        break;
    }
    case MHEG5_ACT_SELECTITEM:              /* SelectItem(ListGroup, item) */
    case MHEG5_ACT_DESELECTITEM:            /* DeselectItem(ListGroup, item) */
    case MHEG5_ACT_TOGGLEITEM: {            /* ToggleItem(ListGroup, item) */
        if (t && t->cls == MHEG5_CLS_LISTGROUP &&
            (a->p[0].kind == M5_VAL_OBJREF || a->p[0].kind == M5_VAL_INDIRECT)) {
            int idx = mheg5_list_find(t, a->p[0].obj_num, a->p[0].gid,
                                       a->p[0].gid_len);
            if (idx >= 0 && t->u.tgroup.item_sel) {
                int want = (a->tag == MHEG5_ACT_TOGGLEITEM)
                             ? !t->u.tgroup.item_sel[idx]
                             : (a->tag == MHEG5_ACT_SELECTITEM);
                if (want && !t->u.tgroup.multiple_selection) {
                    /* 單選模式：先清其他（ISO 13522-5）*/
                    for (uint32_t i = 0; i < t->u.tgroup.item_count; i++)
                        t->u.tgroup.item_sel[i] = 0;
                }
                t->u.tgroup.item_sel[idx] = (uint8_t)(want ? 1 : 0);
                /* 事件：ItemSelected(329)/ItemDeselected(330)——EventData
                 * = 項目物件編號（ISO：EventSource=列表，Data=項參考）*/
                mheg5_raise_event(eng, t,
                                  want ? MHEG5_EVT_ITEM_SELECTED
                                       : MHEG5_EVT_ITEM_DESELECTED,
                                  t->u.tgroup.items[idx].obj_num);
                m5_log(eng, 3, "%s idx=%d obj=%d", a->tag == MHEG5_ACT_SELECTITEM
                       ? "SelectItem" : a->tag == MHEG5_ACT_DESELECTITEM
                       ? "DeselectItem" : "ToggleItem", idx,
                       t->u.tgroup.items[idx].obj_num);
                dirty = 1;
            }
        }
        break;
    }
    case MHEG5_ACT_SCROLLITEMS: {           /* ScrollItems(ListGroup, n) */
        if (t && t->cls == MHEG5_CLS_LISTGROUP && t->u.tgroup.items) {
            int64_t n = val_int_r(eng, &a->p[0]);
            int32_t fv = t->u.tgroup.first_visible + (int32_t)n;
            if (fv < 0) fv = 0;
            if (fv > (int32_t)t->u.tgroup.item_count - 1)
                fv = (int32_t)t->u.tgroup.item_count - 1;
            if (fv < 0) fv = 0;
            if (fv != t->u.tgroup.first_visible) {
                t->u.tgroup.first_visible = fv;
                m5_log(eng, 3, "ScrollItems %lld → first=%d（%u 項）",
                       (long long)n, fv, t->u.tgroup.item_count);
                dirty = 1;
            }
        }
        break;
    }
    case MHEG5_ACT_SETFIRSTITEM: {          /* SetFirstItem(ListGroup, n) */
        if (t && t->cls == MHEG5_CLS_LISTGROUP && t->u.tgroup.items) {
            int64_t n = val_int_r(eng, &a->p[0]);
            int32_t fv = (int32_t)n;
            if (fv < 0) fv = 0;
            if (fv > (int32_t)t->u.tgroup.item_count - 1)
                fv = (int32_t)t->u.tgroup.item_count - 1;
            if (fv < 0) fv = 0;
            t->u.tgroup.first_visible = fv;
            m5_log(eng, 3, "SetFirstItem=%d", fv);
            dirty = 1;
        }
        break;
    }
    case MHEG5_ACT_GETFIRSTITEM: {          /* GetFirstItem(ListGroup, var) */
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && t->cls == MHEG5_CLS_LISTGROUP && var &&
            (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR))
            (void)var_write_int(eng, var, t->u.tgroup.first_visible);
        break;
    }
    case MHEG5_ACT_GETLISTSIZE: {           /* GetListSize(ListGroup, var) */
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && t->cls == MHEG5_CLS_LISTGROUP && var &&
            (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR))
            (void)var_write_int(eng, var, t->u.tgroup.item_count);
        break;
    }
    case MHEG5_ACT_GETCELLITEM: {           /* GetCellItem(ListGroup, cell, var)
                                            * —— cell 為絕對項索引（0 起）；
                                            * 回寫項目物件編號（ObjectVariable
                                            * 以 v_int 載體）。 */
        m5object_t *var = val_obj(eng, &a->p[1]);
        if (t && t->cls == MHEG5_CLS_LISTGROUP && var &&
            (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR ||
             var->cls == MHEG5_CLS_OBJVAR)) {
            int64_t cell = val_int_r(eng, &a->p[0]);
            if (cell >= 0 && (uint32_t)cell < t->u.tgroup.item_count)
                (void)var_write_int(eng, var,
                                    t->u.tgroup.items[(uint32_t)cell].obj_num);
            else
                (void)var_write_int(eng, var, 0);
        }
        break;
    }
    case MHEG5_ACT_GETITEMSTATUS: {         /* GetItemStatus(ListGroup, item, var)
                                            * —— p[0]=項目參考、p[1]=結果變數 */
        m5object_t *var = val_obj(eng, &a->p[1]);
        if (t && t->cls == MHEG5_CLS_LISTGROUP && var &&
            (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR)) {
            int idx = mheg5_list_find(t, a->p[0].obj_num, a->p[0].gid,
                                       a->p[0].gid_len);
            (void)var_write_int(eng, var,
                                (idx >= 0 && t->u.tgroup.item_sel &&
                                 t->u.tgroup.item_sel[idx]) ? 1 : 0);
        }
        break;
    }

    /* ---- v2.9.38：字型/外觀讀寫 ---- */
    case MHEG5_ACT_SETFONTREF: {            /* SetFontRef(Text, font-obj) */
        if (t && (t->cls == MHEG5_CLS_TEXT || t->cls == MHEG5_CLS_ENTRYFIELD ||
                  t->cls == MHEG5_CLS_HYPERTEXT ||
                  t->cls == MHEG5_CLS_PUSHBUTTON) &&
            (a->p[0].kind == M5_VAL_OBJREF || a->p[0].kind == M5_VAL_INDIRECT)) {
            m5object_t *f = mheg5_lookup(eng, a->p[0].obj_num,
                                         a->p[0].gid, a->p[0].gid_len);
            if (f && f->cls == MHEG5_CLS_FONT) {
                if (t->cls == MHEG5_CLS_PUSHBUTTON)
                    t->u.button.font = f->u.text.font;
                else
                    t->u.text.font = f->u.text.font;
                m5_log(eng, 3, "SetFontRef 物件=%d ← Font=%d（size=%d）",
                       t->obj_num, f->obj_num, f->u.text.font.size);
                dirty = 1;
            }
        }
        break;
    }
    case MHEG5_ACT_SETFONTATTRIBUTES: {     /* SetFontAttributes(Text, attrs)
                                            * —— 泛型參數容錯：字面 INT 視為
                                            * 字高；[43] 結構未解（等真流採樣）。 */
        if (t && (t->cls == MHEG5_CLS_TEXT || t->cls == MHEG5_CLS_ENTRYFIELD ||
                  t->cls == MHEG5_CLS_HYPERTEXT)) {
            if (a->p[0].kind == M5_VAL_INT || a->p[0].kind == M5_VAL_INDIRECT) {
                int64_t sz = val_int_r(eng, &a->p[0]);
                if (sz >= 8 && sz <= 200) {
                    t->u.text.font.size = (int32_t)sz;
                    dirty = 1;
                }
            }
        }
        break;
    }
    case MHEG5_ACT_SETPALETTEREF:           /* 調色盤切換 — 記錄忽略 */
        m5_log(eng, 3, "SETPALETTEREF（引擎用直接色，忽略）");
        break;
    case MHEG5_ACT_GETFILLCOLOUR: {         /* GetFillColour(shape, var) */
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && var && (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR) &&
            (t->cls == MHEG5_CLS_RECTANGLE || t->cls == MHEG5_CLS_LINE ||
             t->cls == MHEG5_CLS_DYNLINEART))
            (void)var_write_int(eng, var,
                                (int64_t)m5_color_to_argb(&t->u.shape.fill_colour));
        break;
    }
    case MHEG5_ACT_GETLINECOLOUR: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && var && (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR) &&
            (t->cls == MHEG5_CLS_RECTANGLE || t->cls == MHEG5_CLS_LINE ||
             t->cls == MHEG5_CLS_DYNLINEART))
            (void)var_write_int(eng, var,
                                (int64_t)m5_color_to_argb(&t->u.shape.line_colour));
        break;
    }
    case MHEG5_ACT_GETLINESTYLE: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && var && var->cls == MHEG5_CLS_INTVAR &&
            (t->cls == MHEG5_CLS_RECTANGLE || t->cls == MHEG5_CLS_LINE ||
             t->cls == MHEG5_CLS_DYNLINEART))
            (void)var_write_int(eng, var, t->u.shape.line_style);
        break;
    }
    case MHEG5_ACT_GETLINEWIDTH: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && var && var->cls == MHEG5_CLS_INTVAR &&
            (t->cls == MHEG5_CLS_RECTANGLE || t->cls == MHEG5_CLS_LINE ||
             t->cls == MHEG5_CLS_DYNLINEART))
            (void)var_write_int(eng, var, t->u.shape.line_width);
        break;
    }

    /* ---- v2.9.38：其餘讀回/低頻動作（容錯補齊） ---- */
    case MHEG5_ACT_GETSELECTIONSTATUS: {    /* SwitchButton 選取狀態 */
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && t->cls == MHEG5_CLS_SWITCHBUTTON && var &&
            (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR))
            (void)var_write_int(eng, var, t->is_activated ? 1 : 0);
        break;
    }
    case MHEG5_ACT_GETTOKENPOSITION: {      /* TokenGroup token 位置 */
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && (t->cls == MHEG5_CLS_TOKENGROUP || t->cls == MHEG5_CLS_LISTGROUP)
            && var && var->cls == MHEG5_CLS_INTVAR)
            (void)var_write_int(eng, var, t->u.tgroup.token_pos);
        break;
    }
    case MHEG5_ACT_GETOVERWRITEMODE: {      /* EntryField 覆寫模式（預設插入）*/
        m5object_t *var = val_obj(eng, &a->p[0]);
        if (t && t->cls == MHEG5_CLS_ENTRYFIELD && var &&
            (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR))
            (void)var_write_int(eng, var, 0);
        break;
    }
    case MHEG5_ACT_SETOVERWRITEMODE:
        m5_log(eng, 3, "SETOVERWRITEMODE=%lld（EntryField 只讀顯示，忽略）",
               (long long)val_int(&a->p[0]));
        break;
    case MHEG5_ACT_SETINPUTREGISTER: {      /* Scene 輸入事件暫存器 */
        int64_t r = val_int_r(eng, &a->p[0]);
        m5group_t *own = NULL;
        if (t == (m5object_t *)eng->scene) own = eng->scene;
        else if (t == (m5object_t *)eng->app) own = eng->app;
        if (own) {
            own->input_register = (int)r;
            if (own->input_register == 0) own->input_register = 3;
            m5_log(eng, 3, "SETINPUTREGISTER=%d", own->input_register);
        }
        break;
    }
    case MHEG5_ACT_GETENGINESUPPORT: {      /* 類別支援查詢 → 1（寬容）*/
        m5object_t *var = val_obj(eng, &a->p[1]);
        if (var && (var->cls == MHEG5_CLS_INTVAR || var->cls == MHEG5_CLS_BOOLVAR))
            (void)var_write_int(eng, var, 1);
        break;
    }
    case MHEG5_ACT_SETBITMAPDECODEOFFSET: { /* Bitmap 解碼偏移 */
        if (t && t->cls == MHEG5_CLS_BITMAP) {
            t->u.bitmap.decode_off_x = (int32_t)val_int_r(eng, &a->p[0]);
            t->u.bitmap.decode_off_y = (int32_t)val_int_r(eng, &a->p[1]);
            dirty = 1;
        }
        break;
    }
    case MHEG5_ACT_GETBITMAPDECODEOFFSET: {
        m5object_t *var = val_obj(eng, &a->p[0]);
        m5object_t *var2 = val_obj(eng, &a->p[1]);
        if (t && t->cls == MHEG5_CLS_BITMAP) {
            if (var && var->cls == MHEG5_CLS_INTVAR)
                (void)var_write_int(eng, var, t->u.bitmap.decode_off_x);
            if (var2 && var2->cls == MHEG5_CLS_INTVAR)
                (void)var_write_int(eng, var2, t->u.bitmap.decode_off_y);
        }
        break;
    }
    case MHEG5_ACT_SETSLIDERPARAMETERS: {   /* Slider(min, max, step, portion) */
        if (t && t->cls == MHEG5_CLS_SLIDER) {
            int64_t mn = val_int_r(eng, &a->p[0]);
            int64_t mx = val_int_r(eng, &a->p[1]);
            t->u.slider.min_val = (int32_t)mn;
            t->u.slider.max_val = (int32_t)mx;
            t->u.slider.step = (int32_t)val_int_r(eng, &a->p[2]);
            if (a->p[3].kind != M5_VAL_NONE)
                t->u.slider.portion = (int32_t)val_int_r(eng, &a->p[3]);
            if (t->u.slider.value < t->u.slider.min_val)
                t->u.slider.value = t->u.slider.min_val;
            if (t->u.slider.value > t->u.slider.max_val)
                t->u.slider.value = t->u.slider.max_val;
            dirty = 1;
        }
        break;
    }
    case MHEG5_ACT_SETCELLPOSITION:
    case MHEG5_ACT_SETFOCUSPOSITION:
    case MHEG5_ACT_GETFOCUSPOSITION:
    case MHEG5_ACT_SETCURSORSHAPE:
    case MHEG5_ACT_SETCACHEPRIORITY:
    case MHEG5_ACT_SETSPEED:
    case MHEG5_ACT_SCALEVIDEO:
    case MHEG5_ACT_SETVIDEODECODEOFFSET:
    case MHEG5_ACT_GETVIDEODECODEOFFSET:
    case MHEG5_ACT_SETINPUTMASK:
    case MHEG5_ACT_OPENCONNECTION:
    case MHEG5_ACT_CLOSECONNECTION:
    case MHEG5_ACT_CLONE:
        /* 低頻/進階動作：安全容錯略過（與舊行為一致，惟不再印
         * 「not implemented」噪音——呢啲係刻意唔做，唔係缺失）*/
        m5_log(eng, 3, "action %d 記錄忽略（低頻/進階）", a->tag);
        break;

    /* ---- 未實作 → 容錯忽略 ---- */
    default:
        m5_log(eng, 3, "action %d not implemented (skipped)", a->tag);
        break;
    }
    return dirty;
}

int mheg5_run_actions(m5engine_t *eng, m5action_t *act)
{
    int dirty = 0;
    int was_quitting = eng->quitting;
    for (; act; act = act->next) {
        dirty |= mheg5_run_action(eng, act);
        if (!was_quitting && eng->quitting) break;
    }
    return dirty;
}
