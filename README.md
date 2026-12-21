# Cardputer Live Arranger v1.5.2 (初代 Cardputer + SAM2695 + MicroFreak + SMK-37 Pro)

專為 **初代 M5Stack Cardputer (v1.0 / v1.1)** 設計的獨立 Live 伴奏工作站，採用 **Yamaha Genos2 段落狀態機＋FreeRTOS 高優先排程引擎**，無需電腦即可透過 **M5Stack Unit MIDI (U187 / SAM2695)** 同時驅動多軌伴奏音源與 **Arturia MicroFreak**，並透過 **BLE-MIDI（預設）或 USB-MIDI Host** 連接原廠韌體的 **M-VAVE SMK-37 Pro** 進行現場演奏。

### v1.5.2 Solo 模式與 `.mid` 導唱靜音優化＋內置喇叭練習模式
- **`[T]` 鍵 Solo 伴奏自動配置 (`FULL BAND` ↔ `MF ONLY` / `SAM SOLO` / `LAYER` / `SPLIT`)**：切入任一 Solo 模式時，自動靜音 `.mid` `Melody` 導唱軌與 `3:Keys` 繁複鋼琴和弦，僅保留 **`1:Drum` + `2:Bass` + `4:Pad`**（且於 Main A 自動補上柔和 Pad 襯底）；底部混音條同步升級為 5 軌顯示（含 **`G:MEL`**），可隨時再按 `1–4` 或 `G` / `Fn+5` 手動微調各軌靜音。
- **SD `.mid` 低記憶體防重啟解析 (`v1.5.1`)**：改用 8-byte 壓縮音符暫存、`std::nothrow` 階梯配置與 `evts` 暫存緩衝複用，並於載入 SD `.mid` 瞬間自動暫釋 I2S DMA 與 BLE 掃描快取，徹底解決無 PSRAM 機型載入大型 MIDI 檔時堆積記憶體不足重啟問題。
- **免接外設即時練琴**：按下 **`P`** 鍵（`1:LIVE` / `2:FILE`）或機頂實體 **`G0` 鍵（全分頁通用）**，即可一鍵開啟／關閉 **Cardputer 內置喇叭 (`NS4168` I2S)** 多軌即時合成引擎，頂部狀態列同步亮黃顯示 **`SPK`** 徽章。
- **獨立 Core 0 零抖動合成**：內置合成器與 `engineTask`（Core 1）完全解耦，支援鼓組（Kick / Snare / Hi-Hat / Tom / Crash / Ride / Cowbell）、小喇叭諧波強化 Bass、2-Op FM 電鋼琴、Pad 與導唱／主奏旋律；開機預設關閉 (`OFF`) 以確保上台演出時不漏音。
- **四段快速音量切換**：按 **`Fn + P`** 循環切換 `40% / 65% / 85% / 100%`（自動記憶於 NVS），亦可於 `3:SET -> Pract Spk` 調整。

### v1.4 曲式序列與智慧分段升級
- **Melody 驅動曲式辨識 (`Intro / Verse / Chorus / Interlude / Outro`)**：讀取帶 Marker `.mid` 時直接對應 7 種段落角色；若載入無 Marker 但有 `Melody` 軌的 `.mid`，機上會自動分析主旋律密度與音高反推段落！
- **曲風專屬段落鼓組與進主歌提示過門 (`Cue -> Verse`)**：`Intro` 前段輕巧鋪陳、**最後 1 小節自動依所選 Style 打出整小節歌手進唱提示過門**；`Verse A` 維持簡潔乾淨（每 8 小節僅尾拍輕呼吸）；進入 `Chorus` 自動插入緊湊推進過門＋`Crash` 展開！
- **`Outro` 自動銜接 `Ending` 收尾**：非 Loop 的 `AUTO` 模式下，進入 `Outro` 會切換曲風收尾鼓組並於最後 3 小節自動進入 **3 小節 `Ending` 終止式＋Ritardando 漸慢停機**。
- **`1:LIVE` 段落轉折視覺預告**：距離下一段落剩餘 1 小節時，頂部段落膠囊亮橘反白提示 `>Verse A` / `>Chorus` / `>Outro`。

### v1.3 核心架構亮點
- **FreeRTOS 高優先任務排程 (`engineTask`)＋Dirty Flag UI 降頻**：將 24 PPQN 伴奏排程與即時鍵盤輸入移至獨立任務並解耦 SPI 螢幕傳輸，徹底消除刷屏造成的 MIDI Clock 與鼓點抖動。
- **雙模式自動分流 (`Chordify` vs `app.py` 伴奏檔)**：
  - 檔名含 `chordify` 時沿用舊版音符反推和弦（NTT）＋全 14 曲風生成伴奏。
  - 一般 `app.py` 匯出 `.mid` 則**直接讀取內嵌 `lyrics` 和弦標籤**（零誤判 `Em` / `Bm`）、**回放原曲 `Bass`＋`Chord`** 並搭配乾淨的**內建曲風鼓組＋Pad**（可按 `V` 一鍵切換原曲軌或全曲風）。
- **Ch 4 導唱旋律軌 (`G` 鍵)**：自動載入 `Melody` 導唱音軌至 SAM2695 Ch 4（可隨時按 `G` 一鍵開關，練唱時開啟、上台演唱時關閉）。
- **精簡曲風選單 (`S` 鍵)**：預設僅列 **6 款核心實用鼓組曲風**（一頁直接選定免捲動），選單內按 `A` 可切換全部 **14 款**曲風。
- **歌曲自帶 Intro／段落跳轉／段落 Loop**：按 `I` 若歌曲內含 `Intro` Marker 則直接跳至歌曲前奏（無則走 4 小節合成前奏）；`,` / `/` 改為跳至上／下一段落 Marker；`L` 依序切換 `段落 Loop (S-LP)` → `4 小節 Loop (4-LP)` → `OFF`。

> [!NOTE]
> 本專案為獨立資料夾 (`cardputer_LiveArranger`)，專對初代 Cardputer 鍵盤與 SD 腳位最佳化，與 `cardputer_Skiff` 完全分離互不影響。

---

## 1. 硬體接線與防呆設定 (Hardware Wiring)

```text
[SMK-37 Pro (原廠韌體)]
   │  (預設：BLE-MIDI 無線連線，Cardputer USB-C 可空出接行動電源)
   │  (備援：雙頭 USB-C 直連 Cardputer，於 3:SET 或按 [H] 切換 USB Host)
   ▼
[初代 M5Stack Cardputer (v1.0 / v1.1)] ◄── MicroSD 卡 (/midi/*.mid 或 /skiff/midi/*.mid)
   │
   │  Grove 線 (TX=G2, RX=G1, 31250 bps)
   ▼
[M5Stack Unit MIDI (U187 / SAM2695)]  ★ 實體撥桿務必切至「Separate」模式！
   ├──► 3.5mm Audio Out ──────────► 混音器 / 音箱 (SAM2695 四軌伴奏：Drum / Bass / Keys / Pad)
   └──► 5-Pin DIN MIDI OUT ───────► [Arturia 原廠 DIN 轉 3.5mm Type-B 轉接線] ──► [MicroFreak MIDI IN]
                                                                                     └──► Audio Out 進混音器
```

### 必讀接線與設定重點
1. **Unit MIDI 撥桿切至 `Separate` 模式**：
   - 在 `Separate` 模式下，Cardputer 由 Grove TX 送出的訊號會同時餵給內部 **SAM2695 晶片**與實體 **MIDI OUT 埠**。
2. **TRS 3.5mm 極性陷阱**：
   - Unit MIDI 的 3.5mm MIDI 孔為 **Type-A**，但 Arturia MicroFreak 為 **Type-B**，切勿拿一般 3.5mm 音源線直接對插。
   - 請使用 **Unit MIDI 的 5-Pin DIN MIDI OUT** 接標準 MIDI 線，再接上 **MicroFreak 盒裝附贈的 5-Pin DIN 轉 3.5mm (Type-B) 轉接線**連入 MicroFreak `MIDI IN`。
3. **Arturia MicroFreak 本機設定 (`Utility`)**：
   - `Utility > MIDI > Input Chan`：**設為 `16`**（與 Cardputer 預設 `MF16` 一致）
   - `Utility > Sync > Source`：**設為 `MIDI`**（讓 Arp / Sequencer / LFO 鎖定 Cardputer 發出的 `24 PPQN Clock` 與 `Start/Stop`）
4. **零串音原理 (`CC 7 = 0`)**：
   - Cardputer 開機與切換曲風時會自動對 `Ch 16`（及未用伴奏通道）發送 `CC 7 (Volume) = 0`，讓 SAM2695 在 `Ch 16` 完全靜音；而 MicroFreak 硬體不接受 `CC 7` 改變音量（由實體旋鈕控制），因此只有 MicroFreak 會響，SAM2695 不會疊音干擾！

---

## 2. Yamaha Genos2 自動伴奏系統與 14 種曲風

- **無截斷 Chordify MIDI 伴奏引擎與和弦拍數提詞**：
  - 採用兩階段無 PSRAM SMF (`.mid` / `.midi`) 串流解析與 IOI 無累積漂移量化，最高支援 **256 小節（1024 拍）** 完整歌曲時間軸。
  - `1:LIVE` 主畫面即時於**當前和弦右側**顯示**剩餘幾拍切換和弦**（例如 `8, 7, 6 ... 2, 1`，最後 2 拍轉黃、最後 1 拍轉紅提醒），並於右上方 **下一和弦右側**同步顯示該下一和弦的**持續總拍數**。
  - 自動同時掃描 SD 卡 `/midi`、`/skiff/midi` 與 `/` 根目錄，並內建 2 首免插卡 Demo 進行測試。

### 段落狀態機 (`Intro / Main A–D / Auto Fill-In / Break / Ending`)
- **直接進歌 vs. 前奏啟動**：
  - 按 `Space`（或 `1:LIVE` 按 `Enter`）**預設直接從當前小節進歌，不跑前奏**。
  - 想從前奏進歌時，按 **`I`** 或敲 **SMK-37 Pro Pad 9 (`C1`)**，系統會先演奏 4 小節與主調吻合的前奏並逐軌鋪陳、第 4 小節走完盛大過門後無縫切入 `Bar 001`！
- **`Main A / B / C / D` 四級張力演化＋`Auto Fill-In`**：
  - `Main A` (靜態留白主歌) → `Main B` (律動建立) → `Main C` (副歌展開) → `Main D` (緊湊高潮變奏)。
  - 跨段切換時於小節後半自動插入匹配張力的鼓組過門並於下一小節第 1 拍補 `Crash`；對同一段落再按／再敲一次即立即觸發過門加花。
  - 預設開啟 **`AUTO` 四級曲式追蹤**（自動依 `.mid` 能量曲線切換 `A–D`）；手動按 `5–8` 或 Pad 1–4 接管後，按 `9` 可隨時交回 `AUTO`。
- **`Break`（1 小節 Tutti Stop-Time 急停留白）**：
  - 下一小節第 1 拍全團齊奏重擊後瞬間留白 3 拍讓 MicroFreak 獨奏，第 4 拍末搶拍過門炸回原段落。
- **`Ending`（3 小節尾奏終止式 + Ritardando 漸慢停機）**：
  - 自動接 `IVmaj7 -> V7 -> I` 收尾並同步放慢 `MIDI Clock`，延音衰減後自動發送 `MIDI Stop (0xFC)` 停機。

### 14 種內建風格清單（按 `S` 開啟 `Style Menu`，預設 `01. CITY POP`）
| 編號 | 風格名稱 | 音樂與鼓組特色 | 編號 | 風格名稱 | 音樂與鼓組特色 |
| :---: | :--- | :--- | :---: | :--- | :--- |
| `01` | **CITY POP** *(預設)* | 80s 都會 16 分搖擺＋Slap Bass＋DX EP＋Tambourine | `08` | **REGGAE** | `A/B` 經典 One-Drop (`C/D` Steppers)＋Skank Chop |
| `02` | **8-BEAT POP** | 現代 8 分流行＋鋼琴／琶音遞進 | `09` | **COUNTRY** | `A` Boom-Chick (`B–D` Train Beat 小鼓刷奏) |
| `03` | **16-BEAT BALLAD** | R&B 抒情慢歌＋16 分 Shaker＋Fretless Bass | `10` | **JAZZ SWING** | 8T 三連音 Spang-a-lang Ride＋Walking Bass |
| `04` | **ARENA ROCK** | 強勁 Power Kit＋Picked Bass＋Rock Organ | `11` | **BLUES SHUFFLE** | 8T 藍調三連音 Shuffle＋行走藍調音階 Bass |
| `05` | **NU-DISCO** | 四四拍反拍開鈸＋八度跳躍 Funky Bass | `12` | **SYNTHWAVE** | TR-808 鼓組＋16 分滾動 Synth Bass＋84 合成器浪潮 |
| `06` | **FUNK 16** | Ghost-note 碎拍小鼓＋Clav/Rhodes 切分 | `13` | **TECHNO 909** | 909 四四拍推進＋16 分漸強 Snare Build-up Roll |
| `07` | **BOSSA NOVA** | Bossa Clave 鼓框＋16 分 Shaker＋Nylon Gtr | `14` | **DRUM & BASS** | Two-Step / Amen Breakbeat 碎拍＋Reese/Rolling Bass |

---

## 3. SMK-37 Pro 推桿混音與 Ch 10 打擊墊遙控

- **四推桿即時混音 (`Ch 1: CC 64–67`)**：
  - 推桿 1–4 即時控制 SAM2695 的 **`1:Drum (Ch 10)`、`2:Bass (Ch 2)`、`3:Keys (Ch 1)`、`4:Pad (Ch 3)`** 音量，同時防止 `CC 64` 誤觸 MicroFreak 延音。
  - 若需使用實體延音踏板，可將鍵盤改設為 `Ch 2`（`Ch 2 CC 64` 正常轉發為 Sustain），或於 `3:SET -> Fader CC` 關閉。
- **八打擊墊段落遙控 (`Ch 10`，預設開啟，可於 `3:SET -> Pad Ctrl` 開關)**：
  - **Pad 9 (`C1`)**：`Intro + Start`
  - **Pad 10 (`C#1`)**：`Break`（1 小節急停留白）
  - **Pad 11 (`D1`)**：`4-Bar Loop`（開／關 4 小節無限循環）
  - **Pad 12 (`D#1`)**：`Ending`（尾奏漸慢並自動停機）
  - **Pad 1–4 (`E1 / F1 / F#1 / G1`)**：切換 `Main A / Main B / Main C / Main D`（含自動過門；同段再敲一次＝立即過門）

---

## 4. Cardputer 本體按鍵速查表 (Live Controls)

| 按鍵 | 作用範圍 | 功能說明 |
| :--- | :--- | :--- |
| `Tab` / `` ` `` / `Fn + ,` / `Fn + /` | 全域 | 切換分頁：`1:LIVE` ↔ `2:FILE` ↔ `3:SET` |
| `Space`（或 `1:LIVE` 按 `Enter`） | 全域 / LIVE | 播放 / 停止伴奏（**直接從當前小節進歌**，同步送出 MIDI Clock） |
| **`;`** / **`.`** / `0` | `1:LIVE` | **升調 `+1`** / **降調 `-1`** / 移調歸零 (`-12..+12`) |
| `,` / `/` | `1:LIVE` | 跳至上一個 / 下一個段落 Marker（無 Marker 時跳 +-4 小節） |
| `-` / `=`（搭配 `Fn` 步進 `±5`） | `1:LIVE` | 調整 BPM 速度 (`40..240`) |
| `1` / `2` / `3` / `4` | `1:LIVE` | 即時靜音切換：`1:Drum` / `2:Bass` / `3:Keys` / `4:Pad` |
| `G` 或 `Fn + 5` | `1:LIVE` | 即時靜音切換：`G:MEL`（Ch 4 `.mid` 導唱旋律軌） |
| **`5` / `6` / `7` / `8`** | `1:LIVE` | 切換 **`Main A` / `Main B` / `Main C` / `Main D`**（含自動過門） |
| **`9`** | `1:LIVE` | 切回 **`AUTO`** 自動曲式能量跟隨 |
| **`I`** | `1:LIVE` | **`Intro + Start`**（帶 4 小節前奏啟動或切入間奏） |
| **`B`** 或 **`K`** | `1:LIVE` | **`Break`**（1 小節 Tutti 急停留白） |
| **`E`** | `1:LIVE` | **`Ending`**（尾奏終止式漸慢並自動停機） |
| **`F`** | `1:LIVE` | 手動預約本小節過門 (`FILL-IN`) |
| **`P`** / **機頂 `G0`** | `LIVE/FILE` / 全域 | **一鍵開啟／關閉內置喇叭練習模式**（頂部亮黃顯示 `SPK`；開機預設關閉） |
| **`Fn + P`** | 全域 | 循環切換內置喇叭練習音量（`40% / 65% / 85% / 100%`） |
| **`S`** | `1:LIVE` | 開啟 **Style Menu**（`;`/`.` 選擇，`A` 切換精選 6 款／全部 14 款，`Enter` 套用） |
| **`G`** | `1:LIVE` | 一鍵開關 **Ch 4 導唱旋律軌** (`G:MEL` / 同 `Fn + 5`) |
| **`V`** | `1:LIVE` | 切換 **原曲 Bass+Chord＋曲風鼓組** ↔ **全曲風生成** |
| `D` / `M` | `1:LIVE` | 切換 Keys 模式 (`AUTO / 1/16 / 1/8 / 1/4 / COMP`) / 琶音方向 |
| **`T`** | `1:LIVE` | 切換 **`FULL BAND` (全編制)** ↔ **Solo (`MF ONLY / SAM SOLO / LAYER / SPLIT`：保留 Drum+Bass+Pad，自動靜音 Melody 與 Keys)** |
| `L` | `1:LIVE` | 循環切換 **整個段落 Loop (`S-LP`)** / **4 小節 Loop (`4-LP`)** / **OFF** |
| `C` / `H` / `O` | 全域 | BLE 重掃 / 切換 USB-MIDI Host / 旋轉螢幕 180° |
| `Del` / `Fn+Esc` | `1:LIVE` | MIDI Panic 緊急全消音 |
| `;` / `.`、`Enter`、`R` | `2:FILE` | 選歌捲動、載入曲目、重新掃描 SD 卡 |
| `;` / `.`、`,` / `/`、`P` | `3:SET` | 調整設定（含 `Pract Spk`、`Fader CC`、`Pad Ctrl`）；按 `P` 發送測試音 |

---

## 5. 編譯環境設定 (Build Setup)

- **開發板 (Board)**：`M5Cardputer` (`esp32:esp32:m5stack_cardputer`)
- **ESP32 Core**：`3.3.12`
- **USB Mode**：`Hardware CDC and JTAG` (`ARDUINO_USB_MODE=1`)
- **USB CDC On Boot**：`Enabled` (`ARDUINO_USB_CDC_ON_BOOT=1`)
- **Flash Size / Partition**：`8MB` / `default_8MB`

```powershell
"C:\Users\weslyng\AppData\Local\Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe" --config-file "C:\Users\weslyng\.arduinoIDE\arduino-cli.yaml" compile --fqbn esp32:esp32:m5stack_cardputer:USBMode=hwcdc,CDCOnBoot=cdc,FlashSize=8M,PartitionScheme=default_8MB --output-dir "C:\Users\weslyng\.gemini\antigravity\scratch\cardputer_LiveArranger\build" "C:\Users\weslyng\.gemini\antigravity\scratch\cardputer_LiveArranger"
```
