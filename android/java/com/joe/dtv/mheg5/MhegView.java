package com.joe.dtv.mheg5;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.util.DisplayMetrics;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import com.joe.dtv.core.log.DtvLog;

import androidx.annotation.Nullable;

import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.Charset;
import java.nio.charset.CodingErrorAction;
import java.util.ArrayList;
import java.util.Locale;

/**
 * MhegView — MHEG-5 繪製清單（draw-ops）渲染器（v2.9.11；v2.9.18 虛擬 RCU 色鍵欄）
 * <p>
 * 對應機頂盒 gstb 圖形中介層：C99 引擎輸出 draw-ops 位元組碼
 * （{@code mheg5_render.c} 線性化場景樹），本視圖解譯並以 Canvas 繪製。
 * Kotlin MhegView.kt → Java 轉譯（用戶指定 Java + C）。
 * <p>
 * v2.9.18 虛擬遙控器色鍵欄：手機冇 KEYCODE_PROG_* 實體鍵 —— 互動
 * 服務（TVB bar 等）嘅 MHEG Link 熱鍵（紅/綠/黃/藍）由此欄觸發。
 * 螢幕底部 56dp 色鍵欄：點擊 → sendKey(ETSI 色鍵碼) → 引擎
 * UserInput 事件 → Link 匹配 → :Action（TransitionTo 下一場景）。
 * <p>
 * Draw-ops 契約（與 cpp/mheg5/mheg5_render.h 同步）：
 * {@code [u8 op][u8 flags][u16 aux]} + 依 op 固定參數（big-endian）。
 * <p>
 * 公開介面與 v2.9.4 舊版（app/ui/MhegView）完全一致：
 * {@code setHost/open/close/isOpen/onKeyDown} —— MainActivity 僅換 import。
 * 執行緒：UI 線程單線程模型（引擎單線程契約）；onDraw 驅動 tick＋重繪。
 */
public final class MhegView extends View {

    /** 宿主回調（BACK / :Quit 動作離開） */
    public interface Host {
        void onExitMheg();

        /** v2.9.39：按鍵送達引擎但場景無 UserInput link 消費（零 fire）。
         * 上層據此實施「receiver 層紅鍵語義」fallback —— 真電視紅鍵
         * =互動入口慣例（TVB 82 台 ch85 app 全場景鏈無紅鍵 link，
         * 真機 v2.9.37 實證 TVBar 期按紅鍵零反應）。 */
        default void onKeyUnhandled(int mhegKey) { }
        /** 用戶在 MhegView 上觸控或按鍵互動（供宿主取消自動收起計時器） */
        default void onUserInteraction() { }
    }

    @Nullable
    private Mheg5Engine engine;
    @Nullable
    private CarouselVfsHost vfs;
    @Nullable
    private Host host;
    /** MHEG 應用結束 → 宿主離開（host.onExitMheg）
     *  ⚠ 引擎回調發生喺 native 呼叫棧內（sendKey/tick → :Quit 動作）—
     *  必須 post 到下一幀先執行 closeMheg/destroy，否則引擎自毀 =
     *  use-after-free native crash。 */
    private final Runnable quitRunner = new Runnable() {
        @Override
        public void run() {
            post(new Runnable() {
                @Override
                public void run() {
                    Host h = host;
                    if (h != null) h.onExitMheg();
                }
            });
        }
    };

    /* v2.9.64（審計 #8）：bitmapCache 全清式驅逐（>64 張即 clear）改 LRU ——
     * 舊版 ≥65 張場景嗰刻全 cache 清空 → 之後每幀全 miss 全量解碼（掉幀
     * 主因之一）。LinkedHashMap accessOrder（get/put 均重排）容量 64，
     * 超限驅逐最舊一張並 recycle。解碼/繪製全喺 UI 線程、bitmap 即用即棄
     * （drawBitmap 消費喺同一 op 內完成），驅逐時唔會有張 bitmap 仲畫緊。
     * 引擎/開關 cache 之 bitmapCache.clear()（open/close）語義不變。 */
    private final java.util.LinkedHashMap<String, Bitmap> bitmapCache =
            new java.util.LinkedHashMap<String, Bitmap>(64, 0.75f, true) {
                @Override
                protected boolean removeEldestEntry(
                        java.util.Map.Entry<String, Bitmap> eldest) {
                    if (size() <= 64) return false;
                    Bitmap old = eldest.getValue();
                    if (old != null) old.recycle(); // 驅逐即回收（唔等 GC）
                    return true;
                }
            };
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    /* ---------- v2.9.45：MHEG HK 字體（rec://font/hk1 等效） ----------
     * Sony BRAVIA 真機（PKG3.931UCCDA）HK profile 用
     * DFPGothicPW5-BIG5HK-SONY-20160913_MHEG.ttf 渲染 MHEG 文字；
     * 舊版一律 Typeface.DEFAULT（Android 系統字體 Roboto/Noto）→
     * 用戶實報「唔係原本渲染字體，係透過 Android 程式渲染，整體還原
     * 度一般」。本欄以字體管線取代：用戶自帶原版（私有目錄）→ 內置
     * assets（v2.9.46 起為 Sony 原版 DFPGothicPW5-BIG5HK，自官方
     * PKG3.931UCCDA 韌體提取 —— 10MB、Big5+HKSCS 全覆蓋）→ null
     * （回落系統字體，零回歸）。draw-ops aux font-id（引擎 v2.9.45）
     * 決定每筆文字用邊款 —— sceneTypeface(fontId)。
     * 惰性解析：首次 open()（用戶撳紅/黃鍵開互動服務）先載 ——
     * 10MB TTF 唔喺冷啟動付代價（唔用 MHEG 嘅用戶零成本）。 */
    @Nullable
    private volatile Typeface hkTypeface;
    private volatile boolean hkTypefaceResolved = false;

    /* ---------- v2.9.46：真實用戶鍵序列（補發鏈中止判準） ----------
     * 遙控／觸控輸入每送一次引擎遞增；延遲補發鍵（postKeyDelayed）
     * 每段先對錶：序列變咗＝用戶喺補發期間自行操作（佢嘅鍵已由
     * onKeyDown 直接送引擎）→ 合成補發鏈即刻中止（唔再注入 ——
     * 避免舊補發鍵喺用戶新操作之後至到，擾亂佢嘅導航）。C 引擎
     * 端 v2.9.46「轉場暫存鍵」同樣喺新場景激活後交付 —— 兩層配合
     * 令 82 紅／83 黃入口鍵送達有確定性（時序競態根治）。 */
    private int userKeySeq = 0;

    /* ---- v2.9.67（審計 B3·P2）：pending 補發鍵鏈註冊表 ----
     * deliverPendingKey 每段 runnable 於 postDelayed 前註冊入此表，
     * close() 統一 removeCallbacks 剝除（唔已完成嘅排程即刻取消）。
     * Runnable 正常跑完後仍留喺表內 —— removeCallbacks 對不再排隊之
     * message 係 no-op，無害；close() 清表即歸零。
     * 註：冇用 removeCallbacks(null)「清全部」—— AOSP MessageQueue
     * .removeMessages(h, r, …) 對 r==null 直接早返（null 係 no-op，
     * 唔係清全部）；getHandler().removeCallbacksAndMessages(null) 就
     * 會波及共用 ViewRootHandler 上其他 view 嘅 pending post —— 故
     * 用註冊表精準剝除本 view 嘅補發鏈。 */
    private final java.util.ArrayList<Runnable> pendingKeyChains =
            new java.util.ArrayList<>();

    /* ---- 虛擬 RCU 色鍵欄（v2.9.18） ---- */
    /** ETSI 色鍵碼（與 MhegKeys 同步） */
    private static final int[] RCU_KEYS = {
            MhegKeys.RED, MhegKeys.GREEN, MhegKeys.YELLOW, MhegKeys.BLUE };
    private static final int[] RCU_COLORS = {
            0xFFE53935, 0xFF43A047, 0xFFFDD835, 0xFF1E88E5 };
    private static final String[] RCU_LABELS = { "紅鍵", "綠鍵", "黃鍵", "藍鍵" };
    /** 色鍵欄高度（px；建構時計算 = 56dp） */
    private final int rcuBarHeight;
    /** v2.9.35：真電視隱藏虛擬 RCU 色鍵欄 —— 佢係畀冇實體色鍵嘅觸控
     *  裝置用（v2.9.18）；喺真電視盒（實體遙控有紅/綠/黃/藍鍵）只會
     *  遮住 MHEG 場景底部 56dp（股票報價面板下半 —— 用戶實報「顯示
     *  位置錯誤」成分之一）。判準與 UiModeHelper 一致：系統電視形態
     *  （uiMode=TELEVISION / leanback）或無觸控屏 → 隱藏；手機（含
     *  強制 TV 模式 debug 配置 —— 佢有觸控、遙控模擬器有紅鍵但冇黃綠
     *  藍）照顯示。 */
    private final boolean rcuBarEnabled;
    /** 熱鍵閃爍回饋（索引；-1 = 無） */
    private int rcuFlashIndex = -1;
    private long rcuFlashUntil = 0L;

    /** 避開右側模擬遙控（RemotePadView）— 防止紅綠黃藍欄與模擬鍵盤重疊 */
    private boolean avoidRightPad = false;
    /** 現行服務台號（82=TVBar / 83=股票報價，動態顯示色鍵標籤） */
    private int serviceContextSid = 0;

    public void setServiceContext(int sid) {
        this.serviceContextSid = sid;
        postInvalidate();
    }

    private String rcuLabelFor(int idx) {
        if (serviceContextSid == 82) {
            switch (idx) {
                case 0: return "TVBar";
                case 1: return "綠鍵";
                case 2: return "股票報價";
                case 3: return "退出";
            }
        } else if (serviceContextSid == 83) {
            switch (idx) {
                case 0: return "紅鍵";
                case 1: return "綠鍵";
                case 2: return "股票報價";
                case 3: return "退出";
            }
        }
        return RCU_LABELS[idx];
    }

    /* ---- 極簡電視遙控（如小米 Mi Box S，無數字鍵/色鍵）D-pad 互動鍵盤條 ---- */
    private static final String[] DPAD_KP_LABELS = {
            "1", "2", "3", "4", "5", "6", "7", "8", "9", "0",
            "OK", "紅", "綠", "黃", "藍", "收起"
    };
    private static final int[] DPAD_KP_KEYS = {
            MhegKeys.KEY_1, MhegKeys.KEY_2, MhegKeys.KEY_3, MhegKeys.KEY_4, MhegKeys.KEY_5,
            MhegKeys.KEY_6, MhegKeys.KEY_7, MhegKeys.KEY_8, MhegKeys.KEY_9, MhegKeys.KEY_0,
            MhegKeys.SELECT, MhegKeys.RED, MhegKeys.GREEN, MhegKeys.YELLOW, MhegKeys.BLUE, -1
    };
    private boolean dpadKeypadOpen = false;
    private int dpadKeypadIndex = 0;

    /** MHEG 座標空間（720×576）→ 16:9 居中畫布縮放與偏移 */
    private float scaleX = 1f;
    private float scaleY = 1f;
    private float offsetX = 0f;
    private float offsetY = 0f;

    public void setAvoidRightPad(boolean avoid) {
        if (this.avoidRightPad != avoid) {
            this.avoidRightPad = avoid;
            postInvalidate();
        }
    }

    public boolean isDpadKeypadOpen() {
        return dpadKeypadOpen;
    }

    public void toggleDpadKeypad() {
        dpadKeypadOpen = !dpadKeypadOpen;
        if (dpadKeypadOpen && (dpadKeypadIndex < 0 || dpadKeypadIndex >= DPAD_KP_KEYS.length)) {
            dpadKeypadIndex = 0;
        }
        postInvalidate();
    }

    public boolean handleDpadKeypadKey(KeyEvent event) {
        if (!dpadKeypadOpen || event.getAction() != KeyEvent.ACTION_DOWN) return dpadKeypadOpen;
        int kc = event.getKeyCode();
        if (kc == KeyEvent.KEYCODE_BACK || kc == KeyEvent.KEYCODE_ESCAPE) {
            dpadKeypadOpen = false;
            postInvalidate();
            return true;
        }
        if (kc == KeyEvent.KEYCODE_DPAD_LEFT) {
            dpadKeypadIndex = (dpadKeypadIndex - 1 + DPAD_KP_KEYS.length) % DPAD_KP_KEYS.length;
            postInvalidate();
            return true;
        }
        if (kc == KeyEvent.KEYCODE_DPAD_RIGHT) {
            dpadKeypadIndex = (dpadKeypadIndex + 1) % DPAD_KP_KEYS.length;
            postInvalidate();
            return true;
        }
        if (kc == KeyEvent.KEYCODE_DPAD_CENTER || kc == KeyEvent.KEYCODE_ENTER) {
            int mk = DPAD_KP_KEYS[dpadKeypadIndex];
            if (mk < 0) {
                dpadKeypadOpen = false;
                postInvalidate();
                return true;
            }
            Mheg5Engine e = engine;
            if (e != null) {
                sendMhegKey(e, mk, "D-pad 互動鍵盤（" + DPAD_KP_LABELS[dpadKeypadIndex] + "）");
            }
            postInvalidate();
            return true;
        }
        return true;
    }

    private void updateScale(int w, int h, @Nullable Mheg5Engine e) {
        if (e == null || w <= 0 || h <= 0) return;
        float targetAspect = 16f / 9f;
        float viewAspect = w / (float) h;
        float drawW, drawH;
        if (viewAspect > targetAspect + 0.01f) {
            drawH = h;
            drawW = h * targetAspect;
        } else if (viewAspect < targetAspect - 0.01f) {
            drawW = w;
            drawH = w / targetAspect;
        } else {
            drawW = w;
            drawH = h;
        }
        offsetX = (w - drawW) * 0.5f;
        offsetY = (h - drawH) * 0.5f;
        scaleX = drawW / (float) e.width;
        scaleY = drawH / (float) e.height;
    }

    private int rcuBarEffectiveWidth(int totalW) {
        float density = getResources().getDisplayMetrics().density;
        /* 精簡左下角膠囊寬度（上限 310dp），避免遮擋 82 台右側 TVBar 底部「播映中」白框及右側模擬遙控 */
        int maxPillW = Math.round(310f * density);
        int avail = totalW - Math.round(16f * density);
        if (avoidRightPad) {
            int padReserve = Math.round(196f * density);
            avail = Math.max(totalW / 2, totalW - padReserve);
        }
        return Math.max(1, Math.min(avail, maxPillW));
    }

    private int dpadKeypadEffectiveWidth(int totalW) {
        if (!avoidRightPad) return totalW;
        int padReserve = Math.round(196f * getResources().getDisplayMetrics().density);
        return Math.max(totalW / 2, totalW - padReserve);
    }

    private long lastFrameTime = 0L;

    public MhegView(Context context) {
        super(context);
        // 唔行 View 焦點路由 —— 按鍵由 MainActivity.dispatchKeyEvent 統一轉發
        //（單一路徑，杜絕「焦點視圖 + activity 轉發」雙重派發）。觸控照常。
        setFocusable(false);
        setClickable(true);
        textPaint.setTypeface(Typeface.DEFAULT);
        textPaint.setSubpixelText(true);
        textPaint.setLinearText(true);
        /* v2.9.44：zh-HK locale —— HKSCS 字形揀選（Noto CJK 區域變體：
         * 港式字形 vs 大陸/台式字形）。廣播文字以 Big5-HKSCS 解碼後，
         * locale 決定同一 Unicode 碼位揀邊個字形變體。*/
        textPaint.setTextLocale(new Locale("zh", "HK"));
        /* v2.9.45：HK 字體改惰性解析（open() —— 首次開互動服務先載，
         * 冷啟動零成本）；呢度唔做嘢。 */
        setVisibility(GONE);
        DisplayMetrics dm = getResources().getDisplayMetrics();
        float d = dm != null ? dm.density : 2f;
        rcuBarHeight = Math.round(36f * d);
        rcuBarEnabled = !isTvFormFactor(context);
    }

    public void setHost(@Nullable Host h) {
        host = h;
    }

    /** v2.9.35：真電視形態判準（與 UiModeHelper.isSystemTv 同源並補齊
     *  無觸控盒 —— 無視設定強制覆寫：覆寫只影響導航形態，唔代表裝置
     *  有實體色鍵）。 */
    private static boolean isTvFormFactor(Context context) {
        int uiMode = context.getResources().getConfiguration().uiMode
                & android.content.res.Configuration.UI_MODE_TYPE_MASK;
        if (uiMode == android.content.res.Configuration.UI_MODE_TYPE_TELEVISION)
            return true;
        if (context.getPackageManager().hasSystemFeature("android.software.leanback"))
            return true;
        return !context.getPackageManager()
                .hasSystemFeature("android.hardware.touchscreen");
    }

    /* ---------- v2.9.45：HK 字體解析與場景字體選擇 ---------- */

    /**
     * v2.9.45：MHEG HK 字體（rec://font/hk1 等效）解析。
     * <p>
     * 優先順序（參考 Sony BRAVIA 真機字體搜尋路徑 —— 韌體
     * /basic/lib/DFPGothicPW5-BIG5HK-SONY-20160913_MHEG.ttf）：
     * <ol>
     * <li>用戶自帶原版 —— 外部私有目錄 {@code fonts/hk1.ttf} 或
     *     萬用名 {@code *BIG5HK*.ttf}／{@code DFPGothic*.ttf}
     *     （adb／檔案管理器放入 /Android/data/com.joe.dtv/files/fonts/）；
     * <li>內部私有目錄同款（root／備份還原形態）；
     * <li>內置 assets {@code fonts/hk1.ttf}（v2.9.46 起為 Sony 原版
     *     DFPGothicPW5-BIG5HK-SONY-20160913 —— 自 PKG3.931UCCDA
     *     官方韌體提取，Big5+HKSCS 全覆蓋；見
     *     assets/fonts/README.txt ＋ tools/fonts/extract_sony_font.sh）；
     * <li>全部失敗 → null（回落 Typeface.DEFAULT —— 與 v2.9.44 行為
     *     完全一致，零回歸）。
     * </ol>
     * 首次 open() 惰性載入（一次性、非每幀 —— 10MB TTF 唔喺冷啟動付代價）
     * —— 失敗只影響字體觀感，唔影響功能。
     */
    @Nullable
    private static Typeface resolveHkFont(Context ctx) {
        Typeface t = fontFromDir(ctx.getExternalFilesDir(null));
        if (t != null) return t;
        t = fontFromDir(ctx.getFilesDir());
        if (t != null) return t;
        try {
            Typeface a = Typeface.createFromAsset(ctx.getAssets(), "fonts/hk1.ttf");
            DtvLog.i("MhegFont", "HK 字體源：內置 assets/fonts/hk1.ttf"
                    + "（Noto Sans HK，SIL OFL 1.1 開源黑體，Big5+HKSCS 全覆蓋）");
            return a;
        } catch (Throwable err) {
            DtvLog.w("MhegFont", "hk1.ttf assets 載入失敗: " + err.getMessage());
            return null;
        }
    }

    /** 私有目錄 fonts/ 下揀用戶自帶字體（hk1.ttf 確切名 → 萬用名比對） */
    @Nullable
    private static Typeface fontFromDir(@Nullable java.io.File dir) {
        if (dir == null) return null;
        try {
            java.io.File fdir = new java.io.File(dir, "fonts");
            java.io.File exact = new java.io.File(fdir, "hk1.ttf");
            if (exact.isFile()) return typefaceOf(exact);
            java.io.File[] files = fdir.listFiles();
            if (files == null) return null;
            for (java.io.File f : files) {
                String n = f.getName().toLowerCase(Locale.ROOT);
                if (!n.endsWith(".ttf") && !n.endsWith(".otf")) continue;
                if (n.contains("big5hk") || n.contains("dfpgothic")) return typefaceOf(f);
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    @Nullable
    private static Typeface typefaceOf(java.io.File f) {
        try {
            Typeface t = Typeface.createFromFile(f);
            DtvLog.i("MhegFont", "HK 字體源：用戶自帶 " + f.getAbsolutePath());
            return t;
        } catch (Throwable err) {
            DtvLog.w("MhegFont", "用戶字體載入失敗（棄用）: " + f.getAbsolutePath()
                    + " — " + err.getMessage());
            return null;
        }
    }

    /**
     * v2.9.45：draw-ops aux font-id → 場景文字字體。
     * <p>
     * 真機語義：HK profile 嘅預設字體本身就係 BIG5HK 字體（Sony
     * BRAVIA /basic/lib/DFPGothicPW5-BIG5HK —— 場景中只有 1/8 Text
     * 顯式引用 rec://font/hk1，其餘行預設；預設路徑嘅中文都係同一
     * BIG5HK 字體渲染）。故此：hkTypeface 可用 → 全部場景文字統一
     * 用（fontId==1 顯式 hk1／fontId==0 預設 —— 而家同源；fontId
     * 保留供日後分字體路由〔例如他日內置 Tiresias 等他款〕）；
     * hkTypeface 唔可用 → Typeface.DEFAULT（v2.9.44 行為，零回歸）。
     * 喺 OP_TEXT/OP_ENTRY/OP_BUTTON/OP_LIST 四個文字繪製點統一套用。 */
    private Typeface sceneTypeface(int fontId) {
        return hkTypeface != null ? hkTypeface : Typeface.DEFAULT;
    }

    /** 開啟互動服務（engine 已 boot；vfs 提供點陣圖解碼用檔案讀取）
     *  v2.9.67（審計 B3·P2）：開頭 userKeySeq++ —— 新 session 開新對錶；
     * 就算舊 session 有任何漏網補發段（未到 close 剝除窗口），其
     * capture 嘅 seqAtStart 必失配 → run() 即刻中止，唔會落新引擎。 */
    public void open(@Nullable Mheg5Engine e, @Nullable CarouselVfsHost vfsHost) {
        userKeySeq++;   /* v2.9.67：新 session 開新對錶 */
        engine = e;
        vfs = vfsHost;
        if (vfsHost != null) {
            vfsHost.setOnQuitListener(quitRunner);
        }
        /* v2.9.45：HK 字體惰性解析 —— 首次開互動服務先載（v2.9.46 起
         * 內置 Sony 原版 10MB TTF，唔喺冷啟動付代價）。喺 UI 線程同步
         * 載（~百 ms 級，一次性，開互動服務本嚟就有 boot 輪播等待）；
         * 失敗回落 null＝系統字體。 */
        if (!hkTypefaceResolved) {
            hkTypefaceResolved = true;
            hkTypeface = resolveHkFont(getContext());
            if (hkTypeface != null) {
                DtvLog.i("MhegFont", "MHEG HK 字體就緒（rec://font/hk1 等效）");
            } else {
                DtvLog.w("MhegFont", "MHEG HK 字體不可用 —— 回落系統字體（Typeface.DEFAULT）");
            }
        }
        recycleBitmapCache();
        dpadKeypadOpen = false;
        updateScale(getWidth(), getHeight(), e);
        lastFrameTime = android.os.SystemClock.elapsedRealtime();
        /* v2.9.69：幀判定狀態重置 —— 舊 session 嘅 ops 雜湊/len 唔會對
         * 新引擎首幀（否則第一幀誤判「無變」即刻跌心跳，開場滯後）。 */
        lastOpsValid = false;
        lastOpsLen = -1;
        lastOpsHash = 0;
        steadyFrames = 0;
        setVisibility(VISIBLE);
        postInvalidate();
    }

    public void close() {
        /* v2.9.67（審計 B3·P2）：清理 pending 補發鍵鏈 —— 舊設計只熄燈
         *（visibility GONE），已 postDelayed 嘅補發段仍留喺主迴圈排程；
         * 雖然段 runnable 靠 engine==null 早返棄置，但若 close→open
         *（換台重開互動服務）快過殘餘段嘅排程時限，舊鏈會撞上新
         * session 嘅引擎。雙保險：
         * ① 註冊表剝除 —— 每 chain removeCallbacks（連同段間排程）；
         * ② userKeySeq++ —— 舊鏈每段 capture 嘅 seqAtStart（見
         *    deliverPendingKey 對錶，v2.9.46 既有機制，唔重加）對錶
         *    失配 → 漏網段 run() 首兩判準照樣中止。 */
        for (int i = 0; i < pendingKeyChains.size(); i++) {
            removeCallbacks(pendingKeyChains.get(i));
        }
        pendingKeyChains.clear();
        userKeySeq++;   /* v2.9.67：對錶推進 — 舊 session 補發鏈自然中止 */
        if (vfs != null) vfs.setOnQuitListener(null);
        engine = null;
        vfs = null;
        dpadKeypadOpen = false;
        recycleBitmapCache();
        setVisibility(GONE);
    }

    private void recycleBitmapCache() {
        for (Bitmap b : bitmapCache.values()) {
            if (b != null && !b.isRecycled()) b.recycle();
        }
        bitmapCache.clear();
    }

    public boolean isOpen() {
        return getVisibility() == VISIBLE && engine != null;
    }

    /** v2.9.35：虛擬 RCU 色鍵欄係咪顯示（真電視=false —— 供宿主決定
     *  要唔要彈色鍵欄指引 toast）。 */
    public boolean isRcuBarEnabled() {
        return rcuBarEnabled;
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        updateScale(w, h, engine);
    }

    @Override
    protected void onDraw(@Nullable Canvas canvas) {
        super.onDraw(canvas);
        Mheg5Engine e = engine;
        if (canvas == null || e == null) {
            return;
        }
        /* 引擎心跳（計時器／延遲事件 —— 虛擬 Timer 遞減）；
         * v2.9.69：dirty 傳回而家係幀速判定嘅第一信號源。 */
        long now = android.os.SystemClock.elapsedRealtime();
        int elapsed = (int) Math.max(0L, Math.min(1000L, now - lastFrameTime));
        lastFrameTime = now;
        boolean dirty = e.tick(elapsed);

        byte[] ops = e.drawOps();
        if (ops == null) {
            /* v2.9.15：透空（露出底層直播視頻）— 唔再鋪黑。
             * v2.9.69：50ms 密心跳等場景落 —— 場景一出 dirty/雜湊變即拉
             * 返緊循環。close() 後 GONE 自然停。 */
            if (isOpen()) postInvalidateDelayed(NULL_OPS_FRAME_MS);
            return;
        }
        /* v2.9.34：直接渲染引擎本幀 draw-ops。（歷史註：舊版曾試 ops 快取，
         * 但 Android 每次重繪都要重填 canvas，「跳重繪」唔成立 —— v2.9.69
         * 真正得益係幀速降級，見下。） */
        renderOps(canvas, ops);
        int h = fnv1a(ops, ops.length);
        boolean changed = dirty || !lastOpsValid
                || ops.length != lastOpsLen || h != lastOpsHash;
        lastOpsValid = true;
        lastOpsLen = ops.length;
        lastOpsHash = h;
        /* v2.9.18：虛擬 RCU 色鍵欄（疊加喺 draw-ops 之上 — 唔屬 MHEG 場景） */
        if (dpadKeypadOpen) {
            drawDpadKeypad(canvas);
        } else {
            drawRcuBar(canvas);
        }
        /* v2.9.69 自適應幀速（63-連續無變 → 83ms 心跳）：
         * 舊版每幀無條件 postInvalidate() 60fps 循環 —— 每幀 JNI 重新
         * 生成成個場景 op 位元組流（股票場景 232KB）＋全畫面重繪，
         * 60fps × 232KB ≈ 14MB/s churn ＋常年滿載 —— 83 台卡頓根源。
         * 有變（dirty / op 流變動）→ postInvalidate() 緊循環 60fps；
         * 無變連續 STEADY 帖 → postInvalidateDelayed(83) 心跳——
         * CPU/GPU 負載跌落心跳級，計時器照行、按鍵照即時響應。 */
        if (changed) {
            steadyFrames = 0;
            postInvalidate();
        } else if (steadyFrames < STEADY_FRAMES_BEFORE_IDLE) {
            steadyFrames++;
            postInvalidate();
        } else {
            postInvalidateDelayed(IDLE_FRAME_MS);
        }
    }

    /** v2.9.69：無變連續幾多幀後降至心跳（≥2 — 首兩幀照確認穩定） */
    private static final int STEADY_FRAMES_BEFORE_IDLE = 2;
    /** 心跳幀速間隔：~83ms ≈ 12fps（唔影響 MHEG 計時器粒度 — UI timer ≥500ms） */
    private static final long IDLE_FRAME_MS = 83L;
    /** drawOps() null（透空等場景）時心跳更密 — 唔乾等場景落 */
    private static final long NULL_OPS_FRAME_MS = 50L;
    private int steadyFrames = 0;
    private int lastOpsHash = 0;
    private int lastOpsLen = -1;
    private boolean lastOpsValid = false;

    /**
     * FNV-1a 32-bit 雜湊 — 逐 bytes O(n) 掃一幀 232KB ≈ 0.2ms。
     * op 流每幀由引擎新起（JNI）—— 靠雜湊分辨「無變幀」做幀速降級。
     * 碰撞機率 1/2^32（最壞 = 白心跳一輪長少少）— 可接受。
     */
    private static int fnv1a(byte[] b, int len) {
        int h = 0x811c9dc5;
        for (int i = 0; i < len; i++) {
            h ^= b[i] & 0xFF;
            h *= 0x01000193; /* 自動 wrap */
        }
        return h;
    }

    /**
     * 遙控鍵轉發（MainActivity.dispatchKeyEvent —— MHEG 模態層唯一按鍵路徑）。
     * 回傳 true = MHEG 引擎已接收（UserInput 事件 → Link 匹配）。
     */
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        Mheg5Engine e = engine;
        if (e == null) return false;
        int mhegKey = MhegKeys.fromKeyCode(keyCode);
        if (mhegKey == 0) return false;
        sendMhegKey(e, mhegKey, "keycode " + keyCode);
        return true;
    }

    @Override
    public boolean onTouchEvent(@Nullable MotionEvent event) {
        if (event == null) return false;
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            Mheg5Engine e = engine;
            if (e == null) return super.onTouchEvent(event);
            float x = event.getX();
            float y = event.getY();
            /* v2.9.18：色鍵欄區域 → 四分位命中對應色鍵（紅/綠/黃/藍）。
             * v2.9.35：色鍵欄喺真電視已隱藏 —— 該區域照 SELECT。 */
            if (rcuBarEnabled && !dpadKeypadOpen && y >= getHeight() - rcuBarHeight - 8f) {
                float barLeft = 8f * getResources().getDisplayMetrics().density;
                int effW = rcuBarEffectiveWidth(getWidth());
                if (x >= barLeft && x < barLeft + effW) {
                    int idx = (int) ((x - barLeft) * RCU_KEYS.length / effW);
                    if (idx < 0) idx = 0;
                    if (idx >= RCU_KEYS.length) idx = RCU_KEYS.length - 1;
                    sendMhegKey(e, RCU_KEYS[idx], RCU_LABELS[idx] + "（虛擬色鍵欄）");
                    rcuFlashIndex = idx;
                    rcuFlashUntil = android.os.SystemClock.elapsedRealtime() + 180L;
                    postInvalidate();
                    return true;
                }
            }
            /* MHEG 畫面區域 → SELECT（粗粒度；電視遙控為主輸入） */
            sendMhegKey(e, MhegKeys.SELECT, "觸控（SELECT）");
            return true;
        }
        return super.onTouchEvent(event);
    }

    /** 統一鍵輸入口（log + 引擎派發 + 重繪請求）。
     *  v2.9.46：真實用戶鍵一律遞增 userKeySeq（補發鏈中止對錶用）。 */
    private void sendMhegKey(Mheg5Engine e, int mhegKey, String source) {
        userKeySeq++;
        if (host != null) host.onUserInteraction();
        DtvLog.i("MhegView", "MHEG 鍵輸入: " + keyName(mhegKey) + "(" + mhegKey
                + ") ← " + source);
        e.sendKey(mhegKey);
        /* v2.9.39：零 link 消費通知 —— 場景無此鍵之 UserInput link */
        if (!e.lastKeyFired()) {
            DtvLog.i("MhegView", "鍵零消費（場景無 " + keyName(mhegKey)
                    + " link）→ 通知宿主 fallback");
            if (host != null) host.onKeyUnhandled(mhegKey);
        }
        postInvalidate();
    }

    /**
     * v2.9.29：外部補發鍵（開放畀 MainActivity —— 黃鍵第二入口：
     * openMheg() boot 完成後補發 YELLOW，跳過 News 橫額等待直達
     * 股票報價場景）。與 sendMhegKey 同路（log＋引擎＋重繪）。
     */
    public void postKey(int mhegKey, String source) {
        Mheg5Engine e = engine;
        if (e == null || !isOpen()) return;
        sendMhegKey(e, mhegKey, source);
    }

    /* ---------- v2.9.45：補發鍵自適應重試 ----------
     * v2.9.35 固定 600ms 單發有兩個已知丟失窗口（用戶實報 v2.9.44
     * 「82/83 紅黃鍵仍然有些少混淆」嘅間歇性成分）：
     *   ① 撞上轉場窗口 —— 舊 C 引擎 mheg5_send_key 對 transitioning
     *      狀態一律棄鍵 → 補發鍵靜默消失（boot 後場景鏈
     *      DSM://a → svr/105.m → banner 仲喺轉場中就到 600ms）；
     *      v2.9.46 已喺 C 端改為「轉場暫存鍵」（新場景激活後交付）
     *      —— 本重試鏈退居第二重保險；
     *   ② 送得太早被路由場景零消費吞掉／太遲錯過 banner 5 秒 timer。
     * 分段重試（首 600ms ＋ 四段 500-800ms 段間重試 —
     * PENDING_KEY_RETRY_MS，合計 ~3.2s（v2.9.67 校準 — 對齊現實排程
     * 600＝始段＋500/600/700/800 四段重試；舊註釋誤寫 ~2.6s 只計重試段），
     * 全喺 banner 5 秒 timer 窗口內），
     * 每段後查引擎 lastKeyFired：零消費先重試、有消費即停。
     * 補發鍵唔行 host.onKeyUnhandled（合成鍵—— 避免 v2.9.39 紅鍵
     * 零消費重啟 fallback 擾亂補發鏈：TVB app 全場景鏈無紅鍵 link，
     * 紅鍵補發必零消費，若行回調，第 3 段重試（>1.5s 防抖窗）會觸發
     * closeMheg+openMheg 無限循環）。
     * <p>
     * v2.9.46 兩項升級（配合 C 引擎「轉場暫存鍵」機制 —— 見
     * mheg5_engine.c deferred_key）：
     * <ul>
     * <li>每段發送前先查 lastKeyFired —— 若上一段補發撞轉場被引擎
     *     暂存、已喺新場景激活後交付並消費，旗標會保持 1（無新
     *     send_key 重置佢）→ 即刻收隊（杜絕同鍵雙發）；
     * <li>用戶接管中止（userKeySeq 對錶）—— 補發等待期間用戶自己
     *     按咗任何鍵（佢嘅鍵已由 onKeyDown 即時送引擎）→ 剩餘補發
     *     段全部取消（合成注入唔應該追住用戶嘅新操作）。 */
    private static final long[] PENDING_KEY_RETRY_MS = { 500L, 600L, 700L, 800L };

    /**
     * v2.9.35：外部補發鍵延遲交付 —— boot 完成後場景鏈仍在轉場中
     * （路由場景 svr/105.m → banner sub1.m 要等第一個 tick 先載入），
     * 即刻送會俾路由場景消費掉（UserInput 喺 router 無 link 匹配 →
     * 事件静默消失 —— 黃鍵補發機制自 v2.9.29 從未真正送達 banner
     * 場景；紅鍵從未有補發）。延遲 deliveryMs（600ms ≈ 37 tick —
     * 轉場鏈早已穩定，banner 5 秒 timer 仍在窗口內）先送：黃鍵 →
     * link 553 直達股票場景；紅鍵 → 82 台 TVBar 入口（真機 STB
     * 紅鍵語義：MHEG 常駐，紅鍵直達運行中 app）。期間已關閉 → 棄置。
     * v2.9.45：單發升級自適應重試（見 PENDING_KEY_RETRY_MS）——
     * 撞轉場/零消費自動補救，簽名不變（MainActivity 零改動）。 */
    public void postKeyDelayed(int mhegKey, String source, long deliveryMs) {
        deliverPendingKey(mhegKey, source, 0, Math.max(100L, deliveryMs));
    }

    /** 補發鍵分段交付（attempt 由 0 起；delayMs 為本段延遲）
     *  v2.9.67（審計 B3·P2）：段 runnable 註冊入 pendingKeyChains ——
     *  close() 統一 removeCallbacks 剝除未完成的排程。逐段 capture
     *  seq 對錶（v2.9.46 既有，見下）保持不變。 */
    private void deliverPendingKey(final int mhegKey, final String source,
                                   final int attempt, long delayMs) {
        final int seqAtStart = userKeySeq;
        final Runnable segment = new Runnable() {
            @Override
            public void run() {
                Mheg5Engine e = engine;
                if (e == null || !isOpen()) return;   // 已關閉 — 棄置
                if (userKeySeq != seqAtStart) {       // v2.9.46：用戶接管 — 中止
                    DtvLog.i("MhegView", "補發鏈中止（用戶於補發期間自行操作）");
                    return;
                }
                if (attempt > 0 && e.lastKeyFired()) { // v2.9.46：轉場暫存鍵已交付並消費
                    DtvLog.i("MhegView", "補發鍵已於轉場後送達並消費 — 收隊");
                    return;
                }
                DtvLog.i("MhegView", "MHEG 鍵輸入: " + keyName(mhegKey)
                        + "(" + mhegKey + ") ← " + source
                        + "（延遲補發 第" + (attempt + 1) + "段）");
                e.sendKey(mhegKey);
                boolean consumed = e.lastKeyFired();
                postInvalidate();
                if (!consumed) {
                    boolean more = attempt < PENDING_KEY_RETRY_MS.length;
                    DtvLog.i("MhegView", "補發鍵零消費（撞轉場窗口或場景無 "
                            + keyName(mhegKey) + " link）→ "
                            + (more ? "排下一段重試" : "已達最後一段 — 停止"));
                    if (more) {
                        deliverPendingKey(mhegKey, source, attempt + 1,
                                PENDING_KEY_RETRY_MS[Math.min(attempt,
                                        PENDING_KEY_RETRY_MS.length - 1)]);
                    }
                }
            }
        };
        /* v2.9.67（審計 B3）：註冊入 pendingKeyChains — close() 剝除 */
        pendingKeyChains.add(segment);
        postDelayed(segment, delayMs);
    }

    /**
     * v2.9.45：MHEG EPG 路由（借鑑 Sony BRAVIA stm_mheg_epg_key_handler
     * 智慧路由 —— GUIDE 鍵喺 MHEG 應用運行中先俾 MHEG 引擎（BTN_EPG →
     * BTN_MHEG5_EPG），零消費先回落原生 EPG）。呢度：送 ETSI 300
     * （ETSI ES 202 184 EPG 鍵碼）入引擎；回傳 true＝場景有 EPG link
     * 消費（MHEG 自家 EPG 接手）；false＝零消費（調用方開原生全屏
     * EPG —— EpgActivity 叠喺互動層上，退場後 MHEG 仍在）。 */
    public boolean sendKeyEpg() {
        Mheg5Engine e = engine;
        if (e == null || !isOpen()) return false;
        sendMhegKey(e, MhegKeys.EPG, "GUIDE（MHEG EPG 路由）");
        return e.lastKeyFired();
    }

    /** ETSI 鍵碼 → 名稱（診斷 log 用；v2.9.45 加 EPG） */
    private static String keyName(int key) {
        switch (key) {
            case MhegKeys.RED: return "RED";
            case MhegKeys.GREEN: return "GREEN";
            case MhegKeys.YELLOW: return "YELLOW";
            case MhegKeys.BLUE: return "BLUE";
            case MhegKeys.EPG: return "EPG";
            case MhegKeys.SELECT: return "SELECT";
            case MhegKeys.CANCEL: return "CANCEL";
            case MhegKeys.UP: return "UP";
            case MhegKeys.DOWN: return "DOWN";
            case MhegKeys.LEFT: return "LEFT";
            case MhegKeys.RIGHT: return "RIGHT";
            default: return "K";
        }
    }

    /* ---------- v2.9.44：16:9 顯形變形（anamorphic）文字橫向拉伸 ----------
     * MHEG 場景空間 720×576 → 螢幕各自縮放（1920×1080：scaleX 2.667 /
     * scaleY 1.875）。方框/直線/位置以 scaleX 橫向拉伸，但文字字高只隨
     * scaleY —— 舊版文字橫向零拉伸 → CJK 字形比框位窄 ~30%、行寬同
     * 位不對齊（用戶實報「文字渲染有問題」成分之二；根因之一係引擎
     * 顏色 T=0 隱形——已喺 v2.9.44 C 端修復）。真機 STB 同樣將
     * 576i MHEG 平面同視頻一齊拉滿 16:9 螢幕 —— setTextScaleX
     * 令字形橫向同比拉伸（measureText 同步反映，對齊計算不變）。
     * RCU 色鍵欄文字唔屬場景空間 —— drawRcuBar 前重設 1f。 */
    private float textScaleX() {
        return scaleY > 0.01f ? scaleX / scaleY : 1f;
    }

    /**
     * v2.9.18 虛擬 RCU 色鍵欄繪製：底部半透明黑底 + 紅/綠/黃/藍四鍵。
     * 命中閃爍：按下 180ms 內高亮（回饋）。
     */
    private void drawRcuBar(Canvas canvas) {
        if (!isOpen() || !rcuBarEnabled) return;   // v2.9.35：真電視隱藏
        int fullW = getWidth();
        int h = getHeight();
        if (fullW <= 0 || h <= 0) return;
        float density = getResources().getDisplayMetrics().density;
        float barLeft = 8f * density;
        float barBottom = h - 6f * density;
        float top = barBottom - rcuBarHeight;
        int w = rcuBarEffectiveWidth(fullW);
        float cw = w / (float) RCU_KEYS.length;

        paint.setStyle(Paint.Style.FILL);
        paint.setColor(0x99080C12);
        canvas.drawRoundRect(new RectF(barLeft, top, barLeft + w, barBottom),
                10f * density, 10f * density, paint);

        boolean flash = android.os.SystemClock.elapsedRealtime() < rcuFlashUntil;
        textPaint.setTextScaleX(1f);   /* v2.9.44：RCU 欄唔屬場景空間 */
        textPaint.setTypeface(hkTypeface != null ? hkTypeface : Typeface.DEFAULT);
        for (int i = 0; i < RCU_KEYS.length; i++) {
            float left = barLeft + i * cw;
            float right = (i == RCU_KEYS.length - 1) ? barLeft + w : barLeft + (i + 1) * cw;
            float pad = Math.max(2f, 3f * density);
            RectF cell = new RectF(left + pad, top + 4f * density, right - pad, barBottom - 4f * density);
            boolean hit = flash && i == rcuFlashIndex;
            paint.setColor(RCU_COLORS[i]);
            canvas.drawRoundRect(cell, 7f * density, 7f * density, paint);
            if (hit) {
                paint.setColor(0xFFFFFFFF);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(2.5f);
                canvas.drawRoundRect(cell, 7f * density, 7f * density, paint);
                paint.setStyle(Paint.Style.FILL);
            }
            float fs = Math.max(11f, rcuBarHeight * 0.32f);
            textPaint.setTextSize(fs);
            textPaint.setColor(RCU_KEYS[i] == MhegKeys.YELLOW ? 0xFF10141C : 0xFFFFFFFF);
            String label = rcuLabelFor(i);
            float tw = textPaint.measureText(label);
            Paint.FontMetrics fm = textPaint.getFontMetrics();
            float tx = left + (right - left - tw) / 2f;
            float ty = (cell.top + cell.bottom) / 2f - (fm.descent - fm.ascent) / 2f - fm.ascent;
            canvas.drawText(label, tx, ty, textPaint);
        }
    }

    /* ---------- draw-ops 解譯（與 mheg5_render.h 契約同步） ---------- */

    /* 審計 #10（P3，skip 註明）：每幀 RectF 等短命物件分配唔重構 ——
     * 改單一暫存 RectF 可零分配，但牽涉 renderOps 內全部繪製點共用
     * field（儲存/清理回歸面大），而現狀每幀只得個位數至十幾個短命
     * 物件（ART 分代 GC 成本極低），重構收益低 —— 保留現狀。 */

    /**
     * v2.9.64（審計 #6）：draw-ops 定長欄位邊界守衛 —— 引擎/渲染契約同步
     * 失誤或嗰幀 ops 被截斷時，舊版 buf.getInt() 直拆 BufferUnderflowException
     * → onDraw 每幀崩潰。每個 OP_ 分支開頭先 expect 該 op 嘅固定欄位總長
     * （4-byte 公共頭 op/flags/fontId 之外），不足即中止本幀解譯 —— drawOps()
     * 每幀全量重產，唔使逐 op 補救。
     */
    private static boolean expect(ByteBuffer buf, int fixedBytes) {
        return buf.remaining() >= fixedBytes;
    }

    /** 極簡電視遙控（Mi Box S）D-pad 互動鍵盤浮條：←→ 揀掣、OK 確認、BACK 收起 */
    private void drawDpadKeypad(Canvas canvas) {
        int fullW = getWidth();
        int h = getHeight();
        if (fullW <= 0 || h <= 0) return;
        int w = dpadKeypadEffectiveWidth(fullW);
        float barH = Math.max(rcuBarHeight, 52f * getResources().getDisplayMetrics().density);
        float top = h - barH - 8f;
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(0xDD0D131C);
        canvas.drawRoundRect(new RectF(8f, top, w - 8f, h - 8f), 12f, 12f, paint);

        int n = DPAD_KP_LABELS.length;
        float cellW = (w - 24f) / (float) n;
        textPaint.setTextScaleX(1f);
        textPaint.setTypeface(hkTypeface != null ? hkTypeface : Typeface.DEFAULT_BOLD);
        float fs = Math.max(12f, Math.min(barH * 0.30f, cellW * 0.45f));
        textPaint.setTextSize(fs);
        Paint.FontMetrics fm = textPaint.getFontMetrics();

        for (int i = 0; i < n; i++) {
            float left = 12f + i * cellW + 2f;
            float right = 12f + (i + 1) * cellW - 2f;
            RectF cell = new RectF(left, top + 6f, right, h - 14f);
            boolean sel = (i == dpadKeypadIndex);
            int bg = 0xFF232C3B;
            if (DPAD_KP_KEYS[i] == MhegKeys.RED) bg = 0xFFC62828;
            else if (DPAD_KP_KEYS[i] == MhegKeys.GREEN) bg = 0xFF2E7D32;
            else if (DPAD_KP_KEYS[i] == MhegKeys.YELLOW) bg = 0xFFF9A825;
            else if (DPAD_KP_KEYS[i] == MhegKeys.BLUE) bg = 0xFF1565C0;
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(sel ? brighten(bg) : bg);
            canvas.drawRoundRect(cell, 8f, 8f, paint);
            if (sel) {
                paint.setStyle(Paint.Style.STROKE);
                paint.setColor(0xFFFFFFFF);
                paint.setStrokeWidth(3f);
                canvas.drawRoundRect(cell, 8f, 8f, paint);
            }
            textPaint.setColor(DPAD_KP_KEYS[i] == MhegKeys.YELLOW ? 0xFF10141C : 0xFFFFFFFF);
            String lbl = DPAD_KP_LABELS[i];
            float tw = textPaint.measureText(lbl);
            float tx = left + (right - left - tw) / 2f;
            float ty = (cell.top + cell.bottom) / 2f - (fm.descent - fm.ascent) / 2f - fm.ascent;
            canvas.drawText(lbl, tx, ty, textPaint);
        }
    }

    private void renderOps(Canvas canvas, byte[] ops) {
        int rootSave = canvas.save();
        canvas.translate(offsetX, offsetY);
        try {
            renderOpsInternal(canvas, ops);
        } finally {
            canvas.restoreToCount(rootSave);
        }
    }

    private void renderOpsInternal(Canvas canvas, byte[] ops) {
        ByteBuffer buf = ByteBuffer.wrap(ops);
        while (buf.remaining() >= 4) {
            int op = buf.get() & 0xFF;
            int flags = buf.get() & 0xFF;
            /* v2.9.45：aux（舊為保留零）＝ font-id（引擎 mheg5_render.c
             * 同步）：0=預設（uk1/無指定）、1=rec://font/hk*（HK 字體）。
             * OP_TEXT/OP_ENTRY/OP_BUTTON/OP_LIST 四個文字繪製點消費。 */
            int fontId = buf.getShort() & 0xFFFF;
            switch (op) {
                case OP_CLEAR:
                    /* v2.9.15：清屏＝透空 — MHEG 疊加層架構（直播視頻做底）。
                     * 舊行為鋪不透明黑 → 互動服務一開就黑畫面（視頻被遮）。 */
                    break;

                case OP_DESKTOP: {
                    if (!expect(buf, 4)) return; // v2.9.64：邊界守衛（審計 #6）
                    int c = buf.getInt();
                    /* v2.9.15：alpha=0（app 無 :BackgroundColour）＝透空 —
                     * 露出底層直播視頻；app 指明桌面色照畫 */
                    if ((c >>> 24) != 0) canvas.drawColor(c);
                    break;
                }

                case OP_RECT: {
                    if (!expect(buf, 28)) return; // v2.9.64：邊界守衛（審計 #6）— 7×i32
                    float x = buf.getInt() * scaleX;
                    float y = buf.getInt() * scaleY;
                    float w = buf.getInt() * scaleX;
                    float h = buf.getInt() * scaleY;
                    int fill = buf.getInt();
                    int line = buf.getInt();
                    float lw = Math.max(1f, buf.getInt() * scaleY);
                    RectF r = new RectF(x, y, x + w, y + h);
                    if ((flags & 0x01) != 0) {
                        paint.setStyle(Paint.Style.FILL);
                        paint.setColor(fill);
                        canvas.drawRect(r, paint);
                    }
                    if ((flags & 0x02) != 0) {
                        paint.setStyle(Paint.Style.STROKE);
                        paint.setColor(line);
                        paint.setStrokeWidth(lw);
                        canvas.drawRect(r, paint);
                    }
                    break;
                }

                case OP_LINE: {
                    if (!expect(buf, 24)) return; // 6×i32 (x1, y1, x2, y2, color, lw)
                    float x1 = buf.getInt() * scaleX;
                    float y1 = buf.getInt() * scaleY;
                    float x2 = buf.getInt() * scaleX;
                    float y2 = buf.getInt() * scaleY;
                    int c = buf.getInt();
                    float lw = Math.max(1f, buf.getInt() * scaleY);
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setColor(c);
                    paint.setStrokeWidth(lw);
                    canvas.drawLine(x1, y1, x2, y2, paint);
                    break;
                }

                case OP_TEXT:
                case OP_ENTRY: {
                    if (!expect(buf, 40)) return; // 10×i32 (x,y,w,h,tcol,bcol,size,just,cursor,len)
                    float x = buf.getInt() * scaleX;
                    float y = buf.getInt() * scaleY;
                    float w = buf.getInt() * scaleX;
                    float h = buf.getInt() * scaleY;
                    int tcol = buf.getInt();
                    int bcol = buf.getInt();
                    int sizeM = buf.getInt();
                    int just = buf.getInt();
                    int cursor = buf.getInt();
                    int len = buf.getInt();
                    /* v2.9.34：顯示用解碼上限 8192B —— 股票資料檔 Text
                     * （165KB/217KB）係資料持有者（細框/零框），每幀全量
                     * 解碼＋measureText 會令 60fps 掉格；可見文字上限
                     * 8K 字已遠超畫框容納（MHEG 語義本就裁剪到框）。
                     * 資料完整性喺引擎側保證（draw-ops 全長輸出）——
                     * 呢度只係顯示截斷。byte[] 讀取必須消費全量 len
                     * （唔可以 skip —— ByteBuffer 順序契約）。 */
                    int take = Math.max(0, Math.min(len, buf.remaining()));
                    int dec = Math.min(take, 8192);
                    byte[] bytes = new byte[take];
                    buf.get(bytes);
                    /* v2.9.41：截尾對齊行邊界（獨立審計 P2-6）—— 舊版喺
                     * 8192B 處硬切：Big5 多字節字元切半經 REPLACE 補
                     * U+FFFD，且最後一行唔完整。掃返最後一個 \n 先截：
                     * 顯示上限內容以完整行為單位。 */
                    if (dec < take) {
                        int cut = dec;
                        while (cut > 0 && bytes[cut - 1] != '\n' && bytes[cut - 1] != '\r') cut--;
                        if (cut > 0) {
                            dec = cut;
                        } else {
                            /* v2.9.64（審計 #9）：退掃 \n 失敗（cut==0 —
                             * 8192B 內無任何行界嘅長內容）→ Big5 雙字節尾位
                             * 退切：Big5 雙字節字元＝lead(0x81-0xFE)＋trail
                             * (0x40-0x7E/0xA1-0xFE)。截點切中字元中間經
                             * REPLACE 出 U+FFFD 佔一格。判準：
                             * ① 界內尾 byte 係 lead 且前一 byte 唔係 lead
                             *   （構唔成完整 lead+trail 對— 落單 lead，
                             *   trail 被切走）→ 退 1 剝走落單 lead；
                             * ② 界內尾 byte 係 lead、前一 byte 係 lead＝
                             *   完整雙字節尾，唔退（再退反而切正一對）。
                             * 更深嘅 1-3B 截尾對齊由 decodeText 截尾重試
                             * 路徑（UTF-8 報錯逐 byte 退 1-3）繼續兜。 */
                            if (dec >= 1) {
                                int last = bytes[dec - 1] & 0xFF;
                                boolean prevIsBig5 = dec >= 2
                                        && (bytes[dec - 2] & 0xFF) >= 0x81
                                        && (bytes[dec - 2] & 0xFF) <= 0xFE;
                                if (last >= 0x81 && last <= 0xFE && !prevIsBig5) {
                                    dec -= 1;
                                }
                            }
                        }
                    }
                    /* v2.9.37：Big5-HKSCS 自動偽測 —— 舊版一律 UTF-8 硬解：
                     * HK 廣播輪播（TVB 互動 app）中文係 Big5/HKSCS 編碼
                     * → U+FFFD 亂碼字牆（恒指/股票中文名/新聞標題全部不能睇）。
                     * 先嚴格 UTF-8（REPORT）；失敗 → Big5-HKSCS（REPLACE）。
                     * ASCII/UTF-8 內容零影響（嚴格解碼先試必中）。顯示用
                     * 解碼上限 8192B —— 股票資料檔 Text（165KB/217KB）係
                     * 資料持有者（細框/零框），每幀全量解碼＋measureText
                     * 會令 60fps 掉格；可見文字上限 8K 字已遠超畫框容納。
                     * byte[] 讀取必須消費全量 len（唔可以 skip）。 */
                    String text = decodeText(bytes, dec);

                    /* 底色（flags bit0）
                     * v2.9.41：純黑背景修復（獨立審計 P1-5）—— 舊版第二
                     * 條件（RGB≠0）排除咗 0xFF000000：白字黑底面板（TVB
                     * 標準觀感）背景唔畫 → 文字浮喺直播視頻上難睇。
                     * alpha 判斷已足夠。 */
                    if ((bcol >>> 24) != 0) {
                        paint.setStyle(Paint.Style.FILL);
                        paint.setColor(bcol);
                        canvas.drawRect(new RectF(x, y, x + w, y + h), paint);
                    }
                    /* 文字：依 MHEG-5 576i 像素行高對齊（0.86× 避免 Android em 字高超出框位），
                     * 並於 16:9 畫布下保持原比例；若單行略寬於框則微縮橫向比例防截字走位。 */
                    float fs = Math.max(8f, sizeM * scaleY * 0.86f);
                    float baseScaleX = textScaleX();
                    textPaint.setTypeface(sceneTypeface(fontId));  /* v2.9.45：字體路由 */
                    textPaint.setTextSize(fs);
                    textPaint.setTextScaleX(baseScaleX);
                    textPaint.setColor(tcol);
                    int hjust = (just >> 8) & 0xFF;
                    int vjust = just & 0xFF;
                    String display = ((flags & 0x01) != 0)
                            ? repeat('*', text.length()) : text;
                    String[] lines = display.split("\r\n|\r|\n", -1);
                    Paint.FontMetrics fm = textPaint.getFontMetrics();
                    float lh = fm.descent - fm.ascent;
                    float blockH = lines.length * lh;
                    float y0 = y;
                    if (vjust == 1 || (lines.length == 1 && vjust == 0 && h > lh && h <= sizeM * scaleY * 1.5f)) {
                        y0 = y + (h - blockH) / 2f;   /* 單行緊框居中對齊 PNG 欄位 */
                    } else if (vjust == 2) {
                        y0 = y + h - blockH;          /* end */
                    }
                    int saveCount = canvas.save();
                    canvas.clipRect(x, y, x + w, y + h);
                    float ty = y0 - fm.ascent;
                    for (String line : lines) {
                        textPaint.setTextScaleX(baseScaleX);
                        float tw = textPaint.measureText(line);
                        if (tw > w && w > 4f) {
                            textPaint.setTextScaleX(baseScaleX * (w / tw));
                            tw = w;
                        }
                        float tx = x;
                        if (hjust == 1) tx = x + (w - tw) / 2f;    /* centre */
                        else if (hjust == 2) tx = x + w - tw;     /* end */
                        canvas.drawText(line, tx, ty, textPaint);
                        ty += lh;
                    }
                    textPaint.setTextScaleX(baseScaleX);
                    canvas.restoreToCount(saveCount);
                    /* EntryField 游標（首行定位 — 裁剪外畫，貫穿成框高） */
                    if (op == OP_ENTRY && cursor >= 0 && lines.length > 0) {
                        String first = lines[0];
                        int cp = Math.min(cursor, first.length());
                        float tw1 = textPaint.measureText(first);
                        float tx1 = x;
                        if (hjust == 1) tx1 = x + (w - tw1) / 2f;
                        else if (hjust == 2) tx1 = x + w - tw1;
                        float cx = tx1 + textPaint.measureText(first.substring(0, cp));
                        paint.setStyle(Paint.Style.STROKE);
                        paint.setColor(tcol);
                        paint.setStrokeWidth(2f);
                        canvas.drawLine(cx, y + 2, cx, y + h - 2, paint);
                    }
                    break;
                }

                case OP_BITMAP: {
                    if (!expect(buf, 24)) return; // v2.9.64：邊界守衛（審計 #6）— 6×i32（len 在內）
                    float x = buf.getInt() * scaleX;
                    float y = buf.getInt() * scaleY;
                    float w = buf.getInt() * scaleX;
                    float h = buf.getInt() * scaleY;
                    int transparency = buf.getInt(); // 0=不透明 .. 100=全透明
                    int len = buf.getInt();
                    byte[] bytes = new byte[Math.max(0, Math.min(len, buf.remaining()))];
                    buf.get(bytes);
                    String path = new String(bytes, java.nio.charset.StandardCharsets.UTF_8);
                    Bitmap bmp = decodeBitmap(path);
                    if (bmp != null) {
                        int alpha = Math.max(0, Math.min(255, Math.round((100 - transparency) * 255f / 100f)));
                        paint.setAlpha(alpha);
                        /* ISO 13522-5：Bitmap 按原生像素尺寸 (bmp.w × bmp.h) 於 (x, y) 繪製並裁剪到
                         * OriginalBoxSize (w × h)，絕不拉伸填滿 (w × h)（例如 83 台股票底圖
                         * 100a.png 原生為 316×346 而 Box 為 330×500，拉伸會令全部報價欄位走位）。 */
                        int saveBmp = canvas.save();
                        canvas.clipRect(x, y, x + w, y + h);
                        float bw = bmp.getWidth() * scaleX;
                        float bh = bmp.getHeight() * scaleY;
                        if ((flags & 0x01) != 0 && bw > 1f && bh > 1f) {
                            for (float ty = y; ty < y + h; ty += bh) {
                                for (float tx = x; tx < x + w; tx += bw) {
                                    canvas.drawBitmap(bmp, null, new RectF(tx, ty, tx + bw, ty + bh), paint);
                                }
                            }
                        } else {
                            canvas.drawBitmap(bmp, null, new RectF(x, y, x + bw, y + bh), paint);
                        }
                        canvas.restoreToCount(saveBmp);
                        paint.setAlpha(255);
                    } else {
                        /* 無法解碼 → 灰框佔位（輪播未齊／非圖檔） */
                        paint.setStyle(Paint.Style.STROKE);
                        paint.setColor(Color.GRAY);
                        paint.setStrokeWidth(1f);
                        canvas.drawRect(new RectF(x, y, x + w, y + h), paint);
                    }
                    break;
                }

                case OP_SLIDER: {
                    if (!expect(buf, 32)) return; // v2.9.64：邊界守衛（審計 #6）— 8×i32
                    float x = buf.getInt() * scaleX;
                    float y = buf.getInt() * scaleY;
                    float w = buf.getInt() * scaleX;
                    float h = buf.getInt() * scaleY;
                    int c = buf.getInt();
                    int orientation = buf.getInt();
                    int portion = buf.getInt();
                    buf.getInt(); // style
                    paint.setStyle(Paint.Style.FILL);
                    paint.setColor(0xFF303030);
                    canvas.drawRect(new RectF(x, y, x + w, y + h), paint);
                    paint.setColor(c);
                    if (orientation == 0) {
                        float fw = w * portion / 1000f;
                        canvas.drawRect(new RectF(x, y, x + fw, y + h), paint);
                    } else {
                        float fh = h * portion / 1000f;
                        canvas.drawRect(new RectF(x, y + h - fh, x + w, y + h), paint);
                    }
                    break;
                }

                case OP_BUTTON: {
                    if (!expect(buf, 36)) return; // v2.9.64：邊界守衛（審計 #6）— 9×i32（len 在內）
                    float x = buf.getInt() * scaleX;
                    float y = buf.getInt() * scaleY;
                    float w = buf.getInt() * scaleX;
                    float h = buf.getInt() * scaleY;
                    int bcol = buf.getInt();
                    int tcol = buf.getInt();
                    int highlighted = buf.getInt();
                    int sizeM = buf.getInt();
                    int len = buf.getInt();
                    byte[] bytes = new byte[Math.max(0, Math.min(len, buf.remaining()))];
                    buf.get(bytes);
                    String label = decodeText(bytes, bytes.length); /* v2.9.37：同 OP_TEXT Big5 偵測 */

                    paint.setStyle(Paint.Style.FILL);
                    paint.setColor(highlighted != 0 ? brighten(bcol) : bcol);
                    canvas.drawRect(new RectF(x, y, x + w, y + h), paint);
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setColor(tcol);
                    paint.setStrokeWidth(2f);
                    canvas.drawRect(new RectF(x, y, x + w, y + h), paint);

                    float fs = Math.max(8f, sizeM * scaleY);
                    textPaint.setTypeface(sceneTypeface(fontId));  /* v2.9.45：字體路由 */
                    textPaint.setTextSize(fs);
                    textPaint.setTextScaleX(textScaleX());   /* v2.9.44：變形拉伸 */
                    textPaint.setColor(tcol);
                    float tw = textPaint.measureText(label);
                    Paint.FontMetrics fm = textPaint.getFontMetrics();
                    float tx = x + (w - tw) / 2f;
                    float ty = y + (h - (fm.descent - fm.ascent)) / 2f - fm.ascent;
                    canvas.drawText(label, tx, ty, textPaint);
                    textPaint.setTextScaleX(1f);
                    break;
                }

                case OP_LIST: {   /* v2.9.38：ListGroup —— 項目格逐格鋪排
                                  * （引擎端已解參考物件之文字/色/字高；
                                  * 此處只做鋪排＋選取高亮＋焦點框＋裁剪）*/
                    if (!expect(buf, 32)) return; // v2.9.64：邊界守衛（審計 #6）— 8×i32；逐格 28B 由迴圈 remaining 把關
                    float x = buf.getInt() * scaleX;
                    float y = buf.getInt() * scaleY;
                    float w = buf.getInt() * scaleX;
                    float h = buf.getInt() * scaleY;
                    float cellH = Math.max(8f, buf.getInt() * scaleY);
                    buf.getInt(); // first（引擎已算）
                    buf.getInt(); // count（總項數）
                    int nCells = buf.getInt();
                    textPaint.setTypeface(sceneTypeface(fontId));  /* v2.9.45：字體路由（全格） */
                    int saveAll = canvas.save();
                    canvas.clipRect(x, y, x + w, y + h);
                    for (int ci = 0; ci < nCells && buf.remaining() >= 24; ci++) {
                        int state = buf.getInt();
                        int tcol = buf.getInt();
                        int bcol = buf.getInt();
                        int sizeM = buf.getInt();
                        int hjust = buf.getInt();
                        int len = buf.getInt();
                        int take = Math.max(0, Math.min(len, buf.remaining()));
                        byte[] bytes = new byte[take];
                        buf.get(bytes);
                        String text = decodeText(bytes, Math.min(take, 256));

                        float cy = y + ci * cellH;
                        RectF cell = new RectF(x, cy, x + w, cy + cellH);
                        /* 選取高亮條（狀態 bit0）—— bcol 透空時用半透明白 */
                        if ((state & 0x01) != 0) {
                            paint.setStyle(Paint.Style.FILL);
                            paint.setColor((bcol >>> 24) != 0 ? bcol : 0x88FFFFFF);
                            canvas.drawRect(cell, paint);
                        }
                        /* 焦點框（狀態 bit1）—— 細邊 */
                        if ((state & 0x02) != 0) {
                            paint.setStyle(Paint.Style.STROKE);
                            paint.setColor(0xFFFFFFFF);
                            paint.setStrokeWidth(2f);
                            canvas.drawRect(cell, paint);
                        }
                        float fs = Math.max(8f, sizeM * scaleY);
                        textPaint.setTextSize(fs);
                        textPaint.setTextScaleX(textScaleX());   /* v2.9.44：變形拉伸 */
                        textPaint.setColor(tcol);
                        Paint.FontMetrics fm2 = textPaint.getFontMetrics();
                        float tw = textPaint.measureText(text);
                        float tx = x + 6f * scaleX;
                        if (hjust == 1) tx = x + (w - tw) / 2f;
                        else if (hjust == 2) tx = x + w - tw - 6f * scaleX;
                        float ty = cy + (cellH - (fm2.descent - fm2.ascent)) / 2f - fm2.ascent;
                        canvas.drawText(text, tx, ty, textPaint);
                    }
                    canvas.restoreToCount(saveAll);
                    break;
                }

                case OP_DLA: {
                    if (!expect(buf, 12)) return; // v2.9.64：邊界守衛（審計 #6）— n(4)＋尾 c(4)+lw(4)
                    int n = buf.getInt();
                    /* v2.9.64（審計 #7）：預配容量以 buf.remaining()/每項 20B
                     * 做上界 —— 舊版 new ArrayList<>(Math.max(0,n))，n 巨大
                     * （損壞/惡意 ops）即下一行預配直接 OOM。實際項數由下面
                     * 迴圈 remaining()≥20 判準決定，預配只係初容量。 */
                    ArrayList<float[]> cmds = new ArrayList<>(
                            Math.max(0, Math.min(n, buf.remaining() / 20)));
                    for (int i = 0; i < n && buf.remaining() >= 20; i++) {
                        int cop = buf.getInt();
                        float x1 = buf.getInt() * scaleX;
                        float y1 = buf.getInt() * scaleY;
                        float x2 = buf.getInt() * scaleX;
                        float y2 = buf.getInt() * scaleY;
                        cmds.add(new float[]{cop, x1, y1, x2, y2});
                    }
                    if (buf.remaining() < 8) return; /* v2.9.64：尾 c+lw 守衛（審計 #6） */
                    int c = buf.getInt();
                    float lw = Math.max(1f, buf.getInt() * scaleY);
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setColor(c);
                    paint.setStrokeWidth(lw);
                    for (float[] m : cmds) {
                        int cop = (int) m[0];
                        if (cop == 1) {
                            canvas.drawLine(m[1], m[2], m[3], m[4], paint);
                        } else if (cop == 2) {
                            canvas.drawRect(new RectF(
                                    Math.min(m[1], m[3]), Math.min(m[2], m[4]),
                                    Math.max(m[1], m[3]), Math.max(m[2], m[4])), paint);
                        } else if (cop == 3) {
                            canvas.drawOval(new RectF(
                                    Math.min(m[1], m[3]), Math.min(m[2], m[4]),
                                    Math.max(m[1], m[3]), Math.max(m[2], m[4])), paint);
                        } else {
                            canvas.drawLine(m[1], m[2], m[3], m[4], paint);
                        }
                    }
                    break;
                }

                default:
                    /* 未知 op → 停止解譯避免錯位（引擎契約：同步失誤先會出現） */
                    return;
            }
        }
    }

    /* ---------- 點陣圖解碼（VFS → BitmapFactory → 快取） ---------- */

    private Bitmap decodeBitmap(String path) {
        Bitmap cached = bitmapCache.get(path);
        if (cached != null) return cached;
        CarouselVfsHost v = vfs;
        if (v == null) return null;
        byte[] data = v.readFile(path);
        if (data == null) return null;
        Bitmap bmp = BitmapFactory.decodeByteArray(data, 0, data.length);
        if (bmp == null) return null;
        /* v2.9.64（審計 #8）：put 順便觸發 LRU 驅逐（removeEldestEntry —
         * 超限回收最舊一張），唔再全清式 clear。 */
        bitmapCache.put(path, bmp);
        return bmp;
    }

    private static String normalizePath(String path) {
        if (path.startsWith("DSM://")) return path.substring(6);
        if (path.startsWith("ram:")) return path.substring(4);
        if (path.startsWith("/")) return path.substring(1);
        return path;
    }

    private static int brighten(int c) {
        int a = c >>> 24;
        int r = Math.min(255, (c >> 16) & 0xFF);
        int g = Math.min(255, (c >> 8) & 0xFF);
        int b = Math.min(255, c & 0xFF);
        return (a << 24) | (Math.min(255, r + 40) << 16)
                | (Math.min(255, g + 40) << 8) | Math.min(255, b + 40);
    }

    private static String repeat(char ch, int n) {
        if (n <= 0) return "";
        char[] a = new char[n];
        java.util.Arrays.fill(a, ch);
        return new String(a);
    }

    /* ---------- v2.9.37：廣播文字解碼（UTF-8 → Big5-HKSCS 自動偽測） ----------
     * HK MHEG 輪播（TVB 互動 app）之中文係 Big5/HKSCS 編碼；舊版一律
     * UTF-8 硬解 → 每個中文字元變 U+FFFD 亂碼（String 建構子對無效
     * 序列靜默替換、唔拋例外 —— 亂碼唔會被發現）。
     * 策略：①嚴格 UTF-8（REPORT 拋例外）；②失敗 → Big5-HKSCS。
     * 純 ASCII/UTF-8 內容喺①即中（零回歸）；Big5 內容必有高位元組
     * 無效 UTF-8 序列（Big5 尾位元組 0x40-0x7E/0xA1-0xFE 中 0xA1-0xBF
     * 與 UTF-8 連續位元組重疊僅少量碰撞，實務上整體解碼必敗 → 正確
     * 落 Big5）。③顯示截斷（8192B cap）切中多位元組字元：退 1-3B
     * 重試①（截尾 vs 真 Big5 可判 —— Big5 嘅無效位元組喺中段，退尾
     * 補唔返）；④兩者皆敗 → 寬鬆 UTF-8（終極回落，保持舊行為）。 */
    @Nullable
    private static final Charset BIG5_HKSCS = big5Hkscs();

    private static Charset big5Hkscs() {
        try {
            return Charset.forName("Big5-HKSCS");
        } catch (RuntimeException e) {
            try {
                return Charset.forName("Big5");
            } catch (RuntimeException e2) {
                return null;
            }
        }
    }

    private static String decodeText(byte[] b, int len) {
        int n = Math.min(len, b.length);
        if (n <= 0) return "";
        for (int back = 0; back <= 3 && n - back > 0; back++) {
            try {
                return java.nio.charset.StandardCharsets.UTF_8
                        .newDecoder()
                        .onMalformedInput(CodingErrorAction.REPORT)
                        .onUnmappableCharacter(CodingErrorAction.REPORT)
                        .decode(ByteBuffer.wrap(b, 0, n - back))
                        .toString();
            } catch (CharacterCodingException e) {
                /* 試下一檔（截尾重試/最終落 Big5） */
            }
        }
        Charset cs = BIG5_HKSCS;
        if (cs != null) {
            try {
                return cs.newDecoder()
                        .onMalformedInput(CodingErrorAction.REPLACE)
                        .onUnmappableCharacter(CodingErrorAction.REPLACE)
                        .decode(ByteBuffer.wrap(b, 0, n))
                        .toString();
            } catch (CharacterCodingException ignored) {
                /* REPLACE 模式理論上唔拋 —— 終極回落 */
            }
        }
        return new String(b, 0, n, java.nio.charset.StandardCharsets.UTF_8);
    }

    /* 與 cpp/mheg5/mheg5_render.h M5OP_* 同步 */
    private static final int OP_DESKTOP = 0x01;
    private static final int OP_RECT = 0x02;
    private static final int OP_LINE = 0x03;
    private static final int OP_TEXT = 0x04;
    private static final int OP_BITMAP = 0x05;
    private static final int OP_ENTRY = 0x06;
    private static final int OP_SLIDER = 0x07;
    private static final int OP_BUTTON = 0x08;
    private static final int OP_DLA = 0x09;
    private static final int OP_CLEAR = 0x0A;
    private static final int OP_LIST = 0x0B;   /* v2.9.38：ListGroup */
}
