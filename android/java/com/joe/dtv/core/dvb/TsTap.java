package com.joe.dtv.core.dvb;

/** TS 播放數據接收端（mpv 管道 / ExoPlayer DataSource 等） */
public interface TsTap {
    /**
     * 一個 188-byte TS 封包。唔好保留 packet 引用（要 copy 自用）。
     *
     * v2.6.9：加 offset 參數 —— TsDemuxer 熱路徑零拷貝化，直接喺 USB 讀入嘅
     * 大緩衝上派發（唔再每封包 arraycopy 188B 去 carry）；tap 想要就用
     * packet[offset .. offset+188)。沿住舊語義：packet 一定有 188 byte 可讀。
     *
     * @param packet TS 數據（封包由 offset 開始 188 bytes）
     * @param offset 封包起始位置
     * @param pid    封包 PID
     */
    void onTsPacket(byte[] packet, int offset, int pid);

    /**
     * v2.6.9：呢個 tap 想唔想要指定 PID（TsDemuxer 早丟快查用）。
     * 預設 true（全收 — 保持舊行為）；FilteredTap 用 mask O(1) 查詢。
     * 只喺 mask 重建時被輪詢（極冷路徑），唔係每封包。
     */
    default boolean wantsPid(int pid) {
        return true;
    }
}
