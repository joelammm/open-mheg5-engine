package com.joe.dtv.core.dvb;

/** ByteArray 讀取工具（大端）。全部靜態方法。 */
public final class Bytes {

    private Bytes() {
    }

    public static int u8(byte[] b, int off) {
        return b[off] & 0xFF;
    }

    public static int u16(byte[] b, int off) {
        return ((b[off] & 0xFF) << 8) | (b[off + 1] & 0xFF);
    }

    public static int u24(byte[] b, int off) {
        return ((b[off] & 0xFF) << 16) | ((b[off + 1] & 0xFF) << 8) | (b[off + 2] & 0xFF);
    }

    public static long u32(byte[] b, int off) {
        return ((long) (b[off] & 0xFF) << 24)
                | ((long) (b[off + 1] & 0xFF) << 16)
                | ((long) (b[off + 2] & 0xFF) << 8)
                | (long) (b[off + 3] & 0xFF);
    }

    /** 13-bit PID（跳過 3 個 reserved bits） */
    public static int pid(byte[] b, int off) {
        return u16(b, off) & 0x1FFF;
    }

    /** 12-bit length 欄位 */
    public static int len12(byte[] b, int off) {
        return u16(b, off) & 0x0FFF;
    }

    /** 4-bit BCD byte → 數字（用於 HHMMSS 時間） */
    public static int bcd(byte[] b, int off) {
        int v = b[off] & 0xFF;
        return ((v >> 4) & 0x0F) * 10 + (v & 0x0F);
    }

    public static String hex(byte[] bytes, int off, int length) {
        StringBuilder sb = new StringBuilder(length * 2);
        for (int i = off; i < off + length && i < bytes.length; i++) {
            sb.append(String.format("%02X", bytes[i]));
        }
        return sb.toString();
    }

    public static String hex(byte[] bytes) {
        return hex(bytes, 0, bytes.length);
    }

    /** MPEG-2 PSI CRC32（poly 0x04C11DB7）— 只用於校驗 */
    public static long crc32Mpeg(byte[] data, int length) {
        long crc = 0xFFFFFFFFL;
        for (int i = 0; i < length && i < data.length; i++) {
            crc ^= (long) (data[i] & 0xFF) << 24;
            for (int j = 0; j < 8; j++) {
                if ((crc & 0x80000000L) != 0L) {
                    crc = (crc << 1) ^ 0x04C11DB7L;
                } else {
                    crc = crc << 1;
                }
            }
        }
        return crc & 0xFFFFFFFFL;
    }
}
