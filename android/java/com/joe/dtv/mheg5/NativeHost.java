package com.joe.dtv.mheg5;

/**
 * NativeHost — MHEG-5 引擎 host 回呼介面（v2.9.11）
 * <p>
 * Clean-room ISO/IEC 13522-5 MHEG-5 宿主回呼介面（
 * clean-room C99 重實作），Kotlin → Java 轉譯（用戶指定 Java + C）。
 * 對應 iTK itkporting 移植層：引擎透過此介面存取虛擬檔案系統
 * （DSM:// ram:/ nvm:/）、NVM 永久儲存與日誌。
 * <p>
 * JNI 端（mheg5_jni.c）以 GetMethodID 按方法名反射呼叫 —— 方法簽名
 * 不可改（readFile(String)→byte[]、nvmRead(String)→byte[]、
 * nvmWrite(String,byte[])→int、onQuit()→void）；proguard 已全 keep。
 */
public interface NativeHost {

    /**
     * 讀取 VFS 檔案。路徑形式：
     * <ul>
     *   <li>{@code "DSM://a"} — DSM-CC 物件輪播（本 App：DsmccCarousel 檔案樹）</li>
     *   <li>{@code "ram:/xxx"} — 記憶體暫存</li>
     *   <li>{@code "nvm:/key"} — 永久儲存</li>
     *   <li>其他／無前綴 — 輪播相對路徑</li>
     * </ul>
     * 回傳 null = 檔案不存在。
     */
    byte[] readFile(String path);

    /** NVM 讀取（MHEG-NVM 模組 — SharedPreferences 實作）。回傳 null = 無記錄 */
    byte[] nvmRead(String key);

    /** NVM 寫入，回傳 0 成功 */
    int nvmWrite(String key, byte[] data);

    /** 應用程式結束通知（:Quit / :Launch / :Spawn 動作） */
    void onQuit();

    /**
     * 目錄枚舉（v2.9.13 — 引擎 boot 後無初始場景時，自動掃描場景檔用）。
     * 回傳條目名單（目錄名帶尾 {@code '/'}，排序穩定）；
     * null 或空陣列 = 無條目／不支援。
     */
    String[] listDir(String path);
}
