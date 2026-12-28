/*
  DeskDisplay1.4.ino
  Upgraded Desk Companion Dashboard for LOLIN NodeMCU V3 (ESP8266) + 128x160 ST7735 TFT (landscape 160x128)

  Screens :
    - CLOCK (hero big rounded clock, compact date/sec/weather, smart bottom status card)
    - PC    (mini clock, CPU/RAM bars, dual sparkline history, vol/bright/bat chips, active window)
    - FOCUS (mini clock, Pomodoro / Stopwatch circular ring timer, hold to start/pause)
    - PET   (mini clock, expressive animated companion "Nova" reacting to PC, wellness reminders)
    - MUSIC (AUTO-POPUP only when PC plays media, smooth hide on stop, mini clock, vinyl + EQ + controls)

  Touch :
    - Tap  = next screen
    - Hold = CLOCK: toggle 12/24h | FOCUS: start/pause timer | PET: pet Nova / dismiss reminder

  Web UI : http://deskdisplay.local
  PC App : python pc_helper.py deskdisplay.local
  API    : Free Open-Meteo weather (no API key required)

  Created by Mr.SG501
*/

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#include <SPI.h>
#include <time.h>
#include <sys/time.h>
#include <pgmspace.h>
#include <math.h>
#include <stdlib.h>

// ============================== CONFIG ==============================
const char* WIFI_SSID = "YOUR_WIFI_SSID";
const char* WIFI_PASS = "WIFI_PASSWORD";
#define HOSTNAME          "deskdisplay"
#define TZ_OFFSET_SEC     19800       // IST (UTC+5:30)
#define TOUCH_ACTIVE_HIGH true
#define TFT_TAB           INITR_BLACKTAB
#define TFT_ROT           1

#define TFT_CS            16
#define TFT_DC             4
#define TFT_RST            0
#define TOUCH_PIN          5

// Default weather location (can also be updated live from the Web UI)
#define DEFAULT_LAT       "19.076"
#define DEFAULT_LON       "72.877"
#define DEFAULT_CITY      "Mumbai"

// Smart timing constants
constexpr uint32_t FRAME_MS           = 33;     // ~30 FPS smooth UI
constexpr uint32_t MUSIC_STOP_GRACE   = 2600;   // Avoid flicker between tracks
constexpr uint32_t PC_OFFLINE_MS      = 6500;
constexpr uint32_t WEATHER_OK_MS      = 900000; // 15 min (free Open-Meteo friendly)
constexpr uint32_t WEATHER_RETRY_MS   = 60000;  // 1 min retry on failure
constexpr uint32_t BOOT_MIN_MS        = 2800;   // Show Mr.SG501 launch credit cleanly

// ============================== DISPLAY CORE ========================
constexpr int W = 160, H = 128, BH = 16;

Adafruit_ST7735 tft(TFT_CS, TFT_DC, TFT_RST);
GFXcanvas16 band(W, BH); // Shared band buffer (also reused for /frame uploads -> saves 5 KB RAM!)
int OY = 0;

constexpr uint16_t C(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
const uint16_t BLACK   = C(0, 0, 0);
const uint16_t WHITE   = C(255, 255, 255);
const uint16_t PANEL   = C(15, 20, 44);
const uint16_t PANEL2  = C(30, 39, 78);
const uint16_t PANEL3  = C(44, 58, 108);
const uint16_t ACCENT  = C(24, 224, 255);
const uint16_t ACCENT2 = C(255, 78, 166);
const uint16_t VIOLET  = C(148, 108, 255);
const uint16_t GOOD    = C(60, 255, 156);
const uint16_t WARN    = C(255, 198, 64);
const uint16_t BAD     = C(255, 78, 88);
const uint16_t TEXT    = C(236, 242, 255);
const uint16_t DIM     = C(118, 132, 178);

inline uint16_t mix(uint16_t a, uint16_t b, uint8_t t) {
  const int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31;
  const int br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
  return (uint16_t)(((ar + (br - ar) * t / 255) << 11) |
                    ((ag + (bg - ag) * t / 255) << 5) |
                    (ab + (bb - ab) * t / 255));
}
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float easeOut(float t) { t = clampf(t, 0, 1); float u = 1 - t; return 1 - u * u * u; }
inline float easeInOut(float t) { t = clampf(t, 0, 1); return t < 0.5f ? 4 * t * t * t : 1 - powf(-2 * t + 2, 3) / 2; }

uint16_t grad[H];
void setGrad(uint16_t top, uint16_t bot) {
  for (int y = 0; y < H; y++) grad[y] = mix(top, bot, (uint8_t)(y * 255 / (H - 1)));
}

// -- clipped band drawing helpers --
inline bool offBand(int y, int h) { return y + h <= OY || y >= OY + BH; }
inline void rect(int x, int y, int w, int h, uint16_t c) {
  if (w <= 0 || h <= 0 || offBand(y, h) || x >= W || x + w <= 0) return;
  band.fillRect(x, y - OY, w, h, c);
}
inline void rrect(int x, int y, int w, int h, int r, uint16_t c) {
  if (w <= 0 || h <= 0 || offBand(y, h)) return;
  band.fillRoundRect(x, y - OY, w, h, r, c);
}
inline void rrectO(int x, int y, int w, int h, int r, uint16_t c) {
  if (w <= 0 || h <= 0 || offBand(y, h)) return;
  band.drawRoundRect(x, y - OY, w, h, r, c);
}
inline void frame(int x, int y, int w, int h, uint16_t c) {
  if (offBand(y, h)) return;
  band.drawRect(x, y - OY, w, h, c);
}
inline void hl(int x, int y, int w, uint16_t c) {
  if (y < OY || y >= OY + BH) return;
  band.drawFastHLine(x, y - OY, w, c);
}
inline void vl(int x, int y, int h, uint16_t c) {
  if (h <= 0 || offBand(y, h)) return;
  band.drawFastVLine(x, y - OY, h, c);
}
inline void pix(int x, int y, uint16_t c) {
  if (x < 0 || x >= W || y < OY || y >= OY + BH) return;
  band.drawPixel(x, y - OY, c);
}
inline void disc(int x, int y, int r, uint16_t c) {
  if (offBand(y - r, 2 * r + 1)) return;
  band.fillCircle(x, y - OY, r, c);
}
inline void circleO(int x, int y, int r, uint16_t c) {
  if (offBand(y - r, 2 * r + 1)) return;
  band.drawCircle(x, y - OY, r, c);
}
inline void line(int x0, int y0, int x1, int y1, uint16_t c) {
  band.drawLine(x0, y0 - OY, x1, y1 - OY, c);
}
inline void tri(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t c) {
  band.fillTriangle(x0, y0 - OY, x1, y1 - OY, x2, y2 - OY, c);
}
inline void maskBg(int x, int y, int w, int h) {
  int y0 = max(y, OY), y1 = min(y + h, OY + BH);
  for (int yy = y0; yy < y1; yy++) band.drawFastHLine(x, yy - OY, w, grad[yy]);
}
void text(int x, int y, const char* s, uint8_t sz, uint16_t c, int8_t al = 0) {
  const int w = (int)strlen(s) * 6 * sz;
  if (al == 1) x -= w / 2;
  else if (al == 2) x -= w;
  if (offBand(y, 8 * sz) || x >= W || x + w <= 0) return;
  band.setTextSize(sz);
  band.setTextColor(c);
  band.setCursor(x, y - OY);
  band.print(s);
}

// ============================== STATE ===============================
enum Screen : uint8_t { SC_CLOCK, SC_PC, SC_FOCUS, SC_PET, SC_MUSIC, SC_COUNT };
constexpr uint8_t BASE_SCREENS = SC_MUSIC; // Clock, PC, Focus, Pet (Music is auto-popup only!)

uint8_t screen = SC_CLOCK;
uint8_t prevScreen = SC_CLOCK;
volatile bool mediaMode = false;
uint16_t mediaBytes = 0;
uint8_t mediaBandNo = 0;

bool booting = true;
uint32_t bootT0 = 0, trStart = 0;
bool trActive = false;
uint8_t themeKey = 255;
bool use24h = true;
bool remindersOn = true;
int wifiBars = 0;
uint32_t rssiAt = 0;
float animT = 0;

// Pending command queue back to pc_helper.py (zero extra servers!)
char pendingCmd[24] = "";
void queuePcCmd(const char* cmd) {
  strncpy(pendingCmd, cmd, sizeof(pendingCmd) - 1);
  pendingCmd[sizeof(pendingCmd) - 1] = 0;
}

// PC telemetry & media state
struct PCStats {
  uint32_t last = 0;
  float cpu = 0, ram = 0, dcpu = 0, dram = 0;
  int gpu = -1;     // -1 = unavailable
  int bat = -1;     // -1 = desktop / unavailable
  bool chg = false;
  char win[72] = "";
  char lastWinReact[36] = "";
  char track[72] = "", artist[48] = "", app[24] = "";
  float pos = 0, duration = 0;
  bool musicPlaying = false;
  bool musicActive = false;      // Debounced auto-popup state
  bool musicDismissed = false;   // User manually tapped away while playing
  uint32_t musicLostAt = 0;
  uint8_t histCpu[72] = {0};
  uint8_t histRam[72] = {0};
  uint8_t hh = 0;
  uint8_t cpuPeak = 0;
  bool online = false;
  bool wasOnline = false;
  bool initOSD = false;
  int vol = 50, bright = 70;
  float dvol = 50, dbright = 70;
  bool muted = false;
  uint32_t lastVolAt = 0, lastBriAt = 0;
  uint32_t eqUpdateAt = 0;
  float eq[9] = {0};
  float eqPeak[9] = {0};
  uint16_t trackHue = ACCENT2;
  uint8_t appMood = 0; // 0=none, 1=code, 2=media, 3=game, 4=chat
} pc;

// Live floating OSD popup system (Notification / Volume / Brightness)
struct Popup {
  uint8_t type = 0;         // 0=none, 1=notify, 2=volume, 3=brightness
  char title[24] = "";
  char text[60] = "";
  int value = 0;            // 0..100 for vol/bright
  bool muted = false;
  uint32_t start = 0;
  uint32_t until = 0;
  uint32_t dur = 2600;
} popup;

// Weather (Open-Meteo free API)
struct Weather {
  char lat[12] = DEFAULT_LAT;
  char lon[12] = DEFAULT_LON;
  char city[20] = DEFAULT_CITY;
  float temp = 0;
  uint8_t code = 0;
  bool ok = false;
  uint32_t at = 0;
  bool dirty = false;
} wx;

// Focus / Pomodoro / Stopwatch timer
enum FocusMode : uint8_t { FM_WORK, FM_SHORT, FM_LONG, FM_STOPWATCH };
struct FocusTimer {
  uint8_t mode = FM_WORK;
  bool running = false;
  uint32_t elapsedMs = 0;
  uint32_t targetSec = 25 * 60;
  uint32_t lastTick = 0;
  uint16_t doneCount = 0;
  uint32_t finishedAt = 0;
} focus;

// Ticker messages
char msg[72] = "";
uint32_t msgAt = 0;
float mqClock = 0, mqPc = 0, mqTrack = 0, mqArtist = 0;
char tkClock[96] = "", tkPc[96] = "";

// Clock state
struct Clk {
  bool ok = false;
  char d[4] = {'0', '0', '0', '0'};
  char prev[4] = {'0', '0', '0', '0'};
  uint32_t chg[4] = {0, 0, 0, 0};
  int sec = 0, hour = 0, min = 0;
  float sub = 0;
  char date[18] = "";
  bool pm = false;
} clk;

uint16_t barCol[148];

// ============================== PET (NOVA) ==========================
enum PetState : uint8_t { P_IDLE, P_HAPPY, P_SLEEP, P_PLAY };
enum PetMood  : uint8_t {
  M_CALM = 0, M_STRESS = 1, M_JAM = 2, M_LOVE = 3, M_SLEEPY = 4,
  M_FOCUS = 5, M_ALERT = 6, M_THIRST = 7, M_PARTY = 8
};

struct Pet {
  uint8_t st = P_IDLE;
  uint8_t mood = M_CALM;
  uint32_t until = 0, lastInt = 0, blinkAt = 2200, blinkEnd = 0;
  uint32_t nextChat = 12000, nextFx = 0, bubUntil = 0;
  uint32_t lastWater = 0, lastEye = 0, lastStatDecay = 0;
  uint32_t lowBatWarn = 0, hotWarn = 0;
  float jy = 0, vy = 0, sq = 0, sx = 1, sy = 1;
  float ballT = 0, ballX = 80, ballY = 0;
  float bodySway = 0, earTwitch = 0;
  bool manualSleep = false, eyesShut = false, night = false, sunset = false, bedtime = false;
  bool hasReminder = false;
  uint8_t remType = 0; // 1=water, 2=eyes, 3=bedtime
  int look = 0, lookY = 0, tail = 0;
  float happy = 78.0f, energy = 85.0f;
  uint16_t xp = 0;
  char bub[30] = "";
  bool bubOn = false;
} pet;

// Shared lightweight particle pool (hearts, music notes, confetti, water drops, sparkles)
struct Particle {
  float x, y, vx, vy, life;
  uint8_t kind; // 0=heart, 1=note, 2=confetti, 3=drop, 4=sparkle
  uint16_t col;
};
Particle pts[10];
float cloudX[3] = {16, 80, 138};

// Pet 16x16 body bitmap in PROGMEM
const uint16_t BODY_MASK[16] PROGMEM = {
  0x0000, 0x300C, 0x381C, 0x3FFC, 0x7FFE, 0x7FFE, 0x7FFE, 0x7FFE,
  0x7FFE, 0x3FFC, 0x3FFC, 0x3FFC, 0x3FFC, 0x3FFC, 0x3FFC, 0x381C
};
uint16_t outlineMask[16];

inline bool maskAt(int r, int c) {
  if (r < 0 || r >= 16 || c < 0 || c >= 16) return false;
  return (pgm_read_word(&BODY_MASK[r]) & (0x8000 >> c)) != 0;
}
void buildPetMasks() {
  for (int r = 0; r < 16; r++) {
    outlineMask[r] = 0;
    for (int c = 0; c < 16; c++) {
      if (maskAt(r, c) && (!maskAt(r - 1, c) || !maskAt(r + 1, c) || !maskAt(r, c - 1) || !maskAt(r, c + 1)))
        outlineMask[r] |= 0x8000 >> c;
    }
  }
}

void spawnPt(float x, float y, float vx, float vy, uint8_t kind, uint16_t col, float life = 1.0f) {
  for (auto& p : pts) {
    if (p.life <= 0) {
      p.x = x; p.y = y; p.vx = vx; p.vy = vy;
      p.kind = kind; p.col = col; p.life = life;
      return;
    }
  }
}

void petSay(const char* s, uint32_t durMs = 3400) {
  if (!s || !s[0]) return;
  strncpy(pet.bub, s, sizeof(pet.bub) - 1);
  pet.bub[sizeof(pet.bub) - 1] = 0;
  pet.bubOn = true;
  pet.bubUntil = millis() + durMs;
}

uint16_t petLevel() { return 1 + (pet.xp / 50); }
void addPetXP(uint16_t n) { pet.xp += n; if (pet.xp > 50000) pet.xp = 50000; }

// ============================== WEB SERVER ==========================
ESP8266WebServer server(80);

const char PAGE[] PROGMEM = R"rawliteral(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1,maximum-scale=1">
<title>Desk Companion</title><style>
:root{--bg:#070a18;--p:#121833;--p2:#1a2248;--b:#253060;--a:#18e0ff;--a2:#ff4ea6;--g:#3cff9c;--t:#ecf2ff;--d:#7c8bc0}
*{box-sizing:border-box}
body{margin:0 auto;max-width:540px;padding:14px;font:14px/1.35 system-ui,-apple-system,sans-serif;color:var(--t);min-height:100vh;background:radial-gradient(120% 70% at 50% -10%,#1f1858,var(--bg))}
header{display:flex;justify-content:space-between;align-items:center;margin:2px 2px 12px}
h1{font-size:19px;margin:0;letter-spacing:.3px}h1 span{color:var(--a)}
.badge{font-size:11px;padding:4px 10px;border-radius:99px;background:#1e2650;color:var(--d);font-weight:600}.on{background:#0b3b2c;color:var(--g)}
.card{background:linear-gradient(180deg,#151c3c,#101630);border:1px solid var(--b);border-radius:16px;padding:13px;margin-bottom:11px;box-shadow:0 6px 20px rgba(0,0,0,.22)}
.hd{display:flex;justify-content:space-between;align-items:center;color:var(--d);font-size:12px;font-weight:600;text-transform:uppercase;letter-spacing:.6px;margin-bottom:8px}
.hd b{color:var(--t);font-size:13px;text-transform:none;letter-spacing:0}
.grid{display:grid;gap:7px}.g4{grid-template-columns:repeat(4,1fr)}.g3{grid-template-columns:repeat(3,1fr)}.g2{grid-template-columns:repeat(2,1fr)}
button{font:inherit;font-size:13px;font-weight:600;color:var(--t);background:#1b2452;border:1px solid #2e3b76;border-radius:11px;padding:10px 6px;cursor:pointer;transition:.12s}
button:hover{border-color:#4b5fb0}button:active{transform:scale(.96)}
button.act{background:linear-gradient(135deg,var(--a),#6a5cff);color:#041022;border:0}
button.pk{background:linear-gradient(135deg,var(--a2),#ff8855);color:#fff;border:0}
.bar{height:8px;border-radius:9px;background:#0a0f26;overflow:hidden;margin:4px 0 9px}
.bar i{display:block;height:100%;width:0;border-radius:9px;background:linear-gradient(90deg,var(--g),#ffc640,#ff4e58);background-size:460px 100%;transition:width .4s}
.bar.c i{background:linear-gradient(90deg,#18e0ff,#7c5cff)}
.bar.p i{background:linear-gradient(90deg,#ff4ea6,#ffb84d)}
.slrow{display:flex;align-items:center;gap:10px;margin:6px 0}
.slrow label{width:46px;font-size:12px;color:var(--d);font-weight:600}
.slrow input[type=range]{flex:1;margin:0;padding:0;accent-color:var(--a);background:transparent;border:0}
.slrow span{width:38px;text-align:right;font-size:12px;font-weight:700}
input[type=text],input[type=number]{width:100%;padding:10px 11px;border-radius:11px;border:1px solid #2c3770;background:#0b1028;color:var(--t);font:inherit}
.small{color:var(--d);font-size:12px;word-break:break-word}
.mtitle{font-size:15px;font-weight:700;margin:2px 0}.rowx{display:flex;justify-content:space-between;align-items:center;gap:8px}
.pill{display:inline-block;padding:2px 8px;border-radius:99px;background:#1e2956;color:var(--a);font-size:11px;font-weight:600}
footer{text-align:center;color:var(--d);font-size:12px;margin:12px 0 6px}
footer b{color:var(--a)}
</style></head><body>
<header><h1>Desk <span>Companion</span></h1><span id=on class=badge>PC offline</span></header>

<div class=card>
 <div class=hd>Screen <b id=clk>--:--</b></div>
 <div class="grid g4">
  <button id=s0 onclick=sc(0)>Clock</button>
  <button id=s1 onclick=sc(1)>PC</button>
  <button id=s2 onclick=sc(2)>Focus</button>
  <button id=s3 onclick=sc(3)>Pet</button>
 </div>
 <button id=s4 style="display:none;width:100%;margin-top:7px" class=pk onclick=sc(4)>Now Playing</button>
</div>

<div class=card id=musicCard style="display:none;border-color:#69306e">
 <div class=hd>Now Playing <span class=pill id=mapp>PC</span></div>
 <div class=mtitle id=mt>-</div>
 <div class=rowx><span class=small id=ma></span><span class=small id=mp></span></div>
 <div class="bar p" style="margin:7px 0 10px"><i id=mb></i></div>
 <div class="grid g3">
  <button onclick="pcmd('prev')">Prev</button>
  <button class=act onclick="pcmd('playpause')">Play / Pause</button>
  <button onclick="pcmd('next')">Next</button>
 </div>
</div>

<div class=card>
 <div class=hd>PC Telemetry <b id=extra></b></div>
 <div class=rowx><span class=small>CPU</span><b id=c>--</b></div><div class=bar><i id=cb></i></div>
 <div class=rowx><span class=small>RAM</span><b id=r>--</b></div><div class=bar><i id=rb></i></div>
 <div class=slrow><label>VOL</label><input id=vs type=range min=0 max=100 value=50 oninput="sv('v',this.value)" onchange="pcmd('vol:'+this.value)"><span id=vv>--</span></div>
 <div class=slrow><label>BRI</label><input id=bs type=range min=0 max=100 value=70 oninput="sv('b',this.value)" onchange="pcmd('bri:'+this.value)"><span id=bv>--</span></div>
 <div class="grid g2" style="margin-top:8px">
  <button onclick="pcmd('mute')">Mute Toggle</button>
  <button onclick="post('/notify','title=Test&t=Hello+from+Web!')">Test Toast</button>
 </div>
 <div class=small id=w style="margin-top:8px">-</div>
</div>

<div class=card>
 <div class=hd>Focus Timer <b id=ft>25:00</b></div>
 <div class="grid g4">
  <button onclick="foc('work')">25m</button>
  <button onclick="foc('short')">5m</button>
  <button onclick="foc('long')">15m</button>
  <button onclick="foc('sw')">Watch</button>
 </div>
 <div class="grid g2" style="margin-top:7px">
  <button id=fbtn class=act onclick="foc('toggle')">Start</button>
  <button onclick="foc('reset')">Reset</button>
 </div>
 <div class=small id=fd style="margin-top:6px">Sessions completed: 0</div>
</div>

<div class=card>
 <div class=hd>Companion Nova <b id=plv>Lv 1</b></div>
 <div class=rowx><span class=small>Happiness</span><b id=ph>--</b></div><div class="bar p"><i id=phb></i></div>
 <div class=rowx><span class=small>Energy</span><b id=pe>--</b></div><div class="bar c"><i id=peb></i></div>
 <div class="grid g4">
  <button onclick="pet('feed')">Feed</button>
  <button onclick="pet('play')">Play</button>
  <button onclick="pet('pet')">Pet</button>
  <button onclick="pet('sleep')">Sleep</button>
 </div>
 <button style="width:100%;margin-top:7px" onclick="pet('water')">Mark Water Drank</button>
</div>

<div class=card>
 <div class=hd>Message & Ticker</div>
 <input type=text id=m maxlength=70 placeholder="Type message for ticker & pet bubble...">
 <div class="grid g2" style="margin-top:7px">
  <button class=act onclick=sm()>Send Message</button>
  <button onclick=cm()>Clear</button>
 </div>
</div>

<div class=card>
 <div class=hd>Weather & Settings <b id=wt>--</b></div>
 <div class="grid g3">
  <input type=text id=city placeholder="City">
  <input type=text id=lat placeholder="Lat">
  <input type=text id=lon placeholder="Lon">
 </div>
 <div class="grid g3" style="margin-top:7px">
  <button onclick=swx()>Save City</button>
  <button id=b24 onclick="cfg('h24')">24H</button>
  <button id=brm onclick="cfg('rem')">Reminders</button>
 </div>
</div>

<div class=card>
 <div class=hd>Quick Canvas Stream</div>
 <canvas id=ac width=160 height=128 style="width:100%;image-rendering:pixelated;border:1px solid var(--b);border-radius:10px;background:#070b18"></canvas>
 <div class="grid g2" style="margin-top:7px">
  <button onclick=sendText()>Push Message</button>
  <button onclick=stopArt()>Back to UI</button>
 </div>
 <input type=file accept="image/*" style="margin-top:7px;font-size:12px" onchange=pickImg(event)>
</div>

<footer>Desk Companion v1.4 &bull; Created by <b>Mr.SG501</b> &bull; <span id=ip></span></footer>

<script>
const $=i=>document.getElementById(i);
const post=(u,b)=>fetch(u,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:b||''});
const sc=n=>post('/screen?n='+n),pet=a=>post('/pet?a='+a),foc=a=>post('/focus?a='+a),pcmd=c=>post('/pcmd?c='+encodeURIComponent(c));
const sm=()=>post('/msg','t='+encodeURIComponent($('m').value)),cm=()=>{$('m').value='';sm()};
const cfg=k=>post('/cfg?k='+k);
let dragV=0,dragB=0,cfgLoaded=false;
$('vs').onpointerdown=()=>dragV=1;$('vs').onpointerup=()=>dragV=0;
$('bs').onpointerdown=()=>dragB=1;$('bs').onpointerup=()=>dragB=0;
function sv(k,v){$(k+'v').textContent=v+'%'}
function swx(){post('/cfg','city='+encodeURIComponent($('city').value)+'&lat='+encodeURIComponent($('lat').value)+'&lon='+encodeURIComponent($('lon').value))}
async function tick(){try{
 const s=await(await fetch('/state')).json();
 for(let i=0;i<5;i++){const b=$('s'+i);if(b)b.className=(i==4?'pk ':'')+(s.s==i?'act':'')}
 $('s4').style.display=s.music?'block':'none';
 $('musicCard').style.display=s.music?'block':'none';
 $('mt').textContent=s.track||'-';$('mapp').textContent=s.app||'PC';
 $('ma').textContent=s.artist||'';
 $('mp').textContent=s.dur?Math.floor(s.pos/60)+':'+String(s.pos%60).padStart(2,'0')+' / '+Math.floor(s.dur/60)+':'+String(s.dur%60).padStart(2,'0'):'';
 $('mb').style.width=s.dur?Math.min(100,100*s.pos/s.dur)+'%':'0%';
 $('on').textContent=s.on?'PC online':'PC offline';$('on').className='badge'+(s.on?' on':'');
 $('clk').textContent=s.t;$('c').textContent=s.on?s.cpu+'%':'--';$('r').textContent=s.on?s.ram+'%':'--';
 $('cb').style.width=(s.on?s.cpu:0)+'%';$('rb').style.width=(s.on?s.ram:0)+'%';
 let ex=[];if(s.gpu>=0)ex.push('GPU '+s.gpu+'%');if(s.bat>=0)ex.push('BAT '+s.bat+'%'+(s.chg?'+':''));$('extra').textContent=ex.join(' · ');
 if(!dragV){$('vs').value=s.vol;$('vv').textContent=s.muted?'MUTE':s.vol+'%'}
 if(!dragB){$('bs').value=s.bright;$('bv').textContent=s.bright+'%'}
 $('w').textContent=s.on?(s.win||'(idle desktop)'):'Run: python pc_helper.py deskdisplay.local';
 $('ft').textContent=s.ft;$('fbtn').textContent=s.fr?'Pause':'Start';$('fd').textContent='Sessions completed: '+s.fd;
 $('plv').textContent='Lv '+s.lv+' · '+s.mood;$('ph').textContent=s.ph+'%';$('pe').textContent=s.pe+'%';
 $('phb').style.width=s.ph+'%';$('peb').style.width=s.pe+'%';
 $('wt').textContent=s.wxok?(s.temp+'°C '+s.city):'loading...';
 $('b24').textContent=s.h24?'24H':'12H';$('brm').textContent='Reminders: '+(s.rem?'ON':'OFF');
 $('brm').className=s.rem?'act':'';
 if(!cfgLoaded){$('city').value=s.city;$('lat').value=s.lat;$('lon').value=s.lon;cfgLoaded=true}
 $('ip').textContent=s.ip+' · heap '+s.heap+'B';
}catch(e){}setTimeout(tick,1100)}tick();
const ac=$('ac'),ax=ac.getContext('2d');
async function pushFrame(){
 const im=ax.getImageData(0,0,160,128).data,raw=new Uint8Array(40960);
 for(let i=0,j=0;i<im.length;i+=4){const v=((im[i]&248)<<8)|((im[i+1]&252)<<3)|(im[i+2]>>3);raw[j++]=v&255;raw[j++]=v>>8}
 const fd=new FormData();fd.append('frame',new Blob([raw]),'f.rgb565');
 await post('/media/on');await fetch('/frame',{method:'POST',body:fd});
}
function sendText(){const t=$('m').value||'Mr.SG501';ax.fillStyle='#080c1e';ax.fillRect(0,0,160,128);ax.textAlign='center';ax.textBaseline='middle';ax.fillStyle='#18e0ff';ax.font='bold 20px sans-serif';ax.fillText(t.slice(0,14),80,64);pushFrame()}
function pickImg(e){const f=e.target.files[0];if(!f)return;const im=new Image();im.onload=()=>{ax.fillStyle='#000';ax.fillRect(0,0,160,128);const q=Math.min(160/im.width,128/im.height);ax.drawImage(im,(160-im.width*q)/2,(128-im.height*q)/2,im.width*q,im.height*q);pushFrame()};im.src=URL.createObjectURL(f)}
function stopArt(){post('/media/off')}
</script></body></html>)rawliteral";

// ============================== HELPERS =============================
void copyAscii(char* dst, size_t n, const String& src) {
  size_t o = 0;
  for (size_t i = 0; i < src.length() && o + 1 < n; i++) {
    const uint8_t ch = (uint8_t)src[i];
    if (ch >= 32 && ch < 127) dst[o++] = (char)ch;
    else if (ch >= 0xC0) {
      // Skip UTF-8 continuation bytes so we emit a single '?'
      dst[o++] = '?';
      while (i + 1 < src.length() && (((uint8_t)src[i + 1]) & 0xC0) == 0x80) i++;
    }
  }
  dst[o] = 0;
}

void jesc(String& o, const char* s) {
  for (; *s; ++s) {
    if (*s == '"' || *s == '\\') o += '\\';
    if ((uint8_t)*s >= 32 && (uint8_t)*s < 127) o += *s;
  }
}

void toLowerCopy(char* dst, size_t n, const char* src) {
  size_t i = 0;
  for (; src[i] && i + 1 < n; i++) {
    char c = src[i];
    dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
  }
  dst[i] = 0;
}

uint16_t hashColor(const char* s) {
  uint32_t h = 2166136261u;
  for (; *s; s++) { h ^= (uint8_t)*s; h *= 16777619u; }
  static const uint16_t PAL[6] PROGMEM = {
    C(24, 224, 255), C(255, 78, 166), C(148, 108, 255),
    C(60, 255, 156), C(255, 178, 60), C(96, 176, 255)
  };
  return pgm_read_word(&PAL[h % 6]);
}

// Forward declarations
void gotoScreen(uint8_t n);
void petAction(const String& a);
void showMsg(const char* m);
void triggerPopup(uint8_t type, const char* title, const char* body, int value, bool muted, uint32_t durMs);
void formatFocusTime(char* buf, size_t n);

const char* moodName(uint8_t m) {
  switch (m) {
    case M_STRESS: return "STRESSED";
    case M_JAM:    return "JAMMING";
    case M_LOVE:   return "LOVED";
    case M_SLEEPY: return "SLEEPY";
    case M_FOCUS:  return "FOCUSED";
    case M_ALERT:  return "ALERT";
    case M_THIRST: return "WATER!";
    case M_PARTY:  return "PARTY!";
    default:       return "CALM";
  }
}

void triggerPopup(uint8_t type, const char* title, const char* body, int value, bool muted, uint32_t durMs) {
  const uint32_t now = millis();
  // Smoothly keep popup open without re-sliding if same slider type is already visible
  if (popup.type == type && now < popup.until && (type == 2 || type == 3)) {
    popup.until = now + durMs;
    popup.dur = durMs;
    popup.value = value;
    popup.muted = muted;
    return;
  }
  popup.type = type;
  strncpy(popup.title, title ? title : "", sizeof(popup.title) - 1);
  popup.title[sizeof(popup.title) - 1] = 0;
  strncpy(popup.text, body ? body : "", sizeof(popup.text) - 1);
  popup.text[sizeof(popup.text) - 1] = 0;
  popup.value = value;
  popup.muted = muted;
  popup.start = now;
  popup.until = now + durMs;
  popup.dur = durMs;
}

// Detect active PC app category for smart pet reactions
void classifyActiveWindow() {
  char low[72];
  toLowerCopy(low, sizeof(low), pc.win);
  uint8_t cat = 0;
  const char* react = nullptr;

  if (strstr(low, "visual studio") || strstr(low, "vs code") || strstr(low, "pycharm") ||
      strstr(low, "cursor") || strstr(low, "arduino") || strstr(low, "github") ||
      strstr(low, "terminal") || strstr(low, "powershell") || strstr(low, "cmd")) {
    cat = 1; react = "Nice coding!";
  } else if (strstr(low, "valorant") || strstr(low, "minecraft") || strstr(low, "roblox") ||
             strstr(low, "steam") || strstr(low, "counter-strike") || strstr(low, "gta") ||
             strstr(low, "fortnite") || strstr(low, "elden") || strstr(low, "epic games")) {
    cat = 3; react = "GL HF gamer!";
  } else if (strstr(low, "spotify") || strstr(low, "youtube") || strstr(low, "netflix") ||
             strstr(low, "vlc") || strstr(low, "music") || strstr(low, "prime video")) {
    cat = 2; react = "Chill vibes!";
  } else if (strstr(low, "whatsapp") || strstr(low, "discord") || strstr(low, "telegram") ||
             strstr(low, "slack") || strstr(low, "teams")) {
    cat = 4; react = "Chat time!";
  } else if (strstr(low, "task manager")) {
    cat = 0; react = "Checking CPU?";
  }

  if (react && cat != pc.appMood && !pet.manualSleep && !pet.hasReminder) {
    if (cat == 3 && focus.running && focus.mode == FM_WORK) {
      petSay("Focus mode!", 3800);
    } else {
      petSay(react, 3200);
    }
    pet.lastInt = millis();
  }
  pc.appMood = cat;
}

// ============================== HTTP HANDLERS =======================
void handleState() {
  char tbuf[8] = "--:--";
  if (clk.ok) snprintf(tbuf, sizeof(tbuf), "%c%c:%c%c", clk.d[0] == ' ' ? ' ' : clk.d[0], clk.d[1], clk.d[2], clk.d[3]);
  char fbuf[10];
  formatFocusTime(fbuf, sizeof(fbuf));
  char tempBuf[10];
  snprintf(tempBuf, sizeof(tempBuf), "%.0f", wx.temp);

  String o;
  o.reserve(780);
  o += F("{\"s\":"); o += screen;
  o += F(",\"on\":"); o += pc.online ? 1 : 0;
  o += F(",\"cpu\":"); o += (int)(pc.cpu + 0.5f);
  o += F(",\"ram\":"); o += (int)(pc.ram + 0.5f);
  o += F(",\"gpu\":"); o += pc.gpu;
  o += F(",\"bat\":"); o += pc.bat;
  o += F(",\"chg\":"); o += pc.chg ? 1 : 0;
  o += F(",\"win\":\""); jesc(o, pc.win);
  o += F("\",\"music\":"); o += pc.musicActive ? 1 : 0;
  o += F(",\"track\":\""); jesc(o, pc.track);
  o += F("\",\"artist\":\""); jesc(o, pc.artist);
  o += F("\",\"app\":\""); jesc(o, pc.app);
  o += F("\",\"pos\":"); o += (int)pc.pos;
  o += F(",\"dur\":"); o += (int)pc.duration;
  o += F(",\"vol\":"); o += pc.vol;
  o += F(",\"muted\":"); o += pc.muted ? 1 : 0;
  o += F(",\"bright\":"); o += pc.bright;
  o += F(",\"ft\":\""); o += fbuf;
  o += F("\",\"fr\":"); o += focus.running ? 1 : 0;
  o += F(",\"fd\":"); o += focus.doneCount;
  o += F(",\"lv\":"); o += petLevel();
  o += F(",\"mood\":\""); o += moodName(pet.mood);
  o += F("\",\"ph\":"); o += (int)(pet.happy + 0.5f);
  o += F(",\"pe\":"); o += (int)(pet.energy + 0.5f);
  o += F(",\"wxok\":"); o += wx.ok ? 1 : 0;
  o += F(",\"temp\":"); o += tempBuf;
  o += F(",\"city\":\""); jesc(o, wx.city);
  o += F("\",\"lat\":\""); jesc(o, wx.lat);
  o += F("\",\"lon\":\""); jesc(o, wx.lon);
  o += F("\",\"h24\":"); o += use24h ? 1 : 0;
  o += F(",\"rem\":"); o += remindersOn ? 1 : 0;
  o += F(",\"ip\":\""); o += WiFi.localIP().toString();
  o += F("\",\"heap\":"); o += ESP.getFreeHeap();
  o += F(",\"t\":\""); o += tbuf;
  o += F("\"}");
  server.send(200, "application/json", o);
}

void handlePC() {
  const uint32_t now = millis();
  pc.cpu = clampf(server.arg("cpu").toFloat(), 0, 100);
  pc.ram = clampf(server.arg("ram").toFloat(), 0, 100);
  if (server.hasArg("gpu")) pc.gpu = constrain(server.arg("gpu").toInt(), -1, 100);
  if (server.hasArg("bat")) pc.bat = constrain(server.arg("bat").toInt(), -1, 100);
  if (server.hasArg("chg")) pc.chg = server.arg("chg") == "1";

  copyAscii(pc.win, sizeof(pc.win), server.arg("win"));
  classifyActiveWindow();

  char oldTrack[72];
  strncpy(oldTrack, pc.track, sizeof(oldTrack) - 1);
  oldTrack[sizeof(oldTrack) - 1] = 0;

  copyAscii(pc.track, sizeof(pc.track), server.arg("track"));
  copyAscii(pc.artist, sizeof(pc.artist), server.arg("artist"));
  copyAscii(pc.app, sizeof(pc.app), server.arg("app"));
  if (strcmp(oldTrack, pc.track) != 0) {
    mqTrack = 0;
    mqArtist = 0;
    pc.trackHue = hashColor(pc.track[0] ? pc.track : "desk");
    if (pc.track[0]) pc.musicDismissed = false;
  }

  pc.musicPlaying = (server.arg("playing") == "1") && (pc.track[0] != 0);
  pc.pos = max(0.0f, server.arg("pos").toFloat());
  pc.duration = max(0.0f, server.arg("dur").toFloat());

  // Live volume & brightness change detection -> auto OSD slider popup!
  const int newVol = constrain(server.arg("vol").toInt(), 0, 100);
  const int newBri = constrain(server.arg("bright").toInt(), 0, 100);
  const bool newMute = server.hasArg("muted") ? (server.arg("muted") == "1") : false;

  if (pc.initOSD) {
    if (server.hasArg("vol") && (newVol != pc.vol || newMute != pc.muted)) {
      pc.lastVolAt = now;
      triggerPopup(2, newMute ? "MUTED" : "VOLUME", "", newVol, newMute, 2400);
      if (newMute) petSay("Shhh muted!", 2200);
      else if (newVol >= 90) petSay("Whoa loud!", 2200);
    }
    if (server.hasArg("bright") && abs(newBri - pc.bright) >= 1) {
      pc.lastBriAt = now;
      triggerPopup(3, "BRIGHTNESS", "", newBri, false, 2400);
      if (newBri >= 95) petSay("So bright!", 2200);
      else if (newBri <= 15) petSay("Cozy dim!", 2200);
    }
  } else {
    pc.dvol = newVol;
    pc.dbright = newBri;
    pc.initOSD = true;
  }
  pc.vol = newVol;
  pc.bright = newBri;
  pc.muted = newMute;

  pc.last = now;
  pc.histCpu[pc.hh] = (uint8_t)(pc.cpu + 0.5f);
  pc.histRam[pc.hh] = (uint8_t)(pc.ram + 0.5f);
  pc.hh = (pc.hh + 1) % 72;

  // Update peak CPU across history
  uint8_t pk = 0;
  for (int i = 0; i < 72; i++) if (pc.histCpu[i] > pk) pk = pc.histCpu[i];
  pc.cpuPeak = pk;

  // Respond with pending PC command (two-way control over free LAN!)
  if (pendingCmd[0]) {
    String resp;
    resp.reserve(48);
    resp = F("{\"cmd\":\"");
    jesc(resp, pendingCmd);
    resp += F("\"}");
    pendingCmd[0] = 0;
    server.send(200, "application/json", resp);
  } else {
    server.send(200, "application/json", F("{\"cmd\":\"\"}"));
  }
}

void handleNotify() {
  char title[24] = "";
  char body[60] = "";
  if (server.hasArg("title")) copyAscii(title, sizeof(title), server.arg("title"));
  copyAscii(body, sizeof(body), server.arg("t"));
  if (!body[0] && !title[0]) { server.send(200, "text/plain", "ok"); return; }

  // Backward compatible with v1.3 "Vol 65%" / "Bright 80%" strings
  if (strncmp(body, "Vol ", 4) == 0) {
    int v = constrain(atoi(body + 4), 0, 100);
    pc.vol = v;
    bool m = (strstr(body, "MUTE") != nullptr || strstr(body, "mute") != nullptr);
    pc.muted = m;
    triggerPopup(2, m ? "MUTED" : "VOLUME", "", v, m, 2400);
  } else if (strncmp(body, "Bright ", 7) == 0) {
    int b = constrain(atoi(body + 7), 0, 100);
    pc.bright = b;
    triggerPopup(3, "BRIGHTNESS", "", b, false, 2400);
  } else {
    triggerPopup(1, title[0] ? title : "NOTIFICATION", body, 0, false, 5200);
    pet.mood = M_ALERT;
    pet.until = millis() + 4000;
    pet.lastInt = millis();
    pet.vy = max(pet.vy, 95.0f);
    petSay(title[0] ? title : "New alert!", 3600);
  }
  server.send(200, "text/plain", "ok");
}

void handleScreen() {
  const int n = server.arg("n").toInt();
  if (n >= 0 && n < SC_COUNT) {
    if (n != SC_MUSIC && pc.musicActive) pc.musicDismissed = true;
    gotoScreen((uint8_t)n);
  }
  server.send(200, "text/plain", "ok");
}

void handleMsg() {
  char tmp[72];
  copyAscii(tmp, sizeof(tmp), server.arg("t"));
  showMsg(tmp);
  server.send(200, "text/plain", "ok");
}

void handlePet() {
  petAction(server.arg("a"));
  server.send(200, "text/plain", "ok");
}

void handlePcCmd() {
  char c[24];
  copyAscii(c, sizeof(c), server.arg("c"));
  if (c[0]) {
    queuePcCmd(c);
    // Instant local visual feedback for volume/brightness sliders!
    if (strncmp(c, "vol:", 4) == 0) {
      int v = constrain(atoi(c + 4), 0, 100);
      pc.vol = v; pc.muted = false;
      triggerPopup(2, "VOLUME", "", v, false, 2200);
    } else if (strncmp(c, "bri:", 4) == 0) {
      int b = constrain(atoi(c + 4), 0, 100);
      pc.bright = b;
      triggerPopup(3, "BRIGHTNESS", "", b, false, 2200);
    } else if (strcmp(c, "mute") == 0) {
      pc.muted = !pc.muted;
      triggerPopup(2, pc.muted ? "MUTED" : "VOLUME", "", pc.vol, pc.muted, 2200);
    }
  }
  server.send(200, "text/plain", "ok");
}

void setFocusMode(uint8_t mode) {
  focus.mode = mode;
  focus.running = false;
  focus.elapsedMs = 0;
  focus.lastTick = millis();
  if (mode == FM_WORK) focus.targetSec = 25 * 60;
  else if (mode == FM_SHORT) focus.targetSec = 5 * 60;
  else if (mode == FM_LONG) focus.targetSec = 15 * 60;
  else focus.targetSec = 0;
}

void handleFocus() {
  const String a = server.arg("a");
  if (a == "work") setFocusMode(FM_WORK);
  else if (a == "short") setFocusMode(FM_SHORT);
  else if (a == "long") setFocusMode(FM_LONG);
  else if (a == "sw") setFocusMode(FM_STOPWATCH);
  else if (a == "reset") setFocusMode(focus.mode);
  else if (a == "toggle") {
    focus.running = !focus.running;
    focus.lastTick = millis();
    if (focus.running && focus.mode == FM_WORK) petSay("Focus time!", 2600);
  }
  server.send(200, "text/plain", "ok");
}

void handleCfg() {
  if (server.hasArg("k")) {
    const String k = server.arg("k");
    if (k == "h24") use24h = !use24h;
    else if (k == "rem") {
      remindersOn = !remindersOn;
      if (!remindersOn) pet.hasReminder = false;
    }
  }
  if (server.hasArg("city") && server.arg("city").length() > 0) {
    copyAscii(wx.city, sizeof(wx.city), server.arg("city"));
  }
  if (server.hasArg("lat") && server.arg("lat").length() > 0) {
    copyAscii(wx.lat, sizeof(wx.lat), server.arg("lat"));
    wx.dirty = true;
  }
  if (server.hasArg("lon") && server.arg("lon").length() > 0) {
    copyAscii(wx.lon, sizeof(wx.lon), server.arg("lon"));
    wx.dirty = true;
  }
  server.send(200, "text/plain", "ok");
}

void handleMediaOn()    { mediaMode = true; server.send(200, "text/plain", "ok"); }
void handleMediaOff()   { mediaMode = false; server.send(200, "text/plain", "ok"); }
void handleMediaClear() { mediaMode = false; tft.fillScreen(BLACK); server.send(200, "text/plain", "ok"); }

// Reuses band.getBuffer() -> saves 5,120 bytes of ESP8266 DRAM!
void handleFrameUpload() {
  HTTPUpload& u = server.upload();
  uint8_t* raw = reinterpret_cast<uint8_t*>(band.getBuffer());
  constexpr uint16_t BAND_BYTES = W * BH * 2;
  if (u.status == UPLOAD_FILE_START) {
    mediaMode = true;
    mediaBytes = 0;
    mediaBandNo = 0;
  } else if (u.status == UPLOAD_FILE_WRITE) {
    for (size_t i = 0; i < u.currentSize; ++i) {
      raw[mediaBytes++] = u.buf[i];
      if (mediaBytes == BAND_BYTES) {
        if (mediaBandNo < (H / BH)) {
          tft.drawRGBBitmap(0, mediaBandNo * BH, band.getBuffer(), W, BH);
          mediaBandNo++;
        }
        mediaBytes = 0;
      }
    }
  }
}

// ============================== TOUCH INPUT =========================
bool tDown = false, tHoldFired = false;
uint32_t tT0 = 0;

void onHold() {
  if (booting) return;
  if (screen == SC_CLOCK) {
    use24h = !use24h;
    triggerPopup(1, "CLOCK", use24h ? "24-hour mode" : "12-hour mode", 0, false, 1800);
  } else if (screen == SC_FOCUS) {
    focus.running = !focus.running;
    focus.lastTick = millis();
    triggerPopup(1, "FOCUS", focus.running ? "Timer started" : "Timer paused", 0, false, 1600);
  } else if (screen == SC_PET) {
    if (pet.hasReminder) {
      pet.hasReminder = false;
      pet.remType = 0;
      pet.lastWater = millis();
      pet.lastEye = millis();
      addPetXP(10);
      pet.happy = clampf(pet.happy + 12, 0, 100);
      pet.st = P_HAPPY;
      pet.until = millis() + 2600;
      pet.vy = 165;
      petSay("Yay! Good job!", 2800);
    } else {
      petAction("pet");
    }
  } else if (screen == SC_MUSIC) {
    queuePcCmd("playpause");
    triggerPopup(1, "MEDIA", "Play / Pause", 0, false, 1400);
  } else if (screen == SC_PC) {
    queuePcCmd("mute");
    pc.muted = !pc.muted;
    triggerPopup(2, pc.muted ? "MUTED" : "VOLUME", "", pc.vol, pc.muted, 2000);
  }
}

void pollTouch(uint32_t now) {
  const bool s = (digitalRead(TOUCH_PIN) == (TOUCH_ACTIVE_HIGH ? HIGH : LOW));
  if (s && !tDown) {
    tDown = true;
    tHoldFired = false;
    tT0 = now;
  } else if (s && tDown && !tHoldFired && now - tT0 >= 650) {
    tHoldFired = true;
    onHold();
  } else if (!s && tDown) {
    tDown = false;
    const uint32_t d = now - tT0;
    if (!tHoldFired && d >= 25 && d < 650 && !booting) {
      // If music popup is active, tapping peeks back to normal screens without getting stuck
      if (screen == SC_MUSIC) {
        pc.musicDismissed = true;
        gotoScreen(prevScreen);
      } else {
        uint8_t next = (screen + 1) % BASE_SCREENS;
        gotoScreen(next);
      }
    }
  }
}

// ============================== LOGIC ===============================
void applyTheme() {
  const uint8_t key = booting ? 100 : (screen * 4 + (pet.night ? 1 : (pet.sunset ? 2 : 0)));
  if (key == themeKey) return;
  themeKey = key;
  if (booting) setGrad(C(18, 10, 48), C(4, 6, 20));
  else if (screen == SC_CLOCK) setGrad(C(24, 14, 64), C(6, 12, 36));
  else if (screen == SC_PC) setGrad(C(6, 28, 48), C(5, 10, 26));
  else if (screen == SC_FOCUS) setGrad(C(18, 14, 52), C(6, 18, 34));
  else if (screen == SC_MUSIC) setGrad(C(30, 10, 50), C(8, 10, 28));
  else if (pet.night) setGrad(C(10, 10, 44), C(50, 28, 88));
  else if (pet.sunset) setGrad(C(64, 38, 108), C(240, 122, 92));
  else setGrad(C(62, 148, 255), C(186, 228, 255));
}

void gotoScreen(uint8_t n) {
  mediaMode = false;
  if (n == SC_MUSIC && !pc.musicActive) n = SC_CLOCK;
  if (n == screen) return;
  if (screen != SC_MUSIC) prevScreen = screen;
  screen = n;
  trActive = true;
  trStart = millis();
  if (n == SC_PET) {
    pet.lastInt = millis();
    if (!pet.manualSleep && pet.st != P_PLAY) {
      pet.st = P_HAPPY;
      pet.until = millis() + 1400;
      pet.vy = 145;
    }
  }
}

void showMsg(const char* m) {
  strncpy(msg, m, sizeof(msg) - 1);
  msg[sizeof(msg) - 1] = 0;
  msgAt = millis();
  mqClock = 0;
  if (msg[0]) {
    pet.lastInt = millis();
    petSay(msg, 5000);
  }
}

void petAction(const String& a) {
  const uint32_t now = millis();
  pet.lastInt = now;
  if (a == "feed") {
    pet.manualSleep = false;
    pet.st = P_HAPPY;
    pet.until = now + 3200;
    pet.vy = 165;
    pet.happy = clampf(pet.happy + 14, 0, 100);
    pet.energy = clampf(pet.energy + 18, 0, 100);
    addPetXP(8);
    petSay("Yummy! Thanks!", 3000);
    for (int i = 0; i < 3; i++) spawnPt(80 + random(-14, 15), 54, random(-10, 11), -24 - random(10), 0, ACCENT2);
  } else if (a == "play") {
    pet.manualSleep = false;
    pet.st = P_PLAY;
    pet.until = now + 9000;
    pet.ballT = 0;
    pet.happy = clampf(pet.happy + 18, 0, 100);
    pet.energy = clampf(pet.energy - 8, 5, 100);
    addPetXP(12);
    petSay("Ball time!", 2500);
  } else if (a == "sleep") {
    pet.manualSleep = !pet.manualSleep;
    if (pet.manualSleep) {
      pet.st = P_SLEEP;
      petSay("Goodnight...", 2200);
    } else {
      pet.st = P_IDLE;
      pet.vy = 110;
      petSay("Wide awake!", 2400);
    }
  } else if (a == "water") {
    pet.hasReminder = false;
    pet.remType = 0;
    pet.lastWater = now;
    pet.happy = clampf(pet.happy + 10, 0, 100);
    addPetXP(10);
    pet.st = P_HAPPY;
    pet.until = now + 2600;
    pet.vy = 155;
    petSay("Hydrated! Nice!", 3000);
    spawnPt(80, 50, 0, -28, 3, ACCENT);
  } else {
    pet.manualSleep = false;
    pet.st = P_HAPPY;
    pet.until = now + 2600;
    pet.vy = 170;
    pet.happy = clampf(pet.happy + 9, 0, 100);
    addPetXP(5);
    static const char* purrs[4] = {"*purr* Love u!", "Hehe tickles!", "You're awesome!", "Best human!"};
    petSay(purrs[random(4)], 2800);
    for (int i = 0; i < 3; i++) spawnPt(80 + random(-14, 15), 52, random(-12, 13), -26 - random(8), 0, ACCENT2);
  }
}

const char* DAYS[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
const char* MONS[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

void updateClock() {
  const time_t t = time(nullptr);
  clk.ok = (t > 1700000000);
  if (!clk.ok) return;
  struct tm tmv;
  localtime_r(&t, &tmv);
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  clk.sub = tv.tv_usec / 1e6f;
  clk.sec = tmv.tm_sec;
  clk.hour = tmv.tm_hour;
  clk.min = tmv.tm_min;
  int h = tmv.tm_hour;
  clk.pm = h >= 12;
  if (!use24h) { h %= 12; if (h == 0) h = 12; }
  const char nd[4] = {
    (char)(use24h || h >= 10 ? '0' + h / 10 : ' '),
    (char)('0' + h % 10),
    (char)('0' + tmv.tm_min / 10),
    (char)('0' + tmv.tm_min % 10)
  };
  for (int i = 0; i < 4; i++) {
    if (nd[i] != clk.d[i]) {
      clk.prev[i] = clk.d[i];
      clk.d[i] = nd[i];
      clk.chg[i] = millis();
    }
  }
  snprintf(clk.date, sizeof(clk.date), "%s %02d %s", DAYS[tmv.tm_wday], tmv.tm_mday, MONS[tmv.tm_mon]);
}

void formatFocusTime(char* buf, size_t n) {
  const uint32_t sec = focus.elapsedMs / 1000;
  if (focus.mode == FM_STOPWATCH) {
    uint32_t m = sec / 60, s = sec % 60;
    snprintf(buf, n, "%02lu:%02lu", (unsigned long)m, (unsigned long)s);
  } else {
    uint32_t rem = (focus.targetSec > sec) ? (focus.targetSec - sec) : 0;
    snprintf(buf, n, "%02lu:%02lu", (unsigned long)(rem / 60), (unsigned long)(rem % 60));
  }
}

void updateFocus(uint32_t now) {
  if (!focus.running) { focus.lastTick = now; return; }
  uint32_t dt = now - focus.lastTick;
  focus.lastTick = now;
  focus.elapsedMs += dt;
  if (focus.mode != FM_STOPWATCH && focus.elapsedMs >= focus.targetSec * 1000UL) {
    focus.running = false;
    focus.elapsedMs = 0;
    focus.finishedAt = now;
    if (focus.mode == FM_WORK) {
      focus.doneCount++;
      addPetXP(25);
      pet.happy = clampf(pet.happy + 15, 0, 100);
      petSay("Focus complete!", 5000);
      triggerPopup(1, "FOCUS DONE!", "Take a short break!", 0, false, 6000);
    } else {
      petSay("Break over!", 4000);
      triggerPopup(1, "BREAK OVER", "Ready to focus?", 0, false, 5000);
    }
    pet.mood = M_PARTY;
    pet.until = now + 5000;
    pet.vy = 175;
    for (int i = 0; i < 6; i++) {
      spawnPt(80 + random(-20, 21), 46, random(-30, 31), -25 - random(22), 2,
              (i % 3 == 0) ? ACCENT : ((i % 3 == 1) ? ACCENT2 : WARN), 1.4f);
    }
  }
}

// Free Open-Meteo API weather fetch (no API key needed!)
const char* wxText(uint8_t code) {
  if (code == 0) return "Clear";
  if (code <= 2) return "Partly";
  if (code == 3) return "Cloudy";
  if (code <= 48) return "Fog";
  if (code <= 57) return "Drizzle";
  if (code <= 67) return "Rain";
  if (code <= 77) return "Snow";
  if (code <= 82) return "Showers";
  return "Storm";
}

bool fetchWeather() {
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFiClient client;
  client.setTimeout(1800);
  if (!client.connect("api.open-meteo.com", 80)) return false;

  String req;
  req.reserve(140);
  req += F("GET /v1/forecast?latitude=");
  req += wx.lat;
  req += F("&longitude=");
  req += wx.lon;
  req += F("&current_weather=true HTTP/1.1\r\nHost: api.open-meteo.com\r\nConnection: close\r\n\r\n");
  client.print(req);

  uint32_t t0 = millis();
  String body;
  body.reserve(420);
  // Skip headers cleanly by grabbing only after \r\n\r\n
  bool inBody = false;
  char tail[4] = {0, 0, 0, 0};
  while (millis() - t0 < 2200) {
    while (client.available()) {
      char c = (char)client.read();
      t0 = millis();
      if (!inBody) {
        tail[0] = tail[1]; tail[1] = tail[2]; tail[2] = tail[3]; tail[3] = c;
        if (tail[0] == '\r' && tail[1] == '\n' && tail[2] == '\r' && tail[3] == '\n') inBody = true;
      } else if (body.length() < 600) {
        body += c;
      }
    }
    if (!client.connected() && !client.available()) break;
    yield();
  }
  client.stop();

  int p = body.indexOf("\"current_weather\":");
  if (p < 0) return false;
  int pt = body.indexOf("\"temperature\":", p);
  int pc_ = body.indexOf("\"weathercode\":", p);
  if (pt < 0) return false;
  wx.temp = body.substring(pt + 14).toFloat();
  if (pc_ >= 0) wx.code = (uint8_t)body.substring(pc_ + 14).toInt();
  wx.ok = true;
  return true;
}

void updatePet(float dt, uint32_t now) {
  pet.night   = clk.ok && (clk.hour >= 19 || clk.hour < 6);
  pet.sunset  = clk.ok && (clk.hour >= 17 && clk.hour < 19);
  pet.bedtime = clk.ok && (clk.hour >= 23 || clk.hour < 6);

  // Slow stat drift (keeps companion alive & meaningful)
  if (now - pet.lastStatDecay > 45000) {
    pet.lastStatDecay = now;
    if (pet.st == P_SLEEP) {
      pet.energy = clampf(pet.energy + 4.0f, 0, 100);
    } else {
      pet.energy = clampf(pet.energy - 1.2f, 5, 100);
      pet.happy  = clampf(pet.happy - (pc.online ? 0.6f : 1.0f), 10, 100);
    }
  }

  // Desk wellness reminders (only when PC is online & not sleeping)
  if (remindersOn && pc.online && !pet.manualSleep && !pet.bedtime) {
    if (pet.lastWater == 0) pet.lastWater = now;
    if (pet.lastEye == 0) pet.lastEye = now;
    if (now - pet.lastWater > 45UL * 60000UL) {
      pet.lastWater = now;
      pet.hasReminder = true; pet.remType = 1;
      petSay("Drink water!", 15000);
      triggerPopup(1, "HYDRATION", "Time to drink water!", 0, false, 5000);
    } else if (now - pet.lastEye > 30UL * 60000UL) {
      pet.lastEye = now;
      pet.hasReminder = true; pet.remType = 2;
      petSay("Look away 20s!", 15000);
      triggerPopup(1, "EYE REST", "Look 20ft away for 20s", 0, false, 5000);
    }
  }

  // Low battery & high CPU warnings
  if (pc.online && pc.bat >= 0 && pc.bat <= 18 && !pc.chg && now - pet.lowBatWarn > 180000) {
    pet.lowBatWarn = now;
    petSay("Plug in charger!", 5000);
    triggerPopup(1, "BATTERY LOW", "Laptop battery under 18%", 0, false, 5000);
  }
  if (pc.online && pc.dcpu >= 88 && now - pet.hotWarn > 90000) {
    pet.hotWarn = now;
    petSay("CPU is hot!", 4000);
  }

  const bool wantSleep = pet.manualSleep || (pet.bedtime && now - pet.lastInt > 45000);
  if (pet.st == P_SLEEP && !wantSleep) { pet.st = P_IDLE; pet.vy = 95; }
  if (pet.st != P_SLEEP && pet.st != P_HAPPY && pet.st != P_PLAY && wantSleep) pet.st = P_SLEEP;
  if ((pet.st == P_HAPPY || pet.st == P_PLAY) && now > pet.until) pet.st = wantSleep ? P_SLEEP : P_IDLE;

  // Smart mood derived from PC, Focus timer, Reminders, and Popups
  if (now < focus.finishedAt + 5000 && focus.finishedAt > 0) pet.mood = M_PARTY;
  else if (popup.type == 1 && now < popup.until) pet.mood = M_ALERT;
  else if (pet.hasReminder) pet.mood = M_THIRST;
  else if (pet.st == P_HAPPY) pet.mood = M_LOVE;
  else if (pc.online && (pc.dcpu > 82 || pc.dram > 89 || (pc.bat >= 0 && pc.bat <= 15 && !pc.chg))) pet.mood = M_STRESS;
  else if (focus.running && focus.mode == FM_WORK) pet.mood = M_FOCUS;
  else if (pc.online && (pc.musicActive || pc.appMood == 2 || pc.appMood == 3)) pet.mood = M_JAM;
  else if (pc.online && pc.appMood == 1) pet.mood = M_FOCUS;
  else if (pet.st == P_SLEEP || pet.bedtime || pet.energy < 22) pet.mood = M_SLEEPY;
  else pet.mood = M_CALM;

  // Smooth spring jump + squash/stretch + sway
  pet.vy -= 920 * dt;
  pet.jy += pet.vy * dt;
  if (pet.jy <= 0) {
    if (pet.vy < -120) pet.sq = 0.24f;
    pet.jy = 0;
    pet.vy = 0;
    if (pet.st == P_HAPPY || pet.mood == M_PARTY) pet.vy = 165;
    else if (pet.mood == M_JAM && sinf(animT * 5.2f) > 0.92f) pet.vy = 78;
  }
  pet.sq = fmaxf(0, pet.sq - 4.8f * dt);
  const float stretch = clampf(fabsf(pet.vy) / 880.0f, 0, 0.20f);
  const float breathe = (pet.st == P_SLEEP) ? 0.05f * sinf(animT * 1.4f)
                      : (pet.mood == M_JAM) ? 0.04f * sinf(animT * 6.5f)
                      : (pet.mood == M_STRESS) ? 0.035f * sinf(animT * 9.0f)
                      : 0.024f * sinf(animT * 2.5f);
  pet.sy = 1.0f + stretch - pet.sq + breathe;
  pet.sx = 1.0f - stretch * 0.55f + pet.sq * 0.65f - breathe * 0.45f;
  pet.bodySway = (pet.mood == M_JAM || pet.mood == M_PARTY) ? 4.5f * sinf(animT * 5.0f) : 0;
  pet.earTwitch = (fmodf(animT, 4.7f) < 0.14f) ? 1.0f : 0.0f;

  // Eye gaze tracking
  pet.look = 0;
  pet.lookY = 0;
  if (pet.st == P_PLAY) {
    pet.ballT += dt;
    pet.ballX = 80 + 60 * sinf(pet.ballT * 1.6f);
    pet.ballY = fabsf(sinf(pet.ballT * 4.5f)) * 28;
    pet.look = pet.ballX < 62 ? -1 : (pet.ballX > 98 ? 1 : 0);
    if (pet.jy == 0 && fabsf(pet.ballX - 80) < 22 && pet.ballY > 10) pet.vy = 148;
  } else if (pet.bubOn) {
    pet.lookY = -1;
  } else if (pet.mood == M_CALM || pet.mood == M_FOCUS) {
    float g = sinf(animT * 0.55f);
    pet.look = g < -0.65f ? -1 : (g > 0.65f ? 1 : 0);
  }

  // Natural blink
  if (now >= pet.blinkAt) {
    pet.blinkEnd = now + 135;
    pet.blinkAt = now + 2200 + random(3400);
  }
  pet.eyesShut = (now < pet.blinkEnd);
  pet.tail = ((int)(animT * (pet.mood == M_JAM || pet.st == P_HAPPY ? 6.0f : 2.8f))) & 1;

  // Ambient mood particles
  if (now >= pet.nextFx) {
    if (pet.st == P_HAPPY || pet.mood == M_LOVE) {
      pet.nextFx = now + 450;
      spawnPt(80 + random(-18, 19), 48, random(-8, 9), -22, 0, ACCENT2, 1.1f);
    } else if (pet.mood == M_JAM) {
      pet.nextFx = now + 680;
      spawnPt(random(0, 2) ? 50 : 110, 56, random(-10, 11), -24, 1, random(0, 2) ? ACCENT : ACCENT2, 1.2f);
    } else if (pet.mood == M_PARTY) {
      pet.nextFx = now + 280;
      spawnPt(80 + random(-24, 25), 42, random(-22, 23), -24 - random(14), 2,
              random(0, 2) ? ACCENT : WARN, 1.2f);
    } else if (pet.mood == M_THIRST && pet.remType == 1) {
      pet.nextFx = now + 1200;
      spawnPt(108, 46, 0, -14, 3, ACCENT, 1.1f);
    } else if (pet.night && pet.mood == M_CALM) {
      pet.nextFx = now + 1400;
      spawnPt(random(14, 146), random(48, 96), random(-8, 9), -8, 4, C(255, 240, 140), 1.6f);
    }
  }
  for (auto& p : pts) {
    if (p.life > 0) {
      p.x += p.vx * dt;
      p.y += p.vy * dt;
      if (p.kind == 2) p.vy += 45 * dt; // confetti gravity
      p.life -= 0.72f * dt;
    }
  }

  // Drift clouds gently
  for (int i = 0; i < 3; i++) {
    cloudX[i] += (4.5f + i * 2.1f) * dt;
    if (cloudX[i] > W + 14) cloudX[i] = -32;
  }

  // Bubble expiration
  if (pet.bubOn && now > pet.bubUntil && !pet.hasReminder) pet.bubOn = false;

  // Smart idle chirps when quiet
  if (!pet.bubOn && pet.st == P_IDLE && !pet.manualSleep && now >= pet.nextChat) {
    pet.nextChat = now + 19000 + random(20000);
    if (pet.mood == M_STRESS) petSay("Whew, heavy load!", 3200);
    else if (pet.mood == M_JAM) petSay("Good track!", 2800);
    else if (pet.mood == M_FOCUS) petSay("You got this!", 3000);
    else if (pet.mood == M_SLEEPY) petSay("*yawn* sleepy...", 3000);
    else if (wx.ok && wx.temp >= 34) petSay("Hot outside!", 3000);
    else if (wx.ok && wx.code >= 51) petSay("Rainy day~", 3000);
    else {
      static const char* const chirps[] = {"Hi! Tap me!", "Need a break?", "*purr*", "Staying sharp!", "All good here!"};
      petSay(chirps[random(5)], 2800);
    }
  }
}

void update(float dt, uint32_t now) {
  animT += dt;
  pc.online = (pc.last != 0) && (now - pc.last < PC_OFFLINE_MS);

  // Welcome back reaction when PC connects
  if (pc.online && !pc.wasOnline) {
    petSay("PC connected!", 3000);
    pet.lastInt = now;
  } else if (!pc.online && pc.wasOnline) {
    pc.musicPlaying = false;
  }
  pc.wasOnline = pc.online;

  // Smooth value interpolation
  const float k = clampf(dt * 7.5f, 0, 1);
  pc.dcpu += ((pc.online ? pc.cpu : 0) - pc.dcpu) * k;
  pc.dram += ((pc.online ? pc.ram : 0) - pc.dram) * k;
  pc.dvol += ((float)pc.vol - pc.dvol) * clampf(dt * 14.0f, 0, 1);
  pc.dbright += ((float)pc.bright - pc.dbright) * clampf(dt * 14.0f, 0, 1);

  // Smooth equalizer animation for Music screen
  for (int i = 0; i < 9; i++) {
    float target = pc.musicPlaying
      ? (0.22f + 0.78f * fabsf(sinf(animT * (4.2f + i * 0.45f) + i * 0.9f)) * (0.65f + 0.35f * sinf(animT * 2.1f + i)))
      : 0.08f;
    pc.eq[i] += (target - pc.eq[i]) * clampf(dt * 16.0f, 0, 1);
    if (pc.eq[i] >= pc.eqPeak[i]) pc.eqPeak[i] = pc.eq[i];
    else pc.eqPeak[i] = max(pc.eq[i], pc.eqPeak[i] - 0.55f * dt);
  }

  // Marquee scrolls
  mqClock += 26 * dt;
  mqPc += 26 * dt;
  mqTrack += 22 * dt;
  mqArtist += 20 * dt;

  // WiFi RSSI refresh
  if (now - rssiAt > 2500) {
    rssiAt = now;
    const long r = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : -127;
    wifiBars = r > -55 ? 4 : r > -65 ? 3 : r > -75 ? 2 : r > -85 ? 1 : 0;
  }

  updateClock();
  updateFocus(now);
  updatePet(dt, now);

  // Smart debounced auto-popup Music window!
  if (pc.musicPlaying) {
    pc.musicLostAt = 0;
    if (!pc.musicActive) {
      pc.musicActive = true;
      pc.musicDismissed = false;
      if (!booting && screen != SC_MUSIC) gotoScreen(SC_MUSIC);
    } else if (!booting && !pc.musicDismissed && screen != SC_MUSIC) {
      gotoScreen(SC_MUSIC);
    }
  } else if (pc.musicActive) {
    if (pc.musicLostAt == 0) pc.musicLostAt = now;
    if (now - pc.musicLostAt > MUSIC_STOP_GRACE || !pc.online) {
      pc.musicActive = false;
      pc.musicDismissed = false;
      pc.musicLostAt = 0;
      if (screen == SC_MUSIC) gotoScreen(prevScreen);
    }
  }

  // Advance elapsed position slightly between helper polls for silky progress bar
  if (pc.musicPlaying && pc.duration > 0 && pc.pos < pc.duration) {
    pc.pos = min(pc.duration, pc.pos + dt);
  }

  // Expire popup
  if (popup.type != 0 && now > popup.until + 200) popup.type = 0;

  // Free Open-Meteo weather update (retry fast if failed, 15 min when ok)
  const uint32_t wxInterval = wx.ok ? WEATHER_OK_MS : WEATHER_RETRY_MS;
  if (!booting && WiFi.status() == WL_CONNECTED && (wx.dirty || wx.at == 0 || now - wx.at > wxInterval)) {
    wx.dirty = false;
    wx.at = now;
    fetchWeather();
  }

  // Ticker strings
  if (msg[0]) snprintf(tkClock, sizeof(tkClock), "%s", msg);
  else if (pc.online && pc.win[0]) snprintf(tkClock, sizeof(tkClock), "%s", pc.win);
  else snprintf(tkClock, sizeof(tkClock), "%s.local  %s  |  by Mr.SG501", HOSTNAME, WiFi.localIP().toString().c_str());

  if (pc.online) snprintf(tkPc, sizeof(tkPc), "%s", pc.win[0] ? pc.win : "(Desktop idle)");
  else snprintf(tkPc, sizeof(tkPc), "Run: python pc_helper.py %s.local", HOSTNAME);

  if (trActive && now - trStart > 360) trActive = false;
  applyTheme();
}

// ============================== SHARED UI ===========================
void topBar(const char* title, const char* tag, int dot, bool showMiniClock) {
  rect(0, 0, W, 14, C(11, 15, 36));
  hl(0, 14, W, mix(C(0, 80, 120), ACCENT, 110));
  rect(3, 4, 3, 6, ACCENT);
  text(8, 4, title, 1, TEXT);

  // Compact mini clock on every secondary page!
  int rightLimit = (dot >= 0) ? 123 : 134;
  if (showMiniClock && clk.ok) {
    char mb[6];
    int i = 0;
    if (clk.d[0] != ' ') mb[i++] = clk.d[0];
    mb[i++] = clk.d[1];
    mb[i++] = (clk.sub < 0.5f) ? ':' : ' ';
    mb[i++] = clk.d[2];
    mb[i++] = clk.d[3];
    mb[i] = 0;
    text(rightLimit, 4, mb, 1, ACCENT, 2);
  }

  if (tag && tag[0]) {
    int titleEnd = 8 + (int)strlen(title) * 6 + 4;
    int maxX = (showMiniClock && clk.ok) ? (rightLimit - 32) : (rightLimit - 4);
    if (titleEnd + (int)strlen(tag) * 6 <= maxX) {
      text(titleEnd, 4, tag, 1, ACCENT2);
    }
  }

  if (dot >= 0) {
    const uint8_t pulse = dot ? 255 : (uint8_t)(120 + 135 * sinf(animT * 5.5f));
    disc(130, 7, 2, dot ? GOOD : mix(C(60, 10, 10), BAD, pulse));
  }
  for (int i = 0; i < 4; i++) {
    int bh = 2 + i * 2;
    rect(138 + i * 5, 11 - bh, 3, bh, i < wifiBars ? ACCENT : PANEL2);
  }
}

void pageDots(uint16_t on, uint16_t off) {
  const int count = pc.musicActive ? (int)SC_COUNT : (int)BASE_SCREENS;
  int tot = 0;
  for (int i = 0; i < count; i++) tot += (i == screen ? 12 : 4) + 4;
  int x = (W - (tot - 4)) / 2;
  for (int i = 0; i < count; i++) {
    int w = (i == screen) ? 12 : 4;
    uint16_t col = (i == SC_MUSIC) ? (i == screen ? ACCENT2 : mix(ACCENT2, off, 140)) : (i == screen ? on : off);
    rrect(x, 122, w, 4, 2, col);
    x += w + 4;
  }
}

void marquee(const char* s, float off, int x, int y, int w, int h, uint16_t col, uint16_t bg, uint16_t border, bool leftPadIcon) {
  const int padL = leftPadIcon ? 15 : 5;
  const int fit = (w - padL - 4) / 6;
  const int len = strlen(s);
  const int ty = y + (h - 7) / 2;
  rect(x, y, w, h, bg);
  if (len <= fit) {
    text(x + padL + (w - padL - 4) / 2, ty, s, 1, col, 1);
  } else {
    const int total = (len + 5) * 6;
    const int o = (int)off % total;
    text(x + padL - o, ty, s, 1, col);
    text(x + padL - o + total, ty, s, 1, col);
  }
  maskBg(0, y, x, h);
  maskBg(x + w, y, W - x - w, h);
  if (leftPadIcon) rect(x + 1, y + 1, padL - 2, h - 2, bg);
  else rect(x + 1, y + 1, 3, h - 2, bg);
  rect(x + w - 3, y + 1, 2, h - 2, bg);
  if (border) frame(x, y, w, h, border);
}

void drawWeatherIcon(int x, int y, uint8_t code) {
  if (code == 0) {
    disc(x, y, 4, C(255, 210, 60));
    disc(x, y, 2, C(255, 246, 170));
  } else if (code <= 2) {
    disc(x - 2, y - 2, 3, C(255, 210, 60));
    rrect(x - 3, y - 1, 9, 5, 2, C(210, 224, 245));
  } else if (code <= 48) {
    rrect(x - 5, y - 1, 11, 5, 2, C(170, 188, 218));
    rrect(x - 3, y - 4, 8, 4, 2, C(196, 212, 236));
  } else if (code <= 82) {
    rrect(x - 5, y - 3, 11, 4, 2, C(132, 152, 190));
    pix(x - 2, y + 2, ACCENT); pix(x + 2, y + 2, ACCENT);
    pix(x - 1, y + 4, ACCENT); pix(x + 3, y + 4, ACCENT);
  } else {
    rrect(x - 5, y - 3, 11, 4, 2, C(118, 128, 165));
    line(x + 1, y + 1, x - 2, y + 4, WARN);
    line(x - 2, y + 4, x + 2, y + 4, WARN);
  }
}

void drawMiniBar(int x, int y, int w, int h, float pct, uint16_t col, uint16_t bg) {
  rrect(x, y, w, h, h / 2, bg);
  int fw = (int)(clampf(pct, 0, 100) * (w - 2) / 100.0f + 0.5f);
  if (fw > 0) rrect(x + 1, y + 1, fw, h - 2, max(1, (h - 2) / 2), col);
}

// ============================== BOOT SCENE ==========================
void sceneBoot() {
  // Subtle twinkling starfield
  static const uint8_t BX[12] PROGMEM = {12, 28, 44, 66, 92, 118, 140, 150, 22, 132, 76, 102};
  static const uint8_t BY[12] PROGMEM = {10, 22, 8, 16, 12, 20, 10, 32, 68, 72, 98, 92};
  for (int i = 0; i < 12; i++) {
    uint8_t sx = pgm_read_byte(&BX[i]), sy = pgm_read_byte(&BY[i]);
    uint8_t lv = (uint8_t)(80 + 130 * (0.5f + 0.5f * sinf(animT * 3.0f + i * 1.4f)));
    pix(sx, sy, mix(grad[sy], ACCENT, lv));
  }

  // Stylized glowing emblem frame around DESK
  rrect(16, 20, 128, 40, 10, C(12, 16, 40));
  uint8_t p = (uint8_t)(120 + 135 * (0.5f + 0.5f * sinf(animT * 3.2f)));
  rrectO(16, 20, 128, 40, 10, mix(VIOLET, ACCENT, p));

  const char* t = "DESK";
  for (int i = 0; i < 4; i++) {
    const uint8_t sh = (uint8_t)(128 + 127 * sinf(animT * 4.0f - i * 0.85f));
    const char s[2] = {t[i], 0};
    text(26 + i * 28 + 2, 26 + 2, s, 4, C(8, 36, 70));
    text(26 + i * 28, 26, s, 4, mix(ACCENT, ACCENT2, sh));
  }

  text(80, 66, "COMPANION v1.4", 1, ACCENT, 1);

  // Smooth horizontal boot progress bar
  const float bp = clampf((millis() - bootT0) / (float)BOOT_MIN_MS, 0.0f, 1.0f);
  rrect(30, 80, 100, 5, 2, PANEL2);
  const int fw = max(4, (int)(98 * easeOut(bp)));
  rrect(31, 81, fw, 3, 1, mix(ACCENT, ACCENT2, (uint8_t)(bp * 200)));
  if (fw > 4) pix(30 + fw, 82, WHITE);

  const bool wifiOk = (WiFi.status() == WL_CONNECTED);
  text(80, 91, wifiOk ? "WIFI CONNECTED" : "CONNECTING WIFI...", 1, wifiOk ? GOOD : DIM, 1);

  // Clean prominent credit at launch page for Mr.SG501!
  hl(34, 106, 92, PANEL3);
  text(80, 112, "by Mr.SG501", 1, TEXT, 1);
}

// ============================== BIG CUSTOM CLOCK ====================
// Crisp 31x51 geometric rounded 7-segment digits (much bigger & smoother than Adafruit size=5!)
const uint8_t SEG_MAP[10] PROGMEM = {
  0b0111111, // 0
  0b0000110, // 1
  0b1011011, // 2
  0b1001111, // 3
  0b1100110, // 4
  0b1101101, // 5
  0b1111101, // 6
  0b0000111, // 7
  0b1111111, // 8
  0b1101111  // 9
};

void drawBigSegGlyph(char ch, int x, int y, uint16_t fg, uint16_t sh, uint16_t ghost) {
  const int Wd = 30, Hd = 50, T = 6;
  const uint8_t mask = (ch >= '0' && ch <= '9') ? pgm_read_byte(&SEG_MAP[ch - '0']) : 0;

  auto seg = [&](int sx, int sy, int sw, int shh, bool on) {
    if (on) {
      if (sh) rrect(sx + 1, sy + 2, sw, shh, 3, sh);
      rrect(sx, sy, sw, shh, 3, fg);
    } else if (ghost) {
      rrect(sx, sy, sw, shh, 3, ghost);
    }
  };

  // A, B, C, D, E, F, G
  seg(x + 4,      y,          Wd - 8, T,         (mask & 0x01) != 0); // A top
  seg(x + Wd - T, y + 4,      T,      Hd/2 - 5,  (mask & 0x02) != 0); // B top-right
  seg(x + Wd - T, y + Hd/2+1, T,      Hd/2 - 5,  (mask & 0x04) != 0); // C bot-right
  seg(x + 4,      y + Hd - T, Wd - 8, T,         (mask & 0x08) != 0); // D bottom
  seg(x,          y + Hd/2+1, T,      Hd/2 - 5,  (mask & 0x10) != 0); // E bot-left
  seg(x,          y + 4,      T,      Hd/2 - 5,  (mask & 0x20) != 0); // F top-left
  seg(x + 4,      y + Hd/2-3, Wd - 8, T,         (mask & 0x40) != 0); // G middle
}

void drawBigDigit(int i, int x, int y) {
  const uint32_t dt = millis() - clk.chg[i];
  const uint16_t bgc = grad[constrain(y + 24, 0, H - 1)];
  const uint16_t ghost = mix(bgc, PANEL2, 65);
  const uint16_t sh = mix(bgc, C(0, 60, 110), 170);
  const uint16_t col = (i >= 2) ? mix(TEXT, ACCENT, 45) : TEXT;

  if (clk.d[i] == ' ') return; // Clean blank leading zero in 12h mode

  if (dt < 260) {
    const float e = easeOut(dt / 260.0f);
    const int slide = (int)(8 * (1.0f - e));
    drawBigSegGlyph(clk.d[i], x, y + slide, mix(ACCENT, col, (uint8_t)(255 * e)), sh, ghost);
  } else {
    drawBigSegGlyph(clk.d[i], x, y, col, sh, ghost);
  }
}

void sceneClock() {
  topBar("DESK", (clk.ok && !use24h) ? (clk.pm ? "PM" : "AM") : nullptr, pc.online ? 1 : 0, false);

  if (!clk.ok) {
    text(80, 50, "SYNCING NTP TIME", 1, ACCENT, 1);
    text(80, 66, WiFi.status() == WL_CONNECTED ? "Please wait..." : "No WiFi", 1, DIM, 1);
    pageDots(ACCENT, DIM);
    return;
  }

  // HERO BIG CLOCK (y = 19..69 -> 50px tall!)
  const int ty = 19;
  drawBigDigit(0, 7, ty);
  drawBigDigit(1, 41, ty);
  drawBigDigit(2, 89, ty);
  drawBigDigit(3, 123, ty);

  // Smooth pulsing colon dots
  const uint8_t pulse = (uint8_t)(255 * (0.35f + 0.65f * (0.5f + 0.5f * cosf(clk.sub * 2 * PI))));
  const uint16_t cc = mix(C(26, 60, 108), ACCENT2, pulse);
  rrect(77, 31, 6, 6, 2, cc);
  rrect(77, 50, 6, 6, 2, cc);

  // Compact meta strip (Date pill + Seconds badge + Mini Weather chip)
  rrect(6, 75, 68, 14, 5, PANEL);
  rrectO(6, 75, 68, 14, 5, PANEL2);
  text(40, 78, clk.date, 1, ACCENT, 1);

  char sb[6];
  snprintf(sb, sizeof(sb), ":%02d", clk.sec);
  rrect(77, 75, 26, 14, 5, PANEL);
  rrectO(77, 75, 26, 14, 5, mix(PANEL2, ACCENT2, 120));
  text(90, 78, sb, 1, ACCENT2, 1);

  rrect(106, 75, 48, 14, 5, PANEL);
  rrectO(106, 75, 48, 14, 5, PANEL2);
  if (wx.ok) {
    char wt[10];
    snprintf(wt, sizeof(wt), "%.0fC", wx.temp);
    drawWeatherIcon(116, 82, wx.code);
    text(150, 78, wt, 1, TEXT, 2);
  } else {
    text(130, 78, "--C", 1, DIM, 1);
  }

  // Smart bottom card (replaces old seconds progress bar!)
  rrect(6, 93, 148, 25, 6, PANEL);
  rrectO(6, 93, 148, 25, 6, PANEL2);
  if (focus.running) {
    char fb[10];
    formatFocusTime(fb, sizeof(fb));
    text(12, 96, focus.mode == FM_WORK ? "FOCUS" : (focus.mode == FM_STOPWATCH ? "WATCH" : "BREAK"), 1, ACCENT);
    text(148, 96, fb, 1, GOOD, 2);
    float fq = (focus.mode != FM_STOPWATCH && focus.targetSec > 0)
      ? clampf(focus.elapsedMs / (focus.targetSec * 1000.0f), 0, 1) * 100.0f : 50.0f;
    drawMiniBar(48, 98, 60, 4, fq, focus.mode == FM_WORK ? ACCENT : GOOD, PANEL2);
  } else if (pc.online) {
    char tb[10];
    snprintf(tb, sizeof(tb), "C%d", (int)(pc.dcpu + 0.5f));
    text(11, 96, tb, 1, pc.dcpu > 80 ? BAD : GOOD);
    drawMiniBar(31, 98, 26, 4, pc.dcpu, pc.dcpu > 80 ? BAD : ACCENT, PANEL2);

    snprintf(tb, sizeof(tb), "R%d", (int)(pc.dram + 0.5f));
    text(62, 96, tb, 1, pc.dram > 85 ? WARN : VIOLET);
    drawMiniBar(82, 98, 26, 4, pc.dram, pc.dram > 85 ? WARN : VIOLET, PANEL2);

    snprintf(tb, sizeof(tb), pc.muted ? "MUTE" : "V%d", pc.vol);
    text(149, 96, tb, 1, pc.muted ? DIM : ACCENT2, 2);
  } else if (wx.ok) {
    char wline[30];
    snprintf(wline, sizeof(wline), "%s - %s", wx.city, wxText(wx.code));
    text(12, 96, wline, 1, TEXT);
    text(148, 96, "PC off", 1, DIM, 2);
  } else {
    text(12, 96, "Desk Companion", 1, TEXT);
    text(148, 96, "READY", 1, GOOD, 2);
  }

  hl(11, 105, 138, mix(PANEL, PANEL2, 160));
  // Subtle inline scrolling ticker inside bottom card (then re-draw outer border cleanly)
  marquee(tkClock, mqClock, 8, 107, 144, 10, msg[0] ? ACCENT : DIM, PANEL, 0, false);
  rrectO(6, 93, 148, 25, 6, PANEL2);

  pageDots(ACCENT, DIM);
}

// ============================== PC MONITOR ==========================
void drawBar(int x, int y, int w, int h, float pct, bool on) {
  rrect(x, y, w, h, 3, PANEL);
  const int fw = (int)(clampf(pct, 0, 100) * (w - 2) / 100.0f + 0.5f);
  for (int i = 0; i < fw; i++) {
    int idx = i * 147 / max(1, w - 2);
    vl(x + 1 + i, y + 1, h - 2, on ? barCol[idx] : C(50, 60, 96));
  }
  if (on && fw > 2) vl(x + fw, y + 1, h - 2, WHITE);
  rrectO(x, y, w, h, 3, PANEL2);
}

void scenePC() {
  topBar("PC MONITOR", nullptr, pc.online ? 1 : 0, true);
  const bool on = pc.online;
  char b[12];

  // CPU header & bar
  text(6, 19, "CPU", 1, ACCENT);
  if (on) {
    snprintf(b, sizeof(b), "PK %d%%", pc.cpuPeak);
    text(28, 19, b, 1, DIM);
    snprintf(b, sizeof(b), "%d%%", (int)(pc.dcpu + 0.5f));
  } else {
    strcpy(b, "--%");
  }
  text(154, 16, b, 2, on ? mix(GOOD, BAD, (uint8_t)clampf(pc.dcpu * 2.55f, 0, 255)) : DIM, 2);
  drawBar(6, 33, 148, 7, pc.dcpu, on);

  // Dual history graph (CPU filled cyan bars + RAM pink line!)
  rrect(6, 43, 148, 22, 3, C(9, 14, 34));
  rrectO(6, 43, 148, 22, 3, PANEL2);
  for (int x = 10; x < 150; x += 6) pix(x, 54, PANEL2); // subtle 50% dashed line

  int prevRy = -1;
  for (int i = 0; i < 72; i++) {
    const int idx = (pc.hh + i) % 72;
    const int gx = 8 + i * 2;
    const int ch = pc.histCpu[idx] * 18 / 100;
    if (ch > 0) rect(gx, 63 - ch, 2, ch, on ? mix(C(14, 72, 120), ACCENT, (uint8_t)(i * 255 / 71)) : C(30, 38, 70));
    const int ry = 63 - (pc.histRam[idx] * 18 / 100);
    if (on && prevRy >= 0) line(gx - 2, prevRy, gx, ry, ACCENT2);
    prevRy = ry;
  }

  // RAM header & bar
  text(6, 69, "RAM", 1, ACCENT2);
  if (on) snprintf(b, sizeof(b), "%d%%", (int)(pc.dram + 0.5f));
  else strcpy(b, "--%");
  text(154, 66, b, 2, on ? mix(GOOD, BAD, (uint8_t)clampf(pc.dram * 2.55f, 0, 255)) : DIM, 2);
  drawBar(6, 82, 148, 7, pc.dram, on);

  // Compact 3-chip telemetry strip (VOL | BRI | GPU or BAT)
  rrect(6, 92, 47, 11, 3, PANEL);
  rrectO(6, 92, 47, 11, 3, PANEL2);
  snprintf(b, sizeof(b), pc.muted ? "MUTED" : "V:%d%%", pc.vol);
  text(29, 94, b, 1, pc.muted ? DIM : ACCENT, 1);

  rrect(56, 92, 47, 11, 3, PANEL);
  rrectO(56, 92, 47, 11, 3, PANEL2);
  snprintf(b, sizeof(b), "B:%d%%", pc.bright);
  text(79, 94, b, 1, WARN, 1);

  rrect(106, 92, 48, 11, 3, PANEL);
  rrectO(106, 92, 48, 11, 3, PANEL2);
  if (on && pc.bat >= 0) {
    snprintf(b, sizeof(b), pc.chg ? "CH%d%%" : "BT%d%%", pc.bat);
    text(130, 94, b, 1, (pc.bat <= 20 && !pc.chg) ? BAD : GOOD, 1);
  } else if (on && pc.gpu >= 0) {
    snprintf(b, sizeof(b), "G:%d%%", pc.gpu);
    text(130, 94, b, 1, VIOLET, 1);
  } else {
    text(130, 94, on ? (pc.dcpu > 80 ? "HOT!" : "OK") : "OFF", 1, on ? (pc.dcpu > 80 ? BAD : GOOD) : DIM, 1);
  }

  // Active window marquee
  marquee(tkPc, mqPc, 6, 106, 148, 13, on ? TEXT : DIM, PANEL, PANEL2, true);
  frame(9, 109, 9, 7, on ? ACCENT : DIM);
  hl(9, 111, 9, on ? ACCENT : DIM);

  pageDots(ACCENT, DIM);
}

// ============================== FOCUS TIMER =========================
void drawRingArc(int cx, int cy, int rOut, int rIn, float progress, uint16_t fg, uint16_t track) {
  const int y0 = max(OY, cy - rOut - 1);
  const int y1 = min(OY + BH - 1, cy + rOut + 1);
  const int rOut2 = rOut * rOut;
  const int rIn2 = rIn * rIn;
  const float lim = clampf(progress, 0.0f, 1.0f) * 2.0f * PI;
  for (int y = y0; y <= y1; y++) {
    int dy = y - cy;
    int dy2 = dy * dy;
    for (int x = cx - rOut; x <= cx + rOut; x++) {
      int dx = x - cx;
      int d2 = dx * dx + dy2;
      if (d2 <= rOut2 && d2 >= rIn2) {
        float ang = atan2f((float)dx, (float)(-dy));
        if (ang < 0) ang += 2.0f * PI;
        band.drawPixel(x, y - OY, (ang <= lim) ? fg : track);
      }
    }
  }
}

void sceneFocus() {
  const char* mtag = (focus.mode == FM_WORK) ? "WORK" : (focus.mode == FM_SHORT ? "BREAK" : (focus.mode == FM_LONG ? "LONG" : "SW"));
  topBar("FOCUS", mtag, pc.online ? 1 : 0, true);

  float q = 0.0f;
  uint16_t ringCol = (focus.mode == FM_WORK) ? ACCENT : (focus.mode == FM_STOPWATCH ? ACCENT2 : GOOD);
  if (focus.mode == FM_STOPWATCH) {
    q = fmodf(focus.elapsedMs / 60000.0f, 1.0f);
  } else if (focus.targetSec > 0) {
    q = clampf(focus.elapsedMs / (focus.targetSec * 1000.0f), 0.0f, 1.0f);
  }

  // Smooth circular progress ring
  drawRingArc(42, 60, 31, 24, q, ringCol, PANEL2);
  // Glowing head dot on arc
  float ha = q * 2.0f * PI - PI / 2.0f;
  if (q > 0.01f) disc(42 + (int)(cosf(ha) * 27.5f), 60 + (int)(sinf(ha) * 27.5f), 3, WHITE);

  char buf[16];
  snprintf(buf, sizeof(buf), "#%u", focus.doneCount + 1);
  text(42, 51, buf, 1, DIM, 1);
  text(42, 62, focus.running ? "RUN" : "PAUSE", 1, focus.running ? ringCol : WARN, 1);

  // Right-side big countdown readout
  formatFocusTime(buf, sizeof(buf));
  text(118, 34, buf, 2, TEXT, 1);

  rrect(82, 56, 72, 14, 5, PANEL);
  rrectO(82, 56, 72, 14, 5, ringCol);
  const char* label = (focus.mode == FM_WORK) ? "WORK 25m" :
                      (focus.mode == FM_SHORT) ? "SHORT 5m" :
                      (focus.mode == FM_LONG) ? "LONG 15m" : "STOPWATCH";
  text(118, 59, label, 1, ringCol, 1);

  snprintf(buf, sizeof(buf), "DONE: %u", focus.doneCount);
  text(118, 76, buf, 1, GOOD, 1);

  text(118, 88, focus.running ? "Hold: Pause" : "Hold: Start", 1, DIM, 1);

  // Bottom status bar
  rrect(6, 102, 148, 15, 5, PANEL);
  rrectO(6, 102, 148, 15, 5, PANEL2);
  const char* tip = (focus.running && focus.mode == FM_WORK && pc.appMood == 3)
    ? "Game open - stay focused!"
    : (focus.running ? "Deep work in progress..." : "Use Web UI to switch mode");
  text(80, 106, tip, 1, (focus.running && pc.appMood == 3) ? WARN : DIM, 1);

  pageDots(ACCENT, DIM);
}

// ============================== MUSIC AUTO-POPUP ====================
void sceneMusic() {
  char tag[10] = "";
  if (pc.app[0]) { strncpy(tag, pc.app, 7); tag[7] = 0; }
  topBar("PLAYING", tag[0] ? tag : nullptr, 1, true);

  // Left: Dynamic Vinyl Record pedestal
  const uint16_t hc = pc.trackHue;
  rrect(8, 22, 52, 52, 9, PANEL);
  rrectO(8, 22, 52, 52, 9, mix(hc, WHITE, 55));

  const int cx = 34, cy = 48;
  disc(cx, cy, 22, C(16, 18, 30));
  circleO(cx, cy, 19, C(42, 48, 72));
  circleO(cx, cy, 15, C(34, 38, 60));
  circleO(cx, cy, 11, C(46, 52, 78));

  // Rotating specular groove sheen
  const float a = animT * (pc.musicPlaying ? 2.6f : 0.0f);
  line(cx + (int)(cosf(a) * 9), cy + (int)(sinf(a) * 9),
       cx + (int)(cosf(a) * 19), cy + (int)(sinf(a) * 19), mix(hc, WHITE, 120));
  line(cx - (int)(cosf(a) * 9), cy - (int)(sinf(a) * 9),
       cx - (int)(cosf(a) * 19), cy - (int)(sinf(a) * 19), mix(hc, PANEL2, 160));

  disc(cx, cy, 8, hc);
  disc(cx, cy, 2, C(12, 14, 24));

  // Right: Equalizer spectrum with falling peak-hold caps
  rrect(66, 22, 86, 38, 6, C(12, 14, 34));
  rrectO(66, 22, 86, 38, 6, PANEL2);
  for (int i = 0; i < 9; i++) {
    const int bx = 71 + i * 9;
    const int h = max(2, (int)(pc.eq[i] * 28));
    const int py = 56 - max(2, (int)(pc.eqPeak[i] * 28));
    rect(bx, 56 - h, 5, h, (i & 1) ? hc : mix(ACCENT, ACCENT2, (uint8_t)(i * 28)));
    hl(bx, py - 1, 5, WHITE);
  }

  // Play badge + Volume micro-bar under EQ
  rrect(66, 63, 86, 11, 4, PANEL);
  if (pc.musicPlaying) {
    tri(71, 65, 71, 71, 76, 68, GOOD);
  } else {
    rect(71, 65, 2, 6, WARN); rect(74, 65, 2, 6, WARN);
  }
  char vb[8];
  snprintf(vb, sizeof(vb), pc.muted ? "M" : "%d", pc.vol);
  drawMiniBar(82, 66, 48, 5, pc.muted ? 0 : pc.dvol, pc.muted ? DIM : hc, PANEL2);
  text(149, 65, vb, 1, pc.muted ? DIM : TEXT, 2);

  // Track title & Artist (auto-scrolling!)
  marquee(pc.track[0] ? pc.track : "Waiting for audio...", mqTrack, 8, 79, 144, 12, TEXT, PANEL, 0, false);
  marquee(pc.artist[0] ? pc.artist : (pc.app[0] ? pc.app : "PC Media"), mqArtist, 8, 92, 144, 11, DIM, C(12, 14, 34), 0, false);

  // Progress bar with glowing playhead dot
  const float q = (pc.duration > 0) ? clampf(pc.pos / pc.duration, 0, 1) : 0;
  rrect(8, 106, 144, 5, 2, PANEL2);
  const int pw = (int)(144 * q);
  if (pw > 0) rrect(8, 106, pw, 5, 2, hc);
  disc(8 + pw, 108, 3, WHITE);

  int ps = (int)pc.pos, ds = (int)pc.duration;
  char tm[14];
  snprintf(tm, sizeof(tm), "%d:%02d", ps / 60, ps % 60);
  text(8, 114, tm, 1, DIM);
  if (ds > 0) {
    snprintf(tm, sizeof(tm), "-%d:%02d", max(0, ds - ps) / 60, max(0, ds - ps) % 60);
    text(152, 114, tm, 1, DIM, 2);
  } else {
    text(152, 114, "LIVE", 1, ACCENT2, 2);
  }

  pageDots(ACCENT, DIM);
}

// ============================== PET SCENE (NOVA) ====================
const uint8_t STAR_X[14] PROGMEM = {8, 28, 50, 72, 98, 116, 14, 42, 126, 148, 86, 22, 152, 62};
const uint8_t STAR_Y[14] PROGMEM = {20, 38, 22, 30, 18, 44, 58, 70, 62, 42, 74, 84, 80, 90};

void drawHeart(int x, int y, uint16_t c) {
  static const uint8_t hp[5] = {0b01010, 0b11111, 0b11111, 0b01110, 0b00100};
  for (int r = 0; r < 5; r++)
    for (int k = 0; k < 5; k++)
      if (hp[r] & (0x10 >> k)) rect(x + k * 2, y + r * 2, 2, 2, c);
}

void drawNote(int x, int y, uint16_t c) {
  rect(x + 3, y, 2, 7, c);
  rect(x + 3, y, 4, 2, c);
  disc(x + 2, y + 7, 2, c);
}

void drawSprite(float cx, float groundY) {
  const float cw = 4.0f * pet.sx, ch = 4.0f * pet.sy;
  const float ox = cx - 8.0f * cw + pet.bodySway;
  const float oy = groundY - 16.0f * ch;

  auto X = [&](int c) { return (int)(ox + c * cw + 0.5f); };
  auto Y = [&](int r) { return (int)(oy + r * ch + 0.5f); };
  auto cell = [&](int c, int r, uint16_t col) {
    const int y1 = Y(r), y2 = Y(r + 1);
    if (y2 <= OY || y1 >= OY + BH) return;
    rect(X(c), y1, X(c + 1) - X(c), y2 - y1, col);
  };

  const uint16_t body  = C(255, 172, 62);
  const uint16_t shade = C(230, 134, 40);
  const uint16_t edge  = C(118, 56, 20);
  const uint16_t belly = C(255, 232, 186);
  const uint16_t ink   = C(36, 22, 24);
  const uint16_t pink  = C(255, 122, 158);
  const uint16_t cheek = C(255, 148, 132);

  // Wagging tail
  if (pet.tail) {
    cell(15, 13, edge); cell(15, 12, body); cell(15, 11, body); cell(15, 10, edge);
  } else {
    cell(15, 14, edge); cell(14, 13, body); cell(14, 12, body); cell(14, 11, edge);
  }

  // Body & ear shading
  for (int r = 0; r < 16; r++) {
    if (Y(r + 1) <= OY || Y(r) >= OY + BH) continue;
    for (int c = 0; c < 16; c++) {
      if (!maskAt(r, c)) continue;
      uint16_t col = (outlineMask[r] & (0x8000 >> c)) ? edge : body;
      if (col == body && r >= 10 && r <= 14 && c >= 5 && c <= 10) col = belly;
      if (col == body && r == 3 && (c == 7 || c == 8)) col = shade; // forehead tabby stripe
      if (col == body && (r == 4) && (c == 7 || c == 8)) col = shade;
      if (col == body && r == 14 && (c == 4 || c == 11)) col = shade;
      cell(c, r, col);
    }
  }

  // Inner ears (twitch occasionally!)
  cell(3, pet.earTwitch > 0.5f ? 1 : 2, pink);
  cell(12, 2, pink);

  // Little paw pads bouncing gently
  cell(4, 15, edge); cell(5, 15, belly);
  cell(10, 15, belly); cell(11, 15, edge);

  // Cheek blushes
  if (pet.mood == M_LOVE || pet.mood == M_PARTY || pet.mood == M_JAM || pet.st == P_HAPPY) {
    cell(3, 8, cheek); cell(12, 8, cheek);
  }

  // Cool headphones when jamming to music!
  if (pet.mood == M_JAM) {
    for (int c = 3; c <= 12; c++) cell(c, 3, C(36, 42, 74));
    cell(2, 5, ACCENT2); cell(2, 6, ACCENT); cell(2, 7, ACCENT2);
    cell(13, 5, ACCENT2); cell(13, 6, ACCENT); cell(13, 7, ACCENT2);
  }

  // Eyes (9 distinct expressive faces!)
  const int lx = pet.look;
  const int ly = pet.lookY;
  const uint8_t m = pet.mood;

  if (pet.st == P_SLEEP || m == M_SLEEPY || (pet.eyesShut && m != M_LOVE && m != M_ALERT)) {
    // Closed sleepy / blinking eyes
    cell(4, 7, ink); cell(5, 7, ink);
    cell(10, 7, ink); cell(11, 7, ink);
    if (m == M_SLEEPY) { cell(4, 8, shade); cell(11, 8, shade); }
  } else if (m == M_LOVE) {
    // Sparkling heart eyes
    cell(4, 6, pink); cell(5, 6, pink); cell(4, 7, pink); cell(5, 7, pink);
    cell(10, 6, pink); cell(11, 6, pink); cell(10, 7, pink); cell(11, 7, pink);
    cell(4, 6, WHITE); cell(10, 6, WHITE);
  } else if (m == M_STRESS) {
    // Wide worried eyes + animated falling sweat drop!
    cell(4, 6, WHITE); cell(5, 6, ink); cell(4, 7, ink); cell(5, 7, WHITE);
    cell(10, 6, WHITE); cell(11, 6, ink); cell(10, 7, ink); cell(11, 7, WHITE);
    int swY = 3 + ((int)(animT * 5.0f) % 3);
    cell(13, swY, ACCENT); cell(13, swY + 1, WHITE);
  } else if (m == M_ALERT) {
    // Surprised wide eyes + exclamation badge!
    cell(4, 5, WHITE); cell(5, 5, WHITE); cell(4, 6, ink); cell(5, 6, ink); cell(4, 7, WHITE); cell(5, 7, WHITE);
    cell(10, 5, WHITE); cell(11, 5, WHITE); cell(10, 6, ink); cell(11, 6, ink); cell(10, 7, WHITE); cell(11, 7, WHITE);
    cell(14, 1, BAD); cell(14, 2, BAD); cell(14, 4, WARN);
  } else if (m == M_PARTY) {
    // Wink + sparkle celebrating!
    cell(4, 7, ink); cell(5, 6, ink); cell(6, 7, ink);
    cell(10, 6, ACCENT); cell(11, 6, WHITE); cell(10, 7, ink); cell(11, 7, ACCENT);
  } else if (m == M_JAM || pet.st == P_HAPPY) {
    // Joyful curved happy eyes
    cell(4, 7, ink); cell(5, 6, ink); cell(6, 7, ink);
    cell(9, 7, ink); cell(10, 6, ink); cell(11, 7, ink);
  } else if (m == M_FOCUS) {
    // Focused eyes wearing cute dark pixel glasses!
    cell(3, 6, C(28, 34, 64)); cell(4, 6, ink); cell(5, 6, ink); cell(6, 6, C(28, 34, 64));
    cell(7, 6, C(28, 34, 64)); cell(8, 6, C(28, 34, 64));
    cell(9, 6, C(28, 34, 64)); cell(10, 6, ink); cell(11, 6, ink); cell(12, 6, C(28, 34, 64));
    cell(4, 7, C(160, 232, 255)); cell(5, 7, ink);
    cell(10, 7, C(160, 232, 255)); cell(11, 7, ink);
  } else if (m == M_THIRST) {
    // Big pleading puppy eyes
    cell(4, 6, ink); cell(5, 6, ink); cell(4, 7, ink); cell(5, 7, ink);
    cell(4, 6, WHITE); cell(5, 7, C(140, 220, 255));
    cell(10, 6, ink); cell(11, 6, ink); cell(10, 7, ink); cell(11, 7, ink);
    cell(10, 6, WHITE); cell(11, 7, C(140, 220, 255));
  } else {
    // Classic curious expressive eyes with gaze tracking
    for (int dx = 0; dx < 2; dx++) {
      for (int dy = 0; dy < 2; dy++) {
        cell(4 + dx + lx, 6 + dy + ly, ink);
        cell(10 + dx + lx, 6 + dy + ly, ink);
      }
    }
    cell(4 + lx, 6 + ly, WHITE);
    cell(10 + lx, 6 + ly, WHITE);
  }

  // Cute pink nose
  cell(7, 8, pink);
  cell(8, 8, pink);

  // Expressive mouth per mood
  if (pet.st == P_SLEEP || m == M_SLEEPY) {
    if (sinf(animT * 2.2f) > 0.72f) { cell(7, 9, ink); cell(8, 9, ink); cell(7, 10, pink); }
    else { cell(7, 9, ink); cell(8, 9, ink); }
  } else if (m == M_STRESS) {
    cell(6, 10, ink); cell(7, 9, ink); cell(8, 9, ink); cell(9, 10, ink);
  } else if (m == M_ALERT) {
    cell(7, 9, ink); cell(8, 9, ink); cell(7, 10, ink); cell(8, 10, ink);
  } else if (m == M_LOVE || m == M_PARTY || pet.st == P_HAPPY) {
    cell(6, 9, ink); cell(7, 9, ink); cell(8, 9, ink); cell(9, 9, ink);
    cell(7, 10, pink); cell(8, 10, pink);
  } else if (m == M_JAM) {
    cell(6, 9, ink); cell(7, 10, pink); cell(8, 10, pink); cell(9, 9, ink);
  } else if (m == M_FOCUS) {
    cell(7, 9, ink); cell(8, 9, ink);
  } else {
    cell(6, 9, ink); cell(7, 9, ink); cell(8, 9, ink); cell(9, 9, ink);
  }
}

void scenePet() {
  char lv[8];
  snprintf(lv, sizeof(lv), "LV%u", petLevel());
  topBar("NOVA", lv, pc.online ? 1 : 0, true);

  const bool night = pet.night;
  const bool sunset = pet.sunset;

  // Sky celestial objects
  if (night) {
    for (int i = 0; i < 14; i++) {
      uint8_t sx = pgm_read_byte(&STAR_X[i]), sy = pgm_read_byte(&STAR_Y[i]);
      const uint8_t lv_ = (uint8_t)(100 + 145 * (0.5f + 0.5f * sinf(animT * 2.4f + i * 1.7f)));
      pix(sx, sy, mix(grad[sy], WHITE, lv_));
      if (lv_ > 225) pix(sx + 1, sy, mix(grad[sy], WHITE, 110));
    }
    disc(138, 28, 8, C(250, 244, 210));
    disc(142, 25, 7, grad[25]);
  } else {
    const uint16_t sunCol = sunset ? C(255, 160, 82) : C(255, 224, 90);
    const int sunY = sunset ? 42 : 28;
    disc(138, sunY, 8, sunCol);
    disc(138, sunY, 5, C(255, 246, 178));
    for (int i = 0; i < 8; i++) {
      const float a = animT * 0.6f + i * PI / 4;
      line(138 + (int)(cosf(a) * 11), sunY + (int)(sinf(a) * 11),
           138 + (int)(cosf(a) * 15), sunY + (int)(sinf(a) * 15), sunCol);
    }
  }

  // Drifting fluffy clouds
  for (int i = 0; i < 3; i++) {
    const int y = 38 + i * 13 + (i == 1 ? 5 : 0);
    const uint16_t cc = night ? mix(grad[y], C(130, 118, 200), 75)
                      : sunset ? mix(grad[y], C(255, 198, 168), 160)
                      : mix(grad[y], WHITE, 210);
    const int x = (int)cloudX[i];
    disc(x, y + 4, 5, cc); disc(x + 9, y, 6, cc); disc(x + 18, y + 4, 5, cc);
    rect(x, y + 4, 19, 5, cc);
  }

  // Ground grass gradient + swaying blades + flowers
  const uint16_t gtop = night ? C(24, 92, 58) : sunset ? C(58, 132, 74) : C(82, 204, 98);
  const uint16_t gbot = night ? C(10, 38, 28) : C(26, 98, 52);
  for (int y = 100; y < H; y++) hl(0, y, W, mix(gtop, gbot, (uint8_t)((y - 100) * 255 / 27)));
  hl(0, 100, W, night ? C(58, 148, 96) : C(140, 238, 140));
  for (int x = 4; x < W; x += 8) {
    const int sway = (int)roundf(sinf(animT * 2.1f + x * 0.1f));
    const int h = 2 + (x * 13) % 3;
    line(x, 100, x + sway, 100 - h, night ? C(40, 118, 76) : C(106, 224, 116));
  }
  static const uint8_t FX[4] = {46, 56, 104, 112};
  for (int i = 0; i < 4; i++) {
    const uint16_t fc = (i & 1) ? C(255, 118, 170) : C(255, 228, 86);
    rect(FX[i], 103, 2, 2, night ? mix(fc, BLACK, 90) : fc);
  }

  // Ground shadow under pet
  const int sw = max(20, 54 - (int)(pet.jy * 0.85f));
  rrect(80 - sw / 2 + (int)pet.bodySway, 98, sw, 5, 2, mix(gtop, BLACK, 120));

  // Bouncing play ball
  if (pet.st == P_PLAY) {
    const int bx = (int)pet.ballX, by = 99 - 5 - (int)pet.ballY;
    rrect(bx - 5, 98, 10, 3, 1, mix(gtop, BLACK, 90));
    disc(bx, by, 5, C(255, 72, 92));
    disc(bx - 2, by - 2, 1, WHITE);
  }

  // Pet sprite!
  drawSprite(80, 100 - pet.jy);

  // Mood particles
  for (auto& p : pts) {
    if (p.life <= 0) continue;
    uint16_t bg = grad[constrain((int)p.y, 0, H - 1)];
    uint16_t col = mix(bg, p.col, (uint8_t)clampf(p.life * 280, 0, 255));
    if (p.kind == 0) drawHeart((int)p.x, (int)p.y, col);
    else if (p.kind == 1) drawNote((int)p.x, (int)p.y, col);
    else if (p.kind == 2) rect((int)p.x, (int)p.y, 3, 3, col);
    else if (p.kind == 3) { disc((int)p.x, (int)p.y + 2, 2, col); tri((int)p.x - 2, (int)p.y + 2, (int)p.x + 2, (int)p.y + 2, (int)p.x, (int)p.y - 2, col); }
    else pix((int)p.x, (int)p.y, col);
  }

  // Floating Zzz when asleep
  if (pet.st == P_SLEEP) {
    for (int i = 0; i < 3; i++) {
      const float p = fmodf(animT * 0.45f + i * 0.33f, 1.0f);
      const int zx = 104 + (int)(p * 20 + sinf(p * 6 + i) * 2);
      const int zy = 58 - (int)(p * 30);
      text(zx, zy, "z", 1 + (i > 0), mix(WHITE, grad[constrain(zy, 0, H - 1)], (uint8_t)(p * 220)));
    }
  }

  // Speech bubble tucked cleanly BELOW the topBar (y=17..34) so zero overlap!
  if (pet.bubOn && pet.bub[0]) {
    const int bw = min(W - 8, (int)strlen(pet.bub) * 6 + 12);
    const int bx = constrain(80 - bw / 2, 4, W - bw - 4);
    rrect(bx, 17, bw, 15, 5, WHITE);
    rrectO(bx, 17, bw, 15, 5, C(120, 140, 196));
    tri(76, 31, 84, 31, 80, 36, WHITE);
    text(bx + bw / 2, 21, pet.bub, 1, C(24, 30, 64), 1);
  }

  // Clean companion stats strip on the grass (zero overlap with bubble!)
  drawMiniBar(6, 111, 36, 5, pet.happy, ACCENT2, mix(gbot, BLACK, 90));
  text(80, 109, moodName(pet.mood), 1, WHITE, 1);
  drawMiniBar(118, 111, 36, 5, pet.energy, ACCENT, mix(gbot, BLACK, 90));
  text(6, 103, "HAP", 1, mix(gtop, WHITE, 170));
  text(154, 103, "ENG", 1, mix(gtop, WHITE, 170), 2);

  pageDots(WHITE, mix(gbot, WHITE, 110));
}

// ============================== TRANSITION & OSD POPUPS =============
void overlayTransition(uint32_t now) {
  if (!trActive) return;
  const float p = easeOut((now - trStart) / 340.0f);
  const int edge = (int)(p * (W + 6)) - 3;
  const int e0 = max(0, edge);
  if (e0 < W) band.fillRect(e0, 0, W - e0, BH, BLACK);
  for (int i = 0; i < 4; i++) {
    const int x = edge - i;
    if (x >= 0 && x < W) band.drawFastVLine(x, 0, BH, mix(WHITE, ACCENT, (uint8_t)(i * 75)));
  }
}

void drawSpeakerIcon(int x, int y, int vol, bool muted, uint16_t col) {
  rect(x, y + 3, 3, 5, col);
  tri(x + 3, y + 3, x + 7, y, x + 7, y + 10, col);
  if (muted) {
    line(x + 9, y + 3, x + 13, y + 7, BAD);
    line(x + 13, y + 3, x + 9, y + 7, BAD);
  } else {
    if (vol > 5)  { pix(x + 9, y + 4, col); pix(x + 9, y + 5, col); pix(x + 9, y + 6, col); }
    if (vol > 40) { pix(x + 11, y + 3, col); pix(x + 11, y + 4, col); pix(x + 11, y + 5, col); pix(x + 11, y + 6, col); pix(x + 11, y + 7, col); }
    if (vol > 75) { pix(x + 13, y + 2, col); pix(x + 13, y + 5, col); pix(x + 13, y + 8, col); }
  }
}

void drawSunIcon(int x, int y, int bri, uint16_t col) {
  disc(x + 6, y + 5, 3, col);
  if (bri > 20) {
    pix(x + 6, y, col); pix(x + 6, y + 10, col);
    pix(x + 1, y + 5, col); pix(x + 11, y + 5, col);
  }
  if (bri > 55) {
    pix(x + 2, y + 1, col); pix(x + 10, y + 1, col);
    pix(x + 2, y + 9, col); pix(x + 10, y + 9, col);
  }
}

void drawPopup(uint32_t now) {
  if (popup.type == 0) return;

  // Smooth slide-in (180ms) and slide-out (180ms)
  float slide = 0.0f;
  if (now < popup.start + 180) slide = easeOut((now - popup.start) / 180.0f);
  else if (now < popup.until) slide = 1.0f;
  else if (now < popup.until + 180) slide = 1.0f - easeOut((now - popup.until) / 180.0f);
  else return;

  if (popup.type == 2 || popup.type == 3) {
    // Windows-11 style floating real-time VOLUME / BRIGHTNESS slider OSD!
    const int y = 128 - (int)(35 * slide);
    const int x = 14, w = 132, h = 26;
    const bool isVol = (popup.type == 2);
    const float val = isVol ? pc.dvol : pc.dbright;
    const int dispVal = isVol ? pc.vol : pc.bright;
    const uint16_t accent = isVol
      ? (popup.muted ? DIM : (dispVal >= 85 ? BAD : ACCENT))
      : WARN;

    rrect(x, y, w, h, 8, C(10, 14, 32));
    rrectO(x, y, w, h, 8, accent);

    if (isVol) drawSpeakerIcon(x + 6, y + 7, dispVal, popup.muted, accent);
    else drawSunIcon(x + 6, y + 7, dispVal, accent);

    // Real-time smooth slider bar + glowing round thumb knob!
    const int sx = x + 26, sy = y + 10, sw = 72, sh = 6;
    rrect(sx, sy, sw, sh, 3, PANEL2);
    const int fw = (int)(clampf(isVol && popup.muted ? 0 : val, 0, 100) * sw / 100.0f);
    if (fw > 0) rrect(sx, sy, fw, sh, 3, accent);
    disc(sx + fw, sy + 3, 4, WHITE);

    char pb[8];
    if (isVol && popup.muted) strcpy(pb, "MUTE");
    else snprintf(pb, sizeof(pb), "%d%%", dispVal);
    text(x + w - 6, y + 9, pb, 1, WHITE, 2);
  } else {
    // Sleek live Notification Toast (2-line wrapped text + timeout bar!)
    const int y = 128 - (int)(48 * slide);
    const int x = 8, w = 144, h = 38;
    const uint8_t pulse = (uint8_t)(160 + 95 * sinf(animT * 7));
    rrect(x, y, w, h, 8, C(12, 16, 40));
    rrectO(x, y, w, h, 8, mix(VIOLET, ACCENT, pulse));

    // Bell/alert dot badge
    disc(x + 10, y + 10, 4, ACCENT2);
    text(x + 18, y + 6, popup.title[0] ? popup.title : "NOTIFICATION", 1, ACCENT);

    // Wrap message cleanly across up to 2 lines (22 chars per line)
    char l1[24] = "", l2[24] = "";
    strncpy(l1, popup.text, 22); l1[22] = 0;
    if (strlen(popup.text) > 22) { strncpy(l2, popup.text + 22, 22); l2[22] = 0; }
    text(x + 8, y + 17, l1, 1, TEXT);
    if (l2[0]) text(x + 8, y + 26, l2, 1, DIM);

    // Toast countdown bar
    float rem = (popup.dur > 0 && now < popup.until) ? (float)(popup.until - now) / (float)popup.dur : 0;
    rrect(x + 6, y + h - 3, (int)((w - 12) * clampf(rem, 0, 1)), 2, 1, ACCENT);
  }
}

void renderFrame(uint32_t now) {
  if (mediaMode) return;
  for (OY = 0; OY < H; OY += BH) {
    for (int r = 0; r < BH; r++) band.drawFastHLine(0, r, W, grad[OY + r]);
    if (booting) sceneBoot();
    else if (screen == SC_CLOCK) sceneClock();
    else if (screen == SC_PC) scenePC();
    else if (screen == SC_FOCUS) sceneFocus();
    else if (screen == SC_PET) scenePet();
    else sceneMusic();
    overlayTransition(now);
    drawPopup(now);
    tft.drawRGBBitmap(0, OY, band.getBuffer(), W, BH);
  }
}

// ============================== SETUP / LOOP ========================
bool netStarted = false;
void startNetwork() {
  netStarted = true;
  configTime(TZ_OFFSET_SEC, 0, "pool.ntp.org", "time.nist.gov");
  MDNS.begin(HOSTNAME);
  MDNS.addService("http", "tcp", 80);

  server.on("/", HTTP_GET, []() { server.send_P(200, "text/html", PAGE); });
  server.on("/state", HTTP_GET, handleState);
  server.on("/pc", HTTP_POST, handlePC);
  server.on("/screen", handleScreen);
  server.on("/msg", handleMsg);
  server.on("/pet", handlePet);
  server.on("/pcmd", handlePcCmd);
  server.on("/focus", handleFocus);
  server.on("/cfg", handleCfg);
  server.on("/notify", HTTP_POST, handleNotify);
  server.on("/media/on", HTTP_POST, handleMediaOn);
  server.on("/media/off", HTTP_POST, handleMediaOff);
  server.on("/media/clear", HTTP_POST, handleMediaClear);
  server.on("/frame", HTTP_POST, []() { server.send(200, "text/plain", "ok"); }, handleFrameUpload);
  server.begin();
}

void setup() {
  Serial.begin(115200);
  pinMode(TOUCH_PIN, INPUT);
  tft.initR(TFT_TAB);
  tft.setSPISpeed(27000000);
  tft.setRotation(TFT_ROT);
  tft.fillScreen(BLACK);
  band.setTextWrap(false);
  buildPetMasks();

  for (int i = 0; i < 148; i++) {
    const int p = i * 255 / 147;
    barCol[i] = p < 150 ? mix(GOOD, WARN, (uint8_t)(p * 255 / 150))
                        : mix(WARN, BAD, (uint8_t)((p - 150) * 255 / 105));
  }
  for (auto& p : pts) p.life = 0;
  randomSeed(analogRead(A0) ^ micros());

  WiFi.mode(WIFI_STA);
  WiFi.hostname(HOSTNAME);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  bootT0 = millis();
  pet.lastInt = bootT0;
  pet.lastStatDecay = bootT0;
  applyTheme();
}

void loop() {
  const uint32_t now = millis();
  if (WiFi.status() == WL_CONNECTED && !netStarted) startNetwork();
  if (netStarted) {
    server.handleClient();
    MDNS.update();
  }
  pollTouch(now);

  static uint32_t lastFrame = 0;
  if (now - lastFrame < FRAME_MS) return;
  float dt = (now - lastFrame) / 1000.0f;
  lastFrame = now;
  if (dt > 0.1f) dt = 0.1f;

  if (booting && ((WiFi.status() == WL_CONNECTED && now - bootT0 > BOOT_MIN_MS) || now - bootT0 > 15000)) {
    booting = false;
    themeKey = 255;
    trActive = true;
    trStart = now;
  }

  update(dt, now);
  renderFrame(now);
}
