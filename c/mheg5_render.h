/*
 * mheg5_render.h — 顯示清單 (draw-ops) 介面
 * =====================================================
 * 標準機頂盒以圖形 圖形中介層直接繪製; 本引擎將顯示樹線性化為
 * 位元組碼 draw-ops 清單, 由 Android 端 (Canvas) 解譯繪製 ——
 * 與機頂盒「引擎 → 圖形層」分工完全對應。
 *
 * Draw-ops 位元組碼格式 (big-endian 欄位, 全部 4-byte 對齊敘述):
 *   [u8 op][u8 flags][u16 aux]  之後依 op 附帶固定參數:
 *   v2.9.45：aux 欄（OP_TEXT/OP_ENTRY/OP_BUTTON/OP_LIST）＝ font-id
 *   （0=預設 uk1/無指定；1=rec://font/hk* HK 字體 —— MhegView 據此
 *   揀 Typeface：assets/fonts/hk1.ttf 等效字體或用戶自帶原版）。
 *   記錄長度零變化（aux 舊為保留零 —— 舊讀取器略過，向後相容）。
 *
 *   OP_DESKTOP  0x01  argb(u32)                         桌面底色
 *   OP_RECT     0x02  x,y,w,h(i32) fill_argb(u32) line_argb(u32) lw(i32) flags: bit0=fill bit1=outline
 *   OP_LINE     0x03  x1,y1,x2,y2(i32) argb(u32) lw(i32)
 *   OP_TEXT     0x04  x,y,w,h(i32) tcol,bcol(u32) size(i32) hjust,vjust(u8x2→u16) flags(bit0=bg) aux=font-id len(u32) utf8 bytes
 *   OP_BITMAP   0x05  x,y,w,h(i32) transparency(i32) len(u32) path bytes  (Java 端按 path 快取解碼)
 *   OP_ENTRY    0x06  同 OP_TEXT + cursor(i32) flags(bit0=obscured→以*顯示)
 *   OP_SLIDER   0x07  x,y,w,h(i32) argb(u32) orientation(u32) portion(i32 0..1000) style(u32)
 *   OP_BUTTON   0x08  x,y,w,h(i32) bcol,hcol(u32) highlighted(u32) size(i32) aux=font-id len(u32) label utf8
 *   OP_DLA      0x09  n(u32) {op(u32) x1,y1,x2,y2(i32)}*n  fg_argb(u32) lw(i32)   (動態線藝術)
 *   OP_CLEAR    0x0A  -                                 清屏
 */
#ifndef MHEG5_RENDER_H
#define MHEG5_RENDER_H

#include "mheg5_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 使用者輸入鍵碼 (ETSI ES 202 184 表 11.8 —— 權威) */
#define M5KEY_UP     1
#define M5KEY_DOWN   2
#define M5KEY_LEFT   3
#define M5KEY_RIGHT  4
#define M5KEY_0      5
#define M5KEY_1      6
#define M5KEY_2      7
#define M5KEY_3      8
#define M5KEY_4      9
#define M5KEY_5      10
#define M5KEY_6      11
#define M5KEY_7      12
#define M5KEY_8      13
#define M5KEY_9      14
#define M5KEY_SELECT 15
#define M5KEY_CANCEL 16
#define M5KEY_HELP   17
#define M5KEY_RED    100
#define M5KEY_GREEN  101
#define M5KEY_YELLOW 102
#define M5KEY_BLUE   103
#define M5KEY_TEXT   104
#define M5KEY_STOP   120
#define M5KEY_PLAY   121
#define M5KEY_PAUSE  122
#define M5KEY_EPG    300

/* 建構繪製清單 (走訪 scene->display_stack) */
int mheg5_build_draw_ops(m5engine_t *eng);

/* op 常數 (Java 端 MhegView.kt 需同步) */
#define M5OP_DESKTOP 0x01
#define M5OP_RECT    0x02
#define M5OP_LINE    0x03
#define M5OP_TEXT    0x04
#define M5OP_BITMAP  0x05
#define M5OP_ENTRY   0x06
#define M5OP_SLIDER  0x07
#define M5OP_BUTTON  0x08
#define M5OP_DLA     0x09
#define M5OP_CLEAR   0x0A
#define M5OP_LIST    0x0B   /* v2.9.38：ListGroup（每格自帶文字＋狀態）；
                               v2.9.45：aux=font-id（首個可解析項之字體，全格套用）*/

/* 顏色 → 0xAARRGGBB (alpha: MHEG 0=不透明 → Android 255=不透明) */
uint32_t m5_color_to_argb(const m5color_val_t *c);

#ifdef __cplusplus
}
#endif
#endif /* MHEG5_RENDER_H */
