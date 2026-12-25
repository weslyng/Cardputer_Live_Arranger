# Cardputer Live Arranger v1.6.0 (初代 Cardputer 1.0 + SAM2695 + MicroFreak + SMK-37 Pro)
# Cardputer Live Arranger v1.6.0 (Original Cardputer 1.0 + SAM2695 + MicroFreak + SMK-37 Pro)

專為 **初代 M5Stack Cardputer (v1.0 / v1.1)** 設計的獨立 Live 伴奏工作站，採用 **Yamaha Genos2 段落狀態機＋FreeRTOS 高優先排程引擎**，無需電腦即可透過 **M5Stack Unit MIDI (U187 / SAM2695)** 同時驅動多軌伴奏音源與 **Arturia MicroFreak**，並透過 **BLE-MIDI（預設）或 USB-MIDI Host** 連接原廠韌體的 **M-VAVE SMK-37 Pro** 進行現場演奏。
*A standalone live accompaniment workstation designed for the **original M5Stack Cardputer (v1.0 / v1.1)**. It uses a **Yamaha Genos2-style section state machine + high-priority FreeRTOS scheduling engine** to drive multi-track backing sounds via the **M5Stack Unit MIDI (U187 / SAM2695)** and the **Arturia MicroFreak** at the same time — no computer needed — and connects to an **M-VAVE SMK-37 Pro** (stock firmware) over **BLE-MIDI (default) or USB-MIDI Host** for live performance.*

> [!TIP]
> **預編譯韌體下載（GitHub Actions 自動編譯 / Prebuilt Firmware）**：
> - **M5Launcher（MicroSD 載入 / App-only）**：[Cardputer_LiveArranger.bin](https://github.com/weslyng/Cardputer_Live_Arranger/releases/latest/download/Cardputer_LiveArranger.bin)
> - **USB 完整刷機（`0x0` / M5Burner / ESP Web Tools）**：[Cardputer_LiveArranger_merged.bin](https://github.com/weslyng/Cardputer_Live_Arranger/releases/latest/download/Cardputer_LiveArranger_merged.bin)
> - 所有歷史版本請見 [GitHub Releases](https://github.com/weslyng/Cardputer_Live_Arranger/releases)。

### v1.6.0 智慧 MIDI 曲風辨識、彈性段落分析、段落動態編曲與 20 款曲風庫
### v1.6.0 Smart MIDI Style Detection, Flexible Sectioning, Dynamic Arrangement & 20-Style Library
- **多維度 MIDI 曲風自動辨識（`Auto Sty: ON/OFF`）**：載入 `.mid` 時零額外記憶體同步掃描 **拍號 (`0xFF 0x58` 如 `6/8`、`3/4`)、Ch 10 鼓組指紋（四拍大鼓 / One-Drop / 三連音 / 鼓框 / Clap）、GM 樂器 Program Change、七和弦比例、小調比例、切分律動與 Bass 密度**，自動從 **20 款曲風**中評分套用最貼合原曲的伴奏，並在底部狀態列顯示原因標籤（如 `PNOBLD (SLOW)`、`SLW68 (6/8)`、`CITYPP (7TH+)`）；`Style Menu` 以 `R` 標註推薦曲風，且可於 `3:SET -> Auto Sty` 隨時開關（預設 `ON`，存 NVS）。
  *__Multi-feature MIDI style auto-detection (`Auto Sty: ON/OFF`)__: Pass-1 streaming now captures **time signatures (`6/8`, `3/4`), Ch 10 drum fingerprints (four-on-the-floor / one-drop / triplet / rim / clap), GM program families, 7th-chord & minor ratios, syncopation, and bass density** at zero heap cost to score all **20 styles** automatically on load. The status bar displays the matched style + reason (e.g. `PNOBLD (SLOW)`, `SLW68 (6/8)`), `Style Menu` marks the recommended style with `R`, and `3:SET -> Auto Sty` toggles auto-switching (default `ON`, saved to NVS).*
- **進階 `Verse / Pre-Chorus / Chorus / Outro` 彈性分段**：有 `Melody` 軌時改以 4 小節彈性樂句單元結合音域高峰、伴奏密度與和弦進行換段，精準識別 **4 小節導歌 (`Pre-Ch`) + 8 小節副歌 (`Chorus`)**；無 `Melody` 的 Chordify / 純和弦 `.mid` 亦會自動產出段落 Cue，全面支援轉段預告、`,`/`/` 跳轉與 `S-LP` 段落循環。
  *__Flexible `Verse / Pre-Chorus / Chorus / Outro` analysis__: melody-bearing MIDI files now slice into flexible 4-bar phrase units using pitch peaks, accompaniment density, and chord progression shifts to detect **4-bar Pre-Choruses + 8-bar Choruses**; melody-free / Chordify `.mid` files now also auto-generate `cues[]` for section previews, `,`/`/` jumping, and `S-LP` looping.*
- **段落驅動四軌動態編曲（Drum / Bass / Pad + `CC 11` 呼吸曲線）**：
  *__Section-driven 4-track dynamic arrangement (Drum / Bass / Pad + `CC 11` expression breathing)__:*
  - **Pad 平滑聲部導音＋跨小節連音**：以平均音高錨點折疊最近八度消除換和弦跳音，相同和弦跨小節延音最長 2 小節（190 ticks）不斷裂，並隨 `Intro / Pre-Ch / Chorus / Climax` 調整聲部厚薄。
    *__Smooth Pad voice-leading + legato sustain__: folds chord tones near a sliding pitch anchor to avoid jarring jumps, sustains repeated chords up to 2 bars (190 ticks) without re-attacking, and scales voicing density across sections.*
  - **Bass 前尾奏收斂與主副歌力度對比**：歌曲 `Intro` 前半與 `Outro` 自動簡化為乾淨長拍根音；拉開 `Verse A (-8)` → `Pre-Chorus (0)` → `Chorus (+6)` → `Climax (+10)` 力度落差。
    *__Bass Intro/Outro thinning & Verse→Chorus contrast__: thins to sustained roots during song Intro/Outro and widens dynamic punch from Verse A to Chorus/Climax.*
  - **鼓組過門與 SAM2695 `CC 11` Expression 曲線**：`Pre-Chorus -> Chorus` 自動打推進過門接 `Crash`、`Chorus -> Verse` 改用輕呼吸過門柔和落地，並僅對伴奏四軌發送 `CC 11`（不覆蓋推桿 `CC 7`、零串音隔離維持不變）。
    *__Smart drum transitions & `CC 11` breathing__: `Pre-Chorus → Chorus` builds into a beat-1 Crash while `Chorus → Verse` lands softly; gentle `CC 11` expression curves breathe across sections on backing channels only (preserving user `CC 7` faders and MicroFreak isolation).*
- **曲風庫擴充至 20 款（Flash `constexpr`，0 byte SRAM 增量）**：新增 **`15. PIANO BALLAD`**、**`16. ACOUSTIC POP`**、**`17. NEO-SOUL`**、**`18. SLOW ROCK 6/8`**、**`19. J-POP DRIVE`** 與 **`20. POP ROCK`**。
  *__Expanded to 20 styles (Flash `constexpr`, 0 bytes SRAM added)__: adds **`15. PIANO BALLAD`**, **`16. ACOUSTIC POP`**, **`17. NEO-SOUL`**, **`18. SLOW ROCK 6/8`**, **`19. J-POP DRIVE`**, and **`20. POP ROCK`**.*

### v1.5.3 DSP 音質修復、零漂移對拍、斜線和弦 Bass 與 GitHub Actions 自動編譯
### v1.5.3 Practice Synth DSP Fixes, Drift-Free Sync, Slash-Chord Bass & CI Auto-Build
- **內置喇叭練習引擎 (`spksynth`) 音質升級**：修復 ADSR 包絡線回跳造成的長音嗡嗡雜音並校正起音時間；修正 Pitch Bend 為標準 `±2` 半音；鈸類與牛鈴改採獨立 `phase2/inc2` 雙振盪器消除相位溢位爆音；修復開啟喇叭雙音提示音（C5 → G5）；聲部滿載時優先保護 Bass 與 Lead 不斷音。
  *__Built-in speaker synth (`spksynth`) DSP upgrade__: fixed the ADSR sawtooth buzz on sustained notes and calibrated attack times; fixed Pitch Bend scaling to standard `±2` semitones; gave metallic drums/cowbell an independent `phase2/inc2` oscillator to eliminate wrap clicks; fixed the two-tone C5→G5 chime; added priority voice stealing so Pad/Keys yield before Bass/Lead.*
- **排程精度、無鎖 UI 與舞台防呆**：將 UI 畫布繪製移出 `engine::lock()` 降低 MIDI Clock 抖動；SMF `.mid` 改以絕對時間量化消除切分和弦累積漂移；`Intro`/`Ending` 改採獨立拍指標不再覆寫歌曲進度；修復 `SPLIT` 模式移調一致性、三連音琶音重複音、SD 熱插拔重掃 (`SD.end()`) 與先放延音再 `All Notes Off`。
  *__Tighter timing, lock-free UI & stage safety__: moved canvas rendering out of `engine::lock()` to cut MIDI Clock jitter; switched SMF chord quantization to absolute time to eliminate cumulative syncopation drift; preserved song bar position across `Intro`/`Ending`; fixed `SPLIT` transpose consistency, triplet arpeggio duplicates, SD hot-swap rescan (`SD.end()`), and `CC 64` before `CC 123` on `All Notes Off`.*
- **斜線和弦轉位 Bass、Label 和弦音同步與手感微調**：解析並保留 `G/B`、`C/E`、`Dm7/G` 等斜線低音（舞台畫面同步顯示與移調，`stepBassTable` 依和弦根音算過門音避免撞音）；`CHORD_SRC_LABEL` 同步重建 Pad/Keys 和弦音；清理 `ARENA ROCK` Main C/D 鈸聲糊音；BPM 單按改為 **`±1`** 微調（`Fn` 維持 `±5`），並自動於 NVS 記憶上次使用的曲風。
  *__Slash-chord bass, label voicing sync & UX polish__: parses and preserves slash bass (`G/B`, `C/E`, `Dm7/G`) in Bass playback and live chord display (while keeping 3rd/5th/7th chord tones in-key); syncs `CHORD_SRC_LABEL` chord notes for Pad/Keys; cleaned up `ARENA ROCK` Main C/D cymbal wash; changed normal BPM step to **`±1`** (`Fn` stays `±5`) and persisted the selected style to NVS.*

### v1.5.2 Solo 模式與 `.mid` 導唱靜音優化＋內置喇叭練習模式
### v1.5.2 Solo Mode, `.mid` Guide-Melody Muting & Built-in Speaker Practice Mode
- **`[T]` 鍵 Solo 伴奏自動配置 (`FULL BAND` ↔ `MF ONLY` / `SAM SOLO` / `LAYER` / `SPLIT`)**：切入任一 Solo 模式時，自動靜音 `.mid` `Melody` 導唱軌與 `3:Keys` 繁複鋼琴和弦，僅保留 **`1:Drum` + `2:Bass` + `4:Pad`**（且於 Main A 自動補上柔和 Pad 襯底）；底部混音條同步升級為 5 軌顯示（含 **`G:MEL`**），可隨時再按 `1–4` 或 `G` / `Fn+5` 手動微調各軌靜音。
  *__`[T]` key auto Solo arrangement (`FULL BAND` ↔ `MF ONLY` / `SAM SOLO` / `LAYER` / `SPLIT`)__: entering any Solo mode automatically mutes the `.mid` `Melody` guide track and the busy `3:Keys` piano chords, keeping only **`1:Drum` + `2:Bass` + `4:Pad`** (with a soft Pad bed added in Main A). The bottom mixer bar now shows 5 tracks (incl. **`G:MEL`**); press `1–4` or `G` / `Fn+5` anytime to fine-tune mutes.*
- **SD `.mid` 低記憶體防重啟解析 (`v1.5.1`)**：改用 8-byte 壓縮音符暫存、`std::nothrow` 階梯配置與 `evts` 暫存緩衝複用，並於載入 SD `.mid` 瞬間自動暫釋 I2S DMA 與 BLE 掃描快取，徹底解決無 PSRAM 機型載入大型 MIDI 檔時堆積記憶體不足重啟問題。
  *__Low-memory, reboot-safe SD `.mid` parsing (`v1.5.1`)__: uses 8-byte packed note buffers, stepped `std::nothrow` allocation and reuse of the `evts` scratch buffer, and temporarily frees I2S DMA and BLE scan cache while loading, eliminating heap-exhaustion reboots when loading large MIDI files on boards without PSRAM.*
- **免接外設即時練琴**：按下 **`P`** 鍵（`1:LIVE` / `2:FILE`）或機頂實體 **`G0` 鍵（全分頁通用）**，即可一鍵開啟／關閉 **Cardputer 內置喇叭 (`NS4168` I2S)** 多軌即時合成引擎，頂部狀態列同步亮黃顯示 **`SPK`** 徽章。
  *__Practice without external gear__: press **`P`** (`1:LIVE` / `2:FILE`) or the top **`G0` button (any tab)** to toggle the multi-track real-time synth on the **Cardputer built-in speaker (`NS4168` I2S)**; the status bar shows a yellow **`SPK`** badge.*
- **獨立 Core 0 零抖動合成**：內置合成器與 `engineTask`（Core 1）完全解耦，支援鼓組（Kick / Snare / Hi-Hat / Tom / Crash / Ride / Cowbell）、小喇叭諧波強化 Bass、2-Op FM 電鋼琴、Pad 與導唱／主奏旋律；開機預設關閉 (`OFF`) 以確保上台演出時不漏音。
  *__Jitter-free synthesis on Core 0__: the built-in synth is fully decoupled from `engineTask` (Core 1). It supports drums (Kick / Snare / Hi-Hat / Tom / Crash / Ride / Cowbell), harmonically enhanced Bass for small speakers, 2-Op FM electric piano, Pad and guide/lead melody. It is `OFF` at boot so nothing leaks on stage.*
- **四段快速音量切換**：按 **`Fn + P`** 循環切換 `40% / 65% / 85% / 100%`（自動記憶於 NVS），亦可於 `3:SET -> Pract Spk` 調整。
  *__Four-step quick volume__: press **`Fn + P`** to cycle `40% / 65% / 85% / 100%` (saved to NVS), or adjust in `3:SET -> Pract Spk`.*

### v1.4 曲式序列與智慧分段升級
### v1.4 Song-Form Sequencing & Smart Sectioning
- **Melody 驅動曲式辨識 (`Intro / Verse / Chorus / Interlude / Outro`)**：讀取帶 Marker `.mid` 時直接對應 7 種段落角色；若載入無 Marker 但有 `Melody` 軌的 `.mid`，機上會自動分析主旋律密度與音高反推段落！
  *__Melody-driven form detection (`Intro / Verse / Chorus / Interlude / Outro`)__: `.mid` files with Markers map directly to 7 section roles; files without Markers but with a `Melody` track are analysed on-device (melody density and pitch) to infer sections!*
- **曲風專屬段落鼓組與進主歌提示過門 (`Cue -> Verse`)**：`Intro` 前段輕巧鋪陳、**最後 1 小節自動依所選 Style 打出整小節歌手進唱提示過門**；`Verse A` 維持簡潔乾淨（每 8 小節僅尾拍輕呼吸）；進入 `Chorus` 自動插入緊湊推進過門＋`Crash` 展開！
  *__Style-specific section drums & vocal cue fill (`Cue -> Verse`)__: the `Intro` starts light, and **its last bar plays a full-bar, style-matched cue fill for the singer**; `Verse A` stays clean (only a light breath on the last beat every 8 bars); entering `Chorus` inserts a driving fill + `Crash`!*
- **`Outro` 自動銜接 `Ending` 收尾**：非 Loop 的 `AUTO` 模式下，進入 `Outro` 會切換曲風收尾鼓組並於最後 3 小節自動進入 **3 小節 `Ending` 終止式＋Ritardando 漸慢停機**。
  *__`Outro` flows into `Ending`__: in non-loop `AUTO` mode, entering `Outro` switches to the style's closing drums and the last 3 bars automatically become a **3-bar `Ending` cadence + ritardando stop**.*
- **`1:LIVE` 段落轉折視覺預告**：距離下一段落剩餘 1 小節時，頂部段落膠囊亮橘反白提示 `>Verse A` / `>Chorus` / `>Outro`。
  *__`1:LIVE` section-change preview__: 1 bar before the next section, the top section pill turns orange/inverted showing `>Verse A` / `>Chorus` / `>Outro`.*

### v1.3 核心架構亮點
### v1.3 Core Architecture Highlights
- **FreeRTOS 高優先任務排程 (`engineTask`)＋Dirty Flag UI 降頻**：將 24 PPQN 伴奏排程與即時鍵盤輸入移至獨立任務並解耦 SPI 螢幕傳輸，徹底消除刷屏造成的 MIDI Clock 與鼓點抖動。
  *__High-priority FreeRTOS task (`engineTask`) + dirty-flag UI throttling__: the 24 PPQN scheduler and live key input run in a dedicated task decoupled from SPI display transfers, eliminating MIDI Clock and drum jitter caused by screen refreshes.*
- **雙模式自動分流 (`Chordify` vs `app.py` 伴奏檔)**：
  *__Dual-mode auto routing (`Chordify` vs `app.py` backing files)__:*
  - 檔名含 `chordify` 時沿用舊版音符反推和弦（NTT）＋全 14 曲風生成伴奏。
    *Filenames containing `chordify` use note-to-chord detection (NTT) + full 14-style generated accompaniment.*
  - 一般 `app.py` 匯出 `.mid` 則**直接讀取內嵌 `lyrics` 和弦標籤**（零誤判 `Em` / `Bm`）、**回放原曲 `Bass`＋`Chord`** 並搭配乾淨的**內建曲風鼓組＋Pad**（可按 `V` 一鍵切換原曲軌或全曲風）。
    *Regular `app.py`-exported `.mid` files **read embedded `lyrics` chord labels directly** (no `Em` / `Bm` mistakes), **play back the original `Bass` + `Chord`** with clean **built-in style drums + Pad** (press `V` to toggle original tracks vs full style).*
- **Ch 4 導唱旋律軌 (`G` 鍵)**：自動載入 `Melody` 導唱音軌至 SAM2695 Ch 4（可隨時按 `G` 一鍵開關，練唱時開啟、上台演唱時關閉）。
  *__Ch 4 guide melody track (`G` key)__: the `Melody` guide track is loaded to SAM2695 Ch 4 (press `G` to toggle — on for practice, off on stage).*
- **精簡曲風選單 (`S` 鍵)**：預設僅列 **6 款核心實用鼓組曲風**（一頁直接選定免捲動），選單內按 `A` 可切換全部 **14 款**曲風。
  *__Compact Style Menu (`S` key)__: shows **6 core styles** by default (one page, no scrolling); press `A` in the menu to show all **14** styles.*
- **歌曲自帶 Intro／段落跳轉／段落 Loop**：按 `I` 若歌曲內含 `Intro` Marker 則直接跳至歌曲前奏（無則走 4 小節合成前奏）；`,` / `/` 改為跳至上／下一段落 Marker；`L` 依序切換 `段落 Loop (S-LP)` → `4 小節 Loop (4-LP)` → `OFF`。
  *__Song Intro / section jump / section loop__: `I` jumps to the song's `Intro` Marker if present (otherwise plays a 4-bar generated intro); `,` / `/` jump to the previous / next section Marker; `L` cycles `Section Loop (S-LP)` → `4-Bar Loop (4-LP)` → `OFF`.*

> [!NOTE]
> 本專案為獨立資料夾 (`cardputer_LiveArranger`)，專對初代 Cardputer 鍵盤與 SD 腳位最佳化，與 `cardputer_Skiff` 完全分離互不影響。
> *This project lives in its own folder (`cardputer_LiveArranger`), optimised for the original Cardputer keyboard and SD pins, and is completely separate from `cardputer_Skiff`.*

---

## 1. 硬體接線與防呆設定 (Hardware Wiring)
## 1. Hardware Wiring & Safety Settings

```text
[SMK-37 Pro (原廠韌體 / stock firmware)]
   │  (預設：BLE-MIDI 無線連線，Cardputer USB-C 可空出接行動電源)
   │  (Default: wireless BLE-MIDI; Cardputer USB-C stays free for a power bank)
   │  (備援：雙頭 USB-C 直連 Cardputer，於 3:SET 或按 [H] 切換 USB Host)
   │  (Fallback: USB-C to USB-C into Cardputer; switch to USB Host in 3:SET or press [H])
   ▼
[初代 M5Stack Cardputer / Original Cardputer (v1.0 / v1.1)] ◄── MicroSD (/midi/*.mid 或/or /skiff/midi/*.mid)
   │
   │  Grove 線 / cable (TX=G2, RX=G1, 31250 bps)
   ▼
[M5Stack Unit MIDI (U187 / SAM2695)]  ★ 實體撥桿務必切至「Separate」模式！/ Switch MUST be set to "Separate"!
   ├──► 3.5mm Audio Out ──────────► 混音器 / 音箱 Mixer / Speaker (SAM2695: Drum / Bass / Keys / Pad)
   └──► 5-Pin DIN MIDI OUT ───────► [Arturia DIN → 3.5mm Type-B 轉接線 / adapter] ──► [MicroFreak MIDI IN]
                                                                                      └──► Audio Out → 混音器 / Mixer
```

### 必讀接線與設定重點
### Must-Read Wiring & Setup Notes
1. **Unit MIDI 撥桿切至 `Separate` 模式**：
   **Set the Unit MIDI switch to `Separate`:**
   - 在 `Separate` 模式下，Cardputer 由 Grove TX 送出的訊號會同時餵給內部 **SAM2695 晶片**與實體 **MIDI OUT 埠**。
     *In `Separate` mode, the signal from the Cardputer Grove TX feeds both the internal **SAM2695 chip** and the physical **MIDI OUT port**.*
2. **TRS 3.5mm 極性陷阱**：
   **TRS 3.5mm polarity trap:**
   - Unit MIDI 的 3.5mm MIDI 孔為 **Type-A**，但 Arturia MicroFreak 為 **Type-B**，切勿拿一般 3.5mm 音源線直接對插。
     *The Unit MIDI 3.5mm MIDI jack is **Type-A**, but the Arturia MicroFreak is **Type-B** — never connect them with a plain 3.5mm cable.*
   - 請使用 **Unit MIDI 的 5-Pin DIN MIDI OUT** 接標準 MIDI 線，再接上 **MicroFreak 盒裝附贈的 5-Pin DIN 轉 3.5mm (Type-B) 轉接線**連入 MicroFreak `MIDI IN`。
     *Use the **Unit MIDI 5-pin DIN MIDI OUT** with a standard MIDI cable, then the **5-pin DIN to 3.5mm (Type-B) adapter included with the MicroFreak** into its `MIDI IN`.*
3. **Arturia MicroFreak 本機設定 (`Utility`)**：
   **Arturia MicroFreak settings (`Utility`):**
   - `Utility > MIDI > Input Chan`：**設為 `16`**（與 Cardputer 預設 `MF16` 一致）
     *`Utility > MIDI > Input Chan`: **set to `16`** (matches the Cardputer default `MF16`)*
   - `Utility > Sync > Source`：**設為 `MIDI`**（讓 Arp / Sequencer / LFO 鎖定 Cardputer 發出的 `24 PPQN Clock` 與 `Start/Stop`）
     *`Utility > Sync > Source`: **set to `MIDI`** (so Arp / Sequencer / LFO lock to the Cardputer's `24 PPQN Clock` and `Start/Stop`)*
4. **零串音原理 (`CC 7 = 0`)**：
   **Zero-crosstalk principle (`CC 7 = 0`):**
   - Cardputer 開機與切換曲風時會自動對 `Ch 16`（及未用伴奏通道）發送 `CC 7 (Volume) = 0`，讓 SAM2695 在 `Ch 16` 完全靜音；而 MicroFreak 硬體不接受 `CC 7` 改變音量（由實體旋鈕控制），因此只有 MicroFreak 會響，SAM2695 不會疊音干擾！
     *At boot and on style changes, the Cardputer sends `CC 7 (Volume) = 0` on `Ch 16` (and unused backing channels), fully muting the SAM2695 there. The MicroFreak ignores `CC 7` (volume is a physical knob), so only the MicroFreak sounds — no SAM2695 doubling!*

---

## 2. Yamaha Genos2 自動伴奏系統與 20 種曲風
## 2. Yamaha Genos2-Style Auto Accompaniment & 20 Styles

- **無截斷 Chordify MIDI 伴奏引擎與和弦拍數提詞**：
  *__Untruncated Chordify MIDI engine & chord beat prompter__:*
  - 採用兩階段無 PSRAM SMF (`.mid` / `.midi`) 串流解析與 IOI 無累積漂移量化，最高支援 **256 小節（1024 拍）** 完整歌曲時間軸。
    *Two-pass, PSRAM-free SMF (`.mid` / `.midi`) streaming parser with drift-free IOI quantisation, supporting full songs up to **256 bars (1024 beats)**.*
  - `1:LIVE` 主畫面即時於**當前和弦右側**顯示**剩餘幾拍切換和弦**（例如 `8, 7, 6 ... 2, 1`，最後 2 拍轉黃、最後 1 拍轉紅提醒），並於右上方 **下一和弦右側**同步顯示該下一和弦的**持續總拍數**。
    *The `1:LIVE` screen shows the **beats remaining until the chord change to the right of the current chord** (e.g. `8, 7, 6 ... 2, 1`; yellow on the last 2 beats, red on the last beat), and the **total length in beats of the next chord** to the right of the NEXT chord.*
  - 自動同時掃描 SD 卡 `/midi`、`/skiff/midi` 與 `/` 根目錄，並內建 2 首免插卡 Demo 進行測試。
    *Automatically scans SD `/midi`, `/skiff/midi` and the `/` root, and includes 2 built-in demos for testing without a card.*

### 段落狀態機 (`Intro / Main A–D / Auto Fill-In / Break / Ending`)
### Section State Machine (`Intro / Main A–D / Auto Fill-In / Break / Ending`)
- **直接進歌 vs. 前奏啟動**：
  *__Start directly vs. start with intro__:*
  - 按 `Space`（或 `1:LIVE` 按 `Enter`）**預設直接從當前小節進歌，不跑前奏**。
    *`Space` (or `Enter` in `1:LIVE`) **starts directly from the current bar, with no intro**.*
  - 想從前奏進歌時，按 **`I`** 或敲 **SMK-37 Pro Pad 9 (`C1`)**，系統會先演奏 4 小節與主調吻合的前奏並逐軌鋪陳、第 4 小節走完盛大過門後無縫切入 `Bar 001`！
    *To start with an intro, press **`I`** or hit **SMK-37 Pro Pad 9 (`C1`)**: a 4-bar in-key intro builds up track by track, then a big fill in bar 4 leads seamlessly into `Bar 001`!*
- **`Main A / B / C / D` 四級張力演化＋`Auto Fill-In`**：
  *__`Main A / B / C / D` four energy levels + `Auto Fill-In`__:*
  - `Main A` (靜態留白主歌) → `Main B` (導歌／律動建立) → `Main C` (副歌展開) → `Main D` (緊湊高潮變奏)。
    *`Main A` (sparse verse) → `Main B` (pre-chorus / groove build) → `Main C` (chorus opens up) → `Main D` (intense climax variation).*
  - 跨段切換時於小節後半自動插入匹配張力的鼓組過門並於下一小節第 1 拍補 `Crash`；對同一段落再按／再敲一次即立即觸發過門加花。
    *Switching sections inserts an energy-matched drum fill in the second half of the bar plus a `Crash` on beat 1 of the next bar; pressing/hitting the same section again triggers a fill immediately.*
  - 預設開啟 **`AUTO` 四級曲式追蹤**（自動依 `.mid` 能量曲線切換 `A–D`）；手動按 `5–8` 或 Pad 1–4 接管後，按 `9` 可隨時交回 `AUTO`。
    *__`AUTO` form tracking__ is on by default (switches `A–D` following the `.mid` energy curve); after manual takeover with `5–8` or Pads 1–4, press `9` to return to `AUTO`.*
- **`Break`（1 小節 Tutti Stop-Time 急停留白）**：
  *__`Break` (1-bar tutti stop-time)__:*
  - 下一小節第 1 拍全團齊奏重擊後瞬間留白 3 拍讓 MicroFreak 獨奏，第 4 拍末搶拍過門炸回原段落。
    *The whole band hits beat 1 of the next bar, then rests 3 beats for a MicroFreak solo; a pickup fill at the end of beat 4 crashes back into the section.*
- **`Ending`（3 小節尾奏終止式 + Ritardando 漸慢停機）**：
  *__`Ending` (3-bar cadence + ritardando stop)__:*
  - 自動接 `IVmaj7 -> V7 -> I` 收尾並同步放慢 `MIDI Clock`，延音衰減後自動發送 `MIDI Stop (0xFC)` 停機。
    *Plays `IVmaj7 -> V7 -> I` while slowing the `MIDI Clock`, then sends `MIDI Stop (0xFC)` after the release decays.*

### 20 種內建風格清單（按 `S` 開啟 `Style Menu`，精選 6 款／按 `A` 展開全部 20 款）
### 20 Built-in Styles (press `S` for `Style Menu`; 6 quick picks, press `A` for all 20)
| 編號 No. | 風格名稱 Style | 音樂與鼓組特色 Character | 編號 No. | 風格名稱 Style | 音樂與鼓組特色 Character |
| :---: | :--- | :--- | :---: | :--- | :--- |
| `01` | **CITY POP** | 80s 都會 16 分搖擺＋Slap Bass＋DX EP＋Tambourine<br>*80s urban 16th swing + slap bass + DX EP + tambourine* | `11` | **BLUES SHUFFLE** | 8T 藍調三連音 Shuffle＋行走藍調音階 Bass<br>*Triplet blues shuffle + walking blues-scale bass* |
| `02` | **8-BEAT POP** | 現代 8 分流行＋鋼琴／琶音遞進<br>*Modern 8-beat pop + piano / arpeggio build* | `12` | **SYNTHWAVE** | TR-808 鼓組＋16 分滾動 Synth Bass＋84 合成器浪潮<br>*TR-808 kit + rolling 16th synth bass + '84 synth vibe* |
| `03` | **16-BEAT BALLAD** | R&B 抒情慢歌＋16 分 Shaker＋Fretless Bass<br>*R&B ballad + 16th shaker + fretless bass* | `13` | **TECHNO 909** | 909 四四拍推進＋16 分漸強 Snare Build-up Roll<br>*909 four-on-the-floor + 16th snare build-up roll* |
| `04` | **ARENA ROCK** | 強勁 Power Kit＋Picked Bass＋Rock Organ<br>*Big power kit + picked bass + rock organ* | `14` | **DRUM & BASS** | Two-Step / Amen Breakbeat 碎拍＋Reese/Rolling Bass<br>*Two-step / Amen breakbeat + Reese / rolling bass* |
| `05` | **NU-DISCO** | 四四拍反拍開鈸＋八度跳躍 Funky Bass<br>*Four-on-the-floor, off-beat open hats + octave funky bass* | `15` | **PIANO BALLAD** *(新)* | 抒情鋼琴慢歌＋Fretless Bass＋副歌弦樂展開<br>*Expressive piano ballad + fretless bass + lush strings* |
| `06` | **FUNK 16** | Ghost-note 碎拍小鼓＋Clav/Rhodes 切分<br>*Ghost-note snare + syncopated clav/Rhodes* | `16` | **ACOUSTIC POP** *(新)* | 鋼弦木吉他刷弦＋Cajon 風格節奏＋溫暖 Pad<br>*Steel acoustic strum + cajon-style groove + warm pad* |
| `07` | **BOSSA NOVA** | Bossa Clave 鼓框＋16 分 Shaker＋Nylon Gtr<br>*Bossa clave rim + 16th shaker + nylon guitar* | `17` | **NEO-SOUL** *(新)* | 16 分搖擺現代 R&B / Lo-Fi＋Rhodes EP＋切分 Clap<br>*16th-swing modern R&B / Lo-Fi + Rhodes EP + clap pocket* |
| `08` | **REGGAE** | `A/B` 經典 One-Drop (`C/D` Steppers)＋Skank Chop<br>*Classic one-drop on `A/B` (steppers on `C/D`) + skank chops* | `18` | **SLOW ROCK 6/8** *(新)* | 經典 6/8 三連音抒情慢搖滾＋鋼琴與弦樂襯底<br>*Classic 6/8 triplet slow rock + piano & strings* |
| `09` | **COUNTRY** | `A` Boom-Chick (`B–D` Train Beat 小鼓刷奏)<br>*Boom-chick on `A` (train-beat snare on `B–D`)* | `19` | **J-POP DRIVE** *(新)* | 日系／動漫疾走流行＋亮鋼琴＋8 分推進 Bass＋鈴鼓<br>*Up-tempo J-Pop/anime drive + bright piano + 8th bass* |
| `10` | **JAZZ SWING** | 8T 三連音 Spang-a-lang Ride＋Walking Bass<br>*Triplet spang-a-lang ride + walking bass* | `20` | **POP ROCK** *(新)* | 現代樂團流行搖滾＋清音電吉他＋主歌 Hat / 副歌 Ride<br>*Modern band pop rock + clean guitar + verse hat / chorus ride* |

---

## 3. SMK-37 Pro 推桿混音與 Ch 10 打擊墊遙控
## 3. SMK-37 Pro Fader Mixing & Ch 10 Pad Remote

- **四推桿即時混音 (`Ch 1: CC 64–67`)**：
  *__Four-fader live mixing (`Ch 1: CC 64–67`)__:*
  - 推桿 1–4 即時控制 SAM2695 的 **`1:Drum (Ch 10)`、`2:Bass (Ch 2)`、`3:Keys (Ch 1)`、`4:Pad (Ch 3)`** 音量，同時防止 `CC 64` 誤觸 MicroFreak 延音。
    *Faders 1–4 control SAM2695 volume for **`1:Drum (Ch 10)`, `2:Bass (Ch 2)`, `3:Keys (Ch 1)`, `4:Pad (Ch 3)`**, and stop `CC 64` from accidentally triggering MicroFreak sustain.*
  - 若需使用實體延音踏板，可將鍵盤改設為 `Ch 2`（`Ch 2 CC 64` 正常轉發為 Sustain），或於 `3:SET -> Fader CC` 關閉。
    *To use a real sustain pedal, set the keyboard to `Ch 2` (`Ch 2 CC 64` is forwarded as sustain), or disable it in `3:SET -> Fader CC`.*
- **八打擊墊段落遙控 (`Ch 10`，預設開啟，可於 `3:SET -> Pad Ctrl` 開關)**：
  *__Eight-pad section remote (`Ch 10`, on by default, toggle in `3:SET -> Pad Ctrl`)__:*
  - **Pad 9 (`C1`)**：`Intro + Start`
    *__Pad 9 (`C1`)__: `Intro + Start`*
  - **Pad 10 (`C#1`)**：`Break`（1 小節急停留白）
    *__Pad 10 (`C#1`)__: `Break` (1-bar stop-time)*
  - **Pad 11 (`D1`)**：`4-Bar Loop`（開／關 4 小節無限循環）
    *__Pad 11 (`D1`)__: `4-Bar Loop` (toggle endless 4-bar loop)*
  - **Pad 12 (`D#1`)**：`Ending`（尾奏漸慢並自動停機）
    *__Pad 12 (`D#1`)__: `Ending` (ritardando ending, then auto stop)*
  - **Pad 1–4 (`E1 / F1 / F#1 / G1`)**：切換 `Main A / Main B / Main C / Main D`（含自動過門；同段再敲一次＝立即過門）
    *__Pads 1–4 (`E1 / F1 / F#1 / G1`)__: switch `Main A / B / C / D` (with auto fill; hit the same one again = instant fill)*

---

## 4. Cardputer 本體按鍵速查表 (Live Controls)
## 4. Cardputer Key Reference (Live Controls)

| 按鍵 Key | 作用範圍 Scope | 功能說明 Function |
| :--- | :--- | :--- |
| `Tab` / `` ` `` / `Fn + ,` / `Fn + /` | 全域 Global | 切換分頁：`1:LIVE` ↔ `2:FILE` ↔ `3:SET`<br>*Switch tabs: `1:LIVE` ↔ `2:FILE` ↔ `3:SET`* |
| `Space`（或 `1:LIVE` 按 `Enter`） / (or `Enter` in `1:LIVE`) | 全域 / LIVE Global / LIVE | 播放 / 停止伴奏（**直接從當前小節進歌**，同步送出 MIDI Clock）<br>*Play / stop (**starts from the current bar**, sends MIDI Clock)* |
| **`;`** / **`.`** / `0` | `1:LIVE` | **升調 `+1`** / **降調 `-1`** / 移調歸零 (`-12..+12`)<br>*__Transpose up `+1`__ / __down `-1`__ / reset (`-12..+12`)* |
| `,` / `/` | `1:LIVE` | 跳至上一個 / 下一個段落 Marker（無 Marker 時跳 +-4 小節）<br>*Jump to previous / next section Marker (±4 bars if none)* |
| `-` / `=`（單按 `±1`，搭配 `Fn` 步進 `±5`） / (`±1`, `Fn` = `±5`) | `1:LIVE` | 調整 BPM 速度 (`40..240`)<br>*Adjust BPM (`40..240`)* |
| `1` / `2` / `3` / `4` | `1:LIVE` | 即時靜音切換：`1:Drum` / `2:Bass` / `3:Keys` / `4:Pad`<br>*Toggle mute: `1:Drum` / `2:Bass` / `3:Keys` / `4:Pad`* |
| `G` 或/or `Fn + 5` | `1:LIVE` | 即時靜音切換：`G:MEL`（Ch 4 `.mid` 導唱旋律軌）<br>*Toggle mute: `G:MEL` (Ch 4 `.mid` guide melody)* |
| **`5` / `6` / `7` / `8`** | `1:LIVE` | 切換 **`Main A` / `Main B` / `Main C` / `Main D`**（含自動過門）<br>*Switch __`Main A` / `B` / `C` / `D`__ (with auto fill)* |
| **`9`** | `1:LIVE` | 切回 **`AUTO`** 自動曲式能量跟隨<br>*Return to __`AUTO`__ energy-following form* |
| **`I`** | `1:LIVE` | **`Intro + Start`**（帶 4 小節前奏啟動或切入間奏）<br>*__`Intro + Start`__ (start with 4-bar intro or cut to interlude)* |
| **`B`** 或/or **`K`** | `1:LIVE` | **`Break`**（1 小節 Tutti 急停留白）<br>*__`Break`__ (1-bar tutti stop)* |
| **`E`** | `1:LIVE` | **`Ending`**（尾奏終止式漸慢並自動停機）<br>*__`Ending`__ (cadence with ritardando, then auto stop)* |
| **`F`** | `1:LIVE` | 手動預約本小節過門 (`FILL-IN`)<br>*Queue a fill for this bar (`FILL-IN`)* |
| **`P`** / **機頂 `G0`** / **top `G0`** | `LIVE/FILE` / 全域 Global | **一鍵開啟／關閉內置喇叭練習模式**（頂部亮黃顯示 `SPK`；開機預設關閉）<br>*__Toggle built-in speaker practice mode__ (yellow `SPK` badge; off at boot)* |
| **`Fn + P`** | 全域 Global | 循環切換內置喇叭練習音量（`40% / 65% / 85% / 100%`）<br>*Cycle practice speaker volume (`40% / 65% / 85% / 100%`)* |
| **`S`** | `1:LIVE` | 開啟 **Style Menu**（`;`/`.` 選擇，`A` 切換精選 6 款／全部 20 款，`R` 標記推薦曲風，`Enter` 套用）<br>*Open __Style Menu__ (`;`/`.` select, `A` toggles 6 quick / all 20, `R` marks recommended, `Enter` apply)* |
| **`G`** | `1:LIVE` | 一鍵開關 **Ch 4 導唱旋律軌** (`G:MEL` / 同 `Fn + 5`)<br>*Toggle __Ch 4 guide melody__ (`G:MEL` / same as `Fn + 5`)* |
| **`V`** | `1:LIVE` | 切換 **原曲 Bass+Chord＋曲風鼓組** ↔ **全曲風生成**<br>*Toggle __original Bass+Chord + style drums__ ↔ __fully generated style__* |
| `D` / `M` | `1:LIVE` | 切換 Keys 模式 (`AUTO / 1/16 / 1/8 / 1/4 / COMP`) / 琶音方向<br>*Keys mode (`AUTO / 1/16 / 1/8 / 1/4 / COMP`) / arpeggio direction* |
| **`T`** | `1:LIVE` | 切換 **`FULL BAND` (全編制)** ↔ **Solo (`MF ONLY / SAM SOLO / LAYER / SPLIT`：保留 Drum+Bass+Pad，自動靜音 Melody 與 Keys)**<br>*Toggle __`FULL BAND`__ ↔ __Solo (`MF ONLY / SAM SOLO / LAYER / SPLIT`: keeps Drum+Bass+Pad, auto-mutes Melody and Keys)__* |
| `L` | `1:LIVE` | 循環切換 **整個段落 Loop (`S-LP`)** / **4 小節 Loop (`4-LP`)** / **OFF**<br>*Cycle __Section Loop (`S-LP`)__ / __4-Bar Loop (`4-LP`)__ / __OFF__* |
| `C` / `H` / `O` | 全域 Global | BLE 重掃 / 切換 USB-MIDI Host / 旋轉螢幕 180°<br>*BLE rescan / toggle USB-MIDI Host / rotate screen 180°* |
| `Del` / `Fn+Esc` | `1:LIVE` | MIDI Panic 緊急全消音<br>*MIDI Panic (all notes off)* |
| `;` / `.`、`Enter`、`R` | `2:FILE` | 選歌捲動、載入曲目、重新掃描 SD 卡<br>*Scroll songs, load song, rescan SD card* |
| `;` / `.`、`,` / `/`、`P` | `3:SET` | 調整設定（含 `Auto Sty`、`Pract Spk`、`Fader CC`、`Pad Ctrl`）；按 `P` 發送測試音<br>*Adjust settings (incl. `Auto Sty`, `Pract Spk`, `Fader CC`, `Pad Ctrl`); `P` sends a test tone* |

---

## 5. 編譯環境設定 (Build Setup)
## 5. Build Setup

- **開發板 (Board)**：`M5Cardputer` (`esp32:esp32:m5stack_cardputer`)
  *__Board__: `M5Cardputer` (`esp32:esp32:m5stack_cardputer`)*
- **ESP32 Core**：`3.3.12`
  *__ESP32 Core__: `3.3.12`*
- **USB Mode**：`Hardware CDC and JTAG` (`ARDUINO_USB_MODE=1`)
  *__USB Mode__: `Hardware CDC and JTAG` (`ARDUINO_USB_MODE=1`)*
- **USB CDC On Boot**：`Enabled` (`ARDUINO_USB_CDC_ON_BOOT=1`)
  *__USB CDC On Boot__: `Enabled` (`ARDUINO_USB_CDC_ON_BOOT=1`)*
- **Flash Size / Partition**：`8MB` / `default_8MB`
  *__Flash Size / Partition__: `8MB` / `default_8MB`*

```powershell
# 注意：arduino-cli 要求資料夾名稱與主 .ino 同名 (cardputer_LiveArranger)
# 若直接 clone 本倉庫 (Cardputer_Live_Arranger)，請先複製至同名資料夾或於 CI 自動編譯
arduino-cli compile --fqbn esp32:esp32:m5stack_cardputer:USBMode=hwcdc,CDCOnBoot=cdc,FlashSize=8M,PartitionScheme=default_8MB --output-dir build cardputer_LiveArranger
```

- **GitHub Actions 自動編譯與發版**：每次推送至 `main` 或建立 PR 時，[build-firmware.yml](.github/workflows/build-firmware.yml) 會自動編譯並上傳 `.bin` Artifact；推送版本標籤（例如 `git tag v1.5.3 && git push --tags`）即自動建立 **GitHub Release** 與可燒錄檔案。
  *__GitHub Actions CI/CD__: every push to `main` or PR automatically builds and uploads `.bin` artifacts via [build-firmware.yml](.github/workflows/build-firmware.yml); pushing a version tag (e.g. `v1.5.3`) automatically publishes a **GitHub Release** with both `.bin` binaries.*

---

## 6. 授權條款 (License)
## 6. License

- 本專案採用 **非商業使用授權**：個人、學習、研究與非營利用途可免費使用、修改與分享（須保留署名）。
  *This project uses a __non-commercial license__: free to use, modify and share for personal, educational, research and non-profit purposes (attribution required).*
- **任何商業用途須事先取得作者書面同意**，聯絡：weslyng@gmail.com
  *__Any commercial use requires prior written permission from the author__. Contact: weslyng@gmail.com*
- 完整條款請見 [LICENSE](LICENSE)。
  *See [LICENSE](LICENSE) for the full terms.*

Copyright (c) 2026 weslyng. All rights reserved.
