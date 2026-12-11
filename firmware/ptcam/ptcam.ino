// ptcam —— AMB82-MINI 多雲台同步紀錄系統的單機韌體（2026-12-11 起，獨立於天空相機／四足韌體）
//   每一台：SG90 雙軸雲台（D7 左右、D8 上下）＋相機＋麥克風＋SD 卡。多台在同一個區網（家裡 Wi-Fi 或手機熱點）下：
//     1. 對時：操作頁（手機或電腦瀏覽器）當共同時鐘，逐台量延遲後校正到毫秒級（/api/time）；有網路時開機另用 NTP 取秒級時間。
//     2. 定時開錄：/api/rec?at=<Unix 毫秒>&sec=<秒>，各台先備妥影音管線，等到同一個時刻才開始寫 MP4（存 SD 卡），
//        錄完在 MP4 旁寫一個同名 .json（預定開錄時刻、實際呼叫時刻、對時來源、雲台角度）。
//     3. 互找：每 3 秒 UDP 廣播自己的編號與 IP（埠 48282），/api/peers 回目前聽到的其他台，操作頁就能一次控制全部。
//   硬體設定：開放式雲台 v1c（amb82-multicam/cad/pantilt_open_v1c.py），12-11 實測左右 ±90、俯仰 -18～+45，
//             左右指令變大＝鏡頭往左，俯仰指令變大＝抬頭。
//   編譯：arduino-cli compile --fqbn realtek:AmebaPro2:Ameba_AMB82-MINI:04_CameraOption=f37,06_LoadNNModelSource=sd,07_OTAMode=Enable
//   OTA ：python3 /Users/Shared/deskcam/tools/deskcam.py --ip <IP> ota <ota.bin>（只有在家裡 Wi-Fi、電腦開著 :3000 時可用）
//   三個服務都直接用 lwIP socket（Ameba 的 WiFiServer 在沒資料時會卡住）。辨識與追蹤還沒放進來（之後的版本）。
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <FlashMemory.h>
#include "VideoStream.h"
#include "AudioStream.h"     // 一定要排在 AmebaFatFS.h 前面（fdk-aac 與 FatFS 的 INT 型別衝突）
#include "AudioEncoder.h"
#include "MP4Recording.h"
#include "AmebaFatFS.h"
#include "StreamIO.h"
#include "AmebaServo.h"
#include "NNObjectDetection.h"
#include "RTSP.h"
#include "VideoStreamOverlay.h"
#include "OTA.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include <math.h>
extern "C" {
#include <lwip/sockets.h>
#include <lwip/netdb.h>
void sys_reset(void);
}
#undef accept
#undef bind
#undef shutdown
#undef getpeername
#undef getsockname
#undef setsockopt
#undef getsockopt
#undef closesocket
#undef connect
#undef listen
#undef recv
#undef recvmsg
#undef recvfrom
#undef send
#undef sendmsg
#undef sendto
#undef socket
#undef select
#undef poll
#undef ioctlsocket
#undef inet_ntop
#undef inet_pton
#undef read
#undef readv
#undef write
#undef writev
#undef close
#undef fcntl
#undef ioctl
#include "secrets.h"            // WIFI_SSID、WIFI_PASS（家裡 Wi-Fi）；手機熱點的名稱密碼由使用者在操作頁填，存板上 Flash
#define OTA_BASE_CONNECT_HOOK ptWifiConnect
#define OTA_BASE_OWN_TRIGGER 1
#include "amb_ota_base.h"
#include "pt_page.h"

#define FW_VERSION "0.8.0"   // 0.8.0：衛兵模式（/api/sentry：沒看到追蹤對象就自動左右掃視整個可動範圍，看到就停下來跟）；追蹤預設值改為實測最穩的一組（速度 300°/s、加速度 1200°/s²、到位等待 0.1 秒、增益 85%）。0.7.3：追蹤到位後的等待時間可調（/api/track?settle=毫秒）。0.7.2：追蹤反應加快（到位後等 0.15 秒就接下一步，原本 0.4 秒；增益 60→75%）。0.7.1：環境掃描期間不觸發事件；SD 卡忙時每張最多等 20 秒。0.7.0：環境掃描（/api/scan：雲台掃過整個可動範圍，每個方向存一張照片到 P<編號>_<月日>_<時分秒>/，檔名帶角度，電腦再拼成環境圖）；狀態加上剩餘記憶體；自動清檔的保留空間可調。0.6.1：1080p 位元率提高到 4 Mbps；測試通知也會錄事件影片（方便驗證整條流程）。0.6.0：錄影與串流提高到 1920×1080；事件觸發錄影（/api/notify?clip=秒）；連續分段錄影（/api/rec?loop=1&sec=）重開機自動接續；SD 卡空間顯示與自動清最舊錄影（/api/cfg?autoclean=1）。0.5.0：RTSP 即時串流（rtsp://IP:554，H.264＋AAC）、畫面時間戳（/api/stream）、影像調整（/api/image）、開機連續失敗 3 次進安全模式（不啟動相機，只留無線更新）。0.4.0：預設點（/api/preset）、巡航（/api/patrol）、追蹤跟丟後自動回守望點；手動轉動後 15 秒內自動行為不介入。0.3.1：追蹤開關與對象存進 Flash，重開機 30 秒後自動恢復（通知也是）。0.3.0：事件通知（/api/notify、/api/events）：選定的對象出現時存一張照片到 SD 卡 E<編號>_<月日>/，並主動 POST 給設定好的電腦（由電腦轉傳通知）。0.2.2：開機自動網路校時改成自己送 SNTP（原本的 NTPClient 對不到時），精度約數十毫秒；操作頁對時仍會蓋過去。0.2.1：畫面方向設 180 度時改由感光元件直接轉正（影片、照片、偵測都是正的）；90／270 仍只轉預覽。0.2.0：定時拍攝（/api/lapse，JPEG 存 SD 卡資料夾，對時後各台在同一秒拍）、板上物件偵測與追蹤（/api/track，模型在 SD 卡，第一次用才啟動）、預覽改 1280x720。0.1.3：畫面方向設定（/api/cfg?rot=0|90|180|270，操作頁預覽照轉、影片本身不轉，方向寫進同名 .json）。0.1.2：自己接收更新指令（5000 埠 start_ota、/api/ota、SD 卡），不再啟動 OTA 程式庫的保活執行緒（它會把 POST 寫進正在服務的連線）；NTP 改用 time.stdtime.gov.tw。0.1.1：設定改成回應送出後才寫 Flash（寫入當下開著的連線會收到 OTA 保活訊息）；/api/time?adj 加 n=（同一個 n 只套用一次，可安全重送）
#define BEACON_PORT 48282

// ───────── 機構（開放式雲台 v1c，12-11 實測）─────────
#define SERVO_PAN_PIN  7
#define SERVO_TILT_PIN 8
#define PAN_MIN  -90
#define PAN_MAX   90
#define TILT_MIN -18      // 約 -21 鏡頭頂到叉架底板
#define TILT_MAX  45
#define SERVO_CENTER 90

// ───────── 設定（Flash）─────────
struct Cfg { uint32_t magic; uint8_t id; char name[24]; char hsSsid[33]; char hsPass[64]; uint8_t rot; uint8_t evOn; uint16_t evCool; uint8_t hookIp[4]; uint16_t hookPort; uint8_t trkOn; uint8_t trkClsP; uint8_t rsv[20]; };   // trkClsP＝類別＋2（0 代表沒存過＝人）   // rot：畫面要順時針轉幾個 90 度才是正的
struct Ev { int64_t t; int16_t cls, score, cx, cy; char name[16]; char file[28]; char clip[24]; uint8_t sent, test; };   // sent：0 沒設定電腦、1 已送達、2 送不到
const uint32_t CFG_MAGIC = 0x50544331;   // "PTC1"
Cfg cfg = {CFG_MAGIC, 0, "", "", "", 0, 0, 0, {0, 0, 0, 0}, 0, 0, 0, {0}};
volatile bool cfgDirty = false;
// 第二組設定（放在同一頁 Flash 的 512 位元組處，之後加欄位不動到第一組）
struct Cfg2 { uint32_t magic; int8_t preP[8], preT[8]; uint8_t preMask; uint8_t lostSec; uint8_t lostAct; uint8_t patrolOn; uint8_t dwell; uint8_t rtspOn, osdOn; int8_t bright; uint8_t contrast, sat, sharp, ldc, wdr, gray, imgSet, bootFail, clipSec, autoClean, loopOn, loopSec10, keepGb, sentry; uint8_t rsv[26]; };   // lostAct：0 停在原地、1 回守望點
const uint32_t CFG2_MAGIC = 0x50544332;
Cfg2 cfg2 = {CFG2_MAGIC, {0}, {0}, 0, 20, 1, 0, 8, 0, 0, 0, 50, 50, 50, 0, 0, 0, 0, 0, 0, 0, 0, 30, {0}};
bool safeMode = false;
extern "C" { int isp_set_orientation(int val); }
int dispRot() { return cfg.rot == 2 ? 0 : cfg.rot; }          // 180 度由感光元件轉掉，剩下要靠顯示端轉的角度（幾個 90 度）
void applyOrient() { isp_set_orientation(cfg.rot == 2 ? 3 : 0); }          // 由 loop() 寫入：寫 Flash 時不要有開著的 HTTP 連線
void cfgSaveNow() { memset(FlashMemory.buf, 0xFF, 0x1000); cfg.magic = CFG_MAGIC; memcpy(FlashMemory.buf, &cfg, sizeof(cfg)); cfg2.magic = CFG2_MAGIC; memcpy(FlashMemory.buf + 512, &cfg2, sizeof(cfg2)); FlashMemory.write(); }
void cfgLoad() {
  FlashMemory.begin(FLASH_MEMORY_APP_BASE, 0x1000); FlashMemory.read();
  Cfg c; memcpy(&c, FlashMemory.buf, sizeof(c));
  Cfg2 c2; memcpy(&c2, FlashMemory.buf + 512, sizeof(c2));
  if (c2.magic == CFG2_MAGIC) { cfg2 = c2; cfg2.lostSec = constrain(cfg2.lostSec, 5, 250); cfg2.dwell = constrain(cfg2.dwell, 3, 250); if (!cfg2.imgSet) { cfg2.bright = 0; cfg2.contrast = cfg2.sat = cfg2.sharp = 50; cfg2.ldc = cfg2.wdr = cfg2.gray = 0; } cfg2.loopSec10 = constrain(cfg2.loopSec10, 3, 60); if (cfg2.clipSec > 120) cfg2.clipSec = 0; if (cfg2.keepGb < 1 || cfg2.keepGb > 60) cfg2.keepGb = 1; }
  if (c.magic != CFG_MAGIC) return;
  cfg = c; cfg.name[sizeof(cfg.name) - 1] = 0; cfg.hsSsid[sizeof(cfg.hsSsid) - 1] = 0; cfg.hsPass[sizeof(cfg.hsPass) - 1] = 0;
  if (cfg.id > 9) cfg.id = 0;
  if (cfg.rot > 3) cfg.rot = 0;
}

// ───────── Wi-Fi：家裡與手機熱點輪流試 ─────────
volatile int wifiWhich = -1;              // 目前連上的是 0 家裡、1 熱點；-1 未連
void ptWifiConnect() {
  static int turn = 0; static char hs[33], hp[64]; static char ssid[] = WIFI_SSID; static char pass[] = WIFI_PASS;
  bool useHs = cfg.hsSsid[0] && (turn++ % 2 == 1);
  if (useHs) { strncpy(hs, cfg.hsSsid, sizeof(hs) - 1); strncpy(hp, cfg.hsPass, sizeof(hp) - 1); if (hp[0]) WiFi.begin(hs, hp); else WiFi.begin(hs); }
  else WiFi.begin(ssid, pass);
  wifiWhich = WiFi.status() == WL_CONNECTED ? (useHs ? 1 : 0) : -1;
}

// ───────── 共用小工具 ─────────
SemaphoreHandle_t camMutex = NULL, sdMx = NULL;
bool camOk = false;
String boardId() { uint8_t m[6]; WiFi.macAddress(m); char b[8]; snprintf(b, sizeof(b), "%02X%02X%02X", m[3], m[4], m[5]); return String(b); }
String unitName() { return cfg.name[0] ? String(cfg.name) : String("PT-") + boardId(); }
String ipStr() { IPAddress ip = WiFi.localIP(); return String(ip[0]) + "." + String(ip[1]) + "." + String(ip[2]) + "." + String(ip[3]); }
String jEsc(const char* s) { String o; for (; *s; s++) { char c = *s; if (c == '"' || c == '\\') { o += '\\'; o += c; } else if ((uint8_t)c < 0x20) o += ' '; else o += c; } return o; }
String errJson(const char* msg) { return String("{\"ok\":false,\"error\":\"") + msg + "\"}"; }
String i64s(int64_t v) {                 // newlib-nano 的 printf 不一定支援 %lld
  if (v == 0) return "0"; bool neg = v < 0; if (neg) v = -v; char b[24]; int i = 23; b[i] = 0;
  while (v > 0 && i > 0) { b[--i] = '0' + (int)(v % 10); v /= 10; }
  if (neg) b[--i] = '-'; return String(b + i);
}
String two(int v) { return v < 10 ? "0" + String(v) : String(v); }
String urlDecode(const String& v) {
  String o;
  for (int i = 0; i < (int)v.length(); i++) {
    char c = v[i];
    if (c == '+') o += ' ';
    else if (c == '%' && i + 2 < (int)v.length()) { char h[3] = {v[i + 1], v[i + 2], 0}; o += (char)strtol(h, NULL, 16); i += 2; }
    else o += c;
  }
  return o;
}
bool safeName(const String& v) {
  if (!v.length() || v.length() > 40) return false;
  for (size_t i = 0; i < v.length(); i++) { char ch = v[i]; if (!(isalnum(ch) || ch == '_' || ch == '.' || ch == '-')) return false; }
  return v.indexOf("..") < 0;
}

// ───────── 時鐘：Unix 毫秒 ＝ epochBaseMs ＋ millis() ─────────
volatile int64_t epochBaseMs = 0;         // 0＝還沒對時
volatile uint8_t timeSrc = 0;             // 0 沒有、1 NTP（秒級）、2 操作頁（毫秒級）
volatile uint32_t timeSetAt = 0;
const int TZ_MIN = 480;
int64_t nowMs() { return epochBaseMs + (int64_t)millis(); }
const char* timeSrcName() { return timeSrc == 2 ? "page" : timeSrc == 1 ? "ntp" : "none"; }
// Unix 毫秒 → 本地時間各欄位
void localParts(int64_t ms, int& y, int& mo, int& d, int& hh, int& mm, int& ss) {
  int64_t s = ms / 1000 + TZ_MIN * 60;
  long z = (long)(s / 86400) + 719468; long era = (z >= 0 ? z : z - 146096) / 146097; unsigned doe = (unsigned)(z - era * 146097);
  unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365; y = (int)yoe + era * 400; unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  unsigned mp = (5 * doy + 2) / 153; d = doy - (153 * mp + 2) / 5 + 1; mo = mp < 10 ? mp + 3 : mp - 9; if (mo <= 2) y++;
  int sec = (int)(s % 86400); hh = sec / 3600; mm = sec / 60 % 60; ss = sec % 60;
}
String localStr(int64_t ms) {
  int y, mo, d, hh, mm, ss; localParts(ms, y, mo, d, hh, mm, ss); int f = (int)(ms % 1000);
  char b[32]; snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d.%03d", y, mo, d, hh, mm, ss, f); return String(b);
}

// ───────── socket ─────────
bool sockSend(int s, const void* data, size_t len) {
  const uint8_t* p = (const uint8_t*)data; size_t sent = 0;
  while (sent < len) { int n = lwip_send(s, p + sent, std::min((size_t)2920, len - sent), 0); if (n <= 0) return false; sent += n; }
  return true;
}
bool sockSend(int s, const String& t) { return sockSend(s, t.c_str(), t.length()); }
int sockListen(uint16_t port) {
  int s = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); if (s < 0) return -1;
  int on = 1; lwip_setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
  struct sockaddr_in a; memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = INADDR_ANY;
  if (lwip_bind(s, (struct sockaddr*)&a, sizeof(a)) < 0 || lwip_listen(s, 4) < 0) { lwip_close(s); return -1; }
  return s;
}
int sockAccept(int ls) {
  struct sockaddr_in c; socklen_t n = sizeof(c); int s = lwip_accept(ls, (struct sockaddr*)&c, &n); if (s < 0) return -1;
  int on = 1, rt = 3000, st = 8000;
  lwip_setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
  lwip_setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt)); lwip_setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &st, sizeof(st));
  return s;
}
#define JS "application/json; charset=utf-8"
void httpSend(int s, int code, const char* ctype, const void* body, size_t len) {
  String h = "HTTP/1.1 " + String(code) + (code == 200 ? " OK" : " ERR") + "\r\nContent-Type: " + ctype + "\r\nContent-Length: " + String((unsigned)len)
           + "\r\nCache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET, POST, OPTIONS\r\nAccess-Control-Allow-Headers: Content-Type\r\nAccess-Control-Allow-Private-Network: true\r\nConnection: close\r\n\r\n";
  if (sockSend(s, h)) sockSend(s, body, len);
}
void httpText(int s, int code, const String& t, const char* ctype = "text/plain; charset=utf-8") { httpSend(s, code, ctype, t.c_str(), t.length()); }
String qArg(const String& q, const char* key) {
  String k = String(key) + "="; int p = 0;
  while (p < (int)q.length()) {
    int e = q.indexOf('&', p); if (e < 0) e = q.length();
    if (q.substring(p, e).startsWith(k)) return q.substring(p + k.length(), e);
    p = e + 1;
  }
  return "";
}

// ───────── 雲台：連續軌跡（每 10 ms，限速限加速；沒有位置回授）─────────
AmebaServo panServo, tiltServo;
volatile int tgtPan = 0, tgtTilt = 0, curPan = 0, curTilt = 0;
volatile bool servoMoving = false;
volatile int servoVmax = 300, servoAmax = 1200;
volatile bool scanOn = false;             // 環境掃描中：追蹤與自動行為都讓開
volatile uint32_t manualAt = 0;           // 最近一次手動轉動的時刻（自動行為暫時讓開）
static float trajStep(float pos, float& vel, float target, float vmax, float amax, float dt) {
  float d = target - pos, ad = d < 0 ? -d : d, av = vel < 0 ? -vel : vel;
  if (ad < 0.06f && av < 3.0f) { vel = 0; return target; }
  float vdes = sqrtf(2.0f * amax * ad); if (vdes > vmax) vdes = vmax; if (d < 0) vdes = -vdes;
  float dv = vdes - vel, lim = amax * dt; if (dv > lim) dv = lim; if (dv < -lim) dv = -lim;
  vel += dv; float np = pos + vel * dt;
  if ((d > 0 && np > target) || (d < 0 && np < target)) { np = target; vel = 0; }
  return np;
}
static int servoUs(float deg) { if (deg < 0) deg = 0; if (deg > 180) deg = 180; return 500 + (int)(deg * (1900.0f / 180.0f) + 0.5f); }
extern volatile bool trkOn; volatile int trkSettle = 100;
void servoTask(void*) {
  float posP = 0, posT = 0, velP = 0, velT = 0; const float dt = 0.010f; uint32_t still = 0;
  panServo.attach(SERVO_PAN_PIN, 500, 2400); tiltServo.attach(SERVO_TILT_PIN, 500, 2400);
  panServo.writeMicroseconds(servoUs(SERVO_CENTER)); tiltServo.writeMicroseconds(servoUs(SERVO_CENTER));
  for (;;) {
    float tp = tgtPan, tt = tgtTilt;
    if (posP != tp || posT != tt) {
      servoMoving = true; still = 0; float vm = servoVmax, am = servoAmax;
      if (posP != tp) { posP = trajStep(posP, velP, tp, vm, am, dt); panServo.writeMicroseconds(servoUs(SERVO_CENTER + posP)); }
      if (posT != tt) { posT = trajStep(posT, velT, tt, vm, am, dt); tiltServo.writeMicroseconds(servoUs(SERVO_CENTER + posT)); }
      curPan = (int)lroundf(posP); curTilt = (int)lroundf(posT);
    } else if (servoMoving && ++still > (trkOn && !scanOn ? (uint32_t)(trkSettle / 10) : 40u)) servoMoving = false;      // 到位後再等 0.4 秒才算停（機構還在晃）
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}
String servoJson() {
  return String("{\"ok\":true,\"pan\":") + String((int)tgtPan) + ",\"tilt\":" + String((int)tgtTilt) + ",\"cur_pan\":" + String((int)curPan) + ",\"cur_tilt\":" + String((int)curTilt)
       + ",\"moving\":" + (servoMoving ? "true" : "false") + ",\"pan_range\":[" + String(PAN_MIN) + "," + String(PAN_MAX) + "],\"tilt_range\":[" + String(TILT_MIN) + "," + String(TILT_MAX) + "]}";
}

// ───────── 錄影：H.264＋AAC 存 SD 卡，定時開始 ─────────
#define REC_CH 1
#define REC_FPS 30
VideoSetting vcfg(VIDEO_HD, 15, VIDEO_JPEG, 1);
VideoSetting recCfg(VIDEO_FHD, REC_FPS, VIDEO_H264, 0);
RTSP rtsp; CameraSetting camSet;
AudioSetting recACfg(0);
Audio recAudio; AAC recAac; MP4Recording recMp4;
StreamIO recAStream(1, 1), recMix(2, 2);     // 影像＋聲音 → MP4 與 RTSP 兩個出口
AmebaFatFS sdfs;
volatile bool recOn = false, recArmed = false, recLoop = false; uint32_t recLoopSec = 300; volatile long freeMb = -1; uint32_t cleaned = 0;
bool recInit = false, sdMounted = false;
volatile int64_t recAtMs = 0, recCallMs = 0, recBackMs = 0;       // 預定開錄、實際呼叫 begin 前、begin 返回後（Unix 毫秒）
uint32_t recT0 = 0, recSec = 0, recCount = 0; String recName = "", recErr = "", recTag = ""; uint8_t recSrcAtStart = 0; int recPan = 0, recTilt = 0;
bool sdTake(uint32_t ms) { if (recOn || recArmed) return false; return xSemaphoreTake(sdMx, pdMS_TO_TICKS(ms)) == pdTRUE; }
void sdGive() { xSemaphoreGive(sdMx); }
bool sdBegin() { if (sdMounted) return true; sdMounted = sdfs.begin(); return sdMounted; }   // 掛上就不卸載（MP4 模組共用同一個掛載，卸載後它第二次開不了檔）

void sdClean() {                          // 呼叫前已拿到 sdMx：剩不到 1 GB 就刪最舊的錄影（一次最多 6 個）
  static char lst[8192];
  for (int k = 0; k < 6; k++) {
    long long fr = sdfs.get_free_space(); if (fr < 0 || fr >= (long long)(cfg2.keepGb ? cfg2.keepGb : 1) * 1024LL * 1048576) return;
    memset(lst, 0, sizeof(lst)); String d = String(sdfs.getRootPath()); sdfs.readDir((char*)d.c_str(), lst, sizeof(lst) - 2);
    String old = "";
    for (char* p = lst; *p; p += strlen(p) + 1) { String n = String(p); if (n.startsWith("U") && n.endsWith(".mp4") && safeName(n) && (old == "" || n < old)) old = n; }
    if (old == "") return;
    sdfs.remove(d + old); sdfs.remove(d + old.substring(0, old.length() - 4) + ".json"); cleaned++;
  }
}
bool recPrepare() {                       // 備妥影音管線（只做一次，之後留著）
  if (recInit) return true;
  recAudio.configAudio(recACfg); recAudio.begin(); recAac.configAudio(recACfg); recAac.begin();
  recMp4.configVideo(recCfg); recMp4.configAudio(recACfg, CODEC_AAC);
  rtsp.configVideo(recCfg); rtsp.configAudio(recACfg, CODEC_AAC); rtsp.begin();
  recAStream.registerInput(recAudio); recAStream.registerOutput(recAac);
  if (recAStream.begin() != 0) { recErr = "音訊串接失敗"; return false; }
  recMix.registerInput1(Camera.getStream(REC_CH)); recMix.registerInput2(recAac); recMix.registerOutput1(recMp4); recMix.registerOutput2(rtsp);
  if (recMix.begin() != 0) { recErr = "影音串接失敗"; return false; }
  Camera.channelBegin(REC_CH); recInit = true; delay(500);
  return true;
}
// at＝0 立刻開始；否則等到那個時刻。回 false 時 recErr 有原因。
bool recArm(int64_t at, uint32_t sec, const String& tag) {
  recErr = "";
  if (!camOk) { recErr = safeMode ? "安全模式中，相機沒有啟動" : "相機沒有啟動"; return false; }
  if (recOn || recArmed) { recErr = "已經在錄或已預約"; return false; }
  if (at && !timeSrc) { recErr = "還沒對時，不能定時開錄"; return false; }
  if (at && at - nowMs() > 600000) { recErr = "預約時間超過 10 分鐘以後"; return false; }
  if (xSemaphoreTake(sdMx, pdMS_TO_TICKS(5000)) != pdTRUE) { recErr = "SD 卡忙"; return false; }
  bool ok = sdBegin(); if (ok && cfg2.autoClean) sdClean(); long long fr = ok ? sdfs.get_free_space() : 0; if (ok && fr >= 0) freeMb = (long)(fr / 1048576);
  xSemaphoreGive(sdMx);
  if (!ok) { recErr = "沒有插 SD 卡或掛不上"; return false; }
  if (fr >= 0 && fr < 200LL * 1048576) { recErr = "SD 卡剩不到 200 MB"; return false; }
  if (!recPrepare()) return false;
  int64_t t = at ? at : nowMs(); int y, mo, d, hh, mm, ss; localParts(t, y, mo, d, hh, mm, ss);
  if (timeSrc) recName = "U" + String((int)cfg.id) + "_" + two(mo) + two(d) + "_" + two(hh) + two(mm) + two(ss);
  else recName = "U" + String((int)cfg.id) + "_up" + String(millis() / 1000);
  recSec = constrain(sec, 5, 600); recTag = tag; recAtMs = at; recCallMs = 0; recBackMs = 0;
  recMp4.setRecordingDuration(recSec); recMp4.setRecordingFileCount(1); recMp4.setRecordingFileName(recName);
  recArmed = true;                        // 由 recTask 在時刻到時呼叫 begin
  return true;
}
void recWriteMeta() {                     // 錄完在 MP4 旁寫同名 .json
  if (xSemaphoreTake(sdMx, pdMS_TO_TICKS(5000)) != pdTRUE) return;
  if (sdBegin()) {
    File f = sdfs.open(String(sdfs.getRootPath()) + recName + ".json");
    if (f) {
      String j = String("{\"app\":\"ptcam\",\"fw\":\"" FW_VERSION "\",\"unit\":") + String((int)cfg.id) + ",\"name\":\"" + jEsc(unitName().c_str()) + "\",\"board\":\"" + boardId()
        + "\",\"file\":\"" + recName + ".mp4\",\"tag\":\"" + jEsc(recTag.c_str()) + "\",\"at_ms\":" + i64s(recAtMs) + ",\"begin_call_ms\":" + i64s(recCallMs) + ",\"begin_return_ms\":" + i64s(recBackMs)
        + ",\"begin_local\":\"" + localStr(recCallMs) + "\",\"time_src\":\"" + (recSrcAtStart == 2 ? "page" : recSrcAtStart == 1 ? "ntp" : "none") + "\",\"sec\":" + String(recSec)
        + ",\"video\":\"" + String((int)recCfg.width()) + "x" + String((int)recCfg.height()) + " " + String(REC_FPS) + "fps H.264\",\"audio\":\"AAC\",\"pan\":" + String(recPan) + ",\"tilt\":" + String(recTilt) + ",\"rotate_cw_deg\":" + String(dispRot() * 90) + "}\n";
      f.write((const uint8_t*)j.c_str(), j.length()); f.close();
    }
  }
  xSemaphoreGive(sdMx);
}
void recFinish() { recMp4.end(); delay(400); recOn = false; recWriteMeta(); digitalWrite(LED_B, LOW); }
void recTask(void*) {
  for (;;) {
    if (recArmed) {
      if (recAtMs) { while (recArmed && nowMs() < recAtMs) vTaskDelay(1); }       // 1 ms 一格等到時刻
      if (recArmed) {
        recSrcAtStart = timeSrc; recPan = curPan; recTilt = curTilt;
        recCallMs = nowMs(); recMp4.begin(); recBackMs = nowMs();
        recT0 = millis(); recOn = true; recArmed = false; recCount++; digitalWrite(LED_B, HIGH);
      }
    } else if (recOn && millis() - recT0 > 3000 && recMp4.getRecordingState() == 0) { recFinish(); if (recLoop) { vTaskDelay(pdMS_TO_TICKS(300)); if (!recArm(0, recLoopSec, "loop")) recLoop = false; } }   // 到時間自己結束
    vTaskDelay(pdMS_TO_TICKS(recOn ? 200 : 5));
  }
}
String recJson() {
  return String("{\"on\":") + (recOn ? "true" : "false") + ",\"armed\":" + (recArmed ? "true" : "false") + ",\"file\":\"" + (recName.length() ? recName + ".mp4" : String("")) + "\",\"sec\":" + String(recSec)
       + ",\"elapsed\":" + String(recOn ? (millis() - recT0) / 1000 : 0) + ",\"at_ms\":" + i64s(recAtMs) + ",\"begin_call_ms\":" + i64s(recCallMs) + ",\"late_ms\":" + String(recCallMs && recAtMs ? (long)(recCallMs - recAtMs) : 0)
       + ",\"begin_took_ms\":" + String(recBackMs ? (long)(recBackMs - recCallMs) : 0) + ",\"count\":" + String(recCount) + ",\"loop\":" + (recLoop ? "true" : "false") + ",\"loop_sec\":" + String(recLoopSec) + ",\"free_mb\":" + String((long)freeMb) + ",\"autoclean\":" + (cfg2.autoClean ? "true" : "false") + ",\"cleaned\":" + String(cleaned) + ",\"error\":\"" + jEsc(recErr.c_str()) + "\"}";
}
bool recFile(const String& f) { return f.startsWith("U") && (f.endsWith(".mp4") || f.endsWith(".json")) && safeName(f); }

// ───────── 定時拍攝：每隔 N 秒存一張 JPEG 到 SD 卡的資料夾 L<編號>_<月日>_<時分秒>/ ─────────
#define LAPSE_MAX 1400                     // 一個資料夾最多幾張（列目錄的緩衝區大小決定）
volatile bool lapseOn = false; uint32_t lapseEvery = 10, lapseMax = LAPSE_MAX, lapseCount = 0, lapseSkip = 0, lapseNextTick = 0; int64_t lapseNextMs = 0;
String lapseDir = "", lapseErr = "", lapseLast = "";
bool lapseDirName(const String& d) { return (d.startsWith("L") || d.startsWith("E") || d.startsWith("P")) && safeName(d) && d.indexOf('.') < 0; }   // L＝定時拍攝、E＝事件照片
bool lapseFile(const String& f) {         // 資料夾/檔名
  int k = f.indexOf('/'); if (k < 1) return false; String d = f.substring(0, k), n = f.substring(k + 1);
  return lapseDirName(d) && safeName(n) && (n.endsWith(".jpg") || n == "info.json");
}
bool lapseStart(uint32_t every, uint32_t n, const String& tag) {
  lapseErr = "";
  if (!camOk) { lapseErr = "相機沒有啟動"; return false; }
  if (lapseOn) { lapseErr = "已經在定時拍攝"; return false; }
  if (every < 2 || every > 3600) { lapseErr = "間隔要 2～3600 秒"; return false; }
  if (!sdTake(3000)) { lapseErr = "錄影中或 SD 卡忙"; return false; }
  bool ok = sdBegin(); String nm;
  if (ok) {
    if (timeSrc) { int y, mo, d, hh, mm, ss; localParts(nowMs(), y, mo, d, hh, mm, ss); nm = "L" + String((int)cfg.id) + "_" + two(mo) + two(d) + "_" + two(hh) + two(mm) + two(ss); }
    else nm = "L" + String((int)cfg.id) + "_up" + String(millis() / 1000);
    String dp = String(sdfs.getRootPath()) + nm; ok = sdfs.mkdir(dp);
    if (ok) {
      File f = sdfs.open(dp + "/info.json");
      if (f) {
        String j = String("{\"app\":\"ptcam\",\"fw\":\"" FW_VERSION "\",\"unit\":") + String((int)cfg.id) + ",\"name\":\"" + jEsc(unitName().c_str()) + "\",\"board\":\"" + boardId() + "\",\"tag\":\"" + jEsc(tag.c_str())
          + "\",\"every_s\":" + String(every) + ",\"start_ms\":" + i64s(timeSrc ? nowMs() : 0) + ",\"start_local\":\"" + (timeSrc ? localStr(nowMs()) : String("")) + "\",\"time_src\":\"" + timeSrcName()
          + "\",\"image\":\"1280x720 JPEG\",\"pan\":" + String((int)curPan) + ",\"tilt\":" + String((int)curTilt) + ",\"rotate_cw_deg\":" + String(dispRot() * 90) + "}\n";
        f.write((const uint8_t*)j.c_str(), j.length()); f.close();
      }
    }
  }
  sdGive();
  if (!ok) { lapseErr = "SD 卡掛不上或建不了資料夾"; return false; }
  lapseEvery = every; lapseMax = (n == 0 || n > LAPSE_MAX) ? LAPSE_MAX : n; lapseCount = 0; lapseSkip = 0; lapseDir = nm; lapseLast = "";
  if (timeSrc) { int64_t st = (int64_t)every * 1000; lapseNextMs = (nowMs() / st + 1) * st; }      // 對齊整數倍時刻：各台在同一秒拍
  else { lapseNextMs = 0; lapseNextTick = millis() + 1000; }
  lapseOn = true; return true;
}
void lapseTask(void*) {
  for (;;) {
    if (!lapseOn) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
    bool hit = lapseNextMs ? nowMs() >= lapseNextMs : (int32_t)(millis() - lapseNextTick) >= 0;
    if (!hit) { vTaskDelay(pdMS_TO_TICKS(5)); continue; }
    int64_t shot = lapseNextMs, st = (int64_t)lapseEvery * 1000; String fn;
    if (shot) { int y, mo, d, hh, mm, ss; localParts(shot, y, mo, d, hh, mm, ss); fn = two(hh) + two(mm) + two(ss) + ".jpg"; lapseNextMs += st; while (lapseNextMs <= nowMs()) lapseNextMs += st; }
    else { char b[16]; snprintf(b, sizeof(b), "N%05u.jpg", (unsigned)(lapseCount + lapseSkip)); fn = b; lapseNextTick += (uint32_t)st; }
    bool ok = false;
    if (sdTake(1500)) {                    // 錄影中不寫（兩邊同時寫 SD 卡沒驗證過），那一張算略過
      if (xSemaphoreTake(camMutex, pdMS_TO_TICKS(2000)) == pdTRUE) {
        uint32_t addr = 0, len = 0; Camera.getImage(0, &addr, &len);
        if (addr && len > 1000) { File f = sdfs.open(String(sdfs.getRootPath()) + lapseDir + "/" + fn); if (f) { ok = f.write((const uint8_t*)addr, len) == len; f.close(); } }
        xSemaphoreGive(camMutex);
      }
      sdGive();
    }
    if (ok) { lapseCount++; lapseLast = fn; } else lapseSkip++;
    if (lapseCount + lapseSkip >= lapseMax) lapseOn = false;
  }
}
String lapseJson() {
  return String("{\"on\":") + (lapseOn ? "true" : "false") + ",\"every\":" + String(lapseEvery) + ",\"max\":" + String(lapseMax) + ",\"count\":" + String(lapseCount) + ",\"skipped\":" + String(lapseSkip)
       + ",\"dir\":\"" + lapseDir + "\",\"last\":\"" + lapseLast + "\",\"error\":\"" + jEsc(lapseErr.c_str()) + "\"}";
}

// ───────── 物件偵測與追蹤：NN 在板上跑，模型放 SD 卡 NN_MDL/yolov4_tiny.nb（COCO 80 類）─────────
// 第一次用到才啟動（不在開機時啟動：萬一模型有問題，重開機後仍是可以無線更新的狀態）。
#define NN_CH 3
#define FOV_LONG 113.0f                    // 畫面長邊的視角（12-11 實測約 17 像素/度 @1920）
#define FOV_SHORT 64.0f
VideoSetting nnCfg(576, 320, 10, VIDEO_RGB, 0);
NNObjectDetection objDet; StreamIO nnStream(1, 1);
volatile bool nnOn = false, trkOn = false; String nnErr = "";
volatile int trkCls = 0, trkMin = 45, trkGain = 85, trkDead = 70;        // 類別（-1 任何）、分數門檻、增益 %、不動區（千分比）
volatile uint32_t nnFrames = 0, detAt = 0; volatile int detN = 0, detCls = -1, detScore = 0, detCx = 0, detCy = 0, detW = 0, detH = 0; const char* volatile detName = "";
struct DetLog { int64_t t; int16_t cls, score, cx, cy, w, h, pan, tilt; };
#define DETLOG_N 600
DetLog detLog[DETLOG_N]; volatile uint32_t detLogSeq = 0;
// ───────── 事件通知：選定的對象「出現」時觸發（離開超過 evCool 秒後再出現才算下一次；兩次通知至少隔 60 秒）─────────
#define EV_N 16
Ev evs[EV_N], evNew; volatile uint32_t evSeq = 0; volatile bool evPending = false;
volatile uint32_t evLastSeen = 0, evLastFire = 0; volatile int evHits = 0; volatile bool evAbsent = true;
uint32_t evCoolMs() { return (uint32_t)(cfg.evCool ? cfg.evCool : 30) * 1000; }
void nnCallback(std::vector<ObjectDetectionResult> r) {      // 在 NN 工作裡執行：不碰網路、SD、delay
  nnFrames = nnFrames + 1;
  int best = -1, bs = -1, n = 0, cls = trkCls, mn = trkMin;
  for (int i = 0; i < (int)r.size(); i++) { int sc = r[i].score(); if ((cls < 0 || r[i].type() == cls) && sc >= mn) { n++; if (sc > bs) { bs = sc; best = i; } } }
  if (best < 0 && cfg.evOn) { uint32_t m = millis(); if (!evAbsent && m - evLastSeen > evCoolMs()) { evAbsent = true; evHits = 0; } else if (evAbsent && evHits && m - evLastSeen > 2000) evHits = 0; }
  detN = n; if (best < 0) return;
  float cx = (r[best].xMin() + r[best].xMax()) * 500.0f, cy = (r[best].yMin() + r[best].yMax()) * 500.0f;
  detCx = (int)cx; detCy = (int)cy; detW = (int)((r[best].xMax() - r[best].xMin()) * 1000.0f); detH = (int)((r[best].yMax() - r[best].yMin()) * 1000.0f);
  detCls = r[best].type(); detScore = bs; detName = r[best].name(); detAt = millis();
  DetLog& L = detLog[detLogSeq % DETLOG_N]; L.t = timeSrc ? nowMs() : (int64_t)millis(); L.cls = detCls; L.score = bs; L.cx = detCx; L.cy = detCy; L.w = detW; L.h = detH; L.pan = curPan; L.tilt = curTilt;
  detLogSeq = detLogSeq + 1;
  if (cfg.evOn && !scanOn) {
    uint32_t m = millis();
    if (evAbsent) { evHits = evHits + 1; if (evHits >= 3) { evAbsent = false; evHits = 0;
      if (!evPending && (!evLastFire || m - evLastFire > 60000)) { evLastFire = m | 1; evNew.t = L.t; evNew.cls = detCls; evNew.score = bs; evNew.cx = detCx; evNew.cy = detCy; evNew.test = 0;
        strncpy(evNew.name, detName ? detName : "", sizeof(evNew.name) - 1); evNew.name[sizeof(evNew.name) - 1] = 0; evPending = true; } } }
    evLastSeen = m;
  }
  if (trkOn && !servoMoving && !scanOn) {
    // 先把偵測位置換到「轉正後的畫面」：在那個畫面裡，物件偏右就往右轉（左右角度變小），偏下就低頭（俯仰角度變小）
    float ux, uy, fh, fv; int rot = dispRot();
    if (rot == 1) { ux = 1000 - cy; uy = cx; } else if (rot == 2) { ux = 1000 - cx; uy = 1000 - cy; } else if (rot == 3) { ux = cy; uy = 1000 - cx; } else { ux = cx; uy = cy; }
    if (rot & 1) { fh = FOV_SHORT; fv = FOV_LONG; } else { fh = FOV_LONG; fv = FOV_SHORT; }
    float ex = ux - 500, ey = uy - 500, g = trkGain / 100.0f, dead = trkDead;
    float dp = fabsf(ex) > dead ? -ex / 1000.0f * fh * g : 0, dt = fabsf(ey) > dead ? -ey / 1000.0f * fv * g : 0;
    if (dp > 25) dp = 25; if (dp < -25) dp = -25; if (dt > 15) dt = 15; if (dt < -15) dt = -15;
    int ip = (int)lroundf(dp), it = (int)lroundf(dt);
    if (ip) tgtPan = constrain(tgtPan + ip, PAN_MIN, PAN_MAX);
    if (it) tgtTilt = constrain(tgtTilt + it, TILT_MIN, TILT_MAX);
  }
}
bool nnStart() {
  if (nnOn) return true; nnErr = "";
  if (!camOk) { nnErr = "相機沒有啟動"; return false; }
  static int8_t model = -1;                // 模型檔在不在只查一次（錄影中不能碰 SD 卡）
  if (model < 0) { if (!sdTake(3000)) { nnErr = "錄影中或 SD 卡忙，請停止錄影後再啟動偵測"; return false; }
    model = (sdBegin() && sdfs.exists(String(sdfs.getRootPath()) + "NN_MDL/yolov4_tiny.nb")) ? 1 : 0; sdGive(); }
  bool ok = model == 1; if (!ok) model = -1;
  if (!ok) { nnErr = "SD 卡上沒有 NN_MDL/yolov4_tiny.nb"; return false; }
  objDet.configVideo(nnCfg); objDet.setResultCallback(nnCallback); objDet.modelSelect(OBJECT_DETECTION, CUSTOMIZED_YOLOV4TINY, NA_MODEL, NA_MODEL); objDet.begin();
  nnStream.registerInput(Camera.getStream(NN_CH)); nnStream.setStackSize(); nnStream.setTaskPriority(); nnStream.registerOutput(objDet);
  if (nnStream.begin() != 0) { nnErr = "偵測串流啟動失敗"; return false; }
  Camera.channelBegin(NN_CH); nnOn = true; return true;
}
String evOne(const Ev& e) {
  return String("{\"t_ms\":") + i64s(e.t) + ",\"time\":\"" + (timeSrc ? localStr(e.t) : String("")) + "\",\"cls\":" + String(e.cls) + ",\"label\":\"" + jEsc(e.name) + "\",\"score\":" + String(e.score)
       + ",\"cx\":" + String(e.cx) + ",\"cy\":" + String(e.cy) + ",\"file\":\"" + e.file + "\",\"clip\":\"" + e.clip + "\",\"sent\":" + String((int)e.sent) + ",\"test\":" + (e.test ? "true" : "false") + "}";
}
bool hookPost(const Ev& e) {               // 主動通知電腦：POST /ptcam-event，內容是 JSON；電腦再用 /api/get 取照片
  int s = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); if (s < 0) return false;
  int to = 3000; lwip_setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof(to)); lwip_setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof(to));
  struct sockaddr_in a; memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(cfg.hookPort); memcpy(&a.sin_addr, cfg.hookIp, 4);
  bool ok = false;
  if (lwip_connect(s, (struct sockaddr*)&a, sizeof(a)) == 0) {
    String b = String("{\"unit\":") + String((int)cfg.id) + ",\"name\":\"" + jEsc(unitName().c_str()) + "\",\"ip\":\"" + ipStr() + "\",\"pan\":" + String((int)curPan) + ",\"tilt\":" + String((int)curTilt) + ",\"event\":" + evOne(e) + "}";
    String h = String("POST /ptcam-event HTTP/1.0\r\nContent-Type: application/json\r\nContent-Length: ") + String(b.length()) + "\r\nConnection: close\r\n\r\n";
    if (sockSend(s, h) && sockSend(s, b)) { char rb[64]; int n = lwip_recv(s, rb, sizeof(rb) - 1, 0); if (n > 12) { rb[n] = 0; ok = strstr(rb, " 200") != NULL; } }
  }
  lwip_close(s); return ok;
}
void evTask(void*) {
  for (;;) {
    if (!evPending) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }
    Ev e = evNew; e.file[0] = 0; e.sent = 0;
    if (sdTake(1500)) {                    // 錄影中不寫 SD 卡，事件仍會通知，只是沒有照片
      if (sdBegin()) {
        String dn, fn; int y, mo, d, hh, mm, ss;
        if (timeSrc) { localParts(e.t, y, mo, d, hh, mm, ss); dn = "E" + String((int)cfg.id) + "_" + two(mo) + two(d); fn = two(hh) + two(mm) + two(ss) + ".jpg"; }
        else { dn = "E" + String((int)cfg.id) + "_up"; char b[16]; snprintf(b, sizeof(b), "N%07lu.jpg", (unsigned long)(millis() / 1000)); fn = b; }
        String dp = String(sdfs.getRootPath()) + dn; if (!sdfs.exists(dp)) sdfs.mkdir(dp);
        if (xSemaphoreTake(camMutex, pdMS_TO_TICKS(2000)) == pdTRUE) {
          uint32_t addr = 0, len = 0; Camera.getImage(0, &addr, &len);
          if (addr && len > 1000) { File f = sdfs.open(dp + "/" + fn); if (f) { if (f.write((const uint8_t*)addr, len) == len) { String rel = dn + "/" + fn; strncpy(e.file, rel.c_str(), sizeof(e.file) - 1); } f.close(); } }
          xSemaphoreGive(camMutex);
        }
      }
      sdGive();
    }
    e.clip[0] = 0;
    if (cfg2.clipSec && !recOn && !recArmed && recArm(0, cfg2.clipSec, "event")) { strncpy(e.clip, (recName + ".mp4").c_str(), sizeof(e.clip) - 1); e.clip[sizeof(e.clip) - 1] = 0; }   // 事件觸發錄影
    if (cfg.hookPort) e.sent = hookPost(e) ? 1 : 2;
    evs[evSeq % EV_N] = e; evSeq = evSeq + 1; evPending = false;
  }
}
String evJson() {
  String j = String("{\"on\":") + (cfg.evOn ? "true" : "false") + ",\"cool\":" + String((unsigned)(evCoolMs() / 1000)) + ",\"hook\":\"" + (cfg.hookPort ? String(cfg.hookIp[0]) + "." + String(cfg.hookIp[1]) + "." + String(cfg.hookIp[2]) + "." + String(cfg.hookIp[3]) + ":" + String(cfg.hookPort) : String(""))
           + "\",\"count\":" + String((unsigned)evSeq) + ",\"clip\":" + String((int)cfg2.clipSec) + ",\"last\":";
  if (evSeq) j += evOne(evs[(evSeq - 1) % EV_N]); else j += "null";
  return j + "}";
}
String trackJson() {
  static uint32_t lf = 0, lt = 0; static int fps10 = 0; uint32_t m = millis();
  if (m - lt >= 2000) { fps10 = lt ? (int)((nnFrames - lf) * 10000 / (m - lt)) : 0; lf = nnFrames; lt = m; }
  return String("{\"nn\":") + (nnOn ? "true" : "false") + ",\"on\":" + (trkOn ? "true" : "false") + ",\"cls\":" + String((int)trkCls) + ",\"min\":" + String((int)trkMin) + ",\"gain\":" + String((int)trkGain) + ",\"dead\":" + String((int)trkDead) + ",\"settle\":" + String((int)trkSettle) + ",\"vmax\":" + String((int)servoVmax) + ",\"amax\":" + String((int)servoAmax)
       + ",\"fps10\":" + String(fps10) + ",\"frames\":" + String((unsigned)nnFrames) + ",\"det\":{\"age_ms\":" + String(detAt ? (long)(m - detAt) : -1) + ",\"n\":" + String((int)detN) + ",\"cls\":" + String((int)detCls)
       + ",\"name\":\"" + jEsc(detName) + "\",\"score\":" + String((int)detScore) + ",\"cx\":" + String((int)detCx) + ",\"cy\":" + String((int)detCy) + ",\"w\":" + String((int)detW) + ",\"h\":" + String((int)detH)
       + "},\"log_seq\":" + String((unsigned)detLogSeq) + ",\"error\":\"" + jEsc(nnErr.c_str()) + "\"}";
}

// ───────── 環境掃描：掃過整個可動範圍，每個方向拍一張（檔名 pXXX_tYYY.jpg：XXX＝左右角度＋90，YYY＝俯仰角度＋50）─────────
String scanDir = "", scanErr = ""; volatile int scanDone = 0, scanTotal = 0; int scanStep = 30, scanRows = 2; int8_t scanTilt[3] = {-10, 25, 45};
bool scanStart(int step, const String& tilts) {
  scanErr = "";
  if (!camOk) { scanErr = "相機沒有啟動"; return false; }
  if (scanOn) { scanErr = "已經在掃描"; return false; }
  if (lapseOn) { scanErr = "定時拍攝中"; return false; }
  scanStep = constrain(step ? step : 30, 10, 60); scanRows = 0;
  if (tilts.length()) { int from = 0; while (from <= (int)tilts.length() && scanRows < 3) { int c = tilts.indexOf(',', from); if (c < 0) c = tilts.length(); scanTilt[scanRows++] = (int8_t)constrain(tilts.substring(from, c).toInt(), TILT_MIN, TILT_MAX); from = c + 1; } }
  if (!scanRows) { scanTilt[0] = -10; scanTilt[1] = 25; scanRows = 2; }
  if (!sdTake(3000)) { scanErr = "錄影中或 SD 卡忙"; return false; }
  bool ok = sdBegin(); String nm;
  if (ok) {
    if (timeSrc) { int y, mo, d, hh, mm, ss; localParts(nowMs(), y, mo, d, hh, mm, ss); nm = "P" + String((int)cfg.id) + "_" + two(mo) + two(d) + "_" + two(hh) + two(mm) + two(ss); }
    else nm = "P" + String((int)cfg.id) + "_up" + String(millis() / 1000);
    String dp = String(sdfs.getRootPath()) + nm; ok = sdfs.mkdir(dp);
    if (ok) { File f = sdfs.open(dp + "/info.json"); if (f) {
      String j = String("{\"app\":\"ptcam\",\"fw\":\"" FW_VERSION "\",\"unit\":") + String((int)cfg.id) + ",\"name\":\"" + jEsc(unitName().c_str()) + "\",\"kind\":\"scan\",\"step\":" + String(scanStep) + ",\"rows\":" + String(scanRows)
        + ",\"start_local\":\"" + (timeSrc ? localStr(nowMs()) : String("")) + "\",\"image\":\"1280x720 JPEG\",\"ldc\":" + String((int)cfg2.ldc) + ",\"name_rule\":\"pXXX_tYYY.jpg: pan=XXX-90 (left positive), tilt=YYY-50 (up positive)\"}\n";
      f.write((const uint8_t*)j.c_str(), j.length()); f.close(); } }
  }
  sdGive();
  if (!ok) { scanErr = "SD 卡掛不上或建不了資料夾"; return false; }
  int cols = (PAN_MAX - PAN_MIN) / scanStep + 1; scanTotal = cols * scanRows; scanDone = 0; scanDir = nm; scanOn = true; return true;
}
void scanTask(void*) {
  for (;;) {
    if (!scanOn) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }
    int bp = tgtPan, bt = tgtTilt, cols = (PAN_MAX - PAN_MIN) / scanStep + 1;
    for (int r = 0; r < scanRows && scanOn; r++) for (int c = 0; c < cols && scanOn; c++) {
      int pan = (r & 1) ? PAN_MAX - c * scanStep : PAN_MIN + c * scanStep, tilt = scanTilt[r];      // 蛇行：一排由右到左，下一排由左到右
      tgtPan = pan; tgtTilt = tilt; vTaskDelay(pdMS_TO_TICKS(150));
      for (int w = 0; w < 80 && (servoMoving || curPan != pan || curTilt != tilt); w++) vTaskDelay(pdMS_TO_TICKS(100));
      vTaskDelay(pdMS_TO_TICKS(700));                       // 停穩＋讓曝光收斂
      char fn[24]; snprintf(fn, sizeof(fn), "p%03d_t%03d.jpg", pan + 90, tilt + 50);
      bool got = false; for (int w = 0; w < 10 && !(got = sdTake(2000)); w++) vTaskDelay(pdMS_TO_TICKS(100));
      if (got) {
        if (xSemaphoreTake(camMutex, pdMS_TO_TICKS(2000)) == pdTRUE) {
          uint32_t addr = 0, len = 0; Camera.getImage(0, &addr, &len);
          if (addr && len > 1000) { File f = sdfs.open(String(sdfs.getRootPath()) + scanDir + "/" + fn); if (f) { if (f.write((const uint8_t*)addr, len) == len) scanDone = scanDone + 1; f.close(); } }
          xSemaphoreGive(camMutex);
        }
        sdGive();
      }
    }
    tgtPan = bp; tgtTilt = bt; scanOn = false;
  }
}
String scanJson() { return String("{\"on\":") + (scanOn ? "true" : "false") + ",\"dir\":\"" + scanDir + "\",\"done\":" + String((int)scanDone) + ",\"total\":" + String((int)scanTotal) + ",\"error\":\"" + jEsc(scanErr.c_str()) + "\"}"; }

// ───────── 影像調整、畫面時間戳 ─────────
void imgApply() {
  if (!cfg2.imgSet || !camOk) return;
  camSet.setBrightness(cfg2.bright); camSet.setContrast(cfg2.contrast); camSet.setSaturation(cfg2.sat); camSet.setSharpness(cfg2.sharp);
  camSet.setLDC(cfg2.ldc ? 1 : 0); camSet.setWDR(cfg2.wdr > 2 ? 0 : cfg2.wdr); camSet.setGrayMode(cfg2.gray ? 1 : 0);
}
String imgJson() {
  return String("{\"set\":") + (cfg2.imgSet ? "true" : "false") + ",\"bright\":" + String((int)cfg2.bright) + ",\"contrast\":" + String((int)cfg2.contrast) + ",\"sat\":" + String((int)cfg2.sat) + ",\"sharp\":" + String((int)cfg2.sharp)
       + ",\"ldc\":" + String((int)cfg2.ldc) + ",\"wdr\":" + String((int)cfg2.wdr) + ",\"gray\":" + String((int)cfg2.gray) + "}";
}
volatile bool osdRun = false;
void osdTask(void*) {                     // 每秒整秒時更新一次：左上角「名稱 日期 時間」
  char b[64]; int64_t last = -1;
  for (;;) {
    int64_t t = timeSrc ? nowMs() : (int64_t)millis(), sec = t / 1000;
    if (sec != last) {
      last = sec;
      if (timeSrc) { int y, mo, d, hh, mm, ss; localParts(t, y, mo, d, hh, mm, ss); snprintf(b, sizeof(b), "%s %04d-%02d-%02d %02d:%02d:%02d", unitName().c_str(), y, mo, d, hh, mm, ss); }
      else snprintf(b, sizeof(b), "%s +%lus", unitName().c_str(), (unsigned long)sec);
      for (int ch = 0; ch < 2; ch++) { OSD.createBitmap(ch); OSD.drawText(ch, 16, 12, b, OSD_COLOR_WHITE); OSD.update(ch); }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
String streamJson() {
  return String("{\"rtsp\":") + (cfg2.rtspOn ? "true" : "false") + ",\"ready\":" + (recInit ? "true" : "false") + ",\"url\":\"rtsp://" + ipStr() + ":554\",\"osd\":" + (cfg2.osdOn ? "true" : "false") + ",\"osd_run\":" + (osdRun ? "true" : "false") + "}";
}

// ───────── 預設點、巡航、跟丟回守望點 ─────────
// 守望點＝1 號預設點（沒存就是正前方）。巡航＝輪流看各個預設點（不到兩個時左、中、右掃視）；追蹤中看到對象就停在那裡跟，跟丟 lostSec 秒後繼續巡。
volatile int patIdx = 0; volatile uint8_t behav = 0;       // behav：0 待命、1 追蹤中、2 巡航中、3 已回守望點、4 手動暫停
bool preOk(int i) { return i >= 0 && i < 8 && (cfg2.preMask >> i & 1); }
void preGo(int i) { tgtPan = constrain((int)cfg2.preP[i], PAN_MIN, PAN_MAX); tgtTilt = constrain((int)cfg2.preT[i], TILT_MIN, TILT_MAX); }
void behavTask(void*) {
  uint32_t lastStep = 0; bool homed = true; int sweep = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(200)); uint32_t m = millis();
    bool manual = scanOn || (manualAt && m - manualAt < 15000);
    bool seen = trkOn && nnOn && detAt && m - detAt < (uint32_t)cfg2.lostSec * 1000;
    if (manual) { behav = 4; homed = false; lastStep = m; continue; }
    if (seen) { behav = 1; homed = false; lastStep = m; continue; }
    if (cfg2.patrolOn || cfg2.sentry) {
      behav = 2; if (servoMoving) lastStep = m;        // 每點停留時間從到位後起算
      if (m - lastStep >= (uint32_t)cfg2.dwell * 1000 && !servoMoving) {
        int n = 0; for (int i = 0; i < 8; i++) n += preOk(i);
        if (cfg2.sentry) { static const int8_t ss[6] = {-70, -25, 25, 70, 25, -25}; sweep = (sweep + 1) % 6; tgtPan = ss[sweep]; tgtTilt = 0; }      // 衛兵：四個方向來回，視角 113° 可涵蓋左右各約 125°
        else if (n >= 2) { int i = patIdx; for (int k = 0; k < 8; k++) { i = (i + 1) % 8; if (preOk(i)) break; } patIdx = i; preGo(i); }
        else { static const int8_t sw[4] = {-60, 0, 60, 0}; sweep = (sweep + 1) % 4; tgtPan = sw[sweep]; tgtTilt = 0; }
        lastStep = m;
      }
    } else if (trkOn && cfg2.lostAct == 1 && !homed) {
      if (preOk(0)) preGo(0); else { tgtPan = 0; tgtTilt = 0; }
      homed = true; behav = 3;
    } else if (behav != 3) behav = 0;
  }
}
String ptzJson() {
  String j = String("{\"mode\":") + String((int)behav) + ",\"sentry\":" + (cfg2.sentry ? "true" : "false") + ",\"patrol\":" + (cfg2.patrolOn ? "true" : "false") + ",\"dwell\":" + String((int)cfg2.dwell) + ",\"lost\":" + String((int)cfg2.lostSec) + ",\"lostact\":" + String((int)cfg2.lostAct) + ",\"presets\":[";
  bool first = true;
  for (int i = 0; i < 8; i++) if (preOk(i)) { j += String(first ? "" : ",") + "{\"n\":" + String(i + 1) + ",\"pan\":" + String((int)cfg2.preP[i]) + ",\"tilt\":" + String((int)cfg2.preT[i]) + "}"; first = false; }
  return j + "]}";
}

// ───────── 互找：UDP 廣播 ─────────
struct Peer { uint8_t id; char ip[16]; char name[24]; uint32_t seen; };
Peer peers[8]; int nPeers = 0;
void beaconTask(void*) {
  int s = -1; uint32_t lastTx = 0;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) { if (s >= 0) { lwip_close(s); s = -1; } vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
    if (s < 0) {
      s = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
      if (s >= 0) {
        int on = 1; lwip_setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on)); lwip_setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        int rt = 500; lwip_setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt));
        struct sockaddr_in a; memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(BEACON_PORT); a.sin_addr.s_addr = INADDR_ANY;
        if (lwip_bind(s, (struct sockaddr*)&a, sizeof(a)) < 0) { lwip_close(s); s = -1; }
      }
      if (s < 0) { vTaskDelay(pdMS_TO_TICKS(2000)); continue; }
    }
    if (millis() - lastTx > 3000) {
      lastTx = millis(); String m = "ptcam," + String((int)cfg.id) + "," + ipStr() + "," + unitName();
      struct sockaddr_in to; memset(&to, 0, sizeof(to)); to.sin_family = AF_INET; to.sin_port = htons(BEACON_PORT); to.sin_addr.s_addr = 0xFFFFFFFF;
      lwip_sendto(s, m.c_str(), m.length(), 0, (struct sockaddr*)&to, sizeof(to));
    }
    char buf[96]; struct sockaddr_in from; socklen_t fl = sizeof(from);
    int n = lwip_recvfrom(s, buf, sizeof(buf) - 1, 0, (struct sockaddr*)&from, &fl);
    if (n > 6) {
      buf[n] = 0; String m(buf);
      if (m.startsWith("ptcam,")) {
        int a = m.indexOf(',', 6), b = a < 0 ? -1 : m.indexOf(',', a + 1);
        if (b > 0) {
          String ip = m.substring(a + 1, b), nm = m.substring(b + 1); int id = m.substring(6, a).toInt();
          if (ip != ipStr() && ip.length() < 16) {
            int k = -1; for (int i = 0; i < nPeers; i++) if (ip == peers[i].ip) k = i;
            if (k < 0 && nPeers < 8) k = nPeers++;
            if (k >= 0) { peers[k].id = id; strncpy(peers[k].ip, ip.c_str(), 15); peers[k].ip[15] = 0; strncpy(peers[k].name, nm.c_str(), 23); peers[k].name[23] = 0; peers[k].seen = millis(); }
          }
        }
      }
    }
  }
}
String peersJson() {
  String j = "{\"ok\":true,\"self\":{\"id\":" + String((int)cfg.id) + ",\"ip\":\"" + ipStr() + "\",\"name\":\"" + jEsc(unitName().c_str()) + "\"},\"peers\":["; bool first = true;
  for (int i = 0; i < nPeers; i++) {
    if (millis() - peers[i].seen > 15000) continue;
    j += String(first ? "" : ",") + "{\"id\":" + String((int)peers[i].id) + ",\"ip\":\"" + peers[i].ip + "\",\"name\":\"" + jEsc(peers[i].name) + "\",\"age_s\":" + String((millis() - peers[i].seen) / 1000) + "}"; first = false;
  }
  return j + "]}";
}

// ───────── HTTP ─────────
uint32_t rebootAt = 0;
String infoJson() {
  int64_t t = nowMs();
  return String("{\"ok\":true,\"app\":\"ptcam\",\"fw\":\"" FW_VERSION "\",\"id\":") + String((int)cfg.id) + ",\"name\":\"" + jEsc(unitName().c_str()) + "\",\"board\":\"" + boardId() + "\",\"ip\":\"" + ipStr()
       + "\",\"net\":\"" + (wifiWhich == 1 ? "hotspot" : wifiWhich == 0 ? "home" : "?") + "\",\"rssi\":" + String(WiFi.RSSI()) + ",\"hotspot_set\":" + (cfg.hsSsid[0] ? "true" : "false") + ",\"hotspot_ssid\":\"" + jEsc(cfg.hsSsid)
       + "\",\"uptime_s\":" + String(millis() / 1000) + ",\"time_ms\":" + i64s(timeSrc ? t : 0) + ",\"time\":\"" + (timeSrc ? localStr(t) : String("")) + "\",\"time_src\":\"" + timeSrcName()
       + "\",\"sync_age_s\":" + String(timeSrc ? (millis() - timeSetAt) / 1000 : 0) + ",\"cam\":" + (camOk ? "true" : "false") + ",\"rot\":" + String(dispRot() * 90) + ",\"rot_set\":" + String(cfg.rot * 90) + ",\"pan\":" + String((int)curPan) + ",\"tilt\":" + String((int)curTilt)
       + ",\"moving\":" + (servoMoving ? "true" : "false") + ",\"rec\":" + recJson() + ",\"lapse\":" + lapseJson() + ",\"trk\":" + trackJson() + ",\"ev\":" + evJson() + ",\"ptz\":" + ptzJson() + ",\"stream\":" + streamJson() + ",\"img\":" + imgJson() + ",\"scan\":" + scanJson() + ",\"heap\":" + String((unsigned)xPortGetFreeHeapSize()) + ",\"safe\":" + (safeMode ? "true" : "false") + "}";
}
void sendJpg(int s) {
  if (!camOk) { httpText(s, 503, errJson("相機沒有啟動"), JS); return; }
  if (xSemaphoreTake(camMutex, pdMS_TO_TICKS(3000)) != pdTRUE) { httpText(s, 503, errJson("相機忙碌中"), JS); return; }
  uint32_t addr = 0, len = 0; Camera.getImage(0, &addr, &len);
  if (addr && len) httpSend(s, 200, "image/jpeg", (const void*)addr, len); else httpText(s, 503, errJson("取不到影像"), JS);
  xSemaphoreGive(camMutex);
}
void filesRoute(int s, const String& a, const String& q) {
  if (a == "files") {
    if (!sdTake(3000)) { httpText(s, 409, errJson("錄影中或 SD 卡忙"), JS); return; }
    String j = "{\"ok\":true";
    if (sdBegin()) {
      j += ",\"free_mb\":" + String((long)(sdfs.get_free_space() / 1048576)) + ",\"files\":[";
      static char lst[8192]; memset(lst, 0, sizeof(lst)); String d = String(sdfs.getRootPath());
      sdfs.readDir((char*)d.c_str(), lst, sizeof(lst) - 2); bool first = true;
      String dq = qArg(q, "d");
      if (dq.length()) {                  // ?d=資料夾：列定時拍攝資料夾裡的檔名（不含大小）
        if (!lapseDirName(dq)) { sdGive(); httpText(s, 400, errJson("資料夾名稱不對"), JS); return; }
        static char big[16384]; memset(big, 0, sizeof(big)); String dd = d + dq; sdfs.readDir((char*)dd.c_str(), big, sizeof(big) - 2);
        j = "{\"ok\":true,\"dir\":\"" + dq + "\",\"files\":[";
        for (char* p = big; *p; p += strlen(p) + 1) { if (!safeName(String(p))) continue; j += String(first ? "" : ",") + "\"" + p + "\""; first = false; }
        sdGive(); httpText(s, 200, j + "]}", JS); return;
      }
      for (char* p = lst; *p; p += strlen(p) + 1) {
        if (lapseDirName(String(p))) { j += String(first ? "" : ",") + "{\"n\":\"" + jEsc(p) + "\",\"d\":true}"; first = false; continue; }
        if (!recFile(String(p))) continue;
        File f = sdfs.open(d + p); uint32_t sz = f ? f.size() : 0; if (f) f.close();
        j += String(first ? "" : ",") + "{\"n\":\"" + jEsc(p) + "\",\"b\":" + String(sz) + "}"; first = false;
      }
      j += "]";
    } else j += ",\"sd\":false,\"files\":[]";
    sdGive(); httpText(s, 200, j + "}", JS); return;
  }
  String f = qArg(q, "f"), dd = qArg(q, "d");
  if (a == "del" && dd.length()) {         // ?d=資料夾：刪掉整個定時拍攝資料夾
    if (!lapseDirName(dd) || (lapseOn && dd == lapseDir)) { httpText(s, 400, errJson("資料夾名稱不對或正在拍"), JS); return; }
    if (!sdTake(5000)) { httpText(s, 409, errJson("錄影中或 SD 卡忙"), JS); return; }
    bool ok = sdBegin();
    if (ok) { static char big2[16384]; memset(big2, 0, sizeof(big2)); String dp = String(sdfs.getRootPath()) + dd; sdfs.readDir((char*)dp.c_str(), big2, sizeof(big2) - 2);
      for (char* p = big2; *p; p += strlen(p) + 1) sdfs.remove(dp + "/" + p);
      ok = sdfs.rmdir(dp); }
    sdGive(); httpText(s, 200, String("{\"ok\":") + (ok ? "true" : "false") + "}", JS); return;
  }
  bool isLapse = lapseFile(f);
  if (!recFile(f) && !isLapse) { httpText(s, 400, errJson("檔名不對"), JS); return; }
  if (!sdTake(5000)) { httpText(s, 409, errJson("錄影中或 SD 卡忙"), JS); return; }
  if (!sdBegin()) { sdGive(); httpText(s, 500, errJson("SD 卡掛不上"), JS); return; }
  String p = String(sdfs.getRootPath()) + f;
  if (!sdfs.exists(p)) { sdGive(); httpText(s, 404, errJson("沒有這個檔"), JS); return; }
  if (a == "del") { bool ok = sdfs.remove(p); sdGive(); httpText(s, 200, String("{\"ok\":") + (ok ? "true" : "false") + "}", JS); return; }
  File fl = sdfs.open(p); uint32_t sz = fl ? fl.size() : 0;
  String h = String("HTTP/1.1 200 OK\r\nContent-Type: ") + (f.endsWith(".json") ? JS : f.endsWith(".jpg") ? "image/jpeg" : "video/mp4") + "\r\nContent-Length: " + String((unsigned)sz) + "\r\nContent-Disposition: " + (isLapse ? "inline" : "attachment") + "; filename=\"" + f.substring(f.indexOf('/') + 1)
           + "\"\r\nCache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n";
  if (fl && sockSend(s, h)) {
    static uint8_t buf[8192]; uint32_t left = sz;
    while (left) { int n = fl.read(buf, left < sizeof(buf) ? left : sizeof(buf)); if (n <= 0 || !sockSend(s, buf, n)) break; left -= n; }
  }
  if (fl) fl.close();
  sdGive();
}
void httpRoute(int s, const String& method, const String& path, const String& q, const String& body) {
  if (method == "OPTIONS") { httpText(s, 200, ""); return; }
  if (path == "/" || path == "/index.html") { httpSend(s, 200, "text/html; charset=utf-8", PT_PAGE, strlen(PT_PAGE)); return; }
  if (path == "/jpg") { sendJpg(s); return; }
  if (!path.startsWith("/api/")) { httpText(s, 404, errJson("沒有這個網址"), JS); return; }
  String a = path.substring(5);
  if (a == "info") { httpText(s, 200, infoJson(), JS); return; }
  if (a == "peers") { httpText(s, 200, peersJson(), JS); return; }
  if (a == "time") {                      // ?set=<Unix 毫秒>（絕對）、?adj=<±毫秒>（微調）；不帶參數只讀
    uint32_t m = millis(); String sv = qArg(q, "set"), av = qArg(q, "adj");
    if (sv.length()) { int64_t v = strtoll(sv.c_str(), NULL, 10); if (v > 1600000000000LL) { epochBaseMs = v - (int64_t)m; timeSrc = 2; timeSetAt = m; digitalWrite(LED_G, HIGH); } }
    else if (av.length() && timeSrc) {
      static String lastN = ""; String nn = qArg(q, "n");
      if (!nn.length() || nn != lastN) { epochBaseMs += strtoll(av.c_str(), NULL, 10); timeSrc = 2; timeSetAt = m; digitalWrite(LED_G, HIGH); lastN = nn; }
    }
    httpText(s, 200, String("{\"ok\":true,\"t\":") + i64s(timeSrc ? epochBaseMs + (int64_t)m : 0) + ",\"src\":\"" + timeSrcName() + "\",\"up_ms\":" + String(m) + "}", JS); return;
  }
  if (a == "servo") {
    String v;
    if (q.indexOf("pan=") >= 0 || q.indexOf("tilt=") >= 0 || q.indexOf("home=") >= 0) manualAt = millis() | 1;
    if (qArg(q, "home") == "1") { tgtPan = 0; tgtTilt = 0; }
    if ((v = qArg(q, "pan")).length()) tgtPan = constrain(v.toInt(), PAN_MIN, PAN_MAX);
    if ((v = qArg(q, "dpan")).length()) tgtPan = constrain(tgtPan + v.toInt(), PAN_MIN, PAN_MAX);
    if ((v = qArg(q, "tilt")).length()) tgtTilt = constrain(v.toInt(), TILT_MIN, TILT_MAX);
    if ((v = qArg(q, "dtilt")).length()) tgtTilt = constrain(tgtTilt + v.toInt(), TILT_MIN, TILT_MAX);
    if ((v = qArg(q, "vmax")).length()) servoVmax = constrain(v.toInt(), 10, 400);
    if ((v = qArg(q, "amax")).length()) servoAmax = constrain(v.toInt(), 30, 3000);
    httpText(s, 200, servoJson(), JS); return;
  }
  if (a == "rec") {                       // ?at=<Unix 毫秒>&sec=N&tag=  定時開錄；?now=1&sec=N 立刻；?stop=1 停止／取消預約
    if (qArg(q, "stop") == "1" || qArg(q, "loop") == "0") { recLoop = false; if (cfg2.loopOn) { cfg2.loopOn = 0; cfgDirty = true; } if (recArmed) recArmed = false; else if (recOn) recFinish(); }
    else if (qArg(q, "loop") == "1") {      // 連續分段錄影：每段 sec 秒（30～600），重開機後自動接續
      int sec = constrain(qArg(q, "sec").length() ? qArg(q, "sec").toInt() : 300, 30, 600);
      if (!recOn && !recArmed && !recArm(0, sec, "loop")) { httpText(s, 409, String("{\"ok\":false,\"error\":\"") + jEsc(recErr.c_str()) + "\",\"rec\":" + recJson() + "}", JS); return; }
      recLoopSec = sec; recLoop = true; cfg2.loopOn = 1; cfg2.loopSec10 = sec / 10; cfgDirty = true;
    }
    else if (qArg(q, "at").length() || qArg(q, "now") == "1") {
      int64_t at = qArg(q, "now") == "1" ? 0 : strtoll(qArg(q, "at").c_str(), NULL, 10); int sec = qArg(q, "sec").toInt(); String tag = urlDecode(qArg(q, "tag")); if (tag.length() > 40) tag = tag.substring(0, 40);
      if (!recArm(at, sec ? sec : 30, tag)) { httpText(s, 409, String("{\"ok\":false,\"error\":\"") + jEsc(recErr.c_str()) + "\",\"rec\":" + recJson() + "}", JS); return; }
    }
    httpText(s, 200, String("{\"ok\":true,\"now_ms\":") + i64s(timeSrc ? nowMs() : 0) + ",\"rec\":" + recJson() + "}", JS); return;
  }
  if (a == "files" || a == "get" || a == "del") { filesRoute(s, a, q); return; }
  if (a == "lapse") {                     // ?every=<秒>&n=<張數，0＝拍到上限>&tag=  開始；?stop=1 停止
    if (qArg(q, "stop") == "1") lapseOn = false;
    else if (qArg(q, "every").length()) {
      String tag = urlDecode(qArg(q, "tag")); if (tag.length() > 40) tag = tag.substring(0, 40);
      if (!lapseStart(qArg(q, "every").toInt(), qArg(q, "n").toInt(), tag)) { httpText(s, 409, String("{\"ok\":false,\"error\":\"") + jEsc(lapseErr.c_str()) + "\",\"lapse\":" + lapseJson() + "}", JS); return; }
    }
    httpText(s, 200, String("{\"ok\":true,\"lapse\":") + lapseJson() + "}", JS); return;
  }
  if (a == "notify") {                    // ?on=1|0 開關；?cool=<秒> 離開多久後再出現才算新事件；?hook=<電腦IP>:<埠> 或 hook=off；?test=1 送一筆測試
    String v;
    if ((v = qArg(q, "cool")).length()) { cfg.evCool = constrain(v.toInt(), 5, 3600); cfgDirty = true; }
    if ((v = urlDecode(qArg(q, "hook"))).length()) {
      if (v == "off") { cfg.hookPort = 0; cfgDirty = true; }
      else { int a1, a2, a3, a4, pt; if (sscanf(v.c_str(), "%d.%d.%d.%d:%d", &a1, &a2, &a3, &a4, &pt) == 5 && pt > 0 && pt < 65536) { cfg.hookIp[0] = a1; cfg.hookIp[1] = a2; cfg.hookIp[2] = a3; cfg.hookIp[3] = a4; cfg.hookPort = pt; cfgDirty = true; }
             else { httpText(s, 400, errJson("hook 要寫成 IP:埠"), JS); return; } }
    }
    if ((v = qArg(q, "on")).length()) {
      if (v == "1" && !nnStart()) { httpText(s, 409, String("{\"ok\":false,\"error\":\"") + jEsc(nnErr.c_str()) + "\"}", JS); return; }
      cfg.evOn = v == "1" ? 1 : 0; evAbsent = true; evHits = 0; cfgDirty = true;
    }
    if (qArg(q, "test") == "1" && !evPending) { evNew.t = timeSrc ? nowMs() : (int64_t)millis(); evNew.cls = -1; evNew.score = 0; evNew.cx = 500; evNew.cy = 500; evNew.test = 1; strcpy(evNew.name, "test"); evPending = true; }
    if ((v = qArg(q, "clip")).length()) { int c = v.toInt(); cfg2.clipSec = c <= 0 ? 0 : constrain(c, 5, 120); cfgDirty = true; }
    httpText(s, 200, String("{\"ok\":true,\"ev\":") + evJson() + "}", JS); return;
  }
  if (a == "events") {
    String j = "{\"ok\":true,\"events\":["; uint32_t end = evSeq, from = end > EV_N ? end - EV_N : 0;
    for (uint32_t k = end; k > from; k--) j += String(k == end ? "" : ",") + evOne(evs[(k - 1) % EV_N]);
    httpText(s, 200, j + "]}", JS); return;
  }
  if (a == "scan") {                      // ?go=1[&step=10～60][&tilts=-10,25]  開始環境掃描；?stop=1 中止
    if (qArg(q, "stop") == "1") scanOn = false;
    else if (qArg(q, "go") == "1" && !scanStart(qArg(q, "step").toInt(), urlDecode(qArg(q, "tilts")))) { httpText(s, 409, errJson(scanErr.c_str()), JS); return; }
    httpText(s, 200, String("{\"ok\":true,\"scan\":") + scanJson() + "}", JS); return;
  }
  if (a == "stream") {                    // ?rtsp=1|0 即時串流（開：立刻啟動並記住；關：重開機後不再啟動）；?osd=1|0 畫面時間戳（存檔後重開機生效）
    String v; bool rb = false;
    if ((v = qArg(q, "rtsp")).length()) { uint8_t on = v == "1" ? 1 : 0; if (on && !recInit && !recPrepare()) { httpText(s, 409, errJson(recErr.c_str()), JS); return; } if (cfg2.rtspOn != on) { cfg2.rtspOn = on; cfgDirty = true; } }
    if ((v = qArg(q, "osd")).length()) { uint8_t on = v == "1" ? 1 : 0; if (cfg2.osdOn != on) { if (recOn || recArmed) { httpText(s, 409, errJson("錄影中不能切換時間戳"), JS); return; } cfg2.osdOn = on; cfgDirty = true; rb = true; rebootAt = millis() + 1500; } }
    httpText(s, 200, String("{\"ok\":true,\"reboot\":") + (rb ? "true" : "false") + ",\"stream\":" + streamJson() + "}", JS); return;
  }
  if (a == "image") {                     // ?bright=-64～64&contrast=0～100&sat=0～100&sharp=0～100&ldc=0|1（廣角變形校正）&wdr=0|1|2（寬動態：關、手動、自動）&gray=0|1；?reset=1 回預設
    String v; bool ch = false;
    if (qArg(q, "reset") == "1") { cfg2.bright = 0; cfg2.contrast = 50; cfg2.sat = 50; cfg2.sharp = 50; cfg2.ldc = 0; cfg2.wdr = 0; cfg2.gray = 0; ch = true; }
    if ((v = qArg(q, "bright")).length()) { cfg2.bright = (int8_t)constrain(v.toInt(), -64, 64); ch = true; }
    if ((v = qArg(q, "contrast")).length()) { cfg2.contrast = constrain(v.toInt(), 0, 100); ch = true; }
    if ((v = qArg(q, "sat")).length()) { cfg2.sat = constrain(v.toInt(), 0, 100); ch = true; }
    if ((v = qArg(q, "sharp")).length()) { cfg2.sharp = constrain(v.toInt(), 0, 100); ch = true; }
    if ((v = qArg(q, "ldc")).length()) { cfg2.ldc = v == "1" ? 1 : 0; ch = true; }
    if ((v = qArg(q, "wdr")).length()) { cfg2.wdr = constrain(v.toInt(), 0, 2); ch = true; }
    if ((v = qArg(q, "gray")).length()) { cfg2.gray = v == "1" ? 1 : 0; ch = true; }
    if (ch) { cfg2.imgSet = 1; cfgDirty = true; imgApply(); }
    httpText(s, 200, String("{\"ok\":true,\"img\":") + imgJson() + "}", JS); return;
  }
  if (a == "preset") {                    // ?save=1～8（存目前角度，或加 &pan=&tilt=）、?go=N、?del=N；1 號是守望點
    String v; int n;
    if ((v = qArg(q, "save")).length()) { n = v.toInt(); if (n < 1 || n > 8) { httpText(s, 400, errJson("編號要 1～8"), JS); return; }
      String pv = qArg(q, "pan"), tv = qArg(q, "tilt");
      cfg2.preP[n - 1] = (int8_t)constrain(pv.length() ? pv.toInt() : (int)tgtPan, PAN_MIN, PAN_MAX); cfg2.preT[n - 1] = (int8_t)constrain(tv.length() ? tv.toInt() : (int)tgtTilt, TILT_MIN, TILT_MAX); cfg2.preMask |= 1 << (n - 1); cfgDirty = true; }
    if ((v = qArg(q, "del")).length()) { n = v.toInt(); if (n >= 1 && n <= 8) { cfg2.preMask &= ~(1 << (n - 1)); cfgDirty = true; } }
    if ((v = qArg(q, "go")).length()) { n = v.toInt(); if (!preOk(n - 1)) { httpText(s, 404, errJson("這個預設點還沒存"), JS); return; } preGo(n - 1); manualAt = millis() | 1; }
    httpText(s, 200, String("{\"ok\":true,\"ptz\":") + ptzJson() + "}", JS); return;
  }
  if (a == "sentry") {                    // ?on=1|0 衛兵模式：開啟時一併開追蹤
    String v = qArg(q, "on");
    if (v == "1") { if (!nnStart()) { httpText(s, 409, errJson(nnErr.c_str()), JS); return; } trkOn = true; cfg.trkOn = 1; cfg2.sentry = 1; manualAt = 0; cfgDirty = true; }
    else if (v == "0") { cfg2.sentry = 0; cfgDirty = true; }
    httpText(s, 200, String("{\"ok\":true,\"ptz\":") + ptzJson() + "}", JS); return;
  }
  if (a == "patrol") {                    // ?on=1|0、?dwell=<每點停幾秒 3～250>
    String v;
    if ((v = qArg(q, "dwell")).length()) { cfg2.dwell = constrain(v.toInt(), 3, 250); cfgDirty = true; }
    if ((v = qArg(q, "on")).length()) { cfg2.patrolOn = v == "1" ? 1 : 0; manualAt = 0; cfgDirty = true; }
    httpText(s, 200, String("{\"ok\":true,\"ptz\":") + ptzJson() + "}", JS); return;
  }
  if (a == "track") {                     // ?lost=<跟丟幾秒 5～250>&lostact=0 停在原地|1 回守望點；?nn=1 只啟動偵測；?on=1|0 追蹤開關；?cls=（COCO 編號，-1 任何）&min=&gain=&dead=；?log=1&since=<序號> 取偵測紀錄（CSV）
    String v;
    if (qArg(q, "log") == "1") {
      uint32_t end = detLogSeq, from = (uint32_t)strtoul(qArg(q, "since").c_str(), NULL, 10);
      if (end > DETLOG_N && from < end - DETLOG_N) from = end - DETLOG_N; if (from > end) from = end; if (end - from > 200) end = from + 200;
      String o = "#next=" + String((unsigned)end) + ",unit=" + String((int)cfg.id) + "\nseq,t_ms,cls,score,cx,cy,w,h,pan,tilt\n";
      for (uint32_t k = from; k < end; k++) { DetLog L = detLog[k % DETLOG_N]; o += String((unsigned)k) + "," + i64s(L.t) + "," + String(L.cls) + "," + String(L.score) + "," + String(L.cx) + "," + String(L.cy) + "," + String(L.w) + "," + String(L.h) + "," + String(L.pan) + "," + String(L.tilt) + "\n"; }
      httpText(s, 200, o, "text/csv; charset=utf-8"); return;
    }
    if ((v = qArg(q, "cls")).length()) { trkCls = constrain(v.toInt(), -1, 79); if (cfg.trkClsP != (uint8_t)(trkCls + 2)) { cfg.trkClsP = (uint8_t)(trkCls + 2); cfgDirty = true; } }
    if ((v = qArg(q, "min")).length()) trkMin = constrain(v.toInt(), 10, 95);
    if ((v = qArg(q, "gain")).length()) trkGain = constrain(v.toInt(), 10, 120);
    if ((v = qArg(q, "dead")).length()) trkDead = constrain(v.toInt(), 20, 300);
    if ((v = qArg(q, "settle")).length()) trkSettle = constrain(v.toInt(), 20, 800);
    if ((v = qArg(q, "lost")).length()) { cfg2.lostSec = constrain(v.toInt(), 5, 250); cfgDirty = true; }
    if ((v = qArg(q, "lostact")).length()) { cfg2.lostAct = v == "1" ? 1 : 0; cfgDirty = true; }
    if (qArg(q, "nn") == "1" || qArg(q, "on") == "1") { if (!nnStart()) { httpText(s, 409, String("{\"ok\":false,\"error\":\"") + jEsc(nnErr.c_str()) + "\"}", JS); return; } }
    if ((v = qArg(q, "on")).length()) { trkOn = v == "1"; if (cfg.trkOn != (trkOn ? 1 : 0)) { cfg.trkOn = trkOn ? 1 : 0; cfgDirty = true; } }
    httpText(s, 200, String("{\"ok\":true,\"trk\":") + trackJson() + "}", JS); return;
  }
  if (a == "cfg" && qArg(q, "autoclean").length()) { cfg2.autoClean = qArg(q, "autoclean") == "1" ? 1 : 0; if (qArg(q, "keep").length()) cfg2.keepGb = constrain(qArg(q, "keep").toInt(), 1, 60); cfgDirty = true; httpText(s, 200, String("{\"ok\":true,\"autoclean\":") + (cfg2.autoClean ? "true" : "false") + "}", JS); return; }
  if (a == "cfg") {                       // ?id=1～9、?name=英數字（最多 20）
    String v; bool ch = false;
    if ((v = qArg(q, "id")).length()) { int i = v.toInt(); if (i >= 0 && i <= 9) { cfg.id = i; ch = true; } }
    if ((v = qArg(q, "rot")).length()) { int r = v.toInt(); if (r % 90 == 0 && r >= 0 && r < 360) { cfg.rot = r / 90; ch = true; applyOrient(); } }
    if ((v = urlDecode(qArg(q, "name"))).length()) { if (v.length() <= 20) { memset(cfg.name, 0, sizeof(cfg.name)); strncpy(cfg.name, v.c_str(), sizeof(cfg.name) - 1); ch = true; } }
    if (ch) cfgDirty = true;
    httpText(s, 200, infoJson(), JS); return;
  }
  if (a == "wifi") {                      // POST 表單 ssid=…&pass=…（手機熱點；pass 不回傳）。?clear=1 清掉
    if (qArg(q, "clear") == "1") { memset(cfg.hsSsid, 0, sizeof(cfg.hsSsid)); memset(cfg.hsPass, 0, sizeof(cfg.hsPass)); cfgDirty = true; }
    else if (method == "POST") {
      String ss = urlDecode(qArg(body, "ssid")), pw = urlDecode(qArg(body, "pass"));
      if (!ss.length() || ss.length() > 32 || pw.length() > 63 || (pw.length() && pw.length() < 8)) { httpText(s, 400, errJson("名稱 1～32 字、密碼 8～63 字（或留空）"), JS); return; }
      memset(cfg.hsSsid, 0, sizeof(cfg.hsSsid)); memset(cfg.hsPass, 0, sizeof(cfg.hsPass));
      strncpy(cfg.hsSsid, ss.c_str(), sizeof(cfg.hsSsid) - 1); strncpy(cfg.hsPass, pw.c_str(), sizeof(cfg.hsPass) - 1); cfgDirty = true;
    }
    httpText(s, 200, String("{\"ok\":true,\"hotspot_set\":") + (cfg.hsSsid[0] ? "true" : "false") + ",\"hotspot_ssid\":\"" + jEsc(cfg.hsSsid) + "\"}", JS); return;
  }
  if (a == "ota") {                       // ?go=1[&server=IP&port=3000] 從 HTTP 伺服器下載更新；?sd=檔名.bin 從 SD 卡更新
    if (recOn || recArmed) { httpText(s, 409, errJson("錄影中不能更新"), JS); return; }
    String f = qArg(q, "sd");
    if (f.length()) { if (!safeName(f) || !f.endsWith(".bin")) { httpText(s, 400, errJson("檔名不對"), JS); return; } static char fn[48]; strncpy(fn, f.c_str(), sizeof(fn) - 1); ota_sd(fn); httpText(s, 200, "{\"ok\":true,\"ota\":\"sd\"}", JS); return; }
    if (qArg(q, "go") == "1") { String sv = qArg(q, "server"); bool ok = otaBaseGo(sv.c_str(), qArg(q, "port").toInt()); httpText(s, ok ? 200 : 409, ok ? String("{\"ok\":true,\"ota\":\"http\"}") : errJson("已經在更新中"), JS); return; }
    httpText(s, 200, String("{\"ok\":true,\"server\":\"") + _server + "\",\"port\":" + String(_port) + "}", JS); return;
  }
  if (a == "reboot") { rebootAt = millis() + 800; httpText(s, 200, "{\"ok\":true,\"reboot\":true}", JS); return; }
  httpText(s, 404, errJson("沒有這個功能"), JS);
}
bool httpRead(int s, String& method, String& target, String& body) {
  char buf[2048]; int got = 0; uint32_t t0 = millis(); char* he = NULL;
  while (got < (int)sizeof(buf) - 1 && millis() - t0 < 4000) {
    int n = lwip_recv(s, buf + got, sizeof(buf) - 1 - got, 0);
    if (n <= 0) break;
    got += n; buf[got] = 0;
    if ((he = strstr(buf, "\r\n\r\n"))) break;
  }
  if (got < 5) return false;
  char* sp = strchr(buf, ' '); if (!sp || sp - buf > 8) return false;
  char* e = strchr(sp + 1, ' '); if (!e) return false;
  *sp = 0; method = String(buf); *e = 0; target = String(sp + 1);
  body = "";
  if (method == "POST" && he) {
    int clen = 0;
    for (char* h = e + 1; h < he; h++) if (strncasecmp(h, "content-length:", 15) == 0) { clen = atoi(h + 15); break; }
    clen = constrain(clen, 0, 1000); body.reserve(clen + 1); body += (he + 4);
    while ((int)body.length() < clen && millis() - t0 < 8000) {
      char b2[512]; int n = lwip_recv(s, b2, std::min((int)sizeof(b2) - 1, clen - (int)body.length()), 0);
      if (n <= 0) break;
      b2[n] = 0; body += b2;
    }
  }
  return true;
}
void httpTask(const void*) {
  int ls = -1; while ((ls = sockListen(80)) < 0) delay(1000);
  for (;;) {
    int s = sockAccept(ls); if (s < 0) { delay(20); continue; }
    String method, target, body;
    if (httpRead(s, method, target, body)) {
      int qp = target.indexOf('?');
      httpRoute(s, method, qp < 0 ? target : target.substring(0, qp), qp < 0 ? String("") : target.substring(qp + 1), body);
    }
    delay(5); lwip_close(s);
  }
}
void camProbeTask(const void*) {
  delay(1500);
  for (int i = 0; i < 6 && !camOk; i++) {
    uint32_t addr = 0, len = 0; Camera.getImage(0, &addr, &len);
    if (addr && len > 1000) { camOk = true; Serial.println("相機 OK"); } else delay(500);
  }
  if (!camOk) Serial.println("相機沒有影像");
  vTaskDelete(NULL);
}

// 向時間伺服器問一次時間（SNTP）。成功且還沒對過時就設定時鐘；來回時間的一半當作傳輸延遲。
bool sntpOnce(const char* host) {
  struct hostent* he = lwip_gethostbyname(host); if (!he || !he->h_addr_list || !he->h_addr_list[0]) return false;
  int s = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); if (s < 0) return false;
  int to = 1500; lwip_setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof(to));
  struct sockaddr_in a; memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(123); memcpy(&a.sin_addr, he->h_addr_list[0], 4);
  uint8_t p[48]; memset(p, 0, sizeof(p)); p[0] = 0x23; bool ok = false; uint32_t t0 = millis();
  if (lwip_sendto(s, p, 48, 0, (struct sockaddr*)&a, sizeof(a)) == 48) {
    int n = lwip_recv(s, p, 48, 0); uint32_t t1 = millis();
    if (n >= 48 && p[1] != 0) {
      uint32_t sec = ((uint32_t)p[40] << 24) | ((uint32_t)p[41] << 16) | ((uint32_t)p[42] << 8) | p[43], fr = ((uint32_t)p[44] << 24) | ((uint32_t)p[45] << 16) | ((uint32_t)p[46] << 8) | p[47];
      if (sec > 2208988800UL + 1700000000UL) {
        int64_t ms = (int64_t)(sec - 2208988800UL) * 1000 + (int64_t)(((uint64_t)fr * 1000) >> 32) + (t1 - t0) / 2;
        if (!timeSrc) { epochBaseMs = ms - (int64_t)t1; timeSrc = 1; timeSetAt = t1; }
        ok = true;
      }
    }
  }
  lwip_close(s); return ok;
}
void setup() {
  camMutex = xSemaphoreCreateMutex(); sdMx = xSemaphoreCreateMutex();
  pinMode(LED_B, OUTPUT); pinMode(LED_G, OUTPUT);
  cfgLoad();
  xTaskCreate(servoTask, "servo", 2048, NULL, 2, NULL);     // 先讓雲台回正，不等 Wi-Fi
  otaBaseBegin("ptcam", FW_VERSION);                         // 連 Wi-Fi（家裡／熱點輪流）、OTA、救援網頁 :8081
  // 開機保護：連續 3 次沒撐過 45 秒就進安全模式（不啟動相機，只留網頁與無線更新）；安全模式下次重開機會再試一次正常啟動
  if (cfg2.bootFail >= 3) { safeMode = true; cfg2.bootFail = 2; } else cfg2.bootFail++;
  cfgSaveNow();
  if (safeMode) {
    os_thread_create_arduino(httpTask, NULL, osPriorityNormal, 16384);
    xTaskCreate(beaconTask, "beacon", 4096, NULL, 1, NULL);
    Serial.println("ptcam " FW_VERSION " 安全模式"); return;
  }
  Camera.configVideoChannel(0, vcfg);
  recCfg.setBitrate(4 * 1024 * 1024);
  Camera.configVideoChannel(REC_CH, recCfg);                 // 錄影通道要在 videoInit 之前設定
  Camera.configVideoChannel(NN_CH, nnCfg);                   // 偵測通道也先設定，真正啟動等第一次用到
  Camera.videoInit();
  Camera.channelBegin(0);
  applyOrient();
  os_thread_create_arduino(camProbeTask, NULL, osPriorityNormal, 8192);
  os_thread_create_arduino(httpTask, NULL, osPriorityNormal, 16384);
  xTaskCreate(recTask, "rec", 8192, NULL, 3, NULL);
  xTaskCreate(beaconTask, "beacon", 4096, NULL, 1, NULL);
  xTaskCreate(lapseTask, "lapse", 8192, NULL, 2, NULL);
  xTaskCreate(evTask, "ev", 8192, NULL, 2, NULL);
  xTaskCreate(behavTask, "behav", 2048, NULL, 1, NULL);
  xTaskCreate(scanTask, "scan", 8192, NULL, 2, NULL);
  Serial.println("ptcam " FW_VERSION "  編號 " + String((int)cfg.id) + "  " + unitName());
}
void loop() {
  static uint32_t lastNtp = 0; static bool ntpBegun = false;
  if (cfgDirty && !recOn && !recArmed) { delay(300); cfgDirty = false; cfgSaveNow(); }
  { static bool evBoot = false; if (!evBoot && millis() > 30000) { evBoot = true; if (cfg.trkClsP) trkCls = (int)cfg.trkClsP - 2; if ((cfg.evOn || cfg.trkOn) && camOk && !nnOn && nnStart()) trkOn = cfg.trkOn; } }   // 通知開著：開機 30 秒後自動啟動偵測
  { static bool bootOk = false; if (!bootOk && !safeMode && millis() > 45000) { bootOk = true; if (cfg2.bootFail) { cfg2.bootFail = 0; cfgDirty = true; }
      if (cfg2.loopOn && camOk && !recOn && !recArmed) { recLoopSec = cfg2.loopSec10 * 10; if (recArm(0, recLoopSec, "loop")) recLoop = true; } } }
  { static bool late = false; if (!late && !safeMode && camOk && millis() > 9000) { late = true; imgApply();        // 相機起來後：套用影像設定、啟動串流與時間戳
      if ((cfg2.rtspOn || cfg2.osdOn) && recPrepare() && cfg2.osdOn) { OSD.configVideo(0, vcfg); OSD.configVideo(REC_CH, recCfg); OSD.begin(); osdRun = true; xTaskCreate(osdTask, "osd", 4096, NULL, 1, NULL); } } }
  if (rebootAt && !cfgDirty && (int32_t)(millis() - rebootAt) >= 0) { delay(100); sys_reset(); }
  wifiWhich = WiFi.status() == WL_CONNECTED ? (wifiWhich < 0 ? (cfg.hsSsid[0] && String(WiFi.SSID()) == String(cfg.hsSsid) ? 1 : 0) : wifiWhich) : -1;
  // 還沒有時間、又連得上網路時，每 30 秒試一次 NTP（秒級；之後操作頁對時會蓋過去）
  if (!timeSrc && WiFi.status() == WL_CONNECTED && !recOn && !recArmed && (lastNtp == 0 || millis() - lastNtp > 30000)) {
    lastNtp = millis() | 1; (void)ntpBegun;
    if (!sntpOnce("time.stdtime.gov.tw")) sntpOnce("pool.ntp.org");
  }
  delay(50);
}
