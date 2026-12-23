package com.joe.dtv.core.mheg;

import com.joe.dtv.core.dvb.Section;
import com.joe.dtv.core.dvb.SectionAssembler;
import com.joe.dtv.core.dvb.TsTap;
import com.joe.dtv.core.log.DtvLog;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;

/**
 * DSM-CC Object Carousel 接收器（v2.9.9 — MHEG-5 互動服務數據層）。
 *
 * ISO/IEC 13818-6 user-to-network download 協議 + DVB object carousel（BIOP）：
 *   DSI（table 0x3B, messageId 0x1001）→ ServiceGateway IOR（root 模組位置）
 *   DII（table 0x3B, messageId 0x1002）→ 模組清單（id/size/version）+ blockSize
 *   DDB（table 0x3C, messageId 0x1003）→ 模組數據塊（blockNumber 索引）
 * 模組齊 → 解析 BIOP 訊息（File / Directory / ServiceGateway / Stream）
 * → 虛擬檔案系統（路徑 → bytes）→ MHEG-5 引擎讀取 bootstrap（~a）。
 *
 * ⚠ v2.9.7 根因修正（2026-09-20 00:30 真機 log 位元級實證 — v2.9.6 探測失敗 65/65）：
 *   舊版三個常數層錯誤令成個輪播一個 section 都解析唔到：
 *   ① messageId 用咗 0x4001-0x4003（真實 DSM-CC download 係 0x1001-0x1003 —
 *     log dump 實證 `11 03 10 03` = protocolDisc 0x11 + dsmccType 0x03 + 0x1003 DDB）；
 *   ② DII 當 tid 0x3C、DDB 當 0x3D（真實：DDB=0x3C 帶 messageId、DSI/DII 同用
 *     0x3B 靠 messageId 分流 — 0x3D 係 DDC 從不出現 → 舊版 DDB 計數恒 0）；
 *   ③ 探測假設 dsmccType 直接喺候選偏移（真實格式有 protocolDisc 0x11 打頭 —
 *     探測 65/65 失敗嘅直接原因）。
 *   另修：TAG_BIOP 0x49 → 0x49534F00（CORBA 4-byte profile tag — 舊值令 IOR
 *   gateway 同目錄綁定永遠對唔上）；BIOP 訊息表頭 off-by-one（messageSize@+3 /
 *   objectKeyLen@+7，舊版 +4/+8）。
 * ⚠ v2.9.9 根因修正（2026-09-20 13:20 真機 log 模組 dump 位元級實證 —
 *   v2.9.8 輪播已完成但 9 模組全判「非 BIOP」入瀏覽模式）：
 *   ① BIOP 訊息帶 "BIOP" ASCII magic（42 49 4F 50）打頭 — 舊版冇跳 → 0x42 當
 *     biopVersion 即 break（全部模組誤判「非 BIOP」嘅直接原因）；
 *   ② objectKeyLength 係 1 byte（實證 04）— 舊版 u16 讀到 0x0430 ✗；
 *   ③ kind 係三字母＋NUL（模組 0 實證 "srg\0"）— 舊版只識長名 "ServiceGateway"；
 *   ④ 模組 1-8 全部 zlib 壓縮（首 2B 78 9C）— 先解壓先係 BIOP 訊息；
 *   ⑤ gateway 哨兵 −1（舊版 `<=0` — 模組 0 做 srg 根時恒被拒，本流 root＝模組 0）；
 *   ⑥ 訊息幀＝magic(4)+01 00 00 00+messageSize(32)+keyLen(8)（機械逐 byte
 *     對表）；尾段 infoLen(16)+ctxCount(8)（後備變體 8/16）→ bodyLen(32) body
 *     （模組 0：32 頭＋962 body＝994，分毫不差）。綁定（bindings）結構未有
 *     dump → 32 候選評分制（次序×pbo×blockNumber×count寬×info＋已知模組命中）。
 *
 * 實證 DDB section 佈局（4 個 dump 互相驗證、messageLength 數學自洽）：
 *   [0]3C [1..2]BF FD(syntax=1,len=4093) [3..4]tableIdExt=moduleId
 *   [5]version/cni [6]sectionNumber(=blockNumber 鏡像) [7]lastSectionNumber
 *   [8]11(protocolDisc) [9]03(dsmccType) [10..11]1003(msgId) [12..15]downloadId
 *   [16..17]FF 00(常數標記) [18..19]messageLength(=4072=body 全長)
 *   [20..21]moduleId(鏡像) [22]moduleVersion [23]FF(reserved)
 *   [24..25]blockNumber [26..4091]blockData(4066) [4092..4095]CRC32
 *   （messageLength 4072 = moduleId2+ver1+res1+block2+data4066 — 完全吻合；
 *    section version 5-bit = moduleVersion & 0x1F — 4 個 dump 全部符合）
 *   DII 實證佈局（v2.9.8 — 09:26 log 兩個 CRC✓ 363B dump）：12-byte message 頭
 *   （protocolDisc+dsmccType+msgId+transactionId+FF+adaptLen+msgLen）後
 *   downloadId(4)=1、blockSize(2)=4066、window(1) ack(1) tCDownloadWindow(4)
 *   tCDownloadScenario(4) compatLen(2)=0 nModules(2)=9、modules@[body+18]
 *
 * ⚠ v2.9.17 根因修正（2026-09-20 18:01 真機 log — v2.9.16「VFS miss: png/sub1a.png
 *   ×2203」／「6124 檔案可達全部係 ch85/png/png/…×8 爛路徑」）：
 *   檔案樹攤平層：resolveDirectory 遞迴每層攞「該模組第一個 Directory 物件」
 *   嘅綁定表，綁定 objectKey 完全被無視 —— 本流模組 1 有 56 物件（png/ch85/
 *   s/inews/n/u/w/svr 多個 Directory 各有獨立 objectKey）→ 每層都行「模組 1
 *   第一個 Directory」→ 路徑兜圈串爛（png→png→png…到 depth 8）→ 場景
 *   sub1.m Bitmap 引用嘅 png/sub1a.png 喺 files 永遠 miss（引擎 draw 每輪
 *   重試 = 25 秒 2203 行 spam；一級路徑 a/sub1.m 正常 — 所以 boot 到場景
 *   但 Bitmap 空白）。修正：遞迴帶 objectKey 直達綁定指住嘅目錄物件 ＋
 *   visited（moduleId+objectKey）環防護。主機端對照測試（ecj＋fixture 照
 *   18:02 log 實證結構）：舊版重現全部病徵（miss＋png×8 兜圈 27 條爛路徑）、
 *   新版 8 條全真實路徑含 png/sub1a.png ✓。
 *
 * ⚠ v2.9.10 根因修正（2026-09-20 13:53 真機 log — v2.9.9「目錄綁定 32 候選全滅」）：
 *   綁定（binding）層：真機 profile tag=0x49534F06（"ISO\x06"）、ObjectLocation
 *   藏喺 profile data 內嘅 "ISOP"(0x49534F50) 子組件（後跟 "ISO@" ConnBinder），
 *   binding 尾仲有 tailInfoLen(16)+info（fil 8B/dir 0B）。舊 32 候選假設
 *   profile tag=TAG_BIOP 且 ObjectLocation 直排 profile body 頭 — 兩層錯位
 *   → moduleId 恒 −1 → 全滅 → bindings=null → 檔案樹恒空 → 紅鍵 toast 載入中。
 *   新增 tryBindingsEmpirical（dump 位元級逆向 6/6 binding 精確消費對齊）。

 * ⚠ v2.9.8 根因修正（2026-09-20 09:26 真機 log — v2.9.7「DII 全候選解析失敗」）：
 *   DII body 結構漏咗 tCDownloadWindow(4)+tCDownloadScenario(4) 共 8 bytes —
 *   舊版 compatLen@off+8、nModules@off+10 → 讀到 tCS 中段嘅零 → nModules<1，
 *   兩個結構候選全滅 → 模組清單永遠空白 → DDB 全部丟棄 → mhegReady 恒 false。
 *   另加：0x1006 控制訊息識別；DII 模組表 log；模組完成首 32B dump；
 *   非 BIOP 模組 → 數據輪播模式（模組直接映射檔案）；DII 實例輪替防震。
 *
 * 熱路徑考量：onTsPacket 喺 USB reader 線程 — 只做 PID 比對 + payload 交
 * SectionAssembler；BIOP 模組解析（一次性、模組齊先觸發）排去單線程 executor。
 */
public final class DsmccCarousel implements TsTap {

    private static final String TAG = "DsmccCarousel";

    // ------- DSM-CC table / message IDs（ISO 13818-6 §9.2；2026-09-20 真機 log 實證） -------
    /** DSI / DII 同用 table 0x3B — 靠 messageId 分流（舊版 DII=0x3C 係錯） */
    private static final int TID_DSI = 0x3B;
    private static final int TID_DII = 0x3B;
    /** DDB 用 table 0x3C（log 實證：0x3C section 內 messageId=0x1003；0x3D=DDC 不用） */
    private static final int TID_DDB = 0x3C;
    private static final int TID_DDC = 0x3D;
    /** v2.9.7：真實 download messageId（舊版 0x4001-0x4003 全錯 → 探測 65/65 失敗） */
    private static final int MSG_DSI = 0x1001;
    private static final int MSG_DII = 0x1002;
    private static final int MSG_DDB = 0x1003;
    /** v2.9.8：0x3B 上實測嘅控制訊息（115B、FF 填充、每個 DII 伴一個）— 識別後唔再當探測失敗 */
    private static final int MSG_CTL = 0x1006;
    private static final int DSMCC_TYPE_UN_DOWNLOAD = 0x03;
    /** v2.9.7：DSM-CC message 頭有 protocolDiscriminator=0x11 打頭（舊版探測漏咗） */
    private static final int PROTOCOL_DISCRIMINATOR = 0x11;
    /** v2.9.7：BIOP tagged profile tag 係 CORBA IOR 4-byte 值 "ISO\0"（舊版 0x49 錯） */
    private static final int TAG_BIOP = 0x49534F00;
    private static final int TAG_LITE_OPTIONS = 0x49534F01;

    /** DTVKit DSMCC cacheMgr 策略：未完成模組 30 秒無新 DDB 區塊即超時重置 */
    private static final long MODULE_STALL_TIMEOUT_MS = 30_000L;

    /** 模組下載狀態（換 carousel / 版本變 / 超時 → 重置） */
    private static final class Module {
        final int id;
        final int size;
        final int version;
        final byte[] data;
        final boolean[] gotBlocks;
        int gotCount;
        long lastBlockAtMs = System.currentTimeMillis();
        final int blockCount;
        /** v2.9.8：DII moduleInfo 原始 bytes（診斷 dump + 數據輪播檔名推斷用） */
        final byte[] info;

        Module(int id, int size, int version, int blockCount, byte[] info) {
            this.id = id;
            this.size = size;
            this.version = version;
            this.data = new byte[size];
            this.gotBlocks = new boolean[blockCount];
            this.blockCount = blockCount;
            this.info = info;
        }

        boolean complete() {
            return gotCount >= blockCount;
        }
    }

    /** BIOP 訊息（一個物件：檔案 / 目錄 / 閘道 / 流） */
    static final class BiopObject {
        /** 模組內 objectKey（同 module id 一齊係物件地址） */
        final byte[] objectKey;
        /** "File" / "Directory" / "ServiceGateway" / "Stream" / "Movie"… */
        final String kind;
        /** File：內容 bytes；其他：null */
        final byte[] fileContent;
        /** Directory/ServiceGateway：名字綁定 */
        final List<Binding> bindings;

        BiopObject(byte[] objectKey, String kind, byte[] fileContent, List<Binding> bindings) {
            this.objectKey = objectKey;
            this.kind = kind;
            this.fileContent = fileContent;
            this.bindings = bindings;
        }
    }

    /** 目錄綁定：名字 → 目標物件（module id + object key） */
    static final class Binding {
        final String name;
        final String kind; // "dir" / "file" / "str" / "lnk"…
        final int carouselId;
        final int moduleId;
        final byte[] objectKey;

        Binding(String name, String kind, int carouselId, int moduleId, byte[] objectKey) {
            this.name = name;
            this.kind = kind;
            this.carouselId = carouselId;
            this.moduleId = moduleId;
            this.objectKey = objectKey;
        }
    }

    // ---------------- 狀態 ----------------

    private final int pid;
    private final int serviceId;
    private final SectionAssembler assembler;
    private volatile boolean closed = false;

    /** downloadId（carousel id）→ 目前活躍緊嗰個（單輪播假設 — HK 服務如此） */
    private long downloadId = -1;
    private int blockSize = 0;
    /** v2.9.8：ConcurrentHashMap — USB 線程寫（DII/DDB）、UI 線程讀（進度）並存 */
    private final Map<Integer, Module> modules = new java.util.concurrent.ConcurrentHashMap<>();
    /** moduleId → 已解析 BIOP 物件（v2.9.8 CHM — USB clear／executor put 並存） */
    private final Map<Integer, List<BiopObject>> parsedObjects =
            new java.util.concurrent.ConcurrentHashMap<>();

    private volatile int gatewayModuleId = -1;
    private volatile long gatewayCarouselId = -1;
    private volatile boolean notifiedReady = false;
    private boolean loggedDsi = false;
    private boolean loggedDii = false;

    // ---------------- 診斷統計（v2.9.6 起 — 真機迭代配套） ----------------
    /** 封包計數（1024 封包做一次時鐘檢查） */
    private long statPackets = 0;
    /** PUSI 封包計數 */
    private long statPusi = 0;
    /** section 總數 */
    private int statSections = 0;
    /** v2.9.7：DSI/DII/DDB 按 messageId 計（tid 已無法區分 DSI/DII） */
    private int statDsi = 0, statDii = 0, statDdb = 0;
    /** v2.9.8：0x1006 控制訊息計數（同探測失敗分離 — 診斷噪音清理） */
    private int statCtl = 0;
    /** DSM-CC TID 但 message 頭探測失敗（佈局對不上） */
    private int statProbeFail = 0;
    /** 非 DSM-CC TID → 次數 */
    private final HashMap<Integer, Integer> statOtherTids = new HashMap<>();
    /** v2.9.7：CRC32 驗證統計（syntax=1 section 尾 4 bytes） */
    private int statCrcOk = 0, statCrcBad = 0;
    /**
     * v2.9.7：適應式無 CRC 模式 — 若連續 16 個 syntax=1 section CRC 全壞，
     * 判定該流唔寫 CRC（器材唔合規但存在）→ 尾 4 bytes 當數據。期間壞 CRC
     * 個別 section 照收（log 一次）— 寧可tail 多 4 byte 唔好成個唔收。
     */
    private boolean noCrcMode = false;
    private boolean loggedNoCrc = false;
    private long lastStatsMs = 0;
    /** 每個 tid 首個 section dump（0x3B/0x3C 分開 — DSI/DII 迭代用） */
    private final HashMap<Integer, Boolean> dumpedFirstTid = new HashMap<>();
    private final HashMap<Integer, Boolean> dumpedProbeFail = new HashMap<>();
    private final HashMap<Integer, Boolean> dumpedTid = new HashMap<>();
    /** DDB 喺 DII 之前到達提示（一次） */
    private boolean warnedDdbBeforeDii = false;
    /** 一次性診斷 key 集 */
    private final java.util.HashSet<String> diagLogged = new java.util.HashSet<>();

    /** 虛擬檔案系統：絕對路徑（"~a"、"root/s00.mhe"…）→ 內容 bytes。
     *  v2.9.8：跨線程（USB clear／executor put／UI 讀）— 全部經 fileLock。 */
    private final Map<String, byte[]> files = new TreeMap<>();
    private final Object fileLock = new Object();
    /** v2.9.8：數據輪播 fallback 狀態（非 BIOP 模組直接映射檔案） */
    private int parsedModuleCount = 0, rawFiles = 0;
    /** v2.9.8：最後 DII transactionId（實例輪替觀測 — A/B 輪播循環診斷） */
    private long lastDiiTransaction = -1;
    /** 目標模組未下載時的 pending 綁定（診斷）
     *  v2.9.64（審計 #5）：跨線程競態 —— put/clear 全部只准喺 fileLock 內
     *  （add：resolveDirectory〔parse executor，經 maybeResolveTree 持鎖〕；
     *  clear：applyDii 〔USB 線程〕同步見 applyDii 內註）。 */
    private final List<String> pendingDirs = new ArrayList<>();
    /** v2.9.17：上次攤平檔案數（增量觀測 — 計數變先 log） */
    private int lastTreeCount = 0;

    /** 單線程解析 executor（BIOP 模組解析唔阻塞 USB 線程） */
    private final java.util.concurrent.ExecutorService parseExecutor =
            java.util.concurrent.Executors.newSingleThreadExecutor(
                    r -> new Thread(r, "DsmccParse"));

    /** 輪播完成回調（executor 線程 → 呼叫方負責切線程） */
    public interface Listener {
        /** root 檔案樹就緒（可查 getFile / listFiles） */
        void onCarouselReady(DsmccCarousel carousel);

        /** 進度/診斷（可選實現） */
        default void onCarouselProgress(String stage) {
        }
    }

    @androidx.annotation.Nullable
    private volatile Listener listener = null;

    private final SectionAssembler.Sink sink = new SectionAssembler.Sink() {
        @Override
        public void onSection(Section section) {
            try {
                handleSection(section);
            } catch (Throwable t) {
                DtvLog.w(TAG, "section 處理異常 table=0x" + Integer.toHexString(section.tableId)
                        + ": " + t.getMessage());
            }
        }
    };

    public DsmccCarousel(int pid, int serviceId) {
        this.pid = pid;
        this.serviceId = serviceId;
        this.assembler = new SectionAssembler(pid, sink);
    }

    public void setListener(Listener l) {
        listener = l;
    }

    public int getPid() {
        return pid;
    }

    public int getServiceId() {
        return serviceId;
    }

    // ---------------- TsTap（USB reader 線程 — 熱路徑） ----------------

    @Override
    public boolean wantsPid(int pid) {
        return pid == this.pid;
    }

    @Override
    public void onTsPacket(byte[] packet, int offset, int pid) {
        if (closed || pid != this.pid) return;
        // 加擾輪播極罕見（FTA 互動服務）— 直接唔理
        if ((packet[offset + 3] & 0xC0) != 0) return;
        int afc = (packet[offset + 3] >> 4) & 0x03;
        if (afc == 0 || afc == 2) return; // 冇 payload
        int payloadOff = 4;
        if (afc == 3) {
            int afLen = packet[offset + 4] & 0xFF;
            payloadOff = 5 + afLen;
            if (payloadOff >= 188) return;
        }
        boolean pusi = (packet[offset + 1] & 0x40) != 0;
        statPackets++;
        if (pusi) statPusi++;
        if ((statPackets & 0x3FF) == 0) maybeLogStats();
        assembler.feedPacket(packet, offset + payloadOff, 188 - payloadOff, pusi);
    }

    public void close() {
        closed = true;
        listener = null;
        parseExecutor.shutdownNow();
    }

    // ---------------- Section → CRC → message 路由 ----------------

    /**
     * v2.9.7 主路由：CRC（syntax=1）→ 搵 message 起點（protocolDisc 0x11 探測）
     * → messageId 分流（DSI 0x1001 / DII 0x1002 / DDB 0x1003）。
     * 舊版：tid 直接當 DSI/DII/DDB + msgId 0x4xxx — 真機 log 65/65 探測失敗。
     */
    private void handleSection(Section s) {
        if (closed) return;
        byte[] d = s.data;
        if (d.length < 8) return;
        statSections++;
        int tid = s.tableId;
        if (tid != TID_DSI && tid != TID_DDB && tid != TID_DDC) {
            // 非 DSM-CC table（多數係錯位垃圾 — 統計 + 首 dump）
            Integer n = statOtherTids.get(tid);
            int cnt = (n == null ? 1 : n + 1);
            statOtherTids.put(tid, cnt);
            Boolean seen = dumpedTid.get(tid);
            if (seen == null && cnt >= 3) {
                dumpedTid.put(tid, Boolean.TRUE);
                DtvLog.w(TAG, String.format(
                        "PID %04X 有非 DSM-CC table：tid=0x%02X 已 %d 次：%s",
                        pid, tid, cnt, hex(d, 0, 32)));
            }
            maybeLogStats();
            return;
        }

        boolean syntax = (d[1] & 0x80) != 0;
        int total = 3 + (((d[1] & 0x0F) << 8) | (d[2] & 0xFF));
        if (total > d.length) total = d.length;
        if (total < 8) return;

        // v2.9.7：CRC32 驗證（syntax=1 → 尾 4 bytes 係 MPEG-2 CRC）
        int end = total;
        if (syntax) {
            if (total >= 8 && crc32Ok(d, total)) {
                statCrcOk++;
                end = total - 4;
            } else {
                statCrcBad++;
                if (noCrcMode) {
                    end = total; // 器材唔寫 CRC — 尾 4 bytes 當數據
                } else if (statCrcBad >= 16 && statCrcOk == 0) {
                    // 16 個 syntax=1 section CRC 全壞（一個都冇成功過）→ 判定無 CRC 流
                    noCrcMode = true;
                    if (!loggedNoCrc) {
                        loggedNoCrc = true;
                        DtvLog.w(TAG, String.format(
                                "PID %04X：syntax=1 但 CRC 32 連續 %d 個全壞 — 判定為無 CRC 流，尾部當數據",
                                pid, statCrcBad));
                    }
                    end = total;
                } else {
                    // 個別壞 CRC（丟包）— 呢個 section 唔可信，掉咗佢等下個週期
                    if (statCrcBad <= 3 || statCrcBad % 50 == 0) {
                        DtvLog.w(TAG, String.format(
                                "section CRC 壞（tid=0x%02X — 丟包）丟棄（第 %d 個）：%s",
                                tid, statCrcBad, hex(d, 0, 16)));
                    }
                    maybeLogStats();
                    return;
                }
            }
        }
        if (end < 12) return;

        // 每個 tid 首個 section dump（0x3B DSI/DII、0x3C DDB 分開 — 迭代診斷）
        Boolean f = dumpedFirstTid.get(tid);
        if (f == null) {
            dumpedFirstTid.put(tid, Boolean.TRUE);
            DtvLog.i(TAG, String.format(
                    "首個 tid=0x%02X section（len=%d）：%s",
                    tid, d.length, hex(d, 0, 48)));
        }

        // v2.9.7：搵 DSM-CC message 起點（protocolDisc 0x11 + dsmccType 0x03 + msgId）
        int mStart = findMessageStart(d, end);

        if (tid == TID_DDB) {
            // 0x3C：DDB（帶 messageId — log 實證；或 TR 101 202 短格式無 message 頭）
            if (mStart >= 0 && u16(d, mStart + 2) != MSG_DDB) {
                // 0x3C 上罕見其他 message — 記探測失敗（dump 一次）
                probeFail(d, tid, mStart);
            } else {
                statDdb++;
                handleDdb(d, mStart, end);
            }
        } else if (mStart >= 0) {
            int msgId = u16(d, mStart + 2);
            if (msgId == MSG_DSI) {
                statDsi++;
                handleDsi(d, mStart, end);
            } else if (msgId == MSG_DII) {
                statDii++;
                handleDii(d, mStart, end);
            } else if (msgId == MSG_DDB) {
                // 極罕見：DDB 走 0x3B（部分器材）— 照入 DDB 流程
                statDdb++;
                handleDdb(d, mStart, end);
            } else if (msgId == MSG_CTL) {
                // v2.9.8：0x1006 控制訊息（09:26 log 實證 — 每個 DII 伴一個；
                // 舊版當探測失敗令統計誤導）— 識別、計數、dump 一次、忽略
                statCtl++;
                diagOnce("ctl-1006-" + (int) u32(d, mStart + 4), String.format(
                        "輪播控制訊息 0x1006（trans=%08X body=%dB — 非 DSI/DII/DDB，忽略）：%s",
                        (int) u32(d, mStart + 4), end - (mStart + 12), hex(d, mStart, 48)));
            } else {
                probeFail(d, tid, mStart);
            }
        } else {
            probeFail(d, tid, -1);
        }
        maybeLogStats();
    }

    /** v2.9.7：探測失敗統計 + 每 tid 一次 dump（下次迭代直接對位元） */
    private void probeFail(byte[] d, int tid, int mStart) {
        statProbeFail++;
        Boolean seen = dumpedProbeFail.get(tid);
        if (seen == null) {
            dumpedProbeFail.put(tid, Boolean.TRUE);
            DtvLog.w(TAG, String.format(
                    "DSM-CC section 探測失敗（tid=0x%02X mStart=%d）：%s",
                    tid, mStart, hex(d, 0, 48)));
        }
    }

    /**
     * v2.9.7：搵 DSM-CC message 起點。
     * 標準 message 頭：protocolDiscriminator(0x11) + dsmccType(0x03) + messageId(16)。
     * 候選 section 內偏移：8（syntax=1 長格式 — 真機 log 實證）、3（syntax=0 短）、
     * 5（短+ext 變體）、9（對齊容忍）。另試無 protocolDisc 嘅變體（dsmccType 直接打頭）。
     *
     * @return protocolDisc 位置（無 protocolDisc 流 → 返 dsmccType 前一格，統一座標）；-1 = 搵唔到
     */
    private int findMessageStart(byte[] d, int end) {
        int[] candidates = {8, 3, 5, 9};
        for (int c : candidates) {
            if (c + 11 > end) continue;
            if ((d[c] & 0xFF) == PROTOCOL_DISCRIMINATOR
                    && (d[c + 1] & 0xFF) == DSMCC_TYPE_UN_DOWNLOAD
                    && isValidMessageId(u16(d, c + 2))) {
                return c;
            }
        }
        // 無 protocolDiscriminator 嘅變體（少數器材）— dsmccType 直接打頭
        for (int c : candidates) {
            if (c + 10 > end) continue;
            if ((d[c] & 0xFF) == DSMCC_TYPE_UN_DOWNLOAD
                    && isValidMessageId(u16(d, c + 1))) {
                return c - 1;
            }
        }
        return -1;
    }

    /** 合法 download message id（探測驗證用） */
    private static boolean isValidMessageId(int id) {
        return id == MSG_DSI || id == MSG_DII || id == MSG_DDB || id == MSG_CTL;
    }

    // ---------------- CRC32（MPEG-2 PSI：poly 0x04C11DB7, init 0xFFFFFFFF, MSB-first） ----------------

    private static final int[] CRC_TABLE = buildCrcTable();

    private static int[] buildCrcTable() {
        int[] t = new int[256];
        for (int i = 0; i < 256; i++) {
            int crc = i << 24;
            for (int j = 0; j < 8; j++) {
                crc = (crc & 0x80000000) != 0 ? (crc << 1) ^ 0x04C11DB7 : (crc << 1);
            }
            t[i] = crc;
        }
        return t;
    }

    /** 驗證 section 前 total-4 bytes 嘅 CRC（大端存喺尾 4 bytes） */
    private static boolean crc32Ok(byte[] d, int total) {
        if (total < 8) return false;
        int crc = 0xFFFFFFFF;
        for (int i = 0; i < total - 4; i++) {
            crc = (crc << 8) ^ CRC_TABLE[((crc >>> 24) ^ (d[i] & 0xFF)) & 0xFF];
        }
        int stored = ((d[total - 4] & 0xFF) << 24) | ((d[total - 3] & 0xFF) << 16)
                | ((d[total - 2] & 0xFF) << 8) | (d[total - 1] & 0xFF);
        return crc == stored;
    }

    // ---------------- 診斷輔助 ----------------

    /** hex dump（診斷用） */
    private static String hex(byte[] d, int off, int maxLen) {
        StringBuilder sb = new StringBuilder(Math.min(maxLen, Math.max(1, d.length)) * 3);
        int n = Math.min(maxLen, d.length - off);
        for (int i = 0; i < n; i++) {
            sb.append(String.format("%02X ", d[off + i] & 0xFF));
        }
        return sb.toString().trim();
    }

    /** 一次性診斷（同一 key 只 log 一次 — 防重複轟炸） */
    private void diagOnce(String key, String msg) {
        if (diagLogged.add(key)) {
            DtvLog.w(TAG, msg);
        }
    }

    /** 每 5 秒 section 統計（活動可見 + 模組進度 — 真機迭代主診斷） */
    private void maybeLogStats() {
        long now = System.currentTimeMillis();
        if (now - lastStatsMs < 5000) return;
        lastStatsMs = now;
        StringBuilder other = new StringBuilder();
        for (Map.Entry<Integer, Integer> e : statOtherTids.entrySet()) {
            if (other.length() > 0) other.append(", ");
            other.append(String.format("tid0x%02X×%d", e.getKey(), e.getValue()));
        }
        int doneMods = 0, totalBlocks = 0, gotBlocks = 0;
        for (Module m : modules.values()) {
            totalBlocks += m.blockCount;
            gotBlocks += m.gotCount;
            if (m.complete()) doneMods++;
        }
        String crcPart = (statCrcOk + statCrcBad) > 0
                ? String.format(" CRC✓%d/✗%d%s", statCrcOk, statCrcBad, noCrcMode ? "(無CRC流)" : "")
                : "";
        DtvLog.i(TAG, String.format(
                "輪播統計 pid=%d：封包=%d PUSI=%d section=%d（DSI=%d DII=%d DDB=%d 控制=%d 探測失敗=%d%s%s）downloadId=%s；模組 %d/%d 齊（塊 %d/%d）",
                pid, statPackets, statPusi, statSections, statDsi, statDii, statDdb, statCtl,
                statProbeFail, other.length() > 0 ? "；其他[" + other + "]" : "",
                crcPart,
                downloadId >= 0 ? String.valueOf((int) downloadId) : "?",
                doneMods, modules.size(), gotBlocks, totalBlocks));
    }

    // ---------------- DSI / DII（table 0x3B，messageId 分流） ----------------

    /**
     * v2.9.7：DSI/DII message body 偏移候選（結構驗證鎖定）。
     * 真機 log 實證 DDB 佈局：[id32 4][FF 00 標記][messageLength 2][body] → body=mStart+12。
     * DSI/DII 同流大概率同款；另備 ISO 標準（adaptationLength+messageLength）同裸格式。
     * 鎖定後（dsiDiiEnvelope ≥ 0）沿用唔再探。
     */
    private static final int ENV_UNRESOLVED = -1;
    /** 真機 log 實證：FF 00 標記 + 16-bit messageLength（body = mStart+12） */
    private static final int ENV_FF00 = 0;
    /** ISO 13818-6 標準：adaptationLength(1)@mStart+9 + messageLength(2) → body=mStart+12+adapt */
    private static final int ENV_ISO = 1;
    /** 裸格式：id32 後直入 body（body = mStart+8） */
    private static final int ENV_BARE = 2;
    private int dsiDiiEnvelope = ENV_UNRESOLVED;

    /** DII body 結構：0=ISO（blockSize 打頭）；1=舊版模型（downloadId 打頭） */
    private int diiStyle = 0;
    private boolean loggedDiiStyle = false;

    /** body 候選偏移（去重、升序、bounds 驗證後回） */
    private int[] bodyCandidates(byte[] d, int mStart, int end) {
        int adapt = d.length > mStart + 9 ? (d[mStart + 9] & 0xFF) : 0;
        if (adapt > 64) adapt = -1; // 異常大 — 唔採用 ISO 候選
        int[] c = {
                mStart + 12,                    // FF00 標記格式（真機實證）
                adapt >= 0 ? mStart + 12 + adapt : -1, // ISO 標準
                mStart + 11,                    // 變體：1-byte 長度頭
                mStart + 8,                     // 裸格式
        };
        // 去重 + bounds
        int n = 0;
        for (int i = 0; i < c.length; i++) {
            if (c[i] < 0 || c[i] + 8 > end) continue;
            boolean dup = false;
            for (int j = 0; j < n; j++) {
                if (c[j] == c[i]) { dup = true; break; }
            }
            if (!dup) c[n++] = c[i];
        }
        int[] out = new int[n];
        System.arraycopy(c, 0, out, 0, n);
        return out;
    }

    /** DSI：ServiceGateway IOR → root 模組（幾乎所有輪播：moduleId 細值） */
    private void handleDsi(byte[] d, int mStart, int end) {
        if (!loggedDsi) {
            loggedDsi = true;
            DtvLog.i(TAG, String.format("DSI 到達（sid=%04X transaction=%08X）— ServiceGateway 解析中",
                    serviceId, (int) u32(d, mStart + 4)));
        }
        int[] bodyOffs = bodyCandidates(d, mStart, end);
        for (int bi = 0; bi < bodyOffs.length; bi++) {
            int off = bodyOffs[bi];
            if (parseDsiIor(d, off, end, bi)) {
                if (dsiDiiEnvelope == ENV_UNRESOLVED) {
                    dsiDiiEnvelope = envelopeOf(bi, d, mStart);
                    DtvLog.i(TAG, "DSI body 鎖定：" + envelopeName(dsiDiiEnvelope) + "（off=" + off + "）");
                }
                break;
            }
        }
        // 互為保險：DSI IOR 解析唔到 → 試當 DII（防 messageId 對調嘅器材）
        if (gatewayModuleId < 0) {
            tryHandleDii(d, mStart, end, true);
        }
        // v2.9.6：DDB 模組可能早已下載解析（到達順序唔保證）—— gateway 遲到
        // 一樣要建樹
        maybeResolveTree(-1);
    }

    /** IOR 解析：typeIdLen(4)+typeId、profileCount(4)、profile{tag(4)+len(4)+body} */
    private boolean parseDsiIor(byte[] d, int off, int end, int candIdx) {
        try {
            if (off + 8 > end) return false;
            int typeIdLen = (int) u32(d, off);
            if (typeIdLen < 0 || typeIdLen > 1024 || off + 4 + typeIdLen + 4 > end) return false;
            int p = off + 4 + typeIdLen;
            int profileCount = (int) u32(d, p);
            p += 4;
            if (profileCount < 1 || profileCount > 16) return false;
            boolean found = false;
            for (int i = 0; i < profileCount && p + 8 <= end; i++) {
                int tag = (int) u32(d, p);
                int len = (int) u32(d, p + 4);
                p += 8;
                if (len <= 0 || len > 4096 || p + len > end) return false;
                if (tag == TAG_BIOP && len >= 7) {
                    // BIOP profile body（ObjectLocation lite component）：
                    //   byteOrder(1) + carouselId(4) + moduleId(2) + objectKey…
                    long carouselId = u32(d, p + 1);
                    int moduleId = u16(d, p + 5);
                    // v2.9.64（審計 #3）：`> 0` → `>= 0` —— gateway 哨兵 −1 語義
                    // 統一（v2.9.9 自癒路徑已容許模組 0 做 srg 根，DSI IOR 路徑
                    // 漏同步 —— 本流 root＝模組 0，DSI 明示時舊版反而唔認）。
                    if (moduleId >= 0) {
                        gatewayCarouselId = carouselId;
                        gatewayModuleId = moduleId;
                        found = true;
                        DtvLog.i(TAG, String.format(
                                "ServiceGateway：carousel=%d module=%d — root 目錄下載目標",
                                (int) carouselId, moduleId));
                    }
                }
                p += len;
            }
            return found;
        } catch (Throwable t) {
            return false;
        }
    }

    /** DII：模組清單 + blockSize → 起模組骨架（版本變 → 全部重置） */
    private void handleDii(byte[] d, int mStart, int end) {
        tryHandleDii(d, mStart, end, false);
    }

    /**
     * DII 解析（多候選結構驗證 — 隨機位元組通過概率極低）。
     * 結構 A（ISO 13818-6）：body = blockSize(2) + windowSize(1) + controlProtocol(1)
     *   + compatLen(2)+bytes + nModules(2) + modules…（downloadId 喺 message 頭 id32）
     * 結構 B（舊版模型）：body = downloadId(4) + blockSize(2) + windowSize(1) +
     *   controlProtocol(1) + compatLen(2) + …
     * 模組條目：modId(2) + modSize(4) + modVersion(1) + modInfoLen(1) + info
     */
    private void tryHandleDii(byte[] d, int mStart, int end, boolean fromDsi) {
        int[] bodyOffs = bodyCandidates(d, mStart, end);
        // 鎖定咗就先試鎖定嘅組合
        if (dsiDiiEnvelope != ENV_UNRESOLVED) {
            int locked = -1;
            if (dsiDiiEnvelope == ENV_FF00) locked = mStart + 12;
            else if (dsiDiiEnvelope == ENV_ISO) locked = mStart + 12 + Math.min(d[mStart + 9] & 0xFF, 64);
            else if (dsiDiiEnvelope == ENV_BARE) locked = mStart + 8;
            if (locked >= 0 && locked + 8 <= end) {
                int[] one = {locked};
                if (tryDiiStructures(d, mStart, one, end, fromDsi)) return;
            }
        }
        tryDiiStructures(d, mStart, bodyOffs, end, fromDsi);
    }

    private boolean tryDiiStructures(byte[] d, int mStart, int[] bodyOffs, int end, boolean fromDsi) {
        for (int bi = 0; bi < bodyOffs.length; bi++) {
            int off = bodyOffs[bi];
            // v2.9.8：style 0 = 實證結構（tCW/tCS 8 bytes 齊）優先；1/2 = 其他器材後備
            for (int style = 0; style <= 2; style++) {
                if (dsiDiiEnvelope != ENV_UNRESOLVED && diiStyle != style && !fromDsi) continue;
                DiiResult r = parseDiiAt(d, mStart, off, end, style);
                if (r != null) {
                    applyDii(r, off, bi, style, fromDsi);
                    return true;
                }
            }
        }
        if (!fromDsi) {
            diagOnce("dii-all-fail", String.format(
                    "DII 全候選解析失敗（mStart=%d end=%d）：%s",
                    mStart, end, hex(d, 0, 48)));
        }
        return false;
    }

    /** DII 解析結果 */
    private static final class DiiResult {
        long downloadId;
        int blockSize;
        /** v2.9.8：message 頭 transactionId（實例輪替觀測） */
        long transactionId;
        final List<Module> mods = new ArrayList<>();
    }

    /**
     * 喺指定 body 偏移按結構解析 DII；結構/邊界唔合 → null。
     * v2.9.8 三結構候選（09:26 真機 log 位元級實證排序）：
     *   style 0（實證 — 本流）：downloadId(4) blockSize(2) window(1) ack(1)
     *     tCDownloadWindow(4) tCDownloadScenario(4) compatLen(2) … nModules(2) modules…
     *     （v2.9.7 兩個結構候選都漏咗 tCW+tCS 8 bytes → nModules 讀到 0 → 全滅）
     *   style 1（緊湊後備）：downloadId(4) blockSize(2) window(1) ack(1) compatLen(2)…
     *   style 2（blockSize 打頭後備）：downloadId 用 message 頭 transactionId 槽
     */
    @androidx.annotation.Nullable
    private DiiResult parseDiiAt(byte[] d, int mStart, int off, int end, int style) {
        try {
            DiiResult r = new DiiResult();
            r.transactionId = u32(d, mStart + 4);
            int p;
            if (style == 0) {
                // v2.9.8 實證結構：CRC✓ dump（363B DII）逐欄位對得上 —
                // downloadId=1、blockSize=4066、compatLen=0、nModules=9
                if (off + 18 > end) return null;
                r.downloadId = u32(d, off);
                r.blockSize = u16(d, off + 4);
                int compatLen = u16(d, off + 16);
                if (compatLen < 0 || compatLen > 1024) return null;
                p = off + 18 + compatLen;
            } else if (style == 1) {
                if (off + 10 > end) return null;
                r.downloadId = u32(d, off);
                r.blockSize = u16(d, off + 4);
                int compatLen = u16(d, off + 8);
                if (compatLen < 0 || compatLen > 1024) return null;
                p = off + 10 + compatLen;
            } else {
                if (off + 6 > end) return null;
                r.blockSize = u16(d, off);
                int compatLen = u16(d, off + 4);
                if (compatLen < 0 || compatLen > 1024) return null;
                p = off + 6 + compatLen;
                r.downloadId = r.transactionId;
            }
            if (r.blockSize <= 0 || r.blockSize > 32768) return null;
            if (p + 2 > end) return null;
            int nModules = u16(d, p);
            p += 2;
            if (nModules < 1 || nModules > 512) return null;
            // v2.9.64（審計 #1）：DII 模組表累計預算 —— 舊版只有單模組 16MB
            // 上限，512×16MB=8GB 理論預配（惡意/損壞 DII 喺解析階段就會起
            // 8GB 骨架 ByteArray）。ΣmodSize 累計 > 64MB → 整單退 null；
            // 單模組/條目上限照舊保留。
            long modBudget = 0;
            for (int i = 0; i < nModules && p + 8 <= end; i++) {
                int modId = u16(d, p);
                int modSize = (int) u32(d, p + 2);
                int modVersion = d[p + 6] & 0xFF;
                int infoLen = d[p + 7] & 0xFF;
                if (p + 8 + infoLen > end) return null;
                byte[] info = new byte[infoLen];
                System.arraycopy(d, p + 8, info, 0, infoLen);
                p += 8 + infoLen;
                if (modSize <= 0 || modSize > 16 * 1024 * 1024) return null;
                modBudget += modSize;
                if (modBudget > 64L * 1024 * 1024) return null; // v2.9.64：累計預算（審計 #1）
                int blocks = (modSize + r.blockSize - 1) / r.blockSize;
                r.mods.add(new Module(modId, modSize, modVersion, blocks, info));
            }
            if (r.mods.size() < nModules / 2 || r.mods.isEmpty()) return null;
            return r;
        } catch (Throwable t) {
            return null;
        }
    }

    private void applyDii(DiiResult r, int off, int candIdx, int style, boolean fromDsi) {
        boolean same = r.downloadId == downloadId && r.blockSize == blockSize && !modules.isEmpty();
        if (!same) {
            modules.clear();
            parsedObjects.clear();
            synchronized (fileLock) {
                files.clear();
                // v2.9.64（審計 #5）：pendingDirs 競態統一 —— clear 呢度喺
                // USB 線程（DII 到達）、add 喺 parse executor 線程（攤平
                // pendingDirs.add 經 maybeResolveTree fileLock），兩邊全部
                // 收入 fileLock 互斥。
                pendingDirs.clear();
            }
            // v2.9.64（審計 #2）：noCrcMode 黏性錯鎖重置 —— CRC 佳否判定屬
            // 「流」層級觀察；downloadId 變更（轉台/廣播端重啟實例）後舊
            // 判定唔應帶過：noCrcMode 鎖死期間新流真丟包，尾 4B（CRC 欄）
            // 會被當數據收落模組尾。重設統計重返探測 —— 16 個連續壞 CRC 先
            // 再鎖（低頻重探語義不變）；loggedNoCrc 一併重置（每次錯鎖才
            // log 一次）。
            statCrcOk = 0;
            statCrcBad = 0;
            noCrcMode = false;
            loggedNoCrc = false;
            rawFiles = 0;
            parsedModuleCount = 0;
            gatewayModuleId = -1;
            gatewayCarouselId = -1;
            lastTreeCount = 0;
            notifiedReady = false;
            downloadId = r.downloadId;
            blockSize = r.blockSize > 0 ? r.blockSize : 4066;
        }
        if (!loggedDii || !same) {
            loggedDii = true;
            StringBuilder table = new StringBuilder();
            int shown = Math.min(r.mods.size(), 12);
            for (int i = 0; i < shown; i++) {
                Module m = r.mods.get(i);
                table.append(String.format("[%d]%dB/v%d/i%d %s",
                        m.id, m.size, m.version, m.info == null ? 0 : m.info.length,
                        m.info == null || m.info.length == 0 ? "" : hex(m.info, 0, 12)));
                if (i < shown - 1) table.append(" | ");
            }
            DtvLog.i(TAG, String.format(
                    "DII 到達 ✓（downloadId=%d blockSize=%d 模組=%d 個 trans=%08X%s）：%s",
                    (int) r.downloadId, r.blockSize, r.mods.size(), (int) r.transactionId,
                    fromDsi ? "（由 DSI 路徑救返）" : "", table));
        } else {
            // v2.9.8：實例輪替觀測（A/B 輪播循環 — 每個 trans 只 log 一次）
            diagOnce("dii-trans-" + r.transactionId, String.format(
                    "DII 實例 trans=%08X（downloadId/模組表不變 — 照用）",
                    (int) r.transactionId));
        }
        if (dsiDiiEnvelope == ENV_UNRESOLVED) {
            dsiDiiEnvelope = envelopeOf(candIdx, null, 0);
            DtvLog.i(TAG, "DII body 鎖定：" + envelopeName(dsiDiiEnvelope)
                    + " + 結構" + diiStyleName(style) + "（off=" + off + "）");
        } else if (!loggedDiiStyle) {
            loggedDiiStyle = true;
        }
        diiStyle = style;
        lastDiiTransaction = r.transactionId;
        long nowMs = System.currentTimeMillis();
        for (Module nm : r.mods) {
            Module existing = modules.get(nm.id);
            if (existing == null || existing.size != nm.size || existing.gotCount == 0) {
                modules.put(nm.id, nm);
            } else if (!existing.complete() && (nowMs - existing.lastBlockAtMs) > MODULE_STALL_TIMEOUT_MS) {
                modules.put(nm.id, nm);
                diagOnce("dii-timeout-" + nm.id + "-" + nm.version, String.format(
                        "DSM-CC 模組 %d 下載超時（>%ds 無新區塊，已收 %d/%d）— 自動重置重抓",
                        nm.id, MODULE_STALL_TIMEOUT_MS / 1000L, existing.gotCount, existing.blockCount));
            } else if (existing.complete() && existing.version != nm.version) {
                // v2.9.34：已完成模組版本變 → 廣播端數據更新（直播輪播模組
                // 週期性重播新版本 —— 股票報價/恒指資料檔 165KB/217KB 即此
                // 機制）。舊版（v2.9.8 防震）一律保留舊模組 → 更新永遠收唔到
                // → 引擎讀嘅係開台一刻嘅凍結快照（「股票報價仍然失效」
                // 第二根因）。替換成新 Module（gotCount=0）→ handleDdb
                // 照常收塊 → 完成後 parseModule 覆寫 parsedObjects →
                // maybeResolveTree 重建檔案樹 → getFile 回新數據。
                // 進度中模組（未完成）版本變仍照舊保留（防震語義不變）。
                modules.put(nm.id, nm);
                diagOnce("dii-upd-" + nm.id + "-" + nm.version, String.format(
                        "DII 模組 %d 版本 %d→%d（已完成 — 廣播數據更新，重新下載）",
                        nm.id, existing.version, nm.version));
            } else if (existing.version != nm.version) {
                // v2.9.8 防震：尺寸同、有下載進度、得版本欄唔同（A/B 實例輪替常見）—
                // 唔 reset（舊版會成個 module 掉咗令下載永遠齊唔到）
                diagOnce("dii-keep-" + nm.id, String.format(
                        "DII 模組 %d 版本 %d→%d（尺寸同、有進度 — 保留已收塊）",
                        nm.id, existing.version, nm.version));
            }
        }
    }

    /** v2.9.8：DII 結構名（log 用） */
    private static String diiStyleName(int style) {
        switch (style) {
            case 0: return "0（實證：downloadId+blockSize+window+ack+tCW+tCS）";
            case 1: return "1（緊湊：無 tCW/tCS）";
            default: return "2（blockSize 打頭）";
        }
    }

    private int envelopeOf(int candIdx, byte[] d, int mStart) {
        switch (candIdx) {
            case 0: return ENV_FF00;
            case 1: return ENV_ISO;
            case 2: return ENV_FF00; // 1-byte 長度頭變體 — 歸 FF00 類
            default: return ENV_BARE;
        }
    }

    private static String envelopeName(int env) {
        switch (env) {
            case ENV_FF00: return "FF00 標記格式（真機 log 實證）";
            case ENV_ISO: return "ISO 13818-6 adaptationLength 格式";
            case ENV_BARE: return "裸格式（id32 後直入 body）";
            default: return "未知";
        }
    }

    // ---------------- DDB（table 0x3C — 真機 log 實證格式優先） ----------------

    /**
     * v2.9.7：DDB 消息格式 —— 六候選 + 16-bit blockNumber + DII 模組表驗證鎖定。
     *
     * 候選① FULL_RES（真機 log 實證 — 本流）：message 頭（protocolDisc+type+msgId+
     * downloadId+adaptLen+msgLen）+ body{moduleId(2) moduleVersion(1) reserved(1)
     * blockNumber(2) data}。驗證：4 個 dump 嘅 tableIdExt↔moduleId、secNum↔blockNumber
     * 鏡像 + messageLength 數學完全自洽（4072=2+1+1+2+4066）。
     * 其餘候選係標準/變體後備（結構驗證把關 — 隨機命中概率極低）。
     */
    private static final int DDB_LAYOUT_UNLOCKED = 0;
    /** message 頭 + body{modId,ver,res(1),block} — 真機 log 實證（優先） */
    private static final int DDB_LAYOUT_FULL_RES = 1;
    /** message 頭 + body{modId,ver,block}（無 reserved） */
    private static final int DDB_LAYOUT_FULL = 2;
    /** TR 101 202 短格式（無 message 頭）：section 頭直入 modId */
    private static final int DDB_LAYOUT_PURE_SHORT = 3;
    private static final int DDB_LAYOUT_PURE_SHORT_RES = 4;
    /** 舊版候選（message 頭後 modId@off+7 — 保留後備） */
    private static final int DDB_LAYOUT_SHORT = 5;
    private static final int DDB_LAYOUT_SHORT_NR = 6;
    /** 鎖定咗嘅 DDB 佈局（0 = 未鎖定 — 首個可驗證 DDB 決定） */
    private int ddbLayout = DDB_LAYOUT_UNLOCKED;
    /** DDB 全格式對唔上次數（診斷） */
    private int statDdbNoLayout = 0;

    /** DDB：一個模組數據塊 → 填入；模組齊 → 排隊解析 BIOP */
    private void handleDdb(byte[] d, int mStart, int end) {
        if (modules.isEmpty()) {
            // 輪播週期內 DDB 通常跟喺 DII 後；DII 未到 = 等下一個週期
            if (!warnedDdbBeforeDii) {
                warnedDdbBeforeDii = true;
                DtvLog.i(TAG, "DDB 到達但 DII 未到（模組清單未知）— 等下一個輪播週期再收");
            }
            return;
        }

        int modId;
        int modVersion;
        int blockNumber;
        int dataOff;
        if (ddbLayout != DDB_LAYOUT_UNLOCKED) {
            int[] p = parseDdbByLayout(d, mStart, end, ddbLayout);
            if (p == null) return;
            modId = p[0];
            modVersion = p[1];
            blockNumber = p[2];
            dataOff = p[3];
        } else {
            // 未鎖定：候選逐個驗證（moduleId+blockNumber 對 DII 模組表）— 首個通過者鎖定
            // v2.9.7：驗證寬鬆咗 version（唔比對 — 部分器材 DDB/DII version 欄位唔同步；
            // log 實證 section version=moduleVersion&0x1F，兩個欄位可以唔同編碼）
            int[] layouts = {DDB_LAYOUT_FULL_RES, DDB_LAYOUT_FULL,
                    DDB_LAYOUT_PURE_SHORT_RES, DDB_LAYOUT_PURE_SHORT,
                    DDB_LAYOUT_SHORT_NR, DDB_LAYOUT_SHORT};
            int[] best = null;
            int bestLayout = DDB_LAYOUT_UNLOCKED;
            for (int layout : layouts) {
                int[] p = parseDdbByLayout(d, mStart, end, layout);
                if (p == null) continue;
                Module m = modules.get(p[0]);
                if (m == null) continue;
                if (p[2] >= m.blockCount) continue;
                best = p;
                bestLayout = layout;
                break;
            }
            if (best == null) {
                statDdbNoLayout++;
                if (statDdbNoLayout <= 2 || statDdbNoLayout % 50 == 0) {
                    DtvLog.w(TAG, String.format(
                            "DDB 六候選全對唔上（第 %d 個）：%s",
                            statDdbNoLayout, hex(d, 0, 40)));
                }
                return;
            }
            ddbLayout = bestLayout;
            DtvLog.i(TAG, "DDB 佈局鎖定：" + ddbLayoutName(bestLayout)
                    + "（moduleId=" + best[0] + " version=" + best[1]
                    + " 塊0數據：" + hex(d, best[3], 8) + "）");
            modId = best[0];
            modVersion = best[1];
            blockNumber = best[2];
            dataOff = best[3];
        }

        int dataLen = end - dataOff;
        if (dataLen <= 0) return;

        Module m = modules.get(modId);
        if (m == null || m.complete()) return;
        if (blockNumber >= m.blockCount) return;
        // v2.9.7：version 唔比對（DII 為準）— 唔同步只 log 一次
        if (m.version != modVersion) {
            diagOnce("ddb-ver-" + modId, String.format(
                    "DDB moduleVersion=%d 與 DII=%d 唔同（照收 — DII 為結構權威）",
                    modVersion, m.version));
        }

        int dstOff = blockNumber * blockSize;
        if (dstOff >= m.size) return;
        // v2.9.7：寬鬆塊驗證 — copyLen=min(數據, blockSize, 剩餘)。嚴格「短過
        // blockSize 就掉」喺 DII blockSize 同實際 section 數據有出入時會全滅
        //（三輪迭代教訓：唔好假設格式完美）。CRC＋PUSI 重對齊已經守住完整性。
        int expected = Math.min(blockSize, m.size - dstOff);
        if (dataLen < expected) {
            diagOnce("ddb-short-" + modId, String.format(
                    "DDB 塊 %d 數據 %d 短過預期 %d（照收 — 尾部零填充/等重播）",
                    blockNumber, dataLen, expected));
        }
        int copyLen = Math.min(Math.min(dataLen, blockSize), m.size - dstOff);
        if (copyLen <= 0) return;
        System.arraycopy(d, dataOff, m.data, dstOff, copyLen);
        if (!m.gotBlocks[blockNumber]) {
            m.gotBlocks[blockNumber] = true;
            m.gotCount++;
            m.lastBlockAtMs = System.currentTimeMillis();
            if (m.complete()) {
                DtvLog.i(TAG, "模組完成：id=" + modId + " size=" + m.size
                        + " 首32B：" + hex(m.data, 0, 32)
                        + "（共 " + modules.size() + " 個模組）");
                final Module done = m;
                final int mid = modId;
                parseExecutor.execute(() -> parseModule(mid, done));
            }
        }
    }

    /**
     * 按格式解析 DDB 頭（blockNumber 一律 16-bit）。
     * mStart = protocolDisc 位置（-1 = 無 message 頭短格式）。
     *
     * @return {moduleId, moduleVersion, blockNumber, dataOff}；null = 邊界唔合
     */
    private int[] parseDdbByLayout(byte[] d, int mStart, int end, int layout) {
        switch (layout) {
            case DDB_LAYOUT_FULL_RES: {
                // 真機 log 實證：off=dsmccType(mStart+1)；adaptLen@d[off+8]
                // body=off+11+adapt：modId(2) ver(1) res(1) block(u16 +4) data(+6)
                if (mStart < 0) return null;
                int off = mStart + 1;
                int adapt = d.length > off + 8 ? (d[off + 8] & 0xFF) : 0;
                if (adapt > 64) return null;
                int body = off + 11 + adapt;
                if (body + 6 > end) return null;
                return new int[]{u16(d, body), d[body + 2] & 0xFF, u16(d, body + 4), body + 6};
            }
            case DDB_LAYOUT_FULL: {
                // message 頭 + body{modId(2) ver(1) block(u16 +3) data(+5)}
                if (mStart < 0) return null;
                int off = mStart + 1;
                int adapt = d.length > off + 8 ? (d[off + 8] & 0xFF) : 0;
                if (adapt > 64) return null;
                int body = off + 11 + adapt;
                if (body + 5 > end) return null;
                return new int[]{u16(d, body), d[body + 2] & 0xFF, u16(d, body + 3), body + 5};
            }
            case DDB_LAYOUT_PURE_SHORT_RES: {
                // TR 101 202 短格式（無 message 頭）：modId@3 ver@5 res@6 block@7 data@9
                if (mStart >= 0) return null;
                if (9 > end) return null;
                return new int[]{u16(d, 3), d[5] & 0xFF, u16(d, 7), 9};
            }
            case DDB_LAYOUT_PURE_SHORT: {
                // 無 reserved 變體：modId@3 ver@5 block@6 data@8
                if (mStart >= 0) return null;
                if (8 > end) return null;
                return new int[]{u16(d, 3), d[5] & 0xFF, u16(d, 6), 8};
            }
            case DDB_LAYOUT_SHORT_NR: {
                // 舊候選：modId(off+7..8) ver(off+9) block(u16 off+10..11) data(off+12)
                if (mStart < 0) return null;
                int off = mStart + 1;
                if (off + 12 > end) return null;
                return new int[]{u16(d, off + 7), d[off + 9] & 0xFF, u16(d, off + 10), off + 12};
            }
            case DDB_LAYOUT_SHORT: {
                // 舊候選（含 reserved）：modId(off+7..8) ver(off+9) res(off+10) block(u16 +11..12) data(+13)
                if (mStart < 0) return null;
                int off = mStart + 1;
                if (off + 13 > end) return null;
                return new int[]{u16(d, off + 7), d[off + 9] & 0xFF, u16(d, off + 11), off + 13};
            }
            default:
                return null;
        }
    }

    private static String ddbLayoutName(int layout) {
        switch (layout) {
            case DDB_LAYOUT_FULL_RES: return "message 頭＋reserved（真機 log 實證）";
            case DDB_LAYOUT_FULL: return "message 頭（無 reserved）";
            case DDB_LAYOUT_PURE_SHORT_RES: return "TR 101 202 短格式（含 reserved）";
            case DDB_LAYOUT_PURE_SHORT: return "TR 101 202 短格式（無 reserved）";
            case DDB_LAYOUT_SHORT: return "舊候選 SHORT";
            case DDB_LAYOUT_SHORT_NR: return "舊候選 SHORT_NR";
            default: return "未知";
        }
    }

    // ---------------- BIOP 模組解析（executor 線程） ----------------

    /**
     * v2.9.9 BIOP 訊息格式（13:20 真機 log 模組 0 dump 位元級實證 — 994B）：
     *   [0..3]  "BIOP" ASCII magic（42 49 4F 50）← v2.9.8 冇跳呢 4 byte：0x42 當
     *           biopVersion 即 break → 9 個模組全部誤判「非 BIOP」
     *   [4..7] 01 00 00 00（biopVersion/byteOrder/messageType/flags）
     *   [8..11] messageSize(32)＝982（由 keyLen byte 起計：12+982=994 ✓）
     *   [12] objectKeyLength 1 byte（實證 04 — v2.9.8 u16 讀到 0x0430 ✗）
     *   [13..16] objectKey"0000" → kindLen(32) → kind"srg\0" → infoLen(16)
     *   → ctxCount(8) → bodyLen(32) → body（模組 0：32+962=994 分毫不差）
     * kind 實證 "srg\0"（三字母＋NUL — TR 101 202 BIOP 慣例）→ normalizeKind
     * 映射長名（v2.9.8 只識長名 → 永遠 match 唔到）。
     * v2.9.9 另修：① 模組層 zlib 壓縮（模組 1-8 全部 78 9C）先解壓；
     *   ② gateway 哨兵 −1（`< 0`＝未知 — 模組 0 可做 srg 根）；
     *   ③ File body 兼容 contentLen(32) 前綴／直出兩種（數學自洽分辨）。
     */
    private void parseModule(int moduleId, Module m) {
        if (closed) return;
        parsedModuleCount++;
        try {
            byte[] d = m.data;
            // v2.9.64（審計 #4）：zlib 頭白名單改 RFC 1950 標準校驗 —— 舊版
            // 只認 CMF=0x78＋FLG∈{01,5E,9C,DA} 四款，非預設 FLEVEL 嘅 %31
            // 合法變體會被誤拒。標準：CM=8（deflate）＋FDICT=0（預設字典
            // 本接收端冇 — Inflater 無 dict 必敗，唔接受）＋FLG 檢查位
            // (CMF<<8|FLG)%31==0。32MB 解壓上限不變（inflateZlib 內）。
            if (d.length > 64) {
                int cmf = d[0] & 0xFF;
                int flg = d[1] & 0xFF;
                if ((cmf & 0x0F) == 0x08 && (flg & 0x20) == 0
                        && ((cmf << 8) | flg) % 31 == 0) {
                    byte[] out = inflateZlib(d);
                    if (out != null && out.length >= 8) {
                        DtvLog.i(TAG, String.format(
                                "模組 %d zlib 壓縮（%d → %d bytes）解壓首64B：%s",
                                moduleId, d.length, out.length, hex(out, 0, 64)));
                        d = out;
                    } else {
                        diagOnce("inflate-" + moduleId, "模組 " + moduleId
                                + " zlib 解壓失敗（當原始數據處理）");
                    }
                }
            }
            List<BiopObject> objects = new ArrayList<>();
            int pos = 0;
            while (pos + 12 <= d.length) {
                int msgStart = pos;
                // v2.9.9：跳過 "BIOP" ASCII magic（可有可無 — 兩款都食）
                if (d[pos] == 0x42 && d[pos + 1] == 0x49
                        && d[pos + 2] == 0x4F && d[pos + 3] == 0x50) {
                    pos += 4;
                    if (pos + 12 > d.length) break;
                    msgStart = pos;
                }
                if (d[pos] != 0x01 || d[pos + 1] != 0x00) break; // biopVersion 1.0＋大端
                // v2.9.9 機械實證：[6]messageType [7]flags → messageSize(32)@[+4..+7]
                //（982 由 keyLen byte 起計：msgStart+8+msgSize=994=模組大小 ✓）
                long msgSize = u32(d, pos + 4);
                int keyLen = d[pos + 8] & 0xFF; // 機械實證 1-byte@[+8]
                int msgEnd = (int) Math.min(d.length, pos + 8L + msgSize);
                pos += 9; // 4 單字節 + size(4) + keyLen(1)
                if (keyLen > 4096 || pos + keyLen + 4 > msgEnd) break;
                byte[] objectKey = new byte[keyLen];
                System.arraycopy(d, pos, objectKey, 0, keyLen);
                pos += keyLen;
                int kindLen = (int) u32(d, pos);
                pos += 4;
                if (kindLen <= 0 || kindLen > 64 || pos + kindLen > msgEnd) break;
                String kindRaw = new String(d, pos, kindLen,
                        java.nio.charset.StandardCharsets.US_ASCII).replace("\0", "");
                String kind = normalizeKind(kindRaw);
                pos += kindLen;
                // v2.9.9 尾段兩變體（srg 全零欄位分辨唔到 — body 位置相同）：
                //   A（主）：infoLen(16)+ctxCount(8)   B：infoLen(8)+ctxCount(16)
                int bodyOff = parseTailBodyOffset(d, pos, msgEnd, true);
                if (bodyOff < 0) {
                    bodyOff = parseTailBodyOffset(d, pos, msgEnd, false);
                    if (bodyOff >= 0) {
                        diagOnce("tailvar-B-" + moduleId, "模組 " + moduleId
                                + " 訊息尾段用變體 B（infoLen 8-bit/ctx 16-bit）");
                    }
                }
                if (bodyOff < 0) break;
                long bodyLen = u32(d, bodyOff);
                pos = bodyOff + 4;
                int bodyEnd = (int) Math.min(msgEnd, pos + bodyLen);
                if (bodyLen < 0 || bodyEnd < pos) break;

                BiopObject obj;
                if ("File".equals(kind)) {
                    obj = new BiopObject(objectKey, kind,
                            extractFileContent(d, pos, bodyEnd), null);
                } else if ("Directory".equals(kind) || "ServiceGateway".equals(kind)) {
                    obj = new BiopObject(objectKey, kind, null,
                            parseDirectoryBody(d, pos, bodyEnd, moduleId));
                } else {
                    obj = new BiopObject(objectKey, kind, null, null);
                }
                objects.add(obj);
                pos = Math.max(pos, bodyEnd);
                if (pos <= msgStart) break; // 進度保護
            }
            if (!objects.isEmpty()) {
                parsedObjects.put(moduleId, objects);
                StringBuilder kinds = new StringBuilder();
                int shown = 0;
                for (BiopObject o : objects) {
                    if (shown++ < 6) {
                        kinds.append(o.kind);
                        if (o.fileContent != null) {
                            kinds.append('(').append(o.fileContent.length).append("B) ");
                        } else {
                            kinds.append(' ');
                        }
                    }
                }
                DtvLog.i(TAG, String.format("模組 %d BIOP ✓：%d 個物件（%s…）",
                        moduleId, objects.size(), kinds));
            } else {
                // v2.9.8：非 BIOP 模組 — 數據輪播模式：模組直接映射為檔案
                //（v2.9.9：d 已係解壓後內容 — 壓縮模組解析失敗時瀏覽模式照睇到嘢）
                String name = rawModuleName(m);
                synchronized (fileLock) {
                    files.put(name, d);
                    if (moduleId == 0 && !files.containsKey("~a")) {
                        files.put("~a", d); // bootstrap 猜測（解析失敗引擎自會 fallback）
                        DtvLog.w(TAG, "模組 0 當原始檔案 — 同時猜測 bootstrap ~a（唔啱會退瀏覽模式）");
                    }
                }
                rawFiles++;
                DtvLog.w(TAG, String.format(
                        "模組 %d 非 BIOP（%d bytes）→ 原始檔案 %s 首32B：%s",
                        moduleId, d.length, name, hex(d, 0, 32)));
            }
            // v2.9.7 自癒：DSI 解析唔到（gateway 未知）— 邊個模組含 ServiceGateway
            // 邊個就係 root。v2.9.9：哨兵 −1（`< 0`）— 模組 0 都可以做 gateway。
            if (gatewayModuleId < 0) {
                for (BiopObject o : objects) {
                    if ("ServiceGateway".equals(o.kind)) {
                        gatewayModuleId = moduleId;
                        DtvLog.i(TAG, "自癒：模組 " + moduleId
                                + " 含 ServiceGateway — 當 root（DSI 未解析到）");
                        break;
                    }
                }
            }
            maybeResolveTree(moduleId);
            maybeRawReady();
        } catch (Throwable t) {
            DtvLog.w(TAG, "BIOP 模組解析異常 module=" + moduleId + ": " + t.getMessage());
        }
    }

    /**
     * v2.9.9：訊息尾段（kind 之後）→ bodyLen 字段偏移。
     * 變體 A（TR 101 202 款）：infoLen(16)+info → ctxCount(8)+ctx → bodyLen(32)
     * 變體 B：infoLen(8)+info → ctxCount(16)+ctx → bodyLen(32)
     * （srg 實證全零 — 兩變體 body 位置相同；-1 = 解析失敗）
     */
    private int parseTailBodyOffset(byte[] d, int pos, int msgEnd, boolean variantA) {
        try {
            int p = pos;
            int infoLen = variantA ? u16(d, p) : (d[p] & 0xFF);
            p += variantA ? 2 : 1;
            if (infoLen < 0 || p + infoLen > msgEnd) return -1;
            p += infoLen;
            int ctxCount = variantA ? (d[p] & 0xFF) : u16(d, p);
            p += variantA ? 1 : 2;
            if (ctxCount < 0 || ctxCount > 64) return -1;
            for (int i = 0; i < ctxCount; i++) {
                if (p + 4 > msgEnd) return -1;
                int ctxLen = u16(d, p + 2);
                p += 4 + ctxLen;
                if (p > msgEnd) return -1;
            }
            if (p + 4 > msgEnd) return -1;
            return p;
        } catch (Throwable t) {
            return -1;
        }
    }

    /** v2.9.9：BIOP kind 三字母（TR 101 202 慣例 fil/dir/srg/str/ste）→ 內部長名 */
    private static String normalizeKind(String raw) {
        if (raw == null) return "";
        String k = raw.replace("\0", "").trim();
        switch (k.toLowerCase()) {
            case "fil": case "file": return "File";
            case "dir": case "directory": return "Directory";
            case "srg": case "servicegateway": return "ServiceGateway";
            case "str": case "stream": return "Stream";
            case "ste": case "streamevent": return "StreamEvent";
            case "mov": case "movie": return "Movie";
            default: return k;
        }
    }

    /**
     * v2.9.9：File body — TR 101 202 直出（長度＝bodyLen）；部分變體帶
     * contentLen(32) 前綴。以數學自洽分辨（contentLen==len-4 → 前綴款）。
     */
    private static byte[] extractFileContent(byte[] d, int off, int end) {
        int len = end - off;
        if (len <= 0) return new byte[0];
        if (len >= 4) {
            long cl = u32(d, off);
            if (cl >= 0 && cl == len - 4L) {
                byte[] out = new byte[(int) cl];
                System.arraycopy(d, off + 4, out, 0, (int) cl);
                return out;
            }
        }
        byte[] out = new byte[len];
        System.arraycopy(d, off, out, 0, len);
        return out;
    }

    /** v2.9.9：zlib 解壓（模組層壓縮 — 78 01/5E/9C/DA 頭）；失敗/超限 → null */
    @androidx.annotation.Nullable
    private static byte[] inflateZlib(byte[] in) {
        java.io.ByteArrayOutputStream bos = null;
        try {
            java.io.ByteArrayInputStream bis = new java.io.ByteArrayInputStream(in);
            java.util.zip.InflaterInputStream iis =
                    new java.util.zip.InflaterInputStream(bis);
            bos = new java.io.ByteArrayOutputStream(Math.max(4096, in.length * 3));
            byte[] buf = new byte[16384];
            int n;
            while ((n = iis.read(buf)) > 0) {
                bos.write(buf, 0, n);
                if (bos.size() > 32 * 1024 * 1024) return null; // 32MB 上限
            }
            return bos.toByteArray();
        } catch (Throwable t) {
            return null;
        }
    }

    /**
     * v2.9.9：目錄綁定（srg/dir body）解析 — 多候選評分制。
     * 真機 srg body 962B 嘅實際欄位次序未有 dump（今輪先有）→ 候選空間：
     *   次序（name先[TR 101 202]／type先[舊版]）× profile 頭有冇 byteOrder
     *   × ObjectLocation 有冇 blockNumber × bindCount 16/8 bit × IOR 後有冇
     *   objectInfo(16)。評分：合法綁定數（名可打印＋moduleId 合理）×1000
     *   − 殘留 bytes ＋ key 命中加分；全部唔過 → dump 首 256B（下輪鎖定）。
     * 無論成敗 diagOnce dump 綁定區（下輪 log 有得位元級對表）。
     */
    @androidx.annotation.Nullable
    private List<Binding> parseDirectoryBody(byte[] d, int off, int end, int moduleId) {
        int len = end - off;
        if (len < 4) return null;
        diagOnce("dirbody-" + moduleId, "目錄綁定區 dump（mod" + moduleId + " "
                + len + "B 首256B）：" + hex(d, off, 256));
        // v2.9.10：實證結構優先（v2.9.9 復測 dump 位元級逆向 — 見
        // tryBindingsEmpirical 註解）。成功即刻用；失敗行舊 32 候選
        //（其他廣播流可能係標準 TR 101 202 款 — 保留兼容）。
        Cand emp = tryBindingsEmpirical(d, off, end);
        if (emp != null && !emp.bindings.isEmpty()) {
            StringBuilder sb = new StringBuilder();
            int shown = 0;
            for (Binding b : emp.bindings) {
                if (shown++ < 12) {
                    sb.append(b.name).append("→mod").append(b.moduleId).append(' ');
                }
            }
            DtvLog.i(TAG, "目錄綁定 ✓（mod" + moduleId + " " + emp.bindings.size()
                    + " 個，實證結構，殘留 " + Math.max(0, end - emp.consumed) + "B）：" + sb);
            return emp.bindings;
        }
        List<Binding> best = null;
        int bestScore = 0;
        String bestDesc = null;
        int bestLeft = 0;
        for (int order = 0; order <= 1; order++) {
            for (int pbo = 0; pbo <= 1; pbo++) {
                for (int withBlock = 0; withBlock <= 1; withBlock++) {
                    for (int cw = 0; cw <= 1; cw++) {
                        for (int withInfo = 0; withInfo <= 1; withInfo++) {
                            Cand c = tryBindings(d, off, end, order, pbo, withBlock, cw, withInfo);
                            if (c == null || c.bindings.isEmpty()) continue;
                            // v2.9.9：已知模組命中（DII 模組表）— 強分離假候選
                            //（moduleId 讀錯位都未必超界 — 對表先係硬驗證）
                            int known = 0;
                            for (Binding b : c.bindings) {
                                if (modules.containsKey(b.moduleId)) known++;
                            }
                            int score = c.bindings.size() * 1000
                                    - Math.max(0, end - c.consumed) + 5 * c.keyed
                                    + 500 * known;
                            if (score > bestScore) {
                                bestScore = score;
                                best = c.bindings;
                                bestLeft = Math.max(0, end - c.consumed);
                                bestDesc = (order == 0 ? "name先" : "type先")
                                        + (pbo == 1 ? "＋pbo" : "")
                                        + (withBlock == 0 ? "＋block" : "無block")
                                        + (cw == 0 ? " count16" : " count8")
                                        + (withInfo == 1 ? "＋info" : "");
                            }
                        }
                    }
                }
            }
        }
        if (best == null) {
            DtvLog.w(TAG, "目錄綁定實證＋32 候選全滅（mod" + moduleId + " " + len
                    + "B — dump 已印，下輪對表）");
            return null;
        }
        StringBuilder sb = new StringBuilder();
        int shown = 0;
        for (Binding b : best) {
            if (shown++ < 12) {
                sb.append(b.name).append("→mod").append(b.moduleId).append(' ');
            }
        }
        DtvLog.i(TAG, "目錄綁定 ✓（mod" + moduleId + " " + best.size() + " 個，"
                + bestDesc + "，殘留 " + bestLeft + "B）：" + sb);
        return best;
    }

    /** 候選解析結果（評分用） */
    private static final class Cand {
        final List<Binding> bindings = new ArrayList<>();
        int consumed;
        int keyed; // objectKey 非空嘅綁定數
    }

    /**
     * v2.9.10：實證綁定結構解析（v2.9.9 復測 log dump 位元級逆向 — 6/6 binding
     * 精確消費對齊）。結構（與 TR 101 202 標準唔同 — 本 DTMB 流實證）：
     *   count(16) × { bindingType(8)=01 | idLen(8)+id | kindLen(8)+kind
     *     | objTag(8)（01=fil/02=dir）| typeIdLen(32)+typeId | profileCount(32)=1
     *     | profile{tag(32)=0x49534F06"ISO\x06"+len(32)
     *       data{"00 02"前綴(16)
     *         "ISOP"(4B)+len(8)+ObjectLocation{carouselId(32)+moduleId(16)+b7(8)+keyLen(16)+key}
     *         "ISO@"(4B)+len(8)+ConnBinder}}
     *     | tailInfoLen(16)+info（fil→8B 零/dir→0B） }
     * 舊 32 候選全滅死因：佢哋假設 profile tag=TAG_BIOP 且 ObjectLocation 直排
     * profile body 頭 — 兩層錯位（真機 ObjectLocation 藏喺 "ISOP" 子組件內）。
     * 消費必須逐 byte 自洽（子組件總長==profile len）先算過 — 結構錯即刻 null。
     */
    @androidx.annotation.Nullable
    private Cand tryBindingsEmpirical(byte[] d, int off, int end) {
        try {
            if (off + 2 > end) return null;
            int count = u16(d, off);
            if (count < 1 || count > 128) return null;
            int p = off + 2;
            Cand c = new Cand();
            for (int i = 0; i < count; i++) {
                if (p + 1 > end) return null;
                p += 1; // bindingType = 01
                // idLen(8) + id（含 NUL）
                if (p + 1 > end) return null;
                int idLen = d[p] & 0xFF;
                p += 1;
                if (idLen < 1 || idLen > 64 || p + idLen > end) return null;
                String name = new String(d, p, idLen,
                        java.nio.charset.StandardCharsets.US_ASCII);
                p += idLen;
                if (name.isEmpty() || name.charAt(name.length() - 1) != '\0') return null;
                name = name.substring(0, name.length() - 1);
                if (!isPrintableName(name)) return null;
                // kindLen(8) + kind（"fil\0"/"dir\0"）
                if (p + 1 > end) return null;
                int kLen = d[p] & 0xFF;
                p += 1;
                if (kLen < 1 || kLen > 16 || p + kLen > end) return null;
                String kind = new String(d, p, kLen,
                        java.nio.charset.StandardCharsets.US_ASCII).replace("\0", "");
                p += kLen;
                // objTag(8)（01=fil/02=dir — 跳過）
                if (p + 1 > end) return null;
                int objTag = d[p] & 0xFF;
                p += 1;
                if (objTag != 0x01 && objTag != 0x02) return null;
                // typeIdLen(32) + typeId
                if (p + 4 > end) return null;
                int tLen = (int) u32(d, p);
                p += 4;
                if (tLen < 0 || tLen > 64 || p + tLen > end) return null;
                p += tLen;
                // profileCount(32)
                if (p + 4 > end) return null;
                int pCount = (int) u32(d, p);
                p += 4;
                if (pCount < 1 || pCount > 4) return null;
                int carouselId = -1;
                int moduleId = -1;
                byte[] objectKey = null;
                for (int j = 0; j < pCount && p + 8 <= end; j++) {
                    long tag = u32(d, p);
                    int plen = (int) u32(d, p + 4);
                    p += 8;
                    if (plen < 2 || p + plen > end) return null;
                    if (tag == 0x49534F06L) {
                        // data 內子組件循環：tag(4)+len(8)+data — 總消費必須自洽
                        int q = p + 2; // "00 02" 前綴
                        int qEnd = p + plen;
                        while (q + 5 <= qEnd) {
                            long cTag = u32(d, q);
                            int cLen = d[q + 4] & 0xFF;
                            int cStart = q + 5;
                            if (cLen < 0 || cStart + cLen > qEnd) return null;
                            if (cTag == 0x49534F50L && cLen >= 9) {
                                // "ISOP" ObjectLocation：carouselId(32) moduleId(16)
                                //   b7(8) keyLen(16) key
                                carouselId = (int) u32(d, cStart);
                                moduleId = u16(d, cStart + 4);
                                int keyLen = u16(d, cStart + 7);
                                if (keyLen >= 0 && keyLen <= 64
                                        && cStart + 9 + keyLen <= cStart + cLen) {
                                    objectKey = new byte[keyLen];
                                    System.arraycopy(d, cStart + 9, objectKey, 0, keyLen);
                                }
                            }
                            q = cStart + cLen;
                        }
                        if (q != qEnd) return null; // 子組件消費唔自洽 — 唔係呢個結構
                    }
                    p += plen;
                }
                // tailInfoLen(16) + info（fil 綁定 8B 零／dir 綁定 0B — 跳過）
                if (p + 2 > end) return null;
                int iLen = u16(d, p);
                p += 2;
                if (iLen < 0 || p + iLen > end) return null;
                p += iLen;
                if (moduleId < 0 || moduleId > 1023) return null;
                if (objectKey != null && objectKey.length > 0) c.keyed++;
                c.bindings.add(new Binding(name, kind, carouselId, moduleId, objectKey));
            }
            if (c.bindings.isEmpty()) return null;
            c.consumed = p;
            return c;
        } catch (Throwable t) {
            return null;
        }
    }

    /**
     * 單一候選嘅綁定表解析（結構唔合 → null）：
     *   count(16/8) × { [name 先] name{ncc(8){idLen(8) id kindLen(8) kind}}
     *   bindingType(8) | [type 先] bindingType(8) 先 }
     *   IOR{typeIdLen(32)+typeId, profileCount(32),
     *   profiles{tag(32)+len(32)+body[byteOrder?+carousel(32)+moduleId(16)
     *   +blockNumber(16)?+keyLen(8)+key]}} [name(8)+kind(8)]
     *   [objectInfoLen(16)+info]
     */
    @androidx.annotation.Nullable
    private Cand tryBindings(byte[] d, int off, int end,
                             int order, int pbo, int withBlock, int cw, int withInfo) {
        try {
            int p = off;
            if (p + 2 > end) return null;
            int count = cw == 0 ? u16(d, p) : (d[p] & 0xFF);
            p += (cw == 0 ? 2 : 1);
            if (count < 1 || count > 128) return null;
            Cand c = new Cand();
            for (int i = 0; i < count; i++) {
                String name = null;
                String kind = null;
                if (order == 0) {
                    // TR 101 202：name 先 — ncc(8){idLen(8)+id, kindLen(8)+kind}
                    if (p + 1 > end) return null;
                    int ncc = d[p] & 0xFF;
                    p += 1;
                    if (ncc < 1 || ncc > 8) return null;
                    StringBuilder sb = new StringBuilder();
                    for (int nc = 0; nc < ncc; nc++) {
                        if (p + 2 > end) return null;
                        int idLen = d[p] & 0xFF;
                        p += 1;
                        if (idLen < 1 || idLen > 64 || p + idLen + 1 > end) return null;
                        String id = new String(d, p, idLen,
                                java.nio.charset.StandardCharsets.US_ASCII);
                        p += idLen;
                        if (p + 1 > end) return null;
                        int kLen = d[p] & 0xFF;
                        p += 1;
                        if (kLen > 16 || p + kLen > end) return null;
                        kind = new String(d, p, kLen,
                                java.nio.charset.StandardCharsets.US_ASCII);
                        p += kLen;
                        if (sb.length() > 0) sb.append('/');
                        sb.append(id);
                    }
                    name = sb.toString();
                    if (!isPrintableName(name)) return null;
                    if (p + 1 > end) return null;
                    p += 1; // bindingType
                } else {
                    if (p + 1 > end) return null;
                    p += 1; // bindingType 先（舊版次序）
                }
                // IOR：typeIdLen(32)+typeId → profileCount(32) → profiles
                if (p + 4 > end) return null;
                int typeIdLen = (int) u32(d, p);
                p += 4;
                if (typeIdLen < 0 || typeIdLen > 256 || p + typeIdLen + 4 > end) return null;
                p += typeIdLen;
                int profileCount = (int) u32(d, p);
                p += 4;
                if (profileCount < 0 || profileCount > 8) return null;
                int carouselId = -1;
                int moduleId = -1;
                byte[] objectKey = null;
                for (int j = 0; j < profileCount && p + 8 <= end; j++) {
                    int tag = (int) u32(d, p);
                    int plen = (int) u32(d, p + 4);
                    p += 8;
                    if (plen < 0 || p + plen > end) return null;
                    if (tag == TAG_BIOP) {
                        // ObjectLocation：[byteOrder(8)?] carouselId(32) moduleId(16)
                        //   [blockNumber(16)?] keyLen(8) key
                        int need = pbo + 4 + 2 + (withBlock == 0 ? 2 : 0) + 1;
                        if (plen >= need) {
                            carouselId = (int) u32(d, p + pbo);
                            moduleId = u16(d, p + pbo + 4);
                            int kOff = p + pbo + 7 + (withBlock == 0 ? 2 : 0);
                            int kLen = d[kOff] & 0xFF;
                            if (kLen <= 64 && kOff + 1 + kLen <= p + plen) {
                                objectKey = new byte[kLen];
                                System.arraycopy(d, kOff + 1, objectKey, 0, kLen);
                            }
                        }
                    }
                    p += plen;
                }
                if (order == 1) {
                    // 舊版次序：IOR 後 name(8)+name kind(8)+kind
                    if (p + 1 > end) return null;
                    int nameLen = d[p] & 0xFF;
                    p += 1;
                    if (nameLen < 1 || nameLen > 64 || p + nameLen + 1 > end) return null;
                    name = new String(d, p, nameLen,
                            java.nio.charset.StandardCharsets.US_ASCII);
                    p += nameLen;
                    if (!isPrintableName(name)) return null;
                    if (p + 1 > end) return null;
                    int kLen = d[p] & 0xFF;
                    p += 1;
                    if (kLen > 16 || p + kLen > end) return null;
                    kind = new String(d, p, kLen,
                            java.nio.charset.StandardCharsets.US_ASCII);
                    p += kLen;
                }
                if (withInfo == 1) {
                    if (p + 2 > end) return null;
                    int infoLen = u16(d, p);
                    p += 2;
                    if (infoLen < 0 || p + infoLen > end) return null;
                    p += infoLen;
                }
                if (moduleId < 0 || moduleId > 1023) return null;
                if (objectKey != null) c.keyed++;
                c.bindings.add(new Binding(name, kind, carouselId, moduleId, objectKey));
            }
            c.consumed = p;
            return c;
        } catch (Throwable t) {
            return null;
        }
    }

    /** 綁定名全可打印 ASCII（32..126）先算合法 */
    private static boolean isPrintableName(String s) {
        if (s == null || s.isEmpty()) return false;
        for (int i = 0; i < s.length(); i++) {
            char ch = s.charAt(i);
            if (ch < 0x20 || ch > 0x7E) return false;
        }
        return true;
    }

    // ---------------- 檔案樹解析 ----------------

    /**
     * root（gateway 模組）已知 → 由佢開始建虛擬檔案系統。
     * v2.7.2 修正：模組到達順序唔保證 — 每個模組解析完都重建一次樹；
     * 首次有檔案可達先通知 listener（其後繼續增量填充，引擎開啟時讀最新狀態）。
     */
    private void maybeResolveTree(int moduleId) {
        if (closed) return;
        int gw = gatewayModuleId;
        if (gw < 0) return; // DSI 未到 — DDB 先到嘅情況
        if (!parsedObjects.containsKey(gw)) return; // gateway 模組未解析
        int count;
        int prevCount;
        boolean fireReady = false;
        synchronized (fileLock) {
            if (closed) return;
            files.clear();
            pendingDirs.clear();
            count = resolveDirectory(gw, "", 0);
            prevCount = lastTreeCount;
            if (count != prevCount) {
                lastTreeCount = count;
            }
            if (!notifiedReady && count > 0) {
                notifiedReady = true;
                fireReady = true;
            }
        }
        if (count != prevCount) {
            DtvLog.i(TAG, String.format(
                    "檔案樹攤平：%d 檔（mod%d 解析後；前次 %d）",
                    count, moduleId, prevCount));
        }
        if (fireReady && !closed) {
            DtvLog.i(TAG, String.format(
                    "輪播完成 ✓（sid=%04X pid=%d）：root 模組 %d — %d 個檔案可達（解析到 %d 個模組）",
                    serviceId, pid, gw, count, parsedObjects.size()));
            Listener l = listener;
            if (l != null && !closed) {
                try {
                    l.onCarouselReady(this);
                } catch (Throwable ignored) {
                }
            }
        }
    }

    /**
     * 遞迴解析目錄（深度上限 8 — 防環）。
     * <p>
     * ⚠ v2.9.17 根因修正（2026-09-20 18:01 真機 log 實證 — v2.9.16「VFS miss
     * × 2203」／「6124 個檔案全部係 ch85/png/png/…×8 爛路徑」）：
     * 舊版遞迴 {@code resolveDirectory(moduleId, …)} 每層都攞「該模組第一個
     * Directory 物件」嘅綁定表 —— 但模組 1 有 56 個物件（含多個 Directory：
     * png／ch85／s／inews／n／u／w／svr 各有獨立 objectKey），綁定指住嘅
     * objectKey 全部被無視 → 每層都行「模組 1 第一個 Directory」→ 路徑串成
     * {@code ch85/png/png/…×8}（樹冇一條真實路徑）→ 場景 sub1.m 引用嘅
     * {@code png/sub1a.png} 喺 files 永遠 miss（引擎 draw 每 ~8ms 重試 =
     * 25 秒 spam 2203 行 VFS miss）。修正：遞迴時傳綁定 objectKey ——
     * {@link #findByKey} 直達綁定指住嘅嗰個目錄物件；另加 visited
     * （moduleId+objectKey）防同一目錄被重複攤平（重複指向/環）。
     */
    private int resolveDirectory(int moduleId, String path, int depth) {
        return resolveDirectory(moduleId, null, path, depth, new java.util.HashSet<String>());
    }

    /** v2.9.17：帶 objectKey 嘅遞迴本體（root gateway 無 key → 後備第一個目錄） */
    private int resolveDirectory(int moduleId, byte[] dirKey, String path, int depth,
                                 java.util.HashSet<String> visited) {
        if (depth > 8) return 0;
        List<BiopObject> objects = parsedObjects.get(moduleId);
        if (objects == null) return 0;
        BiopObject dir = dirKey != null ? findByKey(objects, dirKey) : null;
        if (dir == null) {
            // dirKey 缺失／唔中（root gateway 無外部 key）— 後備：第一個
            // Directory/ServiceGateway（單目錄模組場景 = 舊版行為）
            for (BiopObject o : objects) {
                if ("Directory".equals(o.kind) || "ServiceGateway".equals(o.kind)) {
                    dir = o;
                    break;
                }
            }
        }
        if (dir == null || dir.bindings == null) return 0;
        String visitTag = moduleId + ":" + keyHex(dir.objectKey);
        if (!visited.add(visitTag)) return 0; // 環／重複指向 — 攤平一次就夠
        int n = 0;
        for (Binding b : dir.bindings) {
            String childPath = path.isEmpty() ? b.name : path + "/" + b.name;
            List<BiopObject> childObjs = parsedObjects.get(b.moduleId);
            if (childObjs == null) {
                pendingDirs.add(childPath);
                continue;
            }
            BiopObject target = findByKey(childObjs, b.objectKey);
            if (target == null) {
                // objectKey 唔吻合（fallback：同 kind 第一個）— 結構寬容
                for (BiopObject o : childObjs) {
                    if (kindMatches(o.kind, b.kind)) {
                        target = o;
                        break;
                    }
                }
            }
            if (target == null) continue;
            if ("File".equals(target.kind) && target.fileContent != null) {
                if (!files.containsKey(childPath)) {
                    files.put(childPath, target.fileContent);
                    n++;
                }
            } else if ("Directory".equals(target.kind) || "ServiceGateway".equals(target.kind)) {
                // v2.9.17：傳 target.objectKey —— 遞迴去「綁定指住嘅目錄」
                // 而唔係「模組入面第一個目錄」（舊版爛路徑嘅根源）
                n += resolveDirectory(b.moduleId, target.objectKey, childPath,
                        depth + 1, visited);
            }
        }
        return n;
    }

    /** objectKey hex（visited 標籤用 — 攤平路徑一次性，非熱點） */
    private static String keyHex(byte[] key) {
        if (key == null || key.length == 0) return "-";
        StringBuilder sb = new StringBuilder(key.length * 2);
        for (byte b : key) sb.append(Character.forDigit((b >> 4) & 0xF, 16))
                .append(Character.forDigit(b & 0xF, 16));
        return sb.toString();
    }

    private static BiopObject findByKey(List<BiopObject> objects, byte[] key) {
        if (key == null) return null;
        for (BiopObject o : objects) {
            if (java.util.Arrays.equals(o.objectKey, key)) return o;
        }
        return null;
    }

    /** binding kind（"file"/"dir"/"str"）對應物件 kind（"File"/"Directory"/"Stream"） */
    private static boolean kindMatches(String objKind, String bindingKind) {
        if (bindingKind == null) return true;
        String k = bindingKind.toLowerCase();
        if (k.startsWith("dir")) return "Directory".equals(objKind) || "ServiceGateway".equals(objKind);
        if (k.startsWith("file")) return "File".equals(objKind);
        if (k.startsWith("str") || k.startsWith("stre")) return "Stream".equals(objKind);
        return true;
    }

    // ---------------- v2.9.8 數據輪播 fallback（非 BIOP 模組） ----------------

    /** 數據輪播模組名：moduleInfo 內最長可打印段（≥2 字符）→ 檔名；無 → modN */
    private static String rawModuleName(Module m) {
        if (m.info != null && m.info.length > 0) {
            int bestLen = 0, bestOff = -1, run = 0;
            for (int i = 0; i < m.info.length; i++) {
                int c = m.info[i] & 0xFF;
                if (c >= 0x20 && c < 0x7F) {
                    run++;
                    if (run > bestLen) {
                        bestLen = run;
                        bestOff = i - run + 1;
                    }
                } else {
                    run = 0;
                }
            }
            if (bestLen >= 2) {
                return new String(m.info, bestOff, bestLen,
                        java.nio.charset.StandardCharsets.US_ASCII);
            }
        }
        return "mod" + m.id;
    }

    /**
     * v2.9.8：數據輪播模式就緒 — 全部模組已收、冇 BIOP ServiceGateway（本流無 DSI）。
     * 模組已直接映射為檔案 → 通知 UI。MHEG 引擎自己搵 bootstrap（模組 0 已映射
     * 為 ~a 猜測），搵唔到／解析唔到入瀏覽模式（列出輪播檔案 — 總好過 toast）。
     */
    private void maybeRawReady() {
        if (notifiedReady || rawFiles == 0 || modules.isEmpty()) return;
        if (gatewayModuleId >= 0) return; // BIOP 樹自己會 ready
        if (parsedModuleCount < modules.size()) return; // 仲有模組未完成
        synchronized (fileLock) {
            if (files.isEmpty()) return;
        }
        notifiedReady = true;
        DtvLog.i(TAG, String.format(
                "輪播完成 ✓（數據輪播模式，sid=%04X pid=%d）：%d 個模組全部映射為檔案（無 DSI/BIOP）",
                serviceId, pid, modules.size()));
        Listener l = listener;
        if (l != null) {
            try {
                l.onCarouselReady(this);
            } catch (Throwable ignored) {
            }
        }
    }

    // ---------------- 對外查詢（MHEG 引擎用） ----------------

    /** 檔案內容（null = 冇呢個檔）；路徑不分大小寫 */
    @androidx.annotation.Nullable
    public byte[] getFile(String path) {
        if (path == null) return null;
        synchronized (fileLock) {
            byte[] direct = files.get(path);
            if (direct != null) return direct;
            for (Map.Entry<String, byte[]> e : files.entrySet()) {
                if (e.getKey().equalsIgnoreCase(path)) return e.getValue();
            }
            return null;
        }
    }

    /** 全部檔案清單（診斷 + fallback 瀏覽用） */
    public List<String> listFiles() {
        synchronized (fileLock) {
            return new ArrayList<>(files.keySet());
        }
    }

    public boolean isReady() {
        return notifiedReady;
    }

    /** v2.9.7：下載進度一行（紅鍵 toast 用 — 分辨「載入中」同「冇服務」） */
    public String progressLine() {
        if (modules.isEmpty()) {
            return "等待輪播結構";
        }
        int doneMods = 0, totalBlocks = 0, gotBlocks = 0;
        for (Module m : modules.values()) {
            totalBlocks += m.blockCount;
            gotBlocks += m.gotCount;
            if (m.complete()) doneMods++;
        }
        return "模組 " + doneMods + "/" + modules.size() + " 齊（塊 " + gotBlocks + "/" + totalBlocks + "）";
    }

    /** 診斷 dump：首 N 個檔案名（排查用） */
    public String describe() {
        StringBuilder sb = new StringBuilder();
        synchronized (fileLock) {
            sb.append(String.format("pid=%d sid=%04X files=%d modules=%d",
                    pid, serviceId, files.size(), parsedObjects.size()));
            int i = 0;
            for (String f : files.keySet()) {
                if (i++ >= 10) {
                    sb.append(" …");
                    break;
                }
                sb.append(' ').append(f);
            }
        }
        return sb.toString();
    }

    // ---------------- byte readers ----------------

    private static int u16(byte[] d, int off) {
        return ((d[off] & 0xFF) << 8) | (d[off + 1] & 0xFF);
    }

    private static long u32(byte[] d, int off) {
        return ((long) (d[off] & 0xFF) << 24) | ((d[off + 1] & 0xFF) << 16)
                | ((d[off + 2] & 0xFF) << 8) | (d[off + 3] & 0xFF);
    }
}
