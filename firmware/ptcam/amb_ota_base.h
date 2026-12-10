// amb_ota_base.h —— AMB82-MINI 通用 OTA 基礎（任何專案 #include 這一個檔就保有無線更新）
//
// 為什麼要有這個：AMB82-MINI 的 CH340 沒有接自動重置，USB 燒錄要手按下載鍵＋RST、而且只能 230400／1K 區塊，
// 很難燒（tools/burn_amb82_usb.sh）。只要板子上的程式保有 OTA，之後換任何專案都可以無線燒。
//
// 做法：開一個獨立的 FreeRTOS 工作負責「連 Wi-Fi → 斷線重連 → 連上後啟動 OTA 執行緒（只一次）→ 救援網頁」。
//       專案自己的 setup()/loop() 卡住、當掉迴圈、周邊沒接，都不影響 OTA。
//
// 用法（專案的 .ino）：
//     #include "secrets.h"            // WIFI_SSID、WIFI_PASS
//     #include "amb_ota_base.h"
//     void setup() { otaBaseBegin("專案名", "1.0.0"); ... }     // 一定放 setup() 第一行
//     void loop()  { ... }                                       // 不必再管 Wi-Fi 與 OTA；不要自己叫 WiFi.begin()
//   編譯 FQBN 一定要帶 07_OTAMode=Enable，否則分割表沒有 OTA 區。
//   推送：python3 /Users/Shared/deskcam/tools/deskcam.py --ip <IP> ota <ota.bin>（電腦開著 ota_server.py :3000）
//   救援網頁（獨立工作，專案的網頁掛了也在）：http://<IP>:8081/status、http://<IP>:8081/reboot
//
// 實測（2026-12-04，板子 192.168.50.166）：基礎韌體 → 救援網頁 /status、/reboot → 無線換成四足 1.0.2，來回都通。
// 坑：板子有兩個韌體區，開機程式挑「建置時間較新」的那份。推一個比板上舊的 .bin 會下載成功、重開後仍跑原本那版
//     → 每次推送前都重新編譯，不要拿以前留下的 .bin 來推（要回舊版就把舊原始碼重編一次）。
// 規則：新韌體第一次上板前，先確認它有呼叫 otaBaseBegin()；沒有的話這次燒完就只能回去按下載鍵。
//
// 版本 3（2026-12-07，四足 1.9.0）：選用的熱點模式。專案在 include 前 #define OTA_BASE_AP 1，並在 otaBaseBegin() 之前呼叫
//   otaBaseApConfig("熱點名稱", "密碼8～15字", 模式, 是否只開熱點, 忙碌判斷)。模式 0＝連不上 Wi-Fi 才開、1＝一直開（同時連 Wi-Fi）、2＝不開。
//   熱點位址固定 192.168.4.1（DHCP 發 192.168.4.x），避開常見的 192.168.1.x 家用網段。
//   開熱點會讓 Wi-Fi 晶片切成「連線＋熱點」模式（SDK 的 enableConcurrent），切換時原本的連線會斷幾秒、背景自動重連。
//   熱點有裝置連著時不去重試原本的 Wi-Fi（掃描會讓熱點上的筆電斷線）；沒人連時每 60 秒試一次。
//   沒有定義 OTA_BASE_AP 的專案，行為和版本 2 完全一樣。
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include "OTA.h"
#include "FreeRTOS.h"
#include "task.h"
extern "C" { void sys_reset(void); }

#ifndef OTA_BASE_SERVER
#define OTA_BASE_SERVER "192.168.50.201"   // 執行 ota_server.py 的電腦
#endif
#ifndef OTA_BASE_SERVER_PORT
#define OTA_BASE_SERVER_PORT 3000
#endif
#ifndef OTA_BASE_HTTP_PORT
#define OTA_BASE_HTTP_PORT 8081            // 救援網頁；設 0 不開
#endif
#define OTA_BASE_VERSION "3"
#ifndef OTA_BASE_BUILD
#define OTA_BASE_BUILD ""                // 燒錄網站每次編譯會填入工作編號，用來確認板子真的換成這一版
#endif

static OTA _obOta;
static const char* _obApp = "";
static const char* _obVer = "";
static volatile bool _obOtaStarted = false;
static volatile uint32_t _obReconnects = 0;

inline bool otaBaseOnline() { return WiFi.status() == WL_CONNECTED; }
inline bool otaBaseOtaReady() { return _obOtaStarted; }
inline String otaBaseIp() { IPAddress ip = WiFi.localIP(); return String(ip[0]) + "." + String(ip[1]) + "." + String(ip[2]) + "." + String(ip[3]); }
#ifndef OTA_BASE_AP
#define OTA_BASE_AP 0
#endif
#if OTA_BASE_AP
#include "wifi_conf.h"
#include "lwip_netconf.h"
extern "C" { void dhcps_init(struct netif* pnetif); void dhcps_deinit(void); }   // dhcps.h 沒有 extern "C"，直接 include 會連結失敗
#include "wifi_drv.h"
extern struct netif xnetif[];
#ifndef OTA_BASE_AP_AFTER_S
#define OTA_BASE_AP_AFTER_S 60       // 連上過又斷線超過這麼久 → 開熱點（開機時連不上則立刻開）
#endif
#ifndef OTA_BASE_AP_RETRY_S
#define OTA_BASE_AP_RETRY_S 60       // 熱點模式、沒人連著時，多久試一次連回原本的 Wi-Fi
#endif
static volatile bool _obApOn = false, _obApReq = false, _obStaReq = false;
static uint8_t _obApMode = 0; static bool _obApOnly = false;
static char _obApSsid[33] = "", _obApPass[24] = "", _obApCh[4] = "6";
static bool (*_obApBusy)() = nullptr;
static uint32_t _obLastOnline = 0, _obLastTry = 0;
// 在 otaBaseBegin() 之前呼叫。ssid 結尾是「-」時自動接上板子 MAC 後 6 碼（大寫）、pass 結尾是「-」時接小寫；pass 空字串＝不設密碼（不建議）
inline void otaBaseApConfig(const char* ssid, const char* pass, uint8_t mode, bool apOnly = false, bool (*busy)() = nullptr) {
  strncpy(_obApSsid, ssid, sizeof(_obApSsid) - 1); strncpy(_obApPass, pass, sizeof(_obApPass) - 1);
  _obApMode = mode > 2 ? 0 : mode; _obApOnly = apOnly; _obApBusy = busy;
}
inline bool otaBaseApOn() { return _obApOn; }
inline uint8_t otaBaseApMode() { return _obApMode; }
inline const char* otaBaseApSsid() { return _obApSsid; }
inline const char* otaBaseApPass() { return _obApPass; }
inline bool otaBaseApOnly() { return _obApOnly; }
inline String otaBaseApIp() { return _obApOn ? String("192.168.4.1") : String(""); }
inline int otaBaseApClients() {
  if (!_obApOn) return 0;
  static uint32_t buf[1 + 25 * 2]; memset(buf, 0, sizeof(buf));   // rtw_maclist_t：count＋最多 25 個 MAC
  if (wifi_get_associated_client_list(buf, 25) != 0) return 0;
  return (int)buf[0] > 25 ? 0 : (int)buf[0];
}
inline void otaBaseApSetMode(uint8_t m) { _obApMode = m > 2 ? 0 : m; }   // 執行中改模式（2＝不開：已開的熱點留到重開機）
inline void otaBaseApRequest() { _obApReq = true; }     // 由網頁要求「現在開熱點」（回應送出後才在背景切換）
inline void otaBaseStaRetry() { _obStaReq = true; }     // 由網頁要求「現在試連原本的 Wi-Fi」
#endif
// ptcam 修改（2026-12-11）：專案在 include 前 #define OTA_BASE_CONNECT_HOOK 函式名，就改由專案決定這次要連哪個 Wi-Fi（多組網路輪流試）。
#ifdef OTA_BASE_CONNECT_HOOK
void OTA_BASE_CONNECT_HOOK();
static void _obConnect() { OTA_BASE_CONNECT_HOOK(); }
#else
static void _obConnect() { static char ssid[] = WIFI_SSID; static char pass[] = WIFI_PASS; WiFi.begin(ssid, pass); }
#endif
inline String otaBaseStatusJson() {
  return String("{\"base\":\"amb-ota-base-" OTA_BASE_VERSION "\",\"app\":\"") + _obApp + "\",\"ver\":\"" + _obVer + "\",\"ip\":\"" + otaBaseIp()
       + "\",\"rssi\":" + String(WiFi.RSSI()) + ",\"uptime_s\":" + String(millis() / 1000) + ",\"ota\":" + (_obOtaStarted ? "true" : "false")
       + ",\"reconnects\":" + String(_obReconnects) + ",\"build\":\"" OTA_BASE_BUILD "\""
#if OTA_BASE_AP
       + ",\"ap\":" + (_obApOn ? "true" : "false") + ",\"ap_ssid\":\"" + _obApSsid + "\",\"ap_clients\":" + String(otaBaseApClients())
#endif
       + "}";
}
#if OTA_BASE_AP
static void _obApStart() {                // 切成「連線＋熱點」模式並開熱點；位址改成 192.168.4.1
  if (_obApOn || _obApMode == 2 || !_obApSsid[0]) return;
  WiFi.enableConcurrent(); WiFiDrv::wifiDriverInit();       // 先把晶片切成「連線＋熱點」，之後才讀得到 MAC
  if (_obApSsid[strlen(_obApSsid) - 1] == '-') {
    uint8_t m[6]; WiFi.macAddress(m); char t[8]; snprintf(t, sizeof(t), "%02X%02X%02X", m[3], m[4], m[5]);
    strncat(_obApSsid, t, sizeof(_obApSsid) - strlen(_obApSsid) - 1);
  }
  size_t pl = strlen(_obApPass);
  if (pl && _obApPass[pl - 1] == '-') {                      // 密碼結尾是「-」：換成 MAC 後 6 碼小寫（每台不同）
    uint8_t m[6]; WiFi.macAddress(m); char t[8]; snprintf(t, sizeof(t), "%02x%02x%02x", m[3], m[4], m[5]);
    _obApPass[pl - 1] = 0; strncat(_obApPass, t, sizeof(_obApPass) - strlen(_obApPass) - 1);
  }
  int r = _obApPass[0] ? WiFi.apbegin(_obApSsid, _obApPass, _obApCh) : WiFi.apbegin(_obApSsid, _obApCh);
  if (r != WL_CONNECTED) { Serial.println("[ota-base] 熱點開啟失敗"); return; }
  ip4_addr_t ip, nm, gw; IP4_ADDR(&ip, 192, 168, 4, 1); IP4_ADDR(&nm, 255, 255, 255, 0); IP4_ADDR(&gw, 192, 168, 4, 1);
  dhcps_deinit(); netif_set_addr(&xnetif[1], &ip, &nm, &gw); dhcps_init(&xnetif[1]);
  _obApOn = true; _obLastTry = millis();
  Serial.println(String("[ota-base] 熱點已開：") + _obApSsid + "  http://192.168.4.1/");
}
#endif
#ifdef OTA_BASE_OWN_TRIGGER
extern "C" {
#include "ota_drv.h"
}
// 開始下載並更新（成功後板子自己重開）。server 給 NULL 就用目前的伺服器。回 false＝已經在更新中。
inline bool otaBaseGo(const char* server = NULL, int port = 0) {
  static char srv2[48];
  if (g_otaState != OtaState[0]) return false;
  if (server && server[0]) { strncpy(srv2, server, sizeof(srv2) - 1); _server = srv2; }
  if (port > 0) _port = port;
  ota_http(); return true;
}
static void _obOwnOtaTask(void*) {
  int ls = -1;
  for (;;) {
    if (ls < 0) {
      ls = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
      if (ls >= 0) {
        int on = 1; lwip_setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        struct sockaddr_in a; memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(5000); a.sin_addr.s_addr = INADDR_ANY;
        if (lwip_bind(ls, (struct sockaddr*)&a, sizeof(a)) < 0 || lwip_listen(ls, 2) < 0) { lwip_close(ls); ls = -1; }
      }
      if (ls < 0) { vTaskDelay(pdMS_TO_TICKS(2000)); continue; }
    }
    struct sockaddr_in c; socklen_t n = sizeof(c); int s = lwip_accept(ls, (struct sockaddr*)&c, &n);
    if (s < 0) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }
    int rt = 3000; lwip_setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt));
    char b[64]; int r = lwip_recv(s, b, sizeof(b) - 1, 0);
    if (r > 0) { b[r] = 0; lwip_send(s, b, r, 0); if (strstr(b, "start_ota")) otaBaseGo(); }
    vTaskDelay(pdMS_TO_TICKS(300)); lwip_close(s);
  }
}
#endif
static void _obStartOta() {               // 程式庫在 Wi-Fi 沒連上時會直接返回、不建立執行緒：連上才叫，而且只叫一次
  if (_obOtaStarted || !otaBaseOnline()) return;
  static char srv[] = OTA_BASE_SERVER;
#ifdef OTA_BASE_OWN_TRIGGER
  // ptcam 修改（2026-12-11）：不啟動程式庫的兩條執行緒。它的保活執行緒（每 3 秒 POST /api/connectedclients）在伺服器關掉連線後
  // 會繼續寫舊的 socket 編號，那個編號可能已經是專案自己正在服務的 HTTP 連線（實測長一點的請求會收到它的 POST）。
  // 改成自己聽 5000 埠的 start_ota，直接呼叫底層 ota_http()；專案另外可以呼叫 otaBaseGo() 從別的入口觸發。
  _port = OTA_BASE_SERVER_PORT; _server = srv; xTaskCreate(_obOwnOtaTask, "obOta", 4096, NULL, 2, NULL); _obOtaStarted = true;
#else
  _obOta.start_OTA_threads(OTA_BASE_SERVER_PORT, srv); _obOtaStarted = true;
#endif
  Serial.println("[ota-base] OTA 就緒  IP " + otaBaseIp());
}
static void _obNetTask(void*) {           // Wi-Fi 看門：斷線每 15 秒重連；連上後補啟動 OTA
#if OTA_BASE_AP
  uint32_t lastTick = 0;
  for (;;) {
    uint32_t now = millis(); bool on = otaBaseOnline();
    if (on) _obLastOnline = now;
    if (_obApReq) { _obApReq = false; vTaskDelay(pdMS_TO_TICKS(800)); _obApStart(); }
    if (!on && !_obApOn && _obApMode == 0 && now - _obLastOnline > OTA_BASE_AP_AFTER_S * 1000UL) _obApStart();
    bool due = now - lastTick > (on ? 5000UL : 15000UL);
    if (!on && !_obApOnly && (due || _obStaReq)) {
      bool quiet = !_obApOn || (otaBaseApClients() == 0 && !(_obApBusy && _obApBusy()));
      if (_obStaReq || (quiet && (!_obApOn || _obApMode == 1 || now - _obLastTry > OTA_BASE_AP_RETRY_S * 1000UL))) {   // 一直開熱點時照常每 15 秒重連
        _obStaReq = false; _obLastTry = now; _obReconnects++; _obConnect();
      }
    }
    if (due) lastTick = now;
    _obStartOta();
    vTaskDelay(pdMS_TO_TICKS(500));
  }
#else
  for (;;) {
    if (!otaBaseOnline()) { _obReconnects++; _obConnect(); }
    _obStartOta();
    vTaskDelay(pdMS_TO_TICKS(otaBaseOnline() ? 5000 : 15000));
  }
#endif
}
#if OTA_BASE_HTTP_PORT
static void _obHttpTask(void*) {          // 救援網頁：/status、/reboot
#if OTA_BASE_AP
  while (!otaBaseOnline() && !_obApOn) vTaskDelay(pdMS_TO_TICKS(1000));
#else
  while (!otaBaseOnline()) vTaskDelay(pdMS_TO_TICKS(1000));
#endif
  WiFiServer server(OTA_BASE_HTTP_PORT); server.begin();
  for (;;) {
    WiFiClient c = server.available();
    if (c) {
      String req; uint32_t t0 = millis();
      while (c.connected() && millis() - t0 < 1500 && req.indexOf("\r\n") < 0) { if (c.available()) req += (char)c.read(); else vTaskDelay(1); }
      bool rb = req.startsWith("GET /reboot");
      String body = rb ? String("{\"reboot\":true}") : otaBaseStatusJson();
      c.print(String("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: ") + String(body.length()) + "\r\n\r\n" + body);
      vTaskDelay(pdMS_TO_TICKS(50)); c.stop();
      if (rb) { vTaskDelay(pdMS_TO_TICKS(300)); sys_reset(); }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
#endif
inline void otaBaseBegin(const char* app, const char* ver) {
  _obApp = app; _obVer = ver;
  Serial.begin(115200); Serial.println(); Serial.println(String("[ota-base] ") + app + " " + ver + " 開機");
#if OTA_BASE_AP
  if (_obApMode == 1 && !_obApOnly) WiFi.enableConcurrent();     // 一直開熱點：一開始就用「連線＋熱點」模式，之後開熱點不必重啟 Wi-Fi
  if (!_obApOnly)
#endif
  for (int i = 0; i < 3 && !otaBaseOnline(); i++) { _obConnect(); if (!otaBaseOnline()) delay(2000); }   // 開機先同步試三次（實測過的路徑）
  Serial.println(String("[ota-base] Wi-Fi ") + (otaBaseOnline() ? otaBaseIp() : String("未連上，背景繼續重連")));
#if OTA_BASE_AP
  _obLastOnline = millis();
  if (_obApOnly) { WiFi.enableConcurrent(); }
  if (_obApOnly || _obApMode == 1 || (_obApMode == 0 && !otaBaseOnline())) _obApStart();   // 開機連不上就立刻開熱點
#endif
  _obStartOta();
  xTaskCreate(_obNetTask, "obNet", 4096, NULL, 2, NULL);
#if OTA_BASE_HTTP_PORT
  xTaskCreate(_obHttpTask, "obHttp", 4096, NULL, 1, NULL);
#endif
}
