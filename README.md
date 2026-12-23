# Open MHEG-5 Engine (Pure C99 + DSM-CC Object Carousel + Android NDK)

[![Build Pure C99 MHEG-5 Engine](https://github.com/joelammm/open-mheg5-engine/actions/workflows/build.yml/badge.svg)](https://github.com/joelammm/open-mheg5-engine/actions/workflows/build.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Ko-fi](https://img.shields.io/badge/Support%20on-Ko--fi-FF5E5B?logo=ko-fi&logoColor=white)](https://ko-fi.com/joelammmmm)

A clean-room, zero-dependency **C99 MHEG-5 (ISO/IEC 13522-5)** interactive television engine with an **ISO/IEC 13818-6 DSM-CC Object Carousel (BIOP + zlib)** receiver and a drop-in **Android NDK / TV Renderer**.

Designed and battle-tested against live **Hong Kong DTMB (OFCA HK MHEG-5 Profile / HKCA 1108)** and **UK D-Book** interactive TV broadcasts (including TVBar, NewsBar, real-time stock quote queries, multi-service shared carousels, and HKSCS Traditional Chinese text rendering).

---

## 繁體中文簡介

本專案是一個**純 C99、零外部依賴**的開源 **MHEG-5（ISO/IEC 13522-5）互動電視引擎**，附帶完整的 **ISO/IEC 13818-6 DSM-CC 物件輪播（Object Carousel / BIOP / zlib 解壓）** 接收器與 **Android NDK / TV 繪圖介面**。

已於真實 **香港 DTMB 數碼地面電視（OFCA HK MHEG-5 Profile）** 廣播訊號實測通過，支援：
- 完整 ASN.1 DER 二進位 MHEG-5 場景／應用程式解碼
- 物件模型、動作虛擬機（ActionClass）、計時器、鍵盤與紅／綠／黃／藍互動鍵事件分派
- 720×576 標準廣播座標系繪圖指令清單（Rect / Text / Bitmap / EntryField / DynamicLineArt）
- DSM-CC DSI / DII / DDB 封包重組、BIOP 目錄樹解析與虛擬檔案系統（`DSM://`）
- 香港廣播共享輪播多服務路由（如 `:GSI` 居民程式分流不同頻道互動服務）
- 支援外掛香港繁體無襯線黑體（含 HKSCS 香港增補字符集）

---

## Architecture Overview

```mermaid
flowchart LR
    TS["MPEG-TS Packets\n(PID 0x0B / 0x0D)"] --> SA["SectionAssembler\n(PUSI Resync)"]
    SA --> DSM["DsmccCarousel\n(DSI / DII / DDB + zlib + BIOP)"]
    DSM --> VFS["Virtual File System\n(DSM:// Path Map)"]
    VFS --> HOST["m5host_t / NativeHost\n(read_file / list_dir / nvm)"]
    HOST --> CORE["Pure C99 MHEG-5 Core\n(ASN.1 DER + Object VM + Actions + Events)"]
    CORE --> RENDER["mheg5_render\n(720x576 Draw-Ops List)"]
    RENDER --> UI["Android MhegView\n(Canvas + PNG/JPEG + HKSCS Font)"]
```

---

## Repository Structure

```text
.
├── CMakeLists.txt                     # Pure C99 cross-platform build (Linux / macOS / Windows)
├── LICENSE                            # MIT License
├── README.md                          # Project overview (EN + 繁體中文)
├── docs/
│   └── ARCHITECTURE.md                # Deep-dive into ASN.1, VM, DSM-CC, and HK Profile
├── c/                                 # Pure C99 MHEG-5 Engine (zero external dependencies)
│   ├── mheg5.h                        # Public C API & host callbacks (m5host_t)
│   ├── mheg5_tags.h                   # ISO/IEC 13522-5 ASN.1 DER tag definitions
│   ├── mheg5_asn1.{h,c}               # Streaming ASN.1 DER parser
│   ├── mheg5_objects.{h,c}            # MHEG-5 Ingredient / Group / Scene / Visible objects
│   ├── mheg5_actions.{h,c}            # Elementary Action VM + Resident Programs (:GSI, :GCD, ...)
│   ├── mheg5_events.{h,c}             # Link evaluation & asynchronous event queue
│   ├── mheg5_engine.{h,c}             # Engine lifecycle, boot, timers, service routing
│   ├── mheg5_render.{h,c}             # 720x576 display list generator
│   └── mheg5_util.{h,c}               # Arena/pool helpers & safe string utilities
├── examples/
│   └── mheg5_cli_demo.c               # Standalone C99 CLI harness (mounts local folder as DSM://)
└── android/                           # Drop-in Android NDK + Java integration
    ├── cpp/
    │   ├── CMakeLists.txt             # Android NDK build (builds stripped libmheg5.so)
    │   └── mheg5_jni.c                # RegisterNatives JNI bridge
    └── java/com/joe/dtv/
        ├── core/log/DtvLog.java       # Minimal standalone Android Log wrapper
        ├── core/dvb/                  # SectionAssembler, Section, Bytes, TsTap
        ├── core/mheg/DsmccCarousel.java
        └── mheg5/                     # Mheg5Engine, MhegView, MhegKeys, NativeHost, CarouselVfsHost
```

---

## Quick Start

### 1. Build Pure C99 Library & CLI Demo (Linux / macOS / Windows)

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel

# Run against an extracted DSM-CC carousel directory:
./build/mheg5_cli_demo /path/to/extracted_carousel a 82
```

### 2. Integrate into an Android NDK Project

1. Copy `c/` and `android/cpp/` into your Android module and point `externalNativeBuild.cmake.path` to `android/cpp/CMakeLists.txt`.
2. Copy `android/java/com/joe/dtv/` into your app's `src/main/java/`.
3. Feed MPEG-TS packets from your PMT's DSM-CC PID (`stream_type` `0x0B` or `0x0D`) into `DsmccCarousel`:

```java
DsmccCarousel carousel = new DsmccCarousel(carouselPid, serviceId);
carousel.setListener(readyCarousel -> {
    CarouselVfsHost host = new CarouselVfsHost(context, readyCarousel);
    Mheg5Engine engine = Mheg5Engine.create(host, 720, 576);
    engine.setServiceInfo(serviceId, originalNetworkId, transportStreamId, lcn);
    engine.boot("a"); // or "startup"
    mhegView.attach(engine, readyCarousel);
});

// For each 188-byte TS packet on carouselPid:
carousel.onTsPacket(tsBuffer, packetOffset, pid);
```

4. **Hong Kong HKSCS Font (Optional)**:
   To render Hong Kong Cantonese & HKSCS characters accurately per the Hong Kong MHEG-5 Profile (e.g., `邨`, `埗`, `嘅`, `啲`), place a Traditional Chinese sans-serif Gothic TTF font with HKSCS coverage at `assets/fonts/hk1.ttf` (not bundled in this repository to respect third-party font licenses).

---

## Supported Standards & Profiles

- **ISO/IEC 13522-5**: MHEG-5 Base Engine (ASN.1 DER encoding, Application/Scene lifecycle, Links, Variables, Elementary Actions, Timers, EntryField, Text, Bitmap, Rectangle, DynamicLineArt)
- **ISO/IEC 13818-6**: DSM-CC User-to-Network Download (`DSI 0x1001`, `DII 0x1002`, `DDB 0x1003`) + BIOP Object Carousel (`srg`, `dir`, `fil`) + zlib compressed modules
- **ETSI ES 202 184 / UK D-Book / HK OFCA MHEG-5 Profile**: Colour keys (`Red / Green / Yellow / Blue`), numeric input, `:GSI` service identification, and multi-service shared carousel routing

---

## Download Demo App (DTMB TV Player v3.0.0.0)

Want to try this MHEG-5 engine in action on a real Android device with a USB DTMB tuner (or offline `.ts` recordings)? Download the latest compiled APK (`DTV-3.0.0.0-20261223-1250.apk`) below:

- **Google Drive**: [Download DTV-3.0.0.0-20261223-1250.apk (Google Drive)](https://drive.google.com/file/d/1dSwLpEpB_pXF-3wGqat2OEOcI0Z9ho3H/view?usp=sharing)
- **Baidu Netdisk（百度網盤）**: [下載 DTV-3.0.0.0-20261223-1250.apk（百度網盤）](https://pan.baidu.com/s/1HCaoo9GCIOsBCyycVrqIHQ?pwd=94mt) — 提取碼 / Extraction Code: `94mt`

> **Notice / 預告**：**DTMB TV Android TV 版稍後推出**（Dedicated Android TV Edition coming soon!）

### Supported USB DTMB Tuners / 支援的 USB DTMB 電視棒

The demo Android app auto-detects the following USB OTG DTMB tuners (no root required):

| USB Tuner / Hardware | USB VID : PID | Chipset / Architecture | Notes |
| :--- | :---: | :--- | :--- |
| **Cypress EZ-USB FX2LP / CVB DTMB Stick** | `0x04B4 : 0x1004` | Cypress FX2LP + DTMB Demod | Plug-and-play USB OTG (auto wake/sleep power management) |
| **Availink AVL6381 DTMB Stick** (e.g. Runqida) | `0x048D : 0x9306` | ITE IT9303 Bridge + AVL6381 Demod + MxL603 Tuner | Full DTMB PHY / RF diagnostics & Constellation support |
| **Offline `.ts` Replay Mode** | *No tuner required* | Local / External `.ts` file | Supports MHEG-5 DSM-CC carousel replay without a USB stick |

---

## Support the Author / 贊助作者

If this open-source MHEG-5 engine or the DTMB TV Player app helped you, consider buying me a coffee to support ongoing maintenance and broadcast standard research:

- **Ko-fi**: [https://ko-fi.com/joelammmmm](https://ko-fi.com/joelammmmm)

---

## License

This project is licensed under the **MIT License** — see [LICENSE](LICENSE) for details.
