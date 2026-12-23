/*
 * mheg5_util.h — 引擎內部工具 (記憶體/清單/字串)
 */
#ifndef MHEG5_UTIL_H
#define MHEG5_UTIL_H

#include "mheg5.h"
#include <string.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 簡單 bump allocator —— 引擎一次載入場景, 生命週期同步,
 * 對應 MHEG-5 之 itkport_heap 模組概念, 但以區塊池實作 */
#define M5_POOL_BLOCK 65536

typedef struct m5pool {
    struct m5pool *next;
    uint32_t used, cap;
    uint8_t *mem;
} m5pool_t;

void  m5_pool_init(m5pool_t **pool);
void *m5_pool_alloc(m5pool_t **pool, uint32_t size);
void  m5_pool_drain(m5pool_t **pool);   /* 全部釋放 */
void  m5_pool_stats(m5pool_t *pool, uint32_t *blocks, uint32_t *bytes);

/* 泛型雙向清單 (物件/動作/事件佇列共用) */
typedef struct m5list_node {
    struct m5list_node *prev, *next;
    void *data;
} m5list_node_t;

typedef struct m5list {
    m5list_node_t *head, *tail;
    uint32_t count;
} m5list_t;

void m5_list_init(m5list_t *l);
void m5_list_push_back(m5list_t *l, void *data, m5list_node_t *node);
void m5_list_push_front(m5list_t *l, void *data, m5list_node_t *node);
void m5_list_remove(m5list_t *l, m5list_node_t *node);
#define m5_list_foreach(l, it) \
    for (m5list_node_t *(it) = (l)->head; (it); (it) = (it)->next)

/* 安全字串複製 */
static inline void m5_strlcpy(char *dst, const char *src, uint32_t dstsize) {
    if (!dstsize) return;
    uint32_t i = 0;
    for (; i + 1 < dstsize && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

/* v2.9.40：群組 id 正規化比對（前導斜線/DSM:// 前綴/相對後綴）——
 * 真流 ObjectReference gid 帶前導斜線 vs 群組 id 無斜線 raw memcmp
 * 永遠 miss 之修復。詳見 mheg5_util.c 註解（股票資料鏈根因）。 */
int m5_gid_norm_cmp(const uint8_t *a, uint8_t alen,
                    const uint8_t *b, uint8_t blen);

#ifdef __cplusplus
}
#endif
#endif /* MHEG5_UTIL_H */
