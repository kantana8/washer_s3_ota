#include "WasherController.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#include <esp_wifi.h>
#include <time.h>

#include "AppConfig.h"

namespace {

struct RtcWashState {
  uint32_t magic;
  uint8_t activeOption;
  uint32_t remainingSeconds;
  uint32_t dryerRemSec[2];
  char recentBills[8][28];
  uint8_t recentBillIdx;
};

struct RelayJob {
  uint8_t pin;
  uint16_t count;
  uint16_t onMs;
  uint16_t offMs;
};

constexpr uint32_t kRtcWashMagic = 0x5741534AU; // 'WASJ' v3 with dual dryer + replay protection
constexpr char kFirmwareVersion[] = "3.5-v2.6";
RTC_NOINIT_ATTR RtcWashState s_rtcWashState;

bool isDuplicateBillId(const String& billId) {
  if (billId.isEmpty() || s_rtcWashState.magic != kRtcWashMagic) return false;
  for (uint8_t i = 0; i < 8; ++i) {
    if (s_rtcWashState.recentBills[i][0] != '\0' && billId.equals(s_rtcWashState.recentBills[i])) {
      return true;
    }
  }
  return false;
}

void recordProcessedBillId(const String& billId) {
  if (billId.isEmpty()) return;
  if (s_rtcWashState.magic != kRtcWashMagic) {
    memset(&s_rtcWashState, 0, sizeof(s_rtcWashState));
    s_rtcWashState.magic = kRtcWashMagic;
  }
  const uint8_t idx = s_rtcWashState.recentBillIdx % 8U;
  strncpy(s_rtcWashState.recentBills[idx], billId.c_str(), 27);
  s_rtcWashState.recentBills[idx][27] = '\0';
  s_rtcWashState.recentBillIdx = (idx + 1U) % 8U;
}

QueueHandle_t relayQueue = nullptr;
volatile uint32_t s_relayCompletedCount = 0;
uint8_t s_lastWorkingStage[2] = {0, 0};
volatile uint8_t s_lastWifiDiscReason = 0;
volatile bool s_wifiAssociated = false;
volatile uint8_t s_wifiStageDiscCount = 0;
char s_lastWifiDiscSsid[33] = {0};
volatile uint32_t s_wifiScanDoneSeq = 0;
volatile uint32_t s_wifiScanDoneStatus = 0;
volatile uint8_t s_wifiScanDoneNum = 0;

void onArduinoWifiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    s_wifiAssociated = true;
    Serial.println("[WiFiEvent] Associated with AP; awaiting DHCP IP");
  } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    s_wifiAssociated = true;
    s_wifiStageDiscCount = 0;
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    s_wifiAssociated = false;
    if (s_wifiStageDiscCount < 250) ++s_wifiStageDiscCount;
    s_lastWifiDiscReason = info.wifi_sta_disconnected.reason;
    const uint8_t len = info.wifi_sta_disconnected.ssid_len < 32 ? info.wifi_sta_disconnected.ssid_len : 32;
    memcpy(s_lastWifiDiscSsid, info.wifi_sta_disconnected.ssid, len);
    s_lastWifiDiscSsid[len] = '\0';
    Serial.printf("[WiFiEvent] Disconnected from '%s', reason=%u (discCnt=%u)\n",
                  s_lastWifiDiscSsid, s_lastWifiDiscReason, s_wifiStageDiscCount);
  } else if (event == ARDUINO_EVENT_WIFI_SCAN_DONE) {
    s_wifiScanDoneStatus = info.wifi_scan_done.status;
    s_wifiScanDoneNum = info.wifi_scan_done.number;
    __sync_synchronize();
    s_wifiScanDoneSeq = s_wifiScanDoneSeq + 1U;
    Serial.printf("[WiFiEvent] Scan done: seq=%lu status=%lu num=%u\n",
                  static_cast<unsigned long>(s_wifiScanDoneSeq),
                  static_cast<unsigned long>(s_wifiScanDoneStatus),
                  static_cast<unsigned>(s_wifiScanDoneNum));
  }
}

void relayTaskFunc(void* /*param*/) {
  RelayJob job{};
  for (;;) {
    if (xQueueReceive(relayQueue, &job, portMAX_DELAY) == pdTRUE) {
      if (job.count == 0) continue;
      const uint8_t targetPin = (job.pin == config::RelayPin2) ? config::RelayPin2 : config::RelayPin;
      const uint16_t onMs = (job.onMs >= 10 && job.onMs <= 2000) ? job.onMs : 80;
      const uint16_t offMs = (job.offMs >= 10 && job.offMs <= 2000) ? job.offMs : 120;
      Serial.printf("[RELAY] Firing %u hardware-precise pulses on IO%u (%ums HIGH / %ums LOW)\n",
                    job.count, targetPin, onMs, offMs);
      for (uint16_t i = 0; i < job.count; ++i) {
        digitalWrite(targetPin, HIGH);
        vTaskDelay(pdMS_TO_TICKS(onMs));
        digitalWrite(targetPin, LOW);
        vTaskDelay(pdMS_TO_TICKS(offMs));
      }
      digitalWrite(targetPin, LOW);
      s_relayCompletedCount += job.count;
      Serial.printf("[RELAY] %u pulses completed on IO%u\n", job.count, targetPin);
    }
  }
}

void applyRouterCompatWifiConfig() {
  // Enable 2.4GHz Channels 1..13 (Laos/Asia routers often auto-select Channel 12 or 13)
  // Configured ONCE at init to avoid resetting PHY init data or writing Flash before scans/connects.
  wifi_country_t country = {
    .cc = "LA",
    .schan = 1,
    .nchan = 13,
    .max_tx_power = 20, // 20 dBm per ESP-IDF wifi_country_t spec
    .policy = WIFI_COUNTRY_POLICY_MANUAL
  };
  esp_wifi_set_country(&country);
  WiFi.persistent(false);
  WiFi.setSleep(false);
  WiFi.setMinSecurity(WIFI_AUTH_OPEN);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
  esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
  esp_wifi_set_max_tx_power(76);
  esp_wifi_set_ps(WIFI_PS_NONE);
}

void startWifiCompatStage(uint8_t stageStep, const String& rawSsid, const String& rawPassword) {
  if (WiFi.getMode() != WIFI_STA) {
    WiFi.mode(WIFI_STA);
  }
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  // Non-blocking RAM-only disconnect (NEVER call WiFi.disconnect(false, true) which erases NVS Flash!)
  esp_wifi_disconnect();

  s_wifiAssociated = false;
  s_wifiStageDiscCount = 0;
  s_lastWifiDiscReason = 0;

  const uint8_t modeIdx = stageStep % 4;
  // 4-stage router compatibility engine (ESP32-S3):
  // Mode 0: 11b/g/n HT20, PMF capable=0, tx=76 (19 dBm), trimmed SSID/pass - Optimal for 99% of Lao routers
  // Mode 1: 11b/g/n HT20, PMF capable=1 (required=0), tx=76 (19 dBm), trimmed SSID - WPA2/WPA3 routers requiring PMF capable
  // Mode 2: 11b/g ONLY HT20, PMF=0, tx=68 (17 dBm), trimmed SSID/pass - Legacy WPA/TKIP or 802.11n-incompatible routers
  // Mode 3: 11b/g/n HT40, PMF=0, tx=52 (13 dBm), untrimmed SSID - Close-range RF overload / untrimmed SSID / HT40 fallback
  if (modeIdx == 2) {
    esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G);
    esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
  } else if (modeIdx == 3) {
    esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
    esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT40);
  } else {
    esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
    esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
  }

  const int8_t txPwr = (modeIdx == 3) ? 52 : ((modeIdx == 2) ? 68 : 76);
  esp_wifi_set_max_tx_power(txPwr);

  String ssid = rawSsid;
  if (modeIdx != 3) {
    ssid.trim();
  }
  String pass = rawPassword;
  if (modeIdx == 0 || modeIdx == 2) {
    pass.trim();
  }

  if (ssid.isEmpty()) {
    WiFi.begin();
    return;
  }

  if (pass.isEmpty()) {
    WiFi.begin(ssid.c_str(), nullptr, 0, nullptr, false);
  } else {
    WiFi.begin(ssid.c_str(), pass.c_str(), 0, nullptr, false);
  }

  wifi_config_t conf;
  memset(&conf, 0, sizeof(conf));
  if (esp_wifi_get_config(WIFI_IF_STA, &conf) == ESP_OK) {
    conf.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    conf.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    conf.sta.threshold.rssi = -127;
    conf.sta.threshold.authmode = WIFI_AUTH_OPEN;
    conf.sta.pmf_cfg.capable = (modeIdx == 1);
    conf.sta.pmf_cfg.required = false;
    conf.sta.rm_enabled = 0;
    conf.sta.btm_enabled = 0;
    conf.sta.mbo_enabled = 0;
    conf.sta.failure_retry_cnt = 5;
    if (esp_wifi_set_config(WIFI_IF_STA, &conf) != ESP_OK) {
      esp_wifi_disconnect();
      esp_wifi_set_config(WIFI_IF_STA, &conf);
    }
  }

  Serial.printf("[WiFi] Stage mode=%u (11%s %s, PMF=%d, tx=%d) -> SSID='%s' (len=%u)\n",
                modeIdx,
                (modeIdx == 2) ? "bg" : "bgn",
                (modeIdx == 3) ? "HT40" : "HT20",
                (modeIdx == 1) ? 1 : 0,
                txPwr, ssid.c_str(), ssid.length());
  esp_wifi_connect();
  WiFi.setSleep(false);
  esp_wifi_set_ps(WIFI_PS_NONE);
}

void parsePromoJsonObject(JsonObject obj, PromoState& out, bool slotInPromo[4]) {
  out.clear();
  for (uint8_t i = 0; i < 4; ++i) slotInPromo[i] = false;

  const bool isActive = obj["active"] | false;
  if (!isActive) return;

  out.active = true;
  out.promoId = obj["id"] | 0U;
  out.showBanner = obj["show_banner"] | true;
  out.endTs = obj["end_ts"] | 0U;

  String themeStr = String(obj["theme"] | "royal");
  themeStr.trim();
  themeStr.toLowerCase();
  if (themeStr == "red") out.themeId = PROMO_THEME_RED;
  else if (themeStr == "emerald" || themeStr == "green") out.themeId = PROMO_THEME_EMERALD;
  else if (themeStr == "purple" || themeStr == "violet") out.themeId = PROMO_THEME_PURPLE;
  else if (themeStr == "royal" || themeStr == "amber") out.themeId = PROMO_THEME_ROYAL;
  else out.themeId = PROMO_THEME_ROYAL;

  String dtypeStr = String(obj["dtype"] | "");
  dtypeStr.trim();
  dtypeStr.toLowerCase();
  if (dtypeStr == "percent") out.dtype = PROMO_PERCENT;
  else if (dtypeStr == "fixed") out.dtype = PROMO_FIXED;
  else out.dtype = PROMO_NONE;

  out.dval = obj["dval"] | 0.0;
  out.minPrice = obj["min_p"] | 1000;

  const char* badgeIn = obj["badge"] | "";
  strncpy(out.badge, badgeIn, sizeof(out.badge) - 1);
  out.badge[sizeof(out.badge) - 1] = '\0';

  const char* textIn = obj["text"] | "";
  strncpy(out.text, textIn, sizeof(out.text) - 1);
  out.text[sizeof(out.text) - 1] = '\0';

  if (obj["opts"].is<JsonArray>()) {
    JsonArray opts = obj["opts"].as<JsonArray>();
    for (JsonVariant v : opts) {
      const uint8_t s = v["s"] | 0;
      if (s >= 1 && s <= 4) {
        const uint8_t idx = s - 1;
        out.basePrice[idx] = v["b"] | 0U;
        out.promoPrice[idx] = v["p"] | 0U;
        slotInPromo[idx] = true;
      }
    }
  }
}

} // namespace

WasherController* WasherController::instance_ = nullptr;

WasherController::WasherController(AppSettings& settings, WasherView& view)
    : settings_(settings), view_(view) {}

void WasherController::begin() {
  instance_ = this;
  // Lock both IO45 (Upper #1 / Washer / Vending / Single Dryer) and IO46 (Lower #2) LOW as dedicated digital outputs.
  // Audio plays exclusively via the onboard ES8311 I2S Codec + FM8002E PA Speaker.
  pinMode(config::RelayPin, OUTPUT);
  digitalWrite(config::RelayPin, LOW);
  pinMode(config::RelayPin2, OUTPUT);
  digitalWrite(config::RelayPin2, LOW);

  if (!relayQueue) {
    relayQueue = xQueueCreate(10, sizeof(RelayJob));
    xTaskCreatePinnedToCore(relayTaskFunc, "relayTask", 2048, nullptr, 5, nullptr, 1);
  }

  WiFi.mode(WIFI_STA);
  WiFi.onEvent(onArduinoWifiEvent);
  applyRouterCompatWifiConfig();
  uint8_t initProfile = 0;
  if (!settings_.wifiEnabled1 && settings_.wifiEnabled2) initProfile = 1;
  if (settings_.wifiEnabled1 || settings_.wifiEnabled2) {
    connectWifiProfile(initProfile);
  } else {
    WiFi.disconnect(true, true);
    view_.setWifiStatus("WiFi: ປິດການໃຊ້ງານ (Disabled)");
  }
  configTime(7 * 3600, 0, "pool.ntp.org", "time.google.com");

  wifiClient_.setTimeout(1);
  mqtt_.setServer(settings_.mqttHost.c_str(), settings_.mqttPort);
  mqtt_.setBufferSize(2048);
  mqtt_.setKeepAlive(30);
  mqtt_.setSocketTimeout(1);
  mqtt_.setCallback(mqttThunk);
  view_.setDeviceMode(settings_.deviceMode);
  loadRuntime();
  if (settings_.deviceMode == MODE_SINGLE_DRYER) {
    dryerRemSec_[1] = 0;
    s_rtcWashState.dryerRemSec[1] = 0;
  }
  view_.setDryerRemaining(0, dryerRemSec_[0]);
  view_.setDryerRemaining(1, dryerRemSec_[1]);

  if (settings_.deviceMode == MODE_WASHER && activeOption_ && remainingSeconds_ > 0) {
    Serial.printf("[RESTORE] Resuming wash after power loss: option %u, %lu s remaining\n",
                  activeOption_, static_cast<unsigned long>(remainingSeconds_));
    resumeWash(activeOption_, remainingSeconds_);
  } else if (settings_.deviceMode == MODE_DRYER && (dryerRemSec_[0] > 0 || dryerRemSec_[1] > 0)) {
    Serial.printf("[RESTORE] Resuming dual dryer after power loss: cab1=%lu s, cab2=%lu s\n",
                  static_cast<unsigned long>(dryerRemSec_[0]), static_cast<unsigned long>(dryerRemSec_[1]));
    nextDryerTickAt_ = millis() + 1000;
    view_.show(Page::Select);
  } else if (settings_.deviceMode == MODE_SINGLE_DRYER && dryerRemSec_[0] > 0) {
    Serial.printf("[RESTORE] Resuming single dryer after power loss: cab1=%lu s\n",
                  static_cast<unsigned long>(dryerRemSec_[0]));
    nextDryerTickAt_ = millis() + 1000;
    view_.show(Page::Select);
  } else {
    clearRuntime();
    view_.show(Page::Home);
  }
}

bool WasherController::isAnyMachineActive() const {
  if (settings_.deviceMode == MODE_SINGLE_DRYER) {
    return dryerRemSec_[0] > 0;
  }
  return activeOption_ != 0 || dryerRemSec_[0] > 0 || dryerRemSec_[1] > 0;
}

void WasherController::update() {
  if (isUpdatingOta_) return;
  view_.update();
  serviceWifi();

  const uint32_t now = millis();
  const bool wifiConnected = WiFi.status() == WL_CONNECTED;
  if (wifiConnected) {
    const bool mqttDue = (nextMqttAttemptAt_ == 0) || (static_cast<int32_t>(now - nextMqttAttemptAt_) >= 0);
    if (!mqtt_.connected() && mqttDue &&
        !view_.isKeyboardVisible() && view_.page() != Page::WifiScan && !isScanningWifi_) {
      reconnectMqtt();
    }
    if (mqtt_.connected()) {
      mqtt_.loop();
    }
  }
  const bool mqttConnected = mqtt_.connected();
  static bool lastSyncWifi = false;
  static bool lastSyncMqtt = false;
  if (now >= nextUiSyncAt_ || wifiConnected != lastSyncWifi || mqttConnected != lastSyncMqtt) {
    nextUiSyncAt_ = now + 500;
    lastSyncWifi = wifiConnected;
    lastSyncMqtt = mqttConnected;
    view_.setConnection(wifiConnected, mqttConnected, wifiConnected ? WiFi.RSSI() : -100);
    view_.setActiveWifi(wifiProfile_, wifiConnected, wifiConnected ? WiFi.SSID() : "", wifiConnected ? WiFi.localIP().toString() : "");
  }

  // Connection Watchdog: show Page::Pause if MQTT disconnects for more than 30 seconds while idle
  if (wifiConnected && mqttConnected) {
    mqttDisconnectedAt_ = 0;
    // Auto-deliver pending wash completion if connection was restored
    if (pendingWorkingDoneOption_) {
      publish("tid/status", settings_.terminalId + "/working_done/option" + String(pendingWorkingDoneOption_));
      publish(countdownTopic(pendingWorkingDoneOption_), "{\"current_page\":6,\"countdown\":0}", true);
      pendingWorkingDoneOption_ = 0;
    }
    for (uint8_t cab = 0; cab < 2; ++cab) {
      if (pendingDryerDoneMask_ & (1U << cab)) {
        publish("tid/status", settings_.terminalId + "/working_done/option" + String(cab + 1));
        publish(countdownTopic(cab + 1), "{\"current_page\":6,\"countdown\":0}", true);
        pendingDryerDoneMask_ &= ~(1U << cab);
      }
    }
    if (pendingStartTestAck_ && static_cast<int32_t>(s_relayCompletedCount - pendingStartTestTarget_) >= 0) {
      pendingStartTestAck_ = false;
      publish("tid/status", settings_.terminalId + "/start_test_ok/1_pulse");
    }
    // Auto-Recovery: return to Home page when connection is restored if currently on Pause page, but NOT if server set it offline
    if (!isAnyMachineActive() && view_.page() == Page::Pause && !isOffline_ && !adminDisabled_ && !optionOffline_[0]) {
      Serial.println("[Watchdog] Connection restored; auto-recovering to Page::Home");
      view_.show(Page::Home);
    }
  } else {
    if (isAnyMachineActive()) {
      // Don't accumulate watchdog time during active washing/drying
      mqttDisconnectedAt_ = now;
    } else if (mqttDisconnectedAt_ == 0) {
      mqttDisconnectedAt_ = now;
    }
  }
  if (!isScanningWifi_ && mqttDisconnectedAt_ && (now - mqttDisconnectedAt_ > 30000) && !isAnyMachineActive() && 
      view_.page() != Page::Pause && view_.page() != Page::Pin && view_.page() != Page::Settings && view_.page() != Page::WifiScan) {
    Serial.println("[Watchdog] Disconnected >30s; showing Page::Pause");
    view_.setPauseText("ຢຸດໃຫ້ບໍລິການຊົ່ວຄາວ");
    view_.show(Page::Pause);
  }

  const Page curPage = view_.page();
  // Security auto-lock: exit PIN keypad after 25s inactivity and Settings/WifiScan after 90s inactivity
  if ((curPage == Page::Pin || curPage == Page::Settings || curPage == Page::WifiScan) && lv_disp_get_default()) {
    const uint32_t limitMs = (curPage == Page::Pin) ? 25000U : 90000U;
    if (lv_disp_get_inactive_time(nullptr) >= limitMs) {
      isScanningWifi_ = false;
      Serial.println("[SECURITY] Admin/PIN screen inactivity timeout -> auto-locking to Home/Pause");
      view_.show((isOffline_ || adminDisabled_) ? Page::Pause : Page::Home);
    }
  }
  const bool isTimedNavPage = (curPage == Page::Select || curPage == Page::SelectBank || curPage == Page::QrCode);
  if (isTimedNavPage && !activeOption_) {
    const uint32_t fullDurationMs = (curPage == Page::QrCode) ? config::QrScanTimeoutMs : config::PageTimeoutMs;
    if (pageTimeoutAt_ == 0) {
      pageTimeoutAt_ = now + fullDurationMs;
    }
    // Reset countdown back to full whenever any touch occurs on Select / SelectBank screen
    if ((curPage == Page::Select || curPage == Page::SelectBank) &&
        lv_disp_get_default() && lv_disp_get_inactive_time(nullptr) < 150U) {
      pageTimeoutAt_ = now + fullDurationMs;
    }
    if (curPage == Page::QrCode && view_.isQrLoaded() && !qrCountdownStarted_) {
      qrCountdownStarted_ = true;
      pageTimeoutAt_ = now + config::QrScanTimeoutMs;
    }
    if (curPage != Page::QrCode || view_.isQrLoaded()) {
      const uint32_t remSec = (pageTimeoutAt_ > now) ? ((pageTimeoutAt_ - now + 999U) / 1000U) : 0U;
      view_.setQrTimeoutSeconds(remSec);
    }

    if (now >= pageTimeoutAt_) {
      pageTimeoutAt_ = 0;
      qrCountdownStarted_ = false;
      view_.show(Page::Home);
    }
  } else if (!isTimedNavPage) {
    pageTimeoutAt_ = 0;
    qrCountdownStarted_ = false;
  }

  // Non-washer payment transition (Dryer, Single Dryer & Vending modes):
  // Show Page::PaymentSuccess ONCE after credit transfer completes, then return to Select/Home.
  if (nonWashPaymentUntil_ && now >= nonWashPaymentUntil_) {
    nonWashPaymentUntil_ = 0;
    nonWashPaymentSuccessUntil_ = now + config::PaymentSuccessMs;
    view_.show(Page::PaymentSuccess);
  }
  if (!nonWashPaymentUntil_ && nonWashPaymentSuccessUntil_ && now >= nonWashPaymentSuccessUntil_) {
    nonWashPaymentSuccessUntil_ = 0;
    if (returnToSelectAfterSuccess_ &&
        (settings_.deviceMode == MODE_DRYER || settings_.deviceMode == MODE_SINGLE_DRYER)) {
      returnToSelectAfterSuccess_ = false;
      view_.show(Page::Select);
      pageTimeoutAt_ = now + config::PageTimeoutMs;
    } else {
      returnToSelectAfterSuccess_ = false;
      view_.show(Page::Home);
    }
    if (lastFinishedOption_) {
      publish(countdownTopic(lastFinishedOption_), "{\"current_page\":0,\"countdown\":0}", true);
      lastFinishedOption_ = 0;
    }
  }

  if (activeOption_ && paymentUntil_ && now >= paymentUntil_) {
    paymentUntil_ = 0;
    paymentSuccessUntil_ = now + config::PaymentSuccessMs;
    view_.show(Page::PaymentSuccess);
  }
  if (activeOption_ && !paymentUntil_ && paymentSuccessUntil_ && now >= paymentSuccessUntil_) {
    paymentSuccessUntil_ = 0;
    runningPreviewUntil_ = now + 5000U;
    view_.show(Page::Running);
    view_.setCountdown(remainingSeconds_, activeOption_);
    nextCountdownAt_ = now + 1000;
  }
  if (activeOption_ && runningPreviewUntil_ && now >= runningPreviewUntil_) {
    runningPreviewUntil_ = 0;
    if (view_.page() == Page::Running) {
      view_.show(Page::Home);
    }
  }
  if (activeOption_ && !paymentUntil_ && !paymentSuccessUntil_ && now >= nextCountdownAt_) {
    nextCountdownAt_ += 1000;
    if (remainingSeconds_ > 0) --remainingSeconds_;
    view_.setCountdown(remainingSeconds_, activeOption_);
    // Update zero-wait RTC_NOINIT_ATTR state every 1s (survives brownout/soft reset with 1s accuracy)
    s_rtcWashState.magic = kRtcWashMagic;
    s_rtcWashState.activeOption = activeOption_;
    s_rtcWashState.remainingSeconds = remainingSeconds_;
    // Persist to NVS Flash every 15s (survives full cold power outage without wearing Flash or spamming MQTT)
    if ((remainingSeconds_ % 15 == 0) || (remainingSeconds_ == 0)) {
      saveRuntime();
    }
    if (remainingSeconds_ == 0) finishWash();
  }

  // Dryer independent 1s countdown loop (Dual: cab 0 & 1; Single Dryer: cab 0 ONLY)
  const uint8_t maxDryerCab = (settings_.deviceMode == MODE_SINGLE_DRYER) ? 1 : 2;
  const bool hasDryerRem = (dryerRemSec_[0] > 0) || (maxDryerCab > 1 && dryerRemSec_[1] > 0);
  if (hasDryerRem && now >= nextDryerTickAt_) {
    if (nextDryerTickAt_ == 0 || (now - nextDryerTickAt_ > 2000U)) {
      nextDryerTickAt_ = now + 1000U;
    } else {
      nextDryerTickAt_ += 1000U;
    }
    bool needSave = false;
    for (uint8_t cab = 0; cab < maxDryerCab; ++cab) {
      if (dryerRemSec_[cab] > 0) {
        --dryerRemSec_[cab];
        view_.setDryerRemaining(cab, dryerRemSec_[cab]);
        s_rtcWashState.magic = kRtcWashMagic;
        s_rtcWashState.dryerRemSec[cab] = dryerRemSec_[cab];
        publishDryerCountdown(cab);
        if (dryerRemSec_[cab] == 0) {
          if (mqtt_.connected()) {
            publish("tid/status", settings_.terminalId + "/working_done/option" + String(cab + 1));
            publish(countdownTopic(cab + 1), "{\"current_page\":6,\"countdown\":0}", true);
          } else {
            pendingDryerDoneMask_ |= (1U << cab);
          }
          beep(3);
          needSave = true;
        } else if ((dryerRemSec_[cab] % 15U) == 0U) {
          needSave = true;
        }
      }
    }
    if (needSave) {
      saveRuntime();
    }
  }

  if (successUntil_ && now >= successUntil_) {
    successUntil_ = 0;
    view_.hideResetPopup();
    if (returnToSelectAfterSuccess_ &&
        (settings_.deviceMode == MODE_DRYER || settings_.deviceMode == MODE_SINGLE_DRYER)) {
      returnToSelectAfterSuccess_ = false;
      view_.show(Page::Select);
      pageTimeoutAt_ = now + config::PageTimeoutMs;
    } else {
      returnToSelectAfterSuccess_ = false;
      view_.show(Page::Home);
    }
    if (lastFinishedOption_) {
      publish(countdownTopic(lastFinishedOption_), "{\"current_page\":0,\"countdown\":0}", true);
      lastFinishedOption_ = 0;
    }
  }

  checkPromoExpiry();
}

void WasherController::onOptionSelected(uint8_t option) {
  if (option < 1 || option > 4) return;
  uint32_t price = prices_[option - 1];
  if (settings_.deviceMode == MODE_DRYER && price == 0) {
    price = (option <= 2) ? 30000 : 5000;
  } else if (settings_.deviceMode == MODE_SINGLE_DRYER) {
    if (option > 2) return;
    if (price == 0) price = (option == 1) ? 30000 : 5000;
  }
  onOptionSelectedWithAmount(option, price, 1);
}

void WasherController::onOptionSelectedWithAmount(uint8_t option, uint32_t amount, uint8_t multiplier) {
  if (option < 1 || option > 4) return;
  if (settings_.deviceMode == MODE_WASHER && activeOption_) {
    runningPreviewUntil_ = millis() + 5000U;
    view_.show(Page::Running);
    view_.setCountdown(remainingSeconds_, activeOption_);
    return;
  }
  if (settings_.deviceMode == MODE_DRYER && (option == 3 || option == 4)) {
    const uint8_t cab = (option == 4) ? 1 : 0;
    if (dryerRemSec_[cab] > 0 && dryerRemSec_[cab] <= 240U) {
      Serial.printf("[DRYER COOLDOWN] Rejecting option %u: cabinet #%u in 4-min cool-down (%lu s)\n",
                    option, cab + 1, static_cast<unsigned long>(dryerRemSec_[cab]));
      beep(2);
      return;
    }
  }
  if (settings_.deviceMode == MODE_SINGLE_DRYER) {
    if (option > 2) return;
    if (option == 2 && dryerRemSec_[0] > 0 && dryerRemSec_[0] <= 240U) {
      Serial.printf("[SINGLE DRYER COOLDOWN] Rejecting option 2: cabinet #1 in 4-min cool-down (%lu s)\n",
                    static_cast<unsigned long>(dryerRemSec_[0]));
      beep(2);
      return;
    }
  }
  if (settings_.deviceMode == MODE_WASHER && (optionOffline_[option - 1] || amount == 0)) {
    Serial.printf("[FLOW] Option %u is offline or price is 0, cannot select\n", option);
    beep(1);
    return;
  }
  selectedOption_ = option;
  selectedMultiplier_ = (multiplier < 1) ? 1 : (multiplier > 10 ? 10 : multiplier);
  uint32_t fallbackPrice = 10000;
  if (settings_.deviceMode == MODE_DRYER) {
    fallbackPrice = (option <= 2) ? 30000 : 5000;
  } else if (settings_.deviceMode == MODE_SINGLE_DRYER) {
    fallbackPrice = (option == 1) ? 30000 : 5000;
  }
  selectedAmount_ = (amount > 0) ? amount : ((prices_[option - 1] > 0) ? prices_[option - 1] : fallbackPrice);
  qrCountdownStarted_ = false;
  if (settings_.deviceMode == MODE_WASHER) {
    view_.setPrice(option, selectedAmount_);
  }
  pageTimeoutAt_ = millis() + config::PageTimeoutMs;
  if (settings_.gatewayBcelMode) {
    view_.setSelectedBank("lapnet");
    view_.show(Page::QrCode);
    view_.setQrOption(option);
    const uint32_t rnd = (esp_random() % 9000U) + 1000U;
    const String billId = settings_.terminalId + "-B" + String(option) + String(rnd);
    const String payload = settings_.terminalId + ",bcel," + String(selectedAmount_) + "," + billId;
    publish("tid/qrcode/option" + String(option), payload);
  } else {
    view_.setSelectBankOption(option);
    view_.show(Page::SelectBank);
  }
}

bool WasherController::onModeChangeRequested(uint8_t newMode) {
  if (newMode > MODE_SINGLE_DRYER) return false;
  if (!mqtt_.connected()) {
    Serial.println("[MODE] Offline: mode switch blocked until connected to server");
    return false;
  }
  if (newMode == MODE_SINGLE_DRYER) {
    const bool hadCab2 = (dryerRemSec_[1] > 0);
    dryerRemSec_[1] = 0;
    s_rtcWashState.dryerRemSec[1] = 0;
    view_.setDryerRemaining(1, 0);
    if (hadCab2) {
      saveRuntime();
      publish(countdownTopic(2), "{\"current_page\":0,\"countdown\":0}", true);
    }
  }
  settings_.saveDeviceMode(newMode);
  view_.setDeviceMode(newMode);
  const String modeStr = settings_.modeString();
  publish("tid/status", settings_.terminalId + "/mode/" + modeStr);
  publish(settings_.terminalId + "/mode/" + modeStr, modeStr);
  publishConfiguration();
  for (uint8_t opt = 1; opt <= 4; ++opt) {
    publish("tid/price/option" + String(opt), settings_.terminalId);
  }
  Serial.printf("[MODE] Switched operating mode to %s (%u) and synced to server\n", modeStr.c_str(), newMode);
  return true;
}

void WasherController::onBankSelected(const char* bankCode) {
  if (!selectedOption_ || selectedOption_ > 4 || !bankCode) return;
  qrCountdownStarted_ = false;
  view_.setSelectedBank(bankCode);
  view_.show(Page::QrCode);
  view_.setQrOption(selectedOption_);
  const uint32_t reqAmt = (selectedAmount_ > 0) ? selectedAmount_ : prices_[selectedOption_ - 1];
  pageTimeoutAt_ = millis() + config::PageTimeoutMs;
  const uint32_t rnd = (esp_random() % 9000U) + 1000U;
  const String billId = settings_.terminalId + "-B" + String(selectedOption_) + String(rnd);
  const String payload = settings_.terminalId + "," + String(bankCode) + "," + String(reqAmt) + "," + billId;
  publish("tid/qrcode/option" + String(selectedOption_), payload);
}

void WasherController::onPricePageOpened() {
  if (settings_.deviceMode == MODE_WASHER && activeOption_) {
    runningPreviewUntil_ = millis() + 5000U;
    view_.show(Page::Running);
    view_.setCountdown(remainingSeconds_, activeOption_);
    return;
  }
  view_.show(Page::Select);
  pageTimeoutAt_ = millis() + config::PageTimeoutMs;
  if (prices_[0] == 0 && prices_[1] == 0 && prices_[2] == 0 && !optionOffline_[0]) {
    for (uint8_t option = 1; option <= 4; ++option) {
      publish("tid/price/option" + String(option), settings_.terminalId);
    }
  }
}

void WasherController::onBackRequested() {
  qrCountdownStarted_ = false;
  if (view_.page() == Page::QrCode) {
    if (settings_.gatewayBcelMode) {
      view_.show(Page::Select);
    } else {
      view_.setSelectBankOption(selectedOption_);
      view_.show(Page::SelectBank);
    }
    pageTimeoutAt_ = millis() + config::PageTimeoutMs;
  } else if (view_.page() == Page::SelectBank) {
    view_.show(Page::Select);
    pageTimeoutAt_ = millis() + config::PageTimeoutMs;
  } else {
    pageTimeoutAt_ = 0;
    view_.show(Page::Home);
  }
}

void WasherController::onSettingsSaved() {
  isScanningWifi_ = false;
  mqtt_.disconnect();
  mqtt_.setServer(settings_.mqttHost.c_str(), settings_.mqttPort);
  mqttRetryBackoffMs_ = 0;
  nextMqttAttemptAt_ = 0;

  if (!settings_.wifiEnabled1 && !settings_.wifiEnabled2) {
    WiFi.disconnect(true, true);
    view_.setWifiStatus("WiFi: ປິດການໃຊ້ງານ (Disabled)");
    return;
  }

  const String activeSsid = wifiProfile_ ? settings_.wifiSsid2 : settings_.wifiSsid;
  const String activePass = wifiProfile_ ? settings_.wifiPassword2 : settings_.wifiPassword;
  if (WiFi.status() != WL_CONNECTED || WiFi.SSID() != activeSsid || WiFi.psk() != activePass) {
    uint8_t targetProfile = wifiProfile_;
    if (targetProfile == 0 && (!settings_.wifiEnabled1 || settings_.wifiSsid.isEmpty()) && settings_.wifiEnabled2 && !settings_.wifiSsid2.isEmpty()) {
      targetProfile = 1;
    } else if (targetProfile == 1 && (!settings_.wifiEnabled2 || settings_.wifiSsid2.isEmpty()) && settings_.wifiEnabled1 && !settings_.wifiSsid.isEmpty()) {
      targetProfile = 0;
    }
    wifiFailedAttempts_ = 0;
    s_lastWorkingStage[targetProfile] = 0;
    connectWifiProfile(targetProfile);
  }
}

void WasherController::onRelayTest(uint8_t option, uint8_t pulseCount) {
  uint8_t targetPin = config::RelayPin;
  // MODE_SINGLE_DRYER ALWAYS drives config::RelayPin (IO45) — NEVER IO46.
  if (settings_.deviceMode == MODE_DRYER && (option == 2 || option == 4)) {
    targetPin = config::RelayPin2;
  }
  beginRelayPulses(pulseCount, targetPin);
}

void WasherController::onWifiConnectRequested(uint8_t profile, const String&, const String&) {
  const uint8_t targetProfile = profile > 1 ? 0 : profile;
  isScanningWifi_ = false;
  mqtt_.disconnect();
  wifiFailedAttempts_ = 0;
  s_lastWorkingStage[targetProfile] = 0;
  mqttRetryBackoffMs_ = 0;
  nextMqttAttemptAt_ = 0;
  connectWifiProfile(targetProfile);
}

void WasherController::onWifiScanStarted() {
  isScanningWifi_ = true;
  mqtt_.disconnect();
  esp_wifi_disconnect();
}

void WasherController::onWifiScanEnded() {
  isScanningWifi_ = false;
  wifiAttemptStartedAt_ = millis();
  connectWifiProfile(wifiProfile_);
}

uint32_t WasherController::wifiScanDoneSeq() {
  const uint32_t seq = s_wifiScanDoneSeq;
  __sync_synchronize();
  return seq;
}

uint32_t WasherController::wifiScanDoneStatus() {
  return s_wifiScanDoneStatus;
}

uint8_t WasherController::wifiScanDoneNum() {
  return s_wifiScanDoneNum;
}

void WasherController::mqttThunk(char* topic, uint8_t* payload, unsigned int length) {
  if (!instance_) return;
  const String topicStr(topic);
  String message;
  message.reserve(length + 1);
  for (unsigned int i = 0; i < length; ++i) message += static_cast<char>(payload[i]);
  instance_->handleMqtt(topicStr, message);
}

void WasherController::handleMqtt(const String& topic, const String& message) {
  Serial.printf("[MQTT] %s -> %s\n", topic.c_str(), message.c_str());
  if (topic == tidTopic("/qrcode/res") || topic == settings_.terminalId + "/qrcode/res" ||
      topic == tidTopic("/qrcode") || topic == settings_.terminalId + "/qrcode") {
    Serial.printf("[QR] Received QR payload: len=%u\n", message.length());
    view_.setQrCode(message);
    return;
  }

  if (topic == tidTopic("/promo") || topic == settings_.terminalId + "/promo") {
    handlePromoMessage(message);
    return;
  }

  if (topic == tidTopic("/dryer_no") || topic == settings_.terminalId + "/dryer_no") {
    const int commaIdx = message.indexOf(',');
    String n1 = (commaIdx >= 0) ? message.substring(0, commaIdx) : message;
    String n2 = (commaIdx >= 0) ? message.substring(commaIdx + 1) : settings_.dryerNo[1];
    settings_.saveDryerNumbers(n1, n2);
    view_.refreshDryerNumbers();
    Serial.printf("[MQTT] Updated dryer numbers: Upper=#%s, Lower=#%s\n",
                  settings_.dryerNo[0].c_str(), settings_.dryerNo[1].c_str());
    return;
  }

  if (topic == tidTopic("/mode") || topic == settings_.terminalId + "/mode") {
    const uint8_t newMode = AppSettings::parseModeString(message, settings_.deviceMode);
    if (settings_.deviceMode != newMode) {
      if (newMode == MODE_SINGLE_DRYER) {
        const bool hadCab2 = (dryerRemSec_[1] > 0);
        dryerRemSec_[1] = 0;
        s_rtcWashState.dryerRemSec[1] = 0;
        view_.setDryerRemaining(1, 0);
        if (hadCab2) {
          saveRuntime();
          publish(countdownTopic(2), "{\"current_page\":0,\"countdown\":0}", true);
        }
      }
      settings_.saveDeviceMode(newMode);
      view_.setDeviceMode(newMode);
      const String modeStr = settings_.modeString();
      publish("tid/status", settings_.terminalId + "/mode/" + modeStr);
      publish(settings_.terminalId + "/mode/" + modeStr, modeStr);
      for (uint8_t opt = 1; opt <= 4; ++opt) {
        publish("tid/price/option" + String(opt), settings_.terminalId);
      }
      Serial.printf("[MQTT] Updated device_mode to %s (%u)\n", modeStr.c_str(), newMode);
    }
    return;
  }

  if (topic == "v1/terminal/" + settings_.terminalId + "/res") {
    JsonDocument doc;
    if (deserializeJson(doc, message) == DeserializationError::Ok) {
      const String action = doc["action"] | "";
      if (action == "show_qr") {
        const String qrStr = doc["qr_string"] | "";
        if (!qrStr.isEmpty()) view_.setQrCode(qrStr);
      } else if (action == "remote_cmd") {
        const String cmd = doc["command"] | "";
        if (cmd == "mode_washer" || cmd == "mode_dryer" || cmd == "mode_vending" || cmd == "mode_single_dryer") {
          uint8_t m = MODE_WASHER;
          if (cmd == "mode_dryer") m = MODE_DRYER;
          else if (cmd == "mode_vending") m = MODE_VENDING;
          else if (cmd == "mode_single_dryer") m = MODE_SINGLE_DRYER;
          const bool modeChanged = (settings_.deviceMode != m);
          if (modeChanged) {
            if (m == MODE_SINGLE_DRYER) {
              const bool hadCab2 = (dryerRemSec_[1] > 0);
              dryerRemSec_[1] = 0;
              s_rtcWashState.dryerRemSec[1] = 0;
              view_.setDryerRemaining(1, 0);
              if (hadCab2) {
                saveRuntime();
                publish(countdownTopic(2), "{\"current_page\":0,\"countdown\":0}", true);
              }
            }
            settings_.saveDeviceMode(m);
          }
          if (!doc["dryer1_no"].isNull() || !doc["dryer2_no"].isNull()) {
            const String d1 = doc["dryer1_no"] | settings_.dryerNo[0];
            const String d2 = doc["dryer2_no"] | settings_.dryerNo[1];
            settings_.saveDryerNumbers(d1, d2);
          }
          if (doc["options"].is<JsonArray>()) {
            JsonArray opts = doc["options"].as<JsonArray>();
            uint8_t idx = 0;
            bool durationsChanged = false;
            for (JsonVariant v : opts) {
              if (idx >= 4) break;
              uint8_t slotIdx = idx;
              if (v["slot"].is<uint8_t>()) {
                const uint8_t s = v["slot"].as<uint8_t>();
                if (s >= 1 && s <= 4) slotIdx = s - 1;
              }
              const uint32_t p = v["price"] | 0;
              const bool en = v["enabled"] | true;
              prices_[slotIdx] = en ? p : 0;
              optionOffline_[slotIdx] = adminDisabled_ ? true : !en;
              view_.setPrice(slotIdx + 1, prices_[slotIdx]);
              const uint16_t dur = v["duration"] | 0;
              if (dur >= 1 && dur <= 180) {
                if (m == MODE_DRYER) {
                  if (settings_.dryerDurationMinutes[slotIdx] != dur) {
                    settings_.dryerDurationMinutes[slotIdx] = dur;
                    durationsChanged = true;
                  }
                } else if (m == MODE_SINGLE_DRYER) {
                  if (slotIdx < 2 && settings_.singleDryerDurationMinutes[slotIdx] != dur) {
                    settings_.singleDryerDurationMinutes[slotIdx] = dur;
                    durationsChanged = true;
                  }
                } else if (m == MODE_WASHER) {
                  if (settings_.durationMinutes[slotIdx] != dur) {
                    settings_.durationMinutes[slotIdx] = dur;
                    durationsChanged = true;
                  }
                }
              }
              ++idx;
            }
            if (durationsChanged) {
              settings_.save();
              Serial.printf("[MQTT] Synced option durations (mode=%u)\n", static_cast<unsigned>(m));
            }
          }
          view_.setDeviceMode(m);
          if (modeChanged) {
            const String modeStr = settings_.modeString();
            publish("tid/status", settings_.terminalId + "/mode/" + modeStr);
            publish(settings_.terminalId + "/mode/" + modeStr, modeStr);
          }
        } else if (cmd == "promo_sync") {
          PromoState parsed{};
          bool slotInPromo[4] = {false, false, false, false};
          if (doc["promo"].is<JsonObject>()) {
            parsePromoJsonObject(doc["promo"].as<JsonObject>(), parsed, slotInPromo);
          } else {
            parsePromoJsonObject(doc.as<JsonObject>(), parsed, slotInPromo);
          }
          applyParsedPromo(parsed, slotInPromo);
        } else if (cmd == "stop_dryer_1") {
          stopDryerCabinet(0, true);
        } else if (cmd == "stop_dryer_2") {
          if (settings_.deviceMode != MODE_SINGLE_DRYER) {
            stopDryerCabinet(1, true);
          }
        } else if (cmd == "stop" || cmd == "reset") {
          stopWash(true);
        } else if (cmd == "enable" || cmd == "online") {
          adminDisabled_ = false;
          isOffline_ = false;
          restoreModeFallbackPrices();
          if (!isAnyMachineActive() && view_.page() != Page::Settings && view_.page() != Page::Pin && view_.page() != Page::WifiScan) {
            view_.show(Page::Home);
          }
          const int32_t rssi = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : -100;
          publish("tid/status", settings_.terminalId + "/connected/" + String(rssi) + "/" + kFirmwareVersion + "/" + settings_.modeString());
        } else if (cmd == "disable" || cmd == "offline") {
          adminDisabled_ = true;
          isOffline_ = true;
          optionOffline_[0] = optionOffline_[1] = optionOffline_[2] = optionOffline_[3] = true;
          if (!isAnyMachineActive() && view_.page() != Page::Settings && view_.page() != Page::Pin && view_.page() != Page::WifiScan) {
            view_.setPauseText("ຢຸດໃຫ້ບໍລິການຊົ່ວຄາວ");
            view_.show(Page::Pause);
          }
          const int32_t rssi = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : -100;
          publish("tid/status", settings_.terminalId + "/connected/" + String(rssi) + "/" + kFirmwareVersion + "/" + settings_.modeString());
        } else if (cmd == "reboot" || cmd == "restart") {
          Serial.println("[MQTT] Remote reboot requested via v1/terminal/res");
          publish("tid/status", settings_.terminalId + "/rebooting");
          mqtt_.loop();
          delay(150);
          ESP.restart();
        } else if (cmd == "connect_test") {
          mqttRetryBackoffMs_ = 0;
          const int32_t rssi = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : -100;
          publish("tid/status", settings_.terminalId + "/connected/" + String(rssi) + "/" + kFirmwareVersion + "/" + settings_.modeString());
          if (activeOption_) publishCountdown();
          const uint8_t maxCab = (settings_.deviceMode == MODE_SINGLE_DRYER) ? 1 : 2;
          for (uint8_t cab = 0; cab < maxCab; ++cab) {
            if (dryerRemSec_[cab] > 0) publishDryerCountdown(cab);
          }
        } else if (cmd == "ota_update") {
          const String otaUrl = doc["url"] | "";
          if (!otaUrl.isEmpty()) handleOtaRequest(otaUrl);
        } else if (cmd == "cap_idle" || cmd == "cap_run") {
          const bool isRun = (cmd == "cap_run");
          const uint8_t oldMode = settings_.deviceMode;
          const uint32_t oldRem0 = dryerRemSec_[0];
          const uint32_t oldRem1 = dryerRemSec_[1];

          settings_.deviceMode = MODE_DRYER;
          view_.setDeviceMode(MODE_DRYER);
          view_.setDryerRemaining(0, isRun ? 1455U : 0U);
          view_.setDryerRemaining(1, 0U);
          view_.show(Page::Select);
          lv_timer_handler();

          const size_t kMaxRle = 98304;
          uint8_t* rle = static_cast<uint8_t*>(heap_caps_malloc(kMaxRle, MALLOC_CAP_8BIT));
          if (rle) {
            washerui::App.beginRleCapture(rle, kMaxRle);
            lv_obj_invalidate(lv_scr_act());
            lv_refr_now(nullptr);
            size_t rleLen = washerui::App.endRleCapture();
            while (rleLen % 3 != 0 && rleLen < kMaxRle) rle[rleLen++] = 0;

            static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            const size_t kChunkRaw = 150;
            const size_t totalChunks = (rleLen + kChunkRaw - 1) / kChunkRaw;
            const String capName = isRun ? "35_dryer_running" : "35_dryer_idle";

            publish("tid/scr/" + capName + "/begin",
                    "480,320," + String(totalChunks) + "," + String(rleLen));
            mqtt_.loop();
            delay(20);

            char b64[208];
            for (size_t c = 0; c < totalChunks; ++c) {
              size_t off = c * kChunkRaw;
              size_t len = (rleLen - off > kChunkRaw) ? kChunkRaw : (rleLen - off);
              size_t outIdx = 0;
              for (size_t j = 0; j < len; j += 3) {
                uint32_t v = (static_cast<uint32_t>(rle[off + j]) << 16) |
                             (static_cast<uint32_t>(rle[off + j + 1]) << 8) |
                             static_cast<uint32_t>(rle[off + j + 2]);
                b64[outIdx++] = kB64[(v >> 18) & 0x3F];
                b64[outIdx++] = kB64[(v >> 12) & 0x3F];
                b64[outIdx++] = kB64[(v >> 6) & 0x3F];
                b64[outIdx++] = kB64[v & 0x3F];
              }
              b64[outIdx] = '\0';
              publish("tid/scr/" + capName + "/" + String(c), b64);
              mqtt_.loop();
              esp_task_wdt_reset();
              delay(15);
            }
            publish("tid/scr/" + capName + "/end", "done");
            mqtt_.loop();
            heap_caps_free(rle);
          }

          settings_.deviceMode = oldMode;
          view_.setDeviceMode(oldMode);
          view_.setDryerRemaining(0, oldRem0);
          view_.setDryerRemaining(1, oldRem1);
        }
      } else if (action == "payment_success" || action == "inject_credit_auto" || action == "inject_credit_manual") {
        const uint8_t slot = doc["slot"] | (selectedOption_ ? selectedOption_ : 1);
        const uint8_t mult = doc["multiplier"] | 1;
        const uint32_t amt = doc["amount"] | 0;
        const String billId = String(doc["bill_id"] | "");
        const String manualTicketId = String(doc["manual_ticket_id"] | "");
        const String reqTopic = "v1/terminal/" + settings_.terminalId + "/req";
        const uint32_t lpp = (settings_.lakPerPulse >= 50) ? settings_.lakPerPulse : 5000;
        const uint32_t effAmt = amt > 0 ? amt : (selectedAmount_ > 0 ? selectedAmount_ : 10000);
        const uint16_t totalPulses = static_cast<uint16_t>(min<uint32_t>(2000U, max<uint32_t>(1U, effAmt / lpp)));
        const String refId = billId.length() > 0 ? billId : manualTicketId;

        if (action == "inject_credit_manual") {
          publish(reqTopic, "{\"action\":\"ack_inject_manual\",\"manual_ticket_id\":\"" + refId +
                            "\",\"amount\":" + String(effAmt) + ",\"status\":\"ok\"}");
        } else {
          publish(reqTopic, "{\"action\":\"ack_inject_auto\",\"bill_id\":\"" + refId +
                            "\",\"amount\":" + String(effAmt) + ",\"status\":\"ok\"}");
        }
        if (!refId.isEmpty() && isDuplicateBillId(refId)) {
          Serial.printf("[SECURITY] Ignoring duplicate/replayed bill_id=%s\n", refId.c_str());
          return;
        }
        if (!refId.isEmpty()) {
          recordProcessedBillId(refId);
        }
        startWash(slot, mult, amt);
        if (refId.length() > 0) {
          publish(reqTopic, "{\"action\":\"dispense_progress\",\"bill_id\":\"" + refId +
                            "\",\"amount\":" + String(effAmt) +
                            ",\"lak_per_pulse\":" + String(lpp) +
                            ",\"total_pulses\":" + String(totalPulses) +
                            ",\"done_pulses\":" + String(totalPulses) +
                            ",\"remaining_pulses\":0,\"status\":\"completed\"}");
        }
      }
    }
    return;
  }

  for (uint8_t option = 1; option <= 4; ++option) {
    if (topic == tidTopic("/price/option" + String(option)) ||
        topic == settings_.terminalId + "/price/option" + String(option)) {
      if (message.equalsIgnoreCase("offline")) {
        prices_[option - 1] = 0;
        optionOffline_[option - 1] = true;
        view_.setPrice(option, 0);
        Serial.printf("[PRICE] Option %u is OFFLINE\n", option);
        if (option == 1 || (optionOffline_[0] && optionOffline_[1] && optionOffline_[2])) {
          isOffline_ = true;
        }
        if (!isAnyMachineActive() && isOffline_) {
          if (view_.page() != Page::Settings && view_.page() != Page::Pin && view_.page() != Page::WifiScan) {
            view_.setPauseText("ຢຸດໃຫ້ບໍລິການຊົ່ວຄາວ");
            view_.show(Page::Pause);
          }
        }
        return;
      }
      if (adminDisabled_) {
        const uint32_t parsedPrice = static_cast<uint32_t>(message.toInt());
        if (parsedPrice > 0) prices_[option - 1] = parsedPrice;
        return;
      }
      optionOffline_[option - 1] = false;
      prices_[option - 1] = message.toInt();
      view_.setPrice(option, prices_[option - 1]);
      if (option == 1 && prices_[0] > 0) {
        isOffline_ = false;
      }
      if (!isAnyMachineActive() && view_.page() == Page::Pause && !isOffline_ && !adminDisabled_) {
        Serial.println("[PRICE] Valid price received; returning to Home page");
        view_.show(Page::Home);
      }
      return;
    }
    if (topic == tidTopic("/start/option" + String(option)) ||
        topic == settings_.terminalId + "/start/option" + String(option)) {
      const String p1 = "onepay/option" + String(option);
      const String p2 = "web/option" + String(option);
      if (message.startsWith(p1) || message.startsWith(p2)) {
        uint8_t mult = 1;
        uint32_t customAmt = 0;
        const int c1 = message.indexOf(':');
        if (c1 > 0) {
          const int c2 = message.indexOf(':', c1 + 1);
          if (c2 > c1) {
            mult = static_cast<uint8_t>(max<long>(1, message.substring(c1 + 1, c2).toInt()));
            customAmt = static_cast<uint32_t>(max<long>(0, message.substring(c2 + 1).toInt()));
          } else {
            mult = static_cast<uint8_t>(max<long>(1, message.substring(c1 + 1).toInt()));
          }
        }
        startWash(option, mult, customAmt);
      }
      return;
    }
  }

  if (topic == tidTopic("/status") || topic == settings_.terminalId + "/status") {
    if (message == "online" || message == "enable") {
      adminDisabled_ = false;
      isOffline_ = false;
      restoreModeFallbackPrices();
      if (!isAnyMachineActive() && view_.page() != Page::Settings && view_.page() != Page::Pin && view_.page() != Page::WifiScan) {
        view_.show(Page::Home);
      }
    }
    else if (message == "offline" || message == "disable") {
      adminDisabled_ = true;
      isOffline_ = true;
      optionOffline_[0] = optionOffline_[1] = optionOffline_[2] = optionOffline_[3] = true;
      if (!isAnyMachineActive() && view_.page() != Page::Settings && view_.page() != Page::Pin && view_.page() != Page::WifiScan) {
        view_.setPauseText("ຢຸດໃຫ້ບໍລິການຊົ່ວຄາວ");
        view_.show(Page::Pause);
      }
    }
    else if (message == "reboot" || message == "restart") {
      Serial.println("[MQTT] Remote reboot requested via tid/status");
      publish("tid/status", settings_.terminalId + "/rebooting");
      mqtt_.loop();
      delay(150);
      ESP.restart();
    }
    else if (message == "connect_test") {
      mqttRetryBackoffMs_ = 0;
      const int32_t rssi = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : -100;
      publish("tid/status", settings_.terminalId + "/connected/" + String(rssi) + "/" + kFirmwareVersion + "/" + settings_.modeString());
      if (activeOption_) {
        publishCountdown();
      }
      const uint8_t maxCab = (settings_.deviceMode == MODE_SINGLE_DRYER) ? 1 : 2;
      for (uint8_t cab = 0; cab < maxCab; ++cab) {
        if (dryerRemSec_[cab] > 0) publishDryerCountdown(cab);
      }
    }
    else if (message == "stop_1") {
      stopDryerCabinet(0, true);
    }
    else if (message == "stop_2") {
      if (settings_.deviceMode != MODE_SINGLE_DRYER) {
        stopDryerCabinet(1, true);
      }
    }
    else if (message == "stop") {
      stopWash(true);
    }
    return;
  }
  if ((topic == tidTopic("/start_test") || topic == settings_.terminalId + "/start_test") && message == "click") {
    pendingStartTestTarget_ = s_relayCompletedCount + 1;
    pendingStartTestAck_ = true;
    beginRelayPulses(1, config::RelayPin);
    beep(1);
    return;
  }
  if (topic == settings_.terminalId + "/pulse/statas" || topic == settings_.terminalId + "/pulse/status") {
    publishConfiguration();
  }
  if (topic == tidTopic("/gateway") || topic == settings_.terminalId + "/gateway") {
    String gw = message;
    gw.trim();
    gw.toLowerCase();
    const bool bcelMode = (gw != "phajay");
    if (settings_.gatewayBcelMode != bcelMode) {
      settings_.saveGatewayMode(bcelMode);
      Serial.printf("[GATEWAY] Updated gateway mode to %s\n", bcelMode ? "BCEL (Direct QR)" : "Phajay (Select Bank)");
    }
    if (bcelMode && view_.page() == Page::SelectBank) {
      view_.show(Page::Select);
    }
    return;
  }
  if (topic == tidTopic("/ota") || topic == settings_.terminalId + "/ota") {
    handleOtaRequest(message);
    return;
  }
}

void WasherController::reconnectMqtt() {
  // Progressive MQTT retry backoff: 3s -> 6s -> 10s (capped at 10s)
  if (mqttRetryBackoffMs_ == 0) {
    mqttRetryBackoffMs_ = 3000U;
  } else if (mqttRetryBackoffMs_ < 6000U) {
    mqttRetryBackoffMs_ = 6000U;
  } else {
    mqttRetryBackoffMs_ = 10000U;
  }
  nextMqttAttemptAt_ = millis() + mqttRetryBackoffMs_;

  const String clientId = "WASHER_" + settings_.terminalId + "_" + String(static_cast<uint32_t>(ESP.getEfuseMac()), HEX);
  mqtt_.setServer(settings_.mqttHost.c_str(), settings_.mqttPort);
  Serial.printf("[MQTT] connecting to %s:%u (user=%s)\n", settings_.mqttHost.c_str(), settings_.mqttPort, settings_.mqttUser.c_str());
  const String willMsg = settings_.terminalId + "/disconnected";
  bool connected = settings_.mqttUser.isEmpty()
      ? mqtt_.connect(clientId.c_str(), nullptr, nullptr, "tid/status", 0, false, willMsg.c_str())
      : mqtt_.connect(clientId.c_str(), settings_.mqttUser.c_str(), settings_.mqttPassword.c_str(), "tid/status", 0, false, willMsg.c_str());
  if (!connected) return;
  mqttRetryBackoffMs_ = 0;
  subscribeTopics();
  const int32_t rssi = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : -100;
  publish("tid/status", settings_.terminalId + "/check/" + String(rssi) + "/" + kFirmwareVersion + "/" + settings_.modeString());
  publishConfiguration();

  if (pendingWorkingDoneOption_) {
    publish("tid/status", settings_.terminalId + "/working_done/option" + String(pendingWorkingDoneOption_));
    publish(countdownTopic(pendingWorkingDoneOption_), "{\"current_page\":6,\"countdown\":0}", true);
    pendingWorkingDoneOption_ = 0;
  }
  for (uint8_t cab = 0; cab < 2; ++cab) {
    if (pendingDryerDoneMask_ & (1U << cab)) {
      publish("tid/status", settings_.terminalId + "/working_done/option" + String(cab + 1));
      publish(countdownTopic(cab + 1), "{\"current_page\":6,\"countdown\":0}", true);
      pendingDryerDoneMask_ &= ~(1U << cab);
    }
  }

  if (settings_.deviceMode == MODE_DRYER) {
    for (uint8_t cab = 0; cab < 2; ++cab) {
      if (dryerRemSec_[cab] > 0) {
        publish("tid/status", settings_.terminalId + "/started/option" + String(cab + 1));
        publishDryerCountdown(cab);
      } else {
        publish(countdownTopic(cab + 1), "{\"current_page\":0,\"countdown\":0}", true);
      }
    }
  } else if (settings_.deviceMode == MODE_SINGLE_DRYER) {
    if (dryerRemSec_[0] > 0) {
      publish("tid/status", settings_.terminalId + "/started/option1");
      publishDryerCountdown(0);
    } else {
      publish(countdownTopic(1), "{\"current_page\":0,\"countdown\":0}", true);
    }
    publish(countdownTopic(2), "{\"current_page\":0,\"countdown\":0}", true);
  } else if (activeOption_) {
    publish("tid/status", settings_.terminalId + "/started/option" + String(activeOption_));
    publishCountdown();
  } else {
    for (uint8_t option = 1; option <= 4; ++option) {
      publish(countdownTopic(option), "{\"current_page\":0,\"countdown\":0}", true);
    }
  }
}

void WasherController::subscribeTopics() {
  mqtt_.subscribe(tidTopic("/#").c_str());
  mqtt_.subscribe((settings_.terminalId + "/gateway").c_str());
  mqtt_.subscribe((settings_.terminalId + "/mode").c_str());
  mqtt_.subscribe((settings_.terminalId + "/promo").c_str());
  mqtt_.subscribe((settings_.terminalId + "/dryer_no").c_str());
  mqtt_.subscribe((settings_.terminalId + "/start_test").c_str());
  mqtt_.subscribe((settings_.terminalId + "/ota").c_str());
  mqtt_.subscribe((settings_.terminalId + "/pulse/statas").c_str());
  mqtt_.subscribe((settings_.terminalId + "/pulse/status").c_str());
  mqtt_.subscribe(("v1/terminal/" + settings_.terminalId + "/res").c_str());
}

void WasherController::publish(const String& topic, const String& message, bool retained) {
  if (!mqtt_.connected()) return;
  mqtt_.publish(topic.c_str(), message.c_str(), retained);
  Serial.printf("[MQTT] publish %s -> %s\n", topic.c_str(), message.c_str());
}

void WasherController::publishConfiguration() {
  if (settings_.deviceMode == MODE_SINGLE_DRYER) {
    publish(settings_.terminalId + "/pulse/value1", String(settings_.singleDryerPulseCount[0]), true);
    publish(settings_.terminalId + "/pulse/value2", String(settings_.singleDryerPulseCount[1]), true);
    publish(settings_.terminalId + "/pulse/value3", "0", true);
    publish(settings_.terminalId + "/pulse/value4", "0", true);
  } else {
    const uint8_t* pArr = (settings_.deviceMode == MODE_DRYER) ? settings_.dryerPulseCount : settings_.pulseCount;
    for (uint8_t i = 0; i < 4; ++i) {
      publish(settings_.terminalId + "/pulse/value" + String(i + 1), String(pArr[i]), true);
    }
  }
  const uint32_t lpp = settings_.lakPerPulse >= 50 ? settings_.lakPerPulse : 5000;
  uint32_t vStep = settings_.vendingStep > 0 ? settings_.vendingStep : lpp;
  if (vStep < lpp) vStep = lpp;
  uint32_t vMin = settings_.vendingMin > 0 ? settings_.vendingMin : vStep;
  if (vMin < vStep) vMin = vStep;
  uint32_t vMax = settings_.vendingMax > 0 ? settings_.vendingMax : 100000;
  if (vMax < vMin) vMax = vMin;
  uint32_t vInit = settings_.vendingInitial > 0 ? settings_.vendingInitial : vStep;
  if (vInit < vMin) vInit = vMin;
  if (vInit > vMax) vInit = vMax;
  String vendJson = "{\"lak_per_pulse\":" + String(lpp) +
                    ",\"vending_step\":" + String(vStep) +
                    ",\"vending_min\":" + String(vMin) +
                    ",\"vending_max\":" + String(vMax) +
                    ",\"vending_initial\":" + String(vInit) + "}";
  publish(settings_.terminalId + "/pulse/vending_config", vendJson, true);
}

void WasherController::handlePromoMessage(const String& message) {
  JsonDocument doc;
  if (deserializeJson(doc, message) != DeserializationError::Ok) {
    Serial.println("[PROMO] Failed to parse promo JSON payload");
    return;
  }
  PromoState parsed{};
  bool slotInPromo[4] = {false, false, false, false};
  parsePromoJsonObject(doc.as<JsonObject>(), parsed, slotInPromo);
  applyParsedPromo(parsed, slotInPromo);
}

void WasherController::applyParsedPromo(const PromoState& next, const bool slotInPromo[4]) {
  // Never modify adminDisabled_/isOffline_ or leave Page::Pause on promo updates,
  // and never write NVS Flash (RAM-only PromoState).
  if (!next.active) {
    clearPromoAndRestorePrices();
    Serial.println("[PROMO] Cleared active promotion");
    return;
  }

  if (next.endTs > 0) {
    const time_t nowEpoch = time(nullptr);
    if (nowEpoch >= 1700000000 && nowEpoch >= static_cast<time_t>(next.endTs)) {
      Serial.printf("[PROMO] Ignoring already-expired promo id=%lu (now=%ld >= end=%lu)\n",
                    static_cast<unsigned long>(next.promoId),
                    static_cast<long>(nowEpoch),
                    static_cast<unsigned long>(next.endTs));
      clearPromoAndRestorePrices();
      return;
    }
  }

  uint32_t prevBase[4] = {0, 0, 0, 0};
  if (promoState_.active) {
    for (uint8_t i = 0; i < 4; ++i) prevBase[i] = promoState_.basePrice[i];
  }

  promoState_ = next;
  view_.setPromo(promoState_);

  for (uint8_t i = 0; i < 4; ++i) {
    if (optionOffline_[i]) continue;
    if (slotInPromo[i] && promoState_.promoPrice[i] > 0) {
      prices_[i] = promoState_.promoPrice[i];
      view_.setPrice(i + 1, prices_[i]);
    } else if (!slotInPromo[i] && prevBase[i] > 0) {
      prices_[i] = prevBase[i];
      view_.setPrice(i + 1, prices_[i]);
    }
  }

  Serial.printf("[PROMO] Applied id=%lu banner=%u theme=%u dtype=%u dval=%.2f min=%ld end=%lu badge='%s'\n",
                static_cast<unsigned long>(promoState_.promoId),
                promoState_.showBanner ? 1U : 0U,
                static_cast<unsigned>(promoState_.themeId),
                static_cast<unsigned>(promoState_.dtype),
                promoState_.dval,
                static_cast<long>(promoState_.minPrice),
                static_cast<unsigned long>(promoState_.endTs),
                promoState_.badge);
}

void WasherController::clearPromoAndRestorePrices() {
  uint32_t restored[4] = {0, 0, 0, 0};
  if (promoState_.active) {
    for (uint8_t i = 0; i < 4; ++i) {
      restored[i] = promoState_.basePrice[i];
    }
  }
  promoState_.clear();
  view_.setPromo(promoState_);
  for (uint8_t i = 0; i < 4; ++i) {
    if (restored[i] > 0 && !optionOffline_[i]) {
      prices_[i] = restored[i];
      view_.setPrice(i + 1, prices_[i]);
    }
  }
}

void WasherController::checkPromoExpiry() {
  if (!promoState_.active || promoState_.endTs == 0) return;
  const time_t nowEpoch = time(nullptr);
  if (nowEpoch >= 1700000000 && nowEpoch >= static_cast<time_t>(promoState_.endTs)) {
    Serial.printf("[PROMO] Offline NTP expiry reached (now=%ld >= end_ts=%lu) -> restoring base prices\n",
                  static_cast<long>(nowEpoch),
                  static_cast<unsigned long>(promoState_.endTs));
    clearPromoAndRestorePrices();
  }
}

void WasherController::restoreModeFallbackPrices() {
  if (settings_.deviceMode == MODE_SINGLE_DRYER) {
    optionOffline_[0] = false;
    optionOffline_[1] = false;
    optionOffline_[2] = true;
    optionOffline_[3] = true;
    if (prices_[0] == 0) prices_[0] = 30000;
    if (prices_[1] == 0) prices_[1] = 5000;
    prices_[2] = 0;
    prices_[3] = 0;
  } else if (settings_.deviceMode == MODE_DRYER) {
    optionOffline_[0] = optionOffline_[1] = optionOffline_[2] = optionOffline_[3] = false;
    const uint32_t defs[4] = {30000, 30000, 5000, 5000};
    for (uint8_t i = 0; i < 4; ++i) {
      if (prices_[i] == 0) prices_[i] = defs[i];
    }
  } else {
    optionOffline_[0] = optionOffline_[1] = optionOffline_[2] = optionOffline_[3] = false;
    const uint32_t defs[4] = {10000, 20000, 30000, 5000};
    for (uint8_t i = 0; i < 4; ++i) {
      if (prices_[i] == 0) prices_[i] = defs[i];
    }
  }
  for (uint8_t i = 0; i < 4; ++i) {
    view_.setPrice(i + 1, prices_[i]);
  }
}

void WasherController::startWash(uint8_t option, uint8_t multiplier, uint32_t customAmount) {
  if (option < 1 || option > 4) return;
  const uint32_t nowMs = millis();
  if (nonWashPaymentUntil_ || nonWashPaymentSuccessUntil_ || paymentUntil_ || paymentSuccessUntil_ ||
      (lastStartWashAt_ && (nowMs - lastStartWashAt_ < 3000U))) {
    Serial.println("[FLOW] Ignoring duplicate startWash trigger while payment transition is active");
    return;
  }
  lastStartWashAt_ = nowMs;
  pageTimeoutAt_ = 0;
  qrCountdownStarted_ = false;
  selectedOption_ = option;

  // 1. DUAL DRYER MODE (MODE_DRYER: Upper #1 IO45 / Lower #2 IO46)
  if (settings_.deviceMode == MODE_DRYER) {
    const uint8_t cab = (option == 2 || option == 4) ? 1 : 0; // 0 = Upper #1 (IO45), 1 = Lower #2 (IO46)
    const uint8_t targetPin = (cab == 1) ? config::RelayPin2 : config::RelayPin;
    uint8_t mult = (option >= 3) ? (multiplier >= 1 ? multiplier : 1) : 1;
    if (mult < 1) mult = 1;
    if (mult > 10) mult = 10;

    const uint8_t basePulses = settings_.dryerPulseCount[option - 1] > 0
                                   ? settings_.dryerPulseCount[option - 1]
                                   : ((option <= 2) ? 6 : 1);
    const uint8_t pulseCount = static_cast<uint8_t>(min<uint32_t>(50U, static_cast<uint32_t>(basePulses) * mult));
    const uint16_t baseMins = settings_.dryerDurationMinutes[option - 1] > 0
                                  ? settings_.dryerDurationMinutes[option - 1]
                                  : ((option <= 2) ? 28 : 5);
    const uint32_t addSeconds = static_cast<uint32_t>(baseMins) * 60U * mult;

    if (option <= 2) {
      dryerRemSec_[cab] = addSeconds;
    } else {
      dryerRemSec_[cab] += addSeconds;
    }

    nextDryerTickAt_ = millis() + 1000U;
    view_.setDryerRemaining(cab, dryerRemSec_[cab]);
    beginRelayPulses(pulseCount, targetPin);
    beep(2);
    view_.show(Page::Payment);
    const uint32_t pulsePeriodMs = static_cast<uint32_t>(settings_.pulseOnMs ? settings_.pulseOnMs : 80U) +
                                   static_cast<uint32_t>(settings_.pulseOffMs ? settings_.pulseOffMs : 120U);
    const uint32_t transferDurationMs = static_cast<uint32_t>(pulseCount) * pulsePeriodMs + 800U;
    nonWashPaymentUntil_ = millis() + max(transferDurationMs, config::CreditTransferMs);
    nonWashPaymentSuccessUntil_ = 0;
    successUntil_ = 0;
    returnToSelectAfterSuccess_ = true;

    publish("tid/status", settings_.terminalId + "/started/option" + String(option));
    publishDryerCountdown(cab);
    saveRuntime();
    Serial.printf("[DRYER] Started option %u (cab #%u on IO%u, mult=x%u, pulses=%u, rem=%lu s)\n",
                  option, cab + 1, targetPin, mult, pulseCount, static_cast<unsigned long>(dryerRemSec_[cab]));
    return;
  }

  // 2. SINGLE DRYER MODE (MODE_SINGLE_DRYER: Cabinet #1 IO45 ONLY — Slot 1 Start, Slot 2 Extend)
  if (settings_.deviceMode == MODE_SINGLE_DRYER) {
    if (option > 2) {
      lastStartWashAt_ = 0;
      Serial.printf("[SINGLE DRYER] Ignoring invalid option %u\n", option);
      return;
    }
    // Note: 4-minute cool-down lock is enforced pre-payment in onOptionSelectedWithAmount()
    // and singleDryerActionEvent(). Never drop an already-paid credit here.

    uint8_t mult = (option == 2) ? (multiplier >= 1 ? multiplier : 1) : 1;
    if (mult < 1) mult = 1;
    if (mult > 10) mult = 10;

    const uint8_t basePulses = settings_.singleDryerPulseCount[option - 1] > 0
                                   ? settings_.singleDryerPulseCount[option - 1]
                                   : ((option == 1) ? 6 : 1);
    const uint8_t pulseCount = static_cast<uint8_t>(min<uint32_t>(50U, static_cast<uint32_t>(basePulses) * mult));
    const uint16_t baseMins = settings_.singleDryerDurationMinutes[option - 1] > 0
                                  ? settings_.singleDryerDurationMinutes[option - 1]
                                  : ((option == 1) ? 28 : 5);
    const uint32_t addSeconds = static_cast<uint32_t>(baseMins) * 60U * mult;

    if (option == 1) {
      dryerRemSec_[0] = addSeconds;
    } else {
      dryerRemSec_[0] += addSeconds;
    }
    dryerRemSec_[1] = 0;

    nextDryerTickAt_ = millis() + 1000U;
    view_.setDryerRemaining(0, dryerRemSec_[0]);
    // ALWAYS drive config::RelayPin (IO45) — NEVER IO46!
    beginRelayPulses(pulseCount, config::RelayPin);
    beep(2);
    view_.show(Page::Payment);
    const uint32_t pulsePeriodMs = static_cast<uint32_t>(settings_.pulseOnMs ? settings_.pulseOnMs : 80U) +
                                   static_cast<uint32_t>(settings_.pulseOffMs ? settings_.pulseOffMs : 120U);
    const uint32_t transferDurationMs = static_cast<uint32_t>(pulseCount) * pulsePeriodMs + 800U;
    nonWashPaymentUntil_ = millis() + max(transferDurationMs, config::CreditTransferMs);
    nonWashPaymentSuccessUntil_ = 0;
    successUntil_ = 0;
    returnToSelectAfterSuccess_ = true;

    publish("tid/status", settings_.terminalId + "/started/option" + String(option));
    publishDryerCountdown(0);
    saveRuntime();
    Serial.printf("[SINGLE DRYER] Started option %u (cab #1 on IO%u, mult=x%u, pulses=%u, rem=%lu s)\n",
                  option, config::RelayPin, mult, pulseCount, static_cast<unsigned long>(dryerRemSec_[0]));
    return;
  }

  // 3. VENDING MODE (MODE_VENDING: Custom Amount +/- Pulse Mode on IO45)
  if (settings_.deviceMode == MODE_VENDING) {
    const uint32_t amt = (customAmount > 0) ? customAmount : ((selectedAmount_ > 0) ? selectedAmount_ : 10000);
    const uint32_t lpp = (settings_.lakPerPulse >= 50) ? settings_.lakPerPulse : 5000;
    const uint16_t pulseCount = static_cast<uint16_t>(min<uint32_t>(2000U, max<uint32_t>(1U, amt / lpp)));

    beginRelayPulses(pulseCount, config::RelayPin);
    beep(2);
    view_.show(Page::Payment);
    const uint32_t pulsePeriodMs = static_cast<uint32_t>(settings_.pulseOnMs ? settings_.pulseOnMs : 80U) +
                                   static_cast<uint32_t>(settings_.pulseOffMs ? settings_.pulseOffMs : 120U);
    const uint32_t transferDurationMs = static_cast<uint32_t>(pulseCount) * pulsePeriodMs + 800U;
    nonWashPaymentUntil_ = millis() + max(transferDurationMs, config::CreditTransferMs);
    nonWashPaymentSuccessUntil_ = 0;
    successUntil_ = 0;
    returnToSelectAfterSuccess_ = false;
    lastFinishedOption_ = 1;

    publish("tid/status", settings_.terminalId + "/started/option1");
    publish("tid/status", settings_.terminalId + "/working_done/option1");
    Serial.printf("[VENDING] Dispensing %u pulses on IO%u for amount=%lu LAK\n",
                  pulseCount, config::RelayPin, static_cast<unsigned long>(amt));
    return;
  }

  // 4. WASHER MODE (MODE_WASHER: 3-Option Washer on IO45)
  if (option > 3) return;
  if (activeOption_) {
    publish("tid/status", settings_.terminalId + "/started/option" + String(activeOption_));
    publishCountdown();
    return;
  }
  activeOption_ = option;
  view_.setSuccessText("ຊັກສຳເລັດແລ້ວ");
  const uint8_t pulseCount = settings_.pulseCount[option - 1];
  remainingSeconds_ = static_cast<uint32_t>(settings_.durationMinutes[option - 1]) * 60U;
  beginRelayPulses(pulseCount, config::RelayPin);
  beep(2);
  view_.show(Page::Payment);
  Serial.printf("[FLOW] payment page requested (pulses=%u)\n", pulseCount);
  const uint32_t pulsePeriodMs = static_cast<uint32_t>(settings_.pulseOnMs ? settings_.pulseOnMs : 80U) +
                                 static_cast<uint32_t>(settings_.pulseOffMs ? settings_.pulseOffMs : 120U);
  const uint32_t transferDurationMs = static_cast<uint32_t>(pulseCount) * pulsePeriodMs + 800U;
  paymentUntil_ = millis() + max(transferDurationMs, config::CreditTransferMs);
  paymentSuccessUntil_ = 0;
  runningPreviewUntil_ = 0;
  publish("tid/status", settings_.terminalId + "/started/option" + String(option));
  publishCountdown();
  saveRuntime();
  Serial.println("[FLOW] startWash complete");
}

void WasherController::resumeWash(uint8_t option, uint32_t seconds) {
  activeOption_ = option;
  remainingSeconds_ = seconds;
  paymentUntil_ = 0;
  paymentSuccessUntil_ = 0;
  runningPreviewUntil_ = millis() + 5000U;
  successUntil_ = 0;
  view_.show(Page::Running);
  view_.setCountdown(seconds, option);
  nextCountdownAt_ = millis() + 1000;
  beep(2);
  saveRuntime();
}

void WasherController::finishWash() {
  const uint8_t finishedOption = activeOption_;
  runningPreviewUntil_ = 0;
  view_.setSuccessText("ຊັກສຳເລັດແລ້ວ");
  view_.show(Page::Success);
  pendingWorkingDoneOption_ = finishedOption;
  lastFinishedOption_ = finishedOption;
  publishCountdown();
  if (mqtt_.connected()) {
    publish("tid/status", settings_.terminalId + "/working_done/option" + String(finishedOption));
    publish(countdownTopic(finishedOption), "{\"current_page\":6,\"countdown\":0}", true);
    pendingWorkingDoneOption_ = 0;
  }
  activeOption_ = 0;
  clearRuntime();
  beep(3);
  mqttDisconnectedAt_ = millis();
  successUntil_ = millis() + config::SuccessDelayMs;
}

void WasherController::stopDryerCabinet(uint8_t cabIdx, bool notifyServer) {
  if (cabIdx > 1) return;
  dryerRemSec_[cabIdx] = 0;
  s_rtcWashState.dryerRemSec[cabIdx] = 0;
  view_.setDryerRemaining(cabIdx, 0);
  digitalWrite(cabIdx == 1 ? config::RelayPin2 : config::RelayPin, LOW);
  saveRuntime();
  publish(countdownTopic(cabIdx + 1), "{\"current_page\":0,\"countdown\":0}", true);
  if (notifyServer) {
    publish("tid/status", settings_.terminalId + "/working_done/option" + String(cabIdx + 1));
  }
  beep(1);
}

void WasherController::stopWash(bool notifyServer) {
  activeOption_ = 0;
  remainingSeconds_ = 0;
  dryerRemSec_[0] = 0;
  dryerRemSec_[1] = 0;
  view_.setDryerRemaining(0, 0);
  view_.setDryerRemaining(1, 0);
  paymentUntil_ = 0;
  paymentSuccessUntil_ = 0;
  nonWashPaymentUntil_ = 0;
  nonWashPaymentSuccessUntil_ = 0;
  runningPreviewUntil_ = 0;
  successUntil_ = 0;
  lastFinishedOption_ = 0;
  digitalWrite(config::RelayPin, LOW);
  digitalWrite(config::RelayPin2, LOW);
  if (relayQueue) xQueueReset(relayQueue);
  clearRuntime();
  for (uint8_t option = 1; option <= 4; ++option) {
    publish(countdownTopic(option), "{\"current_page\":0,\"countdown\":0}", true);
  }
  if (notifyServer) publish("tid/status", settings_.terminalId + "/stopped");
  beep(1);
  view_.showResetPopup();
  successUntil_ = millis() + 2000;
}

void WasherController::publishCountdown() {
  if (!activeOption_) return;
  char json[64];
  snprintf(json, sizeof(json), "{\"current_page\":%u,\"countdown\":%lu}",
           remainingSeconds_ ? 5 : 6, static_cast<unsigned long>(remainingSeconds_));
  publish(countdownTopic(activeOption_), json, true);
}

void WasherController::publishDryerCountdown(uint8_t cabIdx) {
  if (cabIdx > 1) return;
  char json[64];
  snprintf(json, sizeof(json), "{\"current_page\":%u,\"countdown\":%lu}",
           dryerRemSec_[cabIdx] ? 5 : 6, static_cast<unsigned long>(dryerRemSec_[cabIdx]));
  publish(countdownTopic(cabIdx + 1), json, true);
}

void WasherController::beginRelayPulses(uint16_t count, uint8_t pin) {
  if (!count || !relayQueue) return;
  const uint16_t onMs = (settings_.pulseOnMs >= 10 && settings_.pulseOnMs <= 2000) ? settings_.pulseOnMs : 80;
  const uint16_t offMs = (settings_.pulseOffMs >= 10 && settings_.pulseOffMs <= 2000) ? settings_.pulseOffMs : 120;
  RelayJob job{pin, count, onMs, offMs};
  xQueueSend(relayQueue, &job, 0);
}

void WasherController::connectWifiProfile(uint8_t profile) {
  if (!settings_.wifiEnabled1 && !settings_.wifiEnabled2) {
    WiFi.disconnect(true, true);
    view_.setWifiStatus("WiFi: ປິດການໃຊ້ງານ (Disabled)");
    return;
  }

  if (profile == 0 && !settings_.wifiEnabled1 && settings_.wifiEnabled2) profile = 1;
  else if (profile == 1 && !settings_.wifiEnabled2 && settings_.wifiEnabled1) profile = 0;

  const uint32_t now = millis();
  wifiProfile_ = profile > 1 ? 0 : profile;
  wifiStage_ = 0;
  wifiWasConnected_ = false;
  wifiAttemptStartedAt_ = now;
  wifiStageStartedAt_ = now;
  lastWifiServiceAt_ = now;
  profileActiveSince_ = now;
  mqttDisconnectedAt_ = now;

  const String& rawSsid = wifiProfile_ ? settings_.wifiSsid2 : settings_.wifiSsid;
  const String& rawPass = wifiProfile_ ? settings_.wifiPassword2 : settings_.wifiPassword;
  String dispSsid = rawSsid;
  dispSsid.trim();
  view_.setWifiStatus(String("ກຳລັງເຊື່ອມຕໍ່ WiFi ") + String(wifiProfile_ + 1) +
                      " (" + (dispSsid.isEmpty() ? String("Auto") : dispSsid) + ") [1/4]...");

  const uint8_t stageStep = s_lastWorkingStage[wifiProfile_] + wifiStage_;
  startWifiCompatStage(stageStep, rawSsid, rawPass);
}

void WasherController::serviceWifi() {
  const uint32_t now = millis();
  const uint32_t dt = (lastWifiServiceAt_ != 0 && now >= lastWifiServiceAt_) ? (now - lastWifiServiceAt_) : 0U;
  lastWifiServiceAt_ = now;

  if (isScanningWifi_) {
    if (view_.page() != Page::WifiScan && view_.page() != Page::Settings) {
      isScanningWifi_ = false;
      connectWifiProfile(wifiProfile_);
    }
    return;
  }
  if (!settings_.wifiEnabled1 && !settings_.wifiEnabled2) return;

  if ((wifiProfile_ == 0 && !settings_.wifiEnabled1) ||
      (wifiProfile_ == 1 && !settings_.wifiEnabled2)) {
    connectWifiProfile(wifiProfile_ ? 0 : 1);
    return;
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiWasConnected_) {
      wifiWasConnected_ = true;
      wifiFailedAttempts_ = 0;
      profileActiveSince_ = now;
      WiFi.setSleep(false);
      esp_wifi_set_ps(WIFI_PS_NONE);
      s_lastWorkingStage[wifiProfile_] = (s_lastWorkingStage[wifiProfile_] + wifiStage_) % 4;
      const String connectedSsid = WiFi.SSID();
      const String connectedPassword = WiFi.psk();
      String& savedSsid = wifiProfile_ ? settings_.wifiSsid2 : settings_.wifiSsid;
      String& savedPassword = wifiProfile_ ? settings_.wifiPassword2 : settings_.wifiPassword;
      if (savedSsid.isEmpty()) {
        savedSsid = connectedSsid;
        savedPassword = connectedPassword;
        view_.setWifiProfiles(settings_.wifiSsid, settings_.wifiPassword,
                              settings_.wifiSsid2, settings_.wifiPassword2);
      }
      view_.setWifiStatus(String("ເຊື່ອມຕໍ່: WiFi ") + String(wifiProfile_ + 1) + " (" + connectedSsid + ")\nIP: " + WiFi.localIP().toString());
      Serial.printf("[WiFi] connected with profile %u (mode=%u): %s\n",
                    wifiProfile_ + 1, s_lastWorkingStage[wifiProfile_], connectedSsid.c_str());
      mqttRetryBackoffMs_ = 0;
      nextMqttAttemptAt_ = now + 200;
    }

    // Internet Loss Failover: If WiFi is connected but MQTT fails to connect for >60 seconds while idle, switch profile
    if (!mqtt_.connected() && mqttDisconnectedAt_ && (now - mqttDisconnectedAt_ >= 60000UL) &&
        !isAnyMachineActive() && !view_.isKeyboardVisible()) {
      uint8_t nextProfile = wifiProfile_ ? 0 : 1;
      bool nextEnabled = nextProfile ? settings_.wifiEnabled2 : settings_.wifiEnabled1;
      const String& nextSsid = nextProfile ? settings_.wifiSsid2 : settings_.wifiSsid;
      if (nextEnabled && (!nextSsid.isEmpty() || nextProfile == 0)) {
        Serial.printf("[WiFi] MQTT disconnected for >60s (Internet Down); failing over to profile %u\n", nextProfile + 1);
        mqttDisconnectedAt_ = 0;
        connectWifiProfile(nextProfile);
        return;
      }
    }
    return;
  }

  // Pause stage rotation & reconnect storms while the user is typing on the on-screen keyboard
  if (view_.isKeyboardVisible()) {
    wifiStageStartedAt_ += dt;
    wifiAttemptStartedAt_ += dt;
    return;
  }

  if (wifiWasConnected_) {
    wifiWasConnected_ = false;
    connectWifiProfile(wifiProfile_);
    return;
  }

  const String& curRawSsid = wifiProfile_ ? settings_.wifiSsid2 : settings_.wifiSsid;
  String curTrimSsid = curRawSsid;
  curTrimSsid.trim();
  if (curTrimSsid.isEmpty()) {
    uint8_t otherProfile = wifiProfile_ ? 0 : 1;
    bool otherEnabled = otherProfile ? settings_.wifiEnabled2 : settings_.wifiEnabled1;
    String otherSsid = otherProfile ? settings_.wifiSsid2 : settings_.wifiSsid;
    otherSsid.trim();
    if (otherEnabled && !otherSsid.isEmpty()) {
      connectWifiProfile(otherProfile);
    }
    return;
  }

  // Per-stage timeout: 8s normally, extended to 14s once associated so DHCP never gets killed mid-handshake.
  // Fast-fail early at 3.5s ONLY when router explicitly rejected auth/PMF/mode (discCnt >= 2 && reason != 201 NO_AP_FOUND).
  const uint32_t stageElapsed = now - wifiStageStartedAt_;
  const uint32_t stageTimeoutMs = s_wifiAssociated ? 14000U : 8000U;
  const bool fastFailReject = (!s_wifiAssociated &&
                               s_wifiStageDiscCount >= 2 &&
                               s_lastWifiDiscReason != 201 &&
                               stageElapsed >= 3500U);

  if (stageElapsed < stageTimeoutMs && !fastFailReject) {
    return;
  }

  // Advance through the 4 router compatibility stages (0 -> 1 -> 2 -> 3)
  if (wifiStage_ < 3) {
    ++wifiStage_;
    wifiStageStartedAt_ = now;
    const String& rawSsid = wifiProfile_ ? settings_.wifiSsid2 : settings_.wifiSsid;
    const String& rawPass = wifiProfile_ ? settings_.wifiPassword2 : settings_.wifiPassword;
    String dispSsid = rawSsid;
    dispSsid.trim();
    String reasonStr = s_lastWifiDiscReason ? (String(" (Code ") + String(s_lastWifiDiscReason) + ")") : String("");
    view_.setWifiStatus(String("ກຳລັງເຊື່ອມຕໍ່ WiFi ") + String(wifiProfile_ + 1) +
                        " (" + (dispSsid.isEmpty() ? String("Auto") : dispSsid) + ") [" + String(wifiStage_ + 1) + "/4]" + reasonStr + "...");
    startWifiCompatStage(s_lastWorkingStage[wifiProfile_] + wifiStage_, rawSsid, rawPass);
    return;
  }

  // Stage 3 (final stage) completed its full timeout/fast-fail -> profile round finished
  ++wifiFailedAttempts_;
  if (wifiFailedAttempts_ >= 10) {
    Serial.println("[WiFi] ten profile rounds failed; restarting");
    delay(100);
    ESP.restart();
  }

  uint8_t nextProfile = wifiProfile_ ? 0 : 1;
  if (nextProfile == 1 && !settings_.wifiEnabled2) nextProfile = 0;
  if (nextProfile == 0 && !settings_.wifiEnabled1) nextProfile = 1;
  const String& nextSsid = nextProfile ? settings_.wifiSsid2 : settings_.wifiSsid;
  if (nextSsid.isEmpty()) nextProfile = 0;
  connectWifiProfile(nextProfile);
}

void WasherController::beep(uint8_t count) {
  if (count == 0 || settings_.volume == 0) return;
  // Play audio exclusively through the onboard ES8311 I2S Codec + FM8002E PA Speaker
  // so IO46 (RelayPin2) remains 100% dedicated to Lower Dryer #2 without any pin conflict.
  for (uint8_t i = 0; i < count; ++i) {
    if (washerui::App.speakerAvailable()) {
      washerui::App.playSpeakerBeep(2400, 100);
    } else {
      delay(100);
    }
    if (i + 1 < count) delay(100);
  }
}

void WasherController::saveRuntime() {
  s_rtcWashState.magic = kRtcWashMagic;
  s_rtcWashState.activeOption = activeOption_;
  s_rtcWashState.remainingSeconds = remainingSeconds_;
  s_rtcWashState.dryerRemSec[0] = dryerRemSec_[0];
  s_rtcWashState.dryerRemSec[1] = dryerRemSec_[1];
  Preferences preferences;
  preferences.begin("washer-run", false);
  preferences.putUChar("option", activeOption_);
  preferences.putUInt("remaining", remainingSeconds_);
  preferences.putUInt("dryer_rem0", dryerRemSec_[0]);
  preferences.putUInt("dryer_rem1", dryerRemSec_[1]);
  preferences.end();
}

void WasherController::loadRuntime() {
  Preferences preferences;
  preferences.begin("washer-run", true);
  const uint8_t nvsOption = preferences.getUChar("option", 0);
  const uint32_t nvsRemaining = preferences.getUInt("remaining", 0);
  const uint32_t nvsDryer0 = preferences.getUInt("dryer_rem0", 0);
  const uint32_t nvsDryer1 = preferences.getUInt("dryer_rem1", 0);
  preferences.end();

  if (s_rtcWashState.magic == kRtcWashMagic) {
    activeOption_ = s_rtcWashState.activeOption;
    remainingSeconds_ = s_rtcWashState.remainingSeconds;
    dryerRemSec_[0] = s_rtcWashState.dryerRemSec[0];
    dryerRemSec_[1] = s_rtcWashState.dryerRemSec[1];
    Serial.printf("[RESTORE] Loaded 1s-accurate state from RTC_NOINIT: opt=%u, rem=%lu, d1=%lu, d2=%lu\n",
                  activeOption_, static_cast<unsigned long>(remainingSeconds_),
                  static_cast<unsigned long>(dryerRemSec_[0]), static_cast<unsigned long>(dryerRemSec_[1]));
  } else {
    activeOption_ = nvsOption;
    remainingSeconds_ = nvsRemaining;
    dryerRemSec_[0] = nvsDryer0;
    dryerRemSec_[1] = nvsDryer1;
    s_rtcWashState.magic = (activeOption_ || dryerRemSec_[0] || dryerRemSec_[1]) ? kRtcWashMagic : 0;
    s_rtcWashState.activeOption = activeOption_;
    s_rtcWashState.remainingSeconds = remainingSeconds_;
    s_rtcWashState.dryerRemSec[0] = dryerRemSec_[0];
    s_rtcWashState.dryerRemSec[1] = dryerRemSec_[1];
  }
}

void WasherController::clearRuntime() {
  s_rtcWashState.magic = 0;
  s_rtcWashState.activeOption = 0;
  s_rtcWashState.remainingSeconds = 0;
  s_rtcWashState.dryerRemSec[0] = 0;
  s_rtcWashState.dryerRemSec[1] = 0;
  Preferences preferences;
  preferences.begin("washer-run", false);
  preferences.clear();
  preferences.end();
}

String WasherController::tidTopic(const String& suffix) const {
  return "tid/" + settings_.terminalId + suffix;
}

String WasherController::countdownTopic(uint8_t option) const {
  return settings_.terminalId + "/countdown" + String(option);
}

void WasherController::handleOtaRequest(const String& payload) {
  if (isAnyMachineActive() || view_.page() == Page::QrCode || view_.page() == Page::Payment) {
    Serial.println("[OTA] Machine is currently busy. OTA rejected.");
    publish(tidTopic("/ota/status"), "busy: machine in transaction");
    return;
  }
  if (isUpdatingOta_) {
    Serial.println("[OTA] OTA is already in progress.");
    return;
  }

  String downloadUrl = "";
  String trimmed = payload;
  trimmed.trim();

  if (trimmed.startsWith("http://") || trimmed.startsWith("https://")) {
    downloadUrl = trimmed;
  } else if (trimmed.startsWith("{")) {
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, trimmed);
    if (!err && doc["url"].is<const char*>()) {
      downloadUrl = doc["url"].as<String>();
    }
  }

  if (downloadUrl.isEmpty()) {
    Serial.printf("[OTA] Invalid OTA payload: %s\n", payload.c_str());
    publish(tidTopic("/ota/status"), "failed: invalid url or payload");
    return;
  }

  Serial.printf("[OTA] Triggering OTA update from: %s\n", downloadUrl.c_str());
  performOtaUpdate(downloadUrl);
}

void WasherController::performOtaUpdate(const String& url) {
  isUpdatingOta_ = true;
  publish(tidTopic("/ota/status"), "stage:1:ກວດສອບລິ້ງ OTA ແລະ ກຽມລະບົບ");
  mqtt_.loop();
  delay(80);

  view_.showOtaProgress(0, "1/4 ກວດສອບລິ້ງ & ກຽມລະບົບ...");
  washerui::App.update();
  esp_task_wdt_reset();

  Serial.printf("[OTA] Connecting to firmware server: %s\n", url.c_str());
  publish(tidTopic("/ota/status"), "stage:2:ກຳລັງເຊື່ອມຕໍ່ Server ດາວໂຫຼດ");
  mqtt_.loop();
  view_.showOtaProgress(0, "2/4 ກຳລັງເຊື່ອມຕໍ່ Server...");
  washerui::App.update();

  HTTPClient http;
  WiFiClient plainClient;
  WiFiClientSecure secureClient;
  if (url.startsWith("https://")) {
    secureClient.setInsecure();
    secureClient.setTimeout(20);
    http.begin(secureClient, url);
  } else {
    plainClient.setTimeout(20);
    http.begin(plainClient, url);
  }

  http.setTimeout(25000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.addHeader("ngrok-skip-browser-warning", "true");
  const char* headerKeys[] = {"Content-Length"};
  http.collectHeaders(headerKeys, 1);

  int httpCode = http.GET();
  if (httpCode != HTTP_CODE_OK) {
    Serial.printf("[OTA] HTTP GET failed, error %d: %s\n", httpCode, http.errorToString(httpCode).c_str());
    publish(tidTopic("/ota/status"), "failed: [ຂັ້ນຕອນ 2/4] ເຊື່ອມຕໍ່ Server ບໍ່ສຳເລັດ (HTTP " + String(httpCode) + ")");
    view_.showOtaProgress(0, ("ຜິດພາດ (2/4): HTTP " + String(httpCode)).c_str());
    for (int i = 0; i < 30; ++i) {
      esp_task_wdt_reset();
      washerui::App.update();
      delay(100);
    }
    view_.hideOtaProgress();
    http.end();
    isUpdatingOta_ = false;
    return;
  }

  int contentLength = http.getSize();
  Serial.printf("[OTA] Firmware size: %d bytes\n", contentLength);

  if (contentLength <= 0) {
    Serial.println("[OTA] Content-Length is 0 or negative.");
    publish(tidTopic("/ota/status"), "failed: [ຂັ້ນຕອນ 2/4] ໄຟລ໌ວ່າງເປົ່າ (Invalid size)");
    view_.showOtaProgress(0, "ຜິດພາດ (2/4): ໄຟລ໌ບໍ່ຖືກຕ້ອງ!");
    for (int i = 0; i < 30; ++i) {
      esp_task_wdt_reset();
      washerui::App.update();
      delay(100);
    }
    view_.hideOtaProgress();
    http.end();
    isUpdatingOta_ = false;
    return;
  }

  if (contentLength > 6291456) {
    Serial.printf("[OTA] Firmware too large: %d > 6291456 bytes\n", contentLength);
    publish(tidTopic("/ota/status"), "failed: [ຂັ້ນຕອນ 2/4] ໄຟລ໌ໃຫຍ່ເກີນ Partition (6MB)");
    view_.showOtaProgress(0, "ຜິດພາດ (2/4): ໄຟລ໌ໃຫຍ່ເກີນ!");
    for (int i = 0; i < 30; ++i) {
      esp_task_wdt_reset();
      washerui::App.update();
      delay(100);
    }
    view_.hideOtaProgress();
    http.end();
    isUpdatingOta_ = false;
    return;
  }

  // Allocate PSRAM buffer first so network download never stalls on SPI Flash erase!
  uint8_t* psramBuf = static_cast<uint8_t*>(heap_caps_malloc(static_cast<size_t>(contentLength), MALLOC_CAP_SPIRAM));
  const bool usePsramBuffer = (psramBuf != nullptr);
  if (!usePsramBuffer) {
    Serial.println("[OTA] PSRAM buffer unavailable, falling back to direct streaming Update.begin");
    if (!Update.begin(contentLength)) {
      Serial.printf("[OTA] Update.begin failed! Error code: %u\n", Update.getError());
      publish(tidTopic("/ota/status"), "failed: [ຂັ້ນຕອນ 2/4] Update.begin error " + String(Update.getError()));
      view_.showOtaProgress(0, "ຜິດພາດ (2/4): ກຽມ Flash ບໍ່ສຳເລັດ");
      for (int i = 0; i < 30; ++i) {
        esp_task_wdt_reset();
        washerui::App.update();
        delay(100);
      }
      view_.hideOtaProgress();
      http.end();
      isUpdatingOta_ = false;
      return;
    }
  }

  publish(tidTopic("/ota/status"), "downloading");
  mqtt_.loop();

  WiFiClient* stream = http.getStreamPtr();
  static uint8_t buff[4096];
  int downloaded = 0;
  int lastReportedStep = -1;
  uint32_t lastUiUpdateAt = 0;
  uint32_t lastDataAt = millis();
  const int totalKb = contentLength / 1024;

  view_.showOtaProgress(0, ("3/4 ກຳລັງດາວໂຫຼດ 0% (0/" + String(totalKb) + " KB)").c_str());
  washerui::App.update();

  while ((http.connected() || stream->available() > 0) && (downloaded < contentLength)) {
    esp_task_wdt_reset();
    size_t availableBytes = stream->available();
    if (availableBytes > 0) {
      int rem = contentLength - downloaded;
      int bytesToRead = static_cast<int>(min(availableBytes, sizeof(buff)));
      if (bytesToRead > rem) bytesToRead = rem;
      int bytesRead = stream->readBytes(buff, bytesToRead);
      if (bytesRead > 0) {
        lastDataAt = millis();
        if (usePsramBuffer) {
          memcpy(psramBuf + downloaded, buff, static_cast<size_t>(bytesRead));
        } else {
          Update.write(buff, bytesRead);
        }
        downloaded += bytesRead;
        int percent = static_cast<int>((static_cast<int64_t>(downloaded) * 100) / contentLength);
        const int step5 = (percent / 5) * 5;
        if (millis() - lastUiUpdateAt > 180 || percent == 100) {
          lastUiUpdateAt = millis();
          char msgBuf[96];
          snprintf(msgBuf, sizeof(msgBuf), "3/4 ດາວໂຫຼດ %d%% (%d/%d KB)", percent, downloaded / 1024, totalKb);
          view_.showOtaProgress(percent, msgBuf);
          washerui::App.update();
        }
        if ((step5 > lastReportedStep && step5 >= 5) || percent == 100) {
          lastReportedStep = step5;
          String detailStr = String(downloaded / 1024) + "/" + String(totalKb) + " KB";
          if (mqtt_.connected()) {
            publish(tidTopic("/ota/status"), "progress:" + String(percent) + ":" + detailStr);
            mqtt_.loop();
          }
          Serial.printf("[OTA] %d%% (%d / %d bytes)\n", percent, downloaded, contentLength);
        }
      }
    } else {
      if (millis() - lastDataAt > 18000) {
        Serial.println("[OTA] Stream timeout: no data for 18s");
        break;
      }
      delay(2);
    }
  }

  http.end();

  if (downloaded != contentLength) {
    int stalledPct = static_cast<int>((static_cast<int64_t>(downloaded) * 100) / contentLength);
    Serial.printf("[OTA] Download incomplete at %d%% (%d/%d)\n", stalledPct, downloaded, contentLength);
    if (psramBuf) heap_caps_free(psramBuf);
    else Update.abort();
    publish(tidTopic("/ota/status"),
            "failed: [ຂັ້ນຕອນ 3/4] ດາວໂຫຼດຂາດຊ່ວງຢູ່ທີ່ " + String(stalledPct) + "% (" + String(downloaded / 1024) + "/" + String(totalKb) + " KB)");
    view_.showOtaProgress(stalledPct, ("ຜິດພາດ (3/4): ຄ້າງຢູ່ " + String(stalledPct) + "%").c_str());
    for (int i = 0; i < 30; ++i) {
      esp_task_wdt_reset();
      washerui::App.update();
      delay(100);
    }
    view_.hideOtaProgress();
    isUpdatingOta_ = false;
    return;
  }

  if (usePsramBuffer) {
    if (contentLength < 1024 || psramBuf[0] != 0xE9) {
      Serial.println("[OTA] Invalid ESP32 firmware magic byte!");
      heap_caps_free(psramBuf);
      publish(tidTopic("/ota/status"), "failed: [ຂັ້ນຕອນ 4/4] ໄຟລ໌ .bin ບໍ່ຖືກຕ້ອງ (Magic != 0xE9)");
      view_.showOtaProgress(0, "ຜິດພາດ (4/4): ໄຟລ໌ບໍ່ຖືກຕ້ອງ!");
      for (int i = 0; i < 30; ++i) {
        esp_task_wdt_reset();
        washerui::App.update();
        delay(100);
      }
      view_.hideOtaProgress();
      isUpdatingOta_ = false;
      return;
    }

    view_.showOtaProgress(100, "4/4 ດາວໂຫຼດ 100%! ກຳລັງຂຽນລົງ Flash...");
    washerui::App.update();
    publish(tidTopic("/ota/status"), "installing");
    mqtt_.loop();

    if (!Update.begin(contentLength)) {
      heap_caps_free(psramBuf);
      publish(tidTopic("/ota/status"), "failed: [ຂັ້ນຕອນ 4/4] ກຽມ Flash ບໍ່ສຳເລັດ");
      view_.showOtaProgress(100, "ຜິດພາດ (4/4): ຂຽນ Flash ບໍ່ໄດ້!");
      for (int i = 0; i < 30; ++i) {
        esp_task_wdt_reset();
        washerui::App.update();
        delay(100);
      }
      view_.hideOtaProgress();
      isUpdatingOta_ = false;
      return;
    }

    const size_t chunkSz = 32768;
    bool writeOk = true;
    for (int offset = 0; offset < contentLength; offset += static_cast<int>(chunkSz)) {
      esp_task_wdt_reset();
      size_t len = static_cast<size_t>(contentLength - offset);
      if (len > chunkSz) len = chunkSz;
      if (Update.write(psramBuf + offset, len) != len) {
        writeOk = false;
        break;
      }
    }
    heap_caps_free(psramBuf);
    psramBuf = nullptr;

    if (!writeOk) {
      Update.abort();
      publish(tidTopic("/ota/status"), "failed: [ຂັ້ນຕອນ 4/4] ຂຽນລົງ Flash ລົ້ມເຫຼວ");
      view_.showOtaProgress(100, "ຜິດພາດ (4/4): ຂຽນ Flash ລົ້ມເຫຼວ!");
      for (int i = 0; i < 30; ++i) {
        esp_task_wdt_reset();
        washerui::App.update();
        delay(100);
      }
      view_.hideOtaProgress();
      isUpdatingOta_ = false;
      return;
    }
  }

  if (Update.end(true) && Update.isFinished()) {
    Serial.println("[OTA] Update completed successfully! Rebooting...");
    view_.showOtaProgress(100, "ອັບເດດສຳເລັດ 100%! ກຳລັງຣີສະຕາດ...");
    washerui::App.update();

    if (!mqtt_.connected()) {
      const String clientId = "WASHER_OTA_" + settings_.terminalId;
      settings_.mqttUser.isEmpty()
          ? mqtt_.connect(clientId.c_str())
          : mqtt_.connect(clientId.c_str(), settings_.mqttUser.c_str(), settings_.mqttPassword.c_str());
    }
    if (mqtt_.connected()) {
      mqtt_.publish(tidTopic("/ota/status").c_str(), "success");
      mqtt_.loop();
      delay(200);
    }

    for (int i = 0; i < 15; ++i) {
      esp_task_wdt_reset();
      washerui::App.update();
      delay(100);
    }
    ESP.restart();
  } else {
    Serial.printf("[OTA] Update.end failed! Error: %u\n", Update.getError());
    Update.abort();
    publish(tidTopic("/ota/status"), "failed: [ຂັ້ນຕອນ 4/4] ກວດສອບໄຟລ໌ຫຼັງຂຽນ Flash ບໍ່ຜ່ານ");
    view_.showOtaProgress(100, "ຜິດພາດ (4/4): Verify ບໍ່ຜ່ານ!");
    for (int i = 0; i < 30; ++i) {
      esp_task_wdt_reset();
      washerui::App.update();
      delay(100);
    }
    view_.hideOtaProgress();
  }

  isUpdatingOta_ = false;
}
