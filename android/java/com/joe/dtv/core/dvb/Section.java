package com.joe.dtv.core.dvb;

/** 一個重組完成嘅 PSI/PSIP section（不可變） */
public final class Section {

    public final int tableId;
    public final int pid;
    public final byte[] data;

    public Section(int tableId, int pid, byte[] data) {
        this.tableId = tableId;
        this.pid = pid;
        this.data = data;
    }

    public int length() {
        return data.length;
    }
}
