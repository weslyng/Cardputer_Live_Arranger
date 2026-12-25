// ============================================================================
// M5Stack Cardputer（初代）Live Arranger
// 硬體搭配：Cardputer v1.0/v1.1 + M5Stack Unit MIDI (U187 / SAM2695)
//          + Arturia MicroFreak (Ch 16, Sync=MIDI) + M-VAVE SMK-37 Pro (原廠韌體)
//
// 【硬體接線重點】
// 1. Unit MIDI 撥桿切至「Separate」模式：Cardputer TX 同時送入 SAM2695 與 5-Pin DIN OUT。
// 2. Unit MIDI 的 5-Pin DIN MIDI OUT 經 Arturia 原廠 DIN-to-TRS (Type-B) 轉接線
//    連接至 MicroFreak MIDI IN（注意：Unit MIDI 3.5mm 孔為 Type-A，不可直接對插）。
// 3. Cardputer 透過 CC 7 = 0 靜音 SAM2695 的 Ch 16，MicroFreak 不支援 CC 7 因此完全不受影響，
//    達到單線同傳「零串音」：SAM2695 播四軌伴奏，MicroFreak 專責主奏並鎖定 24 PPQN Clock。
//
// 【Arduino IDE 2 / arduino-cli 編譯設定】
// - Board: M5Cardputer (esp32:esp32:m5stack_cardputer)
// - USB Mode: Hardware CDC and JTAG (ARDUINO_USB_MODE=1)
// - USB CDC On Boot: Enabled (ARDUINO_USB_CDC_ON_BOOT=1)
// - Flash Size: 8MB, Partition Scheme: default_8MB
// ============================================================================

#include <Arduino.h>
#include <M5Cardputer.h>
#include <FS.h>
#include <Preferences.h>
#include <SD.h>
#include <SPI.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <BLEClient.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <new>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <esp_system.h>
#include <esp_timer.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/usb_serial_jtag_reg.h>
#if __has_include(<esp_arduino_version.h>)
#include <esp_arduino_version.h>
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "usb/usb_host.h"

// ============================================================================
// 【模組 1】全域常數、曲風與音色資料結構
// ============================================================================
namespace arr {

constexpr const char* FW_VERSION = "v1.6.0";

// 初代 Cardputer SD 卡 SPI 腳位（嚴禁觸碰 Adv 專用 GPIO 5 / GPIO 11）
constexpr int SD_SCK_PIN  = 40;
constexpr int SD_MISO_PIN = 39;
constexpr int SD_MOSI_PIN = 14;
constexpr int SD_CS_PIN   = 12;
constexpr uint8_t SD_MAX_FILES = 4;

// SAM2695 伴奏與獨立演奏通道配置 (0-based: 0=Ch1 .. 15=Ch16)
constexpr uint8_t CH_KEYS = 0; // Ch 1: Keys / Arp / Comping
constexpr uint8_t CH_BASS = 1; // Ch 2: Bass Line
constexpr uint8_t CH_PAD  = 2; // Ch 3: Pad / Strings
constexpr uint8_t CH_SOLO = 3; // Ch 4: SAM2695 獨立 Solo 音色軌
constexpr uint8_t CH_DRUM = 9; // Ch 10: GM Drum Kit

// 曲風定義（共 20 種，預設 CITY POP）
enum AccompStyle : uint8_t {
    STYLE_CITY_POP     = 0,  // 預設 Default: 80s Japanese City Pop
    STYLE_POP_8B       = 1,  // 8-Beat Modern Pop
    STYLE_BALLAD       = 2,  // 16-Beat R&B / Pop Ballad
    STYLE_ROCK         = 3,  // Arena Rock
    STYLE_DISCO        = 4,  // Nu-Disco / Funk Dance
    STYLE_FUNK         = 5,  // Classic 16th Funk
    STYLE_BOSSA        = 6,  // Bossa Nova / Latin
    STYLE_REGGAE       = 7,  // Reggae One-Drop / Steppers
    STYLE_COUNTRY      = 8,  // Country Train / Two-Step
    STYLE_JAZZ         = 9,  // Jazz Swing (8T Triplet)
    STYLE_BLUES        = 10, // Blues Shuffle (8T Triplet)
    STYLE_SYNTH        = 11, // Synthwave 84
    STYLE_TECHNO       = 12, // Techno / House 909
    STYLE_DNB          = 13, // Drum & Bass (Two-Step / Liquid)
    STYLE_PIANO_BALLAD = 14, // 抒情鋼琴慢歌 (Cantopop / Mandopop / Western Ballad)
    STYLE_ACOUSTIC_POP = 15, // 木吉他民謠 / 不插電流行 (Steel Gtr + Cajon Groove)
    STYLE_NEO_SOUL     = 16, // 現代 R&B / Lo-Fi 16 分搖擺 Pocket
    STYLE_SLOW_ROCK_68 = 17, // 經典 6/8 三連音慢搖滾抒情 (8T Triplet)
    STYLE_JPOP_DRIVE   = 18, // 日系 / 動漫疾走流行 (130-175 BPM Drive)
    STYLE_POP_ROCK     = 19, // 現代樂團流行搖滾 (Clean Gtr + Band Groove)
    STYLE_COUNT        = 20
};

// Keys 伴奏模式（AUTO 依曲風與段落 A-D 自動切換，亦可手動鎖定）
enum KeysMode : uint8_t {
    KEYS_AUTO     = 0,
    KEYS_ARP_1_16 = 1,
    KEYS_ARP_1_8  = 2,
    KEYS_ARP_1_4  = 3,
    KEYS_COMP     = 4,
    KEYS_MODE_COUNT = 5
};

// Yamaha Genos2 段落狀態機
enum SectionState : uint8_t {
    SEC_NONE   = 0,
    SEC_INTRO  = 1,
    SEC_MAIN_A = 2,
    SEC_MAIN_B = 3,
    SEC_MAIN_C = 4,
    SEC_MAIN_D = 5,
    SEC_BREAK  = 6,
    SEC_ENDING = 7
};

// 歌曲段落音樂角色（驅動自動過門、導歌爬升、進主歌提示、緊湊副歌與 Outro 自動收尾）
enum SectionRole : uint8_t {
    ROLE_VERSE_A    = 0,
    ROLE_VERSE_B    = 1,
    ROLE_INTRO      = 2,
    ROLE_INTERLUDE  = 3,
    ROLE_CHORUS     = 4,
    ROLE_CLIMAX     = 5,
    ROLE_OUTRO      = 6,
    ROLE_PRE_CHORUS = 7
};

// 琶音展開方向
enum ArpShape : uint8_t {
    ARP_UPDN = 0,
    ARP_UP   = 1,
    ARP_DOWN = 2,
    ARP_RND  = 3,
    ARP_SHAPE_COUNT = 4
};

// Loop 模式
enum LoopMode : uint8_t {
    LOOP_OFF     = 0,
    LOOP_SECTION = 1,
    LOOP_4BARS   = 2
};

// 簡化曲風清單 (預設精選 6 款現場最常用曲風，按 A 可展開全部 20 款)
constexpr uint8_t QUICK_STYLE_COUNT = 6;
constexpr AccompStyle QUICK_STYLES[QUICK_STYLE_COUNT] = {
    STYLE_PIANO_BALLAD, // 抒情鋼琴慢歌
    STYLE_POP_8B,       // 8-Beat Modern Pop
    STYLE_CITY_POP,     // 80s City Pop
    STYLE_ACOUSTIC_POP, // 木吉他民謠流行
    STYLE_POP_ROCK,     // 現代流行搖滾
    STYLE_NEO_SOUL      // 現代 R&B / Lo-Fi
};

// SMK-37 Pro 鍵盤輸入來源
enum InputSourceMode : uint8_t {
    IN_BLE_MIDI = 0,
    IN_USB_HOST = 1
};

// SMK-37 Pro 鍵盤現場路由模式
enum KeyRouteMode : uint8_t {
    ROUTE_FULL_BAND = 0, // 全編制伴奏（保留原曲／曲風所有軌＋導唱 Melody），外接鍵盤送往 MicroFreak
    ROUTE_MF_ONLY   = 1, // MicroFreak Solo（預設保留 Drum+Bass+Pad，自動靜音 Melody 與 Keys）
    ROUTE_SAM_SOLO  = 2, // SAM2695 Ch4 Solo（預設保留 Drum+Bass+Pad，自動靜音 Melody 與 Keys）
    ROUTE_LAYER     = 3, // MF + SAM Ch4 疊音 Solo（預設保留 Drum+Bass+Pad，自動靜音 Melody 與 Keys）
    ROUTE_SPLIT     = 4, // 左手即時和弦 + 右手 MF Solo（預設保留 Drum+Bass+Pad，自動靜音 Melody 與 Keys）
    ROUTE_COUNT     = 5
};

// 和弦性質（與 NTT 辨識器對應）
enum ChordQuality : uint8_t {
    QUAL_MAJ  = 0,
    QUAL_MIN  = 1,
    QUAL_DOM7 = 2,
    QUAL_MAJ7 = 3,
    QUAL_MIN7 = 4,
    QUAL_DIM  = 5,
    QUAL_SUS4 = 6
};

// 單拍和弦資料格（每拍 1 格，上限 1024 拍 = 256 小節）
constexpr size_t MAX_QUARTERS = 1024;

struct QuarterCell {
    uint8_t notes[4] = {0, 0, 0, 0};
    uint8_t count = 0;
    uint8_t vel = 100;
    uint8_t bassNote = 0;
    uint8_t isOnset = 0;
    uint8_t rootPc = 0;
    uint8_t qual = QUAL_MAJ;
    uint8_t energy = 0; // 0=Main A, 1=Main B, 2=Main C, 3=Main D
    uint8_t role = ROLE_VERSE_A;
};

struct SectionCue {
    uint16_t startQ = 0;
    uint8_t energy = 0;
    uint8_t role = ROLE_VERSE_A;
    char label[13] = {0};
};

// v1.3：原曲軌（app.py 輸出的 Bass / Chord / Melody）回放事件
// pos / dur 以 24 PPQN 為單位，並與 qCells 拍格對齊 (pos = 拍索引 * 24 + 拍內 tick)
enum SongTrackId : uint8_t {
    SONG_TRK_BASS   = 0,
    SONG_TRK_CHORD  = 1,
    SONG_TRK_MELODY = 2,
    SONG_TRK_COUNT  = 3
};

struct SongNoteEvt {
    uint16_t pos = 0;
    uint16_t dur = 1;
    uint8_t pitch = 60;
    uint8_t vel = 100;
    uint8_t trk = SONG_TRK_BASS;
    uint8_t reserved = 0;
};

constexpr size_t MAX_SONG_EVTS = 5120;

// 和弦來源：NTT 由音符反推（Chordify / 一般 MIDI）或 LABEL 直接讀取 app.py 寫入的和弦名稱
enum ChordSource : uint8_t {
    CHORD_SRC_NTT   = 0,
    CHORD_SRC_LABEL = 1
};

struct SongData {
    bool valid = false;
    bool isDemo = false;
    bool isChordify = false;
    bool hasIntroCue = false;
    uint16_t introCueQ = 0;
    uint16_t bpm = 120;
    uint16_t totalQuarters = 16;
    uint16_t totalBars = 4;
    char title[40] = "POP DEMO";
    uint8_t cueCount = 0;
    SectionCue cues[32];
    QuarterCell qCells[MAX_QUARTERS];

    uint8_t chordSrc = CHORD_SRC_NTT;
    uint16_t trkEvtCount[SONG_TRK_COUNT] = {0, 0, 0};
    uint16_t evtCount = 0;
    alignas(4) SongNoteEvt evts[MAX_SONG_EVTS];

    // v1.6.0：MIDI 自動風格辨識結果與拍號
    AccompStyle suggestedStyle = STYLE_CITY_POP;
    bool hasSuggestedStyle = false;
    uint8_t timeSigNum = 4;
    uint8_t timeSigDen = 4;
    char styleReason[10] = {0};
};

struct MidiFileEntry {
    bool isDemo = false;
    uint8_t demoIdx = 0;
    char path[96] = {0};
    char name[48] = {0};
};

struct LiveMidiEvt {
    uint8_t status;
    uint8_t d1;
    uint8_t d2;
};

struct StylePatchSet {
    const char* name;      // Style Menu 完整名稱
    const char* shortTag;  // 1:LIVE 窄欄短名稱
    const char* subTitle;  // Style Menu 副標
    uint8_t keysProg;
    uint8_t bassProg;
    uint8_t padProg;
    uint8_t drumProg;
    uint8_t keysVol;
    uint8_t bassVol;
    uint8_t padVol;
    uint8_t drumVol;
    uint8_t reverb;
    uint8_t chorus;
};

constexpr StylePatchSet STYLE_PATCHES[STYLE_COUNT] = {
    // name,             short,    subTitle,       keys, bass, pad, drum, kV,  bV,  pV,  dV,  rev, cho
    { "CITY POP",       "CTYPOP", "80s 16B Grv",     5,   36,   62,   0,  106, 114,  78, 118,  48,  34 },
    { "8-BEAT POP",     "POP8B",  "Modern Pop",      0,   33,   89,   0,  104, 110,  76, 118,  46,  18 },
    { "16-BEAT BALLAD", "BALLAD", "R&B Slow",        4,   35,   48,   0,  102, 108,  84, 110,  62,  26 },
    { "ARENA ROCK",     "ROCK",   "Power Drive",     1,   34,   18,  16,  106, 114,  82, 122,  38,  12 },
    { "NU-DISCO",       "DISCO",  "4-Floor Funk",    7,   36,   50,   8,  106, 116,  76, 120,  34,  30 },
    { "FUNK 16",        "FUNK16", "Tight Pocket",    4,   36,   62,   8,  108, 116,  72, 118,  28,  32 },
    { "BOSSA NOVA",     "BOSSA",  "Latin Clave",    24,   32,   48,  40,  106, 110,  70, 108,  52,  16 },
    { "REGGAE",         "REGGAE", "OneDrop/Step",   27,   33,   16,   0,  106, 118,  72, 116,  44,  20 },
    { "COUNTRY",        "CNTRY",  "Train 2-Step",   25,   32,   16,   0,  106, 112,  68, 114,  36,  14 },
    { "JAZZ SWING",     "JAZZ",   "8T Ride Walk",   26,   32,   48,  32,  102, 114,  72, 110,  52,  16 },
    { "BLUES SHUFFLE",  "BLUES",  "8T Shuffle",      4,   32,   16,   0,  104, 112,  76, 112,  42,  20 },
    { "SYNTHWAVE",      "SYNTH",  "84 Retro 808",   62,   38,   89,  24,  106, 118,  84, 120,  64,  44 },
    { "TECHNO 909",     "TECHNO", "Build-Up 909",   81,   39,   89,  24,  104, 118,  80, 122,  58,  38 },
    { "DRUM & BASS",    "DnB",    "2-Step Break",    4,   39,   89,  24,  102, 120,  86, 122,  54,  36 },
    { "PIANO BALLAD",   "PNOBLD", "Warm Strings",    0,   35,   48,   0,  104, 106,  86, 104,  68,  24 },
    { "ACOUSTIC POP",   "ACOPOP", "Unplugged Gtr",  25,   32,   89,   0,  106, 110,  72, 110,  46,  16 },
    { "NEO-SOUL",       "NEOSOL", "LoFi 16B R&B",    4,   33,   89,   8,  106, 114,  78, 112,  52,  30 },
    { "SLOW ROCK 6/8",  "SLW68",  "8T Slow 6/8",     0,   33,   48,   0,  104, 112,  86, 114,  62,  22 },
    { "J-POP DRIVE",    "JPOP",   "Anime Upbeat",    1,   34,   48,  16,  106, 116,  80, 120,  42,  20 },
    { "POP ROCK",       "POPRCK", "Band CleanGtr",  27,   34,   18,  16,  106, 114,  76, 118,  40,  16 }
};

struct SoloPatchDef {
    const char* name;
    uint8_t prog;
};

constexpr size_t SOLO_PATCH_COUNT = 8;
constexpr SoloPatchDef SOLO_PATCHES[SOLO_PATCH_COUNT] = {
    { "Grand Piano",  0 },
    { "Rhodes EP",    4 },
    { "Organ",       16 },
    { "Nylon Gtr",   24 },
    { "Strings",     48 },
    { "Synth Brass", 62 },
    { "Alto Sax",    65 },
    { "Saw Lead",    81 }
};

inline const char* keysModeLabel(KeysMode m) {
    static const char* const L[KEYS_MODE_COUNT] = { "AUTO", "1/16", "1/8", "1/4", "COMP" };
    return (m < KEYS_MODE_COUNT) ? L[m] : "AUTO";
}

inline const char* arpShapeLabel(ArpShape s) {
    static const char* const L[ARP_SHAPE_COUNT] = { "UPDN", "UP", "DOWN", "RND" };
    return (s < ARP_SHAPE_COUNT) ? L[s] : "UPDN";
}

inline const char* routeModeLabel(KeyRouteMode r) {
    static const char* const L[ROUTE_COUNT] = { "FULL BAND", "MF ONLY", "SAM SOLO", "LAYER", "SPLIT" };
    return (r < ROUTE_COUNT) ? L[r] : "FULL BAND";
}

inline const char* notePcName(uint8_t pc) {
    static const char* const N[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return N[pc % 12u];
}

inline void formatMidiNoteName(uint8_t note, char* out, size_t len) {
    int oct = static_cast<int>(note / 12u) - 1;
    snprintf(out, len, "%s%d", notePcName(note % 12u), oct);
}

inline int8_t getSlashBassPc(const QuarterCell& qc) {
    if (qc.bassNote == 0) return -1;
    uint8_t bPc = qc.bassNote % 12u;
    return (bPc != (qc.rootPc % 12u)) ? static_cast<int8_t>(bPc) : -1;
}

inline bool isSameChordCell(const QuarterCell& a, const QuarterCell& b) {
    return a.rootPc == b.rootPc && a.qual == b.qual && getSlashBassPc(a) == getSlashBassPc(b);
}

inline void formatChordName(uint8_t rootPc, uint8_t qual, int8_t transpose, char* out, size_t len, int8_t slashBassPc = -1) {
    static const char* const SUF[7] = { "", "m", "7", "maj7", "m7", "dim", "sus4" };
    int r = (static_cast<int>(rootPc) + static_cast<int>(transpose)) % 12;
    if (r < 0) r += 12;
    uint8_t q = (qual < 7u) ? qual : 0u;
    if (slashBassPc >= 0 && (slashBassPc % 12) != static_cast<int>(rootPc % 12u)) {
        int b = (static_cast<int>(slashBassPc) + static_cast<int>(transpose)) % 12;
        if (b < 0) b += 12;
        snprintf(out, len, "%s%s/%s", notePcName(static_cast<uint8_t>(r)), SUF[q], notePcName(static_cast<uint8_t>(b)));
    } else {
        snprintf(out, len, "%s%s", notePcName(static_cast<uint8_t>(r)), SUF[q]);
    }
}

} // namespace arr

// ============================================================================
// 【模組 1.5】內置喇叭練習模式即時合成引擎 (I2S NS4168 @ Core 0)
// - 預設關閉以確保舞台演出安全；按 [P] 或機頂 G0 鍵可一鍵切換，Fn+P 調整四段音量。
// - 透過非阻塞 FreeRTOS 佇列接收 MIDI 事件，絕不阻塞 Core 1 的 24 PPQN 排程器。
// ============================================================================
namespace spksynth {

constexpr uint32_t SAMPLE_RATE   = 24000u;
constexpr size_t   BLOCK_SAMPLES = 256u;
constexpr size_t   NUM_BUFS      = 3u;
constexpr size_t   MAX_VOICES    = 10u;
constexpr size_t   MAX_DRUMS     = 4u;
constexpr size_t   EVT_Q_LEN     = 96u;
constexpr uint8_t  VOL_PRESETS[4] = { 40, 65, 85, 100 };

enum EvtType : uint8_t {
    EVT_NOTE_ON  = 0,
    EVT_NOTE_OFF = 1,
    EVT_CC       = 2,
    EVT_PBEND    = 3,
    EVT_ALL_OFF  = 4,
    EVT_PANIC    = 5,
    EVT_CHIME    = 6
};

struct SynthEvt {
    uint8_t type;
    uint8_t ch;
    uint8_t d1;
    uint8_t d2;
};

struct MelVoice {
    bool     active        = false;
    bool     released      = false;
    bool     heldBySustain = false;
    uint8_t  ch            = 0;
    uint8_t  note          = 60;
    uint8_t  kind          = 0; // 0=Keys, 1=Bass, 2=Pad, 3=Lead/Solo
    uint8_t  envStage      = 0; // 0=Attack, 1=Decay, 2=Sustain
    uint32_t phase         = 0;
    uint32_t phase2        = 0;
    uint32_t vibPhase      = 0;
    uint32_t baseInc       = 0;
    uint32_t age           = 0;
    int32_t  envQ16        = 0;
    int32_t  fmEnvQ16      = 0;
    int32_t  attStepQ16    = 1092;
    int32_t  sustainQ16    = 48000;
    int32_t  decMulQ15     = 32740;
    int32_t  relMulQ15     = 32400;
    int32_t  gainQ15       = 8000;
    int32_t  lpState       = 0;
};

struct DrumVoice {
    bool     active       = false;
    uint8_t  note         = 36;
    uint32_t phase        = 0;
    uint32_t phase2       = 0;
    uint32_t inc          = 0;
    uint32_t inc2         = 0;
    uint32_t incEnd       = 0;
    uint32_t rng          = 0x13579BDFu;
    uint32_t sampleIdx    = 0;
    uint32_t age          = 0;
    int32_t  envQ16       = 0;
    int32_t  noiseEnvQ16  = 0;
    int32_t  envDecQ15    = 32500;
    int32_t  noiseDecQ15  = 32500;
    int32_t  pitchDecQ15  = 31500;
    int32_t  toneMixQ15   = 16384;
    int32_t  noiseMixQ15  = 16384;
    int32_t  gainQ15      = 16384;
    int32_t  hpLastIn     = 0;
    int32_t  hpLastOut    = 0;
};

std::atomic<bool>    g_enabled{false};
std::atomic<bool>    g_pausedForLoad{false};
std::atomic<bool>    g_hwActive{false};
std::atomic<uint8_t> g_spkVolPct{85};
std::atomic<uint8_t> g_shadowChVol[16];

QueueHandle_t g_evtQ      = nullptr;
TaskHandle_t  g_taskHandle = nullptr;
bool          g_inited    = false;

// 置於 Flash 之四分之一正弦查表（節省 512 B 靜態 SRAM）
constexpr int16_t SIN_Q64[65] = {
    0, 804, 1608, 2410, 3212, 4011, 4808, 5602,
    6393, 7179, 7962, 8739, 9512, 10278, 11039, 11793,
    12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
    18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
    23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
    27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
    30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
    32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757, 32767
};

uint32_t g_noteInc[128];
int16_t  g_pcmBuf[NUM_BUFS][BLOCK_SAMPLES];

// 僅供 spksynthTask 內部存取的合成狀態
MelVoice  g_voices[MAX_VOICES];
DrumVoice g_drums[MAX_DRUMS];
uint8_t   g_chVol[16];
bool      g_chSustain[16];
int16_t   g_chBend[16];
uint32_t  g_voiceSeq = 0;
int32_t   g_chimeTimer = -1; // >0 時倒數執行兩段式確認提示音 (C5 -> G5 -> Release)
uint8_t   g_chimeStage = 0;

inline bool isEnabled() {
    return g_enabled.load(std::memory_order_acquire);
}

inline uint8_t getVolumePct() {
    return g_spkVolPct.load(std::memory_order_relaxed);
}

inline int32_t sinIdx256(uint32_t idx) {
    uint32_t q = idx & 0x3Fu;
    uint32_t quad = (idx >> 6) & 3u;
    int32_t v = (quad & 1u) ? SIN_Q64[64u - q] : SIN_Q64[q];
    return (quad & 2u) ? -v : v;
}

inline int32_t fastSin(uint32_t phase) {
    uint32_t idx  = phase >> 24;
    uint32_t frac = (phase >> 16) & 0xFFu;
    int32_t  s0   = sinIdx256(idx);
    int32_t  s1   = sinIdx256((idx + 1u) & 0xFFu);
    return s0 + (((s1 - s0) * static_cast<int32_t>(frac)) >> 8);
}

inline uint32_t freqToInc(float hz) {
    double f = static_cast<double>(hz);
    if (f < 8.0) f = 8.0;
    if (f > 11000.0) f = 11000.0;
    return static_cast<uint32_t>(f * (4294967296.0 / static_cast<double>(SAMPLE_RATE)));
}

inline void pushEvt(uint8_t type, uint8_t ch, uint8_t d1, uint8_t d2) {
    if (!g_evtQ) return;
    SynthEvt e{ type, ch, d1, d2 };
    xQueueSend(g_evtQ, &e, 0);
}

void onNoteOn(uint8_t ch, uint8_t note, uint8_t vel) {
    if (!isEnabled()) return;
    if (vel == 0) {
        pushEvt(EVT_NOTE_OFF, ch, note, 0);
    } else {
        pushEvt(EVT_NOTE_ON, ch, note, vel);
    }
}

void onNoteOff(uint8_t ch, uint8_t note) {
    if (!isEnabled()) return;
    pushEvt(EVT_NOTE_OFF, ch, note, 0);
}

void onCc(uint8_t ch, uint8_t ctrl, uint8_t val) {
    ch &= 0x0Fu;
    val &= 0x7Fu;
    // 保留伴奏軌 (Ch1..4, Ch10) 的音量推桿快取；忽略 MicroFreak 隔離用通道 (Ch5..16 非鼓) 的 CC7=0
    if (ctrl == 7u && (ch < 4u || ch == arr::CH_DRUM)) {
        g_shadowChVol[ch].store(val, std::memory_order_relaxed);
    }
    if (isEnabled()) {
        pushEvt(EVT_CC, ch, ctrl, val);
    }
}

void onPitchBend(uint8_t ch, uint8_t lsb, uint8_t msb) {
    if (!isEnabled()) return;
    pushEvt(EVT_PBEND, ch & 0x0Fu, lsb & 0x7Fu, msb & 0x7Fu);
}

void onAllNotesOff(uint8_t ch) {
    if (!isEnabled()) return;
    pushEvt(EVT_ALL_OFF, ch & 0x0Fu, 0, 0);
}

void onPanic() {
    if (!isEnabled()) return;
    pushEvt(EVT_PANIC, 0, 0, 0);
}

void setVolumePct(uint8_t pct) {
    if (pct < 25u) pct = 25u;
    if (pct > 100u) pct = 100u;
    g_spkVolPct.store(pct, std::memory_order_relaxed);
}

void spkSynthTask(void* arg);

inline void ensureTask() {
    if (!g_taskHandle) {
        xTaskCreatePinnedToCore(spkSynthTask, "spk_synth", 3072, nullptr, 3, &g_taskHandle, 0);
    }
}

void setEnabled(bool en, bool playChime) {
    bool prev = g_enabled.exchange(en, std::memory_order_acq_rel);
    if (en) {
        ensureTask();
    }
    if (!en && prev && g_evtQ) {
        pushEvt(EVT_PANIC, 0, 0, 0);
    }
    if (en && playChime && g_evtQ) {
        pushEvt(EVT_CHIME, 0, 0, 0);
    }
    if (g_taskHandle) {
        xTaskNotifyGive(g_taskHandle);
    }
}

void pauseForSdLoad() {
    g_pausedForLoad.store(true, std::memory_order_release);
    if (g_taskHandle) {
        xTaskNotifyGive(g_taskHandle);
        for (int i = 0; i < 40 && g_hwActive.load(std::memory_order_acquire); i++) {
            delay(2);
        }
    }
}

void resumeAfterSdLoad() {
    g_pausedForLoad.store(false, std::memory_order_release);
    if (isEnabled()) {
        ensureTask();
        if (g_taskHandle) {
            xTaskNotifyGive(g_taskHandle);
        }
    }
}

uint8_t cycleVolumePreset(bool playChime) {
    uint8_t cur = getVolumePct();
    uint8_t next = VOL_PRESETS[0];
    for (int i = 0; i < 4; i++) {
        if (cur < VOL_PRESETS[i]) {
            next = VOL_PRESETS[i];
            break;
        }
    }
    setVolumePct(next);
    if (!isEnabled()) {
        setEnabled(true, playChime);
    } else if (playChime) {
        pushEvt(EVT_CHIME, 0, 0, 0);
    }
    return next;
}

void resetAllVoices() {
    for (size_t i = 0; i < MAX_VOICES; i++) g_voices[i].active = false;
    for (size_t i = 0; i < MAX_DRUMS; i++) g_drums[i].active = false;
    for (int ch = 0; ch < 16; ch++) {
        g_chSustain[ch] = false;
        g_chBend[ch] = 0;
    }
    g_chimeTimer = -1;
    g_chimeStage = 0;
}

void syncVolFromShadow() {
    for (int ch = 0; ch < 16; ch++) {
        if (ch < 4 || ch == arr::CH_DRUM) {
            g_chVol[ch] = g_shadowChVol[ch].load(std::memory_order_relaxed);
        } else {
            g_chVol[ch] = 116; // MicroFreak 通道在練習模式下保持可聽見音量
        }
    }
}

void triggerDrum(uint8_t note, uint8_t vel) {
    uint8_t chV = g_chVol[arr::CH_DRUM];
    if (chV == 0 || vel == 0) return;

    // 關閉鈸 (42/44) 主動抑制開放鈸 (46) 尾音
    if (note == 42u || note == 44u) {
        for (size_t i = 0; i < MAX_DRUMS; i++) {
            if (g_drums[i].active && g_drums[i].note == 46u) {
                g_drums[i].envDecQ15 = 24000;
                g_drums[i].noiseDecQ15 = 24000;
            }
        }
    }

    int slot = -1;
    uint32_t oldestAge = 0xFFFFFFFFu;
    for (size_t i = 0; i < MAX_DRUMS; i++) {
        if (!g_drums[i].active) { slot = static_cast<int>(i); break; }
        if (g_drums[i].age < oldestAge) {
            oldestAge = g_drums[i].age;
            slot = static_cast<int>(i);
        }
    }
    if (slot < 0) slot = 0;

    DrumVoice& d = g_drums[slot];
    d.active = true;
    d.note = note;
    d.phase = 0;
    d.phase2 = 0;
    d.rng = 0x13579BDFu ^ (++g_voiceSeq * 2654435761u);
    d.sampleIdx = 0;
    d.age = g_voiceSeq;
    d.envQ16 = 65536;
    d.noiseEnvQ16 = 65536;
    d.hpLastIn = 0;
    d.hpLastOut = 0;

    // 依小喇叭頻響特性調校各 GM 鼓點參數
    float fStart = 180.0f, fEnd = 90.0f, f2 = 0.0f;
    d.toneMixQ15 = 16384;
    d.noiseMixQ15 = 8192;
    d.envDecQ15 = 32400;
    d.noiseDecQ15 = 32200;
    d.pitchDecQ15 = 31500;

    if (note == 35u || note == 36u) {
        // Kick：215Hz 急降至 58Hz，讓微型喇叭呈現紮實衝擊感
        fStart = 215.0f; fEnd = 58.0f;
        d.toneMixQ15 = 32000; d.noiseMixQ15 = 6500;
        d.envDecQ15 = 32510; d.noiseDecQ15 = 29000; d.pitchDecQ15 = 31600;
    } else if (note == 38u || note == 40u) {
        // Snare：鼓腔基頻 + 中高頻響弦噪聲
        fStart = 235.0f; fEnd = 138.0f;
        d.toneMixQ15 = 17500; d.noiseMixQ15 = 26000;
        d.envDecQ15 = 32100; d.noiseDecQ15 = 32380; d.pitchDecQ15 = 30800;
    } else if (note == 37u) {
        // Rimshot：清脆木質敲擊
        fStart = 880.0f; fEnd = 480.0f;
        d.toneMixQ15 = 26000; d.noiseMixQ15 = 10000;
        d.envDecQ15 = 30500; d.noiseDecQ15 = 29500; d.pitchDecQ15 = 29000;
    } else if (note == 39u) {
        // Hand Clap
        fStart = 1200.0f; fEnd = 800.0f;
        d.toneMixQ15 = 0; d.noiseMixQ15 = 28000;
        d.envDecQ15 = 32380; d.noiseDecQ15 = 32380; d.pitchDecQ15 = 30000;
    } else if (note == 42u || note == 44u) {
        // Closed / Pedal Hi-Hat
        fStart = 420.0f; fEnd = 420.0f; f2 = 635.0f;
        d.toneMixQ15 = 6000; d.noiseMixQ15 = 22000;
        d.envDecQ15 = 31400; d.noiseDecQ15 = (note == 42u) ? 31450 : 31750;
    } else if (note == 46u) {
        // Open Hi-Hat
        fStart = 430.0f; fEnd = 430.0f; f2 = 650.0f;
        d.toneMixQ15 = 7000; d.noiseMixQ15 = 21000;
        d.envDecQ15 = 32550; d.noiseDecQ15 = 32560;
    } else if (note == 49u || note == 57u) {
        // Crash Cymbal
        fStart = 520.0f; fEnd = 520.0f; f2 = 775.0f;
        d.toneMixQ15 = 9000; d.noiseMixQ15 = 24000;
        d.envDecQ15 = 32670; d.noiseDecQ15 = 32675;
    } else if (note == 51u || note == 59u || note == 53u) {
        // Ride / Ride Bell
        fStart = (note == 53u) ? 940.0f : 780.0f;
        fEnd = fStart; f2 = fStart * 1.48f;
        d.toneMixQ15 = (note == 53u) ? 20000 : 12000;
        d.noiseMixQ15 = 16000;
        d.envDecQ15 = 32540; d.noiseDecQ15 = 32500;
    } else if (note == 56u) {
        // Cowbell：雙金屬音高 540Hz + 805Hz
        fStart = 540.0f; fEnd = 540.0f; f2 = 805.0f;
        d.toneMixQ15 = 24000; d.noiseMixQ15 = 0;
        d.envDecQ15 = 32300; d.noiseDecQ15 = 30000;
    } else if (note == 54u || note == 70u) {
        // Tambourine / Shaker
        fStart = 1200.0f; fEnd = 1200.0f; f2 = 1850.0f;
        d.toneMixQ15 = (note == 54u) ? 9000 : 0;
        d.noiseMixQ15 = 19000;
        d.envDecQ15 = (note == 54u) ? 31900 : 31650;
        d.noiseDecQ15 = d.envDecQ15;
    } else if (note == 41u || note == 43u || note == 45u) {
        // Low Tom
        fStart = 155.0f; fEnd = 90.0f;
        d.toneMixQ15 = 28000; d.noiseMixQ15 = 3000;
        d.envDecQ15 = 32460; d.noiseDecQ15 = 29500; d.pitchDecQ15 = 31900;
    } else if (note == 47u || note == 48u) {
        // Mid Tom
        fStart = 215.0f; fEnd = 125.0f;
        d.toneMixQ15 = 27000; d.noiseMixQ15 = 3000;
        d.envDecQ15 = 32420; d.noiseDecQ15 = 29500; d.pitchDecQ15 = 31900;
    } else if (note == 50u) {
        // Hi Tom
        fStart = 280.0f; fEnd = 165.0f;
        d.toneMixQ15 = 26000; d.noiseMixQ15 = 3000;
        d.envDecQ15 = 32380; d.noiseDecQ15 = 29500; d.pitchDecQ15 = 31900;
    } else if (note == 62u || note == 63u || note == 64u || note == 65u || note == 66u) {
        // Conga / Timbale
        fStart = (note >= 65u) ? 430.0f : 360.0f;
        fEnd = (note >= 65u) ? 295.0f : 245.0f;
        d.toneMixQ15 = 24000; d.noiseMixQ15 = 4500;
        d.envDecQ15 = 32280; d.noiseDecQ15 = 29500; d.pitchDecQ15 = 31400;
    }

    d.inc = freqToInc(fStart);
    d.incEnd = freqToInc(fEnd);
    d.phase2 = 0u;
    d.inc2 = (f2 > 0.0f) ? freqToInc(f2) : 0u;
    uint32_t amp = (static_cast<uint32_t>(vel) * static_cast<uint32_t>(chV) * 26000u) / (127u * 127u);
    d.gainQ15 = static_cast<int32_t>(amp);
}

void triggerMelodic(uint8_t ch, uint8_t note, uint8_t vel) {
    ch &= 0x0Fu;
    if (note > 127u) note = 127u;
    uint8_t chV = g_chVol[ch];
    if (chV == 0 || vel == 0) return;

    // 決定發聲類型：0=Keys(EP), 1=Bass, 2=Pad, 3=Lead/Solo
    uint8_t kind = 3u;
    if (ch == arr::CH_KEYS) kind = 0u;
    else if (ch == arr::CH_BASS) kind = 1u;
    else if (ch == arr::CH_PAD) kind = 2u;

    // Pad 超過 84 音高或過低不必要佔聲部
    int slot = -1;
    // 優先重用同通道同音高
    for (size_t i = 0; i < MAX_VOICES; i++) {
        if (g_voices[i].active && g_voices[i].ch == ch && g_voices[i].note == note) {
            slot = static_cast<int>(i);
            break;
        }
    }
    if (slot < 0) {
        for (size_t i = 0; i < MAX_VOICES; i++) {
            if (!g_voices[i].active) { slot = static_cast<int>(i); break; }
        }
    }
    if (slot < 0) {
        uint32_t oldestAge = 0xFFFFFFFFu;
        for (size_t i = 0; i < MAX_VOICES; i++) {
            if (g_voices[i].released && g_voices[i].age < oldestAge) {
                oldestAge = g_voices[i].age;
                slot = static_cast<int>(i);
            }
        }
    }
    if (slot < 0) {
        // 優先搶佔低優先權聲部 (Pad=0 < Keys=1 < Lead=2 < Bass=3)，同優先權取最舊者
        auto voicePrio = [](uint8_t k) -> uint8_t {
            if (k == 2u) return 0u; // Pad
            if (k == 0u) return 1u; // Keys
            if (k == 3u) return 2u; // Lead/Solo
            return 3u;              // Bass
        };
        uint8_t lowestPrio = 0xFFu;
        uint32_t oldestAge = 0xFFFFFFFFu;
        for (size_t i = 0; i < MAX_VOICES; i++) {
            uint8_t pr = voicePrio(g_voices[i].kind);
            if (pr < lowestPrio || (pr == lowestPrio && g_voices[i].age < oldestAge)) {
                lowestPrio = pr;
                oldestAge = g_voices[i].age;
                slot = static_cast<int>(i);
            }
        }
    }
    if (slot < 0) slot = 0;

    MelVoice& v = g_voices[slot];
    v.active = true;
    v.released = false;
    v.heldBySustain = false;
    v.ch = ch;
    v.note = note;
    v.kind = kind;
    v.envStage = 0u;
    v.phase = 0;
    v.phase2 = 0;
    v.vibPhase = 0;
    v.baseInc = g_noteInc[note];
    v.age = ++g_voiceSeq;
    v.envQ16 = 0;
    v.fmEnvQ16 = 65536;
    v.lpState = 0;

    int baseGain = 9500;
    if (kind == 1u) {
        // Bass：快速擊弦起音 + 緊實延續
        v.attStepQ16 = 1092;  // ~2.5ms @ 24kHz
        v.sustainQ16 = 44000;
        v.decMulQ15 = 32748;
        v.relMulQ15 = 32380;
        baseGain = 15500;
    } else if (kind == 0u) {
        // Keys (EP)：亮麗 FM 起音 + 柔和延音
        v.attStepQ16 = 910;   // ~3.0ms @ 24kHz
        v.sustainQ16 = 38000;
        v.decMulQ15 = 32752;
        v.relMulQ15 = 32500;
        baseGain = 10500;
    } else if (kind == 2u) {
        // Pad：圓潤漸入襯底，避免蓋過主旋律
        v.attStepQ16 = 109;   // ~25ms @ 24kHz
        v.sustainQ16 = 54000;
        v.decMulQ15 = 32766;
        v.relMulQ15 = 32660;
        baseGain = 6200;
    } else {
        // Lead / Ch4 Guide / MicroFreak 練習代理音色：清晰明亮好辨識
        v.attStepQ16 = 683;   // ~4.0ms @ 24kHz
        v.sustainQ16 = 52000;
        v.decMulQ15 = 32758;
        v.relMulQ15 = 32500;
        baseGain = 13500;
    }

    uint32_t g = (static_cast<uint32_t>(vel) * static_cast<uint32_t>(chV) * static_cast<uint32_t>(baseGain)) / (127u * 127u);
    v.gainQ15 = static_cast<int32_t>(g);
}

void releaseMelodic(uint8_t ch, uint8_t note) {
    ch &= 0x0Fu;
    if (ch == arr::CH_DRUM) return;
    for (size_t i = 0; i < MAX_VOICES; i++) {
        MelVoice& v = g_voices[i];
        if (v.active && v.ch == ch && v.note == note && !v.released) {
            if (g_chSustain[ch]) {
                v.heldBySustain = true;
            } else {
                v.released = true;
            }
        }
    }
}

void handleEvt(const SynthEvt& e) {
    switch (e.type) {
    case EVT_NOTE_ON:
        if (e.ch == arr::CH_DRUM) triggerDrum(e.d1, e.d2);
        else triggerMelodic(e.ch, e.d1, e.d2);
        break;
    case EVT_NOTE_OFF:
        releaseMelodic(e.ch, e.d1);
        break;
    case EVT_CC: {
        uint8_t ch = e.ch & 0x0Fu;
        if (e.d1 == 7u && (ch < 4u || ch == arr::CH_DRUM)) {
            g_chVol[ch] = e.d2;
        } else if (e.d1 == 64u) {
            bool on = (e.d2 >= 64u);
            g_chSustain[ch] = on;
            if (!on) {
                for (size_t i = 0; i < MAX_VOICES; i++) {
                    if (g_voices[i].active && g_voices[i].ch == ch && g_voices[i].heldBySustain) {
                        g_voices[i].heldBySustain = false;
                        g_voices[i].released = true;
                    }
                }
            }
        } else if (e.d1 == 120u || e.d1 == 123u) {
            for (size_t i = 0; i < MAX_VOICES; i++) {
                if (g_voices[i].active && g_voices[i].ch == ch) {
                    g_voices[i].heldBySustain = false;
                    g_voices[i].released = true;
                }
            }
            if (ch == arr::CH_DRUM) {
                for (size_t i = 0; i < MAX_DRUMS; i++) g_drums[i].active = false;
            }
        }
        break;
    }
    case EVT_PBEND: {
        int32_t raw14 = (static_cast<int32_t>(e.d2) << 7) | static_cast<int32_t>(e.d1);
        g_chBend[e.ch & 0x0Fu] = static_cast<int16_t>(raw14 - 8192);
        break;
    }
    case EVT_ALL_OFF: {
        uint8_t ch = e.ch & 0x0Fu;
        g_chSustain[ch] = false;
        for (size_t i = 0; i < MAX_VOICES; i++) {
            if (g_voices[i].active && g_voices[i].ch == ch) {
                g_voices[i].heldBySustain = false;
                g_voices[i].released = true;
            }
        }
        if (ch == arr::CH_DRUM) {
            for (size_t i = 0; i < MAX_DRUMS; i++) g_drums[i].active = false;
        }
        break;
    }
    case EVT_PANIC:
        resetAllVoices();
        break;
    case EVT_CHIME:
        triggerMelodic(arr::CH_SOLO, 72u, 90u); // C5 提示音
        g_chimeTimer = 2400;                   // 100ms 後切至 G5
        g_chimeStage = 1u;
        break;
    default:
        break;
    }
}

void renderBlock(int16_t* out, size_t len) {
    for (size_t n = 0; n < len; n++) {
        if (g_chimeTimer > 0) {
            g_chimeTimer--;
            if (g_chimeTimer == 0) {
                if (g_chimeStage == 1u) {
                    releaseMelodic(arr::CH_SOLO, 72u);
                    triggerMelodic(arr::CH_SOLO, 79u, 96u); // G5
                    g_chimeTimer = 2880;                    // 120ms 後釋放 G5
                    g_chimeStage = 2u;
                } else {
                    releaseMelodic(arr::CH_SOLO, 79u);
                    g_chimeStage = 0u;
                    g_chimeTimer = -1;
                }
            }
        }

        int32_t mix = 0;

        // 1. 混音旋律聲部 (Bass / Keys / Pad / Solo & MicroFreak 代理)
        for (size_t i = 0; i < MAX_VOICES; i++) {
            MelVoice& v = g_voices[i];
            if (!v.active) continue;

            if (v.released) {
                v.envQ16 = (v.envQ16 * v.relMulQ15) >> 15;
                if (v.envQ16 < 160) {
                    v.active = false;
                    continue;
                }
            } else if (v.envStage == 0u) {
                v.envQ16 += v.attStepQ16;
                if (v.envQ16 >= 65536) {
                    v.envQ16 = 65536;
                    v.envStage = 1u;
                }
            } else if (v.envStage == 1u) {
                v.envQ16 = (v.envQ16 * v.decMulQ15) >> 15;
                if (v.envQ16 <= v.sustainQ16) {
                    v.envQ16 = v.sustainQ16;
                    v.envStage = 2u;
                }
            }
            v.fmEnvQ16 = (v.fmEnvQ16 * 32720) >> 15;

            uint32_t inc = v.baseInc;
            int16_t pb = g_chBend[v.ch];
            if (pb != 0) {
                // 標準 ±2 半音 (+12.25% / -10.91%)，避免 8x 過調與整數溢位
                int64_t coeff = (pb > 0) ? 16051LL : 14300LL;
                int64_t delta = (static_cast<int64_t>(inc) * static_cast<int64_t>(pb) * coeff) >> 30;
                inc = static_cast<uint32_t>(static_cast<int64_t>(inc) + delta);
            }

            int32_t sample = 0;
            if (v.kind == 1u) {
                // Bass：基頻 + 二倍/三倍諧波（低音 < 48 強化諧波讓 Cardputer 小喇叭清楚辨識音高）
                v.phase += inc;
                int32_t f1 = fastSin(v.phase);
                int32_t f2 = fastSin(v.phase << 1);
                int32_t f3 = fastSin(v.phase * 3u);
                int32_t h2w = (v.note < 48u) ? 20000 : 12000;
                int32_t h3w = ((v.fmEnvQ16 >> 3) + ((v.note < 48u) ? 9000 : 4000));
                int32_t raw = (f1 * 18000 + f2 * h2w + f3 * h3w) >> 15;
                v.lpState += ((raw - v.lpState) * 10500) >> 15;
                sample = v.lpState;
            } else if (v.kind == 0u) {
                // Keys (EP)：2-Op FM 合成，隨起音衰減為溫暖電鋼琴基音
                v.phase += inc;
                int32_t mod = fastSin(v.phase << 1);
                uint32_t fmShift = static_cast<uint32_t>(mod * (v.fmEnvQ16 >> 5)) << 9;
                int32_t s1 = fastSin(v.phase + fmShift);
                int32_t s2 = fastSin(v.phase << 1) >> 3;
                sample = s1 + s2;
            } else if (v.kind == 2u) {
                // Pad：雙失諧柔音振盪器
                v.phase += inc;
                v.phase2 += inc + (inc >> 8); // +0.39% 微幅合唱失諧
                sample = (fastSin(v.phase) + fastSin(v.phase2)) >> 1;
            } else {
                // Lead / Ch4 Guide / MicroFreak：明亮疊波 + 微幅顫音
                v.vibPhase += 560000u; // ~3.1 Hz
                int32_t vib = (fastSin(v.vibPhase) * static_cast<int32_t>(inc >> 10)) >> 15;
                v.phase += static_cast<uint32_t>(static_cast<int32_t>(inc) + (vib >> 1));
                int32_t f1 = fastSin(v.phase);
                int32_t f2 = fastSin(v.phase << 1) >> 2;
                int32_t f3 = fastSin(v.phase * 3u) >> 3;
                sample = (f1 * 22000 + (f2 + f3) * 16000) >> 15;
            }

            int32_t amp = (v.envQ16 * v.gainQ15) >> 16;
            mix += (sample * amp) >> 15;
        }

        // 2. 混音 GM 鼓組聲部
        for (size_t i = 0; i < MAX_DRUMS; i++) {
            DrumVoice& d = g_drums[i];
            if (!d.active) continue;

            d.sampleIdx++;
            d.envQ16 = (d.envQ16 * d.envDecQ15) >> 15;
            d.noiseEnvQ16 = (d.noiseEnvQ16 * d.noiseDecQ15) >> 15;
            if (d.envQ16 < 150 && d.noiseEnvQ16 < 150) {
                d.active = false;
                continue;
            }

            if (d.inc > d.incEnd) {
                d.inc = d.incEnd + static_cast<uint32_t>((static_cast<uint64_t>(d.inc - d.incEnd) * static_cast<uint64_t>(d.pitchDecQ15)) >> 15);
            }
            d.phase += d.inc;

            // Xorshift32 白噪聲 + 一階高通濾波
            uint32_t x = d.rng;
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            d.rng = x;
            int32_t white = static_cast<int32_t>(static_cast<int16_t>(x >> 16));
            int32_t hp = white - d.hpLastIn + ((d.hpLastOut * 27000) >> 15);
            if (hp > 32767) hp = 32767;
            if (hp < -32767) hp = -32767;
            d.hpLastIn = white;
            d.hpLastOut = hp;

            int32_t tone = fastSin(d.phase);
            if (d.inc2 != 0u) {
                // 獨立副振盪器累加相位，避免 32-bit 相位溢位產生金屬爆音
                d.phase2 += d.inc2;
                tone = (tone + fastSin(d.phase2)) >> 1;
            } else if (d.note == 35u || d.note == 36u) {
                // 大鼓輕微飽和二倍泛音，強化小喇叭低音穿透力
                tone = (tone * 24000 + (fastSin(d.phase << 1) * 9000)) >> 15;
            }

            int32_t nEnv = d.noiseEnvQ16;
            if (d.note == 39u && d.sampleIdx < 720u) {
                // Hand Clap 三連拍擊感 (0ms / 10ms / 20ms)
                uint32_t sub = d.sampleIdx % 240u;
                nEnv = (sub < 90u) ? 65536 : 18000;
            }

            int32_t tPart = (((tone * d.toneMixQ15) >> 15) * d.envQ16) >> 16;
            int32_t nPart = (((hp * d.noiseMixQ15) >> 15) * nEnv) >> 16;
            int32_t dSample = tPart + nPart;
            mix += (dSample * d.gainQ15) >> 15;
        }

        // 3. 軟性限幅防止同時多音和弦＋大鼓重擊削波失真
        if (mix > 24000) {
            mix = 24000 + ((mix - 24000) * 8000) / (8000 + (mix - 24000));
        } else if (mix < -24000) {
            int32_t neg = -mix - 24000;
            mix = -(24000 + (neg * 8000) / (8000 + neg));
        }
        if (mix > 32000) mix = 32000;
        if (mix < -32000) mix = -32000;
        out[n] = static_cast<int16_t>(mix);
    }
}

void spkSynthTask(void* arg) {
    (void)arg;
    bool spkActive = false;
    uint8_t bufIdx = 0;
    uint8_t lastVolPct = 0xFFu;

    for (;;) {
        if (!isEnabled() || g_pausedForLoad.load(std::memory_order_acquire)) {
            if (spkActive) {
                resetAllVoices();
                if (M5Cardputer.Speaker.isRunning()) {
                    M5Cardputer.Speaker.stop(0);
                    M5Cardputer.Speaker.end();
                }
                spkActive = false;
            }
            g_hwActive.store(false, std::memory_order_release);
            SynthEvt drop;
            while (g_evtQ && xQueueReceive(g_evtQ, &drop, 0) == pdTRUE) {
                if (drop.type == EVT_CC && drop.d1 == 7u && (drop.ch < 4u || drop.ch == arr::CH_DRUM)) {
                    g_chVol[drop.ch] = drop.d2;
                }
            }
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        if (!spkActive) {
            syncVolFromShadow();
            resetAllVoices();
            if (!M5Cardputer.Speaker.isRunning()) {
                M5Cardputer.Speaker.begin();
            }
            uint8_t vp = getVolumePct();
            uint8_t mv = static_cast<uint8_t>((static_cast<uint32_t>(vp) * 245u) / 100u);
            M5Cardputer.Speaker.setVolume(mv);
            lastVolPct = vp;
            spkActive = true;
            g_hwActive.store(true, std::memory_order_release);
            bufIdx = 0;
        }

        uint8_t curVp = getVolumePct();
        if (curVp != lastVolPct) {
            uint8_t mv = static_cast<uint8_t>((static_cast<uint32_t>(curVp) * 245u) / 100u);
            M5Cardputer.Speaker.setVolume(mv);
            lastVolPct = curVp;
        }

        SynthEvt evt;
        while (g_evtQ && xQueueReceive(g_evtQ, &evt, 0) == pdTRUE) {
            handleEvt(evt);
        }

        bool queued = false;
        while (M5Cardputer.Speaker.isPlaying(0) < 2) {
            renderBlock(g_pcmBuf[bufIdx], BLOCK_SAMPLES);
            M5Cardputer.Speaker.playRaw(g_pcmBuf[bufIdx], BLOCK_SAMPLES, SAMPLE_RATE, false, 1, 0, false);
            bufIdx = static_cast<uint8_t>((bufIdx + 1u) % NUM_BUFS);
            queued = true;
        }
        if (!queued) {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
}

void init() {
    if (g_inited) return;
    g_inited = true;

    for (int n = 0; n < 128; n++) {
        double freq = 440.0 * pow(2.0, (static_cast<double>(n) - 69.0) / 12.0);
        g_noteInc[n] = static_cast<uint32_t>(freq * (4294967296.0 / static_cast<double>(SAMPLE_RATE)));
    }
    for (int ch = 0; ch < 16; ch++) {
        g_shadowChVol[ch].store(100u, std::memory_order_relaxed);
    }
    syncVolFromShadow();
    resetAllVoices();

    g_evtQ = xQueueCreate(EVT_Q_LEN, sizeof(SynthEvt));
}

} // namespace spksynth

// ============================================================================
// 【模組 2】執行緒安全 SAM2695 UART 驅動與 MicroFreak 通道隔離 (Serial2)
// - 以 g_uartMutex 保護所有寫入操作，防止 24 PPQN Clock、伴奏排程與即時鍵盤訊號打架。
// - 對 MicroFreak 通道（預設 Ch 16）發送 CC 7 = 0，使 SAM2695 該軌完全靜音而不影響 MicroFreak。
// ============================================================================
namespace midiout {

SemaphoreHandle_t g_uartMutex = nullptr;
bool g_uartStarted = false;
bool g_swapPins = false;         // false: RX=G1, TX=G2 (預設); true: RX=G2, TX=G1
uint8_t g_mfChannel = 15;        // 0-based: 15 = Channel 16
uint8_t g_accompVolPct = 100;    // SAM2695 伴奏主音量比例 (20..120%)
bool g_faderCcEnabled = true;    // Ch 1 CC 64..67 推桿控制 SAM2695 四軌音量
bool g_padCtrlEnabled = true;    // Ch 10 Pad 9..12 / 1..4 遙控 Genos2 段落切換
uint8_t g_faderVol[4] = { 118, 110, 104, 76 }; // 0:Drum, 1:Bass, 2:Keys, 3:Pad
bool g_faderOverride[4] = { false, false, false, false };

void initMutex() {
    if (!g_uartMutex) g_uartMutex = xSemaphoreCreateMutex();
}

void uartSend1(uint8_t b) {
    if (!g_uartStarted) return;
    if (g_uartMutex) xSemaphoreTake(g_uartMutex, portMAX_DELAY);
    Serial2.write(b);
    if (g_uartMutex) xSemaphoreGive(g_uartMutex);
}

void uartSend2(uint8_t st, uint8_t d1) {
    if (!g_uartStarted) return;
    uint8_t buf[2] = { st, static_cast<uint8_t>(d1 & 0x7Fu) };
    if (g_uartMutex) xSemaphoreTake(g_uartMutex, portMAX_DELAY);
    Serial2.write(buf, 2);
    if (g_uartMutex) xSemaphoreGive(g_uartMutex);
}

void uartSend3(uint8_t st, uint8_t d1, uint8_t d2) {
    if (!g_uartStarted) return;
    uint8_t buf[3] = { st, static_cast<uint8_t>(d1 & 0x7Fu), static_cast<uint8_t>(d2 & 0x7Fu) };
    if (g_uartMutex) xSemaphoreTake(g_uartMutex, portMAX_DELAY);
    Serial2.write(buf, 3);
    if (g_uartMutex) xSemaphoreGive(g_uartMutex);
}

void uartSendRaw(const uint8_t* data, size_t len) {
    if (!g_uartStarted || !data || len == 0) return;
    if (g_uartMutex) xSemaphoreTake(g_uartMutex, portMAX_DELAY);
    Serial2.write(data, len);
    if (g_uartMutex) xSemaphoreGive(g_uartMutex);
}

inline void noteOn(uint8_t ch, uint8_t note, uint8_t vel) {
    uartSend3(static_cast<uint8_t>(0x90u | (ch & 0x0Fu)), note, vel);
    spksynth::onNoteOn(ch, note, vel);
}

inline void noteOff(uint8_t ch, uint8_t note) {
    uartSend3(static_cast<uint8_t>(0x80u | (ch & 0x0Fu)), note, 0);
    spksynth::onNoteOff(ch, note);
}

inline void cc(uint8_t ch, uint8_t ctrl, uint8_t val) {
    uartSend3(static_cast<uint8_t>(0xB0u | (ch & 0x0Fu)), ctrl, val);
    spksynth::onCc(ch, ctrl, val);
}

inline void progChange(uint8_t ch, uint8_t prog) {
    uartSend2(static_cast<uint8_t>(0xC0u | (ch & 0x0Fu)), prog);
}

inline void pitchBend(uint8_t ch, uint8_t lsb, uint8_t msb) {
    uartSend3(static_cast<uint8_t>(0xE0u | (ch & 0x0Fu)), lsb, msb);
    spksynth::onPitchBend(ch, lsb, msb);
}

inline void channelPressure(uint8_t ch, uint8_t val) {
    uartSend2(static_cast<uint8_t>(0xD0u | (ch & 0x0Fu)), val);
}

inline void allNotesOff(uint8_t ch) {
    cc(ch, 64, 0);  // Sustain Pedal Off (先釋放延音踏板再關音，避免外接音源殘留延音)
    cc(ch, 123, 0); // All Notes Off
    spksynth::onAllNotesOff(ch);
}

uint8_t scaleVol(uint8_t baseVol) {
    uint32_t v = (static_cast<uint32_t>(baseVol) * g_accompVolPct) / 100u;
    if (v > 127u) v = 127u;
    return static_cast<uint8_t>(v);
}

// 強制靜音 SAM2695 的未用通道與 MicroFreak 專用通道 (CC 7 = 0)
void applyChannelIsolation() {
    for (uint8_t ch = 4; ch < 16; ch++) {
        if (ch == arr::CH_DRUM) continue;
        cc(ch, 7, 0);
        cc(ch, 11, 0);
    }
    // 再對當前 MicroFreak 通道明確下達 CC 7 = 0
    cc(g_mfChannel, 7, 0);
}

void setTrackFader(uint8_t trkIdx, uint8_t val) {
    if (trkIdx >= 4u) return;
    static const uint8_t TRK_CH[4] = {
        arr::CH_DRUM, arr::CH_BASS, arr::CH_KEYS, arr::CH_PAD
    };
    g_faderVol[trkIdx] = val & 0x7Fu;
    g_faderOverride[trkIdx] = true;
    cc(TRK_CH[trkIdx], 7, scaleVol(g_faderVol[trkIdx]));
}

void resetFaderOverrides() {
    for (int i = 0; i < 4; i++) g_faderOverride[i] = false;
}

void applyStyleAndPatches(arr::AccompStyle style, uint8_t soloPatchIdx) {
    const arr::StylePatchSet& sp = arr::STYLE_PATCHES[style < arr::STYLE_COUNT ? style : 0];
    uint8_t soloProg = arr::SOLO_PATCHES[soloPatchIdx < arr::SOLO_PATCH_COUNT ? soloPatchIdx : 0].prog;

    // 若使用者尚未移動該軌推桿，則隨曲風同步更新預設音量
    if (!g_faderOverride[0]) g_faderVol[0] = sp.drumVol;
    if (!g_faderOverride[1]) g_faderVol[1] = sp.bassVol;
    if (!g_faderOverride[2]) g_faderVol[2] = sp.keysVol;
    if (!g_faderOverride[3]) g_faderVol[3] = sp.padVol;

    auto setupCh = [](uint8_t ch, uint8_t prog, uint8_t vol, uint8_t pan, uint8_t rev, uint8_t cho) {
        cc(ch, 0, 0);    // Bank Select MSB = 0 (GM)
        cc(ch, 32, 0);   // Bank Select LSB = 0
        progChange(ch, prog);
        cc(ch, 7, vol);
        cc(ch, 11, 127); // Expression
        cc(ch, 10, pan);
        cc(ch, 91, rev);
        cc(ch, 93, cho);
    };

    setupCh(arr::CH_KEYS, sp.keysProg, scaleVol(g_faderVol[2]), 56, sp.reverb, sp.chorus);
    setupCh(arr::CH_BASS, sp.bassProg, scaleVol(g_faderVol[1]), 64, 12, 0);
    setupCh(arr::CH_PAD,  sp.padProg,  scaleVol(g_faderVol[3]), 74, static_cast<uint8_t>(std::min<int>(127, sp.reverb + 20)), 40);
    setupCh(arr::CH_SOLO, soloProg,    112,                     64, 40, 20);

    // Ch 10 Drum Kit：設定 Bank 0 + 鼓組音色
    cc(arr::CH_DRUM, 0, 0);
    progChange(arr::CH_DRUM, sp.drumProg);
    cc(arr::CH_DRUM, 7, scaleVol(g_faderVol[0]));
    cc(arr::CH_DRUM, 11, 127);
    cc(arr::CH_DRUM, 91, 24);

    applyChannelIsolation();
}

void begin(bool swapPins, arr::AccompStyle style, uint8_t soloPatchIdx) {
    initMutex();
    g_swapPins = swapPins;
    if (g_uartStarted) {
        Serial2.end();
        delay(10);
    }
    int rxPin = g_swapPins ? 2 : 1;
    int txPin = g_swapPins ? 1 : 2;
    Serial2.begin(31250, SERIAL_8N1, rxPin, txPin);
    g_uartStarted = true;

    // 送出 GM Reset SysEx (F0 7E 7F 09 01 F7)
    static const uint8_t GM_RESET[6] = { 0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7 };
    uartSendRaw(GM_RESET, sizeof(GM_RESET));
    delay(55);

    applyStyleAndPatches(style, soloPatchIdx);
}

void panicAll() {
    for (uint8_t ch = 0; ch < 16; ch++) {
        allNotesOff(ch);
    }
    applyChannelIsolation();
    spksynth::onPanic();
}

} // namespace midiout

// ============================================================================
// 【模組 3】統一即時輸入佇列 + 非阻塞 BLE-MIDI Central + USB-MIDI Host
// - 預設使用 BLE-MIDI Central 連線原廠韌體 SMK-37 Pro，空出 USB-C 供行動電源使用。
// - 若需要使用雙頭 USB-C 有線直連，可於 3:SETUP 切換或按 [H] 啟用 USB Host。
// ============================================================================
namespace livein {

QueueHandle_t g_queue = nullptr;

inline void pushEvt(uint8_t st, uint8_t d1, uint8_t d2) {
    if (!g_queue) return;
    // 將 NoteOn vel=0 正規化為 NoteOff
    if ((st & 0xF0u) == 0x90u && d2 == 0) {
        st = static_cast<uint8_t>(0x80u | (st & 0x0Fu));
    }
    arr::LiveMidiEvt evt = { st, static_cast<uint8_t>(d1 & 0x7Fu), static_cast<uint8_t>(d2 & 0x7Fu) };
    xQueueSend(g_queue, &evt, 0);
}

// ----------------------------------------------------------------------------
// 【3A】非阻塞 BLE-MIDI Central (M-VAVE SMK-37 Pro 原廠韌體支援)
// ----------------------------------------------------------------------------
static const BLEUUID MIDI_SVC_UUID("03b80e5a-ede8-4b33-a751-6ce34ec4c700");
static const BLEUUID MIDI_CHR_UUID("7772e5db-3868-4112-a1a9-f2669d106bf3");

volatile bool g_bleInited = false;
volatile bool g_bleScanning = false;
volatile bool g_bleConnecting = false;
volatile bool g_bleConnected = false;
volatile bool g_bleFoundTarget = false;
char g_bleStatus[32] = "BLE Idle";
char g_bleDevName[24] = "SMK-37";

BLEAdvertisedDevice* g_targetDev = nullptr;
BLEClient* g_bleClient = nullptr;
BLERemoteCharacteristic* g_midiChar = nullptr;

void bleNotifyCallback(BLERemoteCharacteristic* pChar, uint8_t* pData, size_t len, bool isNotify) {
    (void)pChar;
    (void)isNotify;
    if (!pData || len < 3) return;

    // MMA BLE-MIDI 1.0 解碼狀態機（支援多音和弦合併封包與 Running Status）
    // pData[0] = Header (bit7=1), pData[1] = Timestamp Low (bit7=1)
    size_t i = 1;
    uint8_t runningStatus = 0;

    while (i < len) {
        uint8_t b = pData[i];
        if (b & 0x80u) {
            // 此處預期為 TimestampLow (0x80..0xFF)
            i++;
            if (i >= len) break;
            uint8_t nextB = pData[i];
            if (nextB & 0x80u) {
                // TimestampLow 後緊接完整 MIDI Status
                runningStatus = nextB;
                i++;
            } else {
                // TimestampLow 後緊接 Data byte -> Running Status (且帶有 Timestamp)
                if (runningStatus == 0) {
                    i++;
                    continue;
                }
            }
        } else {
            // 無前導 TimestampLow 的 Data byte -> Running Status 連續音符
            if (runningStatus == 0) {
                i++;
                continue;
            }
        }

        if (runningStatus >= 0xF0u) {
            // System Common / SysEx / RealTime 跳過處理
            if (runningStatus == 0xF0u) {
                while (i < len && pData[i] != 0xF7u) i++;
                if (i < len) i++;
            }
            runningStatus = 0;
            continue;
        }

        uint8_t cmd = runningStatus & 0xF0u;
        if (cmd == 0xC0u || cmd == 0xD0u) {
            if (i >= len) break;
            uint8_t d1 = pData[i++];
            pushEvt(runningStatus, d1, 0);
        } else if (cmd == 0x80u || cmd == 0x90u || cmd == 0xA0u || cmd == 0xB0u || cmd == 0xE0u) {
            if (i + 1 >= len) break;
            uint8_t d1 = pData[i++];
            uint8_t d2 = pData[i++];
            pushEvt(runningStatus, d1, d2);
        } else {
            break;
        }
    }
}

class BleClientCallbacks : public BLEClientCallbacks {
    void onConnect(BLEClient* c) override {
        (void)c;
    }
    void onDisconnect(BLEClient* c) override {
        (void)c;
        g_bleConnected = false;
        g_midiChar = nullptr;
        snprintf(g_bleStatus, sizeof(g_bleStatus), "BLE Disconnected");
    }
};

bool isLikelyMidiDevice(BLEAdvertisedDevice& dev) {
    if (dev.haveServiceUUID() && dev.isAdvertisingService(MIDI_SVC_UUID)) return true;
    String n = dev.getName();
    if (n.length() == 0) return false;
    String up = n;
    up.toUpperCase();
    return (up.indexOf("SMK") >= 0 || up.indexOf("M-VAVE") >= 0 ||
            up.indexOf("SINCO") >= 0 || up.indexOf("MIDI") >= 0);
}

class BleScanCallbacks : public BLEAdvertisedDeviceCallbacks {
    void onResult(BLEAdvertisedDevice advertisedDevice) override {
        if (g_bleFoundTarget) return;
        if (!isLikelyMidiDevice(advertisedDevice)) return;

        g_bleFoundTarget = true;
        String nm = advertisedDevice.getName();
        if (nm.length() > 0) {
            snprintf(g_bleDevName, sizeof(g_bleDevName), "%s", nm.c_str());
        } else {
            snprintf(g_bleDevName, sizeof(g_bleDevName), "BLE-MIDI");
        }
        if (g_targetDev) {
            delete g_targetDev;
            g_targetDev = nullptr;
        }
        g_targetDev = new BLEAdvertisedDevice(advertisedDevice);
        BLEDevice::getScan()->stop();
        g_bleScanning = false;
        snprintf(g_bleStatus, sizeof(g_bleStatus), "Found %s", g_bleDevName);
    }
};

void bleConnectTask(void* arg) {
    (void)arg;
    g_bleConnecting = true;
    snprintf(g_bleStatus, sizeof(g_bleStatus), "Connecting...");

    bool ok = false;
    if (g_targetDev) {
        if (!g_bleClient) {
            g_bleClient = BLEDevice::createClient();
            g_bleClient->setClientCallbacks(new BleClientCallbacks());
        }
        if (g_bleClient->connect(g_targetDev)) {
            g_bleClient->setMTU(185);
            BLERemoteService* svc = g_bleClient->getService(MIDI_SVC_UUID);
            if (svc) {
                g_midiChar = svc->getCharacteristic(MIDI_CHR_UUID);
                if (g_midiChar && g_midiChar->canNotify()) {
                    g_midiChar->registerForNotify(bleNotifyCallback, true);
                    ok = true;
                }
            }
            if (!ok) {
                g_bleClient->disconnect();
            }
        }
    }

    if (ok) {
        g_bleConnected = true;
        snprintf(g_bleStatus, sizeof(g_bleStatus), "BLE:%s", g_bleDevName);
    } else {
        g_bleConnected = false;
        g_midiChar = nullptr;
        snprintf(g_bleStatus, sizeof(g_bleStatus), "BLE Connect Fail");
    }
    g_bleConnecting = false;
    vTaskDelete(nullptr);
}

void bleScanCompleteCB(BLEScanResults scanResults) {
    (void)scanResults;
    g_bleScanning = false;
    BLEDevice::getScan()->clearResults();
    if (g_bleFoundTarget && g_targetDev && !g_bleConnected && !g_bleConnecting) {
        g_bleConnecting = true;
        if (xTaskCreatePinnedToCore(bleConnectTask, "ble_conn", 4096, nullptr, 2, nullptr, 0) != pdPASS) {
            g_bleConnecting = false;
            snprintf(g_bleStatus, sizeof(g_bleStatus), "BLE Task Fail");
        }
    } else if (!g_bleConnected && !g_bleConnecting) {
        snprintf(g_bleStatus, sizeof(g_bleStatus), "BLE Not Found");
    }
}

void initBle() {
    if (g_bleInited) return;
    BLEDevice::init("CardputerLive");
    BLEScan* pScan = BLEDevice::getScan();
    pScan->setAdvertisedDeviceCallbacks(new BleScanCallbacks());
    pScan->setActiveScan(true);
    pScan->setInterval(160);
    pScan->setWindow(80);
    g_bleInited = true;
}

void startBleScan() {
    if (g_bleScanning || g_bleConnecting) return;
    initBle();
    if (g_bleConnected && g_bleClient) {
        g_bleClient->disconnect();
        g_bleConnected = false;
        g_midiChar = nullptr;
    }
    g_bleFoundTarget = false;
    g_bleScanning = true;
    snprintf(g_bleStatus, sizeof(g_bleStatus), "Scanning BLE...");
    // ESP32 Core 3.x 非阻塞掃描：傳入 scanCompleteCB，絕不阻塞主迴圈伴奏
    BLEDevice::getScan()->start(5, &bleScanCompleteCB, false);
}

void disconnectBle() {
    if (g_bleScanning) {
        BLEDevice::getScan()->stop();
        g_bleScanning = false;
    }
    if (g_bleConnected && g_bleClient) {
        g_bleClient->disconnect();
    }
    g_bleConnected = false;
    g_midiChar = nullptr;
    snprintf(g_bleStatus, sizeof(g_bleStatus), "BLE Off");
}

// 載入 SD MIDI 前釋放暫存 BLE 掃描結果以騰出連續堆積記憶體（不中斷已連線鍵盤）
void pauseBleScanForLoad() {
    if (!g_bleInited) return;
    if (g_bleScanning) {
        BLEDevice::getScan()->stop();
        g_bleScanning = false;
    }
    BLEDevice::getScan()->clearResults();
}

// ----------------------------------------------------------------------------
// 【3B】USB-MIDI Host 驅動（有線備援模式，含 ESP32 Core 3.3.12 enumFilterCb）
// ----------------------------------------------------------------------------
constexpr uint8_t MIDI_USB_CLASS_AUDIO = 0x01;
constexpr uint8_t MIDI_USB_SUBCLASS_MIDISTREAMING = 0x03;
constexpr uint8_t MIDI_USB_DESC_INTERFACE = 0x04;
constexpr uint8_t MIDI_USB_DESC_ENDPOINT = 0x05;
constexpr uint8_t MIDI_USB_EP_TYPE_BULK = 0x02;

struct UsbState {
    bool initialized = false;
    volatile bool connected = false;
    volatile bool closing = false;
    uint16_t vid = 0;
    uint16_t pid = 0;
    char statusText[32] = "USB Wait...";

    usb_host_client_handle_t clientHdl = nullptr;
    usb_device_handle_t devHdl = nullptr;
    uint8_t midiIfNum = 0;
    bool ifClaimed = false;
    uint8_t epIn = 0;
    uint16_t epInMps = 64;
    usb_transfer_t* inXfer = nullptr;
};

UsbState g_usb;

void usbInCallback(usb_transfer_t* xfer) {
    if (!xfer) return;
    if (xfer->status == USB_TRANSFER_STATUS_COMPLETED && xfer->actual_num_bytes >= 4) {
        const uint8_t* buf = xfer->data_buffer;
        int n = xfer->actual_num_bytes;
        for (int i = 0; i + 3 < n; i += 4) {
            uint8_t cin = buf[i] & 0x0Fu;
            uint8_t b1 = buf[i + 1];
            uint8_t b2 = buf[i + 2];
            uint8_t b3 = buf[i + 3];
            // CIN 0x8..0xE 對應標準 2-byte 與 3-byte Channel Voice Messages
            if (cin >= 0x08u && cin <= 0x0Eu && (b1 & 0x80u)) {
                pushEvt(b1, b2, b3);
            }
        }
    }
    if (g_usb.connected && !g_usb.closing && g_usb.devHdl && g_usb.inXfer &&
        xfer->status != USB_TRANSFER_STATUS_NO_DEVICE &&
        xfer->status != USB_TRANSFER_STATUS_CANCELED) {
        usb_host_transfer_submit(g_usb.inXfer);
    }
}

bool parseUsbMidiEndpoint(const usb_config_desc_t* cfg) {
    if (!cfg) return false;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(cfg);
    size_t total = cfg->wTotalLength;
    size_t off = 0;
    bool inMidiIf = false;
    uint8_t foundIf = 0, foundIn = 0;
    uint16_t foundMps = 64;

    while (off + 2 <= total) {
        uint8_t bLen = p[off];
        uint8_t bType = p[off + 1];
        if (bLen < 2 || off + bLen > total) break;
        if (bType == MIDI_USB_DESC_INTERFACE && bLen >= 9) {
            uint8_t ifNum = p[off + 2];
            uint8_t altSet = p[off + 3];
            uint8_t cls = p[off + 5];
            uint8_t sub = p[off + 6];
            if (cls == MIDI_USB_CLASS_AUDIO && sub == MIDI_USB_SUBCLASS_MIDISTREAMING && altSet == 0) {
                inMidiIf = true;
                foundIf = ifNum;
                foundIn = 0;
            } else {
                if (inMidiIf && foundIn) break;
                inMidiIf = false;
            }
        } else if (inMidiIf && bType == MIDI_USB_DESC_ENDPOINT && bLen >= 7) {
            uint8_t epAddr = p[off + 2];
            uint8_t bmAttr = p[off + 3];
            uint16_t mps = static_cast<uint16_t>(p[off + 4]) | (static_cast<uint16_t>(p[off + 5]) << 8);
            if ((bmAttr & 0x03u) == MIDI_USB_EP_TYPE_BULK && (epAddr & 0x80u)) {
                if (!foundIn) {
                    foundIn = epAddr;
                    foundMps = (mps > 0 && mps <= 64) ? mps : 64;
                }
            }
        }
        off += bLen;
    }

    if (foundIn) {
        g_usb.midiIfNum = foundIf;
        g_usb.epIn = foundIn;
        g_usb.epInMps = foundMps;
        return true;
    }
    return false;
}

void cleanupUsbDevice() {
    g_usb.connected = false;
    g_usb.closing = true;
    if (g_usb.devHdl) {
        if (g_usb.epIn) {
            usb_host_endpoint_halt(g_usb.devHdl, g_usb.epIn);
            usb_host_endpoint_flush(g_usb.devHdl, g_usb.epIn);
        }
        if (g_usb.ifClaimed) {
            usb_host_interface_release(g_usb.clientHdl, g_usb.devHdl, g_usb.midiIfNum);
            g_usb.ifClaimed = false;
        }
        usb_host_device_close(g_usb.clientHdl, g_usb.devHdl);
        g_usb.devHdl = nullptr;
    }
    if (g_usb.inXfer) {
        usb_host_transfer_free(g_usb.inXfer);
        g_usb.inXfer = nullptr;
    }
    g_usb.vid = 0;
    g_usb.pid = 0;
    g_usb.epIn = 0;
    g_usb.closing = false;
    snprintf(g_usb.statusText, sizeof(g_usb.statusText), "USB Wait...");
}

void handleUsbNewDevice(uint8_t devAddr) {
    if (g_usb.devHdl) cleanupUsbDevice();
    if (usb_host_device_open(g_usb.clientHdl, devAddr, &g_usb.devHdl) != ESP_OK) return;

    const usb_device_desc_t* devDesc = nullptr;
    if (usb_host_get_device_descriptor(g_usb.devHdl, &devDesc) == ESP_OK && devDesc) {
        g_usb.vid = devDesc->idVendor;
        g_usb.pid = devDesc->idProduct;
        if (devDesc->bDeviceClass == 0x09) {
            snprintf(g_usb.statusText, sizeof(g_usb.statusText), "No USB Hub!");
            cleanupUsbDevice();
            return;
        }
    }

    const usb_config_desc_t* cfgDesc = nullptr;
    if (usb_host_get_active_config_descriptor(g_usb.devHdl, &cfgDesc) != ESP_OK ||
        !parseUsbMidiEndpoint(cfgDesc)) {
        snprintf(g_usb.statusText, sizeof(g_usb.statusText), "No USB MIDI IF");
        cleanupUsbDevice();
        return;
    }

    if (usb_host_interface_claim(g_usb.clientHdl, g_usb.devHdl, g_usb.midiIfNum, 0) != ESP_OK) {
        cleanupUsbDevice();
        return;
    }
    g_usb.ifClaimed = true;

    if (usb_host_transfer_alloc(g_usb.epInMps, 0, &g_usb.inXfer) != ESP_OK) {
        cleanupUsbDevice();
        return;
    }
    g_usb.inXfer->device_handle = g_usb.devHdl;
    g_usb.inXfer->bEndpointAddress = g_usb.epIn;
    g_usb.inXfer->callback = usbInCallback;
    g_usb.inXfer->context = nullptr;
    g_usb.inXfer->num_bytes = g_usb.epInMps;

    g_usb.connected = true;
    snprintf(g_usb.statusText, sizeof(g_usb.statusText), "USB:%04X:%04X", g_usb.vid, g_usb.pid);
    if (usb_host_transfer_submit(g_usb.inXfer) != ESP_OK) {
        cleanupUsbDevice();
    }
}

void usbClientEventCb(const usb_host_client_event_msg_t* msg, void* arg) {
    (void)arg;
    if (!msg) return;
    if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        handleUsbNewDevice(msg->new_dev.address);
    } else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
        if (msg->dev_gone.dev_hdl == g_usb.devHdl) cleanupUsbDevice();
    }
}

#ifdef CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
bool usbEnumFilterCb(const usb_device_desc_t* devDesc, uint8_t* bConfig) {
    (void)devDesc;
    (void)bConfig;
    return true;
}
#endif

void usbLibTask(void* arg) {
    (void)arg;
    while (true) {
        uint32_t flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
    }
}

void usbClientTask(void* arg) {
    (void)arg;
    while (true) {
        usb_host_client_handle_events(g_usb.clientHdl, pdMS_TO_TICKS(50));
        if (!g_usb.devHdl && g_usb.clientHdl) {
            uint8_t addrs[4] = {0};
            int numDevs = 0;
            if (usb_host_device_addr_list_fill(4, addrs, &numDevs) == ESP_OK && numDevs > 0) {
                handleUsbNewDevice(addrs[0]);
            }
        }
    }
}

void phyToSerialOnShutdown() {
#ifdef RTC_CNTL_SW_HW_USB_PHY_SEL_M
    CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG, RTC_CNTL_SW_HW_USB_PHY_SEL_M);
#endif
}

bool startUsbHost() {
    if (g_usb.initialized) return true;
    esp_register_shutdown_handler(phyToSerialOnShutdown);
#if ARDUINO_USB_MODE == 1 && ARDUINO_USB_CDC_ON_BOOT == 1
    Serial.end();
#endif
#ifdef USB_SERIAL_JTAG_CONF0_REG
    CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE | USB_SERIAL_JTAG_DP_PULLUP);
#endif

    usb_host_config_t hostCfg = {};
    hostCfg.skip_phy_setup = false;
    hostCfg.intr_flags = ESP_INTR_FLAG_LEVEL1;
#ifdef CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
    hostCfg.enum_filter_cb = usbEnumFilterCb;
#endif
    if (usb_host_install(&hostCfg) != ESP_OK) {
        snprintf(g_usb.statusText, sizeof(g_usb.statusText), "USB Host Fail");
        return false;
    }
    usb_host_client_config_t cliCfg = {};
    cliCfg.is_synchronous = false;
    cliCfg.max_num_event_msg = 8;
    cliCfg.async.client_event_callback = usbClientEventCb;
    if (usb_host_client_register(&cliCfg, &g_usb.clientHdl) != ESP_OK) {
        snprintf(g_usb.statusText, sizeof(g_usb.statusText), "USB Reg Fail");
        return false;
    }
    g_usb.initialized = true;
    xTaskCreatePinnedToCore(usbLibTask, "usb_lib", 3584, nullptr, 4, nullptr, 0);
    xTaskCreatePinnedToCore(usbClientTask, "usb_cli", 3584, nullptr, 4, nullptr, 0);
    snprintf(g_usb.statusText, sizeof(g_usb.statusText), "USB Host Ready");
    return true;
}

void initQueue() {
    if (!g_queue) g_queue = xQueueCreate(128, sizeof(arr::LiveMidiEvt));
}

} // namespace livein

// ============================================================================
// 【模組 4】無 PSRAM 兩階段 SMF (.mid) 串流解析器 & NTT 和弦辨識引擎
// - 複用穩定實證之 StreamMidReader + Tempo Map + IOI 無漂移量化演算法。
// - 最高支援 1024 拍（256 小節），全曲無需截斷。
// ============================================================================
namespace midiparse {

constexpr size_t MAX_TEMPOS       = 128;
constexpr size_t MAX_RAW_NOTES    = 2200;
constexpr size_t MAX_CLUSTERS     = 320;
constexpr size_t MAX_SMF_TRKS     = 16;
constexpr size_t MAX_MARKERS      = 32;
constexpr size_t MAX_CHORD_LABELS = 256;

struct TempoEvt {
    uint32_t tick = 0;
    uint32_t usPerQn = 500000u;
};

struct MarkerEvt {
    uint32_t tick = 0;
    char label[13] = {0};
};

struct ChordLabelEvt {
    uint32_t tick = 0;
    uint8_t rootPc = 0;
    uint8_t qual = 0;
    uint8_t bassPc = 0xFFu; // 0..11 = 斜線轉位低音, 0xFF = 無轉位(根音)
};

struct KeySigInfo {
    bool valid = false;
    int8_t sf = 0;
    uint8_t mi = 0;
};

struct MidiStyleProfile {
    bool hasTimeSig = false;
    uint8_t timeSigNum = 4;
    uint8_t timeSigDen = 4;

    uint32_t drumNotes = 0;
    uint32_t kickBeat[4] = {0, 0, 0, 0};
    uint32_t kickOffbeat = 0;
    uint32_t snareHits = 0;
    uint32_t rimHits = 0;
    uint32_t clapHits = 0;
    uint32_t rideHits = 0;
    uint32_t hhHits = 0;
    uint32_t tripletDrumHits = 0;
    uint32_t straight16DrumHits = 0;

    uint8_t progPiano = 0;
    uint8_t progEp = 0;
    uint8_t progAcouGtr = 0;
    uint8_t progCleanGtr = 0;
    uint8_t progDistGtr = 0;
    uint8_t progSlapBass = 0;
    uint8_t progSynthBass = 0;
    uint8_t progStrings = 0;
    uint8_t progSynthLead = 0;
    uint8_t progOrgan = 0;
};

struct RawNote {
    uint32_t startMs = 0;
    uint16_t durMs = 0;
    uint8_t pitch = 60;
    uint8_t vel = 100;
    inline uint32_t startUs() const { return startMs * 1000u; }
    inline uint32_t durUs() const { return static_cast<uint32_t>(durMs) * 1000u; }
};
static_assert(sizeof(RawNote) == 8, "RawNote must be 8 bytes");

inline RawNote makeRawNote(uint64_t sUs, uint64_t dUs, uint8_t pitch, uint8_t vel) {
    uint32_t sMs = static_cast<uint32_t>((sUs + 500ULL) / 1000ULL);
    uint64_t dMs = (dUs + 500ULL) / 1000ULL;
    if (dMs < 1ULL) dMs = 1ULL;
    if (dMs > 65535ULL) dMs = 65535ULL;
    return RawNote{ sMs, static_cast<uint16_t>(dMs), pitch, vel };
}

struct ChordCluster {
    uint32_t startUs = 0;
    uint32_t durUs = 0;
    uint8_t notes[4] = {0, 0, 0, 0};
    uint8_t count = 0;
    uint8_t rawPitches[8] = {0};
    uint8_t rawPCount = 0;
    uint8_t vel = 100;
    uint8_t bassNote = 0;
    uint8_t rootPc = 0;
    uint8_t qual = 0;
};

struct ActiveMidiNote {
    bool active = false;
    uint8_t ch = 0;
    uint8_t pitch = 0;
    uint8_t vel = 100;
    uint32_t startTick = 0;
};

struct TrackScanInfo {
    uint32_t startOff = 0;
    uint32_t length = 0;
    uint32_t noteCount = 0;
    uint32_t polyCount = 0;
    uint32_t simul3Count = 0;
    uint32_t simulRun = 1;
    uint32_t prevNoteTick = 0;
    uint64_t pitchSum = 0;
    uint32_t minTick = 0xFFFFFFFFu;
    uint32_t maxTick = 0;
    char name[24] = {0};
};

struct StreamMidReader {
    File& f;
    uint32_t fileSize = 0;
    uint32_t basePos = 0;
    size_t bufPos = 0;
    size_t bufLen = 0;
    uint8_t buf[256];

    explicit StreamMidReader(File& file) : f(file), fileSize(static_cast<uint32_t>(file.size())) {}

    bool seekAbs(uint32_t pos) {
        if (pos > fileSize || !f.seek(pos)) return false;
        basePos = pos;
        bufPos = 0;
        bufLen = 0;
        return true;
    }

    uint32_t tellAbs() const { return basePos + static_cast<uint32_t>(bufPos); }

    int readByte() {
        if (bufPos >= bufLen) {
            basePos += static_cast<uint32_t>(bufLen);
            bufPos = 0;
            bufLen = f.read(buf, sizeof(buf));
            if (bufLen == 0) return -1;
        }
        return buf[bufPos++];
    }

    bool readBytes(uint8_t* dst, size_t n) {
        for (size_t i = 0; i < n; i++) {
            int c = readByte();
            if (c < 0) return false;
            dst[i] = static_cast<uint8_t>(c);
        }
        return true;
    }

    bool skip(uint32_t n) {
        uint32_t cur = tellAbs();
        if (cur + n > fileSize) return false;
        size_t avail = bufLen - bufPos;
        if (n <= avail) {
            bufPos += n;
            return true;
        }
        return seekAbs(cur + n);
    }

    bool readU16BE(uint16_t& out) {
        int a = readByte(), b = readByte();
        if (a < 0 || b < 0) return false;
        out = (static_cast<uint16_t>(a) << 8) | static_cast<uint16_t>(b);
        return true;
    }

    bool readU32BE(uint32_t& out) {
        int a = readByte(), b = readByte(), c = readByte(), d = readByte();
        if (a < 0 || b < 0 || c < 0 || d < 0) return false;
        out = (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(b) << 16) |
              (static_cast<uint32_t>(c) << 8) | static_cast<uint32_t>(d);
        return true;
    }

    bool readVLQ(uint32_t& out) {
        out = 0;
        for (int i = 0; i < 4; i++) {
            int b = readByte();
            if (b < 0) return false;
            out = (out << 7) | static_cast<uint32_t>(b & 0x7Fu);
            if (!(b & 0x80u)) return true;
        }
        return true;
    }
};

uint8_t shiftIntoBassRange(uint8_t pitch) {
    int p = static_cast<int>(pitch) - 12;
    while (p < 36) p += 12;
    while (p > 55) p -= 12;
    if (p < 28) p = 36;
    if (p > 58) p = 48;
    return static_cast<uint8_t>(p);
}

bool nameContainsCI(const char* haystack, const char* needle) {
    if (!haystack || !needle || !needle[0]) return false;
    size_t nLen = strlen(needle);
    for (size_t i = 0; haystack[i]; i++) {
        size_t j = 0;
        while (j < nLen && haystack[i + j] &&
               tolower(static_cast<unsigned char>(haystack[i + j])) ==
               tolower(static_cast<unsigned char>(needle[j]))) {
            j++;
        }
        if (j == nLen) return true;
    }
    return false;
}

uint16_t buildScaleMaskFromKeySig(const KeySigInfo& ks) {
    if (!ks.valid) return 0u;
    int majPc = ((static_cast<int>(ks.sf) * 7) % 12 + 12) % 12;
    int tonic = ks.mi ? ((majPc + 9) % 12) : majPc;
    static const uint8_t MAJ_IV[7] = { 0, 2, 4, 5, 7, 9, 11 };
    static const uint8_t MIN_IV[7] = { 0, 2, 3, 5, 7, 8, 10 };
    const uint8_t* iv = ks.mi ? MIN_IV : MAJ_IV;
    uint16_t mask = 0u;
    for (int i = 0; i < 7; i++) {
        mask |= static_cast<uint16_t>(1u << ((tonic + iv[i]) % 12));
    }
    return mask;
}

// 解析 app.py 寫入 Chord 軌的和弦名稱標籤 (如 Em, F#m7, Bbmaj7, G/B, Dm7/G)
bool parseChordSymbolLabel(const char* s, size_t len, uint8_t& outRootPc, uint8_t& outQual, uint8_t* outBassPc = nullptr) {
    if (outBassPc) *outBassPc = 0xFFu;
    if (!s || len == 0) return false;
    size_t st = 0;
    while (st < len && (s[st] == ' ' || s[st] == '\t' || s[st] == '\r' || s[st] == '\n')) st++;
    while (len > st && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n' || s[len - 1] == '\0')) {
        len--;
    }
    if (len <= st) return false;

    auto parseNotePc = [](const char* p, size_t maxLen, size_t& consumed) -> int {
        if (maxLen == 0) return -1;
        char c0 = static_cast<char>(toupper(static_cast<unsigned char>(p[0])));
        int pc = -1;
        switch (c0) {
            case 'C': pc = 0; break;
            case 'D': pc = 2; break;
            case 'E': pc = 4; break;
            case 'F': pc = 5; break;
            case 'G': pc = 7; break;
            case 'A': pc = 9; break;
            case 'B': pc = 11; break;
            default: return -1;
        }
        consumed = 1;
        if (maxLen > 1) {
            if (p[1] == '#') {
                pc = (pc + 1) % 12;
                consumed = 2;
            } else if (p[1] == 'b') {
                pc = (pc + 11) % 12;
                consumed = 2;
            }
        }
        return pc;
    };

    size_t rootConsumed = 0;
    int basePc = parseNotePc(s + st, len - st, rootConsumed);
    if (basePc < 0) return false;
    size_t idx = st + rootConsumed;

    // 解析斜線和弦轉位低音 (如 G/B -> root=G, bass=B)
    size_t slashPos = idx;
    while (slashPos < len && s[slashPos] != '/') slashPos++;
    size_t sufLen = slashPos - idx;
    if (sufLen >= 12) return false;

    uint8_t parsedBass = 0xFFu;
    if (slashPos + 1u < len) {
        size_t bSt = slashPos + 1u;
        while (bSt < len && (s[bSt] == ' ' || s[bSt] == '\t')) bSt++;
        size_t bConsumed = 0;
        int bPc = parseNotePc(s + bSt, len - bSt, bConsumed);
        if (bPc >= 0 && bSt + bConsumed == len) {
            parsedBass = static_cast<uint8_t>(bPc);
        }
    }

    char sufRaw[12];
    char sufLow[12];
    for (size_t k = 0; k < sufLen; k++) {
        sufRaw[k] = s[idx + k];
        sufLow[k] = static_cast<char>(tolower(static_cast<unsigned char>(s[idx + k])));
    }
    sufRaw[sufLen] = '\0';
    sufLow[sufLen] = '\0';

    uint8_t q = arr::QUAL_MAJ;
    if (sufLen == 0 || strcmp(sufLow, "maj") == 0 || strcmp(sufLow, "6") == 0 ||
        strcmp(sufLow, "add9") == 0 || strcmp(sufLow, "5") == 0 ||
        strcmp(sufLow, "aug") == 0 || strcmp(sufLow, "+") == 0) {
        q = arr::QUAL_MAJ;
    } else if (strcmp(sufRaw, "M7") == 0 || strcmp(sufLow, "maj7") == 0 ||
               strcmp(sufLow, "maj9") == 0 || strcmp(sufLow, "maj13") == 0) {
        q = arr::QUAL_MAJ7;
    } else if (strcmp(sufLow, "m") == 0 || strcmp(sufLow, "min") == 0 ||
               strcmp(sufLow, "minor") == 0 || strcmp(sufLow, "-") == 0 ||
               strcmp(sufLow, "m6") == 0 || strcmp(sufLow, "madd9") == 0) {
        q = arr::QUAL_MIN;
    } else if (strcmp(sufLow, "m7") == 0 || strcmp(sufLow, "min7") == 0 || strcmp(sufLow, "-7") == 0 ||
               strcmp(sufLow, "m9") == 0 || strcmp(sufLow, "m11") == 0) {
        q = arr::QUAL_MIN7;
    } else if (strcmp(sufLow, "dim") == 0 || strcmp(sufLow, "dim7") == 0 || strcmp(sufLow, "m7b5") == 0) {
        q = arr::QUAL_DIM;
    } else if (strcmp(sufLow, "sus4") == 0 || strcmp(sufLow, "sus") == 0 ||
               strcmp(sufLow, "7sus4") == 0 || strcmp(sufLow, "sus2") == 0) {
        q = arr::QUAL_SUS4;
    } else if (strcmp(sufLow, "7") == 0 || strcmp(sufLow, "dom7") == 0 ||
               strcmp(sufLow, "9") == 0 || strcmp(sufLow, "13") == 0 ||
               strcmp(sufLow, "7b9") == 0 || strcmp(sufLow, "7#9") == 0 || strcmp(sufLow, "7#5") == 0) {
        q = arr::QUAL_DOM7;
    } else {
        return false;
    }

    outRootPc = static_cast<uint8_t>(basePc);
    outQual = q;
    if (outBassPc) *outBassPc = parsedBass;
    return true;
}

void mapMarkerLabelToRoleAndEnergy(const char* label, uint8_t& outRole, uint8_t& outEnergy) {
    if (!label) {
        outRole = arr::ROLE_VERSE_A;
        outEnergy = 0u;
        return;
    }
    if (nameContainsCI(label, "outro") || nameContainsCI(label, "ending") || nameContainsCI(label, "fade")) {
        outRole = arr::ROLE_OUTRO;
        outEnergy = 0u;
        return;
    }
    if (nameContainsCI(label, "intro") && !nameContainsCI(label, "drum")) {
        outRole = arr::ROLE_INTRO;
        outEnergy = 0u;
        return;
    }
    if (nameContainsCI(label, "interlude") || nameContainsCI(label, "inst") || nameContainsCI(label, "turn")) {
        outRole = arr::ROLE_INTERLUDE;
        outEnergy = 1u;
        return;
    }
    if (nameContainsCI(label, "chorus 2") || nameContainsCI(label, "chorus 3") ||
        nameContainsCI(label, "chorus 4") || nameContainsCI(label, "solo") ||
        nameContainsCI(label, "final") || nameContainsCI(label, "climax")) {
        outRole = arr::ROLE_CLIMAX;
        outEnergy = 3u;
        return;
    }
    if (nameContainsCI(label, "chorus")) {
        outRole = arr::ROLE_CHORUS;
        outEnergy = 2u;
        return;
    }
    if (nameContainsCI(label, "pre") || nameContainsCI(label, "build")) {
        outRole = arr::ROLE_PRE_CHORUS;
        outEnergy = 1u;
        return;
    }
    if (nameContainsCI(label, "verse b") || nameContainsCI(label, "verse 2") ||
        nameContainsCI(label, "verse 3") || nameContainsCI(label, "bridge")) {
        outRole = arr::ROLE_VERSE_B;
        outEnergy = 1u;
        return;
    }
    outRole = arr::ROLE_VERSE_A;
    outEnergy = 0u;
}

uint8_t mapMarkerLabelToEnergy(const char* label) {
    uint8_t role = 0, en = 0;
    mapMarkerLabelToRoleAndEnergy(label, role, en);
    return en;
}

// 共用 NTT 和弦根音與性質辨識器（同時支援離線 SMF、調內平手消歧與即時左手 Split 辨識）
void detectChordRootAndQual(const uint8_t* pitches, size_t nPitches, uint8_t bassHint,
                            uint8_t& outRootPc, uint8_t& outQual, uint16_t scaleMask = 0u) {
    if (!pitches || nPitches == 0) {
        outRootPc = bassHint % 12u;
        outQual = arr::QUAL_MAJ;
        return;
    }
    uint16_t pcMask = 0;
    for (size_t i = 0; i < nPitches; i++) {
        pcMask |= static_cast<uint16_t>(1u << (pitches[i] % 12u));
    }
    uint8_t bassPc = bassHint % 12u;
    uint8_t lowPc = pitches[0] % 12u;

    struct ChordTmpl { uint16_t mask; uint8_t qual; bool has7th; };
    static const ChordTmpl TMPLS[7] = {
        { (1u << 0) | (1u << 4) | (1u << 7),              arr::QUAL_MAJ,  false },
        { (1u << 0) | (1u << 3) | (1u << 7),              arr::QUAL_MIN,  false },
        { (1u << 0) | (1u << 4) | (1u << 7) | (1u << 10), arr::QUAL_DOM7, true  },
        { (1u << 0) | (1u << 4) | (1u << 7) | (1u << 11), arr::QUAL_MAJ7, true  },
        { (1u << 0) | (1u << 3) | (1u << 7) | (1u << 10), arr::QUAL_MIN7, true  },
        { (1u << 0) | (1u << 3) | (1u << 6),              arr::QUAL_DIM,  false },
        { (1u << 0) | (1u << 5) | (1u << 7),              arr::QUAL_SUS4, false }
    };

    int bestScore = -1000;
    uint8_t bestRoot = bassPc;
    uint8_t bestQual = arr::QUAL_MAJ;
    for (uint8_t r = 0; r < 12; r++) {
        if (!((pcMask >> r) & 1u) && r != bassPc) continue;
        uint16_t rot = static_cast<uint16_t>(((pcMask >> r) | (pcMask << (12u - r))) & 0x0FFFu);
        for (uint8_t ti = 0; ti < 7; ti++) {
            uint16_t m = TMPLS[ti].mask;
            if (TMPLS[ti].has7th && !(rot & ((1u << 10) | (1u << 11)))) continue;
            int hits = __builtin_popcount(rot & m);
            int extras = __builtin_popcount(rot & ~m);
            int score = hits * 4 - extras * 2;
            if (r == bassPc) score += 3;
            if (r == lowPc) score += 1;
            if (TMPLS[ti].has7th && (rot & m) == m) score += 2;
            // 若和弦缺少三音導致大/小三和弦平手，依歌曲調內音階消歧 (例如 Em/G 調下 E 判為 Em)
            if (scaleMask != 0u && !(rot & ((1u << 3) | (1u << 4)))) {
                bool diatMin3 = ((scaleMask >> ((r + 3u) % 12u)) & 1u) != 0;
                bool diatMaj3 = ((scaleMask >> ((r + 4u) % 12u)) & 1u) != 0;
                if (TMPLS[ti].qual == arr::QUAL_MIN && diatMin3 && !diatMaj3) score += 1;
                if (TMPLS[ti].qual == arr::QUAL_MAJ && diatMaj3 && !diatMin3) score += 1;
            }
            if (score > bestScore) {
                bestScore = score;
                bestRoot = r;
                bestQual = TMPLS[ti].qual;
            }
        }
    }
    outRootPc = bestRoot;
    outQual = bestQual;
}

uint64_t tickToUs(uint32_t tick, uint16_t ppqn, const TempoEvt* tempos, size_t tempoCount) {
    uint64_t us = 0;
    uint32_t prevTick = 0;
    uint32_t curTempo = (tempoCount > 0) ? tempos[0].usPerQn : 500000u;
    for (size_t i = 0; i < tempoCount; i++) {
        if (tempos[i].tick >= tick) break;
        if (tempos[i].tick > prevTick) {
            uint64_t dt = tempos[i].tick - prevTick;
            us += (dt * curTempo) / ppqn;
            prevTick = tempos[i].tick;
        }
        curTempo = tempos[i].usPerQn;
    }
    if (tick > prevTick) {
        uint64_t dt = tick - prevTick;
        us += (dt * curTempo) / ppqn;
    }
    return us;
}

bool scanOrExtractTrack(StreamMidReader& r, uint32_t trkStart, uint32_t trkLen, uint16_t ppqn,
                        TempoEvt* tempos, size_t* tempoCount, TrackScanInfo* stats,
                        bool extractNotes, const TempoEvt* sortedTempos, size_t sortedTempoCount,
                        RawNote* outNotes, size_t* outCount, size_t maxOutNotes,
                        MarkerEvt* markers = nullptr, size_t* markerCount = nullptr,
                        size_t maxMarkers = 0, KeySigInfo* keySig = nullptr,
                        ChordLabelEvt* outLabels = nullptr, size_t* outLabelCount = nullptr,
                        size_t maxLabels = 0, MidiStyleProfile* styleProf = nullptr) {
    if (!r.seekAbs(trkStart)) return false;
    uint32_t endOff = trkStart + trkLen;
    uint32_t tick = 0;
    uint8_t runningStatus = 0;
    ActiveMidiNote act[16];
    uint32_t chordTolTick = std::max<uint32_t>(2u, static_cast<uint32_t>(ppqn) / 16u);

    while (r.tellAbs() < endOff) {
        uint32_t dt = 0;
        if (!r.readVLQ(dt)) break;
        tick += dt;
        int stRaw = r.readByte();
        if (stRaw < 0) break;
        uint8_t st = static_cast<uint8_t>(stRaw);
        uint8_t d1 = 0;
        bool haveD1 = false;

        if (st < 0x80u) {
            if (runningStatus == 0) break;
            d1 = st;
            haveD1 = true;
            st = runningStatus;
        } else {
            if (st < 0xF0u) runningStatus = st;
            else runningStatus = 0;
        }

        if (st == 0xFFu) {
            int mtRaw = r.readByte();
            uint32_t ml = 0;
            if (mtRaw < 0 || !r.readVLQ(ml)) break;
            if (mtRaw == 0x51 && ml == 3 && tempos && tempoCount && *tempoCount < MAX_TEMPOS) {
                uint8_t td[3];
                if (!r.readBytes(td, 3)) break;
                uint32_t us = (static_cast<uint32_t>(td[0]) << 16) |
                              (static_cast<uint32_t>(td[1]) << 8) | static_cast<uint32_t>(td[2]);
                if (us > 10000u && us < 2000000u) {
                    tempos[*tempoCount].tick = tick;
                    tempos[*tempoCount].usPerQn = us;
                    (*tempoCount)++;
                }
            } else if (mtRaw == 0x58 && ml >= 2 && styleProf && !styleProf->hasTimeSig) {
                uint8_t ts[4] = { 4, 2, 24, 8 };
                size_t take = std::min<size_t>(ml, 4u);
                if (!r.readBytes(ts, take)) break;
                if (ml > take && !r.skip(ml - static_cast<uint32_t>(take))) break;
                if (ts[0] > 0 && ts[1] <= 5) {
                    styleProf->hasTimeSig = true;
                    styleProf->timeSigNum = ts[0];
                    styleProf->timeSigDen = static_cast<uint8_t>(1u << ts[1]);
                }
            } else if (mtRaw == 0x03 && ml > 0 && stats) {
                size_t take = std::min<size_t>(ml, sizeof(stats->name) - 1u);
                if (take > 0 && !r.readBytes(reinterpret_cast<uint8_t*>(stats->name), take)) break;
                stats->name[take] = '\0';
                if (ml > take && !r.skip(ml - static_cast<uint32_t>(take))) break;
            } else if (mtRaw == 0x06 && ml > 0 && markers && markerCount && *markerCount < maxMarkers) {
                MarkerEvt& mk = markers[*markerCount];
                mk.tick = tick;
                size_t take = std::min<size_t>(ml, sizeof(mk.label) - 1u);
                if (take > 0 && !r.readBytes(reinterpret_cast<uint8_t*>(mk.label), take)) break;
                mk.label[take] = '\0';
                if (ml > take && !r.skip(ml - static_cast<uint32_t>(take))) break;
                (*markerCount)++;
            } else if (mtRaw == 0x59 && ml == 2 && keySig) {
                uint8_t kd[2];
                if (!r.readBytes(kd, 2)) break;
                keySig->valid = true;
                keySig->sf = static_cast<int8_t>(kd[0]);
                keySig->mi = (kd[1] != 0) ? 1u : 0u;
            } else if ((mtRaw == 0x05 || mtRaw == 0x01) && ml > 0 && outLabels && outLabelCount && *outLabelCount < maxLabels) {
                char lbuf[24];
                size_t take = std::min<size_t>(ml, sizeof(lbuf) - 1u);
                if (take > 0 && !r.readBytes(reinterpret_cast<uint8_t*>(lbuf), take)) break;
                lbuf[take] = '\0';
                if (ml > take && !r.skip(ml - static_cast<uint32_t>(take))) break;
                uint8_t rPc = 0, q = 0, bPc = 0xFFu;
                if (parseChordSymbolLabel(lbuf, take, rPc, q, &bPc)) {
                    outLabels[*outLabelCount] = { tick, rPc, q, bPc };
                    (*outLabelCount)++;
                }
            } else {
                if (!r.skip(ml)) break;
            }
            if (mtRaw == 0x2F) break;
        } else if (st == 0xF0u || st == 0xF7u) {
            uint32_t sl = 0;
            if (!r.readVLQ(sl) || !r.skip(sl)) break;
        } else {
            uint8_t cmd = st & 0xF0u;
            uint8_t ch = st & 0x0Fu;
            if (!haveD1) {
                int d1Raw = r.readByte();
                if (d1Raw < 0) break;
                d1 = static_cast<uint8_t>(d1Raw);
            }
            uint8_t d2 = 0;
            if (cmd != 0xC0u && cmd != 0xD0u) {
                int d2Raw = r.readByte();
                if (d2Raw < 0) break;
                d2 = static_cast<uint8_t>(d2Raw);
            }

            // 記錄非鼓軌之 GM Program Change 作為曲風辨識線索
            if (cmd == 0xC0u && ch != 9u && styleProf) {
                uint8_t p = d1 & 0x7Fu;
                if (p <= 3u) styleProf->progPiano++;
                else if (p >= 4u && p <= 7u) styleProf->progEp++;
                else if (p >= 16u && p <= 23u) styleProf->progOrgan++;
                else if (p == 24u || p == 25u) styleProf->progAcouGtr++;
                else if (p >= 26u && p <= 28u) styleProf->progCleanGtr++;
                else if (p >= 29u && p <= 31u) styleProf->progDistGtr++;
                else if (p == 36u || p == 37u) styleProf->progSlapBass++;
                else if (p == 38u || p == 39u) styleProf->progSynthBass++;
                else if (p >= 48u && p <= 51u) styleProf->progStrings++;
                else if (p >= 80u && p <= 95u) styleProf->progSynthLead++;
            }

            // Ch 10 鼓軌：零記憶體收集鼓組指紋（供自動曲風辨識），不混入和弦抽取
            if (ch == 9u) {
                if (cmd == 0x90u && d2 > 0 && styleProf && ppqn > 0) {
                    styleProf->drumNotes++;
                    uint32_t beatInBar = (tick / ppqn) & 3u;
                    uint32_t posInBeat = tick % ppqn;
                    uint32_t q16 = (posInBeat * 4u + ppqn / 2u) / ppqn;
                    uint32_t q12 = (posInBeat * 3u + ppqn / 2u) / ppqn;
                    uint32_t err16 = (posInBeat * 4u > q16 * ppqn) ? (posInBeat * 4u - q16 * ppqn) : (q16 * ppqn - posInBeat * 4u);
                    uint32_t err12 = (posInBeat * 3u > q12 * ppqn) ? (posInBeat * 3u - q12 * ppqn) : (q12 * ppqn - posInBeat * 3u);
                    if ((q12 == 1u || q12 == 2u) && err12 * 4u < err16 * 3u) {
                        styleProf->tripletDrumHits++;
                    } else if (q16 == 1u || q16 == 3u) {
                        styleProf->straight16DrumHits++;
                    }
                    if (d1 == 35u || d1 == 36u) {
                        if (posInBeat < ppqn / 4u || posInBeat > (ppqn * 3u) / 4u) {
                            uint32_t bSlot = (posInBeat > (ppqn * 3u) / 4u) ? ((beatInBar + 1u) & 3u) : beatInBar;
                            styleProf->kickBeat[bSlot]++;
                        } else {
                            styleProf->kickOffbeat++;
                        }
                    } else if (d1 == 38u || d1 == 40u) styleProf->snareHits++;
                    else if (d1 == 37u) styleProf->rimHits++;
                    else if (d1 == 39u) styleProf->clapHits++;
                    else if (d1 == 51u || d1 == 53u || d1 == 59u) styleProf->rideHits++;
                    else if (d1 == 42u || d1 == 44u || d1 == 46u) styleProf->hhHits++;
                }
                continue;
            }

            if (cmd == 0x90u && d2 > 0) {
                if (stats) {
                    if (stats->noteCount > 0 && tick >= stats->prevNoteTick &&
                        (tick - stats->prevNoteTick) <= chordTolTick) {
                        stats->polyCount++;
                        stats->simulRun++;
                        if (stats->simulRun == 3u) stats->simul3Count++;
                    } else {
                        stats->simulRun = 1u;
                    }
                    stats->prevNoteTick = tick;
                    stats->noteCount++;
                    stats->pitchSum += d1;
                    if (tick < stats->minTick) stats->minTick = tick;
                    if (tick > stats->maxTick) stats->maxTick = tick;
                }
                if (extractNotes && outNotes && outCount) {
                    int freeIdx = -1;
                    int oldestIdx = 0;
                    uint32_t oldestTick = 0xFFFFFFFFu;
                    for (int k = 0; k < 16; k++) {
                        if (act[k].active && act[k].ch == ch && act[k].pitch == d1) {
                            if (*outCount < maxOutNotes) {
                                uint64_t sUs = tickToUs(act[k].startTick, ppqn, sortedTempos, sortedTempoCount);
                                uint64_t eUs = tickToUs(tick, ppqn, sortedTempos, sortedTempoCount);
                                outNotes[*outCount] = makeRawNote(
                                    sUs, eUs > sUs ? eUs - sUs : 10000ULL,
                                    act[k].pitch, act[k].vel);
                                (*outCount)++;
                            }
                            act[k].active = false;
                        }
                        if (!act[k].active && freeIdx < 0) freeIdx = k;
                        if (act[k].active && act[k].startTick < oldestTick) {
                            oldestTick = act[k].startTick;
                            oldestIdx = k;
                        }
                    }
                    if (freeIdx < 0) {
                        // 活動槽滿時搶佔最舊音符並先行結算，避免漏收 NoteOff 導致後續音符全掉
                        if (act[oldestIdx].active && *outCount < maxOutNotes) {
                            uint64_t sUs = tickToUs(act[oldestIdx].startTick, ppqn, sortedTempos, sortedTempoCount);
                            uint64_t eUs = tickToUs(tick, ppqn, sortedTempos, sortedTempoCount);
                            outNotes[*outCount] = makeRawNote(
                                sUs, eUs > sUs ? eUs - sUs : 10000ULL,
                                act[oldestIdx].pitch, act[oldestIdx].vel);
                            (*outCount)++;
                        }
                        freeIdx = oldestIdx;
                    }
                    act[freeIdx] = { true, ch, d1, d2, tick };
                }
            } else if (cmd == 0x80u || (cmd == 0x90u && d2 == 0)) {
                if (extractNotes && outNotes && outCount) {
                    for (int k = 0; k < 16; k++) {
                        if (act[k].active && act[k].ch == ch && act[k].pitch == d1) {
                            if (*outCount < maxOutNotes) {
                                uint64_t sUs = tickToUs(act[k].startTick, ppqn, sortedTempos, sortedTempoCount);
                                uint64_t eUs = tickToUs(tick, ppqn, sortedTempos, sortedTempoCount);
                                outNotes[*outCount] = makeRawNote(
                                    sUs, eUs > sUs ? eUs - sUs : 10000ULL,
                                    act[k].pitch, act[k].vel);
                                (*outCount)++;
                            }
                            act[k].active = false;
                            break;
                        }
                    }
                }
            }
        }
    }

    if (extractNotes && outNotes && outCount) {
        for (int k = 0; k < 16; k++) {
            if (act[k].active && *outCount < maxOutNotes) {
                uint64_t sUs = tickToUs(act[k].startTick, ppqn, sortedTempos, sortedTempoCount);
                uint64_t eUs = tickToUs(tick > act[k].startTick ? tick : (act[k].startTick + ppqn),
                                        ppqn, sortedTempos, sortedTempoCount);
                outNotes[*outCount] = makeRawNote(
                    sUs, eUs > sUs ? eUs - sUs : 500000ULL,
                    act[k].pitch, act[k].vel);
                (*outCount)++;
            }
        }
    }
    return true;
}

void buildTitleFromPath(const char* path, char* out, size_t outLen) {
    const char* base = path ? strrchr(path, '/') : nullptr;
    base = base ? (base + 1) : (path ? path : "MIDI SONG");
    snprintf(out, outLen, "%s", base);
    char* dot = strrchr(out, '.');
    if (dot) *dot = '\0';
    if (!out[0]) snprintf(out, outLen, "MIDI SONG");
}

void assignSectionEnergy(arr::SongData& song) {
    size_t curQ = song.totalQuarters;
    size_t numBlocks = (curQ + 15u) / 16u;
    if (numBlocks == 0) return;

    constexpr size_t MAX_BLKS = arr::MAX_QUARTERS / 16u + 1u;
    uint32_t bScore[MAX_BLKS];
    uint32_t bProgHash[MAX_BLKS];
    uint8_t bEn[MAX_BLKS];
    uint8_t bRole[MAX_BLKS];
    uint32_t minS = 0xFFFFFFFFu, maxS = 0;

    for (size_t b = 0; b < numBlocks; b++) {
        size_t q0 = b * 16u;
        size_t q1 = std::min<size_t>(curQ, q0 + 16u);
        uint32_t vSum = 0, pSum = 0, nCnt = 0, onCnt = 0;
        uint32_t h = 2166136261u;
        for (size_t q = q0; q < q1; q++) {
            const arr::QuarterCell& qc = song.qCells[q];
            if (qc.count > 0) {
                vSum += qc.vel;
                pSum += qc.notes[qc.count - 1];
                nCnt++;
                if (qc.isOnset) onCnt++;
            }
            if ((q & 3u) == 0u) {
                uint32_t tok = (static_cast<uint32_t>(qc.rootPc) << 4) | (qc.qual & 0x0Fu);
                h = (h ^ tok) * 16777619u;
            }
        }
        uint32_t meanV = nCnt ? (vSum / nCnt) : 64u;
        uint32_t meanP = nCnt ? (pSum / nCnt) : 60u;
        bScore[b] = meanV * 2u + meanP * 2u + onCnt * 10u;
        bProgHash[b] = h;
        if (bScore[b] < minS) minS = bScore[b];
        if (bScore[b] > maxS) maxS = bScore[b];
    }

    // 依曲式能量四級劃分：0=Main A, 1=Main B/Pre-Ch, 2=Main C/Chorus, 3=Main D/Climax
    bool hasDyn = (maxS > minS + 14u);
    static const uint8_t WAVE_PAT[8] = { 0, 0, 1, 2, 1, 2, 3, 2 };
    for (size_t b = 0; b < numBlocks; b++) {
        uint8_t en = 0;
        if (hasDyn) {
            uint32_t rel = ((bScore[b] - minS) * 100u) / (maxS - minS);
            if (rel < 25u) en = 0u;
            else if (rel < 55u) en = 1u;
            else if (rel < 82u) en = 2u;
            else en = (b >= (numBlocks / 3u)) ? 3u : 2u;
            if (b == 0 && numBlocks >= 3u && en > 1u) en = 0u;
        } else if (numBlocks >= 2u) {
            en = WAVE_PAT[b & 7u];
            if (numBlocks <= 3u && en > 2u) en = 2u;
        }
        bEn[b] = en;
        if (en == 0u) bRole[b] = arr::ROLE_VERSE_A;
        else if (en == 1u) bRole[b] = arr::ROLE_VERSE_B;
        else if (en == 2u) bRole[b] = arr::ROLE_CHORUS;
        else bRole[b] = arr::ROLE_CLIMAX;
    }

    // 識別 Intro / Pre-Chorus / Outro 角色以提供更自然的編曲轉段
    if (numBlocks >= 4u && (bScore[0] + 6u < bScore[1] || bProgHash[0] != bProgHash[1])) {
        bEn[0] = 0u;
        bRole[0] = arr::ROLE_INTRO;
    }
    for (size_t b = 1; b + 1u < numBlocks; b++) {
        bool nextIsChorus = (bRole[b + 1u] == arr::ROLE_CHORUS || bRole[b + 1u] == arr::ROLE_CLIMAX);
        bool curIsLowMid = (bRole[b] == arr::ROLE_VERSE_A || bRole[b] == arr::ROLE_VERSE_B);
        if (nextIsChorus && curIsLowMid) {
            bool rising = (bScore[b] > bScore[b - 1u] + 6u) || (bProgHash[b] != bProgHash[b - 1u]);
            if (bEn[b] == 1u || rising) {
                bEn[b] = 1u;
                bRole[b] = arr::ROLE_PRE_CHORUS;
            }
        }
    }
    if (song.totalBars >= 12u && numBlocks >= 3u) {
        bEn[numBlocks - 1u] = 0u;
        bRole[numBlocks - 1u] = arr::ROLE_OUTRO;
    }

    // 寫入每拍能量/角色並自動產出 song.cues[]（讓純和弦/Chordify MIDI 也支援段落預告、跳轉與 S-LP）
    song.cueCount = 0;
    uint8_t verseCnt = 0, chorusCnt = 0, preCnt = 0;
    size_t lastCueBlk = 0;
    for (size_t b = 0; b < numBlocks; b++) {
        size_t q0 = b * 16u;
        size_t q1 = std::min<size_t>(curQ, q0 + 16u);
        for (size_t q = q0; q < q1; q++) {
            song.qCells[q].energy = bEn[b];
            song.qCells[q].role = bRole[b];
        }
        bool needCue = (b == 0) || (bRole[b] != bRole[b - 1u]) ||
                       ((b - lastCueBlk) >= 4u && bRole[b] != arr::ROLE_OUTRO);
        if (needCue && song.cueCount < 32u && q0 < curQ) {
            arr::SectionCue& c = song.cues[song.cueCount++];
            c.startQ = static_cast<uint16_t>(q0);
            c.role = bRole[b];
            c.energy = bEn[b];
            if (bRole[b] == arr::ROLE_INTRO) {
                snprintf(c.label, sizeof(c.label), "Intro");
                if (!song.hasIntroCue) {
                    song.hasIntroCue = true;
                    song.introCueQ = c.startQ;
                }
            } else if (bRole[b] == arr::ROLE_PRE_CHORUS) {
                preCnt++;
                if (preCnt == 1u) snprintf(c.label, sizeof(c.label), "Pre-Ch");
                else snprintf(c.label, sizeof(c.label), "Pre-Ch %u", static_cast<unsigned>(preCnt));
            } else if (bRole[b] == arr::ROLE_CHORUS || bRole[b] == arr::ROLE_CLIMAX) {
                chorusCnt++;
                if (chorusCnt == 1u) snprintf(c.label, sizeof(c.label), "Chorus");
                else snprintf(c.label, sizeof(c.label), "Chorus %u", static_cast<unsigned>(chorusCnt));
            } else if (bRole[b] == arr::ROLE_OUTRO) {
                snprintf(c.label, sizeof(c.label), "Outro");
            } else {
                verseCnt++;
                if (verseCnt == 1u) snprintf(c.label, sizeof(c.label), "Verse A");
                else if (verseCnt == 2u) snprintf(c.label, sizeof(c.label), "Verse B");
                else snprintf(c.label, sizeof(c.label), "Verse %u", static_cast<unsigned>(verseCnt));
            }
            lastCueBlk = b;
        }
    }
}

// 當 .mid 沒有內嵌 Marker 但含有 Melody 軌時，結合旋律音域/密度/呼吸空拍與和弦進行自動切分彈性段落
bool analyzeSectionsFromMelodyTrack(arr::SongData& song) {
    if (song.trkEvtCount[arr::SONG_TRK_MELODY] < 8u || song.totalBars < 8u) return false;
    size_t nBars = std::min<size_t>(256u, song.totalBars);

    struct BarFeat {
        uint16_t notes = 0;
        uint16_t covTicks = 0;
        uint32_t pitchSum = 0;
        uint8_t maxPitch = 0;
        uint16_t accScore = 0;
        uint32_t chordSig = 0;
    };
    std::unique_ptr<BarFeat[]> bm(new (std::nothrow) BarFeat[nBars]);
    if (!bm) return false;

    for (uint16_t i = 0; i < song.evtCount; i++) {
        const arr::SongNoteEvt& ev = song.evts[i];
        size_t b = ev.pos / 96u;
        if (b >= nBars) continue;
        if (ev.trk == arr::SONG_TRK_MELODY) {
            bm[b].notes++;
            bm[b].pitchSum += ev.pitch;
            if (ev.pitch > bm[b].maxPitch) bm[b].maxPitch = ev.pitch;
            uint32_t sT = ev.pos;
            uint32_t eT = ev.pos + ev.dur;
            size_t bEnd = std::min<size_t>(nBars - 1u, eT / 96u);
            for (size_t bi = b; bi <= bEnd; bi++) {
                uint32_t b0 = static_cast<uint32_t>(bi) * 96u;
                uint32_t b1 = b0 + 96u;
                uint32_t ov = (std::min(eT, b1) > std::max(sT, b0)) ? (std::min(eT, b1) - std::max(sT, b0)) : 0u;
                uint32_t nv = bm[bi].covTicks + ov;
                bm[bi].covTicks = static_cast<uint16_t>(nv > 96u ? 96u : nv);
            }
        } else {
            uint32_t add = 2u + (ev.vel / 32u);
            uint32_t nv = bm[b].accScore + add;
            bm[b].accScore = static_cast<uint16_t>(nv > 600u ? 600u : nv);
        }
    }

    for (size_t b = 0; b < nBars; b++) {
        uint32_t h = 2166136261u;
        uint16_t cellAcc = 0;
        for (size_t q = 0; q < 4u; q++) {
            size_t qi = b * 4u + q;
            if (qi >= song.totalQuarters) break;
            const arr::QuarterCell& qc = song.qCells[qi];
            uint32_t tok = (static_cast<uint32_t>(qc.rootPc) << 4) | (qc.qual & 0x0Fu);
            h = (h ^ tok) * 16777619u;
            if (qc.count > 0) {
                cellAcc += static_cast<uint16_t>((qc.vel / 16u) + (qc.isOnset ? 4u : 0u));
            }
        }
        bm[b].chordSig = h;
        if (bm[b].accScore == 0) bm[b].accScore = cellAcc;
    }

    size_t activeBars = 0;
    uint32_t pitchTotals = 0;
    uint32_t pitchCounts = 0;
    uint32_t maxPitchSum = 0;
    uint32_t accSum = 0;
    for (size_t b = 0; b < nBars; b++) {
        if (bm[b].covTicks >= 12u && bm[b].notes > 0) {
            activeBars++;
            pitchTotals += bm[b].pitchSum;
            pitchCounts += bm[b].notes;
            maxPitchSum += bm[b].maxPitch;
            accSum += bm[b].accScore;
        }
    }
    if (activeBars < 4u || pitchCounts == 0) return false;

    float avgPitch = static_cast<float>(pitchTotals) / static_cast<float>(pitchCounts);
    float avgMaxP = static_cast<float>(maxPitchSum) / static_cast<float>(activeBars);
    float avgMelDens = static_cast<float>(pitchCounts) / static_cast<float>(activeBars);
    float avgAcc = static_cast<float>(accSum) / static_cast<float>(activeBars);

    // 1. 尋找主旋律起唱小節 (Intro -> Verse) 與最後有聲小節 (Outro)
    size_t vocStartBar = 0;
    for (size_t b = 0; b + 1u < nBars; b++) {
        if (bm[b].covTicks >= 14u && (bm[b + 1u].covTicks >= 10u || (b + 2u < nBars && bm[b + 2u].covTicks >= 12u))) {
            vocStartBar = b;
            break;
        }
    }
    size_t lastVocBar = vocStartBar;
    for (size_t b = nBars; b > vocStartBar; b--) {
        if (bm[b - 1u].covTicks >= 12u) {
            lastVocBar = b - 1u;
            break;
        }
    }

    song.cueCount = 0;
    auto pushCue = [&](uint16_t barIdx, uint8_t role, uint8_t en, const char* lbl) {
        if (song.cueCount >= 32u || barIdx * 4u >= song.totalQuarters) return;
        uint16_t q = static_cast<uint16_t>(barIdx * 4u);
        if (song.cueCount > 0 && song.cues[song.cueCount - 1u].startQ == q) return;
        arr::SectionCue& c = song.cues[song.cueCount++];
        c.startQ = q;
        c.role = role;
        c.energy = en;
        snprintf(c.label, sizeof(c.label), "%s", lbl);
    };

    if (vocStartBar > 0u) {
        pushCue(0u, arr::ROLE_INTRO, 0u, "Intro");
        song.hasIntroCue = true;
        song.introCueQ = 0u;
    }

    // 2. 以 4 小節為彈性樂句單元，區分間奏 / 主歌 / 4 小節導歌 Pre-Chorus / 副歌 / 高潮
    struct PhraseUnit {
        uint16_t startBar = 0;
        uint16_t lenBars = 0;
        bool isInterlude = false;
        float meanPitch = 0.0f;
        float peakPitch = 0.0f;
        float energyScore = 0.0f;
        uint32_t progHash = 0;
        uint8_t tier = 0; // 0=Verse, 1=Pre-Chorus/VerseB, 2=Chorus
    };
    constexpr size_t MAX_UNITS = 64u;
    PhraseUnit units[MAX_UNITS];
    size_t unitCount = 0;

    size_t cur = vocStartBar;
    while (cur <= lastVocBar && unitCount < MAX_UNITS) {
        size_t silRun = 0;
        while (cur + silRun <= lastVocBar && bm[cur + silRun].covTicks < 10u) silRun++;
        if (silRun >= 4u) {
            PhraseUnit& u = units[unitCount++];
            u.startBar = static_cast<uint16_t>(cur);
            u.lenBars = static_cast<uint16_t>(silRun);
            u.isInterlude = true;
            cur += silRun;
            continue;
        }
        size_t spanEnd = cur;
        while (spanEnd <= lastVocBar) {
            size_t sr = 0;
            while (spanEnd + sr <= lastVocBar && bm[spanEnd + sr].covTicks < 10u) sr++;
            if (sr >= 4u) break;
            spanEnd++;
        }
        size_t spanBars = spanEnd - cur;
        size_t pos = cur;
        while (pos < spanEnd && unitCount < MAX_UNITS) {
            size_t rem = spanEnd - pos;
            size_t step = (rem >= 6u) ? 4u : rem;
            PhraseUnit& u = units[unitCount++];
            u.startBar = static_cast<uint16_t>(pos);
            u.lenBars = static_cast<uint16_t>(step);
            u.isInterlude = false;

            uint32_t pSum = 0, nSum = 0, pkSum = 0, pkCnt = 0, aSum = 0;
            uint32_t ph = 2166136261u;
            for (size_t k = pos; k < pos + step; k++) {
                pSum += bm[k].pitchSum;
                nSum += bm[k].notes;
                if (bm[k].maxPitch > 0) { pkSum += bm[k].maxPitch; pkCnt++; }
                aSum += bm[k].accScore;
                ph = (ph ^ bm[k].chordSig) * 16777619u;
            }
            u.progHash = ph;
            u.meanPitch = nSum ? (static_cast<float>(pSum) / static_cast<float>(nSum)) : avgPitch;
            u.peakPitch = pkCnt ? (static_cast<float>(pkSum) / static_cast<float>(pkCnt)) : avgMaxP;
            float melDens = static_cast<float>(nSum) / static_cast<float>(step);
            float accMean = static_cast<float>(aSum) / static_cast<float>(step);
            float accNorm = (avgAcc > 1.0f) ? ((accMean - avgAcc) / avgAcc) * 6.0f : 0.0f;
            float densNorm = (avgMelDens > 0.5f) ? ((melDens - avgMelDens) / avgMelDens) * 4.0f : 0.0f;
            u.energyScore = (u.meanPitch - avgPitch) * 2.4f +
                            (u.peakPitch - avgMaxP) * 1.4f +
                            densNorm + accNorm;
            if (u.meanPitch >= avgPitch + 1.8f || u.energyScore >= 4.2f ||
                (u.peakPitch >= avgMaxP + 2.5f && u.meanPitch >= avgPitch + 0.5f)) {
                u.tier = 2u; // Chorus
            } else if (u.energyScore >= -1.0f && u.meanPitch >= avgPitch - 0.5f) {
                u.tier = 1u; // Rising / Mid
            } else {
                u.tier = 0u; // Low Verse
            }
            pos += step;
        }
        (void)spanBars;
        cur = spanEnd;
    }

    // 3. 依相鄰樂句關係辨識 4 小節 Pre-Chorus（在低能量 Verse 與高能量 Chorus 之間抬升）
    uint8_t unitRole[MAX_UNITS];
    for (size_t i = 0; i < unitCount; i++) {
        if (units[i].isInterlude) {
            unitRole[i] = arr::ROLE_INTERLUDE;
        } else if (units[i].tier >= 2u) {
            unitRole[i] = arr::ROLE_CHORUS;
        } else {
            unitRole[i] = arr::ROLE_VERSE_A;
        }
    }
    for (size_t i = 0; i + 1u < unitCount; i++) {
        if (units[i].isInterlude || units[i + 1u].isInterlude) continue;
        if (unitRole[i] != arr::ROLE_CHORUS && unitRole[i + 1u] == arr::ROLE_CHORUS) {
            bool hasPrevVerse = (i > 0 && !units[i - 1u].isInterlude && unitRole[i - 1u] != arr::ROLE_CHORUS);
            bool risingFromPrev = hasPrevVerse &&
                                  ((units[i].energyScore > units[i - 1u].energyScore + 1.2f) ||
                                   (units[i].meanPitch > units[i - 1u].meanPitch + 0.8f) ||
                                   (units[i].progHash != units[i - 1u].progHash));
            if (risingFromPrev || (hasPrevVerse && units[i].tier == 1u)) {
                unitRole[i] = arr::ROLE_PRE_CHORUS;
            }
        }
    }

    // 4. 合併連續同角色樂句（支援 4 / 8 / 12 / 16 小節彈性段落，不強拆 8 小節副歌或 4 小節導歌）
    uint8_t verseCnt = 0, preCnt = 0, chorusCnt = 0, interCnt = 0;
    size_t ui = 0;
    while (ui < unitCount && song.cueCount < 30u) {
        uint8_t r = unitRole[ui];
        uint16_t startBar = units[ui].startBar;
        uint16_t groupBars = units[ui].lenBars;
        size_t uj = ui + 1u;
        uint16_t maxGroup = (r == arr::ROLE_PRE_CHORUS) ? 4u : ((r == arr::ROLE_VERSE_A) ? 8u : 16u);
        while (uj < unitCount && unitRole[uj] == r && (groupBars + units[uj].lenBars) <= maxGroup) {
            groupBars += units[uj].lenBars;
            uj++;
        }

        char lbl[13];
        if (r == arr::ROLE_INTERLUDE) {
            interCnt++;
            snprintf(lbl, sizeof(lbl), interCnt == 1 ? "Interlude" : "Interlude %u", static_cast<unsigned>(interCnt));
            pushCue(startBar, arr::ROLE_INTERLUDE, 1u, lbl);
        } else if (r == arr::ROLE_PRE_CHORUS) {
            preCnt++;
            if (preCnt == 1u) snprintf(lbl, sizeof(lbl), "Pre-Ch");
            else snprintf(lbl, sizeof(lbl), "Pre-Ch %u", static_cast<unsigned>(preCnt));
            pushCue(startBar, arr::ROLE_PRE_CHORUS, 1u, lbl);
        } else if (r == arr::ROLE_CHORUS) {
            chorusCnt++;
            uint8_t outRole = (chorusCnt >= 2u && startBar >= nBars / 2u) ? arr::ROLE_CLIMAX : arr::ROLE_CHORUS;
            uint8_t outEn = (outRole == arr::ROLE_CLIMAX) ? 3u : 2u;
            if (chorusCnt == 1u) snprintf(lbl, sizeof(lbl), "Chorus");
            else snprintf(lbl, sizeof(lbl), "Chorus %u", static_cast<unsigned>(chorusCnt));
            pushCue(startBar, outRole, outEn, lbl);
        } else {
            verseCnt++;
            uint8_t outRole = (verseCnt % 2u == 1u) ? arr::ROLE_VERSE_A : arr::ROLE_VERSE_B;
            uint8_t outEn = (outRole == arr::ROLE_VERSE_B) ? 1u : 0u;
            if (verseCnt == 1u) snprintf(lbl, sizeof(lbl), "Verse A");
            else if (verseCnt == 2u) snprintf(lbl, sizeof(lbl), "Verse B");
            else snprintf(lbl, sizeof(lbl), "Verse %u", static_cast<unsigned>(verseCnt));
            pushCue(startBar, outRole, outEn, lbl);
        }
        ui = uj;
    }

    // 5. 尾奏 Outro 標記
    if (lastVocBar + 2u < nBars) {
        pushCue(static_cast<uint16_t>(lastVocBar + 1u), arr::ROLE_OUTRO, 0u, "Outro");
    } else if (nBars >= 16u && song.cueCount > 0 && (nBars - 4u) * 4u > song.cues[song.cueCount - 1u].startQ + 4u) {
        pushCue(static_cast<uint16_t>(nBars - 4u), arr::ROLE_OUTRO, 0u, "Outro");
    }

    if (song.cueCount == 0) return false;
    for (uint8_t ci = 0; ci < song.cueCount; ci++) {
        uint16_t q0 = song.cues[ci].startQ;
        uint16_t q1 = (ci + 1u < song.cueCount) ? song.cues[ci + 1u].startQ : song.totalQuarters;
        if (q1 > song.totalQuarters) q1 = song.totalQuarters;
        for (uint16_t q = q0; q < q1; q++) {
            song.qCells[q].energy = song.cues[ci].energy;
            song.qCells[q].role = song.cues[ci].role;
        }
    }
    return true;
}

// 多維度 MIDI 曲風自動辨識器：結合 BPM、拍號、Ch10 鼓組指紋、GM 音色、和弦色彩與切分律動評分 20 款曲風
void detectRecommendedStyle(arr::SongData& song, const MidiStyleProfile& prof, const char* fullPath) {
    uint16_t bpm = song.bpm;
    if (bpm < 40u) bpm = 110u;

    uint32_t chordCells = 0, sevCells = 0, dom7Cells = 0, minCells = 0, slashCells = 0, chordOnsets = 0;
    for (uint16_t q = 0; q < song.totalQuarters; q++) {
        const arr::QuarterCell& qc = song.qCells[q];
        if (qc.count == 0) continue;
        chordCells++;
        if (qc.isOnset) chordOnsets++;
        if (qc.qual == arr::QUAL_MAJ7 || qc.qual == arr::QUAL_MIN7 || qc.qual == arr::QUAL_DOM7) sevCells++;
        if (qc.qual == arr::QUAL_DOM7) dom7Cells++;
        if (qc.qual == arr::QUAL_MIN || qc.qual == arr::QUAL_MIN7) minCells++;
        if (qc.bassNote > 0 && (qc.bassNote % 12u) != (qc.rootPc % 12u)) slashCells++;
    }
    uint32_t sevPct   = chordCells ? (sevCells * 100u) / chordCells : 0u;
    uint32_t dom7Pct  = chordCells ? (dom7Cells * 100u) / chordCells : 0u;
    uint32_t minPct   = chordCells ? (minCells * 100u) / chordCells : 0u;
    uint32_t slashPct = chordCells ? (slashCells * 100u) / chordCells : 0u;

    uint32_t bassCnt = 0, bassOff = 0, chEvtCnt = 0, chEvtOff = 0;
    for (uint16_t i = 0; i < song.evtCount; i++) {
        const arr::SongNoteEvt& ev = song.evts[i];
        uint32_t sub = ev.pos % 24u;
        bool isOff = (sub >= 4u && sub <= 20u);
        if (ev.trk == arr::SONG_TRK_BASS) {
            bassCnt++;
            if (isOff) bassOff++;
        } else if (ev.trk == arr::SONG_TRK_CHORD) {
            chEvtCnt++;
            if (isOff) chEvtOff++;
        }
    }
    uint32_t bars = (song.totalBars > 0) ? song.totalBars : 1u;
    uint32_t bassPerBar10 = (bassCnt * 10u) / bars; // 每小節 Bass 音符數 x10（例：80 = 8.0 音/小節）
    uint32_t rhythmTotal = bassCnt + chEvtCnt;
    uint32_t offbeatPct = rhythmTotal ? ((bassOff + chEvtOff) * 100u) / rhythmTotal : 0u;

    // 拍號與 Ch 10 鼓組指紋特徵
    bool isCompound68 = prof.hasTimeSig &&
                        ((prof.timeSigNum == 6u && prof.timeSigDen == 8u) ||
                         (prof.timeSigNum == 12u && prof.timeSigDen == 8u) ||
                         (prof.timeSigNum == 3u && prof.timeSigDen == 4u));
    bool hasDrums = (prof.drumNotes >= 16u);
    uint32_t kickTotal = prof.kickBeat[0] + prof.kickBeat[1] + prof.kickBeat[2] + prof.kickBeat[3];
    bool isFourOnFloor = hasDrums && kickTotal >= 12u &&
                         prof.kickBeat[0] >= 3u && prof.kickBeat[1] >= 3u &&
                         prof.kickBeat[2] >= 3u && prof.kickBeat[3] >= 3u &&
                         (prof.kickBeat[1] + prof.kickBeat[3]) * 2u >= (prof.kickBeat[0] + prof.kickBeat[2]);
    bool isOneDrop = hasDrums && kickTotal >= 6u &&
                     prof.kickBeat[2] >= (prof.kickBeat[0] * 2u + 2u);
    bool isTripletDrum = hasDrums && prof.tripletDrumHits >= 8u &&
                         (prof.tripletDrumHits * 10u >= (prof.tripletDrumHits + prof.straight16DrumHits) * 6u);
    bool isRimHeavy = hasDrums && prof.rimHits >= 8u && prof.rimHits >= prof.snareHits;
    bool isClapHeavy = hasDrums && prof.clapHits >= 8u && prof.clapHits * 3u >= prof.snareHits;
    bool isRideHeavy = hasDrums && prof.rideHits >= 12u && prof.rideHits >= prof.hhHits;
    bool isSyncKick = hasDrums && kickTotal >= 4u && (prof.kickOffbeat * 3u >= kickTotal);

    int sc[arr::STYLE_COUNT];
    for (int i = 0; i < arr::STYLE_COUNT; i++) sc[i] = 0;

    // 1. PIANO BALLAD（抒情鋼琴慢歌）
    if (bpm >= 52u && bpm <= 88u) sc[arr::STYLE_PIANO_BALLAD] += 26;
    else if (bpm >= 89u && bpm <= 98u) sc[arr::STYLE_PIANO_BALLAD] += 10;
    if (prof.progPiano > 0) sc[arr::STYLE_PIANO_BALLAD] += 16;
    if (prof.progStrings > 0) sc[arr::STYLE_PIANO_BALLAD] += 12;
    if (sevPct < 38u) sc[arr::STYLE_PIANO_BALLAD] += 10;
    if (bassPerBar10 <= 45u) sc[arr::STYLE_PIANO_BALLAD] += 8;
    if (slashPct >= 10u) sc[arr::STYLE_PIANO_BALLAD] += 8;
    if (!hasDrums && bpm <= 88u) sc[arr::STYLE_PIANO_BALLAD] += 6;
    if (isCompound68) sc[arr::STYLE_PIANO_BALLAD] -= 16;

    // 2. SLOW ROCK 6/8（三連音 6/8 慢搖滾抒情）
    if (isCompound68) sc[arr::STYLE_SLOW_ROCK_68] += (bpm <= 112u ? 68 : 36);
    if (isTripletDrum && bpm <= 102u) sc[arr::STYLE_SLOW_ROCK_68] += 18;
    if (bpm >= 56u && bpm <= 96u) sc[arr::STYLE_SLOW_ROCK_68] += 10;
    if (prof.progPiano > 0 || prof.progStrings > 0 || prof.progCleanGtr > 0) sc[arr::STYLE_SLOW_ROCK_68] += 6;

    // 3. BALLAD（16-Beat R&B / Pop Ballad）
    if (bpm >= 62u && bpm <= 96u) sc[arr::STYLE_BALLAD] += 22;
    if (sevPct >= 28u && sevPct < 55u) sc[arr::STYLE_BALLAD] += 12;
    if (prof.progEp > 0) sc[arr::STYLE_BALLAD] += 10;
    if (isSyncKick && bpm <= 98u) sc[arr::STYLE_BALLAD] += 12;
    if (bassPerBar10 >= 25u && bassPerBar10 <= 55u) sc[arr::STYLE_BALLAD] += 6;

    // 4. NEO-SOUL（現代 R&B / Lo-Fi 16 分搖擺）
    if (bpm >= 70u && bpm <= 100u) sc[arr::STYLE_NEO_SOUL] += 24;
    if (sevPct >= 45u) sc[arr::STYLE_NEO_SOUL] += 26;
    else if (sevPct >= 30u) sc[arr::STYLE_NEO_SOUL] += 10;
    if (prof.progEp > 0) sc[arr::STYLE_NEO_SOUL] += 12;
    if (offbeatPct >= 22u) sc[arr::STYLE_NEO_SOUL] += 12;
    if (isClapHeavy && bpm <= 105u) sc[arr::STYLE_NEO_SOUL] += 16;
    if (minPct >= 35u) sc[arr::STYLE_NEO_SOUL] += 6;

    // 5. ACOUSTIC POP（木吉他民謠／不插電）
    if (bpm >= 84u && bpm <= 122u) sc[arr::STYLE_ACOUSTIC_POP] += 18;
    if (prof.progAcouGtr > 0) sc[arr::STYLE_ACOUSTIC_POP] += 32;
    if (sevPct < 30u && minPct < 50u) sc[arr::STYLE_ACOUSTIC_POP] += 8;
    if (isRimHeavy && bpm >= 85u && bpm <= 122u && sevPct < 35u) sc[arr::STYLE_ACOUSTIC_POP] += 10;

    // 6. 8-BEAT POP（通用現代流行）
    if (bpm >= 92u && bpm <= 126u) sc[arr::STYLE_POP_8B] += 20;
    if (sevPct < 40u) sc[arr::STYLE_POP_8B] += 10;
    if (prof.progPiano > 0) sc[arr::STYLE_POP_8B] += 8;
    if (offbeatPct < 24u && bassPerBar10 < 55u) sc[arr::STYLE_POP_8B] += 8;

    // 7. CITY POP（都會七和弦切分流行）
    if (bpm >= 100u && bpm <= 128u) sc[arr::STYLE_CITY_POP] += 24;
    if (sevPct >= 42u) sc[arr::STYLE_CITY_POP] += 26;
    else if (sevPct >= 25u) sc[arr::STYLE_CITY_POP] += 12;
    if (offbeatPct >= 22u) sc[arr::STYLE_CITY_POP] += 14;
    if (prof.progEp > 0 || prof.progSlapBass > 0) sc[arr::STYLE_CITY_POP] += 14;
    if (isSyncKick && bpm >= 100u && bpm <= 130u) sc[arr::STYLE_CITY_POP] += 10;

    // 8. POP ROCK（現代樂團流行搖滾）
    if (bpm >= 104u && bpm <= 138u) sc[arr::STYLE_POP_ROCK] += 22;
    if (prof.progCleanGtr > 0) sc[arr::STYLE_POP_ROCK] += 22;
    if (prof.progDistGtr > 0 && bpm <= 136u) sc[arr::STYLE_POP_ROCK] += 10;
    if (bassPerBar10 >= 45u && bassPerBar10 < 75u) sc[arr::STYLE_POP_ROCK] += 12;
    if (sevPct < 35u && offbeatPct < 26u) sc[arr::STYLE_POP_ROCK] += 8;

    // 9. ARENA ROCK（強搖滾）
    if (bpm >= 112u && bpm <= 148u) sc[arr::STYLE_ROCK] += 18;
    if (prof.progDistGtr > 0) sc[arr::STYLE_ROCK] += 28;
    if (prof.progOrgan > 0) sc[arr::STYLE_ROCK] += 8;
    if (sevPct < 20u && bassPerBar10 >= 50u) sc[arr::STYLE_ROCK] += 10;

    // 10. J-POP DRIVE（日系／動漫疾走流行）
    if (bpm >= 134u && bpm <= 190u) sc[arr::STYLE_JPOP_DRIVE] += 30;
    else if (bpm >= 128u && bpm <= 133u) sc[arr::STYLE_JPOP_DRIVE] += 12;
    if (bassPerBar10 >= 55u) sc[arr::STYLE_JPOP_DRIVE] += 18;
    if (prof.progPiano > 0 || prof.progStrings > 0) sc[arr::STYLE_JPOP_DRIVE] += 12;
    if (chordOnsets >= bars) sc[arr::STYLE_JPOP_DRIVE] += 8;
    if (sevPct >= 15u && sevPct <= 65u) sc[arr::STYLE_JPOP_DRIVE] += 6;

    // 11. NU-DISCO / FUNK DANCE
    if (bpm >= 110u && bpm <= 132u) sc[arr::STYLE_DISCO] += 20;
    if (isFourOnFloor) sc[arr::STYLE_DISCO] += 34;
    if (sevPct >= 25u || prof.progSlapBass > 0 || prof.progStrings > 0 || prof.progCleanGtr > 0) sc[arr::STYLE_DISCO] += 12;
    if (offbeatPct >= 20u && bpm >= 110u && bpm <= 132u) sc[arr::STYLE_DISCO] += 8;

    // 12. CLASSIC 16TH FUNK
    if (bpm >= 96u && bpm <= 122u) sc[arr::STYLE_FUNK] += 16;
    if (prof.progSlapBass > 0) sc[arr::STYLE_FUNK] += 26;
    if (offbeatPct >= 35u) sc[arr::STYLE_FUNK] += 16;
    if (dom7Pct >= 25u) sc[arr::STYLE_FUNK] += 12;
    if (isSyncKick && !isFourOnFloor) sc[arr::STYLE_FUNK] += 10;

    // 13. BOSSA NOVA / LATIN
    if (bpm >= 110u && bpm <= 145u) sc[arr::STYLE_BOSSA] += 12;
    if (isRimHeavy) sc[arr::STYLE_BOSSA] += 28;
    if (sevPct >= 45u && (prof.progAcouGtr > 0 || isRimHeavy)) sc[arr::STYLE_BOSSA] += 22;

    // 14. REGGAE ONE-DROP
    if (bpm >= 68u && bpm <= 98u) sc[arr::STYLE_REGGAE] += 12;
    if (isOneDrop) sc[arr::STYLE_REGGAE] += 42;
    if (prof.progOrgan > 0 && offbeatPct >= 30u) sc[arr::STYLE_REGGAE] += 18;

    // 15. COUNTRY TRAIN
    if (bpm >= 110u && bpm <= 150u) sc[arr::STYLE_COUNTRY] += 10;
    if (prof.progAcouGtr > 0 && bpm >= 122u && sevPct < 20u) sc[arr::STYLE_COUNTRY] += 24;

    // 16. JAZZ SWING (8T)
    if (isTripletDrum && bpm >= 100u) sc[arr::STYLE_JAZZ] += 24;
    if (isRideHeavy && sevPct >= 40u) sc[arr::STYLE_JAZZ] += 28;
    if (sevPct >= 60u && bpm >= 105u && !isFourOnFloor) sc[arr::STYLE_JAZZ] += 14;

    // 17. BLUES SHUFFLE (8T)
    if (isTripletDrum && dom7Pct >= 25u) sc[arr::STYLE_BLUES] += 34;
    if (dom7Pct >= 45u && bpm >= 78u && bpm <= 130u) sc[arr::STYLE_BLUES] += 24;

    // 18. SYNTHWAVE 84
    if (bpm >= 95u && bpm <= 124u) sc[arr::STYLE_SYNTH] += 14;
    if (prof.progSynthBass > 0 || prof.progSynthLead > 0) sc[arr::STYLE_SYNTH] += 28;
    if (minPct >= 50u && (prof.progSynthBass > 0 || prof.progSynthLead > 0)) sc[arr::STYLE_SYNTH] += 14;

    // 19. TECHNO / HOUSE 909
    if (bpm >= 122u && bpm <= 145u) sc[arr::STYLE_TECHNO] += 18;
    if (isFourOnFloor && bpm >= 122u) sc[arr::STYLE_TECHNO] += 32;
    if ((prof.progSynthBass > 0 || prof.progSynthLead > 0) && isFourOnFloor) sc[arr::STYLE_TECHNO] += 18;
    if (minPct >= 50u && sevPct < 25u && isFourOnFloor) sc[arr::STYLE_TECHNO] += 10;

    // 20. DRUM & BASS
    if (bpm >= 158u) sc[arr::STYLE_DNB] += 24;
    if (bpm >= 158u && (prof.progSynthBass > 0 || prof.progSynthLead > 0)) sc[arr::STYLE_DNB] += 28;
    if (bpm >= 160u && minPct >= 50u && isSyncKick) sc[arr::STYLE_DNB] += 18;

    // 檔名關鍵字加權輔助（使用者自訂命名如 *_bossa.mid / *_citypop.mid 可精準引導）
    bool nameBoosted[arr::STYLE_COUNT];
    for (int i = 0; i < arr::STYLE_COUNT; i++) nameBoosted[i] = false;
    auto boostName = [&](const char* kw, arr::AccompStyle st) {
        if (fullPath && nameContainsCI(fullPath, kw)) {
            sc[st] += 36;
            nameBoosted[st] = true;
        }
    };
    boostName("ballad", arr::STYLE_PIANO_BALLAD);
    boostName("6-8", arr::STYLE_SLOW_ROCK_68);
    boostName("6_8", arr::STYLE_SLOW_ROCK_68);
    boostName("waltz", arr::STYLE_SLOW_ROCK_68);
    boostName("citypop", arr::STYLE_CITY_POP);
    boostName("city_pop", arr::STYLE_CITY_POP);
    boostName("neosoul", arr::STYLE_NEO_SOUL);
    boostName("neo_soul", arr::STYLE_NEO_SOUL);
    boostName("lofi", arr::STYLE_NEO_SOUL);
    boostName("lo-fi", arr::STYLE_NEO_SOUL);
    boostName("rnb", arr::STYLE_NEO_SOUL);
    boostName("jpop", arr::STYLE_JPOP_DRIVE);
    boostName("j-pop", arr::STYLE_JPOP_DRIVE);
    boostName("anime", arr::STYLE_JPOP_DRIVE);
    boostName("acoustic", arr::STYLE_ACOUSTIC_POP);
    boostName("folk", arr::STYLE_ACOUSTIC_POP);
    boostName("unplugged", arr::STYLE_ACOUSTIC_POP);
    boostName("poprock", arr::STYLE_POP_ROCK);
    boostName("pop_rock", arr::STYLE_POP_ROCK);
    boostName("rock", arr::STYLE_ROCK);
    boostName("jazz", arr::STYLE_JAZZ);
    boostName("swing", arr::STYLE_JAZZ);
    boostName("blues", arr::STYLE_BLUES);
    boostName("shuffle", arr::STYLE_BLUES);
    boostName("bossa", arr::STYLE_BOSSA);
    boostName("latin", arr::STYLE_BOSSA);
    boostName("reggae", arr::STYLE_REGGAE);
    boostName("funk", arr::STYLE_FUNK);
    boostName("disco", arr::STYLE_DISCO);
    boostName("house", arr::STYLE_TECHNO);
    boostName("techno", arr::STYLE_TECHNO);
    boostName("synth", arr::STYLE_SYNTH);
    boostName("wave", arr::STYLE_SYNTH);
    boostName("dnb", arr::STYLE_DNB);
    boostName("country", arr::STYLE_COUNTRY);

    arr::AccompStyle best = arr::STYLE_POP_8B;
    int bestSc = -10000;
    for (int i = 0; i < arr::STYLE_COUNT; i++) {
        if (sc[i] > bestSc) {
            bestSc = sc[i];
            best = static_cast<arr::AccompStyle>(i);
        }
    }

    song.suggestedStyle = best;
    song.hasSuggestedStyle = true;
    const char* reason = "BPM";
    if (nameBoosted[best]) reason = "NAME";
    else if (best == arr::STYLE_SLOW_ROCK_68 && isCompound68) reason = "6/8";
    else if (isFourOnFloor && (best == arr::STYLE_DISCO || best == arr::STYLE_TECHNO)) reason = "4-FLR";
    else if (isOneDrop && best == arr::STYLE_REGGAE) reason = "1DROP";
    else if (isTripletDrum && (best == arr::STYLE_JAZZ || best == arr::STYLE_BLUES || best == arr::STYLE_SLOW_ROCK_68)) reason = "TRIP";
    else if (best == arr::STYLE_BOSSA && isRimHeavy) reason = "RIM";
    else if (best == arr::STYLE_CITY_POP || best == arr::STYLE_NEO_SOUL) reason = (sevPct >= 42u) ? "7TH+" : "GRV";
    else if (best == arr::STYLE_JPOP_DRIVE) reason = "DRIVE";
    else if (best == arr::STYLE_PIANO_BALLAD || best == arr::STYLE_BALLAD) reason = "SLOW";
    else if (best == arr::STYLE_ACOUSTIC_POP) reason = "ACOU";
    else if (best == arr::STYLE_SYNTH || best == arr::STYLE_TECHNO || best == arr::STYLE_DNB) reason = "SYNTH";
    else if (best == arr::STYLE_ROCK || best == arr::STYLE_POP_ROCK) reason = "ROCK";
    else if (hasDrums) reason = "DRUM";
    snprintf(song.styleReason, sizeof(song.styleReason), "%s", reason);
}

bool loadMidiFile(const char* fullPath, arr::SongData& song, char* errBuf, size_t errLen) {
    File f = SD.open(fullPath, FILE_READ);
    if (!f) {
        if (errBuf) snprintf(errBuf, errLen, "Open MIDI failed");
        return false;
    }

    song.isChordify = nameContainsCI(fullPath, "chordify");
    song.hasIntroCue = false;
    song.introCueQ = 0;
    song.chordSrc = arr::CHORD_SRC_NTT;
    song.evtCount = 0;
    song.hasSuggestedStyle = false;
    song.suggestedStyle = arr::STYLE_CITY_POP;
    song.timeSigNum = 4;
    song.timeSigDen = 4;
    song.styleReason[0] = '\0';
    memset(song.trkEvtCount, 0, sizeof(song.trkEvtCount));

    StreamMidReader reader(f);
    uint8_t hdrId[4];
    uint32_t hdrLen = 0;
    uint16_t smfFmt = 0, ntrks = 0, div = 0;
    if (!reader.readBytes(hdrId, 4) || memcmp(hdrId, "MThd", 4) != 0 ||
        !reader.readU32BE(hdrLen) || hdrLen < 6 ||
        !reader.readU16BE(smfFmt) || !reader.readU16BE(ntrks) || !reader.readU16BE(div)) {
        f.close();
        if (errBuf) snprintf(errBuf, errLen, "Invalid SMF header");
        return false;
    }
    if (smfFmt > 1 || (div & 0x8000u) || div == 0) {
        f.close();
        if (errBuf) snprintf(errBuf, errLen, "Unsupported MIDI fmt");
        return false;
    }
    if (hdrLen > 6 && !reader.skip(hdrLen - 6)) {
        f.close();
        if (errBuf) snprintf(errBuf, errLen, "Truncated header");
        return false;
    }

    std::unique_ptr<TempoEvt[]> tempos(new (std::nothrow) TempoEvt[MAX_TEMPOS]);
    std::unique_ptr<TrackScanInfo[]> trkStats(new (std::nothrow) TrackScanInfo[MAX_SMF_TRKS]);
    std::unique_ptr<MarkerEvt[]> rawMarkers(new (std::nothrow) MarkerEvt[MAX_MARKERS]);
    std::unique_ptr<ChordLabelEvt[]> chordLabels;
    if (!song.isChordify) chordLabels.reset(new (std::nothrow) ChordLabelEvt[MAX_CHORD_LABELS]);
    if (!tempos || !trkStats || !rawMarkers) {
        f.close();
        if (errBuf) snprintf(errBuf, errLen, "Low heap for scan");
        return false;
    }
    tempos[0] = { 0, 500000u };
    size_t tempoCount = 1;
    size_t scannedTrks = 0;
    size_t rawMarkerCount = 0;
    size_t chordLabelCount = 0;
    KeySigInfo keySig;
    MidiStyleProfile styleProf;

    for (uint16_t t = 0; t < ntrks && scannedTrks < MAX_SMF_TRKS; t++) {
        uint8_t cId[4];
        uint32_t cLen = 0;
        if (!reader.readBytes(cId, 4) || !reader.readU32BE(cLen)) break;
        uint32_t dataStart = reader.tellAbs();
        if (memcmp(cId, "MTrk", 4) == 0) {
            trkStats[scannedTrks].startOff = dataStart;
            trkStats[scannedTrks].length = cLen;
            scanOrExtractTrack(reader, dataStart, cLen, div, tempos.get(), &tempoCount,
                               &trkStats[scannedTrks], false, nullptr, 0, nullptr, nullptr, 0,
                               rawMarkers.get(), &rawMarkerCount, MAX_MARKERS, &keySig,
                               chordLabels.get(), &chordLabelCount, chordLabels ? MAX_CHORD_LABELS : 0,
                               &styleProf);
            scannedTrks++;
        }
        if (!reader.seekAbs(dataStart + cLen)) break;
    }

    for (size_t i = 1; i < tempoCount; i++) {
        TempoEvt key = tempos[i];
        size_t j = i;
        while (j > 0 && tempos[j - 1].tick > key.tick) {
            tempos[j] = tempos[j - 1];
            j--;
        }
        tempos[j] = key;
    }

    int8_t srcChord = -1;
    int64_t bestScore = -1000000;
    uint32_t minNoteTick = 0xFFFFFFFFu, maxNoteTick = 0;
    for (size_t i = 0; i < scannedTrks; i++) {
        if (trkStats[i].noteCount == 0) continue;
        if (trkStats[i].minTick < minNoteTick) minNoteTick = trkStats[i].minTick;
        if (trkStats[i].maxTick > maxNoteTick) maxNoteTick = trkStats[i].maxTick;
        uint64_t meanP = trkStats[i].pitchSum / trkStats[i].noteCount;
        bool isChordName = nameContainsCI(trkStats[i].name, "chord") ||
                           nameContainsCI(trkStats[i].name, "keys") ||
                           nameContainsCI(trkStats[i].name, "harm");
        bool isExclName = nameContainsCI(trkStats[i].name, "bass") ||
                          nameContainsCI(trkStats[i].name, "melody") ||
                          nameContainsCI(trkStats[i].name, "vocal") ||
                          nameContainsCI(trkStats[i].name, "lead") ||
                          nameContainsCI(trkStats[i].name, "drum");
        int64_t score = static_cast<int64_t>(trkStats[i].simul3Count) * 64 +
                        static_cast<int64_t>(trkStats[i].polyCount) * 16 +
                        static_cast<int64_t>(trkStats[i].noteCount / 4u);
        if (meanP >= 48u) score += 200;
        if (isChordName) score += 100000;
        if (isExclName) score -= 50000;
        if (srcChord < 0 || score > bestScore) {
            bestScore = score;
            srcChord = static_cast<int8_t>(i);
        }
    }
    if (srcChord < 0) {
        f.close();
        if (errBuf) snprintf(errBuf, errLen, "No pitched notes");
        return false;
    }

    int8_t srcBass = -1;
    uint64_t chordMean = trkStats[srcChord].pitchSum / trkStats[srcChord].noteCount;
    for (size_t i = 0; i < scannedTrks; i++) {
        if (static_cast<int8_t>(i) == srcChord || trkStats[i].noteCount < 4) continue;
        if (nameContainsCI(trkStats[i].name, "bass")) {
            srcBass = static_cast<int8_t>(i);
            break;
        }
    }
    if (srcBass < 0) {
        for (size_t i = 0; i < scannedTrks; i++) {
            if (static_cast<int8_t>(i) == srcChord || trkStats[i].noteCount < 4) continue;
            uint64_t meanP = trkStats[i].pitchSum / trkStats[i].noteCount;
            if (trkStats[i].polyCount * 8u <= trkStats[i].noteCount && meanP < chordMean) {
                srcBass = static_cast<int8_t>(i);
                break;
            }
        }
    }

    int8_t srcMelody = -1;
    if (!song.isChordify) {
        for (size_t i = 0; i < scannedTrks; i++) {
            if (static_cast<int8_t>(i) == srcChord || static_cast<int8_t>(i) == srcBass || trkStats[i].noteCount < 4) continue;
            if (nameContainsCI(trkStats[i].name, "melody") ||
                nameContainsCI(trkStats[i].name, "vocal") ||
                nameContainsCI(trkStats[i].name, "lead")) {
                srcMelody = static_cast<int8_t>(i);
                break;
            }
        }
    }

    uint32_t avgUsPerQn = tempos[0].usPerQn;
    if (maxNoteTick > minNoteTick) {
        uint64_t spanUs = tickToUs(maxNoteTick, div, tempos.get(), tempoCount) -
                          tickToUs(minNoteTick, div, tempos.get(), tempoCount);
        uint64_t spanTicks = maxNoteTick - minNoteTick;
        if (spanUs > 0 && spanTicks > 0) avgUsPerQn = static_cast<uint32_t>((spanUs * div) / spanTicks);
    }
    uint32_t fileBeatUs = avgUsPerQn ? avgUsPerQn : 500000u;
    uint32_t bpmCalc = (60000000u + fileBeatUs / 2u) / fileBeatUs;
    if (bpmCalc < 40u) bpmCalc = 40u;
    if (bpmCalc > 240u) bpmCalc = 240u;

    // 單一 RawNote 緩衝區降階配置 + 借用 song.evts 當暫存和弦簇，防止無 PSRAM 裝置配置失敗重啟
    static_assert(sizeof(song.evts) >= sizeof(ChordCluster) * MAX_CLUSTERS, "song.evts scratch size");
    static_assert(alignof(ChordCluster) <= 4, "ChordCluster alignment");
    size_t rawCap = MAX_RAW_NOTES;
    std::unique_ptr<RawNote[]> rawBuf(new (std::nothrow) RawNote[rawCap]);
    if (!rawBuf) {
        rawCap = 1500u;
        rawBuf.reset(new (std::nothrow) RawNote[rawCap]);
    }
    if (!rawBuf) {
        rawCap = 900u;
        rawBuf.reset(new (std::nothrow) RawNote[rawCap]);
    }
    if (!rawBuf) {
        f.close();
        if (errBuf) snprintf(errBuf, errLen, "Out of heap (raw)");
        return false;
    }
    ChordCluster* clusters = reinterpret_cast<ChordCluster*>(song.evts);

    auto sortRaw = [](RawNote* arr, size_t n) {
        std::sort(arr, arr + n, [](const RawNote& a, const RawNote& b) {
            if (a.startMs != b.startMs) return a.startMs < b.startMs;
            return a.pitch < b.pitch;
        });
    };

    size_t chordRawCount = 0;
    scanOrExtractTrack(reader, trkStats[srcChord].startOff, trkStats[srcChord].length, div,
                       nullptr, nullptr, nullptr, true, tempos.get(), tempoCount,
                       rawBuf.get(), &chordRawCount, rawCap);
    delay(1);
    if (chordRawCount == 0) {
        f.close();
        if (errBuf) snprintf(errBuf, errLen, "No chord notes");
        return false;
    }
    sortRaw(rawBuf.get(), chordRawCount);

    size_t clusterCount = 0;
    uint32_t tolUs = (fileBeatUs * 3u) / 8u;
    for (size_t i = 0; i < chordRawCount;) {
        if (clusterCount >= MAX_CLUSTERS) break;
        ChordCluster& c = clusters[clusterCount];
        c = ChordCluster{};
        c.startUs = rawBuf[i].startUs();
        uint64_t durSum = 0;
        uint32_t velSum = 0;
        uint8_t rawPCount = 0;

        size_t j = i;
        while (j < chordRawCount && (rawBuf[j].startUs() - c.startUs) <= tolUs) {
            uint8_t p = rawBuf[j].pitch;
            bool dup = false;
            for (uint8_t u = 0; u < rawPCount; u++) {
                if (c.rawPitches[u] == p) { dup = true; break; }
            }
            if (!dup && rawPCount < 8) c.rawPitches[rawPCount++] = p;
            durSum += rawBuf[j].durUs();
            velSum += rawBuf[j].vel;
            j++;
        }
        c.rawPCount = rawPCount;
        size_t span = j - i;
        std::sort(c.rawPitches, c.rawPitches + rawPCount);
        uint8_t takeStart = (rawPCount > 4) ? (rawPCount - 4) : 0;
        c.count = (rawPCount - takeStart > 4) ? 4 : (rawPCount - takeStart);
        for (uint8_t k = 0; k < c.count; k++) c.notes[k] = c.rawPitches[takeStart + k];
        c.durUs = static_cast<uint32_t>(durSum / span);
        c.vel = static_cast<uint8_t>(std::min<uint32_t>(127u, std::max<uint32_t>(1u, velSum / span)));
        clusterCount++;
        i = j;
    }

    if (clusterCount == 0) {
        f.close();
        if (errBuf) snprintf(errBuf, errLen, "No chord clusters");
        return false;
    }

    // 抽取 Bass 軌以配對根音與保留原始 Bass 事件
    size_t bassRawCount = 0;
    if (srcBass >= 0) {
        scanOrExtractTrack(reader, trkStats[srcBass].startOff, trkStats[srcBass].length, div,
                           nullptr, nullptr, nullptr, true, tempos.get(), tempoCount,
                           rawBuf.get(), &bassRawCount, rawCap);
        delay(1);
        if (bassRawCount > 0) sortRaw(rawBuf.get(), bassRawCount);
    }

    uint16_t songScaleMask = buildScaleMaskFromKeySig(keySig);
    for (size_t ci = 0; ci < clusterCount; ci++) {
        ChordCluster& c = clusters[ci];
        uint8_t foundBass = 0;
        if (bassRawCount > 0) {
            uint32_t bestDist = fileBeatUs / 2u + 1u;
            for (size_t b = 0; b < bassRawCount; b++) {
                uint32_t bStartUs = rawBuf[b].startUs();
                uint32_t dist = (bStartUs > c.startUs) ? (bStartUs - c.startUs)
                                                       : (c.startUs - bStartUs);
                if (dist < bestDist) {
                    bestDist = dist;
                    foundBass = rawBuf[b].pitch;
                }
                if (bStartUs > c.startUs + fileBeatUs / 2u) break;
            }
        }
        uint8_t bassHint = foundBass ? foundBass : shiftIntoBassRange(c.rawPCount > 0 ? c.rawPitches[0] : 48);
        detectChordRootAndQual(c.rawPitches, c.rawPCount, bassHint, c.rootPc, c.qual, songScaleMask);
        // 有獨立 Bass 軌時保留原曲轉位低音；無 Bass 軌（如純鋼琴 Chordify）則對齊和弦根音避免誤判轉位
        c.bassNote = foundBass ? foundBass : shiftIntoBassRange(static_cast<uint8_t>(48u + c.rootPc));
    }

    // 寫入無截斷 1024 拍時間軸（以 originUs 絕對時間量化，消除切分和弦累積漂移並與 evts/Marker 100% 對齊）
    uint32_t originUs = clusters[0].startUs;
    memset(song.qCells, 0, sizeof(song.qCells));
    size_t maxEndQ = 0;
    for (size_t i = 0; i < clusterCount; i++) {
        const ChordCluster& c = clusters[i];
        uint32_t relUs = (c.startUs >= originUs) ? (c.startUs - originUs) : 0u;
        size_t qStart = static_cast<size_t>((static_cast<uint64_t>(relUs) + fileBeatUs / 2ULL) / fileBeatUs);
        if (qStart >= arr::MAX_QUARTERS) break;

        size_t qNext = arr::MAX_QUARTERS;
        if (i + 1u < clusterCount) {
            uint32_t nextRelUs = (clusters[i + 1u].startUs >= originUs) ? (clusters[i + 1u].startUs - originUs) : 0u;
            qNext = static_cast<size_t>((static_cast<uint64_t>(nextRelUs) + fileBeatUs / 2ULL) / fileBeatUs);
            if (qNext <= qStart) qNext = qStart + 1u;
        }
        size_t durQ = static_cast<size_t>((static_cast<uint64_t>(c.durUs) + fileBeatUs / 2ULL) / fileBeatUs);
        if (durQ < 1u) durQ = 1u;
        size_t qEnd = std::min<size_t>(arr::MAX_QUARTERS, std::min<size_t>(qStart + durQ, qNext));
        if (qEnd <= qStart) qEnd = std::min<size_t>(arr::MAX_QUARTERS, qStart + 1u);

        for (size_t q = qStart; q < qEnd; q++) {
            arr::QuarterCell& qc = song.qCells[q];
            memcpy(qc.notes, c.notes, 4);
            qc.count = c.count;
            qc.vel = c.vel;
            qc.bassNote = c.bassNote;
            qc.isOnset = (q == qStart) ? 1u : 0u;
            qc.rootPc = c.rootPc;
            qc.qual = c.qual;
        }
        if (i + 1u < clusterCount && qNext < arr::MAX_QUARTERS) {
            if (qNext > maxEndQ) maxEndQ = qNext;
        } else if (qEnd > maxEndQ) {
            maxEndQ = qEnd;
        }
    }
    size_t curQ = std::min<size_t>(arr::MAX_QUARTERS, maxEndQ);

    if (curQ == 0) {
        f.close();
        return false;
    }
    while ((curQ & 3u) != 0 && curQ < arr::MAX_QUARTERS) {
        song.qCells[curQ] = song.qCells[curQ - 1];
        song.qCells[curQ].isOnset = 0;
        curQ++;
    }
    if (curQ > arr::MAX_QUARTERS) curQ = arr::MAX_QUARTERS;

    song.valid = true;
    song.isDemo = false;
    song.bpm = static_cast<uint16_t>(bpmCalc);
    song.totalQuarters = static_cast<uint16_t>(curQ);
    song.totalBars = static_cast<uint16_t>((curQ + 3u) / 4u);
    buildTitleFromPath(fullPath, song.title, sizeof(song.title));

    clusters = nullptr;
    song.evtCount = 0;

    // 非 Chordify 且內含 Lyrics/Text 和弦標籤時，同步覆寫和弦名稱、轉位低音與和聲配置 (CHORD_SRC_LABEL)
    if (!song.isChordify && chordLabels && chordLabelCount > 0) {
        std::sort(chordLabels.get(), chordLabels.get() + chordLabelCount,
                  [](const ChordLabelEvt& a, const ChordLabelEvt& b) { return a.tick < b.tick; });
        song.chordSrc = arr::CHORD_SRC_LABEL;
        static const uint8_t IV[7][4] = {
            {0, 4, 7, 12}, {0, 3, 7, 12}, {0, 4, 7, 10},
            {0, 4, 7, 11}, {0, 3, 7, 10}, {0, 3, 6, 12}, {0, 5, 7, 12}
        };
        for (size_t li = 0; li < chordLabelCount; li++) {
            uint64_t lUs = tickToUs(chordLabels[li].tick, div, tempos.get(), tempoCount);
            uint32_t relUs = (lUs > originUs) ? static_cast<uint32_t>(lUs - originUs) : 0u;
            uint16_t q0 = static_cast<uint16_t>((relUs + fileBeatUs / 2u) / fileBeatUs);
            if (q0 >= song.totalQuarters) continue;
            uint16_t q1 = song.totalQuarters;
            if (li + 1u < chordLabelCount) {
                uint64_t nUs = tickToUs(chordLabels[li + 1u].tick, div, tempos.get(), tempoCount);
                uint32_t nRel = (nUs > originUs) ? static_cast<uint32_t>(nUs - originUs) : 0u;
                uint16_t nq = static_cast<uint16_t>((nRel + fileBeatUs / 2u) / fileBeatUs);
                if (nq > q0 && nq < q1) q1 = nq;
                else if (nq <= q0) continue;
            }
            uint8_t rPc = chordLabels[li].rootPc;
            uint8_t qual = chordLabels[li].qual;
            uint8_t bPc = (chordLabels[li].bassPc < 12u) ? chordLabels[li].bassPc : rPc;
            uint8_t base = static_cast<uint8_t>(60u + rPc);
            uint8_t bassMidi = shiftIntoBassRange(static_cast<uint8_t>(48u + bPc));
            for (uint16_t q = q0; q < q1; q++) {
                arr::QuarterCell& qc = song.qCells[q];
                qc.rootPc = rPc;
                qc.qual = qual;
                qc.count = 4;
                for (int k = 0; k < 4; k++) qc.notes[k] = static_cast<uint8_t>(base + IV[qual % 7u][k]);
                if (qc.vel == 0) qc.vel = 96;
                qc.bassNote = bassMidi;
                if (q == q0) qc.isOnset = 1u;
            }
        }
    }
    chordLabels.reset();

    // 非 Chordify：抽取原曲 Bass / Chord / Melody 音符事件以供精準回放及 Ch4 導唱
    if (!song.isChordify) {
        uint32_t maxSongPos = static_cast<uint32_t>(song.totalQuarters) * 24u;
        auto appendEvts = [&](const RawNote* notes, size_t cnt, uint8_t trkId, size_t maxForTrk) {
            size_t added = 0;
            for (size_t i = 0; i < cnt && song.evtCount < arr::MAX_SONG_EVTS && added < maxForTrk; i++) {
                uint32_t sUs = notes[i].startUs();
                if (sUs + (fileBeatUs / 4u) < originUs) continue;
                uint32_t relUs = (sUs > originUs) ? (sUs - originUs) : 0u;
                uint32_t pos = static_cast<uint32_t>((static_cast<uint64_t>(relUs) * 24ULL + fileBeatUs / 2ULL) / fileBeatUs);
                if (pos >= maxSongPos) continue;
                uint32_t dur = static_cast<uint32_t>((static_cast<uint64_t>(notes[i].durUs()) * 24ULL + fileBeatUs / 2ULL) / fileBeatUs);
                if (dur < 1u) dur = 1u;
                if (dur > 384u) dur = 384u;
                arr::SongNoteEvt& ev = song.evts[song.evtCount++];
                ev.pos = static_cast<uint16_t>(pos);
                ev.dur = static_cast<uint16_t>(dur);
                ev.pitch = notes[i].pitch;
                ev.vel = notes[i].vel ? notes[i].vel : 96u;
                ev.trk = trkId;
                song.trkEvtCount[trkId]++;
                added++;
            }
        };

        // 1. 目前 rawBuf 內即為 Bass 音符
        if (srcBass >= 0 && bassRawCount > 0) {
            appendEvts(rawBuf.get(), bassRawCount, arr::SONG_TRK_BASS, 2200u);
        }
        // 2. 重用 rawBuf 重新讀取 Chord 軌事件
        size_t cRead = 0;
        scanOrExtractTrack(reader, trkStats[srcChord].startOff, trkStats[srcChord].length, div,
                           nullptr, nullptr, nullptr, true, tempos.get(), tempoCount,
                           rawBuf.get(), &cRead, rawCap);
        delay(1);
        if (cRead > 0) {
            sortRaw(rawBuf.get(), cRead);
            appendEvts(rawBuf.get(), cRead, arr::SONG_TRK_CHORD, 1800u);
        }
        // 3. 若有 Melody / Vocal / Lead 軌，讀取供 Ch4 導唱
        if (srcMelody >= 0) {
            size_t mRead = 0;
            scanOrExtractTrack(reader, trkStats[srcMelody].startOff, trkStats[srcMelody].length, div,
                               nullptr, nullptr, nullptr, true, tempos.get(), tempoCount,
                               rawBuf.get(), &mRead, rawCap);
            delay(1);
            if (mRead > 0) {
                sortRaw(rawBuf.get(), mRead);
                appendEvts(rawBuf.get(), mRead, arr::SONG_TRK_MELODY, 1120u);
            }
        }

        if (song.evtCount > 1u) {
            std::sort(song.evts, song.evts + song.evtCount,
                      [](const arr::SongNoteEvt& a, const arr::SongNoteEvt& b) {
                          if (a.pos != b.pos) return a.pos < b.pos;
                          if (a.trk != b.trk) return a.trk < b.trk;
                          return a.pitch < b.pitch;
                      });
        }
    }
    f.close();
    rawBuf.reset();
    trkStats.reset();

    // 解析 MIDI Marker (0xFF 0x06) 驅動段落標籤與伴奏張力 A-D
    song.cueCount = 0;
    for (size_t m = 0; m < rawMarkerCount && song.cueCount < 32u; m++) {
        uint64_t mUs = tickToUs(rawMarkers[m].tick, div, tempos.get(), tempoCount);
        if (mUs + (fileBeatUs * 2u) < originUs && nameContainsCI(rawMarkers[m].label, "drum")) {
            continue; // 略過和弦開始前的純鼓前奏標記，以免誤蓋 Bar 001
        }
        uint32_t relUs = (mUs > originUs) ? static_cast<uint32_t>(mUs - originUs) : 0u;
        uint16_t qIdx = static_cast<uint16_t>((relUs + fileBeatUs / 2u) / fileBeatUs);
        qIdx = static_cast<uint16_t>((qIdx / 4u) * 4u);
        if (qIdx >= song.totalQuarters) continue;
        arr::SectionCue& cue = song.cues[song.cueCount];
        cue.startQ = qIdx;
        mapMarkerLabelToRoleAndEnergy(rawMarkers[m].label, cue.role, cue.energy);
        snprintf(cue.label, sizeof(cue.label), "%s", rawMarkers[m].label);
        if (song.cueCount > 0 && song.cues[song.cueCount - 1u].startQ == qIdx) {
            song.cues[song.cueCount - 1u] = cue;
        } else {
            song.cueCount++;
        }
    }

    if (song.cueCount > 0) {
        std::sort(song.cues, song.cues + song.cueCount,
                  [](const arr::SectionCue& a, const arr::SectionCue& b) { return a.startQ < b.startQ; });
        for (uint8_t ci = 0; ci < song.cueCount; ci++) {
            if (!song.hasIntroCue && song.cues[ci].role == arr::ROLE_INTRO) {
                song.hasIntroCue = true;
                song.introCueQ = song.cues[ci].startQ;
            }
            uint16_t q0 = song.cues[ci].startQ;
            uint16_t q1 = (ci + 1u < song.cueCount) ? song.cues[ci + 1u].startQ : song.totalQuarters;
            if (q1 > song.totalQuarters) q1 = song.totalQuarters;
            for (uint16_t q = q0; q < q1; q++) {
                song.qCells[q].energy = song.cues[ci].energy;
                song.qCells[q].role = song.cues[ci].role;
            }
        }
    } else {
        if (!analyzeSectionsFromMelodyTrack(song)) {
            assignSectionEnergy(song);
        }
    }
    if (styleProf.hasTimeSig) {
        song.timeSigNum = styleProf.timeSigNum;
        song.timeSigDen = styleProf.timeSigDen;
    }
    detectRecommendedStyle(song, styleProf, fullPath);
    return true;
}

// 內建免插卡示範歌曲產生器
void fillChordBar(arr::SongData& song, size_t barIdx, uint8_t rootPc, uint8_t qual, uint8_t energy) {
    static const uint8_t IV[7][4] = {
        {0, 4, 7, 12}, // MAJ
        {0, 3, 7, 12}, // MIN
        {0, 4, 7, 10}, // DOM7
        {0, 4, 7, 11}, // MAJ7
        {0, 3, 7, 10}, // MIN7
        {0, 3, 6, 12}, // DIM
        {0, 5, 7, 12}  // SUS4
    };
    uint8_t base = static_cast<uint8_t>(60u + rootPc);
    uint8_t bass = shiftIntoBassRange(base);
    for (size_t b = 0; b < 4; b++) {
        size_t q = barIdx * 4u + b;
        if (q >= arr::MAX_QUARTERS) return;
        arr::QuarterCell& qc = song.qCells[q];
        qc.count = 4;
        for (int k = 0; k < 4; k++) qc.notes[k] = static_cast<uint8_t>(base + IV[qual % 7u][k]);
        qc.vel = energy ? 108 : 94;
        qc.bassNote = bass;
        qc.isOnset = (b == 0) ? 1u : 0u;
        qc.rootPc = rootPc;
        qc.qual = qual;
        qc.energy = energy;
        qc.role = (energy >= 3u) ? arr::ROLE_CLIMAX : ((energy == 2u) ? arr::ROLE_CHORUS : ((energy == 1u) ? arr::ROLE_PRE_CHORUS : arr::ROLE_VERSE_A));
    }
}

void loadDemoSong(uint8_t demoIdx, arr::SongData& song) {
    memset(song.qCells, 0, sizeof(song.qCells));
    song.cueCount = 0;
    song.valid = true;
    song.isDemo = true;
    song.isChordify = false;
    song.hasIntroCue = false;
    song.introCueQ = 0;
    song.chordSrc = arr::CHORD_SRC_NTT;
    song.evtCount = 0;
    song.timeSigNum = 4;
    song.timeSigDen = 4;
    song.hasSuggestedStyle = true;
    snprintf(song.styleReason, sizeof(song.styleReason), "DEMO");
    memset(song.trkEvtCount, 0, sizeof(song.trkEvtCount));
    if (demoIdx == 0) {
        snprintf(song.title, sizeof(song.title), "[DEMO] CityPop IV-iii-ii-V");
        song.bpm = 116;
        song.totalBars = 16;
        song.totalQuarters = 64;
        song.suggestedStyle = arr::STYLE_CITY_POP;
        // 16 小節四級能量遞進 (Verse A -> Pre-Ch -> Chorus -> Climax)
        const uint8_t R[8] = { 5, 4, 2, 7, 5, 7, 4, 9 }; // Fmaj7 Em7 Dm7 G7 | Fmaj7 G7 Em7 Am7
        const uint8_t Q[8] = { arr::QUAL_MAJ7, arr::QUAL_MIN7, arr::QUAL_MIN7, arr::QUAL_DOM7,
                               arr::QUAL_MAJ7, arr::QUAL_DOM7, arr::QUAL_MIN7, arr::QUAL_MIN7 };
        for (size_t i = 0; i < 16; i++) {
            fillChordBar(song, i, R[i % 8], Q[i % 8], static_cast<uint8_t>(i / 4u));
        }
    } else {
        snprintf(song.title, sizeof(song.title), "[DEMO] Synthwave Cm-Ab");
        song.bpm = 112;
        song.totalBars = 16;
        song.totalQuarters = 64;
        song.suggestedStyle = arr::STYLE_SYNTH;
        const uint8_t R[8] = { 0, 8, 3, 10, 5, 0, 8, 7 }; // Cm Ab Eb Bb Fm Cm Ab G7
        const uint8_t Q[8] = { arr::QUAL_MIN, arr::QUAL_MAJ7, arr::QUAL_MAJ, arr::QUAL_MAJ,
                               arr::QUAL_MIN7, arr::QUAL_MIN, arr::QUAL_MAJ, arr::QUAL_DOM7 };
        for (size_t i = 0; i < 16; i++) {
            fillChordBar(song, i, R[i % 8], Q[i % 8], static_cast<uint8_t>(i / 4u));
        }
    }
    song.cueCount = 4;
    song.cues[0] = { 0,  arr::ROLE_VERSE_A,    0, "Verse A" };
    song.cues[1] = { 16, arr::ROLE_PRE_CHORUS, 1, "Pre-Ch" };
    song.cues[2] = { 32, arr::ROLE_CHORUS,     2, "Chorus" };
    song.cues[3] = { 48, arr::ROLE_CLIMAX,     3, "Climax" };
}

} // namespace midiparse

// ============================================================================
// 【模組 5】MicroSD 檔案掃描與設定檔 (Preferences)
// ============================================================================
namespace storage {

constexpr size_t MAX_LIST_FILES = 64;
bool g_sdMounted = false;
SPIClass g_sdSpi(FSPI);

bool initSD() {
    if (g_sdMounted) {
        SD.end();
        g_sdMounted = false;
        delay(10);
    }
    g_sdSpi.begin(arr::SD_SCK_PIN, arr::SD_MISO_PIN, arr::SD_MOSI_PIN, arr::SD_CS_PIN);
    if (!SD.begin(arr::SD_CS_PIN, g_sdSpi, 25000000u, "/sd", arr::SD_MAX_FILES)) {
        delay(20);
        if (!SD.begin(arr::SD_CS_PIN, g_sdSpi, 16000000u, "/sd", arr::SD_MAX_FILES)) {
            g_sdMounted = false;
            return false;
        }
    }
    g_sdMounted = true;
    if (!SD.exists("/midi")) {
        SD.mkdir("/midi");
    }
    return true;
}

bool isMidiName(const char* name) {
    if (!name || name[0] == '.') return false;
    const char* dot = strrchr(name, '.');
    if (!dot) return false;
    return (strcasecmp(dot, ".mid") == 0 || strcasecmp(dot, ".midi") == 0);
}

void scanFolder(const char* dirPath, const char* prefixTag, arr::MidiFileEntry* list, size_t& count) {
    if (!g_sdMounted || !SD.exists(dirPath)) return;
    File dir = SD.open(dirPath);
    if (!dir || !dir.isDirectory()) {
        if (dir) dir.close();
        return;
    }
    while (count < MAX_LIST_FILES) {
        File entry = dir.openNextFile();
        if (!entry) break;
        if (!entry.isDirectory()) {
            const char* rawName = entry.name();
            const char* base = strrchr(rawName, '/');
            base = base ? (base + 1) : rawName;
            if (isMidiName(base)) {
                arr::MidiFileEntry& e = list[count];
                e = arr::MidiFileEntry{};
                e.isDemo = false;
                if (strcmp(dirPath, "/") == 0) {
                    snprintf(e.path, sizeof(e.path), "/%s", base);
                } else {
                    snprintf(e.path, sizeof(e.path), "%s/%s", dirPath, base);
                }
                snprintf(e.name, sizeof(e.name), "%s%s", prefixTag, base);
                // 去除重複路徑
                bool dup = false;
                for (size_t k = 0; k < count; k++) {
                    if (strcmp(list[k].path, e.path) == 0) { dup = true; break; }
                }
                if (!dup) count++;
            }
        }
        entry.close();
    }
    dir.close();
}

size_t scanAllSongs(arr::MidiFileEntry* list) {
    size_t count = 0;
    // 內建 2 首 Demo 固定置頂
    list[count] = arr::MidiFileEntry{ true, 0, "", "[DEMO] CityPop IV-iii-ii-V" };
    count++;
    list[count] = arr::MidiFileEntry{ true, 1, "", "[DEMO] Synthwave Cm-Ab" };
    count++;

    if (g_sdMounted) {
        scanFolder("/midi", "", list, count);
        scanFolder("/skiff/midi", "[SKF] ", list, count);
        scanFolder("/", "[ROOT] ", list, count);
    }

    // SD 卡曲目依顯示名稱字母排序
    if (count > 3) {
        std::sort(list + 2, list + count, [](const arr::MidiFileEntry& a, const arr::MidiFileEntry& b) {
            return strcasecmp(a.name, b.name) < 0;
        });
    }
    return count;
}

} // namespace storage

// ============================================================================
// 【模組 6A】Yamaha Genos2 資料驅動風格表 (Flash constexpr，零 SRAM 開銷)
// - 支援 14 種音樂風格，每種含 Main A/B/C/D、3 級過門 Fill、Intro 與 Ending。
// ============================================================================
namespace stylegen {

// GM 鼓組與拉丁打擊樂器音高表
constexpr uint8_t GM_KICK     = 36;
constexpr uint8_t GM_RIM      = 37;
constexpr uint8_t GM_SNARE    = 38;
constexpr uint8_t GM_CLAP     = 39;
constexpr uint8_t GM_CHH      = 42;
constexpr uint8_t GM_PHH      = 44;
constexpr uint8_t GM_LOWTOM   = 45;
constexpr uint8_t GM_OHH      = 46;
constexpr uint8_t GM_MIDTOM   = 47;
constexpr uint8_t GM_CRASH    = 49;
constexpr uint8_t GM_HITOM    = 50;
constexpr uint8_t GM_RIDE     = 51;
constexpr uint8_t GM_RIDEBELL = 53;
constexpr uint8_t GM_TAMB     = 54;
constexpr uint8_t GM_COWBELL  = 56;
constexpr uint8_t GM_HICONGA  = 63;
constexpr uint8_t GM_TIMBALE  = 65;
constexpr uint8_t GM_SHAKER   = 70;

// 編譯期 16 步進 (或 12 步進 8T) 字串轉位元遮罩
constexpr uint16_t B(const char* s) {
    uint16_t m = 0;
    uint8_t bit = 0;
    for (size_t i = 0; s[i] != '\0' && bit < 16u; i++) {
        if (s[i] == ' ') continue;
        if (s[i] != '.' && s[i] != '-') m |= static_cast<uint16_t>(1u << bit);
        bit++;
    }
    return m;
}

struct DrumBarPat {
    uint16_t kick;
    uint16_t snare;
    uint16_t rimClap;
    uint16_t chh;
    uint16_t ohh;
    uint16_t hiTom;
    uint16_t midTom;
    uint16_t lowTom;
    uint16_t perc1;
    uint16_t perc2;
    uint16_t accent;
    uint16_t ghost;
};

enum BassCode : uint8_t {
    BC_REST = 0, BC_HOLD = 1, BC_ROOT = 2, BC_3RD = 3,
    BC_5TH  = 4, BC_5LO  = 5, BC_6TH  = 6, BC_7TH = 7,
    BC_OCT  = 8, BC_APPR = 9, BC_R_ST = 10, BC_O_ST = 11
};

struct BassBar16 {
    uint8_t s[16];
};

constexpr BassBar16 BP(const char* p) {
    BassBar16 r{};
    uint8_t idx = 0;
    for (size_t i = 0; p[i] != '\0' && idx < 16u; i++) {
        char c = p[i];
        if (c == ' ') continue;
        uint8_t v = BC_REST;
        if (c == '-') v = BC_HOLD;
        else if (c == '1') v = BC_ROOT;
        else if (c == '3') v = BC_3RD;
        else if (c == '5') v = BC_5TH;
        else if (c == 'L') v = BC_5LO;
        else if (c == '6') v = BC_6TH;
        else if (c == '7') v = BC_7TH;
        else if (c == '8') v = BC_OCT;
        else if (c == 'A') v = BC_APPR;
        else if (c == 'S') v = BC_R_ST;
        else if (c == 'O') v = BC_O_ST;
        r.s[idx++] = v;
    }
    return r;
}

enum AutoKeysType : uint8_t {
    AK_COMP         = 0,
    AK_ARP_1_4      = 1,
    AK_ARP_1_8      = 2,
    AK_ARP_1_16_1OC = 3,
    AK_ARP_1_16_2OC = 4
};

struct StyleSpec {
    bool isTriplet;
    bool swing16;
    uint8_t perc1Note;
    uint8_t perc2Note;
    uint8_t rimNoteLow;
    uint8_t rimNoteHigh;
    bool usePhhForChh;
    uint8_t autoKeys[4];
    uint16_t compMask[4];
    uint8_t compGate[4];
    uint8_t padVel[4];
    DrumBarPat mainDrum[4];
    DrumBarPat fillDrum[4]; // 0:Phrase(1拍呼吸), 1:VocalCue(整小節進唱提示), 2:Build(進副歌), 3:Climax
    DrumBarPat introDrum;
    DrumBarPat endingDrum;
    BassBar16 mainBass[4];
};

// 共用標準句尾輕過門、曲風專屬進主歌提示過門 (Vocal Cue)、副歌推進與收尾模板
constexpr DrumBarPat FILL_PHRASE_SUBTLE = {
    B("x.......x......."), B("....x.......x.x."), 0, B("x.x.x.x.x.x.x..."), 0,
    0, 0, B("...............x"), 0, 0,
    B("x...x...x...x..x"), B(".............x..")
};
constexpr DrumBarPat FILL_TRIPLET_SUBTLE = {
    B("x.....x....."), B("...x.....x.x"), 0, B("x.xx.xx.xx.."), 0,
    0, 0, 0, 0, 0,
    B("x..x..x..x.x"), 0
};
// 進主歌歌手提示過門 (Cue)：前 2 拍穩定打拍、第 3-4 拍清晰導音進唱
constexpr DrumBarPat CUE_DISCO_POP = {
    B("x...x...x...x..."), B("....x...x.x.xx.."), B("........x...x..."), B("x.x.x.x.x.x.x..."), B("..............x."),
    0, B("............xx.."), 0, B("..x...x...x...x."), 0,
    B("x...x...x.x.xxx."), 0
};
constexpr DrumBarPat CUE_POP_8B = {
    B("x.......x...x..."), B("....x...x...x..."), 0, B("x.x.x.x.x.x....."), B("..............x."),
    B("..........xx...."), B("............xx.."), B("..............x."), B("..x...x...x...x."), 0,
    B("x...x...x.x.xxx."), 0
};
constexpr DrumBarPat CUE_BALLAD = {
    B("x.........x...x."), B("............x.x."), B("....x...x......."), B("x.x.x.x.x.x.x..."), B("..............x."),
    0, B("..........xx...."), B("..............x."), B("xxxxxxxxxxxxxxxx"), 0,
    B("x...x...x...x.x."), B("........x.x.....")
};
constexpr DrumBarPat CUE_ROCK = {
    B("x...x...x...x..x"), B("....x...x.x.xx.."), 0, 0, B("x.x.x.x.x.x....x"),
    B("..........xx...."), B("............xx.."), B("..............x."), 0, 0,
    B("x...x...x.x.xxxx"), 0
};
constexpr DrumBarPat CUE_BOSSA = {
    B("x.....x.x.....x."), 0, B("x..x..x.x.x.x.x."), B("x.x.x.x.x.x.x..."), 0,
    0, 0, 0, B("xxxxxxxxxxxxxxxx"), B("........x.x.xx.."),
    B("x..x..x.x.x.xxx."), 0
};
constexpr DrumBarPat CUE_FUNK = {
    B("x..x....x...x..."), B("....x...x..xx.xx"), B("........x...x..."), B("x.x.x.x.x.x....."), B("..............x."),
    0, 0, 0, B("..x...x...x...x."), 0,
    B("x...x...x..xx.xx"), 0
};
constexpr DrumBarPat CUE_REGGAE = {
    B("........x...x..."), B("........x.x.xx.."), B("....x.......x..."), B("x.x.x.x.x......."), B("..............x."),
    B("..........xx...."), 0, B("..............x."), 0, B("............x.x."),
    B("........x.x.xxx."), 0
};
constexpr DrumBarPat CUE_COUNTRY = {
    B("x...x...x...x..."), B("....x...x.x.x.xx"), B("........x...x..."), B("x.x.x.x.x.x....."), 0,
    0, B("............x..."), 0, B("x.x.x.x.x.x.x..."), 0,
    B("x...x...x.x.x.xx"), 0
};
constexpr DrumBarPat CUE_TECHNO = {
    B("x...x...x...x..."), B("........x.x.xxxx"), B("....x.......x..."), B("x.x.x.x........."), B("..x...x........x"),
    0, 0, 0, 0, 0,
    B("........x.x.xxxx"), 0
};
constexpr DrumBarPat CUE_DNB = {
    B("x.......x...x..."), B("....x...x.x.xx.x"), 0, B("x.x.x.x.x......."), B("..............x."),
    0, 0, B(".............x.."), B("x.x.x.x.x.x.x.x."), 0,
    B("x...x...x.x.xx.x"), 0
};
constexpr DrumBarPat CUE_TRIPLET = {
    B("x.....x..x.."), B("...x....x.xx"), 0, B("x.xx.xx....."), B("...........x"),
    0, B("........xx.."), B("..........x."), B("x..x..x..x.."), 0,
    B("x..x..x.xxxx"), 0
};

constexpr DrumBarPat FILL_LIGHT = {
    B("x.......x.....x."), B("....x..x....x..."), 0, B("x.x.x.x.x......."), 0,
    0, B("..........x....."), B(".............x.."), 0, 0,
    B("x...x.......x.x."), B(".......x........")
};
constexpr DrumBarPat FILL_BUILD = {
    B("x.......x.....x."), B("....x..xx......."), 0, B("x.x.x.x........."), B("...............x"),
    B(".........xx....."), B("...........xx..."), B(".............xx."), 0, 0,
    B("x...x...x...x.x."), B(".......x........")
};
constexpr DrumBarPat FILL_DISCO_BUILD = {
    B("x...x...x...x..."), B("....x...x.xxxxxx"), B("....x...x...x..."), B("x.x.x.x........."), B("..x...x........x"),
    0, 0, 0, B("x.x.x.x.x.x.x.x."), 0,
    B("x...x...x.xxxxxx"), 0
};
constexpr DrumBarPat FILL_BALLAD_BUILD = {
    B("x.....x.x.....x."), B("....x....xx.xx.."), B("....x..........."), B("x.x.x.x.x......."), B("...............x"),
    B("..........xx...."), B("............xx.."), B("..............x."), B("xxxxxxxxxxxxxxxx"), 0,
    B("x...x...x.x.xxx."), B(".......x........")
};
constexpr DrumBarPat FILL_BOSSA_BUILD = {
    B("x.....x.x.....x."), B("..........x.x.xx"), B("x..x..x...x.x..."), B("x.x.x.x.x.x....."), 0,
    0, 0, 0, B("xxxxxxxxxxxxxxxx"), B("..x..x..x.x.x.x."),
    B("x..x..x.x.x.xxxx"), 0
};
constexpr DrumBarPat FILL_CLIMAX = {
    B("x...x...x.....x."), B("..x..x.xx.x....."), 0, 0, B("...............x"),
    B("...........xx..."), B(".............x.."), B("..............x."), 0, 0,
    B("x...x..xx.x..xx."), 0
};
constexpr DrumBarPat FILL_ROCK_BUILD = {
    B("x...x...x.....x."), B("....x...xx......"), 0, 0, B("x.x.x.x........x"),
    B("..........xx...."), B("............xx.."), B("..............x."), 0, 0,
    B("x...x...xx..xxx."), 0
};
constexpr DrumBarPat FILL_TECHNO_ROLL = {
    B("x...x...x...x..."), B("x.x.x.x.xxxxxxxx"), B("....x.......x..."), 0, B("..x...x........x"),
    0, 0, 0, 0, 0,
    B("........x.x.xxxx"), B("x.x.x.x.........")
};
constexpr DrumBarPat FILL_REGGAE = {
    B("........x......."), B("..........x.x..."), B("....x..........."), 0, B("..x...x........x"),
    B("........xx......"), 0, B("..............x."), 0, B("............x.x."),
    B("........x...x.x."), 0
};
constexpr DrumBarPat FILL_COUNTRY = {
    B("x.......x.....x."), B("....x...x.x.x..."), 0, B("x.x.x.x........."), 0,
    0, B(".............xx."), 0, B("x.x.x.x........."), 0,
    B("x...x...x.x.x.x."), 0
};
constexpr DrumBarPat FILL_DNB = {
    B("x.........x....."), B("....x..x.x.xx.x."), 0, B("x.x.x.x........."), B("...............x"),
    0, B("............x..."), B(".............x.."), B("x.x.x.x.x.x.x.x."), 0,
    B("x...x.....x.x.x."), B(".......x.x......")
};
constexpr DrumBarPat FILL_TRIPLET = {
    B("x.....x....x"), B("...x....x..."), 0, B("x.xx.xx....."), B("...........x"),
    0, B(".........xx."), B("..........x."), 0, 0,
    B("x..x..x..x.x"), 0
};
constexpr DrumBarPat END_STD = {
    B("x.......x......."), B("....x.......x..."), 0, B("x.x.x.x.x.x....."), 0,
    0, 0, 0, 0, 0,
    B("x...x...x...x..."), 0
};
constexpr DrumBarPat END_DISCO = {
    B("x...x...x......."), B("....x.......x..."), B("....x.......x..."), B("x.x.x.x........."), B("..x...x.....x..."),
    0, 0, 0, B("..x...x........."), 0,
    B("x...x...x...x..."), 0
};
constexpr DrumBarPat END_BALLAD = {
    B("x.......x......."), 0, B("....x.......x..."), B("x.x.x.x........."), 0,
    0, 0, 0, B("x.x.x.x.x......."), 0,
    B("x.......x......."), 0
};
constexpr DrumBarPat END_ROCK = {
    B("x.......x...x..."), B("....x.......x..."), 0, 0, B("x.x.x.x........."),
    0, B("..........x....."), B("..............x."), 0, 0,
    B("x...x...x...x..."), 0
};
constexpr DrumBarPat END_BOSSA = {
    B("x.......x......."), 0, B("x..x..x...x....."), B("x.x.x.x........."), 0,
    0, 0, 0, B("x.x.x.x.x......."), 0,
    B("x..x....x......."), 0
};
constexpr DrumBarPat END_TRIPLET = {
    B("x.....x....."), B("...x.....x.."), 0, 0, 0,
    0, 0, 0, B("x.xx.xx....."), 0,
    B("x..x.....x.."), 0
};

// 14 種曲風完整定義表 (Flash .rodata)
constexpr StyleSpec STYLE_SPECS[arr::STYLE_COUNT] = {
    // [0] CITY POP (Default)
    {
        false, true, GM_TAMB, GM_COWBELL, GM_RIM, GM_CLAP, false,
        { AK_COMP, AK_COMP, AK_COMP, AK_ARP_1_16_2OC },
        { B("x.....x.....x..."), B("x..x..x...x...x."), B("x..x..x...x.x..x"), B("x..x..x...x.x..x") },
        { 12, 7, 5, 5 }, { 0, 56, 78, 92 },
        {
            { B("x.....x...x....."), 0, B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x..x..x...x....."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, B("..x...x...x...x."), 0, B("x...x...x...x.x."), 0 },
            { B("x..x..x...x....."), B("....x..x....x..x"), B("....x.......x..."), B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, B("..x...x...x...x."), 0, B("x...x...x...x..."), B(".......x.......x") },
            { B("x..x..x...x..x.."), B("....x..x.x..x..x"), B("....x.......x..."), B("xxxxxxxxxxxx.xx."), B("......x.......x."), 0,0,0, B("x.x.x.x.x.x.x.x."), B("x.....x.....x..."), B("x...x...x...x..."), B(".x.x.x.xx.x.x..x") }
        },
        { FILL_PHRASE_SUBTLE, CUE_DISCO_POP, FILL_DISCO_BUILD, FILL_CLIMAX },
        { B("x.....x...x....."), B("....x.......x..."), B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("..x...x...x...x."), 0, B("x...x...x...x..."), 0 },
        END_DISCO,
        {
            BP("1-----1---L-5---"),
            BP("1-8..1.85---1.A."),
            BP("1-8..1.O5.7.1OA."),
            BP("1-8.3.1O5.7O18A.")
        }
    },
    // [1] 8-BEAT POP
    {
        false, false, GM_TAMB, GM_CLAP, GM_RIM, GM_CLAP, false,
        { AK_COMP, AK_ARP_1_8, AK_ARP_1_16_1OC, AK_ARP_1_16_2OC },
        { B("x.......x......."), B("x.....x.....x..."), B("x..x..x...x...x."), B("x..x..x...x...x.") },
        { 18, 12, 10, 6 }, { 0, 52, 76, 90 },
        {
            { B("x.........x....."), 0, B("....x.......x..."), B("x...x...x...x..."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x.....x...x....."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x.....x.x.x..x.."), B("....x.......x..."), B("....x.......x..."), B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, B("..x...x...x...x."), 0, B("x...x...x...x..."), 0 },
            { B("x..x..x.x.x..x.."), B("....x..x....x..."), B("....x.......x..."), B("xxxxxxxxxxxxxx.x"), B("..............x."), 0,0,0, B("x.x.x.x.x.x.x.x."), 0, B("x...x...x...x..."), B(".x.x.x.x.x.x.x..") }
        },
        { FILL_PHRASE_SUBTLE, CUE_POP_8B, FILL_BUILD, FILL_CLIMAX },
        { B("x.....x...x....."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("..x...x...x...x."), 0, B("x...x...x...x..."), 0 },
        END_STD,
        {
            BP("1-------L-------"),
            BP("1-----1-5---1-A-"),
            BP("1---..1-L-1-5-A-"),
            BP("1-1-8-1-L-1-5-A-")
        }
    },
    // [2] 16-BEAT BALLAD
    {
        false, false, GM_SHAKER, GM_TAMB, GM_RIM, GM_RIM, false,
        { AK_COMP, AK_COMP, AK_ARP_1_8, AK_ARP_1_16_1OC },
        { B("x..............."), B("x.......x......."), B("x.....x.....x..."), B("x..x..x...x...x.") },
        { 22, 18, 12, 8 }, { 40, 64, 84, 96 },
        {
            { B("x.........x....."), 0, B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("x.x.x.x.x.x.x.x."), 0, B("x.......x......."), 0 },
            { B("x.....x...x....."), B("....x.......x..."), B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("xxxxxxxxxxxxxxxx"), 0, B("x...x...x...x..."), B(".x.x.x.x.x.x.x.x") },
            { B("x.....x.x.x..x.."), B("....x.......x..."), 0, B("xxxxxxxxxxxxxx.x"), B("..............x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("..x...x...x...x."), B("x...x...x...x..."), B(".x.x.x.x.x.x.x..") },
            { B("x..x..x.x.x..x.."), B("....x..x....x..."), 0, B("xxxxxxxxxxxx.xx."), B("......x.......x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("x.x.x.x.x.x.x.x."), B("x...x...x...x..."), B(".x.x.x.x.x.x.x..") }
        },
        { FILL_PHRASE_SUBTLE, CUE_BALLAD, FILL_BALLAD_BUILD, FILL_CLIMAX },
        { B("x.........x....."), 0, B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("xxxxxxxxxxxxxxxx"), 0, B("x.......x......."), 0 },
        END_BALLAD,
        {
            BP("1---------------"),
            BP("1-----1-5-------"),
            BP("1-----3-5---1-A-"),
            BP("1---8-3-5-1-5-A-")
        }
    },
    // [3] ARENA ROCK
    {
        false, false, GM_RIDE, GM_CLAP, GM_SNARE, GM_SNARE, false,
        { AK_COMP, AK_COMP, AK_ARP_1_8, AK_ARP_1_16_1OC },
        { B("x.......x......."), B("x...x...x..x...."), B("x..x..x.x..x..x."), B("x.x.x.x.x.x.x.x.") },
        { 14, 10, 8, 5 }, { 0, 54, 78, 92 },
        {
            { B("x.......x......."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x.......x.x....."), B("....x.......x..."), 0, B("..x.x.x...x.x.x."), B("x.......x......."), 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x..x....x.x....."), B("....x.......x..."), 0, 0, B("..............x."), 0,0,0, B("x.x.x.x.x.x.x.x."), 0, B("x...x...x...x..."), 0 },
            { B("x..x..x.x.x..xx."), B("....x.......x..."), 0, 0, B("......x.......x."), 0,0,0, B("x.x.x.x.x.x.x.x."), B("....x.......x..."), B("x...x...x...x..."), 0 }
        },
        { FILL_PHRASE_SUBTLE, CUE_ROCK, FILL_ROCK_BUILD, FILL_CLIMAX },
        { B("x.......x.x....."), B("....x.......x..."), 0, 0, B("x.x.x.x.x.x.x.x."), 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
        END_ROCK,
        {
            BP("1---1---L---5---"),
            BP("1-1-1-1-L-L-5-A-"),
            BP("11111111555555AA"),
            BP("11811181558555AA")
        }
    },
    // [4] NU-DISCO
    {
        false, true, GM_TAMB, GM_COWBELL, GM_CLAP, GM_CLAP, false,
        { AK_COMP, AK_COMP, AK_COMP, AK_ARP_1_16_2OC },
        { B("..x...x...x...x."), B("x..x..x...x...x."), B("..xx..x...xx..x."), B("x.x.x.x.x.x.x.x.") },
        { 6, 5, 5, 4 }, { 0, 52, 76, 90 },
        {
            { B("x...x...x...x..."), 0, B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x...x...x...x..."), B("....x.......x..."), B("....x.......x..."), B("x...x...x...x..."), B("..x...x...x...x."), 0,0,0, B("..x...x...x...x."), 0, B("x...x...x...x..."), 0 },
            { B("x...x...x...x.x."), B("....x..x....x..."), B("....x.......x..."), B("x.x.x.x.x.x.x.x."), B("..x...x...x...x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), 0, B("x...x...x...x..."), B(".x.x.x.x.x.x.x.x") },
            { B("x..xx...x..xx.x."), B("....x..x....x..x"), B("....x.......x..."), B("xxxxxxxxxxxx.xxx"), B("..x...x...x...x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("x...x...x...x..."), B("x...x...x...x..."), B(".......x.......x") }
        },
        { FILL_PHRASE_SUBTLE, CUE_DISCO_POP, FILL_DISCO_BUILD, FILL_CLIMAX },
        { B("x...x...x...x..."), B("....x.......x..."), B("....x.......x..."), B("x...x...x...x..."), B("..x...x...x...x."), 0,0,0, B("..x...x...x...x."), 0, B("x...x...x...x..."), 0 },
        END_DISCO,
        {
            BP("1-8-1-8-1-8-1-A-"),
            BP("1.8.1.8.1.8.1.A."),
            BP("1O8O1O8O1O8O1OA."),
            BP("1O8O3O8O5O8O7OA.")
        }
    },
    // [5] FUNK 16
    {
        false, true, GM_TAMB, GM_COWBELL, GM_RIM, GM_CLAP, false,
        { AK_COMP, AK_COMP, AK_COMP, AK_COMP },
        { B("x.....x...x....."), B("x.....x..x....x."), B("x..x..x..x..x.x."), B("x.x..x..x.x..xx.") },
        { 6, 5, 4, 4 }, { 0, 48, 72, 88 },
        {
            { B("x..x......x....."), B("....x.......x..."), B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x..x......x....."), B("....x..x.x..x..x"), 0, B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, 0, 0, B("x...x.......x..."), B(".......x.x.....x") },
            { B("x..x..x...x....."), B("....x..x.x..x..x"), B("....x.......x..."), B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, B("..x...x...x...x."), 0, B("x...x.......x..."), B(".......x.x.....x") },
            { B("x..x..x...x..x.."), B("....x..x.x..x..x"), B("....x.......x..."), B("xxxxxxxxxxxx.xx."), B(".....x........x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("x..x..x...x....."), B("x...x.......x..."), B(".x.x.x.x.x.x.x.x") }
        },
        { FILL_PHRASE_SUBTLE, CUE_FUNK, FILL_DISCO_BUILD, FILL_CLIMAX },
        { B("x..x......x....."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
        END_DISCO,
        {
            BP("1..O..1...5...A."),
            BP("1-.O..1-5.7..1A."),
            BP("1-.O..1-5.7.1OA."),
            BP("1-O.3.1O5-7.1OAO")
        }
    },
    // [6] BOSSA NOVA
    {
        false, false, GM_SHAKER, GM_HICONGA, GM_RIM, GM_RIM, false,
        { AK_COMP, AK_COMP, AK_COMP, AK_COMP },
        { B("x..x..x...x.x..."), B("x..x..x..x..x..."), B("x..x..x.x..x..x."), B("x..x..x.x..x.x.x") },
        { 10, 8, 8, 6 }, { 40, 58, 74, 84 },
        {
            { B("x.....x.x.....x."), 0, B("x..x..x...x.x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("x.x.x.x.x.x.x.x."), 0, B("x..x....x...x..."), 0 },
            { B("x.....x.x.....x."), 0, B("x..x..x...x.x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("xxxxxxxxxxxxxxxx"), 0, B("x..x....x...x..."), B(".x.x.x.x.x.x.x.x") },
            { B("x.....x.x.....x."), 0, B("x..x..x...x.x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("xxxxxxxxxxxxxxxx"), B("..x..x....x..x.."), B("x..x....x...x..."), B(".x.x.x.x.x.x.x.x") },
            { B("x.....x.x.....x."), B("........x.....x."), B("x..x..x...x.x..."), B("xxxxxxxxxxxxxxxx"), 0, 0,0,0, B("xxxxxxxxxxxxxxxx"), B("..x..xx...x..xx."), B("x..x....x...x..."), B(".x.x.x.x.x.x.x.x") }
        },
        { FILL_PHRASE_SUBTLE, CUE_BOSSA, FILL_BOSSA_BUILD, FILL_CLIMAX },
        { B("x.....x.x.....x."), 0, B("x..x..x...x.x..."), 0, 0, 0,0,0, B("xxxxxxxxxxxxxxxx"), 0, B("x..x....x......."), 0 },
        END_BOSSA,
        {
            BP("1-----L-1-----L-"),
            BP("1-----L-1-----A-"),
            BP("1---1-L-1---1-A-"),
            BP("1--11-L-1--11-A-")
        }
    },
    // [7] REGGAE (A/B: One-Drop; C/D: Steppers)
    {
        false, true, GM_SHAKER, GM_TIMBALE, GM_RIM, GM_RIM, false,
        { AK_COMP, AK_COMP, AK_COMP, AK_COMP },
        { B("..x...x...x...x."), B("..x...x...x...x."), B("..x...x...x...x."), B("..xx..x...xx..x.") },
        { 4, 4, 4, 4 }, { 0, 52, 72, 86 },
        {
            { B("........x......."), 0, B("........x......."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("........x......."), 0 },
            { B("........x......."), B("........x......."), B("....x.......x..."), B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, B("..x...x...x...x."), 0, B("........x......."), 0 },
            { B("x...x...x...x..."), B("........x......."), B("....x.......x..."), B("x.x.x.x.x.x.x.x."), B("......x.......x."), 0,0,0, B("x.x.x.x.x.x.x.x."), B("..............x."), B("x.......x......."), 0 },
            { B("x...x...x...x..."), B("........x......."), B("....x...x...x..."), B("x.x.x.x.x.x.x..."), B("..x...x...x...x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("......x.......x."), B("x.......x......."), B(".x.x.x.x.x.x.x.x") }
        },
        { FILL_PHRASE_SUBTLE, CUE_REGGAE, FILL_REGGAE, FILL_CLIMAX },
        { B("........x......."), 0, B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("..x...x...x...x."), 0, B("........x......."), 0 },
        END_STD,
        {
            BP("..1---..5---1---"),
            BP("..1---L.1---5-A."),
            BP("1-.3..5.1-5.1.A."),
            BP("1-3.5.1.8-5.3.A.")
        }
    },
    // [8] COUNTRY (A: Boom-Chick; B/C/D: Train Beat)
    {
        false, false, GM_SHAKER, GM_TAMB, GM_RIM, GM_RIM, false,
        { AK_COMP, AK_COMP, AK_ARP_1_8, AK_ARP_1_8 },
        { B("x...x...x...x..."), B("x..xx..xx..xx..x"), B("x...x...x...x..."), B("x...x...x...x...") },
        { 10, 6, 8, 8 }, { 0, 44, 68, 82 },
        {
            { B("x.......x......."), 0, B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x.......x......."), B("xxxxxxxxxxxxxxxx"), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), B("xxx.xxx.xxx.xxx.") },
            { B("x.......x......."), B("xxxxxxxxxxxxxxxx"), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("x.x.x.x.x.x.x.x."), 0, B("x...x..xx...x..x"), B("xxx.xx.xxxx.xx.x") },
            { B("x...x...x...x..."), B("xxxxxxxxxxxxxxxx"), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("xxxxxxxxxxxxxxxx"), B("..x...x...x...x."), B("x..xx..xx..xx..x"), B("xxx.xxx.xxx.xxx.") }
        },
        { FILL_PHRASE_SUBTLE, CUE_COUNTRY, FILL_COUNTRY, FILL_CLIMAX },
        { B("x.......x......."), B("x.x.x.x.x.x.x.x."), B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), B("x.x..x.xx.x..x.x") },
        END_STD,
        {
            BP("1-------L-------"),
            BP("1---..1-L---..5-"),
            BP("1---1-3-5---5-A-"),
            BP("1-3-5-3-L-1-5-A-")
        }
    },
    // [9] JAZZ SWING (8T Triplet: 12 steps/bar, bits 0..11)
    {
        true, false, GM_RIDE, GM_RIDEBELL, GM_RIM, GM_RIM, true,
        { AK_COMP, AK_COMP, AK_COMP, AK_COMP },
        { B("x.....x....."), B("x....xx....x"), B("x..x..x..x.."), B("x.xx.xx.xx.x") },
        { 10, 7, 7, 6 }, { 0, 48, 72, 86 },
        {
            { B("x..........."), 0, 0, B("...x.....x.."), 0, 0,0,0, B("x..x.xx..x.x"), 0, B("...x.....x.."), 0 },
            { B("x.......x..."), 0, B("..x.......x."), B("...x.....x.."), 0, 0,0,0, B("x..x.xx..x.x"), 0, B("...x.....x.."), B("..x.......x.") },
            { B("x.....x.x..."), B("........x..x"), B("..x..x....x."), B("...x.....x.."), 0, 0,0,0, B("x..x.xx..x.x"), B("...x.....x.."), B("...x.....x.."), B("..x..x.....x") },
            { B("x..x..x..x.."), B("..x..x..x..x"), 0, B("...x.....x.."), 0, 0,0,0, B("x.xx.xx.xx.x"), B("x..x..x..x.."), B("...x.....x.."), B("..x..x..x..x") }
        },
        { FILL_TRIPLET_SUBTLE, CUE_TRIPLET, FILL_TRIPLET, FILL_TRIPLET },
        { B("x..........."), 0, 0, B("...x.....x.."), 0, 0,0,0, B("x..x.xx..x.x"), 0, B("...x.....x.."), 0 },
        END_TRIPLET,
        {
            BP("1--3--5--A--...."),
            BP("1--3--5-L7-A...."),
            BP("1-53--5-L7-A...."),
            BP("1-35-36-L7-A....")
        }
    },
    // [10] BLUES SHUFFLE (8T Triplet: 12 steps/bar, bits 0..11)
    {
        true, false, GM_RIDE, GM_TAMB, GM_RIM, GM_SNARE, false,
        { AK_COMP, AK_COMP, AK_COMP, AK_COMP },
        { B("x..x..x..x.."), B("x.xx.xx.xx.x"), B("x.xx.xx.xx.x"), B("x.xx.xx.xx.x") },
        { 10, 7, 6, 6 }, { 0, 52, 76, 88 },
        {
            { B("x.....x....."), 0, B("...x.....x.."), B("x.xx.xx.xx.x"), 0, 0,0,0, 0, 0, B("x..x..x..x.."), B(".x..x..x..x.") },
            { B("x.....x....x"), 0, B("...x.....x.."), B("x.xx.xx.xx.x"), 0, 0,0,0, B("x..x..x..x.."), 0, B("x..x..x..x.."), B(".x..x..x..x.") },
            { B("x.....x....x"), B("...x.....x.."), 0, 0, 0, 0,0,0, B("x.xx.xx.xx.x"), B("...x.....x.."), B("x..x..x..x.."), 0 },
            { B("x..x..x....x"), B("...x..x..x.x"), 0, 0, 0, 0,0,0, B("x.xx.xx.xx.x"), B("..x..x..x..x"), B("x..x..x..x.."), B("......x....x") }
        },
        { FILL_TRIPLET_SUBTLE, CUE_TRIPLET, FILL_TRIPLET, FILL_TRIPLET },
        { B("x.....x....."), 0, B("...x.....x.."), B("x.xx.xx.xx.x"), 0, 0,0,0, 0, 0, B("x..x..x..x.."), 0 },
        END_TRIPLET,
        {
            BP("1--3--5--7--...."),
            BP("1-35-67-65-A...."),
            BP("1-35-67-653A...."),
            BP("1.35.67.65.A....")
        }
    },
    // [11] SYNTHWAVE 84
    {
        false, false, GM_TAMB, GM_CLAP, GM_CLAP, GM_CLAP, false,
        { AK_COMP, AK_ARP_1_8, AK_ARP_1_16_1OC, AK_ARP_1_16_2OC },
        { B("x.......x......."), B("x..x..x...x...x."), B("x.x.x.x.x.x.x.x."), B("x.x.x.x.x.x.x.x.") },
        { 18, 10, 6, 5 }, { 56, 76, 90, 102 },
        {
            { B("x...x...x...x..."), B("....x.......x..."), 0, B("..x...x...x...x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x...x...x...x..."), B("....x.......x..."), B("....x.......x..."), B("x.x.x.x.x.x.x.x."), B("..x...x...x...x."), 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x...x...x...x..."), B("....x.......x..."), B("....x.......x..."), B("xxxxxxxxxxxx.xxx"), B("..x...x...x...x."), 0,0,0, B("..x...x...x...x."), 0, B("x...x...x...x..."), 0 },
            { B("x..xx...x..xx..."), B("....x.......x..."), B("....x.......x..."), B("xxxxxxxxxxxx.xxx"), B("..x...x...x...x."), 0,0,0, B("x.x.x.x.x.x.x.x."), 0, B("x...x...x...x..."), 0 }
        },
        { FILL_PHRASE_SUBTLE, CUE_POP_8B, FILL_ROCK_BUILD, FILL_CLIMAX },
        { B("x...x...x...x..."), 0, B("....x.......x..."), B("..x...x...x...x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
        END_DISCO,
        {
            BP("1---1---1---1---"),
            BP("1.1.1.1.1.1.1.A."),
            BP("11811181118111A1"),
            BP("1O8O1O8O1O8O1OA8")
        }
    },
    // [12] TECHNO 909
    {
        false, false, GM_RIDE, GM_CLAP, GM_CLAP, GM_CLAP, false,
        { AK_COMP, AK_COMP, AK_ARP_1_16_1OC, AK_ARP_1_16_2OC },
        { B("..x...x...x...x."), B("x..x..x..x..x..."), B("x.x.x.x.x.x.x.x."), B("x.x.x.x.x.x.x.x.") },
        { 5, 5, 4, 4 }, { 0, 62, 82, 98 },
        {
            { B("x...x...x...x..."), 0, B("....x.......x..."), B("..x...x...x...x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x...x...x...x..."), 0, B("....x.......x..."), B("x.x.x.x.x.x.x.x."), B("..x...x...x...x."), 0,0,0, 0, 0, B("x.x.x.x.x.x.x.x."), 0 },
            { B("x...x...x...x..."), B("....x.......x..."), B("....x.......x..."), B("xxxxxxxxxxxx.xxx"), B("..x...x...x...x."), 0,0,0, B("..x...x...x...x."), 0, B("x.x.x.x.x.x.x.x."), 0 },
            { B("x...x...x...x..x"), B("....x.......x..."), B("....x..x....x..."), B("xxxxxxxxxxxx.xxx"), B("..x...x...x...x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), 0, B("x.x.x.x.x.x.x.x."), 0 }
        },
        { FILL_PHRASE_SUBTLE, CUE_TECHNO, FILL_TECHNO_ROLL, FILL_TECHNO_ROLL },
        { B("x...x...x...x..."), 0, B("....x.......x..."), 0, B("..x...x...x...x."), 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
        END_DISCO,
        {
            BP("..S...S...S...S."),
            BP(".18..18..18..1A."),
            BP("1.8.1.8.1.8.1.A."),
            BP("18O118O118O118AO")
        }
    },
    // [13] DRUM & BASS (Two-Step / Amen Breakbeat)
    {
        false, false, GM_RIDE, GM_SHAKER, GM_RIM, GM_SNARE, false,
        { AK_COMP, AK_COMP, AK_ARP_1_8, AK_ARP_1_16_2OC },
        { B("x..............."), B("x..x......x....."), B("x..x..x...x....."), B("x..x..x...x...x.") },
        { 36, 10, 6, 5 }, { 56, 76, 92, 104 },
        {
            { B("x.........x....."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, B("x.x.x.x.x.x.x.x."), B("x...x.....x.x..."), 0 },
            { B("x.........x....."), B("....x..x.x..x..x"), 0, B("x.x.x.x.x.x.x.x."), B("..............x."), 0,0,0, 0, B("xxxxxxxxxxxxxxxx"), B("x...x.......x..."), B(".......x.x.....x") },
            { B("x.........x....."), B("....x..x.x..x..x"), 0, B("xxxxxxxxxxxx.xx."), B("..............x."), 0,0,0, B("x.x.x.x.x.x.x.x."), B("xxxxxxxxxxxxxxxx"), B("x...x.......x..."), B(".......x.x.....x") },
            { B("x..x......x...x."), B("....x..x.x..x..x"), 0, B("xxxxxxxxxxxx.xx."), B("......x.......x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("xxxxxxxxxxxxxxxx"), B("x..xx.......x..."), B(".......x.x.....x") }
        },
        { FILL_PHRASE_SUBTLE, CUE_DNB, FILL_DNB, FILL_DNB },
        { B("x.........x....."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, B("xxxxxxxxxxxxxxxx"), B("x...x.......x..."), 0 },
        END_STD,
        {
            BP("1---------------"),
            BP("1---------8-----"),
            BP("1-----5---8---A-"),
            BP("1--8..5---8.7.A.")
        }
    },
    // [14] PIANO BALLAD (華語／粵語／西洋抒情鋼琴慢歌)
    {
        false, false, GM_SHAKER, GM_TAMB, GM_RIM, GM_RIM, false,
        { AK_COMP, AK_ARP_1_8, AK_ARP_1_8, AK_ARP_1_16_1OC },
        { B("x..............."), B("x.......x......."), B("x.....x.x.....x."), B("x...x...x...x...") },
        { 40, 20, 14, 10 }, { 46, 68, 90, 104 },
        {
            { B("x..............."), 0, B("....x.......x..."), 0, 0, 0,0,0, B("x.x.x.x.x.x.x.x."), 0, B("x.......x......."), B("..x...x...x...x.") },
            { B("x.....x.x......."), 0, B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("xxxxxxxxxxxxxxxx"), 0, B("x...x...x...x..."), B(".x.x.x.x.x.x.x.x") },
            { B("x.....x.x.....x."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("....x.......x..."), B("x...x...x...x..."), B(".x.x.x.x.x.x.x..") },
            { B("x.....x.x..x..x."), B("....x..x....x..."), 0, B("xxxxxxxxxxxx.xx."), B("..............x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("..x...x...x...x."), B("x...x...x...x..."), B(".x.x.x.x.x.x.x..") }
        },
        { FILL_PHRASE_SUBTLE, CUE_BALLAD, FILL_BALLAD_BUILD, FILL_CLIMAX },
        { B("x..............."), 0, B("....x.......x..."), 0, 0, 0,0,0, B("x.x.x.x.x.x.x.x."), 0, B("x.......x......."), 0 },
        END_BALLAD,
        {
            BP("1---------------"),
            BP("1-------5-------"),
            BP("1-----1-5---1-A-"),
            BP("1---8-3-5---5-A-")
        }
    },
    // [15] ACOUSTIC POP (木吉他民謠 / 不插電 Cajon 律動)
    {
        false, false, GM_SHAKER, GM_TAMB, GM_RIM, GM_RIM, false,
        { AK_COMP, AK_COMP, AK_COMP, AK_ARP_1_8 },
        { B("x.....x...x....."), B("x...x.x...x.x.x."), B("x..xx.x..xx.x.x."), B("x.xxx.x.xxx.x.x.") },
        { 14, 10, 8, 6 }, { 0, 46, 70, 84 },
        {
            { B("x.........x....."), 0, B("....x.......x..."), 0, 0, 0,0,0, B("x.x.x.x.x.x.x.x."), 0, B("x...x...x...x..."), 0 },
            { B("x.....x...x....."), 0, B("....x..x....x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("xxxxxxxxxxxxxxxx"), 0, B("x...x...x...x..."), B(".......x........") },
            { B("x.....x.x.x....."), B("....x.......x..."), B("....x.......x..."), B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("..x...x...x...x."), B("x...x...x...x..."), B(".x.x.x.x.x.x.x..") },
            { B("x..x..x.x.x..x.."), B("....x..x....x..."), B("....x.......x..."), B("xxxxxxxxxxxx.xx."), B("..............x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("x.x.x.x.x.x.x.x."), B("x...x...x...x..."), B(".x.x.x.x.x.x.x..") }
        },
        { FILL_PHRASE_SUBTLE, CUE_POP_8B, FILL_BUILD, FILL_CLIMAX },
        { B("x.........x....."), 0, B("....x.......x..."), 0, 0, 0,0,0, B("xxxxxxxxxxxxxxxx"), 0, B("x...x...x...x..."), 0 },
        END_BALLAD,
        {
            BP("1-------L-------"),
            BP("1---..1-5---..5-"),
            BP("1-----1-5---1-A-"),
            BP("1---3-5-1---5-A-")
        }
    },
    // [16] NEO-SOUL / LO-FI (現代 R&B / 16 分搖擺 Pocket)
    {
        false, true, GM_SHAKER, GM_TAMB, GM_RIM, GM_CLAP, false,
        { AK_COMP, AK_COMP, AK_COMP, AK_COMP },
        { B("x.........x....."), B("x.......x..x...."), B("x..x....x..x..x."), B("x..x..x.x..x..x.") },
        { 18, 12, 8, 6 }, { 44, 62, 78, 90 },
        {
            { B("x.........x....."), 0, B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("..x...x...x...x."), 0, B("x...x.......x..."), B("..x...x...x...x.") },
            { B("x......x..x....."), B("....x.......x..."), B("....x.......x..."), B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), 0, B("x...x.......x..."), B(".x.x.x.x.x.x.x..") },
            { B("x..x...x..x....."), B("....x..x....x..x"), B("....x.......x..."), B("x.x.x.x.x.x.x..."), B("......x.......x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("..x...x...x...x."), B("x...x.......x..."), B(".......x.......x") },
            { B("x..x...x..x..x.."), B("....x..x.x..x..x"), B("....x.......x..."), B("xxxxxxxxxxxx.xx."), B("......x.......x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("x.x.x.x.x.x.x.x."), B("x...x.......x..."), B(".......x.x.....x") }
        },
        { FILL_PHRASE_SUBTLE, CUE_FUNK, FILL_BALLAD_BUILD, FILL_CLIMAX },
        { B("x.........x....."), 0, B("....x.......x..."), B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("..x...x...x...x."), 0, B("x...x.......x..."), 0 },
        END_BALLAD,
        {
            BP("1---------5-1---"),
            BP("1---..7-1---5-A."),
            BP("1-..8.7-5---1.A."),
            BP("1-.3.57-1.8.5.A.")
        }
    },
    // [17] SLOW ROCK 6/8 (8T 三連音經典 6/8 慢搖滾抒情: 12 steps/bar, bits 0..11)
    {
        true, false, GM_RIDE, GM_TAMB, GM_RIM, GM_SNARE, false,
        { AK_ARP_1_16_1OC, AK_ARP_1_16_1OC, AK_COMP, AK_ARP_1_16_2OC },
        { B("x.....x....."), B("x..x..x..x.."), B("x.xx.xx.xx.x"), B("x.xx.xx.xx.x") },
        { 18, 12, 8, 7 }, { 50, 72, 90, 104 },
        {
            { B("x.....x....."), 0, B("...x.....x.."), B("xxxxxxxxxxxx"), 0, 0,0,0, 0, 0, B("x..x..x..x.."), B(".xx.xx.xx.xx") },
            { B("x....xx....x"), B("...x.....x.."), 0, B("xxxxxxxxxxx."), B("...........x"), 0,0,0, 0, 0, B("x..x..x..x.."), B(".xx.xx.xx.x.") },
            { B("x..x.xx....x"), B("...x.....x.."), 0, 0, B("...........x"), 0,0,0, B("xxxxxxxxxxxx"), B("...x.....x.."), B("x..x..x..x.."), B(".xx.xx.xx.xx") },
            { B("x..x.xx..x.x"), B("...x..x..x.x"), 0, 0, B(".....x.....x"), 0,0,0, B("xxxxxxxxxxxx"), B("x..x..x..x.."), B("x..x..x..x.."), B("......x....x") }
        },
        { FILL_TRIPLET_SUBTLE, CUE_TRIPLET, FILL_TRIPLET, FILL_TRIPLET },
        { B("x.....x....."), 0, B("...x.....x.."), B("x.xx.xx.xx.x"), 0, 0,0,0, 0, 0, B("x..x..x..x.."), 0 },
        END_TRIPLET,
        {
            BP("1-----5-----...."),
            BP("1--1--5--A--...."),
            BP("1-51--5-75-A...."),
            BP("1-35-85-35-A....")
        }
    },
    // [18] J-POP DRIVE (日系／動漫疾走流行 130-175 BPM)
    {
        false, false, GM_TAMB, GM_RIDE, GM_CLAP, GM_CLAP, false,
        { AK_COMP, AK_COMP, AK_ARP_1_8, AK_ARP_1_16_1OC },
        { B("x.....x.....x..."), B("x...x...x...x..."), B("x..x..x.x..x..x."), B("x.x.x.x.x.x.x.x.") },
        { 10, 8, 6, 5 }, { 0, 56, 82, 96 },
        {
            { B("x.....x.x......."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x...x...x...x..."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, B("..x...x...x...x."), 0, B("x...x...x...x..."), 0 },
            { B("x.....x.x..x...."), B("....x.......x..."), B("....x.......x..."), 0, B("..............x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("x.x.x.x.x.x.x.x."), B("x...x...x...x..."), B(".x.x.x.x.x.x.x.x") },
            { B("x..x..x.x..x..x."), B("....x..x....x..."), B("....x.......x..."), 0, B("......x.......x."), 0,0,0, B("xxxxxxxxxxxxxxxx"), B("x.x.x.x.x.x.x.x."), B("x...x...x...x..."), B(".x.x.x.x.x.x.x.x") }
        },
        { FILL_PHRASE_SUBTLE, CUE_POP_8B, FILL_ROCK_BUILD, FILL_CLIMAX },
        { B("x...x...x...x..."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, B("..x...x...x...x."), 0, B("x...x...x...x..."), 0 },
        END_ROCK,
        {
            BP("1-1-1-1-5-5-5-5-"),
            BP("1-8-1-8-5-8-1-A-"),
            BP("18181818585818A8"),
            BP("18385818587818A8")
        }
    },
    // [19] POP ROCK (現代樂團流行搖滾 / Clean Gtr + Band Groove)
    {
        false, false, GM_RIDE, GM_TAMB, GM_RIM, GM_SNARE, false,
        { AK_COMP, AK_COMP, AK_COMP, AK_ARP_1_8 },
        { B("x.......x......."), B("x...x...x..x...."), B("x..x..x.x..x..x."), B("x.x.x.x.x.x.x.x.") },
        { 14, 10, 8, 6 }, { 0, 50, 74, 88 },
        {
            { B("x.....x.x......."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x.....x.x.....x."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x..."), B("..............x."), 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
            { B("x..x..x.x..x...."), B("....x.......x..."), 0, 0, B("..............x."), 0,0,0, B("x.x.x.x.x.x.x.x."), B("....x.......x..."), B("x...x...x...x..."), 0 },
            { B("x..x..x.x..x..x."), B("....x..x....x..."), 0, 0, B("......x.......x."), 0,0,0, B("x.x.x.x.x.x.x.x."), B("x.x.x.x.x.x.x.x."), B("x...x...x...x..."), B(".......x........") }
        },
        { FILL_PHRASE_SUBTLE, CUE_ROCK, FILL_ROCK_BUILD, FILL_CLIMAX },
        { B("x.....x.x......."), B("....x.......x..."), 0, B("x.x.x.x.x.x.x.x."), 0, 0,0,0, 0, 0, B("x...x...x...x..."), 0 },
        END_ROCK,
        {
            BP("1---1---5---5---"),
            BP("1-1-1-1-5-5-1-A-"),
            BP("1-1-8-1-5-5-1-A-"),
            BP("118-115-558-11A-")
        }
    }
};

} // namespace stylegen

// ============================================================================
// 【模組 6B】24 PPQN 高精度排程器、Yamaha Genos2 8 態段落狀態機與即時鍵盤路由
// ============================================================================
namespace engine {

SemaphoreHandle_t g_engineMutex = nullptr;
TaskHandle_t g_engineTaskHandle = nullptr;

inline void lock() {
    if (g_engineMutex) xSemaphoreTake(g_engineMutex, portMAX_DELAY);
}

inline void unlock() {
    if (g_engineMutex) xSemaphoreGive(g_engineMutex);
}

struct ActiveTrackNotes {
    uint8_t notes[4] = {0};
    uint8_t count = 0;
    uint16_t ticksLeft = 0;
};

struct PolyVoice {
    bool active = false;
    uint8_t pitch = 0;
    uint16_t ticksLeft = 0;
};

template <size_t N>
struct PolyGatePool {
    PolyVoice v[N];
};

struct ArrangerState {
    bool playing = false;
    uint16_t bpm = 120;
    int8_t transpose = 0; // -12..+12 (由 ; 升調 / . 降調控制)

    arr::AccompStyle style = arr::STYLE_CITY_POP; // 開機預設 CITY POP
    arr::KeysMode keysMode = arr::KEYS_AUTO;      // 開機預設 AUTO 隨曲風與段落演化
    arr::ArpShape arpShape = arr::ARP_UPDN;
    arr::KeyRouteMode routeMode = arr::ROUTE_FULL_BAND;
    arr::InputSourceMode inputSrc = arr::IN_BLE_MIDI;

    uint8_t soloPatchIdx = 1; // 預設 Rhodes EP
    uint8_t splitNote = 60;   // C4
    bool kbdFollowTranspose = false;

    bool muteDrum = false;
    bool muteBass = false;
    bool muteKeys = false;
    bool mutePad  = false;

    bool useSongTracks = false; // 原曲 Bass+Chord 回放（搭配內建曲風鼓組與 Pad）
    bool guideMelodyOn = true;  // Ch 4 導唱旋律軌開關
    arr::LoopMode loopMode = arr::LOOP_OFF;
    uint16_t loopStartQ = 0;
    uint16_t loopEndQ = 16;
    uint16_t songEvtCursor = 0;
    uint16_t expectedSongPos = 0xFFFFu;

    // Yamaha Genos2 段落狀態機與動態編曲狀態
    bool autoSection = true;
    bool autoStyle = true;           // 載入 MIDI 時自動套用偵測曲風 (3:SET 可開關)
    arr::SectionState curSection = arr::SEC_MAIN_A;
    arr::SectionState manualMainSection = arr::SEC_MAIN_A;
    arr::SectionState pendingSection = arr::SEC_NONE;
    arr::SectionState returnMainSection = arr::SEC_MAIN_A;
    uint8_t specialBarIdx = 0;       // Intro (0..3) / Ending (0..2) 小節計數
    uint8_t specialBeatInBar = 0;    // Intro / Ending 獨立拍數計數 (0..3)，不覆寫歌曲 curQuarter
    bool fillActive = false;         // 當前小節是否處於過門模式
    bool fullBarFill = false;        // 是否為整小節過門 (如 Intro -> 主歌進唱提示)
    bool crashNextBeat1 = false;     // 下一小節第 1 拍是否敲 Crash
    uint8_t fillTier = 1;            // 0:Phrase(1拍), 1:VocalCue, 2:Build, 3:Climax
    uint8_t curRole = arr::ROLE_VERSE_A;
    uint16_t savedBpmBeforeEnding = 120;
    uint8_t lastPadAnchor = 66;      // Pad 聲部導音平均音高錨點 (55..79)
    uint8_t lastExprVal = 127;       // 伴奏四軌目前 CC 11 Expression 值

    // 拍點時序
    uint64_t nextTickUs = 0;
    uint16_t curQuarter = 0;    // 0..song.totalQuarters-1
    uint8_t tickInBeat = 0;     // 0..23
    uint32_t totalSteps = 0;
    uint32_t arpStepCounter = 0; // 僅於實際觸發琶音時遞增，避免三連音 1/8 與 1/4 重複音符

    // 活動中音符追蹤
    ActiveTrackNotes actKeys;
    ActiveTrackNotes actBass;
    ActiveTrackNotes actPad;
    PolyGatePool<4> polyBass;
    PolyGatePool<8> polyChord;
    PolyGatePool<4> polyGuide;

    // SPLIT 模式左手即時和弦覆寫
    bool splitChordValid = false;
    arr::QuarterCell splitChord;
    bool heldLeftNotes[128] = {false};
    uint8_t leftCount = 0;

    // SMK-37 Pro 右手／全域已按音符追蹤
    uint8_t heldMfNote[128] = {0};
    uint8_t heldSamNote[128] = {0};

    // UI 閃爍與操作提示
    uint32_t flashDrumMs = 0;
    uint32_t flashBassMs = 0;
    uint32_t flashKeysMs = 0;
    uint32_t flashPadMs  = 0;
    uint32_t flashGuideMs = 0;

    char lastKeyDisp[12] = "--";
    uint8_t lastFaderIdx = 0;
    uint8_t lastFaderVal = 0;
    uint32_t lastFaderMs = 0;
    char padEventMsg[32] = "";
    uint32_t padEventUntilMs = 0;
};

ArrangerState g_arr;
arr::SongData g_song;

template <size_t N>
void releasePolyPool(uint8_t ch, PolyGatePool<N>& pool) {
    for (size_t i = 0; i < N; i++) {
        if (pool.v[i].active) {
            midiout::noteOff(ch, pool.v[i].pitch);
            pool.v[i].active = false;
            pool.v[i].ticksLeft = 0;
        }
    }
}

template <size_t N>
void tickPolyPool(uint8_t ch, PolyGatePool<N>& pool) {
    for (size_t i = 0; i < N; i++) {
        if (pool.v[i].active && pool.v[i].ticksLeft > 0) {
            pool.v[i].ticksLeft--;
            if (pool.v[i].ticksLeft == 0) {
                midiout::noteOff(ch, pool.v[i].pitch);
                pool.v[i].active = false;
            }
        }
    }
}

template <size_t N>
void triggerPolyVoice(uint8_t ch, PolyGatePool<N>& pool, uint8_t pitch, uint8_t vel, uint16_t durTicks) {
    if (durTicks == 0) durTicks = 1;
    size_t slot = N;
    size_t minIdx = 0;
    uint16_t minTicks = 0xFFFFu;
    for (size_t i = 0; i < N; i++) {
        if (pool.v[i].active && pool.v[i].pitch == pitch) {
            midiout::noteOff(ch, pitch);
            slot = i;
            break;
        }
        if (!pool.v[i].active && slot == N) slot = i;
        if (pool.v[i].ticksLeft < minTicks) {
            minTicks = pool.v[i].ticksLeft;
            minIdx = i;
        }
    }
    if (slot == N) {
        slot = minIdx;
        if (pool.v[slot].active) midiout::noteOff(ch, pool.v[slot].pitch);
    }
    midiout::noteOn(ch, pitch, vel);
    pool.v[slot] = { true, pitch, durTicks };
}

void releaseTrack(uint8_t ch, ActiveTrackNotes& trk) {
    for (uint8_t i = 0; i < trk.count; i++) {
        midiout::noteOff(ch, trk.notes[i]);
    }
    trk.count = 0;
    trk.ticksLeft = 0;
}

void releaseAllArrangerTracks() {
    releaseTrack(arr::CH_KEYS, g_arr.actKeys);
    releaseTrack(arr::CH_BASS, g_arr.actBass);
    releaseTrack(arr::CH_PAD,  g_arr.actPad);
    releasePolyPool(arr::CH_BASS, g_arr.polyBass);
    releasePolyPool(arr::CH_KEYS, g_arr.polyChord);
    releasePolyPool(arr::CH_SOLO, g_arr.polyGuide);
}

bool hasHeldSamSoloNotes() {
    for (int p = 0; p < 128; p++) {
        if (g_arr.heldSamNote[p] > 0) return true;
    }
    return false;
}

void silenceGuideMelody() {
    g_arr.guideMelodyOn = false;
    releasePolyPool(arr::CH_SOLO, g_arr.polyGuide);
    if (!hasHeldSamSoloNotes()) {
        midiout::allNotesOff(arr::CH_SOLO);
    }
}

// 依目前 T 鍵路由模式設定伴奏軌：FULL BAND 全開；各 Solo 模式保留 Drum+Bass+Pad，自動靜音 Melody 與 Keys
void applyRouteModeBackingMix() {
    bool hasMel = (!g_song.isChordify) && (g_song.trkEvtCount[arr::SONG_TRK_MELODY] > 0);
    if (g_arr.routeMode == arr::ROUTE_FULL_BAND) {
        g_arr.muteDrum = false;
        g_arr.muteBass = false;
        g_arr.muteKeys = false;
        g_arr.mutePad  = false;
        g_arr.guideMelodyOn = hasMel;
        if (!hasMel) silenceGuideMelody();
    } else {
        g_arr.muteDrum = false;
        g_arr.muteBass = false;
        g_arr.mutePad  = false;
        g_arr.muteKeys = true;
        releaseTrack(arr::CH_KEYS, g_arr.actKeys);
        releasePolyPool(arr::CH_KEYS, g_arr.polyChord);
        midiout::allNotesOff(arr::CH_KEYS);
        silenceGuideMelody();
    }
}

void triggerTrackNotes(uint8_t ch, ActiveTrackNotes& trk, const uint8_t* notes, uint8_t cnt,
                       uint8_t vel, uint16_t gateTicks) {
    releaseTrack(ch, trk);
    if (cnt == 0) return;
    if (cnt > 4) cnt = 4;
    for (uint8_t i = 0; i < cnt; i++) {
        midiout::noteOn(ch, notes[i], vel);
        trk.notes[i] = notes[i];
    }
    trk.count = cnt;
    trk.ticksLeft = gateTicks;
}

void tickTrackGates() {
    auto dec = [](uint8_t ch, ActiveTrackNotes& trk) {
        if (trk.count > 0 && trk.ticksLeft > 0) {
            trk.ticksLeft--;
            if (trk.ticksLeft == 0) releaseTrack(ch, trk);
        }
    };
    dec(arr::CH_KEYS, g_arr.actKeys);
    dec(arr::CH_BASS, g_arr.actBass);
    dec(arr::CH_PAD,  g_arr.actPad);
    tickPolyPool(arr::CH_BASS, g_arr.polyBass);
    tickPolyPool(arr::CH_KEYS, g_arr.polyChord);
    tickPolyPool(arr::CH_SOLO, g_arr.polyGuide);
}

inline uint8_t sectionToMainIdx(arr::SectionState s) {
    if (s >= arr::SEC_MAIN_A && s <= arr::SEC_MAIN_D) {
        return static_cast<uint8_t>(s - arr::SEC_MAIN_A);
    }
    if (g_arr.manualMainSection >= arr::SEC_MAIN_A && g_arr.manualMainSection <= arr::SEC_MAIN_D) {
        return static_cast<uint8_t>(g_arr.manualMainSection - arr::SEC_MAIN_A);
    }
    return 0u;
}

inline arr::SectionState mainIdxToSection(uint8_t idx) {
    return static_cast<arr::SectionState>(arr::SEC_MAIN_A + (idx & 3u));
}

// 取得當前歌曲主調（用於 Intro / Ending 終止式生成）
void getHomeTonic(uint8_t& outRootPc, bool& outMinor) {
    const arr::QuarterCell* ref = nullptr;
    if (g_arr.routeMode == arr::ROUTE_SPLIT && g_arr.splitChordValid) {
        ref = &g_arr.splitChord;
    } else if (g_song.totalQuarters > 0 && g_song.qCells[0].count > 0) {
        ref = &g_song.qCells[0];
    } else if (g_song.totalQuarters > 0) {
        ref = &g_song.qCells[g_arr.curQuarter % g_song.totalQuarters];
    }
    if (ref && ref->count > 0) {
        outRootPc = ref->rootPc % 12u;
        outMinor = (ref->qual == arr::QUAL_MIN || ref->qual == arr::QUAL_MIN7 || ref->qual == arr::QUAL_DIM);
    } else {
        outRootPc = 0;
        outMinor = false;
    }
}

arr::QuarterCell buildDegreeCell(uint8_t tonicPc, int8_t semiOffset, uint8_t qual, uint8_t vel, uint8_t energy) {
    arr::QuarterCell qc{};
    uint8_t r = static_cast<uint8_t>((static_cast<int>(tonicPc) + semiOffset + 12) % 12);
    static const uint8_t IV[7][4] = {
        {0, 4, 7, 12}, {0, 3, 7, 12}, {0, 4, 7, 10},
        {0, 4, 7, 11}, {0, 3, 7, 10}, {0, 3, 6, 12}, {0, 5, 7, 12}
    };
    uint8_t base = static_cast<uint8_t>(60u + r);
    qc.count = 4;
    for (int k = 0; k < 4; k++) qc.notes[k] = static_cast<uint8_t>(base + IV[qual % 7u][k]);
    qc.vel = vel;
    qc.bassNote = midiparse::shiftIntoBassRange(base);
    qc.isOnset = 1;
    qc.rootPc = r;
    qc.qual = qual;
    qc.energy = energy;
    return qc;
}

arr::QuarterCell getIntroOrEndingCell(bool isIntro, uint8_t barIdx, uint8_t beatInBar) {
    uint8_t tonic = 0;
    bool isMin = false;
    getHomeTonic(tonic, isMin);

    arr::QuarterCell qc;
    if (isIntro) {
        bool jazzy = (g_arr.style == arr::STYLE_CITY_POP || g_arr.style == arr::STYLE_JAZZ ||
                      g_arr.style == arr::STYLE_BOSSA || g_arr.style == arr::STYLE_BALLAD);
        if (!isMin) {
            if (jazzy) {
                static const int8_t OFF[4] = { 5, 4, 2, 7 }; // IVmaj7 - iii7 - ii7 - V7
                static const uint8_t Q[4]  = { arr::QUAL_MAJ7, arr::QUAL_MIN7, arr::QUAL_MIN7, arr::QUAL_DOM7 };
                qc = buildDegreeCell(tonic, OFF[barIdx & 3u], Q[barIdx & 3u], 96, barIdx);
            } else {
                static const int8_t OFF[4] = { 0, 7, 9, 7 }; // I - V - vi - V7
                static const uint8_t Q[4]  = { arr::QUAL_MAJ, arr::QUAL_MAJ, arr::QUAL_MIN, arr::QUAL_DOM7 };
                qc = buildDegreeCell(tonic, OFF[barIdx & 3u], Q[barIdx & 3u], 96, barIdx);
            }
        } else {
            bool edm = (g_arr.style == arr::STYLE_SYNTH || g_arr.style == arr::STYLE_TECHNO || g_arr.style == arr::STYLE_DNB);
            static const int8_t OFF[4] = { 0, 8, 10, 7 };
            uint8_t q3 = edm ? arr::QUAL_MAJ : arr::QUAL_DOM7;
            int8_t o3 = (barIdx == 3 && edm) ? 10 : OFF[barIdx & 3u];
            uint8_t q = (barIdx == 0) ? arr::QUAL_MIN7 : ((barIdx == 1) ? arr::QUAL_MAJ7 : ((barIdx == 2) ? arr::QUAL_MAJ : q3));
            qc = buildDegreeCell(tonic, o3, q, 96, barIdx);
        }
    } else {
        // Ending 3 小節終止式：Bar 0 (IVmaj7/bVI) -> Bar 1 (V7) -> Bar 2 (I/im7 收尾)
        if (!isMin) {
            if (barIdx == 0) qc = buildDegreeCell(tonic, 5, arr::QUAL_MAJ7, 92, 1);
            else if (barIdx == 1) qc = buildDegreeCell(tonic, 7, arr::QUAL_DOM7, 90, 1);
            else qc = buildDegreeCell(tonic, 0, arr::QUAL_MAJ, 96, 0);
        } else {
            if (barIdx == 0) qc = buildDegreeCell(tonic, 8, arr::QUAL_MAJ7, 92, 1);
            else if (barIdx == 1) qc = buildDegreeCell(tonic, 7, arr::QUAL_DOM7, 90, 1);
            else qc = buildDegreeCell(tonic, 0, arr::QUAL_MIN7, 96, 0);
        }
    }
    qc.isOnset = (beatInBar == 0) ? 1u : 0u;
    return qc;
}

inline int8_t getEffectiveTranspose(bool isSplitChord) {
    bool splitActive = isSplitChord || (g_arr.routeMode == arr::ROUTE_SPLIT && g_arr.splitChordValid);
    return (splitActive && !g_arr.kbdFollowTranspose) ? 0 : g_arr.transpose;
}

// 取得當前正在發聲的拍點和弦 (回傳唯讀參考以避免每 tick 拷貝)
const arr::QuarterCell& getActiveCell(bool& outIsSplit, arr::QuarterCell& scratch) {
    if (g_arr.curSection == arr::SEC_INTRO) {
        outIsSplit = false;
        scratch = getIntroOrEndingCell(true, g_arr.specialBarIdx, g_arr.specialBeatInBar);
        return scratch;
    }
    if (g_arr.curSection == arr::SEC_ENDING) {
        outIsSplit = false;
        scratch = getIntroOrEndingCell(false, g_arr.specialBarIdx, g_arr.specialBeatInBar);
        return scratch;
    }
    if (g_arr.routeMode == arr::ROUTE_SPLIT && g_arr.splitChordValid) {
        outIsSplit = true;
        return g_arr.splitChord;
    }
    outIsSplit = false;
    uint16_t q = (g_song.totalQuarters > 0) ? (g_arr.curQuarter % g_song.totalQuarters) : 0;
    return g_song.qCells[q];
}

uint8_t clampBassNote(int p) {
    while (p < 28) p += 12;
    while (p > 55) p -= 12;
    return static_cast<uint8_t>(p);
}

uint8_t clampKeysNote(int p) {
    while (p < 48) p += 12;
    while (p > 84) p -= 12;
    return static_cast<uint8_t>(p);
}

uint8_t buildChordPool(const arr::QuarterCell& qc, int8_t tr, uint8_t outNotes[8]) {
    uint8_t base[4];
    uint8_t cnt = qc.count;
    if (cnt > 0) {
        for (uint8_t i = 0; i < cnt && i < 4; i++) {
            base[i] = clampKeysNote(static_cast<int>(qc.notes[i]) + tr);
        }
        std::sort(base, base + cnt);
    } else {
        int r = (static_cast<int>(qc.rootPc) + tr) % 12;
        if (r < 0) r += 12;
        int third = (qc.qual == arr::QUAL_MIN || qc.qual == arr::QUAL_MIN7 || qc.qual == arr::QUAL_DIM) ? 3
                  : (qc.qual == arr::QUAL_SUS4 ? 5 : 4);
        int fifth = (qc.qual == arr::QUAL_DIM) ? 6 : 7;
        base[0] = clampKeysNote(60 + r);
        base[1] = clampKeysNote(60 + r + third);
        base[2] = clampKeysNote(60 + r + fifth);
        cnt = 3;
    }
    for (uint8_t i = 0; i < cnt; i++) outNotes[i] = base[i];
    for (uint8_t i = 0; i < cnt && (cnt + i) < 8; i++) {
        outNotes[cnt + i] = clampKeysNote(static_cast<int>(base[i]) + 12);
    }
    return static_cast<uint8_t>(std::min<size_t>(8u, cnt * 2u));
}

// Pad 平滑聲部導音：將目標和弦音折疊至最靠近 anchorPitch 的八度，避免換和弦大幅跳音
uint8_t buildVoiceLedPadVoicing(const arr::QuarterCell& qc, int8_t tr, uint8_t anchorPitch,
                                uint8_t maxNotes, uint8_t outNotes[4], uint8_t& outNewAnchor) {
    if (maxNotes == 0) { outNewAnchor = anchorPitch; return 0; }
    if (maxNotes > 4u) maxNotes = 4u;
    int anchor = static_cast<int>(anchorPitch);
    if (anchor < 55) anchor = 55;
    if (anchor > 79) anchor = 79;

    uint8_t pcs[4];
    uint8_t pcCnt = 0;
    auto pushPc = [&](uint8_t pc) {
        pc %= 12u;
        for (uint8_t i = 0; i < pcCnt; i++) {
            if (pcs[i] == pc) return;
        }
        if (pcCnt < 4u) pcs[pcCnt++] = pc;
    };

    if (qc.count > 0) {
        for (uint8_t i = 0; i < qc.count && i < 4u; i++) {
            int p = static_cast<int>(qc.notes[i]) + static_cast<int>(tr);
            pushPc(static_cast<uint8_t>(((p % 12) + 12) % 12));
        }
    }
    if (pcCnt == 0) {
        int r = ((static_cast<int>(qc.rootPc) + static_cast<int>(tr)) % 12 + 12) % 12;
        int third = (qc.qual == arr::QUAL_MIN || qc.qual == arr::QUAL_MIN7 || qc.qual == arr::QUAL_DIM) ? 3
                  : (qc.qual == arr::QUAL_SUS4 ? 5 : 4);
        int fifth = (qc.qual == arr::QUAL_DIM) ? 6 : 7;
        pushPc(static_cast<uint8_t>(r));
        pushPc(static_cast<uint8_t>(r + third));
        pushPc(static_cast<uint8_t>(r + fifth));
        if (qc.qual == arr::QUAL_MAJ7) pushPc(static_cast<uint8_t>(r + 11));
        else if (qc.qual == arr::QUAL_MIN7 || qc.qual == arr::QUAL_DOM7) pushPc(static_cast<uint8_t>(r + 10));
    }

    uint8_t want = std::min<uint8_t>(maxNotes, pcCnt);
    uint8_t outCnt = 0;
    int sum = 0;
    for (uint8_t i = 0; i < want; i++) {
        int pc = static_cast<int>(pcs[i]);
        int bestNote = 60 + pc;
        int bestDist = 999;
        for (int oct = 4; oct <= 6; oct++) {
            int cand = oct * 12 + pc;
            if (cand < 52 || cand > 82) continue;
            int d = (cand > anchor) ? (cand - anchor) : (anchor - cand);
            if (d < bestDist) {
                bestDist = d;
                bestNote = cand;
            }
        }
        outNotes[outCnt++] = static_cast<uint8_t>(bestNote);
        sum += bestNote;
    }
    std::sort(outNotes, outNotes + outCnt);
    if (outCnt > 0) {
        int mean = sum / static_cast<int>(outCnt);
        if (mean < 58) mean = 58;
        if (mean > 74) mean = 74;
        outNewAnchor = static_cast<uint8_t>(mean);
    } else {
        outNewAnchor = static_cast<uint8_t>(anchor);
    }
    return outCnt;
}

// 依當前段落角色微調伴奏四軌 CC 11 Expression（絕不覆蓋使用者 CC 7 推桿、不觸碰 Solo 與 MicroFreak 通道）
void applySectionExpression(bool force = false) {
    uint8_t target = 116u;
    if (g_arr.curSection == arr::SEC_ENDING) {
        target = 96u;
    } else if (g_arr.curSection == arr::SEC_INTRO) {
        target = static_cast<uint8_t>(96u + std::min<uint8_t>(3u, g_arr.specialBarIdx) * 6u);
    } else if (g_arr.autoSection) {
        switch (g_arr.curRole) {
            case arr::ROLE_OUTRO:      target = 96u;  break;
            case arr::ROLE_INTRO:      target = 100u; break;
            case arr::ROLE_VERSE_A:    target = 106u; break;
            case arr::ROLE_INTERLUDE:  target = 112u; break;
            case arr::ROLE_VERSE_B:    target = 114u; break;
            case arr::ROLE_PRE_CHORUS: target = 118u; break;
            case arr::ROLE_CHORUS:     target = 124u; break;
            case arr::ROLE_CLIMAX:     target = 127u; break;
            default:                   target = 114u; break;
        }
    } else {
        uint8_t s = sectionToMainIdx(g_arr.curSection);
        static const uint8_t MAIN_EXPR[4] = { 108u, 115u, 123u, 127u };
        target = MAIN_EXPR[s & 3u];
    }
    if (!force && target == g_arr.lastExprVal) return;
    g_arr.lastExprVal = target;
    midiout::cc(arr::CH_KEYS, 11, target);
    midiout::cc(arr::CH_BASS, 11, target);
    midiout::cc(arr::CH_PAD,  11, target);
    midiout::cc(arr::CH_DRUM, 11, target);
}

void resetBackingExpression() {
    g_arr.lastExprVal = 127u;
    midiout::cc(arr::CH_KEYS, 11, 127);
    midiout::cc(arr::CH_BASS, 11, 127);
    midiout::cc(arr::CH_PAD,  11, 127);
    midiout::cc(arr::CH_DRUM, 11, 127);
}

// ----------------------------------------------------------------------------
// 前向宣告：供段落控制函式與排程器互呼叫
// ----------------------------------------------------------------------------
void startPlayback(bool withIntro = false);
void stopPlayback();

void setPadFeedback(const char* msg) {
    snprintf(g_arr.padEventMsg, sizeof(g_arr.padEventMsg), "%s", msg ? msg : "");
    g_arr.padEventUntilMs = millis() + 2200u;
}

void triggerTuttiBreakHit() {
    bool isSplit = false;
    arr::QuarterCell scratch;
    const arr::QuarterCell& qc = getActiveCell(isSplit, scratch);
    int8_t tr = getEffectiveTranspose(isSplit);
    if (!g_arr.muteDrum) {
        midiout::noteOn(arr::CH_DRUM, stylegen::GM_CRASH, 114);
        midiout::noteOn(arr::CH_DRUM, stylegen::GM_KICK, 118);
        g_arr.flashDrumMs = millis() + 90u;
    }
    if (!g_arr.muteBass && qc.count > 0) {
        int r = (qc.bassNote > 0) ? (static_cast<int>(qc.bassNote) + tr)
                                  : (36 + static_cast<int>(qc.rootPc) + tr);
        uint8_t b = clampBassNote(r);
        triggerTrackNotes(arr::CH_BASS, g_arr.actBass, &b, 1, 114, 10);
        g_arr.flashBassMs = millis() + 90u;
    }
    if (!g_arr.muteKeys && qc.count > 0) {
        uint8_t pool[8];
        buildChordPool(qc, tr, pool);
        uint8_t cnt = std::min<uint8_t>(4u, qc.count);
        triggerTrackNotes(arr::CH_KEYS, g_arr.actKeys, pool, cnt, 110, 10);
        g_arr.flashKeysMs = millis() + 90u;
    }
    releaseTrack(arr::CH_PAD, g_arr.actPad);
}

int findCueIdxAtQuarter(uint16_t q) {
    if (g_song.cueCount == 0) return -1;
    int found = 0;
    for (uint8_t i = 0; i < g_song.cueCount; i++) {
        if (g_song.cues[i].startQ <= q) found = static_cast<int>(i);
        else break;
    }
    return found;
}

void applyLoopBoundsForMode(arr::LoopMode mode, uint16_t refQ) {
    if (g_song.totalQuarters == 0) {
        g_arr.loopStartQ = 0;
        g_arr.loopEndQ = 16;
        return;
    }
    uint16_t q = refQ % g_song.totalQuarters;
    if (mode == arr::LOOP_SECTION && g_song.cueCount > 0) {
        int ci = findCueIdxAtQuarter(q);
        uint16_t sQ = (ci >= 0) ? g_song.cues[ci].startQ : 0u;
        uint16_t eQ = (ci >= 0 && (ci + 1) < static_cast<int>(g_song.cueCount))
                    ? g_song.cues[ci + 1].startQ
                    : g_song.totalQuarters;
        if (eQ <= sQ) eQ = std::min<uint16_t>(g_song.totalQuarters, static_cast<uint16_t>(sQ + 4u));
        g_arr.loopStartQ = sQ;
        g_arr.loopEndQ = eQ;
    } else {
        uint16_t startBar = ((q / 4u) / 4u) * 4u;
        g_arr.loopStartQ = static_cast<uint16_t>(startBar * 4u);
        g_arr.loopEndQ = std::min<uint16_t>(g_song.totalQuarters, static_cast<uint16_t>(g_arr.loopStartQ + 16u));
        if (g_arr.loopEndQ <= g_arr.loopStartQ) g_arr.loopEndQ = g_song.totalQuarters;
    }
}

void cycleLoopMode(bool fromPad, char* outMsg = nullptr, size_t msgLen = 0) {
    if (fromPad) {
        if (g_arr.loopMode != arr::LOOP_OFF) {
            g_arr.loopMode = arr::LOOP_OFF;
        } else {
            g_arr.loopMode = (g_song.cueCount > 0) ? arr::LOOP_SECTION : arr::LOOP_4BARS;
            applyLoopBoundsForMode(g_arr.loopMode, g_arr.curQuarter);
        }
    } else {
        if (g_arr.loopMode == arr::LOOP_OFF) {
            g_arr.loopMode = (g_song.cueCount > 0) ? arr::LOOP_SECTION : arr::LOOP_4BARS;
            applyLoopBoundsForMode(g_arr.loopMode, g_arr.curQuarter);
        } else if (g_arr.loopMode == arr::LOOP_SECTION) {
            g_arr.loopMode = arr::LOOP_4BARS;
            applyLoopBoundsForMode(arr::LOOP_4BARS, g_arr.curQuarter);
        } else {
            g_arr.loopMode = arr::LOOP_OFF;
        }
    }
    if (outMsg && msgLen > 0) {
        if (g_arr.loopMode == arr::LOOP_SECTION) {
            int ci = findCueIdxAtQuarter(g_arr.loopStartQ);
            const char* lbl = (ci >= 0) ? g_song.cues[ci].label : "SEC";
            snprintf(outMsg, msgLen, "Loop: SEC (%s)", lbl);
        } else if (g_arr.loopMode == arr::LOOP_4BARS) {
            snprintf(outMsg, msgLen, "Loop: 4-BAR (B%u)",
                     static_cast<unsigned>(g_arr.loopStartQ / 4u + 1u));
        } else {
            snprintf(outMsg, msgLen, "Loop: OFF");
        }
    }
}

void jumpSectionOrBars(int dir, char* outMsg = nullptr, size_t msgLen = 0) {
    if (g_song.totalQuarters == 0) return;
    uint16_t curQ = g_arr.curQuarter % g_song.totalQuarters;
    uint16_t targetQ = curQ;
    char cueLbl[16] = {0};

    if (g_song.cueCount > 0) {
        int ci = findCueIdxAtQuarter(curQ);
        int targetCi = (ci >= 0) ? ci : 0;
        if (dir > 0) {
            targetCi = static_cast<int>(g_song.cueCount) - 1;
            for (uint8_t i = 0; i < g_song.cueCount; i++) {
                if (g_song.cues[i].startQ > curQ) {
                    targetCi = static_cast<int>(i);
                    break;
                }
            }
        } else {
            if (ci >= 0 && curQ >= g_song.cues[ci].startQ + 4u) {
                targetCi = ci;
            } else if (ci > 0) {
                targetCi = ci - 1;
            } else {
                targetCi = 0;
            }
        }
        targetQ = g_song.cues[targetCi].startQ;
        snprintf(cueLbl, sizeof(cueLbl), "%s", g_song.cues[targetCi].label);
    } else {
        int curBar = static_cast<int>(curQ / 4u);
        int newBar = curBar + (dir > 0 ? 4 : -4);
        if (newBar < 0) newBar = 0;
        if (newBar >= static_cast<int>(g_song.totalBars)) {
            newBar = static_cast<int>(g_song.totalBars) - 4;
            if (newBar < 0) newBar = 0;
        }
        targetQ = static_cast<uint16_t>(newBar * 4);
    }

    releaseAllArrangerTracks();
    g_arr.curQuarter = targetQ;
    g_arr.tickInBeat = 0;
    g_arr.expectedSongPos = 0xFFFFu;
    g_arr.pendingSection = arr::SEC_NONE;
    g_arr.fillActive = false;
    g_arr.fullBarFill = false;
    g_arr.lastPadAnchor = 66u;

    const auto& tCell = g_song.qCells[targetQ % g_song.totalQuarters];
    g_arr.curRole = tCell.role;
    if (g_arr.autoSection) {
        g_arr.curSection = mainIdxToSection(tCell.energy & 3u);
    } else if (g_arr.curSection < arr::SEC_MAIN_A || g_arr.curSection > arr::SEC_MAIN_D) {
        g_arr.curSection = g_arr.manualMainSection;
    }
    if (g_arr.loopMode != arr::LOOP_OFF) {
        applyLoopBoundsForMode(g_arr.loopMode, targetQ);
    }
    if (g_arr.playing) {
        applySectionExpression();
    }

    if (outMsg && msgLen > 0) {
        unsigned barNum = static_cast<unsigned>(targetQ / 4u + 1u);
        if (cueLbl[0]) {
            snprintf(outMsg, msgLen, "%s %s (B%u)", (dir > 0 ? ">>" : "<<"), cueLbl, barNum);
        } else {
            snprintf(outMsg, msgLen, "%s Bar %u", (dir > 0 ? ">>" : "<<"), barNum);
        }
    }
}

void triggerIntroStart() {
    if (g_song.hasIntroCue) {
        if (!g_arr.playing) {
            startPlayback(true);
            setPadFeedback("SONG INTRO START");
        } else {
            releaseAllArrangerTracks();
            g_arr.curQuarter = g_song.introCueQ;
            g_arr.tickInBeat = 0;
            g_arr.expectedSongPos = 0xFFFFu;
            g_arr.pendingSection = arr::SEC_NONE;
            g_arr.fillActive = false;
            g_arr.fullBarFill = false;
            g_arr.crashNextBeat1 = true;
            if (g_song.totalQuarters > 0) {
                const auto& c0 = g_song.qCells[g_arr.curQuarter % g_song.totalQuarters];
                g_arr.curRole = c0.role;
                if (g_arr.autoSection) g_arr.curSection = mainIdxToSection(c0.energy & 3u);
            }
            if (g_arr.loopMode != arr::LOOP_OFF) {
                applyLoopBoundsForMode(g_arr.loopMode, g_arr.curQuarter);
            }
            setPadFeedback("JUMP -> SONG INTRO");
        }
        return;
    }
    if (!g_arr.playing) {
        startPlayback(true);
    } else {
        g_arr.pendingSection = arr::SEC_INTRO;
        g_arr.fillActive = true;
        g_arr.fullBarFill = false;
        g_arr.fillTier = 2;
    }
    setPadFeedback("INTRO + START");
}

void requestMainSection(uint8_t mainIdx) {
    mainIdx &= 3u;
    arr::SectionState target = mainIdxToSection(mainIdx);
    g_arr.autoSection = false;
    g_arr.manualMainSection = target;

    if (!g_arr.playing) {
        g_arr.curSection = target;
        g_arr.pendingSection = arr::SEC_NONE;
    } else if (g_arr.curSection == arr::SEC_INTRO || g_arr.curSection == arr::SEC_BREAK) {
        g_arr.returnMainSection = target;
    } else if (g_arr.curSection == arr::SEC_ENDING) {
        g_arr.bpm = g_arr.savedBpmBeforeEnding;
        g_arr.pendingSection = target;
        g_arr.fillActive = true;
        g_arr.fullBarFill = false;
        g_arr.fillTier = 2;
    } else {
        uint8_t curIdx = sectionToMainIdx(g_arr.curSection);
        if (target != g_arr.curSection) {
            g_arr.pendingSection = target;
            g_arr.fillActive = true;
            g_arr.fullBarFill = false;
            g_arr.fillTier = (mainIdx > curIdx) ? ((mainIdx >= 3u) ? 3u : 2u) : 0u;
        } else {
            // 同段再按一次 -> 立即加花過門
            g_arr.fillActive = true;
            g_arr.fullBarFill = false;
            g_arr.fillTier = (mainIdx >= 2u) ? 3u : 2u;
        }
    }
    char msg[24];
    snprintf(msg, sizeof(msg), "MAIN %c", static_cast<char>('A' + mainIdx));
    setPadFeedback(msg);
}

void requestAutoSection() {
    g_arr.autoSection = true;
    uint8_t targetIdx = 0u;
    if (g_song.totalQuarters > 0) {
        const auto& c = g_song.qCells[g_arr.curQuarter % g_song.totalQuarters];
        targetIdx = c.energy & 3u;
        g_arr.curRole = c.role;
    }
    arr::SectionState target = mainIdxToSection(targetIdx);
    if (!g_arr.playing) {
        g_arr.curSection = target;
        g_arr.pendingSection = arr::SEC_NONE;
    } else if (g_arr.curSection >= arr::SEC_MAIN_A && g_arr.curSection <= arr::SEC_MAIN_D &&
               target != g_arr.curSection) {
        g_arr.pendingSection = target;
        g_arr.fillActive = true;
        g_arr.fullBarFill = false;
        g_arr.fillTier = 2;
    }
    setPadFeedback("AUTO SECTION");
}

void requestBreak() {
    if (!g_arr.playing) {
        setPadFeedback("BREAK (Play first)");
        return;
    }
    if (g_arr.curSection >= arr::SEC_MAIN_A && g_arr.curSection <= arr::SEC_MAIN_D) {
        g_arr.returnMainSection = g_arr.curSection;
    }
    uint8_t beatInBar = static_cast<uint8_t>(g_arr.curQuarter & 3u);
    if (beatInBar == 0 && g_arr.tickInBeat <= 2u && g_arr.curSection != arr::SEC_BREAK) {
        g_arr.curSection = arr::SEC_BREAK;
        g_arr.pendingSection = arr::SEC_NONE;
        g_arr.fillActive = false;
        triggerTuttiBreakHit();
    } else {
        g_arr.pendingSection = arr::SEC_BREAK;
        g_arr.fillActive = false;
    }
    setPadFeedback("BREAK STOP-TIME!");
}

void requestEnding() {
    if (!g_arr.playing) {
        setPadFeedback("ENDING (Play first)");
        return;
    }
    if (g_arr.curSection == arr::SEC_ENDING) {
        if (g_arr.specialBarIdx < 2u) {
            g_arr.specialBarIdx = 2u;
            g_arr.specialBeatInBar = 0u;
        }
        setPadFeedback("ENDING FINAL!");
        return;
    }
    g_arr.savedBpmBeforeEnding = g_arr.bpm;
    g_arr.pendingSection = arr::SEC_ENDING;
    g_arr.fillActive = true;
    g_arr.fillTier = 0;
    setPadFeedback("ENDING OUTRO...");
}

void queueManualFill() {
    if (!g_arr.playing) return;
    g_arr.fillActive = true;
    g_arr.fullBarFill = false;
    uint8_t idx = sectionToMainIdx(g_arr.curSection);
    g_arr.fillTier = (idx >= 2u) ? 3u : 2u;
    setPadFeedback("FILL-IN!");
}

// ----------------------------------------------------------------------------
// 四軌執行函式（讀取 Flash STYLE_SPECS 資料表）
// ----------------------------------------------------------------------------
void stepDrumsTable(uint8_t stepIdx, uint8_t beatInBar, uint8_t secIdx) {
    if (g_arr.muteDrum) return;
    const stylegen::StyleSpec& sp = stylegen::STYLE_SPECS[g_arr.style];
    auto hit = [&](uint8_t note, int vel) {
        if (vel < 28) vel = 28;
        if (vel > 127) vel = 127;
        midiout::noteOn(arr::CH_DRUM, note, static_cast<uint8_t>(vel));
        g_arr.flashDrumMs = millis() + 70u;
    };

    // Crash 鈸落地（段落切換 / Intro 進歌 / Break 炸回）
    if (g_arr.crashNextBeat1 && stepIdx == 0u) {
        hit(stylegen::GM_CRASH, 112);
        g_arr.crashNextBeat1 = false;
    }

    // BREAK 小節特別處理：Beat 0 齊奏重擊 (已於切入時發聲)，Beat 3 後半拍打搶拍過門，其餘靜音
    if (g_arr.curSection == arr::SEC_BREAK) {
        uint8_t pickStart = sp.isTriplet ? 10u : 12u;
        if (stepIdx >= pickStart) {
            if (sp.isTriplet) {
                if (stepIdx == 10u) hit(stylegen::GM_SNARE, 98);
                if (stepIdx == 11u) hit(stylegen::GM_LOWTOM, 108);
            } else {
                if (stepIdx == 12u) hit(stylegen::GM_SNARE, 96);
                if (stepIdx == 14u) hit(stylegen::GM_MIDTOM, 104);
                if (stepIdx == 15u) hit(stylegen::GM_SNARE, 112);
            }
        }
        return;
    }

    // ENDING 最後一拍收尾小節：第 0 步敲 Crash，其餘完全安靜讓尾音自然衰減
    if (g_arr.curSection == arr::SEC_ENDING) {
        if (g_arr.specialBarIdx >= 2u) {
            if (stepIdx == 0u) hit(stylegen::GM_CRASH, 108);
            return;
        }
        const stylegen::DrumBarPat& pat = (g_arr.specialBarIdx == 1u && beatInBar >= 2u)
                                          ? sp.fillDrum[0] : sp.endingDrum;
        uint16_t bit = static_cast<uint16_t>(1u << stepIdx);
        int baseVel = (pat.accent & bit) ? 106 : ((pat.ghost & bit) ? 50 : 84);
        if (pat.kick & bit)    hit(stylegen::GM_KICK, baseVel + 2);
        if (pat.snare & bit)   hit(stylegen::GM_SNARE, baseVel - 2);
        if (pat.rimClap & bit) hit(sp.rimNoteLow, baseVel - 4);
        if (pat.chh & bit)     hit(sp.usePhhForChh ? stylegen::GM_PHH : stylegen::GM_CHH, baseVel - 12);
        if (pat.perc1 & bit)   hit(sp.perc1Note, baseVel - 12);
        if (pat.midTom & bit)  hit(stylegen::GM_MIDTOM, baseVel);
        if (pat.lowTom & bit)  hit(stylegen::GM_LOWTOM, baseVel);
        return;
    }

    // INTRO 小節漸層：Bar 0 打擊/帽 -> Bar 1 加大鼓/小鼓 -> Bar 2 滿編 -> Bar 3 全段高潮過門
    if (g_arr.curSection == arr::SEC_INTRO) {
        if (g_arr.specialBarIdx == 3u) {
            const stylegen::DrumBarPat& pat = sp.fillDrum[3];
            uint16_t bit = static_cast<uint16_t>(1u << stepIdx);
            int baseVel = (pat.accent & bit) ? 114 : ((pat.ghost & bit) ? 56 : 94);
            if (pat.kick & bit)    hit(stylegen::GM_KICK, baseVel + 4);
            if (pat.snare & bit)   hit(stylegen::GM_SNARE, baseVel);
            if (pat.rimClap & bit) hit(sp.rimNoteHigh, baseVel);
            if (pat.chh & bit)     hit(sp.usePhhForChh ? stylegen::GM_PHH : stylegen::GM_CHH, baseVel - 10);
            if (pat.ohh & bit)     hit(stylegen::GM_OHH, baseVel - 4);
            if (pat.hiTom & bit)   hit(stylegen::GM_HITOM, baseVel);
            if (pat.midTom & bit)  hit(stylegen::GM_MIDTOM, baseVel);
            if (pat.lowTom & bit)  hit(stylegen::GM_LOWTOM, baseVel);
            if (pat.perc1 & bit)   hit(sp.perc1Note, baseVel - 8);
            if (pat.perc2 & bit)   hit(sp.perc2Note, baseVel - 8);
            return;
        }
        const stylegen::DrumBarPat& pat = sp.introDrum;
        uint16_t bit = static_cast<uint16_t>(1u << stepIdx);
        int baseVel = (pat.accent & bit) ? 104 : ((pat.ghost & bit) ? 50 : 82);
        if (g_arr.specialBarIdx >= 1u && (pat.kick & bit))  hit(stylegen::GM_KICK, baseVel + 2);
        if (g_arr.specialBarIdx >= 2u && (pat.snare & bit)) hit(stylegen::GM_SNARE, baseVel);
        if (pat.rimClap & bit) hit(sp.rimNoteLow, baseVel - 4);
        if (pat.chh & bit)     hit(sp.usePhhForChh ? stylegen::GM_PHH : stylegen::GM_CHH, baseVel - 12);
        if (pat.ohh & bit)     hit(stylegen::GM_OHH, baseVel - 6);
        if (pat.perc1 & bit)   hit(sp.perc1Note, baseVel - 10);
        if (g_arr.specialBarIdx >= 2u && (pat.perc2 & bit)) hit(sp.perc2Note, baseVel - 8);
        return;
    }

    // MAIN A..D：依歌曲段落角色 (Intro/Outro/Verse/Chorus) + 曲風自動變化鼓組與過門
    bool inFill = g_arr.fillActive &&
                  (g_arr.fullBarFill ||
                   (g_arr.fillTier == 0u ? (beatInBar == 3u) : (beatInBar >= 2u)));
    const stylegen::DrumBarPat* patPtr = &sp.mainDrum[secIdx & 3u];
    bool sparseSongIntro = false;
    if (inFill) {
        patPtr = &sp.fillDrum[g_arr.fillTier & 3u];
    } else if (g_arr.autoSection) {
        if (g_arr.curRole == arr::ROLE_INTRO) {
            patPtr = &sp.introDrum;
            if (g_song.totalQuarters > 0 && g_song.cueCount > 0) {
                int ci = findCueIdxAtQuarter(g_arr.curQuarter % g_song.totalQuarters);
                if (ci >= 0) {
                    uint16_t sQ = g_song.cues[ci].startQ;
                    uint16_t eQ = (ci + 1 < static_cast<int>(g_song.cueCount)) ? g_song.cues[ci + 1].startQ : g_song.totalQuarters;
                    uint16_t introBars = (eQ > sQ) ? static_cast<uint16_t>((eQ - sQ) / 4u) : 4u;
                    uint16_t barInIntro = ((g_arr.curQuarter % g_song.totalQuarters) >= sQ)
                                        ? static_cast<uint16_t>(((g_arr.curQuarter % g_song.totalQuarters) - sQ) / 4u) : 0u;
                    if (introBars >= 8u && barInIntro < (introBars / 4u)) sparseSongIntro = true;
                }
            }
        } else if (g_arr.curRole == arr::ROLE_OUTRO) {
            patPtr = &sp.endingDrum;
        }
    }

    const stylegen::DrumBarPat& pat = *patPtr;
    uint16_t bit = static_cast<uint16_t>(1u << stepIdx);
    int energyBoost = 0;
    if (sparseSongIntro) energyBoost = -8;
    else if (secIdx >= 3u || g_arr.curRole == arr::ROLE_CLIMAX) energyBoost = 8;
    else if (secIdx == 2u || g_arr.curRole == arr::ROLE_CHORUS) energyBoost = 5;
    else if (g_arr.autoSection && !inFill && (g_arr.curRole == arr::ROLE_VERSE_A || g_arr.curRole == arr::ROLE_OUTRO)) energyBoost = -4;
    int baseVel = (pat.accent & bit) ? (112 + energyBoost)
                : ((pat.ghost & bit) ? 52 : (90 + energyBoost));
    uint8_t rimNote = (secIdx >= 2u) ? sp.rimNoteHigh : sp.rimNoteLow;

    if (!sparseSongIntro) {
        if (pat.kick & bit)    hit(stylegen::GM_KICK, baseVel + 4);
        if (pat.snare & bit)   hit(stylegen::GM_SNARE, baseVel);
        if (pat.perc2 & bit)   hit(sp.perc2Note, baseVel - 8);
    } else {
        if (beatInBar == 0u && (pat.kick & bit)) hit(stylegen::GM_KICK, baseVel);
    }
    if (pat.rimClap & bit) hit(rimNote, baseVel - 3);
    if (pat.chh & bit)     hit(sp.usePhhForChh ? stylegen::GM_PHH : stylegen::GM_CHH,
                               (pat.ghost & bit) ? 52 : (baseVel - 12));
    if (pat.ohh & bit)     hit(stylegen::GM_OHH, baseVel - 5);
    if (pat.hiTom & bit)   hit(stylegen::GM_HITOM, baseVel);
    if (pat.midTom & bit)  hit(stylegen::GM_MIDTOM, baseVel);
    if (pat.lowTom & bit)  hit(stylegen::GM_LOWTOM, baseVel);
    if (pat.perc1 & bit)   hit(sp.perc1Note, baseVel - 10);
}

void stepBassTable(const arr::QuarterCell& qc, bool isSplitChord, uint8_t stepIdx,
                   uint8_t beatInBar, uint8_t secIdx) {
    if (g_arr.muteBass || qc.count == 0) return;

    // BREAK 與 ENDING Bar 2 的非第 0 步留白
    if (g_arr.curSection == arr::SEC_BREAK) return;
    int tr = getEffectiveTranspose(isSplitChord);
    if (g_arr.curSection == arr::SEC_ENDING && g_arr.specialBarIdx >= 2u) {
        if (stepIdx == 0u) {
            int r = (qc.bassNote > 0) ? (static_cast<int>(qc.bassNote) + tr)
                                      : (36 + static_cast<int>(qc.rootPc) + tr);
            uint8_t n = clampBassNote(r);
            triggerTrackNotes(arr::CH_BASS, g_arr.actBass, &n, 1, 104, 72);
            g_arr.flashBassMs = millis() + 120u;
        }
        return;
    }
    // INTRO Bar 0 暫時留白讓鍵盤/鼓開場，Bar 1 起進入 Bass
    if (g_arr.curSection == arr::SEC_INTRO && g_arr.specialBarIdx == 0u) return;

    const stylegen::StyleSpec& sp = stylegen::STYLE_SPECS[g_arr.style];
    uint8_t stepsPerBeat = sp.isTriplet ? 3u : 4u;
    uint8_t subInBeat = stepIdx % stepsPerBeat;

    // 歌曲自身 Intro / Outro 段落自動收斂為乾淨長拍根音（和弦變換點或小節第 1 拍發聲）
    if (g_arr.autoSection && !isSplitChord &&
        g_arr.curSection >= arr::SEC_MAIN_A && g_arr.curSection <= arr::SEC_MAIN_D &&
        (g_arr.curRole == arr::ROLE_OUTRO || g_arr.curRole == arr::ROLE_INTRO)) {
        bool simplifyBass = (g_arr.curRole == arr::ROLE_OUTRO);
        if (g_arr.curRole == arr::ROLE_INTRO && g_song.totalQuarters > 0 && g_song.cueCount > 0) {
            uint16_t curQ = g_arr.curQuarter % g_song.totalQuarters;
            int ci = findCueIdxAtQuarter(curQ);
            if (ci >= 0) {
                uint16_t sQ = g_song.cues[ci].startQ;
                uint16_t eQ = (ci + 1 < static_cast<int>(g_song.cueCount)) ? g_song.cues[ci + 1].startQ : g_song.totalQuarters;
                uint16_t introBars = (eQ > sQ) ? static_cast<uint16_t>((eQ - sQ) / 4u) : 4u;
                uint16_t barInIntro = (curQ >= sQ) ? static_cast<uint16_t>((curQ - sQ) / 4u) : 0u;
                if (barInIntro * 2u < introBars) simplifyBass = true;
            }
        }
        if (simplifyBass) {
            if (subInBeat == 0u && (beatInBar == 0u || qc.isOnset != 0u)) {
                int r = (qc.bassNote > 0) ? (static_cast<int>(qc.bassNote) + tr)
                                          : (36 + static_cast<int>(qc.rootPc) + tr);
                uint8_t n = clampBassNote(r);
                uint16_t remQ = static_cast<uint16_t>(4u - beatInBar);
                uint16_t gate = static_cast<uint16_t>(remQ * 24u - 2u);
                uint8_t v = (g_arr.curRole == arr::ROLE_OUTRO) ? 80u : 86u;
                triggerTrackNotes(arr::CH_BASS, g_arr.actBass, &n, 1, v, gate);
                g_arr.flashBassMs = millis() + 90u;
            }
            return;
        }
    }

    uint8_t maxSteps = sp.isTriplet ? 12u : 16u;
    uint8_t bassSec = (g_arr.curSection == arr::SEC_INTRO) ? ((g_arr.specialBarIdx >= 2u) ? 1u : 0u)
                    : ((g_arr.curSection == arr::SEC_ENDING) ? 0u : (secIdx & 3u));
    const stylegen::BassBar16& bp = sp.mainBass[bassSec];

    uint8_t code = bp.s[stepIdx % maxSteps];
    if (code == stylegen::BC_HOLD) return;
    if (code == stylegen::BC_REST) {
        releaseTrack(arr::CH_BASS, g_arr.actBass);
        return;
    }

    // 計算緊接在後的 BC_HOLD 數量，決定連音 Gate 長度
    uint8_t holdCount = 0;
    for (uint8_t k = 1; k < maxSteps; k++) {
        uint8_t nxt = (stepIdx + k) % maxSteps;
        if (nxt == 0) break; // 不跨小節線強制延音以免壓過下一和弦
        if (bp.s[nxt] == stylegen::BC_HOLD) holdCount++;
        else break;
    }
    uint16_t unitTicks = sp.isTriplet ? 8u : 6u;
    uint16_t gateTicks = (code == stylegen::BC_R_ST || code == stylegen::BC_O_ST)
                       ? 4u
                       : static_cast<uint16_t>((1u + holdCount) * unitTicks - 1u);
    if (gateTicks < 4u) gateTicks = 4u;

    int pcRoot = (static_cast<int>(qc.rootPc) + tr) % 12;
    if (pcRoot < 0) pcRoot += 12;
    int chordRoot = 36 + pcRoot;

    // 保留斜線和弦／轉位低音 (如 G/B -> Bass 落音為 B，而 3/5/6/7 音仍依和弦根音 G 計算避免不和諧)
    int bassRoot = (qc.bassNote > 0) ? (static_cast<int>(qc.bassNote) + tr) : chordRoot;

    int thirdOff = (qc.qual == arr::QUAL_MIN || qc.qual == arr::QUAL_MIN7 || qc.qual == arr::QUAL_DIM) ? 3
                 : (qc.qual == arr::QUAL_SUS4 ? 5 : 4);
    int fifthOff = (qc.qual == arr::QUAL_DIM) ? 6 : 7;
    int sixthOff = (qc.qual == arr::QUAL_MIN || qc.qual == arr::QUAL_MIN7) ? 8 : 9;
    int sevOff   = (qc.qual == arr::QUAL_MAJ7) ? 11 : 10;

    uint8_t nRoot    = clampBassNote(bassRoot);
    uint8_t nThird   = clampBassNote(chordRoot + thirdOff);
    uint8_t nFifth   = clampBassNote(chordRoot + fifthOff);
    uint8_t nFifthLo = clampBassNote(chordRoot + fifthOff - 12);
    uint8_t nSixth   = clampBassNote(chordRoot + sixthOff);
    uint8_t nSev     = clampBassNote(chordRoot + sevOff);
    uint8_t nOct     = clampBassNote(bassRoot + 12);

    uint8_t nAppr = nFifth;
    if (!isSplitChord && g_arr.curSection >= arr::SEC_MAIN_A && g_arr.curSection <= arr::SEC_MAIN_D &&
        g_song.totalQuarters > 0) {
        uint16_t nqIdx = (g_arr.curQuarter + 1u) % g_song.totalQuarters;
        const arr::QuarterCell& nq = g_song.qCells[nqIdx];
        if (nq.count > 0) {
            int curBassPc = ((bassRoot % 12) + 12) % 12;
            int nextBass = (nq.bassNote > 0) ? (static_cast<int>(nq.bassNote) + tr)
                                             : (36 + static_cast<int>(nq.rootPc) + tr);
            int nextBassPc = ((nextBass % 12) + 12) % 12;
            if (nextBassPc != curBassPc) {
                int target = clampBassNote(nextBass);
                nAppr = clampBassNote((target > static_cast<int>(nRoot)) ? (target - 1) : (target + 1));
            }
        }
    }

    uint8_t playNote = nRoot;
    switch (code) {
        case stylegen::BC_ROOT:
        case stylegen::BC_R_ST: playNote = nRoot; break;
        case stylegen::BC_3RD:  playNote = nThird; break;
        case stylegen::BC_5TH:  playNote = nFifth; break;
        case stylegen::BC_5LO:  playNote = nFifthLo; break;
        case stylegen::BC_6TH:  playNote = nSixth; break;
        case stylegen::BC_7TH:  playNote = nSev; break;
        case stylegen::BC_OCT:
        case stylegen::BC_O_ST: playNote = nOct; break;
        case stylegen::BC_APPR: playNote = nAppr; break;
        default: break;
    }

    int vel = (stepIdx == 0u) ? 108 : ((beatInBar == 0u || subInBeat == 0u) ? 98 : 88);
    if (g_arr.autoSection) {
        if (g_arr.curRole == arr::ROLE_VERSE_A) vel -= 8;
        else if (g_arr.curRole == arr::ROLE_CHORUS) vel += 6;
        else if (g_arr.curRole == arr::ROLE_CLIMAX) vel += 10;
    } else {
        if (secIdx == 0u) vel -= 6;
        else if (secIdx == 2u) vel += 6;
        else if (secIdx >= 3u) vel += 10;
    }
    if (vel < 44) vel = 44;
    if (vel > 124) vel = 124;

    triggerTrackNotes(arr::CH_BASS, g_arr.actBass, &playNote, 1, static_cast<uint8_t>(vel), gateTicks);
    g_arr.flashBassMs = millis() + 70u;
}

void stepKeysTable(const arr::QuarterCell& qc, bool isSplitChord, uint8_t stepIdx, uint8_t subInBeat,
                   uint8_t secIdx) {
    if (g_arr.muteKeys || qc.count == 0) return;

    // BREAK 與 ENDING Bar 2 特別收尾
    if (g_arr.curSection == arr::SEC_BREAK) return;
    int8_t tr = getEffectiveTranspose(isSplitChord);
    if (g_arr.curSection == arr::SEC_ENDING && g_arr.specialBarIdx >= 2u) {
        if (stepIdx == 0u) {
            uint8_t pool[8];
            buildChordPool(qc, tr, pool);
            uint8_t cnt = std::min<uint8_t>(4u, qc.count);
            triggerTrackNotes(arr::CH_KEYS, g_arr.actKeys, pool, cnt, 96, 72);
            g_arr.flashKeysMs = millis() + 120u;
        }
        return;
    }

    uint8_t pool[8];
    uint8_t poolLen = buildChordPool(qc, tr, pool);
    if (poolLen == 0) return;

    const stylegen::StyleSpec& sp = stylegen::STYLE_SPECS[g_arr.style];
    uint8_t effSec = (g_arr.curSection == arr::SEC_INTRO) ? (g_arr.specialBarIdx & 3u)
                   : ((g_arr.curSection == arr::SEC_ENDING) ? 0u : (secIdx & 3u));

    // 解析實際彈法：AUTO 模式從風格表讀取，否則依使用者手動鎖定模式
    uint8_t ak = sp.autoKeys[effSec];
    bool useComp = false;
    uint8_t arpDiv = 0; // 0=1/16, 1=1/8, 2=1/4
    bool twoOct = true;

    if (g_arr.keysMode == arr::KEYS_AUTO) {
        if (ak == stylegen::AK_COMP) useComp = true;
        else if (ak == stylegen::AK_ARP_1_4) { arpDiv = 2; twoOct = false; }
        else if (ak == stylegen::AK_ARP_1_8) { arpDiv = 1; twoOct = false; }
        else if (ak == stylegen::AK_ARP_1_16_1OC) { arpDiv = 0; twoOct = false; }
        else { arpDiv = 0; twoOct = true; }
    } else if (g_arr.keysMode == arr::KEYS_COMP) {
        useComp = true;
    } else if (g_arr.keysMode == arr::KEYS_ARP_1_4) {
        arpDiv = 2; twoOct = false;
    } else if (g_arr.keysMode == arr::KEYS_ARP_1_8) {
        arpDiv = 1; twoOct = false;
    } else {
        arpDiv = 0; twoOct = true;
    }

    if (useComp) {
        uint16_t mask = sp.compMask[effSec];
        uint16_t bit = static_cast<uint16_t>(1u << stepIdx);
        if (!(mask & bit)) return;
        uint8_t chordCnt = std::min<uint8_t>(4u, qc.count > 0 ? qc.count : 3u);
        uint8_t vel = (stepIdx == 0u) ? (92u + effSec * 5u) : (80u + effSec * 4u);
        uint16_t gate = sp.compGate[effSec];
        triggerTrackNotes(arr::CH_KEYS, g_arr.actKeys, pool, chordCnt, vel, gate);
        g_arr.flashKeysMs = millis() + 70u;
        return;
    }

    // 琶音模式（獨立 arpStepCounter 遞增，確保三連音 1/8 與 1/4 不跨拍重複同音）
    bool trig = false;
    uint16_t gate = 5;
    if (arpDiv == 0) {
        trig = true;
        gate = sp.isTriplet ? 7u : 5u;
    } else if (arpDiv == 1) {
        trig = (subInBeat == 0u || subInBeat == 2u);
        gate = 10u;
    } else {
        trig = (subInBeat == 0u);
        gate = 20u;
    }
    if (!trig) return;
    uint32_t arpIdx = g_arr.arpStepCounter++;

    uint8_t activePoolLen = twoOct ? poolLen : std::min<uint8_t>(4u, qc.count > 0 ? qc.count : 3u);
    if (activePoolLen == 0) activePoolLen = poolLen;

    uint8_t sel = 0;
    if (g_arr.arpShape == arr::ARP_UP) {
        sel = static_cast<uint8_t>(arpIdx % activePoolLen);
    } else if (g_arr.arpShape == arr::ARP_DOWN) {
        sel = static_cast<uint8_t>((activePoolLen - 1u) - (arpIdx % activePoolLen));
    } else if (g_arr.arpShape == arr::ARP_UPDN) {
        uint8_t span = (activePoolLen > 1u) ? static_cast<uint8_t>(2u * (activePoolLen - 1u)) : 1u;
        uint8_t pos = static_cast<uint8_t>(arpIdx % span);
        sel = (pos < activePoolLen) ? pos : static_cast<uint8_t>(span - pos);
    } else {
        uint32_t h = (arpIdx + 1u) * 2654435761u;
        sel = static_cast<uint8_t>((h >> 16) % activePoolLen);
    }

    uint8_t n = pool[sel];
    uint8_t vel = (subInBeat == 0u) ? (88u + effSec * 4u) : (74u + effSec * 4u);
    triggerTrackNotes(arr::CH_KEYS, g_arr.actKeys, &n, 1, vel, gate);
    g_arr.flashKeysMs = millis() + 60u;
}

void stepPadTable(const arr::QuarterCell& qc, bool isSplitChord, uint8_t beatInBar, uint8_t secIdx) {
    if (g_arr.mutePad || qc.count == 0) return;
    if (g_arr.curSection == arr::SEC_BREAK) return;

    const stylegen::StyleSpec& sp = stylegen::STYLE_SPECS[g_arr.style];
    int vel = 0;
    uint16_t gate = 92;
    uint8_t maxNotes = 3u;

    if (g_arr.curSection == arr::SEC_ENDING) {
        if (g_arr.specialBarIdx >= 2u && beatInBar == 0u) {
            vel = 86;
            gate = 72;
        } else if (g_arr.specialBarIdx < 2u && beatInBar == 0u) {
            vel = 66;
        } else {
            return;
        }
    } else if (g_arr.curSection == arr::SEC_INTRO) {
        if (beatInBar != 0u) return;
        vel = static_cast<int>(50u + g_arr.specialBarIdx * 12u);
        maxNotes = (g_arr.specialBarIdx == 0u) ? 2u : 3u;
    } else {
        vel = sp.padVel[secIdx & 3u];
        if (vel == 0 && g_arr.muteKeys) {
            vel = 58; // Solo 模式或手動靜音 Keys 時，Main A 自動補上柔和 Pad 和聲襯底
        }
        if (vel == 0) {
            if (g_arr.actPad.count > 0) releaseTrack(arr::CH_PAD, g_arr.actPad);
            return;
        }
        bool trig = isSplitChord ? (beatInBar == 0u)
                                 : ((qc.isOnset != 0u) || (beatInBar == 0u && g_arr.actPad.count == 0u));
        if (!trig) return;

        // 依歌曲段落角色微調 Pad 織體與張力
        if (g_arr.autoSection) {
            if (g_arr.curRole == arr::ROLE_INTRO || g_arr.curRole == arr::ROLE_OUTRO) {
                vel -= 10;
                maxNotes = (vel < 52) ? 2u : 3u;
            } else if (g_arr.curRole == arr::ROLE_PRE_CHORUS) {
                vel += 4;
                maxNotes = 3u;
            } else if (g_arr.curRole == arr::ROLE_CHORUS) {
                vel += 6;
                maxNotes = 4u;
            } else if (g_arr.curRole == arr::ROLE_CLIMAX) {
                vel += 10;
                maxNotes = 4u;
            }
        } else if (secIdx >= 2u) {
            maxNotes = 4u;
        }
        if (vel < 40) vel = 40;
        if (vel > 124) vel = 124;

        // 跨拍／跨小節同和弦自動連音（最長 8 拍 = 190 ticks），消除小節尾斷音重敲感
        if (!isSplitChord && g_song.totalQuarters > 0) {
            uint16_t baseQ = g_arr.curQuarter % g_song.totalQuarters;
            uint16_t holdQ = 1u;
            for (uint16_t k = 1u; k < 8u; k++) {
                uint16_t nqIdx = baseQ + k;
                if (g_arr.loopMode != arr::LOOP_OFF && nqIdx >= g_arr.loopEndQ) break;
                if (nqIdx >= g_song.totalQuarters) break;
                const arr::QuarterCell& nq = g_song.qCells[nqIdx];
                if (nq.count == 0 || nq.isOnset != 0u) break;
                if (!arr::isSameChordCell(qc, nq)) break;
                if (nq.role != qc.role || nq.energy != qc.energy) break;
                holdQ++;
            }
            gate = static_cast<uint16_t>(holdQ * 24u - 2u);
            if (gate < 22u) gate = 22u;
            if (gate > 190u) gate = 190u;
        }
    }

    uint8_t padNotes[4];
    uint8_t chordCnt = buildVoiceLedPadVoicing(qc, getEffectiveTranspose(isSplitChord),
                                               g_arr.lastPadAnchor, maxNotes,
                                               padNotes, g_arr.lastPadAnchor);
    if (chordCnt == 0) return;

    // Climax / Main D 時最高聲部移高八度增加弦樂展開張力
    if ((secIdx >= 3u || (g_arr.autoSection && g_arr.curRole == arr::ROLE_CLIMAX)) &&
        chordCnt >= 3u && padNotes[chordCnt - 1u] + 12 <= 84) {
        padNotes[chordCnt - 1u] = static_cast<uint8_t>(padNotes[chordCnt - 1u] + 12);
    }
    triggerTrackNotes(arr::CH_PAD, g_arr.actPad, padNotes, chordCnt, static_cast<uint8_t>(vel), gate);
    g_arr.flashPadMs = millis() + 120u;
}

void getBeatSubTicks(const stylegen::StyleSpec& sp, uint8_t outTicks[4]) {
    if (sp.swing16) {
        outTicks[0] = 0; outTicks[1] = 7; outTicks[2] = 12; outTicks[3] = 19;
    } else {
        outTicks[0] = 0; outTicks[1] = 6; outTicks[2] = 12; outTicks[3] = 18;
    }
}

void onBarBoundaryAdvance() {
    // 處理預約段落或特殊段落 (Intro / Break / Ending) 結束後的無縫切換
    if (g_arr.curSection == arr::SEC_INTRO) {
        g_arr.specialBarIdx++;
        if (g_arr.specialBarIdx >= 4u) {
            g_arr.specialBarIdx = 0;
            if (g_arr.autoSection) {
                uint8_t en = (g_song.totalQuarters > 0)
                           ? (g_song.qCells[g_arr.curQuarter % g_song.totalQuarters].energy & 3u) : 0u;
                g_arr.curSection = mainIdxToSection(en);
            } else {
                g_arr.curSection = g_arr.manualMainSection;
            }
            g_arr.crashNextBeat1 = true;
        }
        g_arr.fillActive = false;
        applySectionExpression();
        return;
    }

    if (g_arr.curSection == arr::SEC_ENDING) {
        g_arr.specialBarIdx++;
        if (g_arr.specialBarIdx >= 3u) {
            // 尾奏自然收尾完畢 -> 自動送出 MIDI Stop 停機並還原原 BPM
            stopPlayback();
            return;
        }
        g_arr.fillActive = false;
        applySectionExpression();
        return;
    }

    if (g_arr.curSection == arr::SEC_BREAK) {
        g_arr.curSection = g_arr.returnMainSection;
        g_arr.crashNextBeat1 = true;
        g_arr.fillActive = false;
        applySectionExpression();
        return;
    }

    // 主段落推進一拍時 curQuarter 已在 tick 23 加上；檢查是否有預約段落
    if (g_arr.pendingSection != arr::SEC_NONE) {
        arr::SectionState nextS = g_arr.pendingSection;
        g_arr.pendingSection = arr::SEC_NONE;
        g_arr.fillActive = false;

        if (nextS == arr::SEC_INTRO) {
            releaseAllArrangerTracks();
            g_arr.curSection = arr::SEC_INTRO;
            g_arr.specialBarIdx = 0;
            g_arr.specialBeatInBar = 0;
        } else if (nextS == arr::SEC_ENDING) {
            releaseAllArrangerTracks();
            g_arr.curSection = arr::SEC_ENDING;
            g_arr.specialBarIdx = 0;
            g_arr.specialBeatInBar = 0;
        } else if (nextS == arr::SEC_BREAK) {
            releaseAllArrangerTracks();
            g_arr.curSection = arr::SEC_BREAK;
            triggerTuttiBreakHit();
        } else {
            g_arr.curSection = nextS;
            g_arr.crashNextBeat1 = true;
        }
        applySectionExpression();
        return;
    }

    // 剛打完過門 -> 下一小節第 1 拍補 Crash（除退回輕收尾的 fillTier 0 外）
    if (g_arr.fillActive) {
        bool heavyFill = (g_arr.fillTier >= 1u);
        g_arr.fillActive = false;
        g_arr.fullBarFill = false;
        if (heavyFill) g_arr.crashNextBeat1 = true;
    }

    // AUTO 模式依當前小節 energy 與 role 更新 Main A..D 與 CC 11 呼吸曲線
    if (g_song.totalQuarters > 0) {
        const arr::QuarterCell& cc = g_song.qCells[g_arr.curQuarter % g_song.totalQuarters];
        uint8_t prevRole = g_arr.curRole;
        g_arr.curRole = cc.role;
        if (g_arr.autoSection) {
            arr::SectionState autoSec = mainIdxToSection(cc.energy & 3u);
            if (autoSec != g_arr.curSection) {
                bool steppedUp = (sectionToMainIdx(autoSec) > sectionToMainIdx(g_arr.curSection));
                g_arr.curSection = autoSec;
                if (steppedUp || cc.role == arr::ROLE_CHORUS || cc.role == arr::ROLE_CLIMAX) {
                    g_arr.crashNextBeat1 = true;
                }
            } else if (prevRole == arr::ROLE_PRE_CHORUS &&
                       (cc.role == arr::ROLE_CHORUS || cc.role == arr::ROLE_CLIMAX)) {
                g_arr.crashNextBeat1 = true;
            }
        }
    }
    applySectionExpression();
}

void stepSongTracksAndGuide(bool isSplitChord, bool& outUseOrigBass, bool& outUseOrigChord) {
    bool onSongTimeline = (g_arr.curSection >= arr::SEC_MAIN_A && g_arr.curSection <= arr::SEC_MAIN_D);
    outUseOrigBass  = onSongTimeline && !isSplitChord && g_arr.useSongTracks && (g_song.trkEvtCount[arr::SONG_TRK_BASS] > 0);
    outUseOrigChord = onSongTimeline && !isSplitChord && g_arr.useSongTracks && (g_song.trkEvtCount[arr::SONG_TRK_CHORD] > 0);
    bool playGuide  = onSongTimeline && !isSplitChord && g_arr.guideMelodyOn && (g_song.trkEvtCount[arr::SONG_TRK_MELODY] > 0);

    if (!onSongTimeline || g_song.evtCount == 0 || g_song.totalQuarters == 0) return;

    uint16_t curPos = static_cast<uint16_t>((g_arr.curQuarter % g_song.totalQuarters) * 24u + g_arr.tickInBeat);
    if (curPos != g_arr.expectedSongPos || g_arr.songEvtCursor >= g_song.evtCount) {
        uint16_t lo = 0;
        uint16_t hi = g_song.evtCount;
        while (lo < hi) {
            uint16_t mid = static_cast<uint16_t>((lo + hi) / 2u);
            if (g_song.evts[mid].pos < curPos) lo = mid + 1u;
            else hi = mid;
        }
        g_arr.songEvtCursor = lo;
    }
    g_arr.expectedSongPos = static_cast<uint16_t>(curPos + 1u);

    uint32_t nowMs = millis();
    while (g_arr.songEvtCursor < g_song.evtCount && g_song.evts[g_arr.songEvtCursor].pos == curPos) {
        const arr::SongNoteEvt& ev = g_song.evts[g_arr.songEvtCursor++];
        if (ev.trk == arr::SONG_TRK_BASS && outUseOrigBass && !g_arr.muteBass) {
            int p = static_cast<int>(ev.pitch) + static_cast<int>(g_arr.transpose);
            if (p < 24) p = 24;
            if (p > 72) p = 72;
            triggerPolyVoice(arr::CH_BASS, g_arr.polyBass, static_cast<uint8_t>(p), ev.vel, ev.dur);
            g_arr.flashBassMs = nowMs + 70u;
        } else if (ev.trk == arr::SONG_TRK_CHORD && outUseOrigChord && !g_arr.muteKeys) {
            int p = static_cast<int>(ev.pitch) + static_cast<int>(g_arr.transpose);
            if (p < 36) p = 36;
            if (p > 96) p = 96;
            triggerPolyVoice(arr::CH_KEYS, g_arr.polyChord, static_cast<uint8_t>(p), ev.vel, ev.dur);
            g_arr.flashKeysMs = nowMs + 70u;
        } else if (ev.trk == arr::SONG_TRK_MELODY && playGuide) {
            int p = static_cast<int>(ev.pitch) + static_cast<int>(g_arr.transpose);
            if (p < 36) p = 36;
            if (p > 108) p = 108;
            triggerPolyVoice(arr::CH_SOLO, g_arr.polyGuide, static_cast<uint8_t>(p), ev.vel, ev.dur);
            g_arr.flashGuideMs = nowMs + 70u;
        }
    }
}

void processOneTick() {
    // 1. 送出 24 PPQN MIDI Clock 給 MicroFreak 同步拍子
    midiout::uartSend1(0xF8);

    // 2. 遞減各軌 Gate 並自動送出 NoteOff
    tickTrackGates();

    bool isSpecialSec = (g_arr.curSection == arr::SEC_INTRO || g_arr.curSection == arr::SEC_ENDING);
    uint8_t beatInBar = isSpecialSec ? g_arr.specialBeatInBar : static_cast<uint8_t>(g_arr.curQuarter & 3u);

    // 2.1 AUTO 模式：小節起點檢查 Intro->主歌整小節提示過門 與 Outro 自動轉進 Ending
    if (g_arr.curSection >= arr::SEC_MAIN_A && g_arr.curSection <= arr::SEC_MAIN_D &&
        beatInBar == 0u && g_arr.tickInBeat == 0u && g_song.totalQuarters > 0) {
        uint16_t curQ = g_arr.curQuarter % g_song.totalQuarters;
        g_arr.curRole = g_song.qCells[curQ].role;

        if (g_arr.autoSection && g_arr.loopMode == arr::LOOP_OFF &&
            g_arr.pendingSection == arr::SEC_NONE && g_arr.curRole == arr::ROLE_OUTRO) {
            uint16_t barsToEnd = (g_song.totalQuarters > curQ) ? static_cast<uint16_t>((g_song.totalQuarters - curQ + 3u) / 4u) : 1u;
            if (barsToEnd <= 3u) {
                g_arr.savedBpmBeforeEnding = g_arr.bpm;
                g_arr.curSection = arr::SEC_ENDING;
                g_arr.specialBarIdx = 0;
                g_arr.specialBeatInBar = 0;
                g_arr.fillActive = false;
                g_arr.fullBarFill = false;
                g_arr.crashNextBeat1 = true;
                releaseAllArrangerTracks();
                applySectionExpression();
                setPadFeedback("AUTO ENDING...");
                isSpecialSec = true;
                beatInBar = 0u;
            }
        }

        if (g_arr.curSection >= arr::SEC_MAIN_A && g_arr.curSection <= arr::SEC_MAIN_D &&
            g_arr.autoSection && !g_arr.fillActive && g_arr.pendingSection == arr::SEC_NONE &&
            g_arr.curRole == arr::ROLE_INTRO && curQ + 4u < g_song.totalQuarters) {
            uint16_t nextQ = curQ + 4u;
            if (g_arr.loopMode != arr::LOOP_OFF && (nextQ >= g_arr.loopEndQ || nextQ < g_arr.loopStartQ)) {
                nextQ = (g_arr.loopStartQ < g_song.totalQuarters) ? g_arr.loopStartQ : 0u;
            }
            if (g_song.qCells[nextQ].role != arr::ROLE_INTRO) {
                g_arr.fillActive = true;
                g_arr.fullBarFill = true;
                g_arr.fillTier = 1u; // 曲風專屬進主歌提示過門 (CUE_*)
                setPadFeedback("CUE -> VERSE!");
            }
        }
    }

    bool isSplitChord = false;
    arr::QuarterCell scratch;
    const arr::QuarterCell& qc = getActiveCell(isSplitChord, scratch);
    uint8_t secIdx = sectionToMainIdx(g_arr.curSection);
    const stylegen::StyleSpec& sp = stylegen::STYLE_SPECS[g_arr.style];

    // 2.2 AUTO 模式下於第 2 拍預看下一小節是否變換段落/張力，自動觸發對應曲風過門
    if (g_arr.curSection >= arr::SEC_MAIN_A && g_arr.curSection <= arr::SEC_MAIN_D &&
        beatInBar == 2u && g_arr.tickInBeat == 0u && !g_arr.fillActive &&
        g_arr.pendingSection == arr::SEC_NONE && g_song.totalQuarters > 0) {
        uint16_t curQ = g_arr.curQuarter % g_song.totalQuarters;
        uint16_t curBar = curQ / 4u;
        if (g_arr.autoSection) {
            uint16_t nextBarQ = (curQ + 2u) % g_song.totalQuarters;
            if (g_arr.loopMode != arr::LOOP_OFF) {
                uint16_t endQ = std::min<uint16_t>(g_song.totalQuarters, g_arr.loopEndQ);
                if (nextBarQ >= endQ || nextBarQ < g_arr.loopStartQ) {
                    nextBarQ = (g_arr.loopStartQ < g_song.totalQuarters) ? g_arr.loopStartQ : 0u;
                }
            }
            uint8_t nextEn = g_song.qCells[nextBarQ].energy & 3u;
            uint8_t nextRole = g_song.qCells[nextBarQ].role;
            if (nextRole != g_arr.curRole || nextEn != secIdx) {
                g_arr.fillActive = true;
                g_arr.fullBarFill = false;
                if (nextRole == arr::ROLE_CLIMAX) g_arr.fillTier = 3u;
                else if (nextRole == arr::ROLE_CHORUS) g_arr.fillTier = 2u; // Pre-Chorus/Verse -> Chorus 強力推進過門
                else if (nextRole == arr::ROLE_PRE_CHORUS) g_arr.fillTier = 1u;
                else if (nextRole == arr::ROLE_OUTRO) g_arr.fillTier = 0u;
                else if ((g_arr.curRole == arr::ROLE_CHORUS || g_arr.curRole == arr::ROLE_CLIMAX) &&
                         (nextRole == arr::ROLE_VERSE_A || nextRole == arr::ROLE_VERSE_B)) {
                    g_arr.fillTier = 0u; // 副歌退回主歌改用輕呼吸過門柔和落地
                } else {
                    g_arr.fillTier = (nextEn > secIdx) ? 2u : 0u;
                }
            }
        }
        // 同段無跨段時保持乾淨，僅每 8 小節結尾第 4 拍輕點呼吸加花 (Intro/Outro 除外)
        if (!g_arr.fillActive && g_arr.curRole != arr::ROLE_INTRO && g_arr.curRole != arr::ROLE_OUTRO &&
            ((curBar & 7u) == 7u)) {
            g_arr.fillActive = true;
            g_arr.fullBarFill = false;
            g_arr.fillTier = 0u;
        }
    }

    // 2.5 若啟用原曲軌回放或導唱，於精確 24 PPQN tick 觸發對應音符
    bool useOrigBass = false;
    bool useOrigChord = false;
    stepSongTracksAndGuide(isSplitChord, useOrigBass, useOrigChord);

    // 3. 依曲風選擇 8T 三連音 (0, 8, 16) 或 16 分音符步進 (含 Swing)
    if (sp.isTriplet) {
        int8_t triSub = -1;
        if (g_arr.tickInBeat == 0u) triSub = 0;
        else if (g_arr.tickInBeat == 8u) triSub = 1;
        else if (g_arr.tickInBeat == 16u) triSub = 2;

        if (triSub >= 0) {
            uint8_t sBar = static_cast<uint8_t>(beatInBar * 3u + static_cast<uint8_t>(triSub)); // 0..11
            stepDrumsTable(sBar, beatInBar, secIdx);
            if (!useOrigBass)  stepBassTable(qc, isSplitChord, sBar, beatInBar, secIdx);
            if (!useOrigChord) stepKeysTable(qc, isSplitChord, sBar, static_cast<uint8_t>(triSub), secIdx);
            if (triSub == 0)   stepPadTable(qc, isSplitChord, beatInBar, secIdx);
            g_arr.totalSteps++;
        }
    } else {
        uint8_t subTicks[4];
        getBeatSubTicks(sp, subTicks);
        int8_t subIdx = -1;
        for (int8_t i = 0; i < 4; i++) {
            if (g_arr.tickInBeat == subTicks[i]) { subIdx = i; break; }
        }
        if (subIdx >= 0) {
            uint8_t sBar = static_cast<uint8_t>(beatInBar * 4u + static_cast<uint8_t>(subIdx)); // 0..15
            stepDrumsTable(sBar, beatInBar, secIdx);
            if (!useOrigBass)  stepBassTable(qc, isSplitChord, sBar, beatInBar, secIdx);
            if (!useOrigChord) stepKeysTable(qc, isSplitChord, sBar, static_cast<uint8_t>(subIdx), secIdx);
            if (subIdx == 0)   stepPadTable(qc, isSplitChord, beatInBar, secIdx);
            g_arr.totalSteps++;
        }
    }

    // 4. 推進 Tick 與小節指標
    g_arr.tickInBeat++;
    if (g_arr.tickInBeat >= 24u) {
        g_arr.tickInBeat = 0;
        bool barDone = (beatInBar == 3u);

        if (isSpecialSec) {
            // Intro 與 Ending 使用獨立拍指標，完整保留歌曲 curQuarter 進度
            g_arr.specialBeatInBar = static_cast<uint8_t>((g_arr.specialBeatInBar + 1u) & 3u);
        } else if (g_song.totalQuarters > 0) {
            uint16_t nextQ = g_arr.curQuarter + 1u;
            if (g_arr.loopMode != arr::LOOP_OFF) {
                uint16_t endQ = std::min<uint16_t>(g_song.totalQuarters, g_arr.loopEndQ);
                if (nextQ >= endQ || nextQ < g_arr.loopStartQ) {
                    nextQ = (g_arr.loopStartQ < g_song.totalQuarters) ? g_arr.loopStartQ : 0u;
                }
            }
            if (nextQ >= g_song.totalQuarters) nextQ = 0;
            g_arr.curQuarter = nextQ;
        }

        if (barDone) {
            onBarBoundaryAdvance();
        }
    }
}

void startPlayback(bool withIntro) {
    if (g_arr.playing) return;
    g_arr.tickInBeat = 0;
    g_arr.totalSteps = 0;
    g_arr.arpStepCounter = 0;
    g_arr.specialBeatInBar = 0;
    g_arr.expectedSongPos = 0xFFFFu;
    g_arr.pendingSection = arr::SEC_NONE;
    g_arr.fillActive = false;
    g_arr.crashNextBeat1 = false;
    g_arr.lastPadAnchor = 66u;

    if (withIntro && g_song.hasIntroCue) {
        g_arr.curQuarter = g_song.introCueQ;
        if (g_song.totalQuarters > 0) {
            const auto& c0 = g_song.qCells[g_arr.curQuarter % g_song.totalQuarters];
            g_arr.curRole = c0.role;
            g_arr.curSection = g_arr.autoSection ? mainIdxToSection(c0.energy & 3u) : g_arr.manualMainSection;
        } else {
            g_arr.curSection = g_arr.manualMainSection;
        }
    } else if (withIntro) {
        g_arr.curQuarter = 0;
        g_arr.curSection = arr::SEC_INTRO;
        g_arr.specialBarIdx = 0;
        g_arr.specialBeatInBar = 0;
        g_arr.curRole = arr::ROLE_INTRO;
    } else {
        // 預設直接從當前小節起點進歌（按 Space 不強迫跑前奏）
        g_arr.curQuarter &= ~3u;
        if (g_song.totalQuarters > 0) {
            const auto& c0 = g_song.qCells[g_arr.curQuarter % g_song.totalQuarters];
            g_arr.curRole = c0.role;
            g_arr.curSection = g_arr.autoSection ? mainIdxToSection(c0.energy & 3u) : g_arr.manualMainSection;
        } else {
            g_arr.curSection = g_arr.manualMainSection;
        }
    }
    g_arr.fullBarFill = false;

    applySectionExpression(true);
    g_arr.playing = true;
    g_arr.nextTickUs = static_cast<uint64_t>(esp_timer_get_time());
    midiout::uartSend1(0xFA); // MIDI Start
}

void stopPlayback() {
    if (!g_arr.playing) return;
    g_arr.playing = false;
    g_arr.pendingSection = arr::SEC_NONE;
    g_arr.fillActive = false;
    g_arr.fullBarFill = false;
    g_arr.crashNextBeat1 = false;
    if (g_arr.curSection == arr::SEC_ENDING && g_arr.savedBpmBeforeEnding >= 40u) {
        g_arr.bpm = g_arr.savedBpmBeforeEnding;
    }
    if (g_song.totalQuarters > 0) {
        const auto& c0 = g_song.qCells[g_arr.curQuarter % g_song.totalQuarters];
        g_arr.curRole = c0.role;
        g_arr.curSection = g_arr.autoSection ? mainIdxToSection(c0.energy & 3u) : g_arr.manualMainSection;
    } else {
        g_arr.curSection = g_arr.manualMainSection;
    }
    midiout::uartSend1(0xFC); // MIDI Stop
    releaseAllArrangerTracks();
    resetBackingExpression();
    midiout::allNotesOff(arr::CH_KEYS);
    midiout::allNotesOff(arr::CH_BASS);
    midiout::allNotesOff(arr::CH_PAD);
    midiout::allNotesOff(arr::CH_SOLO);
    midiout::allNotesOff(arr::CH_DRUM);
}

uint16_t getEffectiveBpm() {
    uint16_t b = g_arr.bpm ? g_arr.bpm : 120u;
    if (g_arr.curSection == arr::SEC_ENDING) {
        uint8_t beat = g_arr.specialBeatInBar;
        uint16_t pct = 100u;
        if (g_arr.specialBarIdx == 1u) pct = static_cast<uint16_t>(95u - beat * 5u);
        else if (g_arr.specialBarIdx >= 2u) pct = 78u;
        b = static_cast<uint16_t>((static_cast<uint32_t>(b) * pct) / 100u);
    }
    return (b < 40u) ? 40u : b;
}

void updateScheduler() {
    if (!g_arr.playing) return;
    uint64_t nowUs = static_cast<uint64_t>(esp_timer_get_time());
    uint64_t usPerTick = 60000000ULL / (static_cast<uint64_t>(getEffectiveBpm()) * 24ULL);
    if (usPerTick < 5000ULL) usPerTick = 5000ULL;

    int catchup = 0;
    while (nowUs >= g_arr.nextTickUs && catchup < 4) {
        processOneTick();
        if (!g_arr.playing) break;
        g_arr.nextTickUs += usPerTick;
        catchup++;
    }
    if (nowUs > g_arr.nextTickUs + usPerTick * 4ULL) {
        g_arr.nextTickUs = nowUs + usPerTick;
    }
}

// ----------------------------------------------------------------------------
// 處理來自 SMK-37 Pro 的即時鍵盤、四推桿 (Ch1 CC64-67) 與打擊墊遙控 (Ch10)
// ----------------------------------------------------------------------------
void releaseHeldKeyboardNotes() {
    for (int p = 0; p < 128; p++) {
        if (g_arr.heldMfNote[p] > 0) {
            midiout::noteOff(midiout::g_mfChannel, g_arr.heldMfNote[p] - 1u);
            g_arr.heldMfNote[p] = 0;
        }
        if (g_arr.heldSamNote[p] > 0) {
            midiout::noteOff(arr::CH_SOLO, g_arr.heldSamNote[p] - 1u);
            g_arr.heldSamNote[p] = 0;
        }
        g_arr.heldLeftNotes[p] = false;
    }
    g_arr.leftCount = 0;
    midiout::cc(midiout::g_mfChannel, 64, 0);
    midiout::cc(arr::CH_SOLO, 64, 0);
}

void updateSplitChordFromLeftHand() {
    uint8_t pitches[8];
    uint8_t cnt = 0;
    for (int p = 0; p < g_arr.splitNote && cnt < 8; p++) {
        if (g_arr.heldLeftNotes[p]) pitches[cnt++] = static_cast<uint8_t>(p);
    }
    if (cnt == 0) return;

    arr::QuarterCell& sc = g_arr.splitChord;
    memset(&sc, 0, sizeof(sc));
    sc.isOnset = 1;
    sc.vel = 100;
    sc.energy = sectionToMainIdx(g_arr.curSection);

    if (cnt == 1) {
        uint8_t r = pitches[0] % 12u;
        sc.rootPc = r;
        sc.qual = arr::QUAL_MAJ;
        sc.bassNote = midiparse::shiftIntoBassRange(pitches[0]);
        sc.count = 3;
        sc.notes[0] = static_cast<uint8_t>(60u + r);
        sc.notes[1] = static_cast<uint8_t>(64u + r);
        sc.notes[2] = static_cast<uint8_t>(67u + r);
    } else {
        uint8_t rootPc = 0, qual = 0;
        midiparse::detectChordRootAndQual(pitches, cnt, pitches[0], rootPc, qual);
        sc.rootPc = rootPc;
        sc.qual = qual;
        sc.bassNote = midiparse::shiftIntoBassRange(pitches[0]);
        sc.count = std::min<uint8_t>(4u, cnt);
        for (uint8_t i = 0; i < sc.count; i++) sc.notes[i] = static_cast<uint8_t>(pitches[i] + 12u);
    }
    g_arr.splitChordValid = true;
}

void handleSmkPadNote(uint8_t note) {
    // 同時相容 MIDI 36..43 (C3=60制 C1..G1) 與 MIDI 24..31 (C4=60制 C1..G1)
    int8_t off = -1;
    if (note >= 36u && note <= 43u) off = static_cast<int8_t>(note - 36u);
    else if (note >= 24u && note <= 31u) off = static_cast<int8_t>(note - 24u);
    if (off < 0) return;

    switch (off) {
        case 0: // Pad 9 (C1): Intro + Start
            triggerIntroStart();
            setPadFeedback("PAD9: INTRO+START");
            break;
        case 1: // Pad 10 (C#1): Break
            requestBreak();
            setPadFeedback("PAD10: BREAK!");
            break;
        case 2: // Pad 11 (D1): Section / 4-Bar Loop
            cycleLoopMode(true);
            setPadFeedback(g_arr.loopMode == arr::LOOP_SECTION ? "PAD11: SEC LOOP"
                           : (g_arr.loopMode == arr::LOOP_4BARS ? "PAD11: 4BAR LOOP" : "PAD11: LOOP OFF"));
            break;
        case 3: // Pad 12 (D#1): Ending
            requestEnding();
            setPadFeedback("PAD12: ENDING");
            break;
        case 4: // Pad 1 (E1): Main A
            requestMainSection(0);
            setPadFeedback("PAD1: MAIN A");
            break;
        case 5: // Pad 2 (F1): Main B
            requestMainSection(1);
            setPadFeedback("PAD2: MAIN B");
            break;
        case 6: // Pad 3 (F#1): Main C
            requestMainSection(2);
            setPadFeedback("PAD3: MAIN C");
            break;
        case 7: // Pad 4 (G1): Main D
            requestMainSection(3);
            setPadFeedback("PAD4: MAIN D");
            break;
        default:
            break;
    }
}

void processLiveMidiInput() {
    arr::LiveMidiEvt evt;
    while (livein::g_queue && xQueueReceive(livein::g_queue, &evt, 0) == pdTRUE) {
        uint8_t cmd = evt.status & 0xF0u;
        uint8_t srcCh = evt.status & 0x0Fu; // 0=Ch1 .. 9=Ch10
        uint8_t p = evt.d1 & 0x7Fu;
        uint8_t v = evt.d2 & 0x7Fu;

        // 攔截 SMK-37 Pro Channel 10 打擊墊控制段落（不轉發至音源）
        if (midiout::g_padCtrlEnabled && srcCh == 9u && (cmd == 0x90u || cmd == 0x80u)) {
            if (cmd == 0x90u && v > 0) {
                handleSmkPadNote(p);
            }
            continue;
        }

        if (cmd == 0x90u && v > 0) {
            arr::formatMidiNoteName(p, g_arr.lastKeyDisp, sizeof(g_arr.lastKeyDisp));

            // SPLIT 模式左手區：即時和弦驅動伴奏
            if (g_arr.routeMode == arr::ROUTE_SPLIT && p < g_arr.splitNote) {
                if (!g_arr.heldLeftNotes[p]) {
                    g_arr.heldLeftNotes[p] = true;
                    g_arr.leftCount++;
                }
                updateSplitChordFromLeftHand();
                if (!g_arr.playing) startPlayback(false);
                continue;
            }

            int playPitch = static_cast<int>(p) + (g_arr.kbdFollowTranspose ? g_arr.transpose : 0);
            if (playPitch < 0) playPitch = 0;
            if (playPitch > 127) playPitch = 127;
            uint8_t outP = static_cast<uint8_t>(playPitch);

            if (g_arr.routeMode == arr::ROUTE_FULL_BAND || g_arr.routeMode == arr::ROUTE_MF_ONLY ||
                g_arr.routeMode == arr::ROUTE_LAYER || g_arr.routeMode == arr::ROUTE_SPLIT) {
                if (g_arr.heldMfNote[p] > 0) midiout::noteOff(midiout::g_mfChannel, g_arr.heldMfNote[p] - 1u);
                midiout::noteOn(midiout::g_mfChannel, outP, v);
                g_arr.heldMfNote[p] = outP + 1u;
            }
            if (g_arr.routeMode == arr::ROUTE_SAM_SOLO || g_arr.routeMode == arr::ROUTE_LAYER) {
                if (g_arr.heldSamNote[p] > 0) midiout::noteOff(arr::CH_SOLO, g_arr.heldSamNote[p] - 1u);
                midiout::noteOn(arr::CH_SOLO, outP, v);
                g_arr.heldSamNote[p] = outP + 1u;
            }
        } else if (cmd == 0x80u || (cmd == 0x90u && v == 0)) {
            if (g_arr.heldLeftNotes[p]) {
                g_arr.heldLeftNotes[p] = false;
                if (g_arr.leftCount > 0) g_arr.leftCount--;
            }
            if (g_arr.heldMfNote[p] > 0) {
                midiout::noteOff(midiout::g_mfChannel, g_arr.heldMfNote[p] - 1u);
                g_arr.heldMfNote[p] = 0;
            }
            if (g_arr.heldSamNote[p] > 0) {
                midiout::noteOff(arr::CH_SOLO, g_arr.heldSamNote[p] - 1u);
                g_arr.heldSamNote[p] = 0;
            }
        } else if (cmd == 0xB0u) {
            // SMK-37 Pro 四根推桿 (Ch 1: CC 64..67) 即時控制 SAM2695 四軌音量，不轉發給 MicroFreak
            // 日後若外接實體延音踏板並將鍵盤設為 Ch 2 (srcCh == 1)，Ch 2 的 CC 64 會正常作為 Sustain 轉發
            if (midiout::g_faderCcEnabled && srcCh == 0u && p >= 64u && p <= 67u) {
                uint8_t trkIdx = static_cast<uint8_t>(p - 64u);
                midiout::setTrackFader(trkIdx, v);
                g_arr.lastFaderIdx = trkIdx;
                g_arr.lastFaderVal = v;
                g_arr.lastFaderMs = millis() + 1500u;
                continue;
            }
            if (p == 7u) continue;
            if (g_arr.routeMode != arr::ROUTE_SAM_SOLO) midiout::cc(midiout::g_mfChannel, p, v);
            if (g_arr.routeMode == arr::ROUTE_SAM_SOLO || g_arr.routeMode == arr::ROUTE_LAYER) {
                midiout::cc(arr::CH_SOLO, p, v);
            }
        } else if (cmd == 0xE0u) {
            if (g_arr.routeMode != arr::ROUTE_SAM_SOLO) midiout::pitchBend(midiout::g_mfChannel, p, v);
            if (g_arr.routeMode == arr::ROUTE_SAM_SOLO || g_arr.routeMode == arr::ROUTE_LAYER) {
                midiout::pitchBend(arr::CH_SOLO, p, v);
            }
        } else if (cmd == 0xD0u) {
            if (g_arr.routeMode != arr::ROUTE_SAM_SOLO) midiout::channelPressure(midiout::g_mfChannel, p);
        }
    }
}

void engineTaskFn(void* arg) {
    (void)arg;
    for (;;) {
        lock();
        processLiveMidiInput();
        updateScheduler();
        unlock();
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void startEngineTask() {
    if (!g_engineMutex) g_engineMutex = xSemaphoreCreateMutex();
    if (!g_engineTaskHandle) {
        xTaskCreatePinnedToCore(engineTaskFn, "arr_eng", 4096, nullptr, 4, &g_engineTaskHandle, 1);
    }
}

} // namespace engine

// ============================================================================
// 【模組 7】UI 雙緩衝舞台渲染與鍵盤控制 (嚴格執行 `;` 升調 / `.` 降調)
// ============================================================================
namespace ui {

constexpr uint16_t COL_BG     = 0x0841;
constexpr uint16_t COL_SURF   = 0x18C3;
constexpr uint16_t COL_RAISE  = 0x2965;
constexpr uint16_t COL_TEXT   = 0xFFDF;
constexpr uint16_t COL_DIM    = 0x9CF3;
constexpr uint16_t COL_ACCENT = 0xFDA0;
constexpr uint16_t COL_CYAN   = 0x365F;
constexpr uint16_t COL_GREEN  = 0x2616;
constexpr uint16_t COL_RED    = 0xF9A6;
constexpr uint16_t COL_YELLOW = 0xFE80;

enum ActiveTab : uint8_t { TAB_LIVE = 0, TAB_FILES = 1, TAB_SETUP = 2 };

M5Canvas canvas(&M5Cardputer.Display);
Preferences prefs;
uint8_t baseRotation = 1;
bool rot180 = false;

ActiveTab tab = TAB_LIVE;
arr::MidiFileEntry fileList[storage::MAX_LIST_FILES];
size_t fileCount = 0;
int fileSel = 0;
int fileScroll = 0;
int setupRow = 0;
int setupScroll = 0;
constexpr int SETUP_ROW_COUNT = 12;

bool g_uiDirty = true;
bool styleMenuOpen = false;
bool styleMenuSimple = true;
int styleMenuSel = 0;
int styleMenuScroll = 0;

char statusBanner[48] = "Ready - Press [Space] to Play";
uint32_t statusUntilMs = 0;
bool statusIsErr = false;

bool prevChars[128] = {false};
bool prevEnter = false, prevDel = false, prevTab = false;
bool prevFnUp = false, prevFnDown = false, prevFnLeft = false, prevFnRight = false, prevFnEsc = false;

void setStatus(const char* msg, bool err = false, uint32_t durMs = 3000u) {
    snprintf(statusBanner, sizeof(statusBanner), "%s", msg ? msg : "");
    statusIsErr = err;
    statusUntilMs = millis() + durMs;
    g_uiDirty = true;
}

void savePrefs() {
    if (!prefs.begin("live-arr", false)) return;
    prefs.putBool("rot180", rot180);
    prefs.putBool("swapPins", midiout::g_swapPins);
    prefs.putUChar("mfCh", midiout::g_mfChannel);
    prefs.putUChar("soloIdx", engine::g_arr.soloPatchIdx);
    prefs.putUChar("splitNote", engine::g_arr.splitNote);
    prefs.putBool("kbdTr", engine::g_arr.kbdFollowTranspose);
    prefs.putUChar("accVol", midiout::g_accompVolPct);
    prefs.putBool("faderCc", midiout::g_faderCcEnabled);
    prefs.putBool("padCtrl", midiout::g_padCtrlEnabled);
    prefs.putUChar("spkVol", spksynth::getVolumePct());
    prefs.putUChar("style", static_cast<uint8_t>(engine::g_arr.style));
    prefs.putBool("autoSty", engine::g_arr.autoStyle);
    prefs.end();
}

void loadPrefs() {
    if (!prefs.begin("live-arr", true)) return;
    rot180 = prefs.getBool("rot180", false);
    midiout::g_swapPins = prefs.getBool("swapPins", false);
    uint8_t mf = prefs.getUChar("mfCh", 15);
    if (mf >= 4 && mf <= 15 && mf != arr::CH_DRUM) midiout::g_mfChannel = mf;
    uint8_t sp = prefs.getUChar("soloIdx", 1);
    if (sp < arr::SOLO_PATCH_COUNT) engine::g_arr.soloPatchIdx = sp;
    uint8_t sn = prefs.getUChar("splitNote", 60);
    if (sn >= 36 && sn <= 84) engine::g_arr.splitNote = sn;
    engine::g_arr.kbdFollowTranspose = prefs.getBool("kbdTr", false);
    uint8_t av = prefs.getUChar("accVol", 100);
    if (av >= 20 && av <= 120) midiout::g_accompVolPct = av;
    midiout::g_faderCcEnabled = prefs.getBool("faderCc", true);
    midiout::g_padCtrlEnabled = prefs.getBool("padCtrl", true);
    uint8_t sv = prefs.getUChar("spkVol", 85);
    if (sv >= 25 && sv <= 100) spksynth::setVolumePct(sv);
    uint8_t st = prefs.getUChar("style", static_cast<uint8_t>(arr::STYLE_CITY_POP));
    if (st < arr::STYLE_COUNT) engine::g_arr.style = static_cast<arr::AccompStyle>(st);
    engine::g_arr.autoStyle = prefs.getBool("autoSty", true);
    prefs.end();
}

void togglePracticeSpeaker() {
    bool en = !spksynth::isEnabled();
    bool playing = engine::g_arr.playing;
    spksynth::setEnabled(en, en && !playing);
    char msg[44];
    if (en) {
        snprintf(msg, sizeof(msg), "Practice Spk: ON (%u%%) [Fn+P Vol]",
                 static_cast<unsigned>(spksynth::getVolumePct()));
    } else {
        snprintf(msg, sizeof(msg), "Practice Spk: OFF (Stage MIDI)");
    }
    setStatus(msg);
}

void cyclePracticeSpeakerVol() {
    bool playing = engine::g_arr.playing;
    uint8_t vp = spksynth::cycleVolumePreset(!playing);
    savePrefs();
    char msg[44];
    snprintf(msg, sizeof(msg), "Practice Spk: ON (%u%%)", static_cast<unsigned>(vp));
    setStatus(msg);
}

void toggleGuideMelodyMute() {
    if (engine::g_song.trkEvtCount[arr::SONG_TRK_MELODY] == 0) {
        engine::silenceGuideMelody();
        setStatus("No Melody Track in MIDI");
    } else {
        if (engine::g_arr.guideMelodyOn) {
            engine::silenceGuideMelody();
            setStatus("5:Melody (Ch4): MUTED");
        } else {
            engine::g_arr.guideMelodyOn = true;
            setStatus("5:Melody (Ch4): ON");
        }
    }
}

void applyRotation() {
    uint8_t r = rot180 ? static_cast<uint8_t>((baseRotation + 2u) % 4u) : baseRotation;
    M5Cardputer.Display.setRotation(r);
}

void loadSelectedSong(int idx) {
    if (idx < 0 || idx >= static_cast<int>(fileCount)) return;
    engine::lock();
    bool wasPlaying = engine::g_arr.playing;
    if (wasPlaying) engine::stopPlayback();

    const arr::MidiFileEntry& e = fileList[idx];
    if (e.isDemo) {
        midiparse::loadDemoSong(e.demoIdx, engine::g_song);
        engine::g_arr.bpm = engine::g_song.bpm;
        engine::g_arr.curQuarter = 0;
        engine::g_arr.specialBeatInBar = 0;
        engine::g_arr.arpStepCounter = 0;
        engine::g_arr.loopMode = arr::LOOP_OFF;
        engine::g_arr.useSongTracks = false;
        engine::g_arr.expectedSongPos = 0xFFFFu;
        engine::g_arr.splitChordValid = false;
        engine::g_arr.pendingSection = arr::SEC_NONE;
        engine::g_arr.fillActive = false;
        engine::g_arr.fullBarFill = false;
        engine::g_arr.lastPadAnchor = 66u;
        engine::g_arr.curRole = engine::g_song.qCells[0].role;
        engine::g_arr.curSection = engine::g_arr.autoSection
            ? engine::mainIdxToSection(engine::g_song.qCells[0].energy & 3u)
            : engine::g_arr.manualMainSection;
        bool autoSwitched = false;
        arr::AccompStyle detStyle = engine::g_arr.style;
        if (engine::g_arr.autoStyle && engine::g_song.hasSuggestedStyle) {
            engine::g_arr.style = engine::g_song.suggestedStyle;
            detStyle = engine::g_arr.style;
            midiout::applyStyleAndPatches(engine::g_arr.style, engine::g_arr.soloPatchIdx);
            autoSwitched = true;
        }
        engine::resetBackingExpression();
        engine::applyRouteModeBackingMix();
        engine::unlock();
        if (autoSwitched) {
            char msg[44];
            snprintf(msg, sizeof(msg), "Demo -> %s (AUTO)", arr::STYLE_PATCHES[detStyle].shortTag);
            setStatus(msg);
        } else {
            setStatus("Loaded Demo Song");
        }
        tab = TAB_LIVE;
    } else {
        engine::unlock();
        livein::pauseBleScanForLoad();
        spksynth::pauseForSdLoad();
        setStatus("Parsing MIDI...");
        // 立刻重繪提示（未持引擎鎖以免阻塞 SPI）
        canvas.fillRect(20, 52, 200, 30, COL_RAISE);
        canvas.drawRect(20, 52, 200, 30, COL_ACCENT);
        canvas.setTextColor(COL_TEXT, COL_RAISE);
        canvas.setTextSize(1);
        canvas.drawString("Parsing MIDI on SD...", 48, 63);
        canvas.pushSprite(0, 0);

        char err[48] = {0};
        engine::lock();
        bool ok = midiparse::loadMidiFile(e.path, engine::g_song, err, sizeof(err));
        if (ok) {
            bool hasOrigBC = (!engine::g_song.isChordify) &&
                             (engine::g_song.trkEvtCount[arr::SONG_TRK_BASS] > 0 ||
                              engine::g_song.trkEvtCount[arr::SONG_TRK_CHORD] > 0);
            bool hasMel = (!engine::g_song.isChordify) &&
                          (engine::g_song.trkEvtCount[arr::SONG_TRK_MELODY] > 0);
            engine::g_arr.bpm = engine::g_song.bpm;
            engine::g_arr.curQuarter = 0;
            engine::g_arr.specialBeatInBar = 0;
            engine::g_arr.arpStepCounter = 0;
            engine::g_arr.loopMode = arr::LOOP_OFF;
            engine::g_arr.useSongTracks = hasOrigBC;
            engine::g_arr.expectedSongPos = 0xFFFFu;
            engine::g_arr.splitChordValid = false;
            engine::g_arr.pendingSection = arr::SEC_NONE;
            engine::g_arr.fillActive = false;
            engine::g_arr.fullBarFill = false;
            engine::g_arr.lastPadAnchor = 66u;
            engine::g_arr.curRole = engine::g_song.qCells[0].role;
            engine::g_arr.curSection = engine::g_arr.autoSection
                ? engine::mainIdxToSection(engine::g_song.qCells[0].energy & 3u)
                : engine::g_arr.manualMainSection;
            bool autoSwitched = false;
            arr::AccompStyle detStyle = engine::g_arr.style;
            char detReason[10] = {0};
            if (engine::g_arr.autoStyle && engine::g_song.hasSuggestedStyle) {
                engine::g_arr.style = engine::g_song.suggestedStyle;
                detStyle = engine::g_arr.style;
                snprintf(detReason, sizeof(detReason), "%s", engine::g_song.styleReason);
                midiout::applyStyleAndPatches(engine::g_arr.style, engine::g_arr.soloPatchIdx);
                autoSwitched = true;
            }
            engine::resetBackingExpression();
            engine::applyRouteModeBackingMix();
            uint16_t bars = engine::g_song.totalBars;
            uint16_t bpm = engine::g_arr.bpm;
            bool isChdfy = engine::g_song.isChordify;
            bool isLbl = (engine::g_song.chordSrc == arr::CHORD_SRC_LABEL);
            engine::unlock();
            spksynth::resumeAfterSdLoad();

            char msg[48];
            if (autoSwitched) {
                snprintf(msg, sizeof(msg), "%s %uB @%u -> %s (%s)",
                         isChdfy ? "CHD" : "APP",
                         static_cast<unsigned>(bars), static_cast<unsigned>(bpm),
                         arr::STYLE_PATCHES[detStyle].shortTag,
                         detReason[0] ? detReason : "AUTO");
            } else if (isChdfy) {
                snprintf(msg, sizeof(msg), "CHORDIFY %uB @%u (Style)",
                         static_cast<unsigned>(bars), static_cast<unsigned>(bpm));
            } else {
                snprintf(msg, sizeof(msg), "APP %uB @%u (%s%s%s)",
                         static_cast<unsigned>(bars), static_cast<unsigned>(bpm),
                         isLbl ? "Lbl" : "NTT",
                         hasOrigBC ? "+BC" : "",
                         hasMel ? "+Mel" : "");
            }
            setStatus(msg, false, 4000u);
            tab = TAB_LIVE;
        } else {
            engine::unlock();
            spksynth::resumeAfterSdLoad();
            setStatus(err[0] ? err : "MIDI Parse Failed", true);
        }
    }
}

void stepSetupRow(int dir) {
    if (setupRow == 0) {
        // 切換輸入源：BLE MIDI <-> USB HOST
        if (engine::g_arr.inputSrc == arr::IN_BLE_MIDI) {
            livein::disconnectBle();
            engine::g_arr.inputSrc = arr::IN_USB_HOST;
            livein::startUsbHost();
            setStatus("Input: USB Host Mode");
        } else {
            engine::g_arr.inputSrc = arr::IN_BLE_MIDI;
            livein::startBleScan();
            setStatus("Input: BLE MIDI Scanning");
        }
    } else if (setupRow == 1) {
        // MicroFreak Channel: Ch 5..16 (跳過 Ch 10 Drum)
        int ch = static_cast<int>(midiout::g_mfChannel);
        for (int s = 0; s < 12; s++) {
            ch += dir;
            if (ch > 15) ch = 4;
            if (ch < 4) ch = 15;
            if (ch != arr::CH_DRUM) break;
        }
        engine::releaseHeldKeyboardNotes();
        midiout::g_mfChannel = static_cast<uint8_t>(ch);
        midiout::applyChannelIsolation();
        savePrefs();
    } else if (setupRow == 2) {
        // SAM Solo Patch (Ch 4)
        int idx = static_cast<int>(engine::g_arr.soloPatchIdx) + dir;
        if (idx < 0) idx = arr::SOLO_PATCH_COUNT - 1;
        if (idx >= static_cast<int>(arr::SOLO_PATCH_COUNT)) idx = 0;
        engine::g_arr.soloPatchIdx = static_cast<uint8_t>(idx);
        midiout::applyStyleAndPatches(engine::g_arr.style, engine::g_arr.soloPatchIdx);
        savePrefs();
    } else if (setupRow == 3) {
        // Split Note (36..84)
        int sn = static_cast<int>(engine::g_arr.splitNote) + dir;
        if (sn < 36) sn = 36;
        if (sn > 84) sn = 84;
        engine::g_arr.splitNote = static_cast<uint8_t>(sn);
        savePrefs();
    } else if (setupRow == 4) {
        // Kbd Follow Transpose
        engine::g_arr.kbdFollowTranspose = !engine::g_arr.kbdFollowTranspose;
        savePrefs();
    } else if (setupRow == 5) {
        // Accomp Master Vol (20..120%)
        int v = static_cast<int>(midiout::g_accompVolPct) + dir * 10;
        if (v < 20) v = 20;
        if (v > 120) v = 120;
        midiout::g_accompVolPct = static_cast<uint8_t>(v);
        midiout::applyStyleAndPatches(engine::g_arr.style, engine::g_arr.soloPatchIdx);
        savePrefs();
    } else if (setupRow == 6) {
        // 內置喇叭練習模式 (OFF -> 40% -> 65% -> 85% -> 100%)
        int curState = 0;
        if (spksynth::isEnabled()) {
            uint8_t vp = spksynth::getVolumePct();
            if (vp <= 45u) curState = 1;
            else if (vp <= 70u) curState = 2;
            else if (vp <= 90u) curState = 3;
            else curState = 4;
        }
        int nextState = (curState + dir + 5) % 5;
        if (nextState == 0) {
            spksynth::setEnabled(false, false);
            setStatus("Practice Spk: OFF");
        } else {
            uint8_t vp = spksynth::VOL_PRESETS[nextState - 1];
            spksynth::setVolumePct(vp);
            spksynth::setEnabled(true, !engine::g_arr.playing);
            savePrefs();
            char msg[36];
            snprintf(msg, sizeof(msg), "Practice Spk: ON (%u%%)", static_cast<unsigned>(vp));
            setStatus(msg);
        }
    } else if (setupRow == 7) {
        // Swap Grove RX/TX
        midiout::begin(!midiout::g_swapPins, engine::g_arr.style, engine::g_arr.soloPatchIdx);
        savePrefs();
        setStatus(midiout::g_swapPins ? "Grove: TX=G1 RX=G2" : "Grove: TX=G2 RX=G1");
    } else if (setupRow == 8) {
        // Ch1 CC64-67 推桿混音開關
        midiout::g_faderCcEnabled = !midiout::g_faderCcEnabled;
        if (!midiout::g_faderCcEnabled) {
            midiout::resetFaderOverrides();
            midiout::applyStyleAndPatches(engine::g_arr.style, engine::g_arr.soloPatchIdx);
        }
        savePrefs();
        setStatus(midiout::g_faderCcEnabled ? "Faders: Ch1 CC64-67" : "Faders: OFF");
    } else if (setupRow == 9) {
        // Ch10 打擊墊段落遙控開關
        midiout::g_padCtrlEnabled = !midiout::g_padCtrlEnabled;
        savePrefs();
        setStatus(midiout::g_padCtrlEnabled ? "SMK Pads: Ch10 ON" : "SMK Pads: OFF");
    } else if (setupRow == 10) {
        // 載入 MIDI 自動偵測曲風開關
        engine::g_arr.autoStyle = !engine::g_arr.autoStyle;
        savePrefs();
        setStatus(engine::g_arr.autoStyle ? "Auto Style: ON (Detect MIDI)" : "Auto Style: OFF (Manual)");
    } else if (setupRow == 11) {
        // 唯讀歌曲診斷資訊，按方向鍵顯示詳細音符數與推薦曲風
        char msg[48];
        snprintf(msg, sizeof(msg), "B:%u C:%u M:%u %u/%u %s",
                 static_cast<unsigned>(engine::g_song.trkEvtCount[arr::SONG_TRK_BASS]),
                 static_cast<unsigned>(engine::g_song.trkEvtCount[arr::SONG_TRK_CHORD]),
                 static_cast<unsigned>(engine::g_song.trkEvtCount[arr::SONG_TRK_MELODY]),
                 static_cast<unsigned>(engine::g_song.timeSigNum),
                 static_cast<unsigned>(engine::g_song.timeSigDen),
                 engine::g_song.hasSuggestedStyle ? arr::STYLE_PATCHES[engine::g_song.suggestedStyle].shortTag : "--");
        setStatus(msg);
    }
}

void triggerTestNotes() {
    // 同時對 SAM2695 (Ch 1 + Drum) 與 MicroFreak (Ch 16) 送出短測試音（練習模式開啟時亦從喇叭發聲）
    midiout::noteOn(arr::CH_DRUM, stylegen::GM_KICK, 110);
    midiout::noteOn(arr::CH_KEYS, 60, 100);
    midiout::noteOn(midiout::g_mfChannel, 60, 100);
    delay(180);
    midiout::noteOff(arr::CH_KEYS, 60);
    midiout::noteOff(midiout::g_mfChannel, 60);
    setStatus(spksynth::isEnabled() ? "Test Note (SAM+MF+SPK)" : "Sent Test Note (SAM + MF)");
}

inline int styleMenuCount() {
    return styleMenuSimple ? static_cast<int>(arr::QUICK_STYLE_COUNT) : static_cast<int>(arr::STYLE_COUNT);
}

inline arr::AccompStyle styleAtMenuIndex(int idx) {
    if (styleMenuSimple) {
        if (idx < 0 || idx >= static_cast<int>(arr::QUICK_STYLE_COUNT)) return arr::STYLE_CITY_POP;
        return arr::QUICK_STYLES[idx];
    }
    if (idx < 0 || idx >= static_cast<int>(arr::STYLE_COUNT)) return arr::STYLE_CITY_POP;
    return static_cast<arr::AccompStyle>(idx);
}

struct EngineGuard {
    bool locked;
    explicit EngineGuard(bool acquire = true) : locked(acquire) {
        if (locked) engine::lock();
    }
    void release() {
        if (locked) {
            engine::unlock();
            locked = false;
        }
    }
    ~EngineGuard() { release(); }
};

void handleKey(char c, bool fn, bool trigEnter, bool trigDel, bool trigTab,
               bool fnUp, bool fnDown, bool fnLeft, bool fnRight, bool fnEsc) {
    char upC = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    g_uiDirty = true;

    // 全域分頁切換：Tab / ` / Fn+, / Fn+/
    if (trigTab || c == '`' || fnLeft || fnRight) {
        styleMenuOpen = false;
        int dir = fnLeft ? 2 : 1;
        tab = static_cast<ActiveTab>((static_cast<int>(tab) + dir) % 3);
        return;
    }

    EngineGuard engGuard(true);

    // 全域播放／停止：Space（預設直接從當前小節進歌，不跑前奏）
    if (c == ' ') {
        if (engine::g_arr.playing) engine::stopPlayback();
        else engine::startPlayback(false);
        return;
    }

    // 全域旋轉螢幕：O
    if (upC == 'O') {
        rot180 = !rot180;
        engGuard.release();
        applyRotation();
        savePrefs();
        setStatus(rot180 ? "Screen Rotated 180" : "Screen Normal");
        return;
    }

    // 全域 BLE 重連掃描：C
    if (upC == 'C') {
        engine::g_arr.inputSrc = arr::IN_BLE_MIDI;
        engGuard.release();
        livein::startBleScan();
        setStatus("Scanning BLE SMK-37...");
        return;
    }

    // 全域手動啟用 USB Host：H
    if (upC == 'H') {
        engine::g_arr.inputSrc = arr::IN_USB_HOST;
        engGuard.release();
        livein::disconnectBle();
        livein::startUsbHost();
        setStatus("Switched to USB Host");
        return;
    }

    // ========================================================
    // 分頁 1：LIVE 舞台主畫面（嚴格遵循 `;` 升調、`.` 降調）
    // ========================================================
    if (tab == TAB_LIVE) {
        // Style Menu 互動選單模式 (預設精選 6 款，按 A/M 切換全部 14 款)
        if (styleMenuOpen) {
            constexpr int MENU_VIS = 6;
            int cnt = styleMenuCount();
            if (upC == 'A' || upC == 'M') {
                styleMenuSimple = !styleMenuSimple;
                int newCnt = styleMenuCount();
                styleMenuSel = 0;
                for (int k = 0; k < newCnt; k++) {
                    if (styleAtMenuIndex(k) == engine::g_arr.style) {
                        styleMenuSel = k;
                        break;
                    }
                }
                styleMenuScroll = std::max(0, styleMenuSel - 2);
                if (styleMenuScroll > newCnt - MENU_VIS) styleMenuScroll = std::max(0, newCnt - MENU_VIS);
                return;
            }
            if (fnUp || c == ';' || upC == 'W') {
                styleMenuSel = (styleMenuSel - 1 + cnt) % cnt;
                if (styleMenuSel < styleMenuScroll) styleMenuScroll = styleMenuSel;
                if (styleMenuSel >= styleMenuScroll + MENU_VIS) styleMenuScroll = styleMenuSel - (MENU_VIS - 1);
                return;
            }
            if (fnDown || c == '.' || upC == 'S') {
                if (upC == 'S' && !fnDown && c != '.') {
                    // 再按一次 S 關閉選單
                    styleMenuOpen = false;
                    return;
                }
                styleMenuSel = (styleMenuSel + 1) % cnt;
                if (styleMenuSel < styleMenuScroll) styleMenuScroll = styleMenuSel;
                if (styleMenuSel >= styleMenuScroll + MENU_VIS) styleMenuScroll = styleMenuSel - (MENU_VIS - 1);
                return;
            }
            if (c == ',') {
                styleMenuSel -= MENU_VIS;
                if (styleMenuSel < 0) styleMenuSel = 0;
                styleMenuScroll = styleMenuSel;
                return;
            }
            if (c == '/') {
                styleMenuSel += MENU_VIS;
                if (styleMenuSel >= cnt) styleMenuSel = cnt - 1;
                if (styleMenuSel >= styleMenuScroll + MENU_VIS) styleMenuScroll = std::max(0, styleMenuSel - (MENU_VIS - 1));
                return;
            }
            if (trigEnter) {
                arr::AccompStyle chosen = styleAtMenuIndex(styleMenuSel);
                engine::g_arr.style = chosen;
                midiout::applyStyleAndPatches(engine::g_arr.style, engine::g_arr.soloPatchIdx);
                styleMenuOpen = false;
                engGuard.release();
                savePrefs();
                char msg[40];
                snprintf(msg, sizeof(msg), "Style: %s", arr::STYLE_PATCHES[chosen].name);
                setStatus(msg);
                return;
            }
            if (trigDel || fnEsc) {
                styleMenuOpen = false;
                return;
            }
            return;
        }

        if (trigEnter) {
            if (engine::g_arr.playing) engine::stopPlayback();
            else engine::startPlayback(false);
            return;
        }
        // 使用者微調指定：; 鍵升調 (+1)，. 鍵降調 (-1)
        if (c == ';') {
            if (engine::g_arr.transpose < 12) engine::g_arr.transpose++;
            char msg[32];
            snprintf(msg, sizeof(msg), "Transpose: %+d", static_cast<int>(engine::g_arr.transpose));
            setStatus(msg);
            return;
        }
        if (c == '.') {
            if (engine::g_arr.transpose > -12) engine::g_arr.transpose--;
            char msg[32];
            snprintf(msg, sizeof(msg), "Transpose: %+d", static_cast<int>(engine::g_arr.transpose));
            setStatus(msg);
            return;
        }
        if (c == '0') {
            engine::g_arr.transpose = 0;
            setStatus("Transpose Reset: 0");
            return;
        }
        // , 與 /：跳至上／下一段落 Marker（無 Marker 時跳 +-4 小節）
        if (c == ',') {
            char msg[40] = {0};
            engine::jumpSectionOrBars(-1, msg, sizeof(msg));
            if (msg[0]) setStatus(msg);
            return;
        }
        if (c == '/') {
            char msg[40] = {0};
            engine::jumpSectionOrBars(1, msg, sizeof(msg));
            if (msg[0]) setStatus(msg);
            return;
        }
        // BPM 調整：- / = （單按 +-1 精準微調，按住 Fn 則 +-5）
        if (c == '-' || c == '_') {
            int step = fn ? 5 : 1;
            int nb = static_cast<int>(engine::g_arr.bpm) - step;
            engine::g_arr.bpm = static_cast<uint16_t>(nb < 40 ? 40 : nb);
            return;
        }
        if (c == '=' || c == '+') {
            int step = fn ? 5 : 1;
            int nb = static_cast<int>(engine::g_arr.bpm) + step;
            engine::g_arr.bpm = static_cast<uint16_t>(nb > 240 ? 240 : nb);
            return;
        }
        // 分軌靜音開關 1:Drum, 2:Bass, 3:Keys, 4:Pad
        if (c == '1') {
            engine::g_arr.muteDrum = !engine::g_arr.muteDrum;
            if (engine::g_arr.muteDrum) midiout::allNotesOff(arr::CH_DRUM);
            return;
        }
        if (c == '2') {
            engine::g_arr.muteBass = !engine::g_arr.muteBass;
            if (engine::g_arr.muteBass) {
                engine::releaseTrack(arr::CH_BASS, engine::g_arr.actBass);
                engine::releasePolyPool(arr::CH_BASS, engine::g_arr.polyBass);
                midiout::allNotesOff(arr::CH_BASS);
            }
            return;
        }
        if (c == '3') {
            engine::g_arr.muteKeys = !engine::g_arr.muteKeys;
            if (engine::g_arr.muteKeys) {
                engine::releaseTrack(arr::CH_KEYS, engine::g_arr.actKeys);
                engine::releasePolyPool(arr::CH_KEYS, engine::g_arr.polyChord);
                midiout::allNotesOff(arr::CH_KEYS);
            }
            return;
        }
        if (c == '4') {
            engine::g_arr.mutePad = !engine::g_arr.mutePad;
            if (engine::g_arr.mutePad) {
                engine::releaseTrack(arr::CH_PAD, engine::g_arr.actPad);
                midiout::allNotesOff(arr::CH_PAD);
            }
            return;
        }
        // Fn+5: 靜音／開啟 5:Melody (Ch4)；單按 5..8: Genos2 Main A / B / C / D；9: 切回 AUTO 自動曲式
        if (fn && c == '5') {
            toggleGuideMelodyMute();
            return;
        }
        if (c >= '5' && c <= '8') {
            engine::requestMainSection(static_cast<uint8_t>(c - '5'));
            return;
        }
        if (c == '9') {
            engine::requestAutoSection();
            return;
        }
        // P: 一鍵切換內置喇叭練習模式；Fn+P: 切換練習喇叭音量 (40/65/85/100%)
        if (upC == 'P') {
            engGuard.release();
            if (fn) cyclePracticeSpeakerVol();
            else togglePracticeSpeaker();
            return;
        }
        // S: 開啟 Style Menu（預設精選 6 款實用鼓組）
        if (upC == 'S') {
            styleMenuOpen = true;
            int foundSimple = -1;
            for (int k = 0; k < static_cast<int>(arr::QUICK_STYLE_COUNT); k++) {
                if (arr::QUICK_STYLES[k] == engine::g_arr.style) {
                    foundSimple = k;
                    break;
                }
            }
            if (foundSimple >= 0) {
                styleMenuSimple = true;
                styleMenuSel = foundSimple;
                styleMenuScroll = 0;
            } else {
                styleMenuSimple = false;
                styleMenuSel = static_cast<int>(engine::g_arr.style);
                styleMenuScroll = std::max(0, styleMenuSel - 2);
                if (styleMenuScroll > arr::STYLE_COUNT - 6) styleMenuScroll = arr::STYLE_COUNT - 6;
            }
            return;
        }
        // G: 一鍵開關 Ch 4 導唱旋律軌 (5:Melody)
        if (upC == 'G') {
            toggleGuideMelodyMute();
            return;
        }
        // V: 切換 原曲 Bass+Chord+曲風鼓 / 全曲風生成
        if (upC == 'V') {
            if (engine::g_song.trkEvtCount[arr::SONG_TRK_BASS] == 0 &&
                engine::g_song.trkEvtCount[arr::SONG_TRK_CHORD] == 0) {
                setStatus("No Orig Bass/Chord Track");
            } else {
                engine::g_arr.useSongTracks = !engine::g_arr.useSongTracks;
                engine::releaseAllArrangerTracks();
                setStatus(engine::g_arr.useSongTracks ? "Accomp: ORIG B+C + StyleDrum" : "Accomp: FULL STYLE GEN");
            }
            return;
        }
        // D: 切換 Keys 模式 (AUTO, 1/16, 1/8, 1/4, COMP)
        if (upC == 'D') {
            engine::g_arr.keysMode = static_cast<arr::KeysMode>((engine::g_arr.keysMode + 1u) % arr::KEYS_MODE_COUNT);
            return;
        }
        // M: 切換 Arp Shape
        if (upC == 'M') {
            engine::g_arr.arpShape = static_cast<arr::ArpShape>((engine::g_arr.arpShape + 1u) % arr::ARP_SHAPE_COUNT);
            return;
        }
        // T: 切換 全編制(FULL BAND) ↔ Solo 伴奏模式 (MF ONLY / SAM SOLO / LAYER / SPLIT)
        if (upC == 'T') {
            engine::releaseHeldKeyboardNotes();
            engine::g_arr.splitChordValid = false;
            engine::g_arr.routeMode = static_cast<arr::KeyRouteMode>((engine::g_arr.routeMode + 1u) % arr::ROUTE_COUNT);
            engine::applyRouteModeBackingMix();
            char msg[44];
            if (engine::g_arr.routeMode == arr::ROUTE_FULL_BAND) {
                snprintf(msg, sizeof(msg), "Mode: FULL BAND (All+Mel)");
            } else {
                snprintf(msg, sizeof(msg), "Solo: %s (Drum+Bass+Pad)", arr::routeModeLabel(engine::g_arr.routeMode));
            }
            setStatus(msg);
            return;
        }
        // L: 循環切換 段落 Loop -> 4 小節 Loop -> OFF
        if (upC == 'L') {
            char msg[40] = {0};
            engine::cycleLoopMode(false, msg, sizeof(msg));
            if (msg[0]) setStatus(msg);
            return;
        }
        // I: Intro + Start（有 Intro Marker 時跳歌曲原曲 Intro，否則走 4 小節合成前奏）
        if (upC == 'I') {
            engine::triggerIntroStart();
            return;
        }
        // B / K: 1 小節 Break 急停留白
        if (upC == 'B' || upC == 'K') {
            engine::requestBreak();
            return;
        }
        // E: Ending 尾奏收尾
        if (upC == 'E') {
            engine::requestEnding();
            return;
        }
        // F: 預約過門 Fill-In
        if (upC == 'F') {
            engine::queueManualFill();
            return;
        }
        // Esc / Del: 緊急全消音 Panic
        if (fnEsc || trigDel) {
            engine::stopPlayback();
            engine::releaseHeldKeyboardNotes();
            midiout::panicAll();
            setStatus("MIDI Panic All Off");
            return;
        }
        return;
    }

    // ========================================================
    // 分頁 2：FILES 選歌清單
    // ========================================================
    if (tab == TAB_FILES) {
        engGuard.release();
        if (fnUp || c == ';' || upC == 'W') {
            if (fileCount > 0) {
                fileSel = (fileSel - 1 + static_cast<int>(fileCount)) % static_cast<int>(fileCount);
                if (fileSel < fileScroll) fileScroll = fileSel;
                if (fileSel >= fileScroll + 6) fileScroll = fileSel - 5;
            }
            return;
        }
        if (fnDown || c == '.' || upC == 'S') {
            if (fileCount > 0) {
                fileSel = (fileSel + 1) % static_cast<int>(fileCount);
                if (fileSel < fileScroll) fileScroll = fileSel;
                if (fileSel >= fileScroll + 6) fileScroll = fileSel - 5;
            }
            return;
        }
        if (upC == 'R') {
            storage::initSD();
            fileCount = storage::scanAllSongs(fileList);
            if (fileSel >= static_cast<int>(fileCount)) fileSel = 0;
            fileScroll = 0;
            setStatus(storage::g_sdMounted ? "SD Rescanned" : "No SD Card");
            return;
        }
        if (upC == 'P') {
            if (fn) cyclePracticeSpeakerVol();
            else togglePracticeSpeaker();
            return;
        }
        if (trigEnter) {
            loadSelectedSong(fileSel);
            return;
        }
        return;
    }

    // ========================================================
    // 分頁 3：SETUP 系統設定
    // ========================================================
    if (tab == TAB_SETUP) {
        if (fnUp || c == ';' || upC == 'W') {
            setupRow = (setupRow - 1 + SETUP_ROW_COUNT) % SETUP_ROW_COUNT;
            if (setupRow < setupScroll) setupScroll = setupRow;
            if (setupRow >= setupScroll + 7) setupScroll = setupRow - 6;
            return;
        }
        if (fnDown || c == '.' || upC == 'S') {
            setupRow = (setupRow + 1) % SETUP_ROW_COUNT;
            if (setupRow < setupScroll) setupScroll = setupRow;
            if (setupRow >= setupScroll + 7) setupScroll = setupRow - 6;
            return;
        }
        if (c == ',' || c == '-') {
            stepSetupRow(-1);
            return;
        }
        if (c == '/' || c == '=' || trigEnter) {
            if (trigEnter && setupRow == 0 && engine::g_arr.inputSrc == arr::IN_BLE_MIDI) {
                engGuard.release();
                livein::startBleScan();
                setStatus("Rescanning BLE...");
            } else {
                stepSetupRow(1);
            }
            return;
        }
        if (upC == 'P') {
            engGuard.release();
            if (fn) cyclePracticeSpeakerVol();
            else triggerTestNotes();
            return;
        }
    }
}

void pollKeyboard() {
    M5Cardputer.update();
    if (M5Cardputer.BtnA.wasClicked()) {
        togglePracticeSpeaker();
    }
    Keyboard_Class::KeysState st = M5Cardputer.Keyboard.keysState();

    bool curChars[128] = {false};
    for (char ch : st.word) {
        uint8_t uc = static_cast<uint8_t>(ch);
        if (uc < 128) curChars[uc] = true;
    }

    bool fnUp = false, fnDown = false, fnLeft = false, fnRight = false, fnEsc = false;
    if (st.fn) {
        for (uint8_t hid : st.hid_keys) {
            if (hid == 0x33) fnUp = true;
            if (hid == 0x37) fnDown = true;
            if (hid == 0x36) fnLeft = true;
            if (hid == 0x38) fnRight = true;
            if (hid == 0x35) fnEsc = true;
        }
    }

    bool trigUp = fnUp && !prevFnUp;
    bool trigDown = fnDown && !prevFnDown;
    bool trigLeft = fnLeft && !prevFnLeft;
    bool trigRight = fnRight && !prevFnRight;
    bool trigEsc = fnEsc && !prevFnEsc;
    bool trigEnter = st.enter && !prevEnter;
    bool trigDel = st.del && !prevDel;
    bool trigTab = st.tab && !prevTab;

    char pressedChar = 0;
    if (!st.fn) {
        for (int i = 32; i < 127; i++) {
            if (curChars[i] && !prevChars[i]) {
                pressedChar = static_cast<char>(i);
                break;
            }
        }
    } else {
        // 允許 Fn + +/- 調整 BPM +-5、Fn + P 切換內置喇叭音量，以及 Fn + 5 靜音導唱 Melody 軌
        for (int i = 32; i < 127; i++) {
            if ((i == '-' || i == '_' || i == '=' || i == '+' || i == 'p' || i == 'P' || i == '5') &&
                curChars[i] && !prevChars[i]) {
                pressedChar = static_cast<char>(i);
                break;
            }
        }
    }

    if (pressedChar || trigEnter || trigDel || trigTab ||
        trigUp || trigDown || trigLeft || trigRight || trigEsc) {
        handleKey(pressedChar, st.fn, trigEnter, trigDel, trigTab,
                  trigUp, trigDown, trigLeft, trigRight, trigEsc);
    }

    memcpy(prevChars, curChars, sizeof(curChars));
    prevEnter = st.enter;
    prevDel = st.del;
    prevTab = st.tab;
    prevFnUp = fnUp;
    prevFnDown = fnDown;
    prevFnLeft = fnLeft;
    prevFnRight = fnRight;
    prevFnEsc = fnEsc;
}

struct UiSnapshot {
    bool playing;
    uint16_t effectiveBpm;
    int8_t transpose;
    int8_t effectiveTranspose;
    arr::AccompStyle style;
    bool autoStyle;
    bool hasSuggestedStyle;
    arr::AccompStyle suggestedStyle;
    char styleReason[10];
    arr::KeysMode keysMode;
    arr::ArpShape arpShape;
    arr::KeyRouteMode routeMode;
    arr::InputSourceMode inputSrc;
    uint8_t soloPatchIdx;
    uint8_t splitNote;
    bool kbdFollowTranspose;
    bool muteDrum, muteBass, muteKeys, mutePad;
    bool useSongTracks;
    bool guideMelodyOn;
    arr::LoopMode loopMode;
    uint16_t loopStartQ, loopEndQ;
    bool autoSection;
    arr::SectionState curSection;
    arr::SectionState manualMainSection;
    arr::SectionState pendingSection;
    uint8_t specialBarIdx;
    uint8_t specialBeatInBar;
    bool fillActive;
    uint16_t curQuarter;
    bool isSplit;
    arr::QuarterCell activeCell;
    arr::QuarterCell specialCells[4];
    uint32_t flashDrumMs, flashBassMs, flashKeysMs, flashPadMs, flashGuideMs;
    char lastKeyDisp[12];
    uint8_t lastFaderIdx;
    uint8_t lastFaderVal;
    uint32_t lastFaderMs;
    char padEventMsg[32];
    uint32_t padEventUntilMs;
    uint8_t faderVol[4];
    uint8_t mfChannel;
};

void captureUiSnapshot(UiSnapshot& snap) {
    engine::lock();
    const auto& a = engine::g_arr;
    snap.playing = a.playing;
    snap.effectiveBpm = engine::getEffectiveBpm();
    snap.transpose = a.transpose;
    snap.style = a.style;
    snap.autoStyle = a.autoStyle;
    snap.hasSuggestedStyle = engine::g_song.hasSuggestedStyle;
    snap.suggestedStyle = engine::g_song.suggestedStyle;
    memcpy(snap.styleReason, engine::g_song.styleReason, sizeof(snap.styleReason));
    snap.keysMode = a.keysMode;
    snap.arpShape = a.arpShape;
    snap.routeMode = a.routeMode;
    snap.inputSrc = a.inputSrc;
    snap.soloPatchIdx = a.soloPatchIdx;
    snap.splitNote = a.splitNote;
    snap.kbdFollowTranspose = a.kbdFollowTranspose;
    snap.muteDrum = a.muteDrum;
    snap.muteBass = a.muteBass;
    snap.muteKeys = a.muteKeys;
    snap.mutePad = a.mutePad;
    snap.useSongTracks = a.useSongTracks;
    snap.guideMelodyOn = a.guideMelodyOn;
    snap.loopMode = a.loopMode;
    snap.loopStartQ = a.loopStartQ;
    snap.loopEndQ = a.loopEndQ;
    snap.autoSection = a.autoSection;
    snap.curSection = a.curSection;
    snap.manualMainSection = a.manualMainSection;
    snap.pendingSection = a.pendingSection;
    snap.specialBarIdx = a.specialBarIdx;
    snap.specialBeatInBar = a.specialBeatInBar;
    snap.fillActive = a.fillActive;
    snap.curQuarter = a.curQuarter;

    bool isSplit = false;
    arr::QuarterCell scratch;
    snap.activeCell = engine::getActiveCell(isSplit, scratch);
    snap.isSplit = isSplit;
    snap.effectiveTranspose = engine::getEffectiveTranspose(isSplit);
    if (a.curSection == arr::SEC_INTRO) {
        for (uint8_t b = 0; b < 4u; b++) snap.specialCells[b] = engine::getIntroOrEndingCell(true, b, 0);
    } else if (a.curSection == arr::SEC_ENDING) {
        for (uint8_t b = 0; b < 3u; b++) snap.specialCells[b] = engine::getIntroOrEndingCell(false, b, 0);
    }

    snap.flashDrumMs = a.flashDrumMs;
    snap.flashBassMs = a.flashBassMs;
    snap.flashKeysMs = a.flashKeysMs;
    snap.flashPadMs = a.flashPadMs;
    snap.flashGuideMs = a.flashGuideMs;
    memcpy(snap.lastKeyDisp, a.lastKeyDisp, sizeof(snap.lastKeyDisp));
    snap.lastFaderIdx = a.lastFaderIdx;
    snap.lastFaderVal = a.lastFaderVal;
    snap.lastFaderMs = a.lastFaderMs;
    memcpy(snap.padEventMsg, a.padEventMsg, sizeof(snap.padEventMsg));
    snap.padEventUntilMs = a.padEventUntilMs;
    memcpy(snap.faderVol, midiout::g_faderVol, sizeof(snap.faderVol));
    snap.mfChannel = midiout::g_mfChannel;
    engine::unlock();
}

void drawHeader(const UiSnapshot& snap) {
    canvas.fillRect(0, 0, 240, 17, COL_SURF);
    const char* tabs[3] = { "1:LIVE", "2:FILE", "3:SET" };
    int x = 3;
    for (int i = 0; i < 3; i++) {
        bool active = (static_cast<int>(tab) == i);
        int w = (i == 0) ? 44 : 42;
        canvas.fillRoundRect(x, 2, w, 13, 3, active ? COL_ACCENT : COL_RAISE);
        canvas.setTextColor(active ? COL_BG : COL_DIM, active ? COL_ACCENT : COL_RAISE);
        canvas.setTextSize(1);
        canvas.drawString(tabs[i], x + 4, 5);
        x += w + 3;
    }

    // 連線、鍵盤路由與內置喇叭練習燈號 (x=138..237 共三顆緊湊膠囊)
    bool conn = (snap.inputSrc == arr::IN_BLE_MIDI) ? livein::g_bleConnected : livein::g_usb.connected;
    bool busy = (snap.inputSrc == arr::IN_BLE_MIDI) && (livein::g_bleScanning || livein::g_bleConnecting);
    uint16_t badgeCol = conn ? COL_GREEN : (busy ? COL_YELLOW : COL_RAISE);
    uint16_t txtCol = (conn || busy) ? COL_BG : COL_DIM;

    char linkTxt[10];
    if (snap.inputSrc == arr::IN_BLE_MIDI) {
        if (livein::g_bleConnected) snprintf(linkTxt, sizeof(linkTxt), "BLE");
        else if (busy) snprintf(linkTxt, sizeof(linkTxt), "BL.");
        else snprintf(linkTxt, sizeof(linkTxt), "BL-");
    } else {
        snprintf(linkTxt, sizeof(linkTxt), livein::g_usb.connected ? "USB" : "US-");
    }
    canvas.fillRoundRect(139, 2, 31, 13, 3, badgeCol);
    canvas.setTextColor(txtCol, badgeCol);
    canvas.drawString(linkTxt, 145, 5);

    char rtTxt[12];
    bool fullBand = (snap.routeMode == arr::ROUTE_FULL_BAND);
    if (fullBand) {
        snprintf(rtTxt, sizeof(rtTxt), "FULL");
    } else if (snap.routeMode == arr::ROUTE_MF_ONLY) {
        snprintf(rtTxt, sizeof(rtTxt), "MF%u", static_cast<unsigned>(snap.mfChannel + 1u));
    } else if (snap.routeMode == arr::ROUTE_SAM_SOLO) {
        snprintf(rtTxt, sizeof(rtTxt), "SAM4");
    } else if (snap.routeMode == arr::ROUTE_LAYER) {
        snprintf(rtTxt, sizeof(rtTxt), "LYR");
    } else {
        snprintf(rtTxt, sizeof(rtTxt), "SPLT");
    }
    uint16_t rtBg = fullBand ? COL_RAISE : COL_CYAN;
    uint16_t rtFg = fullBand ? COL_TEXT : COL_BG;
    canvas.fillRoundRect(172, 2, 32, 13, 3, rtBg);
    canvas.setTextColor(rtFg, rtBg);
    canvas.drawString(rtTxt, 176, 5);

    bool spkOn = spksynth::isEnabled();
    uint16_t spkBg = spkOn ? COL_YELLOW : COL_RAISE;
    uint16_t spkFg = spkOn ? COL_BG : COL_DIM;
    canvas.fillRoundRect(206, 2, 31, 13, 3, spkBg);
    canvas.setTextColor(spkFg, spkBg);
    canvas.drawString("SPK", 212, 5);
}

void drawStyleMenuOverlay(const UiSnapshot& snap) {
    canvas.fillRoundRect(8, 19, 224, 105, 5, COL_SURF);
    canvas.drawRoundRect(8, 19, 224, 105, 5, COL_ACCENT);

    canvas.setTextSize(1);
    canvas.setTextColor(COL_ACCENT, COL_SURF);
    int cnt = styleMenuCount();
    char hdr[40];
    if (styleMenuSimple) {
        snprintf(hdr, sizeof(hdr), "STYLE [SIMPLE 6] [A]All20 [Ent]OK");
    } else {
        snprintf(hdr, sizeof(hdr), "STYLE [ALL %02d/%02d] [A]Simp",
                 styleMenuSel + 1, cnt);
    }
    canvas.drawString(hdr, 14, 23);

    constexpr int VIS = 6;
    int y = 34;
    for (int i = 0; i < VIS; i++) {
        int idx = styleMenuScroll + i;
        if (idx >= cnt) break;
        arr::AccompStyle st = styleAtMenuIndex(idx);
        bool sel = (idx == styleMenuSel);
        bool cur = (st == snap.style);
        bool rec = (snap.hasSuggestedStyle && st == snap.suggestedStyle);
        uint16_t bg = sel ? COL_ACCENT : COL_RAISE;
        uint16_t fg = sel ? COL_BG : (cur ? COL_GREEN : (rec ? COL_YELLOW : COL_TEXT));
        uint16_t subFg = sel ? COL_BG : COL_DIM;

        canvas.fillRoundRect(12, y, 216, 12, 2, bg);
        char mark = cur ? '*' : (rec ? 'R' : ' ');
        char leftTxt[28];
        snprintf(leftTxt, sizeof(leftTxt), "%c%02d.%-14s",
                 mark, static_cast<int>(st) + 1, arr::STYLE_PATCHES[st].name);
        canvas.setTextColor(fg, bg);
        canvas.drawString(leftTxt, 15, y + 2);

        canvas.setTextColor(subFg, bg);
        canvas.drawString(arr::STYLE_PATCHES[st].subTitle, 136, y + 2);
        y += 13;
    }

    canvas.setTextColor(COL_DIM, COL_SURF);
    canvas.drawString("[;/ .]Mv [A]All/Simp *=Act R=Rec", 16, 113);
}

uint16_t advanceSongQuarter(uint16_t q, const UiSnapshot& snap) {
    if (engine::g_song.totalQuarters == 0) return 0;
    uint16_t nextQ = q + 1u;
    if (snap.loopMode != arr::LOOP_OFF) {
        uint16_t endQ = std::min<uint16_t>(engine::g_song.totalQuarters, snap.loopEndQ);
        if (nextQ >= endQ || nextQ < snap.loopStartQ) {
            nextQ = (snap.loopStartQ < engine::g_song.totalQuarters) ? snap.loopStartQ : 0u;
        }
    }
    if (nextQ >= engine::g_song.totalQuarters) nextQ = 0;
    return nextQ;
}

uint16_t measureChordSpan(uint16_t startQ, uint16_t scanLimit, const arr::QuarterCell& refQc, const UiSnapshot& snap) {
    if (engine::g_song.totalQuarters == 0 || scanLimit == 0) return 0;
    uint16_t q = startQ;
    for (uint16_t s = 1; s <= scanLimit; s++) {
        q = advanceSongQuarter(q, snap);
        const arr::QuarterCell& nq = engine::g_song.qCells[q];
        if (nq.count > 0 && !arr::isSameChordCell(nq, refQc)) {
            return s;
        }
    }
    return scanLimit;
}

void drawLiveTab(const UiSnapshot& snap) {
    bool isSplit = snap.isSplit;
    const arr::QuarterCell& qc = snap.activeCell;
    uint16_t curBar = (engine::g_song.totalQuarters > 0) ? (snap.curQuarter / 4u) : 0;
    bool isSpecialSec = (snap.curSection == arr::SEC_INTRO || snap.curSection == arr::SEC_ENDING);
    uint8_t beatInBar = isSpecialSec ? snap.specialBeatInBar : static_cast<uint8_t>(snap.curQuarter & 3u);

    // 曲名、即時 MIDI Marker 段落膠囊（倒數 1 小節轉段時反白預告下一段）
    const char* activeCueLbl = nullptr;
    const char* nextCueLbl = nullptr;
    bool upcomingSecChange = false;
    if (engine::g_song.cueCount > 0 && engine::g_song.totalQuarters > 0) {
        uint16_t cq = snap.curQuarter % engine::g_song.totalQuarters;
        for (uint8_t ci = 0; ci < engine::g_song.cueCount; ci++) {
            if (engine::g_song.cues[ci].startQ <= cq) {
                activeCueLbl = engine::g_song.cues[ci].label;
                if (ci + 1u < engine::g_song.cueCount) {
                    uint16_t nq = engine::g_song.cues[ci + 1u].startQ;
                    if (nq > cq && (nq - cq) <= 4u) {
                        upcomingSecChange = true;
                        nextCueLbl = engine::g_song.cues[ci + 1u].label;
                    }
                }
            } else {
                break;
            }
        }
    }

    canvas.setTextSize(1);
    canvas.setTextColor(snap.playing ? COL_GREEN : COL_DIM, COL_BG);
    canvas.drawString(snap.playing ? ">" : "=", 4, 21);
    canvas.setTextColor(COL_TEXT, COL_BG);
    char shortTitle[26];
    if (upcomingSecChange && nextCueLbl && nextCueLbl[0]) {
        snprintf(shortTitle, sizeof(shortTitle), "%.17s", engine::g_song.title);
        canvas.drawString(shortTitle, 14, 21);
        canvas.fillRoundRect(120, 19, 78, 11, 2, COL_ACCENT);
        canvas.setTextColor(COL_BG, COL_ACCENT);
        char cueBuf[14];
        snprintf(cueBuf, sizeof(cueBuf), ">%.10s", nextCueLbl);
        canvas.drawString(cueBuf, 123, 21);
    } else if (activeCueLbl && activeCueLbl[0]) {
        snprintf(shortTitle, sizeof(shortTitle), "%.17s", engine::g_song.title);
        canvas.drawString(shortTitle, 14, 21);
        canvas.fillRoundRect(120, 19, 78, 11, 2, COL_RAISE);
        canvas.setTextColor(COL_YELLOW, COL_RAISE);
        char cueBuf[14];
        snprintf(cueBuf, sizeof(cueBuf), "%.12s", activeCueLbl);
        canvas.drawString(cueBuf, 123, 21);
    } else {
        snprintf(shortTitle, sizeof(shortTitle), "%.24s", engine::g_song.title);
        canvas.drawString(shortTitle, 14, 21);
    }

    // 右側顯示最近按鍵或 SPLIT 指示
    canvas.setTextColor(COL_CYAN, COL_BG);
    if (isSplit) {
        canvas.drawString("HAND", 204, 21);
    } else {
        canvas.drawString(snap.lastKeyDisp, 208, 21);
    }

    // 中央和弦提詞大面板
    canvas.fillRoundRect(4, 32, 232, 48, 5, COL_SURF);
    canvas.drawRoundRect(4, 32, 232, 48, 5, snap.playing ? COL_ACCENT : COL_RAISE);

    char curChord[16] = "--";
    if (qc.count > 0) {
        arr::formatChordName(qc.rootPc, qc.qual, snap.effectiveTranspose, curChord, sizeof(curChord),
                             arr::getSlashBassPc(qc));
    }

    // 計算「當前和弦剩餘拍數倒數」與「下一和弦名稱＋總拍數」
    char nextChord[16] = "END";
    bool nextIsChord = false;
    uint16_t curBeatsLeft = 0;
    uint16_t nextBeatsTotal = 0;

    uint16_t songScanLimit = (snap.loopMode != arr::LOOP_OFF && snap.loopEndQ > snap.loopStartQ)
                           ? std::min<uint16_t>(static_cast<uint16_t>(snap.loopEndQ - snap.loopStartQ),
                                                engine::g_song.totalQuarters)
                           : engine::g_song.totalQuarters;

    if (snap.curSection == arr::SEC_INTRO) {
        curBeatsLeft = static_cast<uint16_t>(4u - beatInBar);
        bool foundNext = false;
        for (uint8_t b = snap.specialBarIdx + 1u; b < 4u; b++) {
            const arr::QuarterCell& iq = snap.specialCells[b];
            if (!arr::isSameChordCell(iq, qc)) {
                arr::formatChordName(iq.rootPc, iq.qual, snap.effectiveTranspose, nextChord, sizeof(nextChord),
                                     arr::getSlashBassPc(iq));
                nextIsChord = true;
                nextBeatsTotal = 4u;
                if (b + 1u < 4u) {
                    const arr::QuarterCell& iq2 = snap.specialCells[b + 1u];
                    if (arr::isSameChordCell(iq2, iq)) nextBeatsTotal = 8u;
                }
                foundNext = true;
                break;
            }
            curBeatsLeft += 4u;
        }
        if (!foundNext) {
            uint16_t resumeQ = (engine::g_song.totalQuarters > 0) ? (snap.curQuarter % engine::g_song.totalQuarters) : 0u;
            if (engine::g_song.totalQuarters > 0 && engine::g_song.qCells[resumeQ].count > 0) {
                const arr::QuarterCell& b1 = engine::g_song.qCells[resumeQ];
                arr::formatChordName(b1.rootPc, b1.qual, snap.transpose, nextChord, sizeof(nextChord),
                                     arr::getSlashBassPc(b1));
                nextIsChord = true;
                nextBeatsTotal = measureChordSpan(resumeQ, songScanLimit, b1, snap);
            } else {
                snprintf(nextChord, sizeof(nextChord), "BAR1");
            }
        }
    } else if (snap.curSection == arr::SEC_ENDING) {
        curBeatsLeft = static_cast<uint16_t>(4u - beatInBar);
        if (snap.specialBarIdx < 2u) {
            const arr::QuarterCell& eq = snap.specialCells[snap.specialBarIdx + 1u];
            arr::formatChordName(eq.rootPc, eq.qual, snap.effectiveTranspose, nextChord, sizeof(nextChord),
                                 arr::getSlashBassPc(eq));
            nextIsChord = true;
            nextBeatsTotal = 4u;
        } else {
            snprintf(nextChord, sizeof(nextChord), "STOP");
        }
    } else if (isSplit) {
        snprintf(nextChord, sizeof(nextChord), "LIVE");
    } else if (engine::g_song.totalQuarters > 0 && songScanLimit > 0) {
        uint16_t q = snap.curQuarter % engine::g_song.totalQuarters;
        bool found = false;
        for (uint16_t step = 1; step <= songScanLimit; step++) {
            q = advanceSongQuarter(q, snap);
            const arr::QuarterCell& nq = engine::g_song.qCells[q];
            if (nq.count > 0 && !arr::isSameChordCell(nq, qc)) {
                curBeatsLeft = step;
                arr::formatChordName(nq.rootPc, nq.qual, snap.transpose, nextChord, sizeof(nextChord),
                                     arr::getSlashBassPc(nq));
                nextIsChord = true;
                nextBeatsTotal = measureChordSpan(q, songScanLimit, nq, snap);
                found = true;
                break;
            }
        }
        if (!found) {
            snprintf(nextChord, sizeof(nextChord), "HOLD");
        }
    }

    // 左半欄 (x=8..125)：當前和弦（大字根音 + 下標性質/轉位）+ 倒數拍數徽章
    int chordEndX = 8;
    if (curChord[0] != '-' && curChord[0] != '\0') {
        int rootLen = (curChord[1] == '#') ? 2 : 1;
        char rootBuf[4] = {0};
        snprintf(rootBuf, sizeof(rootBuf), "%.*s", rootLen, curChord);
        canvas.setTextSize(3);
        canvas.setTextColor(isSplit ? COL_CYAN : COL_ACCENT, COL_SURF);
        canvas.drawString(rootBuf, 8, 43);
        int sufX = 8 + rootLen * 18;
        const char* suf = curChord + rootLen;
        size_t sufLen = strlen(suf);
        if (sufLen > 0) {
            bool compactSuf = (sufLen > 4u || (rootLen == 2 && sufLen > 3u));
            canvas.setTextSize(compactSuf ? 1 : 2);
            canvas.drawString(suf, sufX, compactSuf ? 55 : 50);
            chordEndX = sufX + static_cast<int>(sufLen) * (compactSuf ? 6 : 12);
        } else {
            chordEndX = sufX;
        }
    } else {
        canvas.setTextSize(3);
        canvas.setTextColor(COL_DIM, COL_SURF);
        canvas.drawString("--", 12, 43);
        chordEndX = 48;
    }

    if (curBeatsLeft > 0) {
        char cntBuf[8];
        snprintf(cntBuf, sizeof(cntBuf), "%u", static_cast<unsigned>(curBeatsLeft));
        int digits = static_cast<int>(strlen(cntBuf));
        bool bigFont = (curBeatsLeft < 100u);
        int pillW = digits * (bigFont ? 12 : 6) + 6;
        int pillX = chordEndX + 5;
        if (pillX + pillW > 125) pillX = 125 - pillW;

        uint16_t pillBg = COL_RAISE;
        uint16_t pillFg = COL_CYAN;
        uint16_t pillBorder = COL_CYAN;
        if (snap.playing && curBeatsLeft == 1u) {
            pillBg = COL_RED; pillFg = COL_BG; pillBorder = COL_RED;
        } else if (snap.playing && curBeatsLeft == 2u) {
            pillBg = COL_YELLOW; pillFg = COL_BG; pillBorder = COL_YELLOW;
        }
        canvas.fillRoundRect(pillX, 46, pillW, 20, 3, pillBg);
        canvas.drawRoundRect(pillX, 46, pillW, 20, 3, pillBorder);
        canvas.setTextSize(bigFont ? 2 : 1);
        canvas.setTextColor(pillFg, pillBg);
        canvas.drawString(cntBuf, pillX + 3, bigFont ? 49 : 52);
    }

    // 中央分隔線
    canvas.drawFastVLine(127, 36, 40, COL_RAISE);

    // 右半欄上列 (x=130..232)：下一和弦 + 下一和弦總拍數
    canvas.setTextSize(1);
    canvas.setTextColor(COL_DIM, COL_SURF);
    canvas.drawString(">", 130, 40);

    if (nextIsChord) {
        int nxRootLen = (nextChord[1] == '#') ? 2 : 1;
        char nxRoot[4] = {0};
        snprintf(nxRoot, sizeof(nxRoot), "%.*s", nxRootLen, nextChord);
        canvas.setTextSize(2);
        canvas.setTextColor(COL_TEXT, COL_SURF);
        canvas.drawString(nxRoot, 138, 36);
        int nxSufX = 138 + nxRootLen * 12;
        const char* nxSuf = nextChord + nxRootLen;
        if (nxSuf[0]) {
            canvas.setTextSize(1);
            canvas.drawString(nxSuf, nxSufX, 43);
        }
        int nextEndX = nxSufX + static_cast<int>(strlen(nxSuf)) * 6;

        if (nextBeatsTotal > 0) {
            char nxCnt[8];
            snprintf(nxCnt, sizeof(nxCnt), "%u", static_cast<unsigned>(nextBeatsTotal));
            int nxDigits = static_cast<int>(strlen(nxCnt));
            bool nxBig = (nextBeatsTotal < 100u);
            int nxW = nxDigits * (nxBig ? 12 : 6) + 6;
            int nxPillX = nextEndX + 4;
            if (nxPillX + nxW > 232) nxPillX = 232 - nxW;
            canvas.fillRoundRect(nxPillX, 35, nxW, 18, 3, COL_RAISE);
            canvas.drawRoundRect(nxPillX, 35, nxW, 18, 3, COL_DIM);
            canvas.setTextSize(nxBig ? 2 : 1);
            canvas.setTextColor(COL_CYAN, COL_RAISE);
            canvas.drawString(nxCnt, nxPillX + 3, nxBig ? 37 : 40);
        }
    } else {
        canvas.setTextSize(2);
        canvas.setTextColor(COL_DIM, COL_SURF);
        canvas.drawString(nextChord, 138, 36);
    }

    // 小節數與 4 拍點陣進度
    canvas.setTextSize(1);
    char barTxt[20];
    snprintf(barTxt, sizeof(barTxt), "B%03u/%03u", static_cast<unsigned>(curBar + 1u),
             static_cast<unsigned>(engine::g_song.totalBars));
    canvas.setTextColor(COL_DIM, COL_SURF);
    canvas.drawString(barTxt, 131, 57);

    for (uint8_t b = 0; b < 4; b++) {
        int cx = 189 + b * 11;
        bool on = (b == beatInBar);
        canvas.fillCircle(cx, 60, 3, on ? (b == 0 ? COL_ACCENT : COL_GREEN) : COL_RAISE);
    }

    // Genos2 段落狀態徽章 (S-LP / 4-LP / INTRO / MAIN A-D / BREAK / END / FILL)
    if (snap.loopMode != arr::LOOP_OFF) {
        bool isSecLp = (snap.loopMode == arr::LOOP_SECTION);
        uint16_t lpBg = isSecLp ? COL_GREEN : COL_YELLOW;
        canvas.fillRoundRect(130, 68, 27, 10, 2, lpBg);
        canvas.setTextColor(COL_BG, lpBg);
        canvas.drawString(isSecLp ? "S-LP" : "4-LP", 132, 69);
    }

    auto snapMainIdx = [&](arr::SectionState s) -> uint8_t {
        if (s >= arr::SEC_MAIN_A && s <= arr::SEC_MAIN_D) {
            return static_cast<uint8_t>(s - arr::SEC_MAIN_A);
        }
        if (snap.manualMainSection >= arr::SEC_MAIN_A && snap.manualMainSection <= arr::SEC_MAIN_D) {
            return static_cast<uint8_t>(snap.manualMainSection - arr::SEC_MAIN_A);
        }
        return 0u;
    };

    char secTxt[12] = "MN-A";
    uint16_t secCol = COL_CYAN;
    if (snap.curSection == arr::SEC_INTRO) {
        snprintf(secTxt, sizeof(secTxt), "INT%u/4", static_cast<unsigned>(snap.specialBarIdx + 1u));
        secCol = COL_CYAN;
    } else if (snap.curSection == arr::SEC_BREAK) {
        snprintf(secTxt, sizeof(secTxt), "BREAK!");
        secCol = COL_YELLOW;
    } else if (snap.curSection == arr::SEC_ENDING) {
        snprintf(secTxt, sizeof(secTxt), "END%u/3", static_cast<unsigned>(snap.specialBarIdx + 1u));
        secCol = COL_RED;
    } else {
        uint8_t mIdx = snapMainIdx(snap.curSection);
        char curCh = static_cast<char>('A' + mIdx);
        if (snap.pendingSection >= arr::SEC_MAIN_A && snap.pendingSection <= arr::SEC_MAIN_D) {
            char nxtCh = static_cast<char>('A' + snapMainIdx(snap.pendingSection));
            snprintf(secTxt, sizeof(secTxt), "%c->%c", curCh, nxtCh);
        } else if (snap.pendingSection == arr::SEC_BREAK) {
            snprintf(secTxt, sizeof(secTxt), "%c->BRK", curCh);
        } else if (snap.pendingSection == arr::SEC_ENDING) {
            snprintf(secTxt, sizeof(secTxt), "%c->END", curCh);
        } else if (snap.pendingSection == arr::SEC_INTRO) {
            snprintf(secTxt, sizeof(secTxt), "%c->INT", curCh);
        } else {
            snprintf(secTxt, sizeof(secTxt), "%s-%c", snap.autoSection ? "AU" : "MN", curCh);
        }
        static const uint16_t SEC_COLS[4] = { COL_CYAN, COL_GREEN, COL_ACCENT, COL_RED };
        secCol = SEC_COLS[mIdx & 3u];
    }
    canvas.fillRoundRect(159, 68, 42, 10, 2, secCol);
    canvas.setTextColor(COL_BG, secCol);
    canvas.drawString(secTxt, 162, 69);

    if (snap.fillActive) {
        canvas.fillRoundRect(204, 68, 28, 10, 2, COL_ACCENT);
        canvas.setTextColor(COL_BG, COL_ACCENT);
        canvas.drawString("FILL", 206, 69);
    }

    // 中下控制摘要列 (Style, Orig/Keys, Guide Ch4, BPM, Transpose)
    uint32_t now = millis();
    canvas.setTextSize(1);
    bool hasMel = (engine::g_song.trkEvtCount[arr::SONG_TRK_MELODY] > 0);
    const char* gTxt = hasMel ? (snap.guideMelodyOn ? "G:ON" : "G:OF") : "G:--";
    char midCol[8];
    if (snap.useSongTracks) {
        snprintf(midCol, sizeof(midCol), "BC:OR");
    } else {
        snprintf(midCol, sizeof(midCol), "K:%-3s", arr::keysModeLabel(snap.keysMode));
    }
    char row1[48];
    snprintf(row1, sizeof(row1), "S:%-6s %s %s BPM:%3u TR:%+d",
             arr::STYLE_PATCHES[snap.style].shortTag,
             midCol,
             hasMel ? gTxt : ((snap.keysMode == arr::KEYS_COMP || snap.useSongTracks) ? "    " : arr::arpShapeLabel(snap.arpShape)),
             static_cast<unsigned>(snap.effectiveBpm),
             static_cast<int>(snap.transpose));
    canvas.setTextColor((hasMel && snap.guideMelodyOn && now < snap.flashGuideMs) ? COL_CYAN : COL_TEXT, COL_BG);
    canvas.drawString(row1, 4, 85);

    // 底部 5 軌混音燈條 (1:DRM / 2:BAS / 3:KEY / 4:PAD / G:MEL 含閃爍觸發指示與音量條)
    struct TrkBadge { const char* lbl; bool muted; bool flash; uint8_t vol; };
    TrkBadge tb[5] = {
        { "1:DRM", snap.muteDrum, now < snap.flashDrumMs, snap.faderVol[0] },
        { "2:BAS", snap.muteBass, now < snap.flashBassMs, snap.faderVol[1] },
        { "3:KEY", snap.muteKeys, now < snap.flashKeysMs, snap.faderVol[2] },
        { "4:PAD", snap.mutePad,  now < snap.flashPadMs,  snap.faderVol[3] },
        { "G:MEL", (!hasMel || !snap.guideMelodyOn), (hasMel && snap.guideMelodyOn && now < snap.flashGuideMs), static_cast<uint8_t>(hasMel ? 112u : 0u) }
    };
    for (int i = 0; i < 5; i++) {
        int bx = 3 + i * 47;
        uint16_t activeCol = (i == 4) ? COL_CYAN : COL_GREEN;
        uint16_t bg = tb[i].muted ? COL_SURF : (tb[i].flash ? COL_ACCENT : COL_RAISE);
        uint16_t fg = tb[i].muted ? COL_DIM  : (tb[i].flash ? COL_BG : activeCol);
        canvas.fillRoundRect(bx, 97, 45, 16, 3, bg);
        canvas.drawRoundRect(bx, 97, 45, 16, 3, tb[i].muted ? COL_RAISE : activeCol);
        canvas.setTextColor(fg, bg);
        canvas.drawString(tb[i].lbl, bx + 8, 99);
        int barW = (static_cast<int>(tb[i].vol) * 39 + 63) / 127;
        canvas.fillRect(bx + 3, 109, 39, 2, COL_BG);
        if (barW > 0) {
            uint16_t barCol = tb[i].muted ? COL_DIM : (tb[i].flash ? COL_BG : COL_CYAN);
            canvas.fillRect(bx + 3, 109, barW, 2, barCol);
        }
    }

    // 最底列：推桿即時數值、Pad 遙控回饋、提示訊息或快捷鍵速查
    if (now < snap.lastFaderMs && !(now < statusUntilMs && statusIsErr)) {
        static const char* const F_NAMES[4] = { "1:DRM", "2:BAS", "3:KEY", "4:PAD" };
        uint8_t idx = snap.lastFaderIdx & 3u;
        uint8_t val = snap.lastFaderVal;
        int pct = (static_cast<int>(val) * 100 + 63) / 127;
        char fMsg[44];
        snprintf(fMsg, sizeof(fMsg), "Fader %s Vol: %u (%d%%)",
                 F_NAMES[idx], static_cast<unsigned>(val), pct);
        canvas.setTextColor(COL_CYAN, COL_BG);
        canvas.drawString(fMsg, 4, 121);
    } else if (now < snap.padEventUntilMs && snap.padEventMsg[0]) {
        canvas.setTextColor(COL_YELLOW, COL_BG);
        canvas.drawString(snap.padEventMsg, 4, 121);
    } else if (now < statusUntilMs && statusBanner[0]) {
        canvas.setTextColor(statusIsErr ? COL_RED : COL_YELLOW, COL_BG);
        canvas.drawString(statusBanner, 4, 121);
    } else {
        canvas.setTextColor(COL_DIM, COL_BG);
        canvas.drawString("[P]Spk [T]Solo [S]ty [G]Mel [V]Org [L]p", 3, 121);
    }

    if (styleMenuOpen) {
        drawStyleMenuOverlay(snap);
    }
}

void drawFilesTab() {
    canvas.setTextSize(1);
    canvas.setTextColor(COL_ACCENT, COL_BG);
    char hdr[48];
    snprintf(hdr, sizeof(hdr), "SONGS (%u) SD:%s [R]Scan %s",
             static_cast<unsigned>(fileCount), storage::g_sdMounted ? "OK" : "NONE", arr::FW_VERSION);
    canvas.drawString(hdr, 6, 21);

    int y = 34;
    for (int i = 0; i < 6; i++) {
        int idx = fileScroll + i;
        if (idx >= static_cast<int>(fileCount)) break;
        bool sel = (idx == fileSel);
        uint16_t bg = sel ? COL_ACCENT : COL_SURF;
        uint16_t fg = sel ? COL_BG : (fileList[idx].isDemo ? COL_CYAN : COL_TEXT);
        canvas.fillRoundRect(4, y, 232, 13, 2, bg);
        canvas.setTextColor(fg, bg);
        char line[40];
        snprintf(line, sizeof(line), "%.36s", fileList[idx].name);
        canvas.drawString(line, 8, y + 3);
        y += 14;
    }

    uint32_t now = millis();
    if (now < statusUntilMs && statusBanner[0]) {
        canvas.setTextColor(statusIsErr ? COL_RED : COL_YELLOW, COL_BG);
        canvas.drawString(statusBanner, 4, 122);
    } else {
        canvas.setTextColor(COL_DIM, COL_BG);
        canvas.drawString("[;/ .]Move  [Enter]Load  [Tab]Back", 6, 122);
    }
}

void drawSetupTab(const UiSnapshot& snap) {
    canvas.setTextSize(1);
    canvas.setTextColor(COL_ACCENT, COL_BG);
    char hdr[44];
    snprintf(hdr, sizeof(hdr), "SETUP & ROUTING [LiveArr %s]", arr::FW_VERSION);
    canvas.drawString(hdr, 6, 21);

    char vals[SETUP_ROW_COUNT][24];
    snprintf(vals[0], sizeof(vals[0]), "%s",
             (snap.inputSrc == arr::IN_BLE_MIDI) ? livein::g_bleStatus : livein::g_usb.statusText);
    snprintf(vals[1], sizeof(vals[1]), "Ch %u (SAM Mute)", static_cast<unsigned>(snap.mfChannel + 1u));
    snprintf(vals[2], sizeof(vals[2]), "%s", arr::SOLO_PATCHES[snap.soloPatchIdx].name);
    char spName[8];
    arr::formatMidiNoteName(snap.splitNote, spName, sizeof(spName));
    snprintf(vals[3], sizeof(vals[3]), "%s (%u)", spName, static_cast<unsigned>(snap.splitNote));
    snprintf(vals[4], sizeof(vals[4]), "%s", snap.kbdFollowTranspose ? "ON" : "OFF");
    snprintf(vals[5], sizeof(vals[5]), "%u%%", static_cast<unsigned>(midiout::g_accompVolPct));
    snprintf(vals[6], sizeof(vals[6]), "%s (%u%%)",
             spksynth::isEnabled() ? "ON" : "OFF",
             static_cast<unsigned>(spksynth::getVolumePct()));
    snprintf(vals[7], sizeof(vals[7]), "%s", midiout::g_swapPins ? "TX:G1 RX:G2" : "TX:G2 RX:G1");
    snprintf(vals[8], sizeof(vals[8]), "%s", midiout::g_faderCcEnabled ? "Ch1 CC64-67" : "OFF");
    snprintf(vals[9], sizeof(vals[9]), "%s", midiout::g_padCtrlEnabled ? "Ch10 ON" : "OFF");
    snprintf(vals[10], sizeof(vals[10]), "%s", snap.autoStyle ? "ON (Auto Detect)" : "OFF (Manual)");
    const char* srcTag = engine::g_song.isDemo ? "DEMO"
                       : (engine::g_song.isChordify ? "CHDFY"
                       : (engine::g_song.chordSrc == arr::CHORD_SRC_LABEL ? "APP-L" : "APP-N"));
    snprintf(vals[11], sizeof(vals[11]), "%s C:%u %s",
             srcTag,
             static_cast<unsigned>(engine::g_song.cueCount),
             snap.hasSuggestedStyle ? arr::STYLE_PATCHES[snap.suggestedStyle].shortTag : "--");

    const char* labels[SETUP_ROW_COUNT] = {
        "SMK-37 In:",
        "MicroFreak:",
        "SAM Solo:",
        "Split Pt:",
        "Kbd Trnsp:",
        "Accomp Vol:",
        "Pract Spk:",
        "Grove Pin:",
        "Fader CC:",
        "Pad Ctrl:",
        "Auto Sty:",
        "Song Info:"
    };

    int y = 33;
    for (int vis = 0; vis < 7; vis++) {
        int i = setupScroll + vis;
        if (i >= SETUP_ROW_COUNT) break;
        bool sel = (i == setupRow);
        uint16_t bg = sel ? COL_RAISE : COL_SURF;
        canvas.fillRoundRect(4, y, 232, 12, 2, bg);
        canvas.setTextColor(sel ? COL_ACCENT : COL_DIM, bg);
        canvas.drawString(labels[i], 8, y + 2);
        canvas.setTextColor(sel ? COL_TEXT : COL_CYAN, bg);
        canvas.drawString(vals[i], 82, y + 2);
        y += 13;
    }

    uint32_t now = millis();
    if (now < statusUntilMs && statusBanner[0]) {
        canvas.setTextColor(statusIsErr ? COL_RED : COL_YELLOW, COL_BG);
        canvas.drawString(statusBanner, 4, 124);
    } else {
        canvas.setTextColor(COL_DIM, COL_BG);
        canvas.drawString("[, /]Adj  [P]TestNote  [C]BLE  [O]Rot", 4, 124);
    }
}

void drawUI() {
    // 僅於微秒級快照期間短暫持鎖，其餘畫布繪製與 SPI 傳輸全程不鎖引擎
    UiSnapshot snap;
    captureUiSnapshot(snap);
    canvas.fillSprite(COL_BG);
    drawHeader(snap);
    if (tab == TAB_LIVE) drawLiveTab(snap);
    else if (tab == TAB_FILES) drawFilesTab();
    else drawSetupTab(snap);
    canvas.pushSprite(0, 0);
    g_uiDirty = false;
}

} // namespace ui

// ============================================================================
// 【模組 8】Arduino setup() 與 loop()
// ============================================================================
void setup() {
    auto cfg = M5.config();
    M5Cardputer.begin(cfg, true);

    auto scfg = M5Cardputer.Speaker.config();
    scfg.sample_rate = spksynth::SAMPLE_RATE;
    scfg.dma_buf_len = spksynth::BLOCK_SAMPLES;
    scfg.dma_buf_count = 4;
    scfg.task_priority = 3;
    scfg.task_pinned_core = 0;
    M5Cardputer.Speaker.config(scfg);

    ui::loadPrefs();
    spksynth::init();
    ui::baseRotation = (M5Cardputer.Display.width() < M5Cardputer.Display.height())
                       ? 1u : M5Cardputer.Display.getRotation();
    ui::applyRotation();
    M5Cardputer.Display.setBrightness(110);
    ui::canvas.createSprite(240, 135);
    ui::canvas.setTextWrap(false);

    livein::initQueue();
    midiout::begin(midiout::g_swapPins,
                   engine::g_arr.style, engine::g_arr.soloPatchIdx);

    storage::initSD();
    ui::fileCount = storage::scanAllSongs(ui::fileList);
    midiparse::loadDemoSong(0, engine::g_song);
    engine::g_arr.bpm = engine::g_song.bpm;
    engine::g_arr.curSection = engine::mainIdxToSection(engine::g_song.qCells[0].energy & 3u);

    // 啟動獨立高優先 FreeRTOS 排程任務（避免 UI SPI 刷屏造成 MIDI 時序抖動）
    engine::startEngineTask();

    // 預設啟動非阻塞 BLE-MIDI 掃描連線原廠 SMK-37 Pro
    livein::startBleScan();

    char bootMsg[40];
    snprintf(bootMsg, sizeof(bootMsg), "Live Arranger %s Ready", arr::FW_VERSION);
    ui::setStatus(bootMsg, false, 4500u);
    ui::drawUI();
}

void loop() {
    static uint32_t lastUiMs = 0;

    // 1. 掃描 Cardputer 實體鍵盤（排程與即時 MIDI 已移至高優先 FreeRTOS 任務）
    ui::pollKeyboard();

    // 2. Dirty Flag + 省電降頻更新畫面；未鎖引擎 Mutex 進行 SPI 傳輸
    uint32_t now = millis();
    bool hasFlash = (now < engine::g_arr.flashDrumMs) || (now < engine::g_arr.flashBassMs) ||
                    (now < engine::g_arr.flashKeysMs) || (now < engine::g_arr.flashPadMs) ||
                    (now < engine::g_arr.flashGuideMs);
    uint32_t intervalMs = (ui::g_uiDirty || engine::g_arr.playing || hasFlash) ? 45u : 250u;
    if (now - lastUiMs >= intervalMs) {
        lastUiMs = now;
        ui::drawUI();
    }
    delay(2);
}
