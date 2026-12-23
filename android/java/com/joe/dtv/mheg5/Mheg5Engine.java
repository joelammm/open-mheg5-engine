package com.joe.dtv.mheg5;

import com.joe.dtv.core.log.DtvLog;

/**
 * Mheg5Engine — MHEG-5 引擎 JNI 綁定（v2.9.11；v2.9.13 boot 補 is-running
 * 事件＋無初始場景自動掃描 — host 加 listDir）
 * <p>
 * native 端為純 C99 ISO/IEC 13522-5 MHEG-5 引擎
 * （app/src/main/cpp/mheg5/ — ISO/IEC 13522-5 標準架構之
 * clean-room 重實作），JNI 層 {@code cpp/jni/mheg5_jni.c}。
 * <p>
 * 生命週期（對應 engine_create → boot/tick → engine_destroy）：
 * <pre>
 *   Mheg5Engine engine = Mheg5Engine.create(host, 720, 576);
 *   engine.boot("DSM://a");
 *   view.attach(engine);
 *   engine.sendKey(MhegKeys.RED);
 *   // 每幀：engine.tick(elapsed) → engine.drawOps() → Canvas 解譯
 *   engine.destroy();
 * </pre>
 * 單執行緒模型：所有 native 呼叫（boot/tick/sendKey）在 UI 線程
 * 依次執行 —— 與 MHEG-5 狀態機一致（引擎內部無鎖、零回呼重入）。
 */
public final class Mheg5Engine {

    static {
        // libmheg5.so 載入失敗（NDK 未建/ABI 不符）→ sLoaded=false，
        // create() 回 null → 上層 toast（唔 crash —— 純 Java DTV 機照播視頻）
        boolean ok = false;
        try {
            System.loadLibrary("mheg5");
            ok = true;
        } catch (Throwable t) {
            DtvLog.w("Mheg5Engine", "libmheg5.so 載入失敗（MHEG 引擎不可用）: " + t.getMessage());
        }
        sLoaded = ok;
    }

    /** native library 載入狀態（load 失敗 → create() 直接 null） */
    private static final boolean sLoaded;

    /** 引擎 handle（0 = 無效） */
    public final long handle;
    /** MHEG 標準座標寬（預設 720 — 576i SD 空間） */
    public final int width;
    /** MHEG 標準座標高（預設 576） */
    public final int height;

    private volatile boolean destroyed = false;

    private Mheg5Engine(long handle, int width, int height) {
        this.handle = handle;
        this.width = width;
        this.height = height;
    }

    // ---------------- native 方法（簽名與 mheg5_jni.c RegisterNatives 同步） ----------------

    static native long nativeCreate(NativeHost host, int width, int height);

    static native void nativeDestroy(long handle);

    static native int nativeBoot(long handle, String path);

    static native int nativeSendKey(long handle, int key);

    static native boolean nativeTick(long handle, int elapsedMs);

    static native byte[] nativeGetDrawOps(long handle);

    /** v2.9.39：最近一次 sendKey 有否 UserInput link 消費（引擎旗標）。
     * 零消費 → 場景無對應鍵 link —— 上層可實施「receiver 層紅鍵語義」
     * fallback（重啟互動服務 → TVBar 重現 —— 真電視紅鍵=互動入口慣例）。 */
    static native int nativeLastKeyFired(long handle);

    static native String nativeVersion();

    static native String nativeLastError(long handle);

    static native void nativeSetLogLevel(long handle, int level);

    /** v2.9.51：halt_timers 開關 —— 設 true 後 timer processing 跳過全部
     *  TimerFired 事件。用途：CH82 開 MHEG 後設 true → TVBar 保持顯示；
     *  CH83 保持 false（auto-advance 到股票場景）。 */
    static native void nativeSetHaltTimers(long handle, int halt);

    /** v2.9.22：注入現行服務資訊（:GSI 居民程式資料源）。boot 前叫。 */
    static native void nativeSetServiceInfo(long handle, int sid, int onid,
                                            int tsid, int lcn);

    /** v2.9.28：注入服務路由提示（共享輪播 app 目錄 ↔ sid 映射）。boot 前叫。 */
    static native void nativeSetServiceRoutes(long handle, int[] sids,
                                              String[] prefixes);

    /** v2.9.67：注入 hub 自動面板跳轉（82 TVBar 嘅 u/100.m first panel）。 */
    static native void nativeSetHubPanel(long handle, String hubScene,
                                         String panelPath, int delayMs);

    /** v2.9.67：注入 82 黃鍵零消費 fallback（股票 panel 遊進路徑）。 */
    static native void nativeEnableYellowFallback(long handle, String path);

    // ---------------- 生命週期 ----------------

    /**
     * 建立引擎。host 不可 null；寬高傳 MHEG 標準座標（720×576）。
     * 回傳 null = native 庫未載入／建立失敗。
     */
    public static Mheg5Engine create(NativeHost host, int width, int height) {
        if (!sLoaded || host == null) return null;
        long h = nativeCreate(host, width, height);
        if (h == 0) return null;
        return new Mheg5Engine(h, width, height);
    }

    /** 引擎版本字串（native 常數） */
    public static String version() {
        return sLoaded ? nativeVersion() : "native unavailable";
    }

    /** 啟動應用（載入 boot 群組、執行 :OnStartUp → TransitionTo 首場景）
     *  v2.9.64（審計 #13）：destroyed 衛生檢查（與 lastKeyFired 同款）——
     *  銷毀後 boot 會對已釋放 handle 呼叫 native（use-after-free）。 */
    public boolean boot(String startupPath) {
        if (destroyed) return false;
        return nativeBoot(handle, startupPath) == 0;
    }

    /** 遙控鍵輸入（ETSI 鍵碼見 {@link MhegKeys}） */
    public boolean sendKey(int key) {
        if (destroyed) return false;
        return nativeSendKey(handle, key) == 0;
    }

    /** v2.9.39：最近一次 sendKey 有否 UserInput link 消費 —— 引擎
     * last_userinput_fired 旗標直讀（sendKey 進入時清零、任何 307
     * link fire 時置 1）。 */
    public boolean lastKeyFired() {
        return !destroyed && nativeLastKeyFired(handle) != 0;
    }

    /** 引擎心跳：處理計時器／延遲事件。回傳 true = 場景變更需重繪 */
    public boolean tick(int elapsedMs) {
        if (destroyed) return false;
        return nativeTick(handle, elapsedMs);
    }

    /** 繪製清單（draw-ops 位元組碼，由 {@link MhegView} Canvas 解譯） */
    public byte[] drawOps() {
        if (destroyed) return null;
        return nativeGetDrawOps(handle);
    }

    /** 最近一次錯誤（診斷用）。
     *  v2.9.67（audit A1）：destroyed guard —— 銷毀後唔再對已釋放 handle
     *  呼叫 native（use-after-free 面），回傳哨兵字串俾上層 log 診斷。 */
    public String lastError() {
        if (destroyed) return "(engine destroyed)";
        return nativeLastError(handle);
    }

    /** 日誌級別（0=全、1=error、2=info、3=verbose 診斷） */
    public void setLogLevel(int level) {
        if (destroyed) return;
        nativeSetLogLevel(handle, level);
    }

    /**
     * v2.9.51：設 halt_timers 開關。
     * <p>
     * halt=true → mheg5_tick 內 timer processing 跳過全部 TimerFired 事件
     * （SetTimer 唔會自動 fire → 場景唔會自動 advance）。
     * <p>
     * 用途：CH82 sid 開 MHEG 後設 true → TVBar（ch85/sub1.m）保持顯示，
     * 唔再 auto-advance 去 sub2.m → s/100.m（股票場景）。
     * CH83 保持 false（auto-advance 到 inews/s/100.m 股票 —— 用戶確認
     * CH83 行為正確）。
     */
    public void setHaltTimers(boolean halt) {
        if (!destroyed) nativeSetHaltTimers(handle, halt ? 1 : 0);
    }

    /**
     * v2.9.22：注入現行服務資訊 —— :GSI（GetServiceInfo）居民程式之
     * 資料源。boot 前叫（sid/lcn 來自現行頻道；onid/tsid 無資料傳 0）。
     * <p>
     * 真流實證：TVB 共享輪播（同 PID 1001 服務 sid 0x52/0x53）boot
     * a → svr/105.m 路由場景以 6 組 Call(:GSI, item 1500,
     * "rec://svc/cur", 結果變數 1882/1883/1885…) 識別現行服務再分岔
     * ch85/（TVB Plus）或 inews/（無綫新聞台）app。舊版 :GSI 未實作
     * → 兩台行同一條路由（「無綫新聞臺開啟 MHEG 識別 TVB Plus，
     * 相反亦然」—— 用戶實報）。未注入 → GSI 容錯略過（舊行為）。
     */
    public void setServiceInfo(int sid, int onid, int tsid, int lcn) {
        if (!destroyed) nativeSetServiceInfo(handle, sid, onid, tsid, lcn);
    }

    /**
     * v2.9.28：注入服務路由提示 —— 共享輪播「app 目錄 ↔ sid」映射。
     * boot 前叫；兩陣列等長（最多 8 對）。
     * <p>
     * 用戶 2026-09-22 實報（TVB 共享輪播 PID 1001）：MHEG5 82（前
     * SID85）＝TVBAR（ch85/ 目錄）；NEWS BAR＝83（inews/）。引擎據此
     * 做：① TestEvent 路由 link 競逐仲裁（真流 svr/105.m links
     * 682/683/685 條件全 data=0，v2.9.27 寬鬆語義下 FIFO 首個永遠先
     * fire → 兩台齊行 TVBar —— 揀屬現行服務嗰條）；② TestEvent
     * link 裸相對路徑（如 "sub1.m"）以現行服務 app 目錄優先解析。
     * <p>
     * 未注入 → 引擎行為與 v2.9.27 完全一致（零回歸）。
     */
    public void setServiceRoutes(int[] sids, String[] prefixes) {
        if (destroyed || sids == null || prefixes == null
                || sids.length != prefixes.length || sids.length == 0
                || sids.length > 8) {
            return;
        }
        nativeSetServiceRoutes(handle, sids, prefixes);
    }

    /**
     * v2.9.67：注入 hub 自動面板跳轉（J2 82 台 TVBar）。
     * <p>
     * 578MHz TVB 共享輪播實證：82 台自然 plan 六 banner（ch85/sub1.m 5 秒
     * timer）→ ch85/sub1_1.m hub（3 Link 零視覺，SetTimer 3600s）之後
     *冇任何自然出口 —— 用戶實報「ch82 現在顯示 blank」。
     * 本規則：hub 到場 delayMs 內冇鍵消費 → 引擎自動 TransitionTo
     * panelPath（下一個節目 panel 平板 — 用戶需要 default 面板）。
     * <p>
     * 任何鍵消費（黃鍵 553 等場景 link）／場景已轉 → 即時解除，
     * 黃鍵股票原路不受影響。
     * <p>
     * 83 台唔調用（inews 有原生黃鍵流程）。
     */
    public void setHubPanel(String hubScene, String panelPath, int delayMs) {
        if (destroyed) return;
        nativeSetHubPanel(handle, hubScene, panelPath, delayMs);
    }

    /**
     * v2.9.67：注入 82 黃鍵零消費 fallback（股票 panel 遊進）。
     * <p>
     * 真流實證：82 嘅 root panels（u/w/n）冇 102 (黃鍵) UserInput link，
     * 83 嘅 inews 面板有原生黃鍵 link。本規則：sendKey(102) 後零消費
     * → 引擎自動 TransitionTo（82 股票查詢 — 用戶要求「股票功能
     * 黃鍵遊進，盡量似原本」）。原路 = sub1/sub1_1 link 553 嘅同一
     * 落點（經 sub2.m），而家 panel 遊進後直接跳（省一跳）——
     * 完全與原語義 equivalent。
     */
    public void enableYellowFallback(String path) {
        if (destroyed) return;
        nativeEnableYellowFallback(handle, path);
    }

    /** 銷毀引擎（MHEG-5 exit — 冪等、線程安全） */
    public synchronized void destroy() {
        if (!destroyed) {
            destroyed = true;
            nativeDestroy(handle);
        }
    }

    @Override
    protected void finalize() {
        destroy();
    }
}
