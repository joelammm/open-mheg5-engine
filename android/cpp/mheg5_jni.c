/*
 * mheg5_jni.c — JNI 綁定層 (DTV App ↔ MHEG-5 C99 引擎)
 * =====================================================
 * Clean-room ISO/IEC 13522-5 MHEG-5 JNI 橋接層。
 * 對應 iTK 之 itkporting 移植層: 檔案/NVM/日誌 host 回呼。
 * 全部在呼叫執行緒上同步執行 (單執行緒引擎模型, 與 MHEG-5 一致)。
 *
 * 綁定目標: com.joe.dtv.mheg5.Mheg5Engine (Java — 用戶指定 Java + C,
 * 不要 Kotlin)。host 介面: com.joe.dtv.mheg5.NativeHost
 *   readFile(String) -> byte[]   (DSM:// ram:/ nvm:/ 路徑)
 *   nvmRead(String)  -> byte[]
 *   nvmWrite(String, byte[]) -> int
 *   onQuit() -> void
 *   listDir(String) -> String[]  (v2.9.13 — 自動場景掃描)
 */
#include <jni.h>
#include <string.h>
#include <stdlib.h>
#include <android/log.h>
#include "mheg5/mheg5.h"
#include "mheg5/mheg5_render.h"

#define TAG "Mheg5Engine"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

/* host 上下文: JavaVM（進程級）＋ 每引擎獨立 host 物件參考
 * v2.9.24：拆全域 g_ctx.host_ref —— 舊版單一 GlobalRef 由 JNI_create
 * 覆寫：①兩個引擎並存時 host 回調全部走後者（cross-talk）；②
 * destroy 唔清 ref → 每次開開關閉 MHEG 漏一個 GlobalRef（長 session
 * 洩漏）。而家 ctx 經 m5host_t.user 逐引擎接線，destroy 隨手回收。 */
typedef struct {
    JavaVM *vm;
    jobject host_ref;               /* com.joe.dtv.mheg5.NativeHost GlobalRef */
    /* v2.9.65（audit P0-1）：回呼 class/methodID 快取。舊版每次回呼
     * GetObjectClass 新建 1 個局部 ref 從不 DeleteLocalRef —— 大輪播
     * 數百檔案條目即破 Android 預設 512 局部 ref 表 → native abort
     * （小夾具少讀取永遠揭不開）。改為：class 一次性 lazy 建 GlobalRef
     * 快照、methodID 進級穩定逐槽快取 —— 回呼熱路徑零新建引用，
     * destroy 時統一釋放。 */
    jclass host_cls;                /* NativeHost GlobalRef（lazy init） */
    jmethodID m_read_file;
    jmethodID m_nvm_read;
    jmethodID m_nvm_write;
    jmethodID m_on_quit;
    jmethodID m_list_dir;
} jni_ctx_t;

static JNIEnv *ctx_env(const jni_ctx_t *c)
{
    JNIEnv *env = NULL;
    if (c && c->vm) {
        int st = (*c->vm)->GetEnv(c->vm, (void **)&env, JNI_VERSION_1_6);
        if (st != JNI_OK) env = NULL;
    }
    return env;
}

/* v2.9.65：host class 一次性快照（GlobalRef）—— 失敗回 -1（容錯敗，
 * 回呼端照舊回負值）。Local ref 取完即 DeleteLocalRef，零殘留。 */
static int host_ensure_class(jni_ctx_t *ctx, JNIEnv *env)
{
    if (ctx->host_cls) return 0;
    jclass cls = (*env)->GetObjectClass(env, ctx->host_ref);
    if (!cls) { (*env)->ExceptionClear(env); return -1; }
    ctx->host_cls = (jclass)(*env)->NewGlobalRef(env, cls);
    (*env)->DeleteLocalRef(env, cls);
    return ctx->host_cls ? 0 : -1;
}

/* ---------- host 回呼實作 ---------- */

static int host_read_file(void *user, const char *path, uint8_t *buf,
                          uint32_t buf_size, uint32_t *out_size)
{
    jni_ctx_t *ctx = (jni_ctx_t *)user;
    JNIEnv *env = ctx_env(ctx);
    jstring jpath;
    jbyteArray jdata;
    jsize n;
    if (!env || !ctx->host_ref) return -1;
    if (host_ensure_class(ctx, env) != 0) return -1;
    if (!ctx->m_read_file) {
        ctx->m_read_file = (*env)->GetMethodID(env, ctx->host_cls, "readFile",
                                              "(Ljava/lang/String;)[B");
        if (!ctx->m_read_file) {
            (*env)->ExceptionClear(env);
            return -1;
        }
    }
    jmethodID mid = ctx->m_read_file;
    jpath = (*env)->NewStringUTF(env, path);
    if (!jpath) return -1;
    jdata = (jbyteArray)(*env)->CallObjectMethod(env, ctx->host_ref, mid, jpath);
    (*env)->DeleteLocalRef(env, jpath);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return -1;
    }
    if (!jdata) return -1;
    n = (*env)->GetArrayLength(env, jdata);
    if (n <= 0) {
        (*env)->DeleteLocalRef(env, jdata);
        return -1;
    }
    /* v2.9.34：部分填充語義 —— 舊版 n > buf_size 直接回 -1（成個讀取
     * 失敗）：真流股票資料檔（165KB/217KB）對引擎固定緩衝（2048B）
     * 係「全滅」而非「截斷」→ Text 預載必敗 → ContentAvailable 永不
     * 報 → 股票資料鏈斷頭（「股票報價仍然失效」頭號根因）。改為填
     * buf_size 前綴＋回實際填入量 —— 引擎端 m5_engine_read_full 靠
     * 增長重試攞全檔；其他固定緩衝呼叫者（舊介面）由全滅降級為前綴
     * 截斷（行為寬鬆化，零回歸風險）。 */
    uint32_t copy = ((uint32_t)n < buf_size) ? (uint32_t)n : buf_size;
    (*env)->GetByteArrayRegion(env, jdata, 0, (jsize)copy, (jbyte *)buf);
    (*env)->DeleteLocalRef(env, jdata);
    *out_size = copy;
    return 0;
}

static int host_nvm_read(void *user, const char *key, uint8_t *buf,
                         uint32_t buf_size, uint32_t *out_size)
{
    jni_ctx_t *ctx = (jni_ctx_t *)user;
    JNIEnv *env = ctx_env(ctx);
    jstring jkey;
    jbyteArray jdata;
    jsize n;
    if (!env || !ctx->host_ref) return -1;
    if (host_ensure_class(ctx, env) != 0) return -1;
    if (!ctx->m_nvm_read) {
        ctx->m_nvm_read = (*env)->GetMethodID(env, ctx->host_cls, "nvmRead",
                                             "(Ljava/lang/String;)[B");
        if (!ctx->m_nvm_read) {
            (*env)->ExceptionClear(env);
            return -1;
        }
    }
    jmethodID mid = ctx->m_nvm_read;
    jkey = (*env)->NewStringUTF(env, key);
    if (!jkey) return -1;
    jdata = (jbyteArray)(*env)->CallObjectMethod(env, ctx->host_ref, mid, jkey);
    (*env)->DeleteLocalRef(env, jkey);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return -1;
    }
    if (!jdata) return -1;
    n = (*env)->GetArrayLength(env, jdata);
    if (n <= 0) {
        (*env)->DeleteLocalRef(env, jdata);
        return -1;
    }
    /* v2.9.34：部分填充語義（與 host_read_file 對齊 —— NVM 大值同樣
     * 由「全滅」降級為前綴，READPERSISTENT 端 511B+NUL 截斷照常）*/
    {
        uint32_t copy = ((uint32_t)n < buf_size) ? (uint32_t)n : buf_size;
        (*env)->GetByteArrayRegion(env, jdata, 0, (jsize)copy, (jbyte *)buf);
        (*env)->DeleteLocalRef(env, jdata);
        *out_size = copy;
        return 0;
    }
}

static int host_nvm_write(void *user, const char *key, const uint8_t *data,
                          uint32_t len)
{
    jni_ctx_t *ctx = (jni_ctx_t *)user;
    JNIEnv *env = ctx_env(ctx);
    jstring jkey; jbyteArray jdata;
    jint r;
    if (!env || !ctx->host_ref) return -1;
    if (host_ensure_class(ctx, env) != 0) return -1;
    if (!ctx->m_nvm_write) {
        ctx->m_nvm_write = (*env)->GetMethodID(env, ctx->host_cls, "nvmWrite",
                                              "(Ljava/lang/String;[B)I");
        if (!ctx->m_nvm_write) {
            (*env)->ExceptionClear(env);
            return -1;
        }
    }
    jmethodID mid = ctx->m_nvm_write;
    jkey = (*env)->NewStringUTF(env, key);
    if (!jkey) return -1;
    jdata = (*env)->NewByteArray(env, (jsize)len);
    if (!jdata) { (*env)->DeleteLocalRef(env, jkey); return -1; }
    (*env)->SetByteArrayRegion(env, jdata, 0, (jsize)len, (const jbyte *)data);
    r = (*env)->CallIntMethod(env, ctx->host_ref, mid, jkey, jdata);
    (*env)->DeleteLocalRef(env, jkey);
    (*env)->DeleteLocalRef(env, jdata);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return -1;
    }
    return (int)r;
}

static void host_log(void *user, int level, const char *msg)
{
    (void)user;
    switch (level) {
    case 1: LOGE("[MHEG5] %s", msg); break;
    default: LOGI("[MHEG5] %s", msg); break;
    }
}

static void host_on_quit(void *user)
{
    jni_ctx_t *ctx = (jni_ctx_t *)user;
    JNIEnv *env = ctx_env(ctx);
    if (!env || !ctx->host_ref) return;
    if (host_ensure_class(ctx, env) != 0) return;
    if (!ctx->m_on_quit) {
        ctx->m_on_quit = (*env)->GetMethodID(env, ctx->host_cls, "onQuit", "()V");
        if (!ctx->m_on_quit) { (*env)->ExceptionClear(env); return; }
    }
    (*env)->CallVoidMethod(env, ctx->host_ref, ctx->m_on_quit);
    /* v2.9.65：pending exception 清理 —— Java 端 onQuit 擲例外時不清，
     * 掛住嘅 exception 令後續所有 JNI 呼叫行為未定義（與其他回呼
     * 之 ExceptionCheck → Clear 慣例對齊）。 */
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

/* v2.9.13: 目錄枚舉（boot 無初始場景時之自動場景掃描） */
static int host_list_dir(void *user, const char *path, char *out,
                         uint32_t out_size)
{
    jni_ctx_t *ctx = (jni_ctx_t *)user;
    JNIEnv *env = ctx_env(ctx);
    jstring jpath;
    jobjectArray arr;
    jsize n;
    uint32_t used = 0;
    int written = 0;
    if (!env || !ctx->host_ref || !out || out_size == 0) return -1;
    out[0] = 0;
    if (host_ensure_class(ctx, env) != 0) return -1;
    if (!ctx->m_list_dir) {
        ctx->m_list_dir = (*env)->GetMethodID(env, ctx->host_cls, "listDir",
                                             "(Ljava/lang/String;)[Ljava/lang/String;");
        if (!ctx->m_list_dir) {
            (*env)->ExceptionClear(env);
            return -1;
        }
    }
    jmethodID mid = ctx->m_list_dir;
    jpath = (*env)->NewStringUTF(env, path);
    if (!jpath) return -1;
    arr = (jobjectArray)(*env)->CallObjectMethod(env, ctx->host_ref, mid, jpath);
    (*env)->DeleteLocalRef(env, jpath);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return -1;
    }
    if (!arr) return 0;
    n = (*env)->GetArrayLength(env, arr);
    for (jsize i = 0; i < n; i++) {
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, arr, i);
        if (!s) continue;
        const char *cs = (*env)->GetStringUTFChars(env, s, NULL);
        if (cs) {
            size_t l = strlen(cs);
            if (l > 0 && used + l + 2 < out_size) {
                memcpy(out + used, cs, l);
                used += l;
                out[used++] = '\n';
                written++;
            }
            (*env)->ReleaseStringUTFChars(env, s, cs);
        }
        (*env)->DeleteLocalRef(env, s);
    }
    (*env)->DeleteLocalRef(env, arr);
    out[used] = 0;
    return written;
}

/* ---------- JNI 公開方法 ----------
 * Java: com.joe.dtv.mheg5.Mheg5Engine (static native) */

static jlong JNI_create(JNIEnv *env, jclass clazz, jobject host,
                         jint width, jint height)
{
    m5engine_t *eng;
    jni_ctx_t *ctx;
    m5host_t h;
    (void)clazz;
    /* v2.9.24：每引擎獨立 ctx（拆全域 host_ref —— 雙引擎交談／
     * GlobalRef 洩漏見檔頂註） */
    ctx = (jni_ctx_t *)calloc(1, sizeof(*ctx));
    if (!ctx) return 0;
    if ((*env)->GetJavaVM(env, &ctx->vm) != JNI_OK) { free(ctx); return 0; }
    ctx->host_ref = (*env)->NewGlobalRef(env, host);
    if (!ctx->host_ref) { free(ctx); return 0; }

    memset(&h, 0, sizeof(h));
    h.read_file = host_read_file;
    h.nvm_read = host_nvm_read;
    h.nvm_write = host_nvm_write;
    h.log = host_log;
    h.on_quit = host_on_quit;
    h.list_dir = host_list_dir;      /* v2.9.13: 自動場景掃描 */
    h.user = ctx;                    /* v2.9.24：逐引擎回調接線 */

    eng = mheg5_engine_create(&h, (int)width, (int)height);
    if (!eng) {
        (*env)->DeleteGlobalRef(env, ctx->host_ref);
        free(ctx);
        return 0;
    }
    return (jlong)(intptr_t)eng;
}

static void JNI_destroy(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    if (!eng) return;
    /* v2.9.24：destroy 同步回收 ctx（GlobalRef＋結構）—— 舊版
     * 淨係毀引擎，GlobalRef 永遠唔清（開關 MHEG 每次漏一個）。 */
    jni_ctx_t *ctx = (jni_ctx_t *)eng->host.user;
    mheg5_engine_destroy(eng);
    if (ctx) {
        if (ctx->host_ref) (*env)->DeleteGlobalRef(env, ctx->host_ref);
        /* v2.9.65：回呼方法快取同步回收（class GlobalRef —— audit P0-1） */
        if (ctx->host_cls) (*env)->DeleteGlobalRef(env, ctx->host_cls);
        free(ctx);
    }
}

static jint JNI_boot(JNIEnv *env, jclass clazz, jlong handle, jstring path)
{
    (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    if (!eng) return MHEG5_ERR_PARAM;
    const char *p = path ? (*env)->GetStringUTFChars(env, path, NULL) : NULL;
    int r = mheg5_boot(eng, p ? p : "DSM://startup");
    if (p) (*env)->ReleaseStringUTFChars(env, path, p);
    return r;
}

static jint JNI_send_key(JNIEnv *env, jclass clazz, jlong handle, jint key)
{
    (void)env; (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    return eng ? mheg5_send_key(eng, (int)key) : MHEG5_ERR_PARAM;
}

/* v2.9.39：send_key 消費旗標查詢 —— Java 層「receiver 層紅鍵語義」
 * fallback 判定（零 link 消費 → 重啟互動服務 → TVBar 重現）。
 * 經 mheg5.h 公開 API（m5engine_t 對 JNI 為 opaque —— 不可直取欄位）。 */
static jint JNI_last_key_fired(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)env; (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    return mheg5_last_userinput_fired(eng);
}

static jboolean JNI_tick(JNIEnv *env, jclass clazz, jlong handle, jint elapsed)
{
    (void)env; (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    if (!eng) return JNI_FALSE;
    return mheg5_tick(eng, (int)elapsed) ? JNI_TRUE : JNI_FALSE;
}

static jbyteArray JNI_get_draw_ops(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    if (!eng) return NULL;
    uint8_t *buf; uint32_t size;
    if (mheg5_get_draw_ops(eng, &buf, &size) != MHEG5_OK || !buf) return NULL;
    jbyteArray arr = (*env)->NewByteArray(env, (jsize)size);
    if (!arr) return NULL;
    (*env)->SetByteArrayRegion(env, arr, 0, (jsize)size, (const jbyte *)buf);
    return arr;
}

static jstring JNI_version(JNIEnv *env, jclass clazz)
{
    (void)clazz;
    return (*env)->NewStringUTF(env, mheg5_version());
}

static jstring JNI_last_error(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    return (*env)->NewStringUTF(env, mheg5_last_error(eng));
}

static void JNI_set_log_level(JNIEnv *env, jclass clazz, jlong handle, jint lvl)
{
    (void)env; (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    if (eng) mheg5_set_log_level(eng, (int)lvl);
}

/* v2.9.51：halt_timers 開關 —— Java 層 mheg5_set_halt_timers(true) 後
 * timer processing 跳過全部 TimerFired 事件（CH82 保持 TVBar 用）。 */
static void JNI_set_halt_timers(JNIEnv *env, jclass clazz, jlong handle, jint halt)
{
    (void)env; (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    if (eng) mheg5_set_halt_timers(eng, (int)halt);
}

/* v2.9.22：注入現行服務資訊（:GSI 居民程式資料源 — boot 前叫）。
 * 真流 svr/105.m（TVB 共享路由場景）6 組 Call(:GSI) 靠呢個分岔：
 * 82 TVB Plus／83 無綫新聞 → 各自 ch85//inews/ app。 */
static void JNI_set_service_info(JNIEnv *env, jclass clazz, jlong handle,
                                 jint sid, jint onid, jint tsid, jint lcn)
{
    (void)env; (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    if (eng) mheg5_set_service_info(eng, (int)sid, (int)onid, (int)tsid, (int)lcn);
}

/* v2.9.28：注入服務路由提示 —— 共享輪播「app 目錄 ↔ sid」映射
 * （用戶 2026-09-22 實報：82 前 SID85＝TVBAR ch85/；83＝NEWS BAR
 * inews/）。TestEvent 路由 link 競逐仲裁＋裸相對路徑服務上下文之
 * 依據；Java 層 boot 前叫。 */
static void JNI_set_service_routes(JNIEnv *env, jclass clazz, jlong handle,
                                    jintArray sids, jobjectArray prefixes)
{
    (void)clazz;
    m5engine_t *eng = (m5engine_t *)(intptr_t)handle;
    if (!eng || !sids || !prefixes) return;
    jsize n = (*env)->GetArrayLength(env, sids);
    jsize m = (*env)->GetArrayLength(env, prefixes);
    if (n <= 0 || n != m || n > 8) return;

    int32_t rs[8];
    const char *rp[8];
    jstring js[8];
    int count = 0;
    memset(rs, 0, sizeof(rs));
    memset(rp, 0, sizeof(rp));
    memset(js, 0, sizeof(js));
    for (jsize i = 0; i < n; i++) {
        jint v = 0;
        (*env)->GetIntArrayRegion(env, sids, i, 1, &v);
        js[i] = (jstring)(*env)->GetObjectArrayElement(env, prefixes, i);
        if (!js[i]) continue;
        rp[i] = (*env)->GetStringUTFChars(env, js[i], NULL);
        if (!rp[i]) continue;
        rs[i] = (int32_t)v;
        count++;
    }
    if (count == (int)n) {
        mheg5_set_service_routes(eng, rs, rp, (int)n);
    }
    for (jsize i = 0; i < n; i++) {
        if (rp[i]) (*env)->ReleaseStringUTFChars(env, js[i], rp[i]);
        if (js[i]) (*env)->DeleteLocalRef(env, js[i]);
    }
}

/* ---------- v2.9.67：hub 自動面板＋黃鍵 fallback ---------- */
static void JNI_set_hub_panel(JNIEnv *env, jclass cls, jlong h,
                              jstring hub, jstring panel, jint delay)
{
    m5engine_t *eng = h ? (m5engine_t *)(intptr_t)h : NULL;
    if (!eng) return;
    const char *h8 = hub ? (*env)->GetStringUTFChars(env, hub, NULL) : NULL;
    const char *p8 = panel ? (*env)->GetStringUTFChars(env, panel, NULL) : NULL;
    if (h8 && p8) {
        mheg5_set_hub_panel(eng, h8, p8, (uint32_t)delay);
    }
    if (h8) (*env)->ReleaseStringUTFChars(env, hub, h8);
    if (p8) (*env)->ReleaseStringUTFChars(env, panel, p8);
}

static void JNI_enable_yellow_fallback(JNIEnv *env, jclass cls, jlong h,
                                       jstring path)
{
    m5engine_t *eng = h ? (m5engine_t *)(intptr_t)h : NULL;
    if (!eng) return;
    const char *p8 = path ? (*env)->GetStringUTFChars(env, path, NULL) : NULL;
    if (p8) {
        mheg5_enable_yellow_fallback(eng, p8);
        (*env)->ReleaseStringUTFChars(env, path, p8);
    }
}

/* ---------- 註冊 ----------
 * 靜態 native 方法 (Java 端 static native 對應 — 簽名第二參數 jclass) */
static const JNINativeMethod kMethods[] = {
    { "nativeCreate",     "(Lcom/joe/dtv/mheg5/NativeHost;II)J",
      (void *)JNI_create },
    { "nativeDestroy",    "(J)V",                    (void *)JNI_destroy },
    { "nativeBoot",       "(JLjava/lang/String;)I",  (void *)JNI_boot },
    { "nativeSendKey",    "(JI)I",                   (void *)JNI_send_key },
    { "nativeLastKeyFired", "(J)I",                  (void *)JNI_last_key_fired },
    { "nativeTick",       "(JI)Z",                   (void *)JNI_tick },
    { "nativeGetDrawOps", "(J)[B",                   (void *)JNI_get_draw_ops },
    { "nativeVersion",    "()Ljava/lang/String;",    (void *)JNI_version },
    { "nativeLastError",  "(J)Ljava/lang/String;",   (void *)JNI_last_error },
    { "nativeSetLogLevel","(JI)V",                   (void *)JNI_set_log_level },
    { "nativeSetHaltTimers", "(JI)V",                (void *)JNI_set_halt_timers },   /* v2.9.51 */
    { "nativeSetServiceInfo", "(JIIII)V",            (void *)JNI_set_service_info },
    { "nativeSetServiceRoutes", "(J[I[Ljava/lang/String;)V",
      (void *)JNI_set_service_routes },
    { "nativeSetHubPanel", "(JLjava/lang/String;Ljava/lang/String;I)V",
      (void *)JNI_set_hub_panel },                                     /* v2.9.67 */
    { "nativeEnableYellowFallback", "(JLjava/lang/String;)V",
      (void *)JNI_enable_yellow_fallback },                            /* v2.9.67 */
};

jint JNI_OnLoad(JavaVM *vm, void *reserved)
{
    (void)reserved;
    JNIEnv *env = NULL;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    jclass cls = (*env)->FindClass(env, "com/joe/dtv/mheg5/Mheg5Engine");
    if (!cls) return JNI_ERR;
    if ((*env)->RegisterNatives(env, cls, kMethods,
                                sizeof(kMethods) / sizeof(kMethods[0])) != 0)
        return JNI_ERR;
    LOGI("MHEG-5 C99 引擎 native library 已載入 (com.joe.dtv)");
    return JNI_VERSION_1_6;
}
