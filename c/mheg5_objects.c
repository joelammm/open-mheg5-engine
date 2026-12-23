/*
 * mheg5_objects.c — MHEG-5 物件解碼與群組管理
 * ====================================================
 * 兩階段: BER → m5asn1node 樹 (mheg5_asn1) → 本檔建構 m5group/m5object
 * 對應 MHEG-5 之 fpa1_* + asn1_create_* 建構模組
 */
#include "mheg5_objects.h"
#include "mheg5_engine.h"
#include "mheg5_util.h"
#include <stdio.h>

/* ---------- 小工具 ---------- */
static void *galloc(m5group_t *g, uint32_t size)
{
    return m5_pool_alloc(&g->pool, size);
}

/* ---------- v2.9.41：IMPLICIT 屬性雙形式讀取 ----------
 * ISO 13522-5 模組屬性以 IMPLICIT 標籤編碼時，BER 為 primitive
 * （如 [56] TRUE = 9F 38 01 FF）：值直接喺節點自身 content，
 * children==NULL，而 prim_prep 只對 universal 類節點設 int_valid
 * → context 類 primitive 節點 mheg5_asn1_bool/int 讀唔到值。
 * 舊版一律讀 c->children → mheg5_asn1_bool(NULL)=0：
 *   ① [56] :InitiallyActive 顯式 TRUE 恒解成 FALSE → Link 永久死臂
 *     （link 1016〔303 src=101〕喺 303 被 raise 4 次下從未 fire
 *      —— 獨立審計 harness 代碼級重現，條件 log 與正常全同＝
 *      現有日誌完全隱形）；
 *   ② [65] :InitiallyAvailable TRUE → 渲染層可用性過濾直接唔繪；
 *   ③ [67] :OriginalValue IMPLICIT → 值整個丟失（OctVar 冇緩衝 →
 *     GetTextData 回寫靜默 no-op —— 1016 fire 咗欄仍空嘅後半病）。
 * 統一讀法：constructed → 讀首 child（顯式形式照舊）；primitive →
 * 讀自身 content（隱式形式新通路）。兩形式都唔會再靜靜反轉。 */
static int m5_node_bool(const m5asn1node_t *c)
{
    if (!c) return 0;
    if (c->constructed && c->children)
        return mheg5_asn1_bool(c->children);
    if (c->int_valid)
        return c->as_int != 0;
    return (c->content_len > 0 && c->content[0] != 0);
}

static int64_t m5_node_int(const m5asn1node_t *c)
{
    if (!c) return 0;
    if (c->constructed && c->children)
        return mheg5_asn1_int(c->children);
    if (c->int_valid)
        return c->as_int;
    if (c->content_len == 0 || c->content_len > 8) return 0;
    uint64_t v = (c->content[0] & 0x80) ? ~(uint64_t)0 : 0;
    for (uint32_t i = 0; i < c->content_len; i++)
        v = (v << 8) | c->content[i];
    return (int64_t)v;
}

/* v2.9.41：Justification 枚舉正規化 —— 真流值 start=1/end=43/centre=44/
 * justified=45（ISO 13522-5 Justification；垂直 vert=46/horiz=47 併入
 * 對齊語義）。內部規範：0=start 1=centre 2=end 3=justified。舊編碼
 * 0..3 原值照舊通行（向後相容 v29xx 夾具）。 */
static int m5_norm_just(int64_t raw)
{
    switch ((int)raw) {
    case 1:  return 0;                       /* start */
    case 43: return 2;                       /* end */
    case 44: return 1;                       /* centre */
    case 45: return 3;                       /* justified */
    case 46: return 1;                       /* vert（垂直居中） */
    case 47: return 0;                       /* horiz */
    default:
        return (raw >= 0 && raw <= 3) ? (int)raw : 0;
    }
}

/* ---------- 前置宣告 ---------- */
static m5asn1node_t *mheg5_asn5_find_data(m5asn1node_t *list);
static m5action_t *decode_action_list(m5engine_t *eng, m5group_t *g,
                                       const m5asn1node_t *first);

/* v2.9.65（audit P2/DoS）：群組資源上限 —— m5object_t 內嵌 2048B
 * 文字緩衝（entry_text）等重型欄位，惡意/損壞輪播檔塞極多成分即
 * heap 放大攻擊面。每群組物件 ≤4096、pool 已用量 ≤16MB（軟上限）；
 * 超限 group_new_obj 返回 NULL，decode_ingredient 以
 * MHEG5_ERR_MEMORY 容錯略過該成分（解碼照常收尾，不拖垮其他成分）。 */
#define M5_GROUP_OBJ_MAX 4096
#define M5_GROUP_POOL_SOFT_MAX (16u * 1024 * 1024)

static m5object_t *group_new_obj(m5engine_t *eng, m5group_t *g, int cls)
{
    if (g->obj_count >= M5_GROUP_OBJ_MAX) {
        m5_set_error(eng, "group obj cap %u exceeded (cls=%d)",
                     (unsigned)M5_GROUP_OBJ_MAX, cls);
        m5_log(eng, 1, "群組物件上限 %u 超限（cls=%d）— 拒絕新成分",
               (unsigned)M5_GROUP_OBJ_MAX, cls);
        return NULL;
    }
    {
        uint32_t blocks = 0, bytes = 0;
        m5_pool_stats(g->pool, &blocks, &bytes);
        if (bytes + sizeof(m5object_t) > M5_GROUP_POOL_SOFT_MAX) {
            m5_set_error(eng, "group pool soft cap exceeded (%uB)", bytes);
            m5_log(eng, 1,
                   "群組 pool 軟上限 16MB 超限（已用 %uB）— 拒絕新成分",
                   bytes);
            return NULL;
        }
    }
    if (g->obj_count >= g->obj_cap) {
        uint32_t ncap = g->obj_cap ? g->obj_cap * 2 : 32;
        m5object_t **narr = (m5object_t **)malloc(sizeof(void *) * ncap);
        if (!narr) return NULL;
        if (g->objs) {
            memcpy(narr, g->objs, sizeof(void *) * g->obj_count);
            free(g->objs);
        }
        g->objs = narr;
        g->obj_cap = ncap;
    }
    m5object_t *o = (m5object_t *)galloc(g, sizeof(m5object_t));
    if (!o) return NULL;
    memset(o, 0, sizeof(m5object_t));
    o->cls = cls;
    o->owner = g;
    o->is_available = 1;
    o->obj_num = -1;
    g->objs[g->obj_count++] = o;
    return o;
}

m5object_t *mheg5_group_find(m5group_t *g, int32_t obj_num)
{
    if (!g) return NULL;
    for (uint32_t i = 0; i < g->obj_count; i++) {
        if (g->objs[i]->obj_num == obj_num) return g->objs[i];
    }
    /* 虛擬 Timer: 引擎內部按需建立 (UK 規範: Timer 非編碼成分, SetTimer 動態參照) */
    return NULL;
}

/* ---------- v2.9.34：文字內容雙軌存取 ---------- */

const char *mheg5_text_get(const m5object_t *o)
{
    if (!o) return "";
    if (o->u.text.entry_big && o->u.text.entry_big_len)
        return (const char *)o->u.text.entry_big;
    return o->u.text.entry_text;
}

uint32_t mheg5_text_len(const m5object_t *o)
{
    if (!o) return 0;
    if (o->u.text.entry_big && o->u.text.entry_big_len)
        return o->u.text.entry_big_len;
    return (uint32_t)strlen(o->u.text.entry_text);
}

int mheg5_text_set(m5object_t *o, const void *src, uint32_t len)
{
    if (!o || !src) return 0;
    const uint8_t *s = (const uint8_t *)src;
    if (len < sizeof(o->u.text.entry_text)) {
        /* 細軌：內嵌緩衝（附 NUL 終止）*/
        int changed = (memcmp(o->u.text.entry_text, s, len) != 0 ||
                       o->u.text.entry_text[len] != 0);
        if (changed) {
            memcpy(o->u.text.entry_text, s, len);
            o->u.text.entry_text[len] = 0;
        }
        o->u.text.entry_big_len = 0;      /* 大內容失效（回落細軌）*/
        return changed;
    }
    /* 大軌：malloc 緩衝 —— 容量制重用；增長時 free 舊再配
     * （唔用 group pool：直播 SetData(CONTREF) 週期性重灌下
     * pool 只升唔降 = 無限增長；malloc + 容量制 = 有界）*/
    if (o->u.text.entry_big_cap < len + 1) {
        uint32_t ncap = len + 1;
        uint8_t *nb = (uint8_t *)malloc(ncap);
        if (!nb) return 0;                /* OOM —— 保留舊內容（容錯）*/
        free(o->u.text.entry_big);
        o->u.text.entry_big = nb;
        o->u.text.entry_big_cap = ncap;
    }
    int changed = (o->u.text.entry_big_len != len ||
                   memcmp(o->u.text.entry_big, s, len) != 0);
    if (changed) {
        memcpy(o->u.text.entry_big, s, len);
        o->u.text.entry_big[len] = 0;
    }
    o->u.text.entry_big_len = len;
    /* 細軌同步前 2047B（視覺回落／舊直欄位讀取者之一致性）*/
    uint32_t sn = len < sizeof(o->u.text.entry_text) - 1
                      ? len : (uint32_t)sizeof(o->u.text.entry_text) - 1;
    memcpy(o->u.text.entry_text, s, sn);
    o->u.text.entry_text[sn] = 0;
    return changed;
}

/* ---------- v2.9.38：ListGroup 項目操作 ----------
 * :Items 動態陣列（malloc 容量制——直播 app 週期 AddItem/DelItem
 * 重灌下 pool 只升唔降；destroy_group 統一釋放）。解碼（[71]）與
 * AddItem 動作共用一套存取。 */
int mheg5_list_add(m5object_t *list, const m5objref_t *ref)
{
    if (!list || !ref) return -1;
    if (list->u.tgroup.item_count >= 4096) return -1;
    if (list->u.tgroup.item_count >= list->u.tgroup.item_cap) {
        uint32_t ncap = list->u.tgroup.item_cap
                            ? list->u.tgroup.item_cap * 2 : 16;
        if (ncap > 4096) ncap = 4096;          /* 上限防惡意流 */
        /* 兩平行陣列一致增長：items 先指派（realloc 可能已搬移），
         * sel 失敗 → 保留增長後 items（容量標記唔升——陣列大於 cap
         * 安全），本輪加項失敗下輪重試。 */
        m5objref_t *ni = (m5objref_t *)realloc(list->u.tgroup.items,
                                                ncap * sizeof(m5objref_t));
        if (!ni) return -1;
        list->u.tgroup.items = ni;
        uint8_t *ns = (uint8_t *)realloc(list->u.tgroup.item_sel, ncap);
        if (!ns) return -1;
        list->u.tgroup.item_sel = ns;
        list->u.tgroup.item_cap = ncap;
    }
    list->u.tgroup.items[list->u.tgroup.item_count] = *ref;
    list->u.tgroup.item_sel[list->u.tgroup.item_count] = 0;
    return (int)list->u.tgroup.item_count++;
}

int mheg5_list_find(const m5object_t *list, int32_t obj_num,
                    const uint8_t *gid, uint8_t gid_len)
{
    if (!list || !list->u.tgroup.items) return -1;
    for (uint32_t i = 0; i < list->u.tgroup.item_count; i++) {
        const m5objref_t *it = &list->u.tgroup.items[i];
        if (it->obj_num != obj_num) continue;
        if (gid_len == 0 || it->group_len == 0) {
            if (gid_len != it->group_len && gid_len != 0) continue;
            return (int)i;                      /* 內部參考寬鬆比對 */
        }
        /* v2.9.40：正規化比對（前導斜線/DSM:// 前綴/相對後綴——
         * m5_gid_norm_cmp，詳見 mheg5_util.c） */
        if (m5_gid_norm_cmp(it->group_id, it->group_len, gid, gid_len))
            return (int)i;
    }
    return -1;
}

int mheg5_list_del(m5object_t *list, int idx)
{
    if (!list || idx < 0 || (uint32_t)idx >= list->u.tgroup.item_count)
        return 0;
    m5objref_t *items = list->u.tgroup.items;
    for (uint32_t i = (uint32_t)idx; i + 1 < list->u.tgroup.item_count; i++) {
        items[i] = items[i + 1];
        if (list->u.tgroup.item_sel)
            list->u.tgroup.item_sel[i] = list->u.tgroup.item_sel[i + 1];
    }
    list->u.tgroup.item_count--;
    /* 焦點/捲動位置對齊（刪項後夾回界內） */
    if (list->u.tgroup.selected_idx >= (int32_t)list->u.tgroup.item_count)
        list->u.tgroup.selected_idx = (int32_t)list->u.tgroup.item_count - 1;
    if (list->u.tgroup.first_visible >= (int32_t)list->u.tgroup.item_count)
        list->u.tgroup.first_visible =
            (int32_t)(list->u.tgroup.item_count ? list->u.tgroup.item_count - 1 : 0);
    return 1;
}

/* ---------- 參考/顏色/位置解析 ---------- */

/* v2.9.18: is_univ_seq —— universal SEQUENCE 雙形式判定：
 *   tag_no 0x10（16）：標準 BER（tag byte 0x30 — 真流 TVB 廣播數據）
 *   tag_no 0x30（48）：自家 fixture pseudo-SEQ（3F 30 高 tag 形式 —
 *                      歷史測試 fixture 廣泛使用，必須兼容）
 * v2.9.17 前只認 0x30（fixture pseudo）；標準形式令 Link 條件解碼
 * 始終走「包裝層遞迴拆散」死路 —— 紅鍵斷鏈根因（見 CHANGES-v2.9.18）。 */
static int is_univ_seq(const m5asn1node_t *n)
{
    return n && n->tag_class == 0 &&
           (n->tag_no == 0x10 || n->tag_no == 0x30);
}

/* GenericObjectReference: universal SEQUENCE{gid,num} | universal INTEGER */
static int decode_objref(const m5asn1node_t *node, m5objref_t *ref)
{
    memset(ref, 0, sizeof(*ref));
    if (!node) return 0;
    if (node->tag_class == 0 && is_univ_seq(node)) {
        /* 外部參考 */
        m5asn1node_t *c = node->children;
        m5asn1node_t *gid = mheg5_asn1_find_univ(c, 0x04);
        m5asn1node_t *num = mheg5_asn1_find_univ(c, 0x02);
        if (gid) {
            ref->group_len = gid->content_len < 24 ? gid->content_len : 24;   /* v2.9.22: 12→24 */
            memcpy(ref->group_id, gid->content, ref->group_len);
        }
        if (num) ref->obj_num = (int32_t)mheg5_asn1_int(num);
        return 1;
    }
    if (node->tag_class == 0 && node->tag_no == 0x02) {
        ref->obj_num = (int32_t)mheg5_asn1_int(node);
        ref->group_len = 0;
        return 1;                                   /* 內部參考 */
    }
    /* 間接參考 (變數): 上層包裝 — 暫不支援 */
    return 0;
}

/* ---- 延遲解析 (啟用期) ---- */
m5object_t *mheg5_lookup(m5engine_t *eng, int32_t num,
                         const uint8_t *gid, uint8_t gid_len)
{
    if (!eng) return NULL;
    m5group_t *g = NULL;
    if (gid_len) {
        /* 外部參考: 先 app 後 scene 比對群組 id
         * v2.9.40：正規化比對——真流 ObjectReference gid 帶前導斜線
         * （如 "/inews/s/100.m"）vs 群組 id 取自 VFS 路徑無斜線
         * （"inews/s/100.m"）：舊版 raw memcmp 首字節即 miss →
         * 所有帶 gid 動作目標（ACTIVATE 1020／SETDATA 欄位／
         * CALL 常駐程式）全部解析為 NULL 靜靜跳過。詳見
         * m5_gid_norm_cmp（mheg5_util.c）。 */
        if (eng->app && m5_gid_norm_cmp(eng->app->group_id,
                                        eng->app->group_len, gid, gid_len))
            g = eng->app;
        else if (eng->scene &&
                 m5_gid_norm_cmp(eng->scene->group_id,
                                 eng->scene->group_len, gid, gid_len))
            g = eng->scene;
    } else {
        /* v2.9.29：內部參考 —— 現行場景優先，miss 回退應用。
         * 舊版 `g = scene ? scene : app`（二選一）—— 場景存在時
         * app 範圍物件（共享 boot app 'a' 內嘅 Link/ResidentProgram/
         * 變數）永遠查唔到。真流股票場景 inews/s/100.m link 1020
         * CALL×7 目標（場景 56 物件無一對號 → 大量目標實為 app 範圍）
         * 全部靜靜跳過 → 資料解析鏈斷（2026-09-22 真機 log 實證：
         * link 1020 fired 後 7 個 Call 零 log 零效果）。ISO 13522-5
         * 語義：動作目標可屬現行場景或所屬 Application。 */
        if (eng->scene) {
            m5object_t *o = (num == 0) ? (m5object_t *)eng->scene
                                       : mheg5_group_find(eng->scene, num);
            if (o) return o;
            g = eng->app;
        } else {
            g = eng->app;
        }
    }
    if (!g) return NULL;
    if (num == 0) return (m5object_t *)g;            /* 群組本身 */
    return mheg5_group_find(g, num);
}

m5object_t *mheg5_action_target(m5engine_t *eng, const m5action_t *a)
{
    if (!a || a->target_num < 0) return NULL;
    return mheg5_lookup(eng, a->target_num, a->target_gid, a->target_gid_len);
}

m5object_t *mheg5_val_obj(m5engine_t *eng, const m5val_t *v)
{
    if (!v) return NULL;
    if (v->kind != M5_VAL_OBJREF && v->kind != M5_VAL_INDIRECT) return NULL;
    return mheg5_lookup(eng, v->obj_num, v->gid, v->gid_len);
}

/* 從 ASN.1 節點抽取參考編號 (不解析) —— 供動作/條件解碼用 */
static int ref_from_node(const m5asn1node_t *node, int32_t *num,
                         uint8_t *gid, uint8_t *gid_len)
{
    if (!node) return 0;
    const m5asn1node_t *real = node;
    if (real->tag_class == 2 && (real->tag_no == 228 || real->tag_no == 236)) {
        real = real->children;
        if (!real) return 0;
    }
    if (real->tag_class == 0 && is_univ_seq(real)) {
        m5asn1node_t *g = mheg5_asn1_find_univ(real->children, 0x04);
        m5asn1node_t *n = mheg5_asn1_find_univ(real->children, 0x02);
        if (g && g->content) {
            *gid_len = g->content_len < 24 ? g->content_len : 24;   /* v2.9.22: 12→24 */
            memcpy(gid, g->content, *gid_len);
        } else *gid_len = 0;
        *num = n ? (int32_t)mheg5_asn1_int(n) : 0;
        return 1;
    }
    if (real->tag_class == 0 && real->tag_no == 0x02) {
        *num = (int32_t)mheg5_asn1_int(real);
        *gid_len = 0;
        return 1;
    }
    return 0;
}

/* Colour: INTEGER(palette index) | OCTETSTRING(RGB[A]) */
static void decode_colour(const m5asn1node_t *node, m5color_val_t *out)
{
    if (!node) return;
    /* 兼容 context-specific 包裝 [230] index / [231] direct */
    if (node->tag_class == 2 && (node->tag_no == 230 || node->tag_no == 231) && node->children) {
        node = node->children;
    }
    memset(out, 0, sizeof(*out));
    if (node->tag_class == 0 && node->tag_no == 0x02) {
        out->is_index = 1;
        out->index = (int32_t)mheg5_asn1_int(node);
        /* 預設調色盤近似 (0=黑..15=白) */
        static const uint32_t pal[16] = {
            0xFF000000, 0xFF800000, 0xFF008000, 0xFF804000,
            0xFF000080, 0xFF800080, 0xFF008080, 0xFF808080,
            0xFF404040, 0xFFFF0000, 0xFF00FF00, 0xFFFFFF00,
            0xFF0000FF, 0xFFFF00FF, 0xFF00FFFF, 0xFFFFFFFF,
        };
        out->direct.argb = ((out->index >= 0) && (out->index < 16))
                           ? pal[out->index] : 0xFF000000;
        out->alpha = 0;
        return;
    }
    if ((node->tag_class == 0 && node->tag_no == 0x04)
        || (node->tag_class == 2 && !node->children && node->content && node->content_len >= 3)) {
        out->is_index = 0;
        uint32_t len = node->content_len;
        if (len >= 3) {
            out->direct.ch.r = node->content[0];
            out->direct.ch.g = node->content[1];
            out->direct.ch.b = node->content[2];
            /* v2.9.44：MHEG transparency 語義修正（黑格根因）——
             * ISO 13522-5 4-byte 色第 4 octet 係 transparency：
             * 0=不透明、255=全透明；Android alpha 剛好掉轉
             * （0=全透明、255=不透明）。 */
            out->direct.ch.a = (len >= 4) ? (uint8_t)(0xFFu - node->content[3]) : 0xFFu;
        }
        out->alpha = (len >= 4) ? node->content[3] : 0;
        return;
    }
    if (node->tag_class == 2 && !node->children && node->content && node->content_len >= 1 && node->content_len <= 2) {
        out->is_index = 1;
        int32_t idx = 0;
        for (uint32_t i = 0; i < node->content_len; i++) idx = (idx << 8) | node->content[i];
        out->index = idx;
        static const uint32_t pal[16] = {
            0xFF000000, 0xFF800000, 0xFF008000, 0xFF804000,
            0xFF000080, 0xFF800080, 0xFF008080, 0xFF808080,
            0xFF404040, 0xFFFF0000, 0xFF00FF00, 0xFFFFFF00,
            0xFF0000FF, 0xFFFF00FF, 0xFF00FFFF, 0xFFFFFFFF,
        };
        out->direct.argb = ((out->index >= 0) && (out->index < 16))
                           ? pal[out->index] : 0xFF000000;
        out->alpha = 0;
        return;
    }
    out->direct.argb = 0xFF000000;
}

/* NewColour: [230] index | [231] direct | 裸 Colour */
static void decode_newcolour(const m5asn1node_t *node, m5color_val_t *out)
{
    if (node && node->tag_class == 2 &&
        (node->tag_no == 230 || node->tag_no == 231)) {
        node = node->children;        /* 取包裝內值 */
    }
    decode_colour(node, out);
}

/* XYPosition: SEQUENCE{ x, y } — 也接受兩個 INTEGER 併列 */
static int decode_xy(const m5asn1node_t *node, m5pos_t *x, m5pos_t *y)
{
    if (!node) return 0;
    if (node->tag_class == 0 && is_univ_seq(node)) {
        m5asn1node_t *a = mheg5_asn1_find_univ(node->children, 0x02);
        m5asn1node_t *b = a ? mheg5_asn1_find_univ(a->next, 0x02) : NULL;
        if (a && b) {
            *x = (m5pos_t)mheg5_asn1_int(a);
            *y = (m5pos_t)mheg5_asn1_int(b);
            return 1;
        }
    }
    /* v2.9.16: 真流直排形式 — [77]/[76] 內直接兩個 INTEGER 無 SEQ 包裝。
     * 真機 a 檔 dump 實證：BF 4D 06 02 01 00 02 01 00（位置 0,0）、
     * BF 4C 08 02 02 02 D0 02 02 02 40（框 720×576）— Stream 之下無徵狀，
     * Bitmap 直排時 box 全 0 → 零面積繪製。 */
    if (node->tag_class == 0 && node->tag_no == 0x02) {
        const m5asn1node_t *b = node->next;
        if (b && b->tag_class == 0 && b->tag_no == 0x02) {
            *x = (m5pos_t)mheg5_asn1_int((m5asn1node_t *)node);
            *y = (m5pos_t)mheg5_asn1_int((m5asn1node_t *)b);
            return 1;
        }
    }
    return 0;
}

/* ReferencedContent: SEQUENCE { [69] contref(OCTETS), [60] size, [61] prio }
 * 或直接 OCTET STRING
 * v2.9.16: 真流實證（用戶機 sub1.m Bitmap content path 空）— 舊三路只掃一層，
 * 覆蓋唔到全部真廣播排列。改為限深遞迴搜尋第一個帶內容嘅 [69]/OCTET 節點：
 *   [58]{SEQ{OCTET}}        ← a 檔 Stream 實證形式（"rec://svc/cur"）
 *   [58]{SEQ{[69]{OCTET}}}  ← 標準 ReferencedContentType 包裝
 *   [58]{[69] primitive}     ← 直達
 *   [69] primitive 直達      ← ingredient 層直挂（新增 case MHEG5_CLS_CONTREF）
 *   雙重 [58]/[236] 包裝     ← 剝殼循環照舊
 * 限深 3 — 防止跌入無關深層（如 [60] size 後嘅其他 OCTET）。 */
static const m5asn1node_t *find_ref_node(const m5asn1node_t *n, int depth)
{
    for (; n; n = n->next) {
        if (n->tag_class == 2 && n->tag_no == 69 && !n->constructed &&
            n->content_len)
            return n;                       /* [69] primitive 直用 */
        if (n->tag_class == 0 && n->tag_no == 0x04 && n->content_len)
            return n;                       /* OCTET STRING 直用 */
        if (n->constructed && depth > 0) {  /* constructed → 入內一層 */
            const m5asn1node_t *r = find_ref_node(n->children, depth - 1);
            if (r) return r;
        }
    }
    return NULL;
}

static int decode_content(const m5asn1node_t *node, m5content_ref_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!node) return 0;
    /* 容錯: 連續剝離 [58] / [236] 包裝層 (容忍雙重包裝) */
    while (node && node->tag_class == 2 &&
           (node->tag_no == 58 || node->tag_no == 236)) {
        node = node->children;
        if (!node) return 0;
    }
    const m5asn1node_t *cr = find_ref_node(node, 3);
    if (!cr || !cr->content) return 0;
    uint32_t len = cr->content_len;
    if (len >= sizeof(out->path) - 1) len = sizeof(out->path) - 1;
    memcpy(out->path, cr->content, len);
    out->path[len] = 0;
    out->len = len;
    return 1;
}

/* v2.9.44：行內內容識別（included content）—— [58] 內 OCTET 若含
 * 高位元組（Big5/CJK 廣播文字）或 CR/LF ＝ 內嵌文字，非檔案路徑。
 * 純 ASCII（真流全部路徑形態："/inews/s/png/100a.png"、
 * "rec://svc/cur"、"ram:xxx"）維持路徑語義 —— 零回歸風險：
 * 純 ASCII 英文行內文字今日同行為（當路徑 miss），顯式改進
 * 只落在確定係文字嘅形態。 */
static int octet_is_inline_text(const char *p, uint32_t len)
{
    if (!p || len == 0) return 0;
    int has_path_sep = 0;
    for (uint32_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)p[i];
        if (ch >= 0x80 || ch == '\r' || ch == '\n') return 1;
        if (ch == '/' || ch == ':' || ch == '.') has_path_sep = 1;
    }
    /* 純 ASCII 且不含路徑分隔符（'/' ':' '.'）— 例如股票代號預設值 "0001"、短標籤等，
     * 屬行內文字（included content），非 DSM-CC 檔案路徑。 */
    return !has_path_sep;
}

/* FontRef / 字型屬性: [13] FONT(ObjRef) | [232] name | [233] fontref | [234] size
 *
 * v2.9.45：字體名稱解析 —— 舊版只讀 [234] 尺寸、名稱一律留預設
 * "rec://font/uk1"（仲要從未被消費）→ draw-ops 無字體資訊 → Java
 * 端只能用 Android 系統字體（用戶實報 v2.9.44「唔係原本渲染字體，
 * 係透過 Android 程式渲染，整體還原度一般」）。
 *
 * 真流位元組對證（ch85/s/100.m @452，8 個 Text 全部同款）：
 *   [86] OriginalFont { UNIVERSAL 04 0E "rec://font/hk1" }
 * —— 字體名以行內 OCTET STRING 攜帶。規範形式 [232] name / [233]
 * fontref（constructed 包裝，內層 OCTET）同樣支援；[43] FontAttributes
 * 可能名＋尺寸並列（兄妹節點）→ 逐個走訪。
 *
 * 名稱消費：mheg5_render.c font_id_of() → draw-ops aux 欄 →
 * MhegView 揀 Typeface（hk1 → assets/fonts/hk1.ttf 等效字體）。 */
static void decode_font(const m5asn1node_t *node, m5font_attrs_t *f)
{
    f->size = 24;                                 /* 預設字高 */
    m5_strlcpy(f->font_name, "rec://font/uk1", sizeof(f->font_name));
    if (!node) return;
    for (const m5asn1node_t *p = node; p; p = p->next) {
        if (p->tag_class == 2 && p->tag_no == 234) {           /* 新尺寸 */
            m5asn1node_t *v = p->children;
            if (v) f->size = (int32_t)mheg5_asn1_int(v);
            continue;
        }
        const m5asn1node_t *name_node = NULL;
        if (p->tag_class == 0 && p->tag_no == 4) {
            name_node = p;                       /* 行內 OCTET STRING */
        } else if (p->tag_class == 2
                   && (p->tag_no == 232 || p->tag_no == 233)) {
            name_node = mheg5_asn1_find_univ(p->children, 4); /* 包裝內層 */
        } else if (p->constructed) {
            name_node = mheg5_asn1_find_univ(p->children, 4); /* 泛用容錯 */
        }
        if (name_node) {
            char name[64];
            int n = mheg5_asn1_octets(name_node, (uint8_t *)name,
                                       sizeof(name) - 1);
            if (n > 0) {
                name[n] = 0;
                if (name[0])
                    m5_strlcpy(f->font_name, name, sizeof(f->font_name));
            }
        }
    }
}

/* ---------- 動作解碼 ---------- */
static void val_from_node(m5engine_t *eng, m5group_t *g, const m5asn1node_t *node,
                          m5val_t *v)
{
    (void)g;
    memset(v, 0, sizeof(*v));
    if (!node) return;
    /* 顏色 [230]/[231] 優先 — 避免落入泛用包裝範圍 */
    if (node->tag_class == 2 && (node->tag_no == 230 || node->tag_no == 231)) {
        v->kind = M5_VAL_COLOUR;
        decode_newcolour(node, &v->colour);
        return;
    }
    /* v2.9.23：[226]GINT{[236]INDIRECT{...}}＝標準 ":GInteger :IndirectRef n"
     * 間接變數引用 —— 保留間接性（kind=INDIRECT＋obj_num），同時 i＝編號
     * （舊 val_int 碼位照舊取到編號，向後相容）。舊版將 [226]/[236] 逐層
     * 剝殼成字面 INT → 間接比較值／變數複製全變常數（TestVariable 比較
     * 對另一變數值、SetVariable「變數←變數」複製均失效）。
     * v2.9.29 擴闊：[225..235] 泛用包裝（[227]GOSTRING 等）之 [236]
     * 內層同樣保留間接性 —— 舊版泛用剝殼把 [227]{[236]{INT n}} 剝成
     * 字面 INT（i=n）→ SetData/Append 以變數為源時誤做常數（真流
     * 股票場景「輸入框即時顯示」斷鏈成分）。[236] 裸形式（無泛用
     * 包裝 — 鬆散編碼器）一視同仁。 */
    if (node->tag_class == 2 && node->tag_no >= 225 && node->tag_no <= 235
        && node->constructed && node->children
        && node->children->tag_class == 2
        && node->children->tag_no == 236) {
        v->kind = M5_VAL_INDIRECT;
        if (!ref_from_node(node->children, &v->obj_num, v->gid, &v->gid_len))
            v->obj_num = 0;
        v->i = v->obj_num;
        return;
    }
    if (node->tag_class == 2 && node->tag_no == 236 && node->constructed
        && node->children) {
        v->kind = M5_VAL_INDIRECT;
        if (!ref_from_node(node, &v->obj_num, v->gid, &v->gid_len))
            v->obj_num = 0;
        v->i = v->obj_num;
        return;
    }
    /* 其餘泛用包裝 [225..236] */
    if (node->tag_class == 2 && node->tag_no >= 225 && node->tag_no <= 236) {
        node = node->children;
        if (!node) return;
    }
    if (node->tag_class == 0) {
        switch (node->tag_no) {
        case 0x02: v->kind = M5_VAL_INT;  v->i = mheg5_asn1_int(node); return;
        case 0x01: v->kind = M5_VAL_BOOL; v->i = mheg5_asn1_bool(node); return;
        case 0x0A: v->kind = M5_VAL_INT;  v->i = mheg5_asn1_int(node); return;
        case 0x04:
            v->kind = M5_VAL_OCTETS;
            v->octets = (uint8_t *)galloc(g, node->content_len + 1);
            if (v->octets) {
                memcpy(v->octets, node->content, node->content_len);
                v->octets[node->content_len] = 0;
                v->oct_len = node->content_len;
            }
            return;
        case 0x10:                                    /* ObjRef SEQ — 標準形式 */
        case 0x30:                                    /* ObjRef SEQ — fixture pseudo（v2.9.18 前誤作唯一形式） */
            v->kind = M5_VAL_OBJREF;
            ref_from_node(node, &v->obj_num, v->gid, &v->gid_len);
            return;
        default:
            if (node->constructed && node->children) {
                /* 位置/尺寸/顏色等建構型 */
                val_from_node(eng, g, node->children, v);
                return;
            }
            v->kind = M5_VAL_INT;
            v->i = mheg5_asn1_int(node);
            return;
        }
    }
    if (node->tag_class == 2) {
        /* 內容參考 [69]: primitive (內容直達) 或 constructed (含 OCTET STRING) */
        if (node->tag_no == 69) {
            v->kind = M5_VAL_CONTREF;
            const m5asn1node_t *inner = NULL;
            if (node->constructed) {
                /* 找內部 OCTET STRING / 整數 */
                for (inner = node->children; inner; inner = inner->next) {
                    if (inner->tag_class == 0 && inner->tag_no == 0x04) break;
                }
            }
            const uint8_t *src = inner ? inner->content :
                                 (node->constructed ? NULL : node->content);
            if (src) {
                uint32_t len = inner ? inner->content_len : node->content_len;
                if (len >= sizeof(v->contref) - 1) len = sizeof(v->contref) - 1;
                memcpy(v->contref, src, len);
                v->contref[len] = 0;
            }
            return;
        }
        if (node->constructed && node->children) {
            val_from_node(eng, g, node->children, v);
            return;
        }
    }
    v->kind = M5_VAL_INT;
    v->i = mheg5_asn1_int(node);
}

m5action_t *mheg5_decode_actions(m5engine_t *eng, m5group_t *g,
                                 const m5asn1node_t *list_node)
{
    if (!list_node) return NULL;
    /* list_node 本身若為動作標籤 → 直接當單一動作串列解 */
    if (list_node->tag_class == 2 && list_node->tag_no >= 115 &&
        list_node->tag_no <= 254) {
        return decode_action_list(eng, g, list_node);
    }
    return decode_action_list(eng, g, list_node->children);
}

/* v2.9.23：Call([120]) 參數結構直解 —— :GSI（GetServiceInfo）路由斷鏈
 * 修復之解碼半邊（BER 高標籤形式修正版）。
 * 真流 svr/105.m（TVB 共享路由場景，00:31/00:32 兩真機 session 位元組實證）：
 *   [120]Call{ INT 目標(900), INT item(1500),
 *              [30]SEQ{ [227]GOSTRING{[4]OCTET "rec://svc/cur"},
 *                       [226]GINT{ [236]INDIRECT{ INT 1882 } } } }
 * —— v2.9.22 誤讀：BER 高標籤 `BF 81 63` 解出 tag=227（GOSTRING）、
 * `BF 81 62`＝226（GINT）、`BF 81 6C`＝236（INDIRECT），舊分析當單 byte
 * `BF 63`=[99]／`BF 62`=[98]／`BF 6C`=[108] 落碼＋夾具 —— 離線測試全過、
 * 真機「[98]/[108] 結果變數缺失—參數結構未解出」全敗（GSI → 82/83 有值
 * 但冇回寫目標 → links 682/683/685 死鏈 → 卡死空白 105.m＝「MHEG5又壞
 * 掉了」）。另舊稱「[84] 16B 期望值」實為後隨動作 [212]SetVariable。
 * 權威表（mheg5_tags.h / vpa1_tgs.h 譜系）：227=generic-octet-string、
 * 226=generic-integer、236=indirect。
 * 掃描策略：參數樹全遞迴 —— [227] 取內含 universal OCTET（服務參考）；
 * [226] 內 [236]{INT} 取結果變數編號（GSI 回寫目標）。舊 [99]/[98]/[108]
 * 短標籤形式並存容錯（僅 v2.9.22 期夾具用，真流唔會出現）。 */
static void decode_gsi_params(m5action_t *act, const m5asn1node_t *params)
{
    for (const m5asn1node_t *n = params; n; n = n->next) {
        /* [227]GOSTRING（真流）／[99]（v2.9.22 夾具形式）＝服務參考 */
        if (n->tag_class == 2 && (n->tag_no == 227 || n->tag_no == 99)) {
            const m5asn1node_t *oc = n->constructed ? n->children : n;
            if (oc && oc->tag_class == 0 && oc->tag_no == 0x04
                && !act->svc_ref[0]) {
                uint32_t l = oc->content_len;
                if (l > sizeof(act->svc_ref) - 1) l = sizeof(act->svc_ref) - 1;
                memcpy(act->svc_ref, oc->content, l);
                act->svc_ref[l] = 0;
            }
            continue;
        }
    /* 【226】GINT{【236】INDIRECT{INT 結果變數}}（真流）／【98】/【108】（夾具）
     * v2.9.24：內層逐次寫入前再驗 res_var_count < 4 —— 舊版只喺外層
     * if 檢一次，【226】帶 ≥5 個子節點（惡意/損壞流）時 res_vars[4]
     * 越界寫入踩壞 pool 鄰件（heap corruption）。 */
        if (n->tag_class == 2 && n->tag_no == 226) {
            for (const m5asn1node_t *w = n->children; w; w = w->next) {
                if (act->res_var_count >= 4) break;
                const m5asn1node_t *ir = w;
                if (w->tag_class == 2 && w->tag_no == 236 && w->children)
                    ir = w->children;             /* 【236】INDIRECT 剝殼 */
                if (ir && ir->tag_class == 0 && ir->tag_no == 0x02)
                    act->res_vars[act->res_var_count++] =
                        (int32_t)mheg5_asn1_int(ir);
            }
            continue;
        }
        if (n->tag_class == 2 && n->tag_no == 108 && act->res_var_count < 4) {
            const m5asn1node_t *in = n->children;
            if (in && in->tag_class == 0 && in->tag_no == 0x02) {
                act->res_vars[act->res_var_count++] =
                    (int32_t)mheg5_asn1_int(in);
            }
            continue;
        }
        if (n->constructed && n->children)
            decode_gsi_params(act, n->children);   /* [98]/SEQ 包裝層下探 */
    }
}

/* v2.9.43：Call([120]) :SES 參數結構直解（八欄報價斷鏈修復之解碼半邊）。
 * 真流形式（ch83 inews / ch85 s/100.m link 1020 位元組實證）：
 *   [120]Call{ SEQ{gid"/a",INT 400}(目標), INT 旗標變數(50009),
 *              [30]SEQ{ [227]GOSTRING{[236]{INT 70001}},        ← 資料變數
 *                       [226]GINT{INT 1 | [236]{INT 50006}},    ← 位置
 *                       [227]GOSTRING{OCT "|" | [236]{INT 704} |
 *                             [236]{SEQ{"/a",INT 704}}},        ← 定界
 *                       [227]GOSTRING{[236]{INT 50007}},        ← 輸出欄位
 *                       [226]GINT{[236]{INT 50006}} } }         ← 輸出位置
 * 泛用 val_from_node 只留 SEQ 首子節點（其餘 4 參數全丟）→ 舊版
 * 「call resident SES 未實作」容錯略過之餘連參數都無得睇。呢度
 * 重建完整結構（同 decode_gsi_params 同款策略：參數樹定點掃描）。 */
static void decode_ses_params(m5action_t *act, const m5asn1node_t *params)
{
    /* 兄弟序列: <target-ref>(已剝) | INT 旗標變數 | SEQ{5 泛型} */
    const m5asn1node_t *flag_n = params;
    const m5asn1node_t *args_seq = params ? params->next : NULL;
    if (!flag_n || !args_seq) return;
    if (flag_n->tag_class == 0 && flag_n->tag_no == 0x02)
        act->ses_flag_var = (int32_t)mheg5_asn1_int(flag_n);
    if (!(args_seq->tag_class == 0 && is_univ_seq(args_seq)))
        return;                       /* 參數 SEQ 缺席 → 保持零值（容錯） */

    /* 五個泛型引數依序：資料/位置/定界/輸出/輸出位置。
     * 每個: [227]/[226] 包裝 → 內容 = 字面（INT/OCTET）或 [236] 間接
     * （INT 變數號 或 SEQ{gid, num} 帶 gid 變數參考）。 */
    int idx = 0;
    for (const m5asn1node_t *gn = args_seq->children; gn && idx < 5;
         gn = gn->next, idx++) {
        if (gn->tag_class != 2) continue;
        /* 剝 [227]/[226] 包裝 */
        const m5asn1node_t *inner = gn->constructed ? gn->children : gn;
        if (!inner) continue;
        /* [236] 間接殼 */
        const m5asn1node_t *ref = inner;
        if (ref->tag_class == 2 && ref->tag_no == 236 && ref->children)
            ref = ref->children;
        switch (idx) {
        case 0:                        /* 資料來源 OctVar（間接） */
            if (ref->tag_class == 0 && ref->tag_no == 0x02)
                act->ses_data_var = (int32_t)mheg5_asn1_int(ref);
            break;
        case 1:                        /* 位置：字面 INT 或間接變數 */
            if (ref->tag_class == 0 && ref->tag_no == 0x02) {
                if (inner != ref)
                    act->ses_pos_var = (int32_t)mheg5_asn1_int(ref);
                else
                    act->ses_pos_lit = mheg5_asn1_int(ref);
            }
            break;
        case 2:                        /* 定界：字面 OCTET / 間接變數（±gid） */
            if (ref->tag_class == 0 && ref->tag_no == 0x04) {
                uint32_t l = ref->content_len;
                if (l > sizeof(act->ses_search_lit) - 1)
                    l = sizeof(act->ses_search_lit) - 1;
                memcpy(act->ses_search_lit, ref->content, l);
                act->ses_search_lit[l] = 0;
            } else if (ref->tag_class == 0 && ref->tag_no == 0x02) {
                act->ses_search_var = (int32_t)mheg5_asn1_int(ref);
            } else if (ref->tag_class == 0 && is_univ_seq(ref)) {
                /* [236]{SEQ{gid, num}} —— 帶群組 id 之變數參考 */
                m5asn1node_t *gid_n = mheg5_asn1_find_univ(ref->children, 0x04);
                m5asn1node_t *num_n = mheg5_asn1_find_univ(ref->children, 0x02);
                if (num_n)
                    act->ses_search_var = (int32_t)mheg5_asn1_int(num_n);
                if (gid_n && gid_n->content) {
                    uint32_t gl = gid_n->content_len;
                    if (gl > sizeof(act->ses_search_gid)) gl = sizeof(act->ses_search_gid);
                    memcpy(act->ses_search_gid, gid_n->content, gl);
                    act->ses_search_gid_len = (uint8_t)gl;
                }
            }
            break;
        case 3:                        /* 輸出欄位 OctVar（間接） */
            if (ref->tag_class == 0 && ref->tag_no == 0x02)
                act->ses_out_var = (int32_t)mheg5_asn1_int(ref);
            break;
        case 4:                        /* 輸出位置 IntVar（間接） */
            if (ref->tag_class == 0 && ref->tag_no == 0x02)
                act->ses_outpos_var = (int32_t)mheg5_asn1_int(ref);
            break;
        }
    }
}

/* 動作鏈解碼核心: 從 first 起掃描動作標籤節點 */
static m5action_t *decode_action_list(m5engine_t *eng, m5group_t *g,
                                      const m5asn1node_t *first)
{
    m5action_t *head = NULL, *tail = NULL;
    for (const m5asn1node_t *an = first; an; an = an->next) {
        /* 容錯: universal SEQUENCE 包装 → 遞迴其內容 */
        if (an->tag_class == 0 && is_univ_seq(an) && an->constructed) {
            m5action_t *inner = decode_action_list(eng, g, an->children);
            if (inner) {
                if (!head) head = inner;
                else {
                    m5action_t *t2 = head;
                    while (t2->next) t2 = t2->next;
                    t2->next = inner;
                }
                /* 串接 tail */
                m5action_t *t3 = inner;
                while (t3->next) t3 = t3->next;
                tail = t3;
            }
            continue;
        }
        if (an->tag_class != 2) continue;
        if (an->tag_no < 115 || an->tag_no > 254) continue;   /* 非動作標籤 */
        m5action_t *act = (m5action_t *)galloc(g, sizeof(m5action_t));
        if (!act) break;
        memset(act, 0, sizeof(*act));
        act->tag = (int)an->tag_no;
        act->target_num = -1;
        act->target_gid_len = 0;
        /* 第一個子節點 = 目標參考 (存編號, 延遲解析) */
        m5asn1node_t *c = an->children;
        if (c) {
            if (!ref_from_node(c, &act->target_num, act->target_gid,
                               &act->target_gid_len))
                act->target_num = -1;
            c = c->next;
        }
        /* 其餘 = 參數 (最多 4) */
        int pi = 0;
        for (; c && pi < 4; c = c->next, pi++) {
            val_from_node(eng, g, c, &act->p[pi]);
        }
        /* v2.9.23：Call([120]) 參數結構直解 —— :GSI 服務識別路由。
         * 真流形式：Call{INT 目標, INT item, [30]SEQ{[227]GOSTRING svc-ref,
         * [226]GINT{[236]INDIRECT{INT 結果變數}}}（BER 高標籤）。泛用
         * val_from_node 對 SEQ 無結構語義 → 呢度重建結構化資訊。 */
        if (act->tag == 120 && an->children) {
            decode_gsi_params(act, an->children->next);
            /* v2.9.43：:SES 五引數結構直解（同款參數樹定點掃描；
             * 非 SES 形式自然零值 — run_resident_ses 自行容錯）。 */
            decode_ses_params(act, an->children->next);
        }
        if (tail) tail->next = act; else head = act;
        tail = act;
    }
    return head;
}

/* ---------- Link 條件解碼 ---------- */
static void decode_one_cond(m5engine_t *eng, m5group_t *g, m5object_t *o,
                            const m5asn1node_t *cn, m5link_cond_node_t **tail);

/* 判別: 此 SEQ 是否為真正的 LinkCondition (含 [300]/[301]/[333] 或
 * 裸純量成員), 抑或只是 SEQUENCE-OF 包裝層 (成員皆為 SEQ) */
static int is_real_cond(const m5asn1node_t *cn)
{
    if (!cn->constructed || !cn->children) return 0;
    if (cn->tag_class == 2) return 1;              /* context 標籤 → 條件 */
    if (!is_univ_seq(cn)) return 0;
    /* universal SEQ: 尋找條件特徵 */
    if (mheg5_asn1_find_ctx(cn->children, 300) ||
        mheg5_asn1_find_ctx(cn->children, 301) ||
        mheg5_asn1_find_ctx(cn->children, 333))
        return 1;                                  /* 含條件欄位 → 真條件 */
    /* 裸形式: 首成員為純量 (INTEGER src) → 真條件 */
    if (cn->children->tag_class == 0 &&
        (cn->children->tag_no == 0x02 || cn->children->tag_no == 0x0A))
        return 1;
    return 0;                                      /* 其餘 → 包裝層 */
}

static void decode_link_conds(m5engine_t *eng, m5group_t *g, m5object_t *o,
                              const m5asn1node_t *cond_seq)
{
    m5link_cond_node_t *tail = NULL;
    if (!cond_seq) return;
    /* v2.9.18: 裸形式（真流 TVB sub1.m 實證）—— [62] children 直接為
     * 純量成員（INT src、ENUM evt、[data]…，無 SEQ 包裝、無 [300]/[301]）。
     * 此時 [62] 節點本身即一個 LinkCondition → decode_one_cond 直解。 */
    {
        int n_children = 0, all_scalar = 1;
        for (const m5asn1node_t *c = cond_seq->children; c; c = c->next) {
            n_children++;
            if (c->constructed) { all_scalar = 0; break; }
        }
        if (n_children >= 2 && all_scalar) {
            decode_one_cond(eng, g, o, cond_seq, &tail);
            return;
        }
    }
    /* v2.9.41 F3（獨立審計 P0-3a）：首成員＝universal SEQ 外部參考
     * （SEQ{OCTET gid, INT num}）＋後隨 ENUM 兄弟 —— [62] 本身即一個
     * 條件。舊版將呢個 SEQ 當 SEQUENCE-OF 包裝層遞迴誤拆：SEQ 內
     * {OCTET,INT} 被當條件成員 → src=-1（OCTET 解唔出）、evt=num+301
     * （INT 101 當 EventType → 402 垃圾條件）→ link 永不 fire。 */
    {
        const m5asn1node_t *c0 = cond_seq->children;
        if (c0 && c0->tag_class == 0 && is_univ_seq(c0) && c0->children
            && c0->children->tag_class == 0 && c0->children->tag_no == 0x04
            && c0->next) {
            decode_one_cond(eng, g, o, cond_seq, &tail);
            return;
        }
    }
    for (const m5asn1node_t *cn = cond_seq->children; cn; cn = cn->next) {
        if (is_real_cond(cn)) {
            decode_one_cond(eng, g, o, cn, &tail);
        } else if (cn->constructed && cn->children) {
            /* SEQUENCE-OF 包裝層 → 遞迴下探 */
            decode_link_conds(eng, g, o, cn);
        }
        /* 動作節點等非條件內容 → 略過 (動作另於 ingredient 層掃描) */
    }
}

/* 單一 LinkCondition 解碼 — v2.9.41 統一六種真流編碼形式：
 *   F1 [62]{INT src, ENUM evt, [INT data]}             （TVB sub1.m 實證）
 *   F2 [62]{[300]{SEQ{OCT gid,INT src}},[301]{ENUM},
 *              [[333]{INT data}]}                      （ISO 包裝）
 *   F3 [62]{SEQ{OCT gid,INT src}, ENUM evt}            （裸成員＋外部 SEQ 源）
 *   F4 [62]{SEQ{INT src, ENUM evt}}                    （ISO 裸包裝 SEQ）
 *   F5 [62]{[300]{...},[301] primitive}                （IMPLICIT [301]）
 *   F6 [300]/[301]/[333] primitive（IMPLICIT）變體
 * 舊版缺口（獨立審計 P0-3）：F3 → SEQ 被當包裝層誤拆（src=-1、
 * evt=num+301=402 垃圾條件）；[301] IMPLICIT primitive children==NULL
 * → evt=0 永不 fire；[236] 間接 EventData 被丢 → 任意鍵誤觸發。 */
static void decode_one_cond(m5engine_t *eng, m5group_t *g, m5object_t *o,
                            const m5asn1node_t *cn, m5link_cond_node_t **tailp)
{
    {
        const m5asn1node_t *src_n = NULL, *type_n = NULL, *data_n = NULL;
        if (!cn->constructed || !cn->children) return;   /* 無子節點 → 非條件 */

        /* 源：[300] 包裝優先；否則第一個子節點（INT / SEQ 外部參考） */
        src_n = mheg5_asn1_find_ctx(cn->children, 300);
        if (src_n) {
            if (src_n->constructed && src_n->children)
                src_n = src_n->children;             /* [300]{SEQ/INT} 剝殼 */
            /* IMPLICIT [300] primitive：內容即參考 —— 留自身（m5_node_int 場）*/
        } else {
            src_n = cn->children;                   /* F1/F3/F4：首成員 = 源 */
        }

        /* 類型：[301] 包裝優先；否則「源之後嘅兄弟」；F4 則喺源 SEQ 內 */
        type_n = mheg5_asn1_find_ctx(cn->children, 301);
        if (!type_n) {
            type_n = src_n ? src_n->next : NULL;    /* F1/F3：源後兄弟 */
            if (type_n && type_n->tag_class == 2 &&
                (type_n->tag_no == 333 || type_n->tag_no == 62))
                type_n = NULL;                      /* 後隨係資料/條件 → 非類型 */
            if (!type_n && src_n->constructed) {
                /* F4：SEQ{INT src, ENUM evt} —— INT 後嘅 ENUM 就係類型 */
                const m5asn1node_t *prev_int = NULL;
                for (const m5asn1node_t *ic = src_n->children; ic; ic = ic->next) {
                    if (prev_int && ic->tag_class == 0 &&
                        (ic->tag_no == 0x0A || ic->tag_no == 0x02)) {
                        type_n = ic; break;
                    }
                    if (ic->tag_class == 0 && ic->tag_no == 0x02) prev_int = ic;
                }
            }
        }
        /* 資料：[333] 包裝或裸第三成員 */
        data_n = mheg5_asn5_find_data(cn->children);

        m5link_cond_node_t *ln = (m5link_cond_node_t *)galloc(g, sizeof(*ln));
        if (!ln) return;
        memset(ln, 0, sizeof(*ln));
        /* 事件源: 存編號, 延遲解析 (-1 = 任意/引擎級) */
        ln->cond.src_num = -1;
        if (src_n) {
            if (src_n->tag_class == 2 && src_n->tag_no == 300)
                src_n = src_n->constructed ? src_n->children : src_n;
            if (!ref_from_node(src_n, &ln->cond.src_num, ln->cond.src_gid,
                          &ln->cond.src_gid_len)) {
                /* v2.9.41：解不出源（奵形式）→ 揭盅而非靜靜 -1 */
                m5_log(eng, 2, "link cond 源解碼失敗（物件 %d —— 形式唔識）",
                       o->obj_num);
            }
        }
        if (ln->cond.src_num < 0) ln->cond.src_num = -1;
        /* 事件類型: 包裝 / 裸 ENUM-INT / IMPLICIT primitive 三形式 */
        int et = 0;
        if (type_n) {
            if (type_n->tag_class == 2 && type_n->tag_no == 301) {
                if (type_n->constructed && type_n->children) {
                    type_n = type_n->children;       /* [301]{ENUM} 剝殼 */
                } else {
                    /* IMPLICIT [301] primitive：內容即 ENUM 值 */
                    et = (int)(m5_node_int(type_n) + 301);
                    type_n = NULL;
                }
            }
            if (type_n) {
                if (type_n->tag_class == 2 && type_n->tag_no >= 302 &&
                    type_n->tag_no <= 332) {
                    et = (int)type_n->tag_no;               /* 標籤形式 */
                } else if (type_n->tag_class == 0) {
                    int64_t v = (type_n->int_valid)
                        ? type_n->as_int
                        : m5_node_int(type_n);             /* ENUMERATED 形式 */
                    et = (int)(v + 301);                    /* 1..31 → 302..332 */
                }
            }
        }
        ln->cond.event_type = et;
        /* 事件資料 */
        if (data_n) {
            if (data_n->tag_class == 2 && data_n->tag_no == 333) {
                if (data_n->constructed && data_n->children)
                    data_n = data_n->children;      /* [333]{INT} 剝殼 */
                else {
                    /* IMPLICIT [333] primitive：內容即整數 */
                    ln->cond.has_data = 1;
                    ln->cond.data_int = m5_node_int(data_n);
                    data_n = NULL;
                }
            }
            if (data_n) {
                ln->cond.has_data = 1;
                if (data_n->tag_class == 0 && data_n->tag_no == 0x02) {
                    ln->cond.data_int = mheg5_asn1_int(data_n);
                } else if (data_n->tag_class == 0 && data_n->tag_no == 0x04) {
                    uint32_t l = data_n->content_len;
                    if (l > 15) l = 15;
                    memcpy(ln->cond.data_octets, data_n->content, l);
                    ln->cond.data_oct_len = l;
                    ln->cond.data_int = (l >= 4) ?
                        ((int64_t)data_n->content[0] | ((int64_t)data_n->content[1] << 8) |
                         ((int64_t)data_n->content[2] << 16) | ((int64_t)data_n->content[3] << 24)) : 0;
                } else if (data_n->tag_class == 2 && data_n->tag_no >= 236) {
                    /* v2.9.41：[236]間接 EventData —— 舊版「略」→ has_data=1
                     * 而 data_int=0 → 任意鍵誤觸發。記低變數編號，匹配一刻
                     * 解現值（cond_match 端）。 */
                    const m5asn1node_t *iv = data_n->constructed
                        ? data_n->children : data_n;
                    ln->cond.data_var_num = (int32_t)m5_node_int(iv);
                } else if (data_n->children) {
                    /* GINT 包裝 */
                    const m5asn1node_t *in = data_n->children;
                    ln->cond.data_int = mheg5_asn1_int(in);
                }
            }
        }
        m5link_cond_node_t *tail = *tailp;
        if (tail) tail->next = ln; else o->u.link.conds = ln;
        *tailp = ln;
        /* v2.9.18 揭盅 + v2.9.41 診斷升級：gid（hex+長度）與 armed 狀態
         * —— 令「link 1016 從未 fire」喺真機 log 一眼分岔（審計 P0-1/P0-2
         * 隱形性封閉）。 */
        {
            char gidb[80]; size_t gl = 0;
            if (ln->cond.src_gid_len > 0) {
                gl += (size_t)snprintf(gidb + gl, sizeof(gidb) - gl, "gid=");
                for (int i = 0; i < ln->cond.src_gid_len && gl + 5 < sizeof(gidb); i++)
                    gl += (size_t)snprintf(gidb + gl, sizeof(gidb) - gl, "%02X",
                                           ln->cond.src_gid[i]);
                gl += (size_t)snprintf(gidb + gl, sizeof(gidb) - gl, "(%u)",
                                       ln->cond.src_gid_len);
            } else snprintf(gidb, sizeof(gidb), "gid=無");
            m5_log(eng, 2,
                   "link cond: 物件=%d evt=%d src=%d %s armed=%d data=%s%lld%s",
                   o->obj_num, ln->cond.event_type, ln->cond.src_num,
                   gidb, o->initially_active ? 1 : 0,
                   ln->cond.has_data ? "" : "(無)",
                   (long long)ln->cond.data_int,
                   ln->cond.data_var_num ? "（間接變數）" : "");
        }
    }
}

/* 輔助: 找 [333] 或裸資料成員 */
static m5asn1node_t *mheg5_asn5_find_data(m5asn1node_t *list)
{
    m5asn1node_t *n = mheg5_asn1_find_ctx(list, 333);
    if (n) return n;
    /* 裸形式: 第三個成員 */
    int i = 0;
    for (m5asn1node_t *c = list; c && i < 3; c = c->next, i++) {
        if (i == 2) return c;
    }
    return NULL;
}

/* ---------- 成分解碼 ---------- */
static int decode_ingredient(m5engine_t *eng, m5group_t *g, const m5asn1node_t *in)
{
    int cls = (int)in->tag_no;
    m5object_t *o = group_new_obj(eng, g, cls);
    if (!o) return MHEG5_ERR_MEMORY;

    /* 預設值 */
    o->transparency = 0;
    /* v2.9.35：Root :InitiallyAvailable 預設 true（ISO 13522-5 —— [65]
     * 缺席＝可用）。舊版 memset 預設 0：[65] 缺席嘅可見物件喺
     * group_activate 後 is_available=0，全靠渲染層唔過濾先冇整屏消失；
     * 配合 v2.9.35 渲染層可用性過濾（mheg5_render.c），預設必須返
     * true —— 真流隱藏資料持有者係顯式 [65] false 編碼。 */
    o->initially_available = 1;
    /* MHEG-5: Link :InitiallyActive 預設 true */
    if (cls == MHEG5_CLS_LINK) o->initially_active = 1;
    switch (cls) {
    case MHEG5_CLS_TEXT:
    case MHEG5_CLS_ENTRYFIELD:
    case MHEG5_CLS_HYPERTEXT:      /* v2.9.37：同 Text 預設（font/色澤）——
                                    * 舊版無 case → memset 零值（字高 0）。 */
        o->u.text.font.size = 24;
        /* v2.9.45：字體名預設 —— 舊版 decode_font 先設預設名，但佢
         * 只喺 [86]/[43] 存在時被叫 → 無字體屬性嘅 Text font_name
         * 一直係空字串（font_id_of 空名回 0 —— 功能無礙；但語義上
         * 「預設字體」應係 rec://font/uk1〔ISO/UK profile 慣例〕，
         * 診斷/斷言都攞到確切名）。 */
        m5_strlcpy(o->u.text.font.font_name, "rec://font/uk1",
                   sizeof(o->u.text.font.font_name));
        o->u.text.text_colour.direct.argb = 0xFFFFFFFF;
        /* v2.9.44：Text 預設背景 → 透空（ISO 13522-5 / UK profile：
         * :BackgroundColour 缺席＝透空——場景 PNG 面板／視頻喺文字
         * 後面透出）。舊版預設實黑（indexed 0）→ 每個 Text 框畫成
         * 實心黑格；疊加「文字色 T=0 隱形」bug → 純黑格陣（用戶
         * 實報「黑格」主成分）。顯式 [39] :BackgroundColour 照舊畫
         * （真流白字黑底面板係顯式編碼）。 */
        o->u.text.bg_colour.is_index = 0;
        o->u.text.bg_colour.index = 0;
        o->u.text.bg_colour.direct.argb = 0x00000000;
        o->u.text.bg_colour.alpha = 0;
        o->u.text.hjust = 0; o->u.text.vjust = 0;
        break;
    case MHEG5_CLS_RECTANGLE:
    case MHEG5_CLS_LINE:
    case MHEG5_CLS_DYNLINEART:
        o->u.shape.fill_colour.direct.argb = 0xFF000000;
        o->u.shape.line_colour.direct.argb = 0xFFFFFFFF;
        o->u.shape.line_width = 1;
        o->u.shape.line_style = 1;
        break;
    case MHEG5_CLS_PUSHBUTTON:
    case MHEG5_CLS_SWITCHBUTTON:
        o->u.button.font.size = 24;
        m5_strlcpy(o->u.button.font.font_name, "rec://font/uk1",   /* v2.9.45 */
                   sizeof(o->u.button.font.font_name));
        o->u.button.button_col.direct.argb = 0xFF606060;
        o->u.button.text_colour.direct.argb = 0xFFFFFFFF;
        break;
    case MHEG5_CLS_SLIDER:
        o->u.slider.min_val = 0; o->u.slider.max_val = 100;
        o->u.slider.value = 0; o->u.slider.step = 1; o->u.slider.portion = 0;
        o->u.slider.slider_col.direct.argb = 0xFF808080;
        break;
    case MHEG5_CLS_TOKENGROUP:
    case MHEG5_CLS_LISTGROUP:   /* v2.9.38：焦點預設「無」（calloc 零值
                                 * 會令 DOWN 從第 0 項起算——首撳已移動）*/
        o->u.tgroup.selected_idx = -1;
        o->u.tgroup.first_visible = 0;
        break;
    }

    /* 可見類別集合 */
    static const int visible_cls[] = {
        MHEG5_CLS_BITMAP, MHEG5_CLS_LINE, MHEG5_CLS_DYNLINEART,
        MHEG5_CLS_RECTANGLE, MHEG5_CLS_HOTSPOT, MHEG5_CLS_SWITCHBUTTON,
        MHEG5_CLS_PUSHBUTTON, MHEG5_CLS_TEXT, MHEG5_CLS_ENTRYFIELD,
        MHEG5_CLS_HYPERTEXT, MHEG5_CLS_SLIDER,
        /* v2.9.38：TokenGroup/ListGroup 入可見集（ISO 13522-5 類別體系
         * 兩者皆 Visible 子類）—— 舊版唔入集 → 唔上顯示堆疊 → 位置/
         * 可用性/Z 序語義全缺。渲染層只對 ListGroup 出 ops。 */
        MHEG5_CLS_TOKENGROUP, MHEG5_CLS_LISTGROUP, -1
    };
    for (int i = 0; visible_cls[i] >= 0; i++)
        if (cls == visible_cls[i]) { o->visible_cls = 1; break; }

    /* 子欄位 */
    m5asn1node_t *c = in->children;
    for (; c; c = c->next) {
        if (c->tag_class == 0) {
            /* root-class 參考 (universal SEQ/INT) */
            m5objref_t ref;
            if (decode_objref(c, &ref)) {
                o->obj_num = ref.obj_num;
                o->ext_ref = ref;
                continue;
            }
            /* v2.9.20：非參考之 universal OCTET STRING —— ResidentProgram
             * 名稱（ISO 13522-5：name 為裸 OCTET 成員）。舊版直接丟棄 →
             * Call(resident) 診斷只剩編號、無名字可對表。 */
            if (c->tag_no == 0x04 && c->content &&
                (cls == MHEG5_CLS_RESIDENT || cls == MHEG5_CLS_INTERCHAN ||
                 cls == MHEG5_CLS_REMOTE) && !o->name[0]) {
                uint32_t l = c->content_len; if (l > 63) l = 63;
                memcpy(o->name, c->content, l);
                o->name[l] = 0;
            }
            continue;
        }
        if (c->tag_class != 2) continue;
        switch (c->tag_no) {
        case MHEG5_CLS_INITACTIVE: {           /* [56] InitiallyActive */
            /* v2.9.41：IMPLICIT BOOLEAN（9F 38 01 FF）雙形式讀取 ——
             * 舊版 c->children 為 NULL → 恒 FALSE → Link 死臂。 */
            o->initially_active = m5_node_bool(c);
            break;
        }
        case MHEG5_CLS_INITAVAIL: {            /* [65] */
            /* v2.9.41：IMPLICIT BOOLEAN 雙形式讀取（同 [56]）。 */
            o->initially_available = m5_node_bool(c);
            o->is_available = o->initially_available;
            break;
        }
        case MHEG5_CLS_OPOSITION: {            /* [77] OriginalPosition */
            m5asn1node_t *v = c->children;
            decode_xy(v, &o->box.x, &o->box.y);
            break;
        }
        case MHEG5_CLS_OBOXSIZE: {             /* [76] OriginalBoxSize */
            m5asn1node_t *v = c->children;
            decode_xy(v, &o->box.w, &o->box.h);
            o->box_valid = 1;
            break;
        }
        case MHEG5_CLS_OTRANS: {               /* [80] OriginalTransparency */
            m5asn1node_t *v = c->children;
            o->transparency = (int)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_OCONTENT:               /* [58] OriginalContent */
            decode_content(c, &o->content);
            /* v2.9.44：行內內容（included content）—— ISO 13522-5
             * ReferencedContent CHOICE 另一支：內嵌 OCTET（非路徑）。
             * 舊版一律當路徑 → preload DSM://<Big5 文字> 永遠 miss →
             * 行內文字 Text 全空。識別準則見 octet_is_inline_text
             * （保守：只攞確定係文字嘅形態）。path 清空＝唔行檔案
             * 預載；content_ready=1 令 activate_scene 對行內物件照
             * 樣報 ContentAvailable(303)（等住呢件物件嘅 link 接通）。 */
            if ((cls == MHEG5_CLS_TEXT || cls == MHEG5_CLS_ENTRYFIELD ||
                 cls == MHEG5_CLS_HYPERTEXT || cls == MHEG5_CLS_PUSHBUTTON) &&
                o->content.len > 0 &&
                octet_is_inline_text(o->content.path, o->content.len)) {
                if (cls == MHEG5_CLS_PUSHBUTTON) {
                    m5_strlcpy(o->u.button.label, o->content.path,
                               sizeof(o->u.button.label));
                } else {
                    (void)mheg5_text_set(o, o->content.path, o->content.len);
                }
                o->content.path[0] = 0;
                o->content.len = 0;
                o->content_ready = 1;
            }
            break;
        case MHEG5_CLS_CONTREF:                 /* [69] :ContentReference — v2.9.16:
                                             * 真流 ingredient 層直挂形式（[58]
                                             * 缺席時之對應欄位）；[58] 先出現已
                                             * 攞到則不覆寫 */
            if (!o->content.path[0]) decode_content(c, &o->content);
            break;
        case MHEG5_CLS_NAME: {                 /* [64] :Name — v2.9.20：
                                                 * ResidentProgram 名（居民程式
                                                 * 副程式名，UK profile 識別用） */
            m5asn1node_t *v = c->children;
            if (!v && c->content) v = (m5asn1node_t *)c;   /* 直挂 OCTET 形式 */
            if (v && v->content) {
                uint32_t l = v->content_len; if (l > 63) l = 63;
                memcpy(o->name, v->content, l);
                o->name[l] = 0;
            }
            break;
        }
        case MHEG5_CLS_LINKCOND:               /* [62] Link 條件 */
            if (cls == MHEG5_CLS_LINK) decode_link_conds(eng, g, o, c);
            break;
        /* --- v2.9.38：TokenGroup/ListGroup 家族 --- */
        case MHEG5_CLS_TGITEMS: {              /* [71] :Items —— 項目參考清單
                                              * （每子節點 = ObjectReference：
                                              * universal SEQ{gid,num} / INT /
                                              * [228]/[236] 間接包裝——ref_from_node
                                              * 統一剝剝殼）。舊版無 case → 項目
                                              * 全棄 → ListGroup 永遠空列表。 */
            if (cls == MHEG5_CLS_TOKENGROUP || cls == MHEG5_CLS_LISTGROUP) {
                for (m5asn1node_t *ir = c->children; ir; ir = ir->next) {
                    m5objref_t ref;
                    memset(&ref, 0, sizeof(ref));
                    if (ref_from_node(ir, &ref.obj_num, ref.group_id,
                                      &ref.group_len) && ref.obj_num > 0) {
                        if (mheg5_list_add(o, &ref) < 0) break;
                    }
                }
                m5_log(eng, 2, "ListGroup 物件=%d :Items %u 項",
                       o->obj_num, o->u.tgroup.item_count);
            }
            break;
        }
        case MHEG5_CLS_MULTIPLE: {             /* [75] :MultipleSelection */
            if (cls == MHEG5_CLS_LISTGROUP)
                o->u.tgroup.multiple_selection = m5_node_bool(c);
            break;
        }
        case MHEG5_CLS_FONTATTS: {             /* [43] Font :FontAttributes —
                                              * v2.9.38：Font 成分屬性存檔
                                              * （SetFontRef 動作資料來源）。
                                              * union 共用 u.text.font 槽
                                              * （Font 類無其他專屬欄位——
                                              * 安全重用）。舊版無 case →
                                              * SetFontRef 無字高可抄。 */
            if (cls == MHEG5_CLS_FONT)
                decode_font(c->children, &o->u.text.font);
            break;
        }
        /* --- Text 家族 --- */
        case MHEG5_CLS_OFONT: {                /* [86] */
            m5asn1node_t *v = c->children;
            decode_font(v, &o->u.text.font);
            break;
        }
        case MHEG5_CLS_TCOL: {                 /* [41] TextColour */
            m5asn1node_t *v = c->children ? c->children : (c->content ? c : NULL);
            if (cls == MHEG5_CLS_TEXT || cls == MHEG5_CLS_ENTRYFIELD ||
                cls == MHEG5_CLS_HYPERTEXT)
                decode_colour(v, &o->u.text.text_colour);
            else if (cls == MHEG5_CLS_PUSHBUTTON || cls == MHEG5_CLS_SWITCHBUTTON)
                decode_colour(v, &o->u.button.text_colour);
            break;
        }
        case MHEG5_CLS_BACKCOL: {              /* [39] BackgroundColour */
            m5asn1node_t *v = c->children ? c->children : (c->content ? c : NULL);
            if (cls == MHEG5_CLS_TEXT || cls == MHEG5_CLS_ENTRYFIELD ||
                cls == MHEG5_CLS_HYPERTEXT)
                decode_colour(v, &o->u.text.bg_colour);
            break;
        }
        case MHEG5_CLS_HJUST: {                /* [87] */
            /* v2.9.41：對齊枚舉正規化（獨立審計 P1-4）—— 真流
             * Justification 枚舉值：start=1/end=43/centre=44/justified=45
             * （vpa1_tgs 譜系 MHEG5_MISC_*）。舊版原值直通 draw-ops →
             * Java 層以 1=centre/2=end 誤判（真流 start=1 落 centre、
             * centre=44 落 start）—— 新聞標題/股票欄位對齊全錯。
             * 引擎側統一正規化為內部 0..3（0=start 1=centre 2=end
             * 3=justified），draw-ops 契約不變。垂直 [88] 同病同修。 */
            o->u.text.hjust = m5_norm_just(m5_node_int(c));
            break;
        }
        case MHEG5_CLS_VJUST: {                /* [88] */
            o->u.text.vjust = m5_norm_just(m5_node_int(c));
            break;
        }
        case MHEG5_CLS_TEXTWRAP: {             /* [91] */
            /* v2.9.41：IMPLICIT BOOLEAN 雙形式讀取。 */
            o->u.text.text_wrap = m5_node_bool(c);
            break;
        }
        case MHEG5_CLS_INPUTTYPE: {            /* [109] EntryField */
            m5asn1node_t *v = c->children;
            o->u.text.input_type = (int)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_MAXLEN: {               /* [112] */
            m5asn1node_t *v = c->children;
            o->u.text.max_len = (int32_t)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_OBSCURED: {             /* [111] */
            /* v2.9.41：IMPLICIT BOOLEAN 雙形式讀取。 */
            o->u.text.obscured = m5_node_bool(c);
            break;
        }
        case MHEG5_CLS_CHARLIST: {             /* [110] */
            m5asn1node_t *v = c->children;
            if (v && v->content) {
                o->u.text.char_list_len = v->content_len < 64 ? v->content_len : 64;
                memcpy(o->u.text.char_list, v->content, o->u.text.char_list_len);
            }
            break;
        }
        /* --- 圖形家族 --- */
        case MHEG5_CLS_ORFCOLOUR: {           /* [85] OriginalRefFillColour */
            m5asn1node_t *v = c->children;
            decode_colour(v, &o->u.shape.fill_colour);
            break;
        }
        case MHEG5_CLS_ORLCOLOUR: {           /* [84] OriginalRefLineColour */
            m5asn1node_t *v = c->children;
            decode_colour(v, &o->u.shape.line_colour);
            break;
        }
        case MHEG5_CLS_OLWIDTH: {             /* [82] */
            m5asn1node_t *v = c->children;
            o->u.shape.line_width = (int32_t)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_OLSTYLE: {             /* [83] */
            m5asn1node_t *v = c->children;
            o->u.shape.line_style = (int)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_LINEOR: {              /* [89] Line orientation */
            m5asn1node_t *v = c->children;
            o->u.shape.orientation = (int)mheg5_asn1_int(v);
            break;
        }
        /* --- Button --- */
        case MHEG5_CLS_OLABEL: {              /* [113] OriginalLabel */
            m5asn1node_t *v = c->children;
            if (v) {
                if (v->tag_class == 0 && v->tag_no == 0x04 && v->content) {
                    uint32_t l = v->content_len; if (l > 127) l = 127;
                    memcpy(o->u.button.label, v->content, l);
                    o->u.button.label[l] = 0;
                } else {
                    m5val_t tmp;
                    val_from_node(eng, g, v, &tmp);
                    if (tmp.kind == M5_VAL_OCTETS && tmp.octets) {
                        uint32_t l = tmp.oct_len; if (l > 127) l = 127;
                        memcpy(o->u.button.label, tmp.octets, l);
                        o->u.button.label[l] = 0;
                    }
                }
            }
            break;
        }
        case MHEG5_CLS_BUTTONREFCOL: {        /* [48] */
            m5asn1node_t *v = c->children;
            decode_colour(v, &o->u.button.button_col);
            break;
        }
        /* --- Slider --- */
        case MHEG5_CLS_ORIENTATION: {         /* [102] */
            m5asn1node_t *v = c->children;
            o->u.slider.orientation = (int)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_MAXVAL: {
            m5asn1node_t *v = c->children;
            o->u.slider.max_val = (int32_t)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_MINVAL: {
            m5asn1node_t *v = c->children;
            o->u.slider.min_val = (int32_t)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_INITVAL: {
            m5asn1node_t *v = c->children;
            o->u.slider.value = (int32_t)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_STEPSIZE: {
            m5asn1node_t *v = c->children;
            o->u.slider.step = (int32_t)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_INITPOR: {
            m5asn1node_t *v = c->children;
            o->u.slider.portion = (int32_t)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_SLSTYLE: {
            m5asn1node_t *v = c->children;
            o->u.slider.slider_style = (int)mheg5_asn1_int(v);
            break;
        }
        /* --- Bitmap --- */
        case MHEG5_CLS_TILING: {
            m5asn1node_t *v = c->children;
            o->u.bitmap.tiling = (int)mheg5_asn1_int(v);
            break;
        }
        /* --- 變數 --- */
        case MHEG5_CLS_OVALUE: {              /* [67] OriginalValue */
            /* v2.9.41：IMPLICIT 形式（9F 43 xx 值直接喺 content）雙形式讀取
             * —— 舊版 children==NULL 成個值丟失。 */
            m5asn1node_t *v = c->children;
            if (!v) v = (m5asn1node_t *)c;   /* IMPLICIT primitive 直挂 */
            {
                switch (cls) {
                case MHEG5_CLS_BOOLVAR:  o->u.var.v_bool = m5_node_bool(c); break;
                case MHEG5_CLS_INTVAR:   o->u.var.v_int = m5_node_int(c); break;
                case MHEG5_CLS_OCTVAR:
                    /* v2.9.24：最小 16B+1 配置 —— 空【67】時舊版 alloc
                     * content_len+1=1B，但 var_write_octets/var_set_int
                     * 嘅 cap 回退係「v_oct_len ? v_oct_len : 16」→ 寫
                     * 16B+null 入 1B 緩衝（pool 越界寫）。而家保證任何
                     * OctVar 緩衝至少 17B —— 回退 cap 16 常在界內。
                     * v2.9.29：容量獨立追蹤（v_oct_cap）—— v_oct_len
                     * 只代表現值長度，寫入超出容量時 var_write_octets
                     * 動態增長（GETTEXTDATA 大資料唔再硬截斷）。 */
                    {
                        uint32_t alen = v->content_len < 16 ? 16 : v->content_len;
                        o->u.var.v_octets = (uint8_t *)galloc(g, alen + 1);
                        if (o->u.var.v_octets) {
                            memcpy(o->u.var.v_octets, v->content, v->content_len);
                            o->u.var.v_octets[v->content_len] = 0;
                            o->u.var.v_oct_len = v->content_len;
                            o->u.var.v_oct_cap = alen;
                        }
                    }
                    break;
                }
            }
            break;
        }
        /* --- Stream --- */
        case MHEG5_CLS_LOOPING: {
            /* v2.9.41：IMPLICIT BOOLEAN 雙形式讀取。 */
            o->u.stream.looping = m5_node_bool(c);
            break;
        }
        case MHEG5_CLS_COMPTAG: {
            m5asn1node_t *v = c->children;
            o->u.stream.component_tag = (int32_t)mheg5_asn1_int(v);
            break;
        }
        default:
            break;                             /* 未知屬性 → 容錯跳過 */
        }
    }

    /* Link 觸發動作: 標準編碼中動作槽附於 [62] link-condition 之後,
     * 或直接內嵌於 Link 物件之子節點 —— 兩者皆容錯解碼 */
    /* v2.9.16: 成分內容診斷 — 揭盅真流欄位排列（tags 清單＋content 結果）。
     * 只印帶內容語義嘅類型（Bitmap/Stream/Text/Btn），每成分一行。 */
    if (cls == MHEG5_CLS_BITMAP || cls == MHEG5_CLS_STREAM ||
        cls == MHEG5_CLS_TEXT || cls == MHEG5_CLS_PUSHBUTTON ||
        cls == MHEG5_CLS_ENTRYFIELD) {
        static const char kIC[4] = {'u', 'a', 'c', 'p'};
        static const char *const kN[35] = {
            "App", "Scene", "StdID", "StdVer", "ObjInfo", "OnStartUp",
            "OnCloseDown", "GCPrio", "Items", "Resident", "Remote",
            "InterPrg", "Palette", "Font", "Cursor", "BoolVar", "IntVar",
            "OctVar", "ObjVar", "ContVar", "Link", "Stream", "Bitmap",
            "Line", "DLA", "Rect", "Hotspot", "SwBtn", "Btn", "Text",
            "Entry", "Hyper", "Slider", "TokenGrp", "ListGrp"
        };
        char tbuf[256]; size_t tl = 0; tbuf[0] = 0;
        for (c = in->children; c && tl < sizeof(tbuf) - 16; c = c->next) {
            tl += (size_t)snprintf(tbuf + tl, sizeof(tbuf) - tl, "%s%c%u",
                                   tl ? "," : "", kIC[c->tag_class & 3], c->tag_no);
        }
        m5_log(eng, 2, "成分 %-6s num=%d tags=%s content='%s'",
               kN[cls], o->obj_num, tbuf[0] ? tbuf : "-",
               o->content.path[0] ? o->content.path : "(空)");
    }
    if (cls == MHEG5_CLS_LINK) {
        m5action_t *acts = NULL;
        /* v2.9.19：LinkEffect [63] 解碼 —— 「MHEG5 控制不到」雙根因之二。
         * 真流（TVB 場景 sub1.m）結構實證（首 96B hex 對表）：
         *   [20]Link{ INT 物件編號, [62]LinkCondition, [63]LinkEffect{動作…} }
         * 動作鏈喺 [63] 內（tag 63 < 115）—— 舊版兩條解碼路（① Link 直接
         * 子節點動作標籤 ② [62] 條件內動作標籤）皆掃唔到 [63] → 動作鏈
         * 永遠 NULL → link fired 之後乜都唔執行：色鍵欄／紅鍵 send_key 有
         * 送達、link 553 有 fired（log 實證）但場景永不切換；boot app
         * link 1（is-running → TransitionTo）同病 → 被迫行自動掃描兜底。
         * [63] 內容即 Action SEQUENCE-OF —— mheg5_decode_actions 直解。 */
        m5asn1node_t *le = mheg5_asn1_find_ctx(in->children, 63);
        if (le) acts = mheg5_decode_actions(eng, g, le);
        if (!acts) {
            /* 標準內嵌形式: Link 直接子節點之動作標籤 [115..254] */
            for (c = in->children; c; c = c->next) {
                if (c->tag_class == 2 && c->tag_no >= 115 && c->tag_no <= 254) {
                    acts = decode_action_list(eng, g, c);
                    break;
                }
            }
        }
        if (!acts) {
            /* 條件內含動作形式: 每個條件 SEQUENCE 之動作標籤子節點 */
            m5asn1node_t *lc = mheg5_asn1_find_ctx(in->children, 62);
            if (lc) {
                for (m5asn1node_t *cn = lc->children; cn; cn = cn->next) {
                    if (cn->tag_class == 2 && cn->tag_no >= 115
                        && cn->tag_no <= 254) {
                        acts = decode_action_list(eng, g, cn);
                        break;
                    }
                }
            }
        }
        o->u.link.actions = acts;
        /* v2.9.19：decode 完成後快照 InitiallyActive（含 [56] 覆寫）——
         * 供 links_activate 群組重啟用時還原。 */
        o->u.link.initial_active = o->initially_active;
        /* v2.9.19 動作鏈揭盅（info）—— link fired 後實際執行邊啲動作。
         * 舊版此處全為「無」＝斷鏈鐵證；修復後 red 鍵 / timer 鏈全通。 */
        {
            uint32_t n = 0;
            char tags[160]; size_t tl = 0;
            tags[0] = 0;
            for (m5action_t *a = acts; a; a = a->next) {
                n++;
                if (tl < sizeof(tags) - 8)
                    tl += (size_t)snprintf(tags + tl, sizeof(tags) - tl,
                                           "%s%d", n > 1 ? "," : "", a->tag);
            }
            m5_log(eng, 2, "link effect: 物件=%d 動作=%u（%s%s）",
                   o->obj_num, n, n ? "tags " : "",
                   n ? tags : "無 — 舊版斷鏈特徵");
        }
    }
    return MHEG5_OK;
}

/* ---------- 群組解碼主流程 ---------- */
/* ---------- v2.9.13 診斷輔助 ---------- */
static void trace_children(m5engine_t *eng, const char *label,
                           const m5asn1node_t *first)
{
    char buf[448]; size_t tl = 0;
    buf[0] = 0;
    static const char kCls[4] = {'u', 'a', 'c', 'p'};
    for (const m5asn1node_t *n = first; n && tl < sizeof(buf) - 24; n = n->next) {
        tl += (size_t)snprintf(buf + tl, sizeof(buf) - tl, "%s%c%u/%u%s",
                               tl ? " " : "",
                               kCls[n->tag_class & 3], n->tag_no,
                               n->constructed ? 1u : 0u,
                               "");
    }
    m5_log(eng, 2, "%s: %s", label, buf[0] ? buf : "(空)");
}

static void dump_hex96(m5engine_t *eng, const char *label,
                       const uint8_t *data, uint32_t size)
{
    char buf[400]; size_t tl = 0;
    uint32_t n = size < 96 ? size : 96;
    for (uint32_t i = 0; i < n && tl < sizeof(buf) - 4; i++)
        tl += (size_t)snprintf(buf + tl, sizeof(buf) - tl, "%02X ", data[i]);
    m5_log(eng, 2, "%s (%u/%u B): %s", label, n, size, buf);
}

/* v2.9.41：場景檔全量分段 dump —— 「link 1016 從未 fire」終極確診工具：
 * 舊版 96B 頭段睇唔到 Link 成分。分段 dump 至最多 4096B（s/100.m
 * 3181B 全覆蓋），下輪真機 log 可直接解回 link 1016 嘅 [56]/[62]
 * 原始編碼，一次分岔 IMPLICIT BOOLEAN / gid 形式 / 條件結構。 */
static void dump_hex_full(m5engine_t *eng, const char *label,
                          const uint8_t *data, uint32_t size)
{
    const uint32_t SEG = 96;
    uint32_t limit = size < 4096 ? size : 4096;
    uint32_t nseg = (limit + SEG - 1) / SEG;
    for (uint32_t s = 0; s < nseg; s++) {
        char buf[400]; size_t tl = 0;
        uint32_t off = s * SEG;
        uint32_t n = (limit - off) < SEG ? (limit - off) : SEG;
        for (uint32_t i = 0; i < n && tl < sizeof(buf) - 4; i++)
            tl += (size_t)snprintf(buf + tl, sizeof(buf) - tl, "%02X ",
                                   data[off + i]);
        m5_log(eng, 2, "%s 段 %u/%u [%u..%u): %s", label,
               s + 1, nseg, off, off + n, buf);
    }
}

m5group_t *mheg5_decode_group(m5engine_t *eng, const uint8_t *data,
                              uint32_t size, const char *vfs_path)
{
    m5asn1node_t *root = mheg5_asn1_parse(data, size);
    if (!root) {
        m5_set_error(eng, "ASN.1 parse failed (%s)", vfs_path);
        return NULL;
    }
    /* 頂層: [0]=Application / [1]=Scene (constructed) */
    m5asn1node_t *gn = NULL;
    for (m5asn1node_t *n = root; n; n = n->next) {
        if (n->tag_class == 2 && (n->tag_no == 0 || n->tag_no == 1)) { gn = n; break; }
        if (n->tag_class == 2 && n->tag_no == 3) { gn = n; break; }   /* resolved */
    }
    if (!gn) {
        /* v2.9.13: 頂層 universal SEQ 包裝容錯 — 內層尋找群組節點 */
        for (m5asn1node_t *n = root; n; n = n->next) {
            if (n->tag_class == 0 && is_univ_seq(n) && n->constructed) {
                for (m5asn1node_t *m = n->children; m; m = m->next) {
                    if (m->tag_class == 2 && (m->tag_no == 0 || m->tag_no == 1 ||
                                              m->tag_no == 3)) {
                        gn = m;
                        m5_log(eng, 2, "頂層 SEQ 包裝 — 內層群組節點 [%u]", m->tag_no);
                        break;
                    }
                }
                if (gn) break;
            }
        }
    }
    if (!gn) {
        m5_set_error(eng, "not an Application/Scene group (%s)", vfs_path);
        mheg5_asn1_free(root);
        return NULL;
    }
    int cls = (gn->tag_no == 0) ? MHEG5_CLS_APPLICATION : MHEG5_CLS_SCENE;

    m5group_t *g = (m5group_t *)calloc(1, sizeof(m5group_t));
    if (!g) { mheg5_asn1_free(root); return NULL; }
    g->cls = cls;
    m5_pool_init(&g->pool);
    m5_list_init(&g->display_stack);
    g->input_register = 3;
    m5_strlcpy(g->vfs_path, vfs_path ? vfs_path : "", sizeof(g->vfs_path));
    /* v2.9.15：預設透空（alpha=0）— 廣播 app 以直播視頻做底（a 檔
     * [21] Stream rec://svc/cur 實證）；app 有 :BackgroundColour [39]
     * 時 decode_colour 覆寫（照不透明畫）。舊值 0xFF000000 令 MHEG
     * 層鋪黑遮視頻＝黑畫面直接根源。 */
    g->desktop_colour.direct.argb = 0x00000000;

    /* 群組 id: 取自 vfs 路徑 (DSM://a → "a") */
    {
        const char *gid = vfs_path;
        if (gid) {
            const char *p = strstr(gid, "://");
            if (p) gid = p + 3;
            /* v2.9.24：12→24 —— 與 m5objref_t.group_id【24】對齊。
             * v2.9.22 將外部參考 gid 擴到 24B 但群組自身 id 仍斬 12B
             * → 長路徑（>12 字元）場景嘅外部參考 group_len 對不上
             * 群組 group_len → mheg5_lookup gid 精確比對永遠 miss。 */
            uint32_t l = strlen(gid); if (l > 24) l = 24;
            memcpy(g->group_id, gid, l);
            g->group_len = (uint8_t)l;
        }
    }

    /* 掃描群組屬性 */
    for (m5asn1node_t *c = gn->children; c; c = c->next) {
        if (c->tag_class != 2) continue;
        switch (c->tag_no) {
        case MHEG5_CLS_STDID: {
            m5asn1node_t *v = c->children;
            if (v && v->content) {
                uint32_t l = v->content_len; if (l > 4) l = 4;
                memcpy(g->std_id, v->content, l);
            }
            break;
        }
        case MHEG5_CLS_STDVER: {
            m5asn1node_t *v = c->children;
            g->std_ver = (uint8_t)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_STARTUP:
            g->on_start_up = mheg5_decode_actions(eng, g, c);
            if (!g->on_start_up)              /* v2.9.13 診斷 */
                trace_children(eng, ":OnStartUp 解碼 0 動作 — 內 children", c->children);
            break;
        case MHEG5_CLS_CLOSEDOWN:
            g->on_close_down = mheg5_decode_actions(eng, g, c);
            break;
        case MHEG5_CLS_ITEMS: {              /* [8] 成分清單 */
            for (m5asn1node_t *it = c->children; it; it = it->next) {
                if (it->tag_class == 2 && it->tag_no >= 9 && it->tag_no <= 34) {
                    decode_ingredient(eng, g, it);
                } else if (it->tag_class == 0 && is_univ_seq(it)) {
                    /* 包裝的 ingredient */
                    m5asn1node_t *inner = it->children;
                    if (inner && inner->tag_class == 2 &&
                        inner->tag_no >= 9 && inner->tag_no <= 34)
                        decode_ingredient(eng, g, inner);
                }
            }
            break;
        }
        case MHEG5_CLS_SCENECOORDS: {        /* [52] */
            m5asn1node_t *v = c->children;
            decode_xy(v, &g->scene_coords.x, &g->scene_coords.y);
            m5asn1node_t *sz = v ? mheg5_asn1_find_univ(v->next ? v : NULL, 0x30) : NULL;
            if (!sz && v) sz = mheg5_asn1_find_univ(v->next ? v : NULL, 0x10);
            (void)sz;
            break;
        }
        case MHEG5_CLS_ASPECT: {
            m5asn1node_t *v = c->children;
            g->aspect_ratio = (int)mheg5_asn1_int(v);
            break;
        }
        case MHEG5_CLS_INEVENT: {            /* [51] InputEventRegister */
            m5asn1node_t *v = c->children;
            g->input_register = (int)mheg5_asn1_int(v);
            if (g->input_register == 0) g->input_register = 3;
            break;
        }
        case MHEG5_CLS_MOVING: {
            /* v2.9.41：IMPLICIT BOOLEAN 雙形式讀取。 */
            g->moving_cursor = m5_node_bool(c);
            break;
        }
        case MHEG5_CLS_BACKCOL: {            /* Application desktop 色彩 */
            m5asn1node_t *v = c->children;
            decode_colour(v, &g->desktop_colour);
            break;
        }
        default:
            break;
        }
    }

    /* v2.9.13 診斷: 群組頂層標籤追蹤 + Application 動作摘要 */
    trace_children(eng, "group children", gn->children);
    if (cls == MHEG5_CLS_APPLICATION) {
        uint32_t na = 0;
        for (m5action_t *a = g->on_start_up; a; a = a->next) na++;
        m5_log(eng, 2, "Application: %u 物件, :OnStartUp %u 動作", g->obj_count, na);
        if (!g->on_start_up)
            dump_hex96(eng, "boot 檔首 96B（無 :OnStartUp — 下輪對表）", data, size);
    }
    /* v2.9.16: 場景檔首 96B dump — 真流場景結構對表（sub1.m 揭盅）
     * v2.9.41：升級全量分段 dump（≤4096B）—— link 1016 原始編碼
     * 直接落 log，IMPLICIT BOOLEAN/gid/條件結構一次分岔。 */
    if (cls == MHEG5_CLS_SCENE)
        dump_hex_full(eng, "場景檔（成分結構對表）", data, size);

    /* 預設場景座標 */
    if (!g->scene_coords.w) {
        g->scene_coords.x = 0; g->scene_coords.y = 0;
        g->scene_coords.w = eng->width; g->scene_coords.h = eng->height;
    }

    /* 場景解析度 */
    if (cls == MHEG5_CLS_SCENE) {
        m5asn1node_t *sc = mheg5_asn1_find_ctx(gn->children, MHEG5_CLS_SCENECOORDS);
        if (sc) {
            m5asn1node_t *v = sc->children;
            /* SceneCoords: SEQUENCE{ XYPosition, BoxSize } */
            if (v) {
                decode_xy(v, &g->scene_coords.x, &g->scene_coords.y);
                if (v->next) decode_xy(v->next, &g->scene_coords.w, &g->scene_coords.h);
            }
        }
    }

    mheg5_asn1_free(root);
    return g;
}

/* ---------- 堆疊操作 ---------- */
void mheg5_stack_to_front(m5group_t *g, m5object_t *o)
{
    if (!g || !o || !o->visible_cls) return;
    m5_list_remove(&g->display_stack, &o->stack_node);
    m5_list_push_front(&g->display_stack, o, &o->stack_node);
}
void mheg5_stack_to_back(m5group_t *g, m5object_t *o)
{
    if (!g || !o || !o->visible_cls) return;
    m5_list_remove(&g->display_stack, &o->stack_node);
    m5_list_push_back(&g->display_stack, o, &o->stack_node);
}
void mheg5_stack_put_before(m5group_t *g, m5object_t *o, m5object_t *ref)
{
    /* v2.9.24：防清空向量 —— 舊版無守衛：PutBefore 動作目標為非可見物件
     * （Link/變數/虛擬 Timer——從未入 display stack）時，m5_list_remove
     * 對未插入節點（prev/next 皆 NULL）會寫 l->head=l->tail=NULL——
     * **成個場景顯示堆疊被清空**→draw-ops 變空→黑屏（「MHEG5 壞了」
     * 病徵之一）。o==ref 自環同理。to_front/to_back 早有 visible_cls
     * 守衛——呢兩個函數補齊同一套。 */
    if (!g || !o || !ref) return;
    if (!o->visible_cls || !ref->visible_cls || o == ref) return;
    m5_list_remove(&g->display_stack, &o->stack_node);
    o->stack_node.prev = ref->stack_node.prev;
    o->stack_node.next = &ref->stack_node;
    if (ref->stack_node.prev) ref->stack_node.prev->next = &o->stack_node;
    else g->display_stack.head = &o->stack_node;
    ref->stack_node.prev = &o->stack_node;
    g->display_stack.count++;
}
void mheg5_stack_put_behind(m5group_t *g, m5object_t *o, m5object_t *ref)
{
    /* v2.9.24：同上——防未插入節點 remove 清空堆疊＋自環 */
    if (!g || !o || !ref) return;
    if (!o->visible_cls || !ref->visible_cls || o == ref) return;
    m5_list_remove(&g->display_stack, &o->stack_node);
    o->stack_node.next = ref->stack_node.next;
    o->stack_node.prev = &ref->stack_node;
    if (ref->stack_node.next) ref->stack_node.next->prev = &o->stack_node;
    else g->display_stack.tail = &o->stack_node;
    ref->stack_node.next = &o->stack_node;
    g->display_stack.count++;
}

/* ---------- 群組啟用/停用 ---------- */
void mheg5_group_activate(m5engine_t *eng, m5group_t *g)
{
    if (!g) return;
    /* 所有物件: 可用性=初始, 依 InitiallyActive 啟用 Links */
    for (uint32_t i = 0; i < g->obj_count; i++) {
        m5object_t *o = g->objs[i];
        o->is_available = o->initially_available;
        o->is_activated = 0;
        o->is_running = 0;
    }
    mheg5_links_activate(eng, g);
}

void mheg5_group_deactivate(m5engine_t *eng, m5group_t *g)
{
    if (!g) return;
    mheg5_links_deactivate(eng, g);
    for (uint32_t i = 0; i < g->obj_count; i++) {
        g->objs[i]->is_activated = 0;
        g->objs[i]->is_running = 0;
        if (g->objs[i]->cls == -1) {
            g->objs[i]->u.timer.running = 0;
            g->objs[i]->u.timer.remaining_ms = 0;
        }
    }
}
