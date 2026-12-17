#include "AppSettings.h"

#include <math.h>
#include <string.h>

void PromoState::clear() {
  active = false;
  showBanner = false;
  promoId = 0;
  endTs = 0;
  themeId = PROMO_THEME_ROYAL;
  dtype = PROMO_NONE;
  dval = 0.0;
  minPrice = 1000;
  memset(badge, 0, sizeof(badge));
  memset(text, 0, sizeof(text));
  for (uint8_t i = 0; i < 4; ++i) {
    basePrice[i] = 0;
    promoPrice[i] = 0;
  }
}

uint32_t PromoState::computeVendingPromoPrice(uint32_t baseAmt) const {
  if (!active || baseAmt == 0 || dtype == PROMO_NONE || dval <= 0.0) {
    return baseAmt;
  }
  const int32_t minP = (minPrice > 0) ? minPrice : 1000;
  if (static_cast<int32_t>(baseAmt) <= minP) {
    return baseAmt;
  }
  int32_t discount = 0;
  if (dtype == PROMO_PERCENT) {
    const double clampedPct = (dval > 100.0) ? 100.0 : ((dval < 0.0) ? 0.0 : dval);
    discount = static_cast<int32_t>(floor((static_cast<double>(baseAmt) * clampedPct) / 100.0 + 0.5));
  } else if (dtype == PROMO_FIXED) {
    const double clampedVal = (dval < 0.0) ? 0.0 : dval;
    discount = static_cast<int32_t>(floor(clampedVal + 0.5));
  } else {
    return baseAmt;
  }
  if (discount <= 0) return baseAmt;
  const int32_t raw = static_cast<int32_t>(baseAmt) - discount;
  const int32_t finalAmt = (raw < minP) ? minP : raw;
  return (finalAmt > 0) ? static_cast<uint32_t>(finalAmt) : 0U;
}

void AppSettings::load() {
  Preferences preferences;
  bool hasOwnSettings = preferences.begin("washer", true);
  bool needsSave = !hasOwnSettings;
  if (hasOwnSettings) {
    terminalId = preferences.getString("terminal", terminalId);
    if (preferences.isKey("mqtt_host")) {
      mqttHost = preferences.getString("mqtt_host", mqttHost);
      if (mqttHost.isEmpty() || mqttHost == "159.89.196.165" || mqttHost == "broker.hivemq.com" || mqttHost == "broker.emqx.io") {
        mqttHost = config::MqttHost;
        mqttUser = config::MqttUser;
        mqttPassword = config::MqttPassword;
        needsSave = true;
      }
    } else needsSave = true;
    if (preferences.isKey("mqtt_port")) {
      mqttPort = preferences.getUShort("mqtt_port", mqttPort);
      if (mqttPort == 0) mqttPort = config::MqttPort;
    } else needsSave = true;
    if (preferences.isKey("mqtt_user") && !needsSave) {
      mqttUser = preferences.getString("mqtt_user", mqttUser);
      if (mqttHost == "broker.emqx.io" && mqttUser == "root") {
        mqttUser = "";
        mqttPassword = "";
        needsSave = true;
      }
    } else needsSave = true;
    if (preferences.isKey("mqtt_pass") && !needsSave) {
      mqttPassword = preferences.getString("mqtt_pass", mqttPassword);
    } else needsSave = true;
    brightness = preferences.getUChar("brightness", brightness);
    volume = preferences.getUChar("volume", volume);
    if (volume > 100) volume = 100;
    screenFlipped = preferences.getBool("scr_flip", screenFlipped);
    if (preferences.isKey("pin")) {
      settingsPin = preferences.getString("pin", settingsPin);
      if (settingsPin.isEmpty() || settingsPin == "1234") {
        settingsPin = "8998";
        needsSave = true;
      }
    } else needsSave = true;
    if (preferences.isKey("wifi_ssid")) {
      wifiSsid = preferences.getString("wifi_ssid", wifiSsid);
      if (wifiSsid.isEmpty()) { wifiSsid = "UNITEL_Kan_plus"; needsSave = true; }
    } else needsSave = true;
    if (preferences.isKey("wifi_pass")) {
      wifiPassword = preferences.getString("wifi_pass", wifiPassword);
      if (wifiPassword.isEmpty() && wifiSsid == "UNITEL_Kan_plus") { wifiPassword = "Kan898998"; needsSave = true; }
    } else needsSave = true;
    if (preferences.isKey("wifi_ssid2")) {
      wifiSsid2 = preferences.getString("wifi_ssid2", wifiSsid2);
      if (wifiSsid2.isEmpty()) { wifiSsid2 = "Elephant Wash & Dry"; needsSave = true; }
    } else needsSave = true;
    if (preferences.isKey("wifi_pass2")) {
      wifiPassword2 = preferences.getString("wifi_pass2", wifiPassword2);
      if (wifiPassword2.isEmpty() && wifiSsid2 == "Elephant Wash & Dry") { wifiPassword2 = "Elephant_wash"; needsSave = true; }
    } else needsSave = true;
    if (preferences.isKey("wifi_en1")) wifiEnabled1 = preferences.getBool("wifi_en1", wifiEnabled1);
    else needsSave = true;
    if (preferences.isKey("wifi_en2")) wifiEnabled2 = preferences.getBool("wifi_en2", wifiEnabled2);
    else needsSave = true;
    for (uint8_t i = 0; i < 4; ++i) {
      const String pulseKey = "pulse" + String(i);
      const String timeKey = "time" + String(i);
      pulseCount[i] = preferences.getUChar(pulseKey.c_str(), pulseCount[i]);
      durationMinutes[i] = preferences.getUShort(timeKey.c_str(), durationMinutes[i]);
      const String dpKey = "dpulse" + String(i);
      const String dtKey = "dtime" + String(i);
      dryerPulseCount[i] = preferences.getUChar(dpKey.c_str(), dryerPulseCount[i]);
      dryerDurationMinutes[i] = preferences.getUShort(dtKey.c_str(), dryerDurationMinutes[i]);
    }
    for (uint8_t i = 0; i < 2; ++i) {
      const String sdpKey = "sd_pulse" + String(i);
      const String sdtKey = "sd_time" + String(i);
      singleDryerPulseCount[i] = preferences.getUChar(sdpKey.c_str(), singleDryerPulseCount[i]);
      singleDryerDurationMinutes[i] = preferences.getUShort(sdtKey.c_str(), singleDryerDurationMinutes[i]);
    }
    deviceMode = preferences.getUChar("dev_mode", deviceMode);
    if (deviceMode > MODE_SINGLE_DRYER) deviceMode = MODE_WASHER;
    dryerNo[0] = preferences.getString("dryer_no1", dryerNo[0]);
    dryerNo[1] = preferences.getString("dryer_no2", dryerNo[1]);
    dryerNo[0].trim();
    dryerNo[1].trim();
    if (dryerNo[0].isEmpty()) dryerNo[0] = "1";
    if (dryerNo[1].isEmpty()) dryerNo[1] = "2";
    vendingStep = preferences.getUInt("v_step", vendingStep);
    vendingMin = preferences.getUInt("v_min", vendingMin);
    vendingMax = preferences.getUInt("v_max", vendingMax);
    vendingInitial = preferences.getUInt("v_init", vendingInitial);
    lakPerPulse = preferences.getUInt("lak_pulse", lakPerPulse);
    if (lakPerPulse == 0) lakPerPulse = 5000;
    pulseOnMs = preferences.getUShort("p_on_ms", pulseOnMs);
    if (pulseOnMs < 10 || pulseOnMs > 2000) pulseOnMs = 80;
    pulseOffMs = preferences.getUShort("p_off_ms", pulseOffMs);
    if (pulseOffMs < 10 || pulseOffMs > 2000) pulseOffMs = 120;
    gatewayBcelMode = preferences.getBool("gw_bcel", gatewayBcelMode);
  }
  preferences.end();

  if (!hasOwnSettings || terminalId == "WASHER001") {
    Preferences legacy;
    if (legacy.begin("storage", true)) {
      const String legacyTerminal = legacy.getString("TERMINAL", "");
      if (!legacyTerminal.isEmpty()) terminalId = legacyTerminal;
      legacy.end();
    }
    needsSave = true;
  }
  if (needsSave) save();
}

void AppSettings::save() const {
  Preferences preferences;
  preferences.begin("washer", false);
  preferences.putString("terminal", terminalId);
  preferences.putString("mqtt_host", mqttHost);
  preferences.putUShort("mqtt_port", mqttPort);
  preferences.putString("mqtt_user", mqttUser);
  preferences.putString("mqtt_pass", mqttPassword);
  preferences.putUChar("brightness", brightness);
  preferences.putUChar("volume", volume);
  preferences.putBool("scr_flip", screenFlipped);
  preferences.putString("pin", settingsPin);
  preferences.putString("wifi_ssid", wifiSsid);
  preferences.putString("wifi_pass", wifiPassword);
  preferences.putString("wifi_ssid2", wifiSsid2);
  preferences.putString("wifi_pass2", wifiPassword2);
  preferences.putBool("wifi_en1", wifiEnabled1);
  preferences.putBool("wifi_en2", wifiEnabled2);
  for (uint8_t i = 0; i < 4; ++i) {
    const String pulseKey = "pulse" + String(i);
    const String timeKey = "time" + String(i);
    preferences.putUChar(pulseKey.c_str(), pulseCount[i]);
    preferences.putUShort(timeKey.c_str(), durationMinutes[i]);
    const String dpKey = "dpulse" + String(i);
    const String dtKey = "dtime" + String(i);
    preferences.putUChar(dpKey.c_str(), dryerPulseCount[i]);
    preferences.putUShort(dtKey.c_str(), dryerDurationMinutes[i]);
  }
  for (uint8_t i = 0; i < 2; ++i) {
    const String sdpKey = "sd_pulse" + String(i);
    const String sdtKey = "sd_time" + String(i);
    preferences.putUChar(sdpKey.c_str(), singleDryerPulseCount[i]);
    preferences.putUShort(sdtKey.c_str(), singleDryerDurationMinutes[i]);
  }
  preferences.putUChar("dev_mode", deviceMode);
  preferences.putString("dryer_no1", dryerNo[0]);
  preferences.putString("dryer_no2", dryerNo[1]);
  preferences.putUInt("v_step", vendingStep);
  preferences.putUInt("v_min", vendingMin);
  preferences.putUInt("v_max", vendingMax);
  preferences.putUInt("v_init", vendingInitial);
  preferences.putUInt("lak_pulse", lakPerPulse);
  preferences.putUShort("p_on_ms", pulseOnMs);
  preferences.putUShort("p_off_ms", pulseOffMs);
  preferences.putBool("gw_bcel", gatewayBcelMode);
  preferences.end();
}

void AppSettings::saveGatewayMode(bool bcelMode) {
  gatewayBcelMode = bcelMode;
  Preferences preferences;
  if (preferences.begin("washer", false)) {
    preferences.putBool("gw_bcel", gatewayBcelMode);
    preferences.end();
  }
}

void AppSettings::saveDeviceMode(uint8_t mode) {
  if (mode > MODE_SINGLE_DRYER) mode = MODE_WASHER;
  deviceMode = mode;
  Preferences preferences;
  if (preferences.begin("washer", false)) {
    preferences.putUChar("dev_mode", deviceMode);
    preferences.end();
  }
}

void AppSettings::saveDryerNumbers(const String& no1, const String& no2) {
  String n1 = no1;
  String n2 = no2;
  n1.trim();
  n2.trim();
  if (n1.isEmpty()) n1 = "1";
  if (n2.isEmpty()) n2 = "2";
  if (n1.length() > 6) n1 = n1.substring(0, 6);
  if (n2.length() > 6) n2 = n2.substring(0, 6);
  if (dryerNo[0] == n1 && dryerNo[1] == n2) return;
  dryerNo[0] = n1;
  dryerNo[1] = n2;
  Preferences preferences;
  if (preferences.begin("washer", false)) {
    preferences.putString("dryer_no1", dryerNo[0]);
    preferences.putString("dryer_no2", dryerNo[1]);
    preferences.end();
  }
}

void AppSettings::saveScreenFlip(bool flipped) {
  screenFlipped = flipped;
  Preferences preferences;
  if (preferences.begin("washer", false)) {
    preferences.putBool("scr_flip", screenFlipped);
    preferences.end();
  }
}

const char* AppSettings::modeString() const {
  if (deviceMode == MODE_DRYER) return "dryer";
  if (deviceMode == MODE_VENDING) return "vending";
  if (deviceMode == MODE_SINGLE_DRYER) return "single_dryer";
  return "washer";
}

uint8_t AppSettings::parseModeString(const String& str, uint8_t fallback) {
  String s = str;
  s.trim();
  s.toLowerCase();
  if (s == "single_dryer" || s == "dryer_single" || s == "mode_single_dryer" || s == "3") return MODE_SINGLE_DRYER;
  if (s == "dryer" || s == "mode_dryer" || s == "1") return MODE_DRYER;
  if (s == "vending" || s == "mode_vending" || s == "2") return MODE_VENDING;
  if (s == "washer" || s == "mode_washer" || s == "0") return MODE_WASHER;
  return fallback;
}
