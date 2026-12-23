package com.joe.dtv.core.dvb;

import com.joe.dtv.core.log.DtvLog;

/**
 * TS 封包 → section 重組器（每個 PSI PID 一個實例）。
 * 處理 pointer_field、跨封包 section、多 section 連續分佈。
 */
public final class SectionAssembler {

    private static final String TAG = "SectionAsm";
    private static final int MAX_BUF = 65536;

    public interface Sink {
        void onSection(Section section);
    }

    private final int pid;
    private final Sink sink;

    private byte[] buf = new byte[4096];
    private int len = 0;
    private int dropped = 0;
    /** v2.9.6：PUSI 重對齊次數（錯位/丟包丟棄殘餘 — 診斷） */
    private int resyncs = 0;

    public SectionAssembler(int pid, Sink sink) {
        this.pid = pid;
        this.sink = sink;
    }

    /**
     * 餵入一個 TS 封包嘅 payload。
     *
     * @param payload           TS 封包（188 bytes，用佢嘅 payload 部分）
     * @param payloadOff        payload 起始 offset（AF 之後）
     * @param payloadLen        payload 長度
     * @param payloadUnitStart  PUSI bit
     */
    public void feedPacket(byte[] payload, int payloadOff, int payloadLen, boolean payloadUnitStart) {
        if (payloadLen <= 0) return;
        if (payloadUnitStart) {
            int pointer = payload[payloadOff] & 0xFF;
            // pointer 之前嘅 bytes 屬於上一個未完成 section
            int tailLen = Math.min(pointer, payloadLen - 1);
            if (len > 0 && tailLen > 0) {
                append(payload, payloadOff + 1, tailLen);
                drain();
            }
            // v2.9.6：PUSI 權威重對齊 —— pointer_field 標記新 section 邊界；
            // 合法 section 必定喺呢個邊界前完成。到咗邊界仍有未完成殘餘（len>0）
            // = 殘餘係錯位垃圾（冷啟動 mid-stream／丟包令 CC 跳咗）—— 舊版會
            // 一直帶住呢個「幻影 section」向前吞真實數據：DSI/DII 一個輪播週期
            // （5-30 秒）先廣播一次，俾佢吞一次就成個互動服務開唔到（2026-09-20
            // 真機 log 實證：PID 1001 有收包但 DsmccCarousel 零日誌）。
            // 丟棄殘餘、喺新 section 邊界重新開始 —— 對 PSI（PAT/PMT 快速重複）
            // 零風險（本來 100ms 內就會再嚟一份），對慢週期輪播係由「永遠等唔
            // 到」變「下一個週期實到」。
            if (len > 0 && len < pendingTotal()) {
                if (resyncs < 3 || (resyncs + 1) % 100 == 0) {
                    DtvLog.w(TAG, String.format(
                            "PID %04X PUSI 重對齊：丟棄錯位殘餘 %d bytes（第 %d 次）— 丟包/冷啟動錯位，非數據錯誤",
                            pid, len, resyncs + 1));
                }
                resyncs++;
                len = 0;
            }
            int start = payloadOff + 1 + pointer;
            if (start < payloadOff + payloadLen) {
                append(payload, start, payloadOff + payloadLen - start);
                drain();
            }
        } else {
            append(payload, payloadOff, payloadLen);
            drain();
        }
    }

    /** v2.9.6：buffer 頭聲稱嘅 section 總長（唔夠 3 byte 頭 = 回一個不可能值 → 視為垃圾） */
    private int pendingTotal() {
        if (len < 3) return Integer.MAX_VALUE;
        return 3 + Bytes.len12(buf, 1);
    }

    private void append(byte[] src, int off, int n) {
        if (n <= 0) return;
        if (len + n > buf.length) {
            if (len + n > MAX_BUF) {
                // 異常：呢個 PID 冇規律 section（可能 PES 誤入），丟棄重新開始
                len = 0;
                dropped++;
                if (dropped % 100 == 1) {
                    DtvLog.w(TAG, String.format("PID %04X section buffer 異常重置 (%d 次)", pid, dropped));
                }
                return;
            }
            byte[] nb = new byte[Math.min(MAX_BUF, (len + n) * 2)];
            System.arraycopy(buf, 0, nb, 0, len);
            buf = nb;
        }
        System.arraycopy(src, off, buf, len, n);
        len += n;
    }

    private void drain() {
        while (len >= 3) {
            int tableId = buf[0] & 0xFF;
            if (tableId == 0xFF) { // stuffing
                // v2.9.65（audit P3）：0xFF stuffing 段一次性跳過。舊版逐 byte
                // shift(1) — 每 byte 一次完整 arraycopy，成段 O(n²)（尾段 stuffing
                // 每封包殘餘可達數十 byte，多 PID 疊起嚟係熱路徑純浪費）。統計連續
                // 0xFF 長度一次 shift —— 語義完全相同（同樣丟光段首全部 stuffing）。
                int run = 0;
                while (run < len && (buf[run] & 0xFF) == 0xFF) run++;
                shift(run);
                continue;
            }
            int sectionLen = Bytes.len12(buf, 1);
            int total = 3 + sectionLen;
            if (len < total) return;
            byte[] copy = new byte[total];
            System.arraycopy(buf, 0, copy, 0, total);
            shift(total);
            sink.onSection(new Section(tableId, pid, copy));
        }
    }

    private void shift(int n) {
        len -= n;
        if (len > 0 && n > 0) System.arraycopy(buf, n, buf, 0, len);
    }

    public void reset() {
        len = 0;
    }
}
