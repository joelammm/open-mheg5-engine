/*
 * mheg5_render.c — 顯示清單 (draw-ops) 建構
 * 走訪場景顯示堆疊 (底→頂) 線性化為位元組碼
 */
#include "mheg5_render.h"
#include <string.h>
#include <stdlib.h>

uint32_t m5_color_to_argb(const m5color_val_t *c)
{
    if (!c) return 0xFF000000;
    if (c->is_index) return c->direct.argb ? c->direct.argb : 0xFF000000;
    /* MHEG transparency: 0=不透明; alpha 欄位 0xFF=全透明 (ISO)
     * 本引擎語義: 直接色 4 bytes 時 alpha 0xFF=透明; 3 bytes=不透明 */
    uint32_t argb = c->direct.argb;
    if (c->alpha == 0xFF) argb &= 0x00FFFFFF;      /* 全透明 */
    return argb;
}

/* ---------- v2.9.45：字體路由（rec://font/hk1 → font-id） ----------
 * Sony BRAVIA（PKG3.931UCCDA）真機 HK profile：MHEG-5 引擎以
 * rec://font/hk1 識別 BIG5HK 字體（DFPGothicPW5-BIG5HK-SONY）。
 * 本引擎將字體名映射為 font-id 經 draw-ops aux 欄傳送 Java 端：
 *   0 = 預設（uk1/無指定）
 *   1 = HK 字體（rec://font/hk*）
 * Java 端（MhegView v2.9.45）：HK profile 預設字體與 hk1 同源（真機
 * 兩者皆 BIG5HK 字體渲染），故 font-id 主要作識別／日後分字體路由；
 * 內置 assets/fonts/hk1.ttf（Noto Sans TC 子集 —— Big5+HKSCS 全覆蓋）
 * 或用戶自帶原版字體。*/
static uint16_t font_id_of(const m5font_attrs_t *f)
{
    if (!f || !f->font_name[0]) return 0;
    /* 注意：常數 "rec://font/hk" 長度係 13 —— strncmp 上限必須係 13
     * （寫 14 會連 NUL 一齊比 → "hk1" 永遠唔等 → font-id 恒 0）。 */
    if (strncmp(f->font_name, "rec://font/hk", 13) == 0) return 1;
    return 0;
}

/* ---------- draw-ops 緩衝寫入 ---------- */
typedef struct {
    m5engine_t *eng;
    int err;
} wr_t;

static void ensure(m5engine_t *eng, uint32_t need)
{
    if (need > 16u * 1024u * 1024u || eng->draw_len > 16u * 1024u * 1024u - need) return;
    if (eng->draw_len + need <= eng->draw_cap) return;
    uint32_t ncap = eng->draw_cap ? eng->draw_cap * 2 : 16384;
    while (ncap < eng->draw_len + need && ncap < 16u * 1024u * 1024u) ncap *= 2;
    if (ncap < eng->draw_len + need) ncap = eng->draw_len + need;
    uint8_t *nb = (uint8_t *)realloc(eng->draw_buf, ncap);
    if (!nb) return;
    eng->draw_buf = nb;
    eng->draw_cap = ncap;
}

static void w8(wr_t *w, uint8_t v)
{
    ensure(w->eng, 1);
    if (w->eng->draw_len + 1 > w->eng->draw_cap) { w->err = 1; return; }
    w->eng->draw_buf[w->eng->draw_len++] = v;
}

static void w32(wr_t *w, uint32_t v)
{
    ensure(w->eng, 4);
    if (w->eng->draw_len + 4 > w->eng->draw_cap) { w->err = 1; return; }
    uint8_t *p = w->eng->draw_buf + w->eng->draw_len;
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
    w->eng->draw_len += 4;
}

static void wi32(wr_t *w, int32_t v) { w32(w, (uint32_t)v); }

static void wbytes(wr_t *w, const void *b, uint32_t n)
{
    ensure(w->eng, n);
    if (w->eng->draw_len + n > w->eng->draw_cap) { w->err = 1; return; }
    memcpy(w->eng->draw_buf + w->eng->draw_len, b, n);
    w->eng->draw_len += n;
}

/* 座標縮放: MHEG 場景空間 → 引擎空間 (1:1; Android 端再縮放至螢幕) */

int mheg5_build_draw_ops(m5engine_t *eng)
{
    if (!eng) return MHEG5_ERR_PARAM;
    /* v2.9.37：LockScreen 凍結 —— 保留最後一次 draw-ops（唔清唔重建），
     * UnlockScreen 落 dirty 後自然重建。轉場期間 app 連環改動唔會逐幀
     * 閃爍（ISO 13522-5 LockScreen 語義）。 */
    if (eng->screen_locked > 0) return MHEG5_OK;
    eng->draw_len = 0;
    wr_t w = { eng, 0 };

    if (!eng->scene) {
        /* 無場景 → CLEAR（v2.9.15：MhegView 端略過＝透空露出底層視頻） */
        w8(&w, M5OP_CLEAR); w8(&w, 0); w8(&w, 0); w8(&w, 0);
        return w.err ? MHEG5_ERR_MEMORY : MHEG5_OK;
    }

    /* 桌面底色 (統一 4 字節標頭: op + flags + aux16) */
    w8(&w, M5OP_DESKTOP); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    /* v2.9.15：無 app → 透空（露出視頻）；app 桌面色由 A4 預設透空 */
    w32(&w, eng->app ? m5_color_to_argb(&eng->app->desktop_colour) : 0x00000000);

    m5group_t *g = eng->scene;
    /* 堆疊為 頂→底 順序 (push_front); 繪製需 底→頂 → 反向走訪 */
    for (m5list_node_t *n = g->display_stack.tail; n; n = n->prev) {
        m5object_t *o = (m5object_t *)n->data;
        /* v2.9.35：可用性過濾 —— 不可用（[65] InitiallyAvailable=false 或
         * DEACTIVATE 動作）之可見物件不繪（MHEG-5 顯示語義）。舊版呢個
         * 檢查係空區塊（註解寫「不繪」但冇 continue）→ 隱藏資料持有者
         * Text（165KB/217KB 輪播資料檔）照樣全長輸出 draw-ops → Java
         * 端畫成資料字牆蓋住場景（用戶實報「股票報價顯示位置錯誤，
         * 應該顯示在MHEG」—— 82/83 共享輪播真流場景病徵）。
         * 資料持有者照樣預載內容／照樣行 ContentAvailable-GETTEXTDATA
         * 數據鏈（availability 只影響繪製，唔影響數據功能）。 */
        if (!o->is_available) continue;
        m5rect_t *b = &o->box;
        uint32_t alpha_scale = (uint32_t)o->transparency;

        switch (o->cls) {
        case MHEG5_CLS_RECTANGLE: {
            if (b->w <= 0 || b->h <= 0) break;
            uint32_t fcol = m5_color_to_argb(&o->u.shape.fill_colour);
            uint32_t lcol = m5_color_to_argb(&o->u.shape.line_colour);
            uint8_t rflags = 0;
            if ((fcol >> 24) != 0) rflags |= 0x01;
            if (o->u.shape.line_width > 0 && (lcol >> 24) != 0) rflags |= 0x02;
            if (!rflags) break;
            w8(&w, M5OP_RECT);
            w8(&w, rflags);
            w8(&w, 0); w8(&w, 0);
            wi32(&w, b->x); wi32(&w, b->y); wi32(&w, b->w); wi32(&w, b->h);
            w32(&w, fcol);
            w32(&w, lcol);
            wi32(&w, o->u.shape.line_width);
            break;
        }
        case MHEG5_CLS_LINE: {
            w8(&w, M5OP_LINE);
            w8(&w, 0); w8(&w, 0); w8(&w, 0);
            if (o->u.shape.orientation == 0) {         /* 水平 */
                wi32(&w, b->x); wi32(&w, b->y);
                wi32(&w, b->x + b->w); wi32(&w, b->y);
            } else {                                    /* 垂直 */
                wi32(&w, b->x); wi32(&w, b->y);
                wi32(&w, b->x); wi32(&w, b->y + b->h);
            }
            w32(&w, m5_color_to_argb(&o->u.shape.line_colour));
            wi32(&w, o->u.shape.line_width);
            break;
        }
        case MHEG5_CLS_DYNLINEART: {
            w8(&w, M5OP_DLA);
            w8(&w, 0); w8(&w, 0); w8(&w, 0);
            w32(&w, o->u.shape.dla_count);
            for (m5dla_cmd_t *c = o->u.shape.dla; c; c = c->next) {
                w32(&w, (uint32_t)c->op);
                wi32(&w, c->x1); wi32(&w, c->y1); wi32(&w, c->x2); wi32(&w, c->y2);
            }
            w32(&w, m5_color_to_argb(&o->u.shape.line_colour));
            wi32(&w, o->u.shape.line_width);
            break;
        }
        case MHEG5_CLS_TEXT:
        case MHEG5_CLS_ENTRYFIELD:
        case MHEG5_CLS_HYPERTEXT: {   /* v2.9.37：HyperText 同 Text 管道（内容檔形式）
                                      * —— 舊版落入 default 整個不繪：新聞頁文字全空白。
                                      * 內容為 [58]/[69] 檔案參考時經預載/補載入 u.text；
                                      * 行内 TextChunk 形式（ISO 擴充編碼）仍未解 —— 留待
                                      * 真流採樣後精準實作，現至少檔案内容形式可見。 */
            /* 零尺寸資料持有者（例如 232KB 股票表 Text 101，box=0×0）不輸出
             * draw-ops，避免每幀 232KB JNI 複製與 GC 抖動。 */
            if (b->w <= 0 || b->h <= 0) break;
            int is_entry = (o->cls == MHEG5_CLS_ENTRYFIELD);
            uint16_t fid = font_id_of(&o->u.text.font);   /* v2.9.45 */
            w8(&w, is_entry ? M5OP_ENTRY : M5OP_TEXT);
            w8(&w, (uint8_t)((is_entry && o->u.text.obscured) ? 1 : 0));
            w8(&w, (uint8_t)(fid >> 8)); w8(&w, (uint8_t)fid);   /* v2.9.45：aux=font-id */
            wi32(&w, b->x); wi32(&w, b->y); wi32(&w, b->w); wi32(&w, b->h);
            w32(&w, m5_color_to_argb(&o->u.text.text_colour));
            w32(&w, m5_color_to_argb(&o->u.text.bg_colour));
            wi32(&w, o->u.text.font.size);
            w32(&w, ((uint32_t)o->u.text.hjust << 8) | (uint8_t)o->u.text.vjust);
            wi32(&w, is_entry ? o->u.text.cursor_pos : 0);
            /* v2.9.34：大內容（≥2048B malloc 緩衝）照樣全長輸出 ——
             * 舊版 strlen(entry_text) 只輸出前 2047B（165KB/217KB 級
             * 輪播資料 Text 喺 draw-ops 殘缺 → Java 端任何下游都攞
             * 唔到完整資料）。顯示層截斷由 Java 端處理（避免每幀
             * 大字串繪製卡頓 —— 見 MhegView renderOps）。 */
            const char *txt = mheg5_text_get(o);
            uint32_t tl = mheg5_text_len(o);
            w32(&w, tl);
            if (tl) wbytes(&w, txt, tl);
            break;
        }
        case MHEG5_CLS_PUSHBUTTON: {
            if (b->w <= 0 || b->h <= 0) break;
            uint16_t fid = font_id_of(&o->u.button.font); /* v2.9.45 */
            w8(&w, M5OP_BUTTON);
            w8(&w, 0);
            w8(&w, (uint8_t)(fid >> 8)); w8(&w, (uint8_t)fid);   /* v2.9.45：aux=font-id */
            wi32(&w, b->x); wi32(&w, b->y); wi32(&w, b->w); wi32(&w, b->h);
            w32(&w, m5_color_to_argb(&o->u.button.button_col));
            w32(&w, m5_color_to_argb(&o->u.button.text_colour));
            w32(&w, (uint32_t)o->u.button.highlighted);
            wi32(&w, o->u.button.font.size);
            const char *lbl = o->u.button.label;
            uint32_t ll = (uint32_t)strlen(lbl);
            w32(&w, ll);
            if (ll) wbytes(&w, lbl, ll);
            break;
        }
        case MHEG5_CLS_BITMAP: {
            if (b->w <= 0 || b->h <= 0) break;
            w8(&w, M5OP_BITMAP);
            w8(&w, (uint8_t)(o->u.bitmap.tiling ? 1 : 0));
            w8(&w, 0); w8(&w, 0);
            wi32(&w, b->x); wi32(&w, b->y); wi32(&w, b->w); wi32(&w, b->h);
            wi32(&w, (int32_t)alpha_scale);
            const char *path = o->content.path[0] ? o->content.path : "";
            uint32_t pl = (uint32_t)strlen(path);
            w32(&w, pl);
            if (pl) wbytes(&w, path, pl);
            break;
        }
        case MHEG5_CLS_SLIDER: {
            w8(&w, M5OP_SLIDER);
            w8(&w, 0); w8(&w, 0); w8(&w, 0);
            wi32(&w, b->x); wi32(&w, b->y); wi32(&w, b->w); wi32(&w, b->h);
            w32(&w, m5_color_to_argb(&o->u.slider.slider_col));
            w32(&w, (uint32_t)o->u.slider.orientation);
            /* portion: 值在 min..max → 正規化 0..1000 */
            int32_t span = o->u.slider.max_val - o->u.slider.min_val;
            int32_t portion = span > 0
                ? (int32_t)((int64_t)(o->u.slider.value - o->u.slider.min_val) * 1000 / span)
                : 0;
            if (portion < 0) portion = 0;
            if (portion > 1000) portion = 1000;
            wi32(&w, portion);
            w32(&w, (uint32_t)o->u.slider.slider_style);
            break;
        }
        case MHEG5_CLS_HOTSPOT:
        case MHEG5_CLS_SWITCHBUTTON:
        case MHEG5_CLS_TOKENGROUP:            /* v2.9.38：TokenGroup 無視覺
                                              * （僅 focus/token 語義載體）*/
            break;
        case MHEG5_CLS_LISTGROUP: {           /* v2.9.38：列表渲染 —— 項目
                                              * 參考（Text/Btn）喺列表框內
                                              * 逐格鋪排（ISO 13522-5：
                                              * 項目自身位置由列表接管）。
                                              * 舊版 default 整個唔繪 → 新聞
                                              * 頁選單／股票列表空白。 */
            /* v2.9.45：列表字體路由 —— 掃項目參考取首個可解析項之
             * 字體（列表項目實務上同源同款；全格套用）。aux=font-id。 */
            uint16_t list_fid = 0;
            for (uint32_t i = 0; i < o->u.tgroup.item_count && !list_fid; i++) {
                m5object_t *it = mheg5_lookup(eng, o->u.tgroup.items[i].obj_num,
                                               o->u.tgroup.items[i].group_id,
                                               o->u.tgroup.items[i].group_len);
                if (!it) continue;
                if (it->cls == MHEG5_CLS_TEXT || it->cls == MHEG5_CLS_ENTRYFIELD ||
                    it->cls == MHEG5_CLS_HYPERTEXT)
                    list_fid = font_id_of(&it->u.text.font);
                else if (it->cls == MHEG5_CLS_PUSHBUTTON ||
                         it->cls == MHEG5_CLS_SWITCHBUTTON)
                    list_fid = font_id_of(&it->u.button.font);
            }
            w8(&w, M5OP_LIST);
            w8(&w, 0);
            w8(&w, (uint8_t)(list_fid >> 8)); w8(&w, (uint8_t)list_fid);  /* v2.9.45 */
            wi32(&w, b->x); wi32(&w, b->y); wi32(&w, b->w); wi32(&w, b->h);
            const m5objref_t *items = o->u.tgroup.items;
            uint32_t count = o->u.tgroup.item_count;
            /* 格高：掃項目參考之字高取最大（預設 24＋6 padding）*/
            int32_t cell_h = 30;
            for (uint32_t i = 0; i < count; i++) {
                m5object_t *it = mheg5_lookup(eng, items[i].obj_num,
                                               items[i].group_id,
                                               items[i].group_len);
                if (!it) continue;
                int32_t fs = 24;
                if (it->cls == MHEG5_CLS_TEXT || it->cls == MHEG5_CLS_ENTRYFIELD ||
                    it->cls == MHEG5_CLS_HYPERTEXT)
                    fs = it->u.text.font.size;
                else if (it->cls == MHEG5_CLS_PUSHBUTTON ||
                         it->cls == MHEG5_CLS_SWITCHBUTTON)
                    fs = it->u.button.font.size;
                if (fs < 8) fs = 8;
                if (fs + 6 > cell_h) cell_h = fs + 6;
            }
            int32_t first = o->u.tgroup.first_visible;
            if (first < 0) first = 0;
            if (first > (int32_t)count - 1)
                first = (int32_t)count - 1;
            if (first < 0) first = 0;
            /* v2.9.38：可見格數喺 first 之後計（min(框容納, 剩餘項)）
             * —— 先 cap 再夾 first 會把捲動位置靜靜吃回 0（捲到尾
             * 只剩 1-2 項時成個彈返頭）。 */
            int32_t n_cells = (b->h > 0 && cell_h > 0)
                ? (int32_t)((uint32_t)b->h / (uint32_t)cell_h) : 0;
            if (n_cells < 0) n_cells = 0;
            if (n_cells > (int32_t)count - first)
                n_cells = (int32_t)count - first;
            o->u.tgroup.cell_h_cache = cell_h;    /* 鍵盤捲動對齊用 */
            wi32(&w, cell_h);
            wi32(&w, first);
            w32(&w, count);
            wi32(&w, n_cells);
            for (int32_t ci = 0; ci < n_cells; ci++) {
                uint32_t idx = (uint32_t)(first + ci);
                uint32_t state = 0;
                if (idx < count && o->u.tgroup.item_sel &&
                    o->u.tgroup.item_sel[idx]) state |= 1;
                if ((int32_t)idx == o->u.tgroup.selected_idx) state |= 2;
                w32(&w, state);
                const char *txt = "";
                uint32_t tcol = 0xFFFFFFFF, bcol = 0x00000000;
                int32_t fsz = 24, hjust = 0;
                uint32_t tl = 0;
                if (idx < count) {
                    m5object_t *it = mheg5_lookup(eng, items[idx].obj_num,
                                                   items[idx].group_id,
                                                   items[idx].group_len);
                    if (it) {
                        if (it->cls == MHEG5_CLS_TEXT ||
                            it->cls == MHEG5_CLS_ENTRYFIELD ||
                            it->cls == MHEG5_CLS_HYPERTEXT) {
                            txt = mheg5_text_get(it);
                            fsz = it->u.text.font.size;
                            tcol = m5_color_to_argb(&it->u.text.text_colour);
                            bcol = m5_color_to_argb(&it->u.text.bg_colour);
                            hjust = it->u.text.hjust;
                        } else if (it->cls == MHEG5_CLS_PUSHBUTTON ||
                                   it->cls == MHEG5_CLS_SWITCHBUTTON) {
                            txt = it->u.button.label;
                            fsz = it->u.button.font.size;
                            tcol = m5_color_to_argb(&it->u.button.text_colour);
                            bcol = m5_color_to_argb(&it->u.button.button_col);
                        }
                    }
                }
                w32(&w, tcol); w32(&w, bcol);
                wi32(&w, fsz); wi32(&w, hjust);
                /* 每格顯示上限 256B（列表項目為短標籤——新聞標題/
                 * 股票名；大內容唔經列表）*/
                tl = txt ? (uint32_t)strlen(txt) : 0;
                if (tl > 256) tl = 256;
                w32(&w, tl);
                if (tl) wbytes(&w, txt, tl);
            }
            break;
        }
        default:
            /* Hotspot 無視覺呈現; 其他未支援類別略過 */
            break;
        }
        if (w.err) break;
    }

    /* v2.9.15: draw-ops 尺寸 — 每場景首 build log 一次（場景指針對比） */
    if (eng->scene && eng->scene != eng->ops_logged_scene) {
        eng->ops_logged_scene = eng->scene;
        m5_log(eng, 2, "draw-ops %u bytes（場景 %s）",
               eng->draw_len, eng->scene->vfs_path);
        for (m5list_node_t *dn = g->display_stack.tail; dn; dn = dn->prev) {
            m5object_t *o = (m5object_t *)dn->data;
            if (!o) continue;
            if (o->cls == MHEG5_CLS_TEXT || o->cls == MHEG5_CLS_ENTRYFIELD) {
                const char *t = mheg5_text_get(o);
                uint32_t tl = mheg5_text_len(o);
                m5_log(eng, 2, "  [TXT] obj=%d cls=%d avail=%d box=(%d,%d,%d,%d) tcol=%08X bcol=%08X fs=%d len=%u '%.20s'",
                       o->obj_num, o->cls, o->is_available,
                       o->box.x, o->box.y, o->box.w, o->box.h,
                       m5_color_to_argb(&o->u.text.text_colour),
                       m5_color_to_argb(&o->u.text.bg_colour),
                       o->u.text.font.size, tl, t ? t : "");
            } else if (o->cls == MHEG5_CLS_BITMAP) {
                m5_log(eng, 2, "  [BMP] obj=%d avail=%d box=(%d,%d,%d,%d) '%s'",
                       o->obj_num, o->is_available,
                       o->box.x, o->box.y, o->box.w, o->box.h,
                       o->content.path);
            }
        }
    }

    return w.err ? MHEG5_ERR_MEMORY : MHEG5_OK;
}
