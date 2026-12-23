/* mheg5_util.c — 記憶體池與清單實作 */
#include "mheg5_util.h"

/* ---------- bump pool ---------- */
void m5_pool_init(m5pool_t **pool) { *pool = NULL; }

void *m5_pool_alloc(m5pool_t **pool, uint32_t size)
{
    if (size == 0) size = 1;
    size = (size + 7) & ~7u;                    /* 8-byte 對齊 */
    m5pool_t *p = *pool;
    /* 尋找有空間的區塊 */
    for (; p; p = p->next) {
        if (p->cap - p->used >= size) {
            void *ret = p->mem + p->used;
            p->used += size;
            return ret;
        }
    }
    /* 新區塊 */
    uint32_t cap = size > M5_POOL_BLOCK ? size : M5_POOL_BLOCK;
    m5pool_t *np = (m5pool_t *)malloc(sizeof(m5pool_t) + cap);
    if (!np) return NULL;
    np->next = *pool;
    np->used = 0;
    np->cap = cap;
    np->mem = (uint8_t *)(np + 1);
    *pool = np;
    void *ret = np->mem + np->used;
    np->used += size;
    return ret;
}

void m5_pool_drain(m5pool_t **pool)
{
    m5pool_t *p = *pool;
    while (p) {
        m5pool_t *n = p->next;
        free(p);
        p = n;
    }
    *pool = NULL;
}

void m5_pool_stats(m5pool_t *pool, uint32_t *blocks, uint32_t *bytes)
{
    uint32_t b = 0, by = 0;
    for (; pool; pool = pool->next) { b++; by += pool->used; }
    if (blocks) *blocks = b;
    if (bytes) *bytes = by;
}

/* ---------- v2.9.40：群組 id 正規化比對 ----------
 * 根因（v2.9.37 真機 log 4UINN2uY 鐵證）：真流 ObjectReference 之
 * 群組 gid 帶前導斜線（場景檔自身 StdID 實證 "/inews/s/100.m"），
 * 而引擎載入群組時 group_id 取自 VFS 路徑（"DSM://inews/s/100.m"
 * 剝 "://" → "inews/s/100.m"——無前導斜線）。舊版三處 gid 比對
 * （cond_match 事件源、mheg5_lookup 動作目標、mheg5_list_find
 * 列表項）一律 raw memcmp → 首字節即 miss：
 *   link 1016（evt=303 src=101 帶 gid）→ 從未 fire → ACTIVATE 1020
 *   不行 → GetTextData/SetData 八欄填充整條死 →「股票報價沒有文字」。
 * 夾具盲點：v2919-v2939 夾具 link 條件源一律裸 INT（u_int(src)）
 * → gid 路徑從未被行使 → 全 PASS 而真機全斷（同構唔等價）。
 * 正規化：①剝雙方前導 '/'；②容錯 "DSM://" 前綴；③相對 gid
 * 元件對齊後綴（"s/100.m" 對 "inews/s/100.m"——單一活躍場景架構
 * 下無跨場景誤配風險：比對對象恆為 app/現行場景）。 */
int m5_gid_norm_cmp(const uint8_t *a, uint8_t alen,
                    const uint8_t *b, uint8_t blen)
{
    /* v2.9.41：剝尾部 NUL-padding —— 部分編碼器對齊補零（獨立審計
     * P0-2a：「/inews/s/100.m\0\0」16B vs 「inews/s/100.m」14B 舊版
     * 必 miss）。先計有效長度再比對。 */
    while (alen > 0 && a[alen - 1] == 0) alen--;
    while (blen > 0 && b[blen - 1] == 0) blen--;
    while (alen > 0 && a[0] == '/') { a++; alen--; }
    while (blen > 0 && b[0] == '/') { b++; blen--; }
    if (alen >= 6 && memcmp(a, "DSM://", 6) == 0) {
        a += 6; alen -= 6;
        while (alen > 0 && a[0] == '/') { a++; alen--; }
    }
    if (blen >= 6 && memcmp(b, "DSM://", 6) == 0) {
        b += 6; blen -= 6;
        while (blen > 0 && b[0] == '/') { b++; blen--; }
    }
    if (alen == blen && (alen == 0 || memcmp(a, b, alen) == 0))
        return 1;
    /* 相對 gid（短的一方為長方之路徑後綴，以 '/' 元件邊界對齊）*/
    if (alen > 0 && blen > alen
        && b[blen - alen - 1] == '/'
        && memcmp(b + (blen - alen), a, alen) == 0)
        return 1;
    if (blen > 0 && alen > blen
        && a[alen - blen - 1] == '/'
        && memcmp(a + (alen - blen), b, blen) == 0)
        return 1;
    return 0;
}

/* ---------- 雙向清單 ---------- */
void m5_list_init(m5list_t *l) { l->head = l->tail = NULL; l->count = 0; }

void m5_list_push_back(m5list_t *l, void *data, m5list_node_t *node)
{
    node->prev = l->tail;
    node->next = NULL;
    node->data = data;
    if (l->tail) l->tail->next = node; else l->head = node;
    l->tail = node;
    l->count++;
}

void m5_list_push_front(m5list_t *l, void *data, m5list_node_t *node)
{
    node->next = l->head;
    node->prev = NULL;
    node->data = data;
    if (l->head) l->head->prev = node; else l->tail = node;
    l->head = node;
    l->count++;
}

void m5_list_remove(m5list_t *l, m5list_node_t *node)
{
    if (node->prev) node->prev->next = node->next; else l->head = node->next;
    if (node->next) node->next->prev = node->prev; else l->tail = node->prev;
    node->next = node->prev = NULL;
    if (l->count) l->count--;
}
