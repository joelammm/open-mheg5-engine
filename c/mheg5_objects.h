/*
 * mheg5_objects.h — MHEG-5 物件模型
 * ====================================
 * 對應 MHEG-5 標準引擎之 MHG 物件系統 (二進位內 0x726af0 處 130-entry
 * 方法分派表所揭示的類別結構) 與 ISO/IEC 13522-5 類別體系。
 *
 * 設計: C 平面結構 + 共通屬性前段 + 類別專屬欄位後段
 *      (與 iTK 之 C-OO 風格一致, 便於映射 ops-table)
 */
#ifndef MHEG5_OBJECTS_H
#define MHEG5_OBJECTS_H

#include "mheg5.h"
#include "mheg5_tags.h"
#include "mheg5_util.h"
#include "mheg5_asn1.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- 動作與其參數 ---------- */
enum m5val_kind {
    M5_VAL_NONE = 0,
    M5_VAL_INT,        /* INTEGER / ENUMERATED */
    M5_VAL_BOOL,
    M5_VAL_OCTETS,     /* OCTET STRING (擁有副本, pool 配置) */
    M5_VAL_OBJREF,     /* 物件參考 (群組內已解析為指標) */
    M5_VAL_CONTREF,    /* 內容參考 (路徑) */
    M5_VAL_COLOUR,     /* 新顏色 */
    M5_VAL_INDIRECT,   /* 間接參考: 變數物件 */
};

typedef struct m5val {
    int kind;
    int64_t i;                       /* INT/BOOL/COLOUR-index */
    uint8_t *octets;                 /* M5_VAL_OCTETS */
    uint32_t oct_len;
    /* M5_VAL_OBJREF / M5_VAL_INDIRECT: 延遲解析 (啟用期) */
    int32_t obj_num;                 /* 0 = 群組本身 */
    uint8_t gid[24];                 /* v2.9.22: 外部群組 id 24B（舊 12B 截斷） */
    uint8_t gid_len;
    char contref[512];               /* M5_VAL_CONTREF */
    m5color_val_t colour;
} m5val_t;

struct m5action {
    struct m5action *next;
    int tag;                         /* enum mheg5_action */
    /* 目標參考: 延遲解析 (啟用期) —— 與 MHEG-5 啟用期解析一致 */
    int32_t target_num;              /* 0 = 群組, -1 = 未指定 */
    uint8_t target_gid[24];
    uint8_t target_gid_len;
    m5val_t p[4];                    /* 參數 (依動作而異) */
    /* v2.9.23：Call(:GSI) 參數結構（真流 svr/105.m BER 高標籤形式）：
     * [120]Call{INT 目標, INT item, [30]SEQ{[227]GOSTRING{[4]OCTET 服務參考},
     * [226]GINT{[236]INDIRECT{INT 結果變數}}}}
     * （v2.9.22 誤讀高標籤 BF 81 6x 為 [99]/[98]/[108] —— 離線過、真機敗）
     * svc_ref = [227] 服務參考字串；res_vars = [226]/[236] 回寫變數編號。
     * gsi_extras：v2.9.22 誤稱「[84] 期望值」（實為後隨 SetVariable 動作）
     * —— 保留欄位向後相容，真流不再填充。 */
    int32_t res_vars[4];             /* [226]/[236] 結果變數編號 */
    int     res_var_count;
    int64_t gsi_extras[4];           /* v2.9.23 起真流不填充（欄位保留） */
    int     gsi_extra_count;
    char    svc_ref[96];             /* [227] 服務參考（"rec://svc/cur" 等） */
    /* v2.9.43：Call(:SES) 參數結構（真流 ch83 inews/ch85 s/100.m
     * link 1020 位元組實證 —— 2026-09-27 v2.9.42 真機 log 全解碼）：
     * [120]Call{ SEQ{gid"/a",INT 400}(目標 SES), INT 旗標變數(50009),
     *            [30]SEQ{ [227]{[236]{INT 資料變數(70001)}},
     *                     [226]{INT 位置字面 | [236]{INT 位置變數}},
     *                     [227]{OCTET 字面定界 | [236]{INT 變數} |
     *                           [236]{SEQ{gid,INT 變數}}},
     *                     [227]{[236]{INT 輸出欄位變數}},
     *                     [226]{[236]{INT 輸出位置變數}} } }
     * SES ＝ Search & Extract Substring：喺資料變數 octets 內自「位置」
     * 起搵「定界字串」——搵到：輸出欄位 ← 位置起至匹配前之文字、
     * 輸出位置 ← 匹配後 1-based 位置、旗標 ← true；搵唔到：輸出欄位 ←
     * 空、輸出位置 ← -1、旗標 ← false。八欄報價＝7 連 CALL 行
     * 「@F<代碼>|」鍵定位＋「|」逐欄切field（見 CHANGES-v2.9.43）。 */
    int32_t ses_flag_var;            /* 結果旗標變數編號（0 = 無） */
    int32_t ses_data_var;            /* 資料來源 OctVar（0 = 無 → 容錯敗） */
    int32_t ses_pos_var;             /* 位置參數變數編號（0 = 字面 ses_pos_lit） */
    int64_t ses_pos_lit;
    int32_t ses_search_var;          /* 定界字串變數編號（0 = 字面） */
    uint8_t ses_search_gid[24];      /* 定界變數外部群組 id（[236]{SEQ{gid,num}} 形式） */
    uint8_t ses_search_gid_len;
    char    ses_search_lit[24];      /* 字面定界（"|" 等） */
    int32_t ses_out_var;             /* 輸出欄位 OctVar */
    int32_t ses_outpos_var;          /* 輸出位置 IntVar */
};

/* ---------- 事件 ---------- */
typedef struct m5event_cond {
    int32_t src_num;                 /* 事件源編號 (0=群組/引擎級, -1=任意) */
    uint8_t src_gid[24];
    uint8_t src_gid_len;
    int event_type;                  /* enum mheg5_event_type */
    int has_data;
    int64_t data_int;                /* UserInput 鍵碼 / AnchorId / CounterValue */
    int32_t data_var_num;            /* v2.9.41：[236] 間接 EventData —— 匹配一刻解現值 */
    uint8_t data_octets[16]; uint32_t data_oct_len;
} m5event_cond_t;

/* ---------- 連結 (Link) ---------- */
typedef struct m5link_cond_node {
    struct m5link_cond_node *next;
    m5event_cond_t cond;
} m5link_cond_node_t;

/* ---------- 文字字型屬性 ---------- */
typedef struct m5font_attrs {
    int32_t size;                    /* 字高 (MHEG 單位) */
    int charset;                     /* 0=default(拉丁) 1=HKSCS/中文 支援 */
    char font_name[64];              /* rec://font/... 名稱 */
} m5font_attrs_t;

/* ---------- 動態線藝術向量操作 ---------- */
enum m5dla_op {
    M5DLA_LINE = 1, M5DLA_RECT, M5DLA_OVAL, M5DLA_ARC, M5DLA_POLYGON,
    M5DLA_POLYLINE, M5DLA_SECTOR, M5DLA_CLEAR,
};

typedef struct m5dla_cmd {
    struct m5dla_cmd *next;
    int op;
    int32_t x1, y1, x2, y2;
} m5dla_cmd_t;

/* ---------- 物件本體 ---------- */
struct m5object {
    /* --- IngredientClass 共通 --- */
    int cls;                          /* enum mheg5_class */
    int32_t obj_num;                  /* 群組內物件編號 (RootClass 內部參考) */
    m5objref_t ext_ref;               /* 外部參考 (群組id+編號) */
    int initially_active;
    int initially_available;
    int is_available;
    int is_running;
    int is_activated;
    int is_deselected;                /* Link 用 */
    struct m5group *owner;            /* 所屬群組 */

    /* --- VisibleClass 共通 --- */
    int visible_cls;                  /* 是否可見類 */
    m5rect_t box;                     /* 位置+尺寸 */
    int box_valid;
    int content_ready;
    /* v2.9.39：ContentAvailable 保底重報預算 —— 真機 v2.9.37 log 實證
     * （2026-09-27 檔 4UINN2uY）：Text 101 預載命中（draw-ops
     * 165167B 全長輸出）但 link 1016（evt=303 src=101 → ACTIVATE
     * 1020 資料鏈入口）從未 fired —— 首輪 raise 之後鏈即斷（夾具
     * 多層轉場同構全 PASS —— 差異在 JNI/NDK 環境層）。poll 每週期
     * 對「已就緒但 303 未確認送達」之内容重報（預算 3 次 ≈ 1.2 秒
     * 窗口）—— 無論首輪 raise 因何失落，0.4 秒內補報接通資料鏈。 */
    int content_evt_retry;
    m5content_ref_t content;          /* :OriginalContent */
    m5objref_t palette_ref;
    int transparency;                 /* 0=不透明 (MHEG) */
    m5list_node_t stack_node;         /* 顯示堆疊節點 */

    /* --- 類別專屬 --- */
    union {
        /* Text / EntryField */
        struct {
            m5font_attrs_t font;
            int hjust, vjust;         /* start/centre/end/justified, top/middle/bottom */
            m5color_val_t text_colour;
            m5color_val_t bg_colour;
            int text_wrap;
            /* EntryField */
            int input_type;           /* 0=alpha 1=numeric 2=any 3=listed */
            int max_len;
            int obscured;
            uint8_t char_list[64]; uint32_t char_list_len;
            /* v2.9.29：256→2048 —— 真流股票場景 Text 101 載入輪播資料
             * 檔（inews/s/t/100a.txt；輪播內兩大純文字檔 165KB/217KB），
             * 舊版 256B 截斷 → GETTEXTDATA 抽出嘅原始資料殘缺（恒指
             * 行位置靠後時整段失落）。
             * v2.9.34：2048 內嵌緩衝只係「細文字」快速路徑 —— 超過 2048B
             * 之內容改存 entry_big（malloc，容量制）—— 舊版 2048 上限
             * 對真流兩大檔（165KB/217KB）仍然係硬截斷（夾具 200B 測
             * 試全 PASS 令呢個上限從未被揭發 —— 「股票報價仍然失效」
             * 頭號根因）。一律經 mheg5_text_get/set 存取（唔好直攞欄位）。 */
            char entry_text[2048];
            /* v2.9.34：大內容（≥2048B）外部緩衝 —— malloc（非 pool：
             * 直播 SetData(CONTREF) 週期性重灌，pool 只升唔降會無限
             * 增長）；容量制重用（同尺寸重寫零分配）；群組銷毀時
             * destroy_group 統一 free。長度 0 = 無大內容（回落
             * entry_text）。 */
            uint8_t *entry_big;
            uint32_t entry_big_len;
            uint32_t entry_big_cap;
            int cursor_pos;
        } text;
        /* Rectangle / Line / DynamicLineArt */
        struct {
            m5color_val_t fill_colour;
            m5color_val_t line_colour;
            int32_t line_width;
            int line_style;           /* 1=solid 2=dashed 3=dotted? */
            int orientation;          /* Line: 0=水平 1=垂直 */
            m5dla_cmd_t *dla;         /* DynamicLineArt 向量命令 */
            uint32_t dla_count;
        } shape;
        /* Bitmap */
        struct {
            int tiling;
            int32_t decode_off_x, decode_off_y;
            int32_t scale_w, scale_h;
        } bitmap;
        /* Hotspot / PushButton / HyperText */
        struct {
            m5font_attrs_t font;
            char label[128];
            int button_style;         /* 0=push 1=radio 2=check(保留) */
            m5color_val_t button_col;
            m5color_val_t text_colour; /* 按鈕文字色（避免與 u.text union 重疊） */
            int highlighted;          /* Button */
        } button;
        /* Slider */
        struct {
            int orientation;          /* 0=horizontal 1=vertical */
            int32_t min_val, max_val, value, step, portion;
            int slider_style;         /* 0=normal 1=thermo 2=proportional */
            m5color_val_t slider_col;
        } slider;
        /* Timer */
        struct {
            int32_t counter_pos;      /* ms */
            int32_t counter_max;
            int32_t trigger_pos;
            int running;
            int64_t remaining_ms;
        } timer;
        /* 變數 */
        struct {
            int v_bool;
            int64_t v_int;
            uint8_t *v_octets; uint32_t v_oct_len;
            /* v2.9.29：緩衝容量（≥ max(16, 初始值長)；寫入超出時
             * pool 重配增長 —— 舊版以 v_oct_len 兼作容量 → 大資料寫入
             * （GETTEXTDATA 2048B → 輪播股票資料）硬截斷至初始長度） */
            uint32_t v_oct_cap;
        } var;
        /* Link */
        struct {
            m5link_cond_node_t *conds;
            m5action_t *actions;      /* 觸發動作 */
            int fired_once;
            int initial_active;       /* v2.9.19：decode 時 [56] InitiallyActive
                                         快照 —— 群組重啟用時還原（舊版
                                         links_activate no-op：場景停用後
                                         LRU 重入 → link 全滅）。 */
        } link;
        /* Stream */
        struct {
            int multiplex;
            int storage;
            int looping;
            int volume;
            int32_t component_tag;
        } stream;
        /* TokenGroup / ListGroup (基本) */
        struct {
            int token_pos;
            int no_token_action;
            /* v2.9.38：ListGroup 項目模型（:Items [71]——項目為物件參考，
             * 延遲解析）。AddItem/DelItem 動態增刪 → malloc 容量制陣列
             * （destroy_group 統一釋放——與 entry_big 同款非 pool 記憶體
             * 策略：直播 app 週期性重灌列表，pool 只升唔降）。ISO 13522-5
             * 舊版全家族 12 動作落入「not implemented」容錯略過——
             * 新聞頁選單／股票列表 UI 載體完全唔存在。 */
            m5objref_t *items;          /* 動態陣列（容量 item_cap） */
            uint32_t item_count;
            uint32_t item_cap;
            uint8_t *item_sel;          /* 每項選取旗標（平行陣列） */
            int multiple_selection;     /* [75] :MultipleSelection */
            int32_t first_visible;      /* 捲動首項索引（ScrollItems） */
            int32_t selected_idx;       /* 焦點項索引（-1 = 無） */
            int32_t cell_h_cache;       /* 渲染時計算之格高（鍵盤捲動
                                          * 對齊用；0 = 未算 → 回退 30）*/
        } tgroup;
    } u;

    /* 名稱/索引鍵 */
    char name[64];
};

/* ---------- 群組 (Application/Scene/ResolvedGroup) ---------- */
struct m5group {
    int cls;                          /* MHEG5_CLS_APPLICATION / _SCENE / (resolved) */
    m5objref_t group_ref;             /* 群組識別 */
    uint8_t group_id[24]; uint8_t group_len;
    uint8_t std_id[4];                /* 標準識別 e.g. "MHG5" */
    uint8_t std_ver;
    m5action_t *on_start_up;
    m5action_t *on_close_down;
    m5action_t *on_spawn_close_down;
    m5action_t *on_restart;

    /* Scene 專屬 */
    m5rect_t scene_coords;
    int aspect_ratio;
    int input_register;               /* 預設 3 */
    int moving_cursor;

    /* Application 專屬 */
    m5color_val_t desktop_colour;

    /* 成分 */
    m5object_t **objs;                /* 以 obj_num 索引之雜湲簡化: 陣列 */
    uint32_t obj_count, obj_cap;

    /* 顯示堆疊 (可見物件之 z 序) */
    m5list_t display_stack;

    /* 檔案來源 */
    char vfs_path[512];

    /* 配置池 (群組卸載時整體釋放) */
    m5pool_t *pool;

    struct m5group *next_recent;      /* LRU 群組快取鏈 */
};

/* ---------- 物件建構 (解碼) ---------- */
/* 從 ASN.1 節點樹建構群組。回傳群組或 NULL。 */
m5group_t *mheg5_decode_group(m5engine_t *eng, const uint8_t *data,
                              uint32_t size, const char *vfs_path);

/* ---------- 文字內容存取（v2.9.34） ----------
 * Text/EntryField 內容雙軌：細（<2048B）內嵌 entry_text；大（≥2048B）
 * malloc 緩衝 entry_big（165KB/217KB 級輪播資料檔）。一律經呢對
 * 存取子讀寫 —— 舊版直接讀寫 entry_text 欄位（mheg5_actions.c×5、
 * mheg5_render.c、mheg5_engine.c 預載）令 2048B 上限變成隱形截斷。
 * 回傳值僅喺下次寫入前有效（與舊直欄位語義一致）。 */
const char *mheg5_text_get(const m5object_t *o);
uint32_t  mheg5_text_len(const m5object_t *o);
/* 寫入（len 位元組；自動揀細/大軌；大軌容量制重用）。
 * 回傳 1 = 內容有變（caller 決定 dirty/event）。 */
int       mheg5_text_set(m5object_t *o, const void *src, uint32_t len);

/* 群組內尋找物件 (obj_num) */
m5object_t *mheg5_group_find(m5group_t *g, int32_t obj_num);

/* 延遲解析 (啟用期): 編號 → 物件指標 (掃 scene→app 群組) */
m5object_t *mheg5_lookup(m5engine_t *eng, int32_t num,
                         const uint8_t *gid, uint8_t gid_len);
/* 動作之目標解析 */
m5object_t *mheg5_action_target(m5engine_t *eng, const m5action_t *a);
/* 參數之物件解析 */
m5object_t *mheg5_val_obj(m5engine_t *eng, const m5val_t *v);

/* 動作清單解碼 (from ASN.1 children) */
m5action_t *mheg5_decode_actions(m5engine_t *eng, m5group_t *g,
                                 const m5asn1node_t *list_node);

/* ---------- ListGroup 項目操作（v2.9.38） ----------
 * :Items 動態陣列之統一存取（decode/動作兩入口共用）。malloc 容量制
 * 增長；destroy_group 統一釋放。回傳：>=0 = 新項索引；-1 = 失敗。 */
int  mheg5_list_add(m5object_t *list, const m5objref_t *ref);
/* 以參考（obj_num+gid）找項 — 回傳索引；-1 = 無此項。 */
int  mheg5_list_find(const m5object_t *list, int32_t obj_num,
                     const uint8_t *gid, uint8_t gid_len);
/* 刪除指定索引項（搬移壓縮；selected_idx/first_visible 對齊）。
 * 回傳 1 = 有刪。 */
int  mheg5_list_del(m5object_t *list, int idx);

/* 群組啟用/停用行為 */
void mheg5_group_activate(m5engine_t *eng, m5group_t *g);
void mheg5_group_deactivate(m5engine_t *eng, m5group_t *g);

/* 堆疊順序操作 */
void mheg5_stack_to_front(m5group_t *g, m5object_t *o);
void mheg5_stack_to_back(m5group_t *g, m5object_t *o);
void mheg5_stack_put_before(m5group_t *g, m5object_t *o, m5object_t *ref);
void mheg5_stack_put_behind(m5group_t *g, m5object_t *o, m5object_t *ref);

#ifdef __cplusplus
}
#endif
#endif /* MHEG5_OBJECTS_H */
