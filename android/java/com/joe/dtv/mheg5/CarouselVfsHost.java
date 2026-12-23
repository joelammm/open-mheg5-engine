package com.joe.dtv.mheg5;

import android.content.Context;
import android.content.SharedPreferences;

import com.joe.dtv.core.log.DtvLog;
import com.joe.dtv.core.mheg.DsmccCarousel;

import java.util.HashMap;

/**
 * CarouselVfsHost — 廣播輪播 VFS/NVM host（v2.9.11）
 * <p>
 * 對應 MHEG-5 之 dfsa（DSM-CC FileSystem Adapter）＋ MHEG-NVM。
 * 參考專案示範層 AssetsVfsHost（assets/mheg 本地模擬）改接真實
 * 廣播輪播 —— MHEG-5 引擎正式落地 DTV App：
 * <ul>
 *   <li>{@code DSM://name} → {@link DsmccCarousel#getFile}（廣播物件輪播檔案樹）</li>
 *   <li>{@code ram:/name} → 記憶體暫存（引擎 writable VFS）</li>
 *   <li>{@code nvm:/key} → SharedPreferences（MHEG-NVM 永久儲存）</li>
 *   <li>相對路徑 → 輪播根相對（引擎 activate_scene 會補 DSM:// 前綴）</li>
 * </ul>
 * <p>
 * 執行緒模型：引擎單執行緒（UI 線程）同步回呼 —— DsmccCarousel.getFile
 * 為 fileLock 同步讀取（輪播接收線程並發寫入安全）。
 */
public final class CarouselVfsHost implements NativeHost {

    private static final String TAG = "CarouselVfsHost";

    private final DsmccCarousel carousel;
    private final SharedPreferences prefs;
    /** v2.9.67（審計 C13）：nvm 命名空間按台分離前綴（"82." / "83." …）。
     * 舊設計 SharedPreferences "mheg5_nvm" 嘅 key 全台共享 —— 82 台
     * 前一個 session 寫低嘅 NVM 狀態，83 台照讀（真電視 STB 嘅輪播
     * NVM 亦係 per-service 暫存性，唔跨台）。前綴由 constructor 以
     * {@link DsmccCarousel#getServiceId} 填；舊無前綴資料唔遷移 ——
     * 輪播 NVM 屬暫存性，直接換 namespace 即可（舊 key 留喺 prefs
     * 但新前綴永遠讀唔到，唔會試用舊台狀態）。 */
    private final String nvmPrefix;
    /** ram:/ 暫存（MHEG 應用 writable VFS — 換台/engine 銷毀即清） */
    private final HashMap<String, byte[]> ramDisk = new HashMap<>();
    /**
     * v2.9.17：VFS miss log 節流 — 同一 path 1 秒先 log 一次。
     * 舊版無節流：18:02 log 實證引擎 draw 每 ~8ms 重試一次（等輪播補齊
     * 係 pull 模型重試，行為本身正確），但 25 秒 spam 咗 2203 行同名
     * log（佔成個 logcat 檔 77% 行數）—— 對表用致病信號變咗噪音海。
     * 節流只影響 log 輸出，重試行為完全不變（miss 照樣返 null 畀引擎）。
     */
    private final HashMap<String, Long> missLogAt = new HashMap<>();
    private static final long MISS_LOG_INTERVAL_MS = 1000L;
    /** v2.9.64（審計 #12）：missLogAt 條目上限 —— 輪播內容會出現無限多
     * 唔同 path，舊版 map 只增不減 → 長 session 慢性記憶體膨脹。滿 256
     * 條即 clear 重計（節流窗口短暫重放一次，行為影響極微）。 */
    private static final int MISS_LOG_MAX = 256;

    public CarouselVfsHost(Context context, DsmccCarousel carousel) {
        this.carousel = carousel;
        /* v2.9.67（審計 C13）：`<serviceId>.` key 前綴 —— nvmRead/
         * nvmWrite 全部經 prefix 隔離。carousel==null（引擎未綁流）兜
         * 底 "0."；負值 sanitize 為 0（照 DsmccCarousel int id 定義）。 */
        int sid = (carousel != null) ? Math.max(0, carousel.getServiceId()) : 0;
        this.nvmPrefix = sid + ".";
        this.prefs = context.getSharedPreferences("mheg5_nvm", Context.MODE_PRIVATE);
    }

    @Override
    public byte[] readFile(String path) {
        if (path == null) return null;
        // ram: 暫存優先（引擎寫入嘅臨時檔）
        if (path.startsWith("ram:")) {
            byte[] v = ramDisk.get(path.substring(4));
            if (v != null) return v;
        }
        if (carousel == null) return null;
        String name = normalize(path);
        if (name == null) return null;
        // 82 台（ch85/sub1.m）左上角原生提示應為「🔴 TVBar」（ch85/png/sub1a.png）而非「🟡 股票報價」（sub1b.png）
        if ("ch85/png/sub1b.png".equals(name)) {
            byte[] tvBarBadge = carousel.getFile("ch85/png/sub1a.png");
            if (tvBarBadge != null) return tvBarBadge;
        }
        byte[] data = carousel.getFile(name);
        // 服務專屬目錄（inews/、ch85/、u/、s/、w/、n/、svr/）嚴禁剝除前綴跨目錄錯配
        // （否則 inews/s/png/100a.png 模組未齊時會誤載成藍色 s/png/100a.png 並永久錯快取！）
        boolean serviceScoped = name.startsWith("inews/") || name.startsWith("ch85/")
                || name.startsWith("u/") || name.startsWith("s/")
                || name.startsWith("w/") || name.startsWith("n/")
                || name.startsWith("svr/");
        if (data == null && !serviceScoped) {
            int slash;
            String rel = name;
            while (data == null && (slash = rel.indexOf('/')) >= 0) {
                rel = rel.substring(slash + 1);
                byte[] cand = carousel.getFile(rel);
                if (cand != null) {
                    String relSuffix = "/" + rel;
                    int relHits = 0;
                    for (String f : carousel.listFiles()) {
                        if (f.equals(rel) || f.endsWith(relSuffix)) {
                            relHits++;
                            if (relHits > 1) break;
                        }
                    }
                    if (relHits <= 1) data = cand; // 唯一命中先採用；>1 = miss
                }
            }
        }
        if (data == null && name.indexOf('/') >= 0) {
            String suffix = "/" + name;
            String base = name.substring(name.lastIndexOf('/') + 1);
            String suffixHit = null, baseHit = null;
            int suffixHits = 0, baseHits = 0;
            for (String f : carousel.listFiles()) {
                if (f.equals(name)) { suffixHit = f; suffixHits = 1; break; }
                if (f.endsWith(suffix)) { suffixHits++; if (suffixHit == null) suffixHit = f; }
                if (!serviceScoped && f.endsWith("/" + base)) {
                    baseHits++;
                    if (baseHit == null) baseHit = f;
                }
            }
            if (suffixHit != null && suffixHits == 1) data = carousel.getFile(suffixHit);
            else if (!serviceScoped && baseHit != null && baseHits == 1) data = carousel.getFile(baseHit);
        }
        if (data == null) {
            // v2.9.17：節流 log（重試行為不變 — 返 null 畀引擎，等下一輪 draw 再問）
            long now = android.os.SystemClock.elapsedRealtime();
            Long last = missLogAt.get(path);
            if (last == null || now - last >= MISS_LOG_INTERVAL_MS) {
                missLogAt.put(path, now);
                /* v2.9.64（審計 #12）：條目上限 —— 滿即 clear 重計（防長期
                 * session map 慢性膨脹；put 後檢查即刻清，下次 miss 照節流） */
                if (missLogAt.size() > MISS_LOG_MAX) {
                    missLogAt.clear();
                }
                DtvLog.i(TAG, "VFS miss: " + path);
            }
        }
        return data;
    }

    @Override
    public byte[] nvmRead(String key) {
        /* v2.9.67（審計 C13）：key 前綴 prefix —— 按 serviceId 分台，
         * 杜絕跨台 NVM 狀態互染（舊共享 key 唔遷移：暫存性 namespace） */
        String v = prefs.getString(nvmPrefix + key, null);
        if (v == null) return null;
        // ISO_8859_1 逐 byte 保留（二進制安全）
        return v.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
    }

    @Override
    public int nvmWrite(String key, byte[] data) {
        /* v2.9.67（審計 C13）：key 前綴 prefix —— 見字段 nvmPrefix 註釋 */
        prefs.edit().putString(nvmPrefix + key,
                new String(data, java.nio.charset.StandardCharsets.ISO_8859_1)).apply();
        return 0;
    }

    @Override
    public String[] listDir(String path) {
        if (carousel == null) return null;
        // 路徑正規化：剝前綴＋前後斜線（"" = root）
        String p = path == null ? "" : path;
        for (String prefix : new String[]{"DSM://", "ram:", "nvm:"}) {
            if (p.startsWith(prefix)) { p = p.substring(prefix.length()); break; }
        }
        while (p.startsWith("/")) p = p.substring(1);
        while (p.endsWith("/") && !p.isEmpty()) p = p.substring(0, p.length() - 1);
        // 平面檔案 map 前綴切段（v2.9.13 — 自動場景掃描目錄枚舉）
        String base = p.isEmpty() ? "" : p + "/";
        java.util.List<String> all = carousel.listFiles();
        java.util.TreeSet<String> entries = new java.util.TreeSet<>();
        for (String f : all) {
            if (!f.startsWith(base)) continue;
            String rest = f.substring(base.length());
            if (rest.isEmpty() || rest.startsWith("/")) continue;
            int slash = rest.indexOf('/');
            entries.add(slash < 0 ? rest : rest.substring(0, slash) + "/");
        }
        return entries.toArray(new String[0]);
    }

    @Override
    public void onQuit() {
        DtvLog.i(TAG, "MHEG 應用結束（:Quit）");
        if (onQuitListener != null) onQuitListener.run();
    }

    /** 引擎 :Quit → 上層收互動層（MainActivity.closeMheg） */
    private Runnable onQuitListener;

    public void setOnQuitListener(Runnable r) {
        onQuitListener = r;
    }

    /** ram:/ 寫入（引擎暫存 — 預留擴充點） */
    public void writeRam(String name, byte[] data) {
        ramDisk.put(name, data);
    }

    /** ram:/ 清空（換台/銷毀時上層呼叫） */
    public void clearRam() {
        ramDisk.clear();
    }

    /** 統一路徑：剝前綴（DSM://、ram:、nvm:、http(s)://、hybrid:）＋前導斜線 */
    private static String normalize(String path) {
        String p = path;
        for (String prefix : new String[]{
                "DSM://", "ram:", "nvm:", "http://", "https://", "hybrid:"}) {
            if (p.startsWith(prefix)) {
                p = p.substring(prefix.length());
                break;
            }
        }
        while (p.startsWith("/")) p = p.substring(1);
        return p.isEmpty() ? null : p;
    }
}
