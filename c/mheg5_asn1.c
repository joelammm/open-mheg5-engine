/*
 * mheg5_asn1.c — ASN.1 BER (X.690) 解碼器實作
 * 單一遞迴 TLV 解析 → 節點樹 （ASN.1 DER 兩階段解析第一階段）
 */
#include "mheg5_asn1.h"
#include <string.h>
#include <stdlib.h>

/* --- 內部: 解析標籤位元組 (支援高位標籤編碼) ---
 * 回傳消耗位元組數; 0 = 失敗
 * v2.9.24：guard 6→5 —— 高位標籤最多 5 續接位元組（35 bit），
 * 舊上限 6（42 bit）令 tno 左移溢出 uint32 靜靜雜訊回捲。 */
static uint32_t parse_tag(const uint8_t *buf, uint32_t size,
                          uint32_t *out_class, int *out_constructed,
                          uint32_t *out_tag_no, uint32_t *out_first)
{
    if (size < 1) return 0;
    uint8_t b = buf[0];
    uint32_t pos = 1;
    *out_class = (uint32_t)(b >> 6);
    *out_constructed = (b >> 5) & 1;
    uint32_t tno = b & 0x1F;
    if (tno == 0x1F) {                       /* 高位標籤形式 (tag >= 31) */
        tno = 0;
        int more = 1, guard = 0;
        while (more && pos < size && guard < 5) {
            uint8_t tb = buf[pos++];
            more = tb & 0x80;
            tno = (tno << 7) | (tb & 0x7F);
            guard++;
        }
        if (more) return 0;
    }
    *out_tag_no = tno;
    *out_first = b;
    return pos;
}

/* --- 內部: 解析長度 --- */
static uint32_t parse_len(const uint8_t *buf, uint32_t size, uint32_t *out_len)
{
    if (size < 1) return 0;
    uint8_t lb = buf[0];
    uint32_t pos = 1;
    if (lb < 0x80) {
        *out_len = lb;
        return pos;
    }
    uint32_t nbytes = lb & 0x7F;
    if (nbytes == 0 || nbytes > 4 || pos + nbytes > size) return 0; /* 不支援 indef */
    uint32_t len = 0;
    for (uint32_t i = 0; i < nbytes; i++) len = (len << 8) | buf[pos++];
    *out_len = len;
    return pos;
}

/* --- 基本型預解析 (INTEGER/ENUMERATED/BOOLEAN) --- */
static void prim_prep(m5asn1node_t *n)
{
    n->int_valid = 0;
    if (n->tag_class != 0) return;                       /* 僅 universal */
    uint32_t len = n->content_len;
    if (len == 0 || len > 8) return;
    if (n->tag_no != 0x01 && n->tag_no != 0x02 && n->tag_no != 0x0A) return;
    uint64_t v = 0;
    for (uint32_t i = 0; i < len; i++) v = (v << 8) | n->content[i];
    if (n->tag_no == 0x01) {
        n->as_int = v ? 1 : 0;
    } else {
        int64_t sv = (int64_t)v;
        if (n->content[0] & 0x80) {                      /* 負數符號延伸 */
            uint64_t mask = (len >= 8) ? ~0ULL : ((1ULL << (len * 8)) - 1);
            sv = -((int64_t)((~v & mask) + 1));
        }
        n->as_int = sv;
    }
    n->int_valid = 1;
}

/* --- 遞迴解析單一節點 (含子樹) ---
 * 回傳消耗位元組數; 0 = 失敗 (*out 保持 NULL)
 * v2.9.65（audit P1）：遞迴深度上限 —— 每層 2 bytes 構造型編碼即可
 * 疊一層，60KB 惡意/損壞輪播碼流可誘 ~2 萬層遞迴 → stack overflow
 * 崩潰。深度 >200 拒絕（返回 0，上層連鎖釋放部分已建子樹）。 */
#define M5_ASN1_MAX_DEPTH 200

static uint32_t parse_node(const uint8_t *buf, uint32_t size,
                           m5asn1node_t **out, uint32_t depth)
{
    *out = NULL;
    if (depth > M5_ASN1_MAX_DEPTH) return 0;
    uint32_t tclass, tno, tfirst;
    int constructed;
    uint32_t used = parse_tag(buf, size, &tclass, &constructed, &tno, &tfirst);
    if (used == 0) return 0;

    uint32_t len;
    uint32_t lused = parse_len(buf + used, size - used, &len);
    if (lused == 0) return 0;
    used += lused;
    /* v2.9.24：溢位安全邊界檢查 —— 舊式 `used + len > size` 喺
     * len 接近 UINT32_MAX（4B 長度 0xFFFFFFFx）時整數回捲成細值
     * 通過檢查 → content 指標帶超長 content_len 越界讀（prim_prep
     * 逐 byte 掃、子節點解析直闖緩衝外）—— 損壞輪播檔即堆越讀。
     * used ≤ size 恆成立（上方邊界保證）→ `size - used` 無回捲。 */
    if (len > size - used) return 0;

    m5asn1node_t *n = (m5asn1node_t *)calloc(1, sizeof(m5asn1node_t));
    if (!n) return 0;
    n->tag_class = tclass;
    n->tag_no = tno;
    n->tag = tfirst;
    n->constructed = constructed;
    n->content = buf + used;
    n->content_len = len;

    if (constructed && len > 0) {
        m5asn1node_t *tail = NULL;
        uint32_t sub = 0;
        while (sub < len) {
            m5asn1node_t *child = NULL;
            uint32_t cused = parse_node(buf + used + sub, len - sub, &child,
                                        depth + 1);
            if (cused == 0) { mheg5_asn1_free(n); return 0; }
            if (tail) tail->next = child; else n->children = child;
            tail = child;
            sub += cused;
        }
    } else if (!constructed) {
        prim_prep(n);
    }

    *out = n;
    return used + len;
}

m5asn1node_t *mheg5_asn1_parse(const uint8_t *buf, uint32_t size)
{
    m5asn1node_t *head = NULL, *tail = NULL;
    uint32_t pos = 0;
    while (pos < size) {
        m5asn1node_t *node = NULL;
        uint32_t used = parse_node(buf + pos, size - pos, &node, 0);
        if (used == 0) { mheg5_asn1_free(head); return NULL; }
        if (tail) tail->next = node; else head = node;
        tail = node;
        pos += used;
    }
    return head;
}

void mheg5_asn1_free(m5asn1node_t *root)
{
    while (root) {
        m5asn1node_t *next = root->next;
        mheg5_asn1_free(root->children);
        free(root);
        root = next;
    }
}

m5asn1node_t *mheg5_asn1_find_ctx(m5asn1node_t *list, uint32_t tag_no)
{
    for (; list; list = list->next)
        if (list->tag_class == 2 && list->tag_no == tag_no) return list;
    return NULL;
}

m5asn1node_t *mheg5_asn1_find_univ(m5asn1node_t *list, uint32_t tag_no)
{
    for (; list; list = list->next)
        if (list->tag_class == 0 && list->tag_no == tag_no) return list;
    return NULL;
}

int64_t mheg5_asn1_int(const m5asn1node_t *n)
{
    return (n && n->int_valid) ? n->as_int : 0;
}

int mheg5_asn1_bool(const m5asn1node_t *n)
{
    if (!n) return 0;
    if (n->int_valid) return n->as_int != 0;
    return (n->content_len > 0 && n->content[0] != 0);
}

int mheg5_asn1_octets(const m5asn1node_t *n, uint8_t *dst, uint32_t dst_size)
{
    if (!n || !n->content) return -1;
    uint32_t len = (n->content_len < dst_size) ? n->content_len : dst_size;
    memcpy(dst, n->content, len);
    return (int)len;
}
