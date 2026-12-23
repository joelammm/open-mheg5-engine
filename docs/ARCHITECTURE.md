# MHEG-5 Engine Technical Architecture

This document explains how the pure C99 MHEG-5 engine and DSM-CC Object Carousel receiver work together from raw 188-byte MPEG-TS packets to a rendered 720×576 interactive TV overlay.

---

## 1. Transport Layer: MPEG-TS → DSM-CC Object Carousel

1. **PMT Discovery**:
   In DVB / DTMB broadcasts, an interactive service advertises its DSM-CC Object Carousel in the channel's PMT with `stream_type = 0x0B` (DSM-CC U-N sections) or `0x0D` (DSM-CC sections).
2. **Section Reassembly (`SectionAssembler.java`)**:
   - Handles `pointer_field` on `PUSI=1` TS packets.
   - Performs authoritative PUSI resynchronization when packet loss or mid-stream tune-in leaves an incomplete phantom section, preventing stalled carousel cycles.
   - Fast-skips `0xFF` stuffing runs.
3. **DSM-CC Download Protocol (`DsmccCarousel.java`)**:
   - **Table `0x3B` (`MSG_DSI = 0x1001`)**: Extracts the `ServiceGateway` IOR (`moduleId` + `objectKey`).
   - **Table `0x3B` (`MSG_DII = 0x1002`)**: Extracts `downloadId`, `blockSize`, and the module table (`moduleId`, `moduleSize`, `moduleVersion`).
   - **Table `0x3C` (`MSG_DDB = 0x1003`)**: Collects individual blocks per module; resets stalled incomplete modules after 30s timeout.
4. **BIOP Parsing & Virtual File System**:
   - Automatically detects and inflates `zlib`-compressed modules (`0x78 0x9C`).
   - Parses `BIOP` messages (`srg`, `dir`, `fil`) with full `objectKey` resolution and cycle-detection (`visited` guard) to flatten the broadcast directory tree into a fast in-memory `Map<String, byte[]>` exposed via `DSM://`.

---

## 2. Core Engine: Pure C99 MHEG-5 VM (`c/`)

| Module | Responsibility |
| :--- | :--- |
| `mheg5_asn1.{h,c}` | Zero-copy ASN.1 DER TLV parser (universal & context-specific tags, definite & indefinite lengths). |
| `mheg5_objects.{h,c}` | MHEG-5 class hierarchy (`Application`, `Scene`, `Link`, `Variable`, `Text`, `Bitmap`, `Rectangle`, `EntryField`, `TokenGroup`, `ListGroup`, `ResidentProgram`, etc.). |
| `mheg5_actions.{h,c}` | Elementary action execution (`TransitionTo`, `Launch`, `Spawn`, `SetData`, `Run`, `Activate`, `Deactivate`, `SetPosition`, `SetSize`, `SetTimer`, `TestVariable`, `Call`, etc.) and resident programs (`:GSI`, `:GCD`, `:GSL`, `:SSU`, etc.). |
| `mheg5_events.{h,c}` | Synchronous/asynchronous event queue (`IsRunning`, `UserInput`, `TimerFired`, `TestEvent`, `EngineEvent`) and `LinkCondition` matching. |
| `mheg5_engine.{h,c}` | Single-threaded deterministic state machine (`create`, `boot`, `load_group`, `send_key`, `tick`, `destroy`), plus multi-service shared carousel routing (`set_service_info`, `set_service_routes`). |
| `mheg5_render.{h,c}` | Flattens visible active ingredients in Z-order into a platform-independent `m5draw_list_t` (`720×576` logical coordinates). |

---

## 3. Host Interface (`m5host_t`)

The C99 engine never performs OS I/O or UI rendering directly. Embedders implement 6 tiny callbacks in `m5host_t`:

- `read_file(path, buf, buf_size, &out_size)` — Reads `DSM://` / `ram://` files from the carousel VFS.
- `file_exists(path)` — Checks file presence in VFS.
- `list_dir(path, out, out_size)` — Optional directory listing for fallback scene discovery.
- `nvm_read` / `nvm_write` — Persistent non-volatile storage (`nvm://`).
- `log(level, msg)` — Diagnostic callback.
- `on_quit()` — Invoked when the MHEG-5 application executes `Quit`.

---

## 4. Android Rendering Layer (`android/`)

- **`mheg5_jni.c`**: Uses `JNI_OnLoad` + `RegisterNatives` (hidden visibility in Release builds) to bridge `Mheg5Engine.java` to the C99 core with zero global mutable state.
- **`MhegView.java`**: Scales the `720×576` draw-ops list onto any 16:9 / 4K / 1080p Android TV or mobile screen, decodes broadcast PNG/JPEG bitmaps, handles colour keys (`Red`/`Green`/`Yellow`/`Blue`), numeric entry fields, and loads custom HKSCS Traditional Chinese Gothic fonts.
