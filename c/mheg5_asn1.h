/*
 * mheg5_asn1.h — ASN.1 BER (X.690) 解碼器
 * 對應 MHEG-5 標準引擎之 fpa1_* / vpa1_rdf ASN.1 解析模組
 * 兩階段設計 (與 DTVKit fpa1_syn 相同): BER → 節點樹 → 物件建構
 */
#ifndef MHEG5_ASN1_H
#define MHEG5_ASN1_H

#include "mheg5.h"

#ifdef __cplusplus
extern "C" {
#endif

/* BER 節點 —— 樹狀語法項 (對應 fpa1_syntaxItem) */
struct m5asn1node {
    struct m5asn1node *next;         /* 同層下一個 */
    struct m5asn1node *children;     /* 建構型內容 */
    uint32_t tag;                    /* 完整標籤 (class+constructed+number) */
    uint32_t tag_class;              /* 0=universal 1=application 2=context 3=private */
    uint32_t tag_no;                 /* 標籤號 */
    int      constructed;
    const uint8_t *content;          /* 原始型內容 (points into buffer) */
    uint32_t content_len;
    /* 便捷存取 */
    int64_t  as_int;                 /* 若為 INTEGER/ENUMERATED/BOOL 已解析 */
    int      int_valid;
};

/* 整份緩衝區解碼為節點樹。回傳根節點鏈 (頂層多節點) 或 NULL。 */
m5asn1node_t *mheg5_asn1_parse(const uint8_t *buf, uint32_t size);

/* 釋放節點樹 */
void mheg5_asn1_free(m5asn1node_t *root);

/* 於兄弟鏈中找指定 context 標籤 */
m5asn1node_t *mheg5_asn1_find_ctx(m5asn1node_t *list, uint32_t tag_no);

/* 於兄弟鏈中找指定 universal 標籤 */
m5asn1node_t *mheg5_asn1_find_univ(m5asn1node_t *list, uint32_t tag_no);

/* 取第一個子節點 */
static inline m5asn1node_t *mheg5_asn1_child(m5asn1node_t *n) {
    return n ? n->children : NULL;
}

/* INTEGER 解析 (支援負數) */
int64_t mheg5_asn1_int(const m5asn1node_t *n);

/* BOOLEAN */
int mheg5_asn1_bool(const m5asn1node_t *n);

/* OCTET STRING → 複製到 dst (最多 dst_size), 回傳實際長度 */
int mheg5_asn1_octets(const m5asn1node_t *n, uint8_t *dst, uint32_t dst_size);

#ifdef __cplusplus
}
#endif
#endif /* MHEG5_ASN1_H */
