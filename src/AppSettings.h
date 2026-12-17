#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include "AppConfig.h"

enum DeviceMode : uint8_t {
  MODE_WASHER       = 0,  // ຕູ້ຊັກ 3 ອຸນຫະພູມ (Cold / Warm / Hot)
  MODE_DRYER        = 1,  // ຕູ້ອົບຄູ່ OASIS Stacked (Upper #1 IO45 / Lower #2 IO46)
  MODE_VENDING      = 2,  // ຕູ້ຂາຍສິນຄ້າ ຫຼື ອື່ນໆ (+ / - Custom Amount)
  MODE_SINGLE_DRYER = 3,  // ຕູ້ອົບດ່ຽວ (Single Cabinet #1 IO45: Start / Extend)
};

enum PromoDiscountType : uint8_t {
  PROMO_NONE    = 0,
  PROMO_FIXED   = 1,
  PROMO_PERCENT = 2,
};

enum PromoThemeId : uint8_t {
  PROMO_THEME_ROYAL   = 0,  // Style A: Royal Blue & Neon Gold (default + legacy "amber")
  PROMO_THEME_AMBER   = 0,  // Legacy alias -> Theme 0
  PROMO_THEME_RED     = 1,
  PROMO_THEME_EMERALD = 2,
  PROMO_THEME_PURPLE  = 3,
};

// RAM-resident promotion state (never persisted to NVS Flash)
struct PromoState {
  bool active = false;
  bool showBanner = false;
  uint32_t promoId = 0;
  uint32_t endTs = 0;
  uint8_t themeId = PROMO_THEME_ROYAL;
  uint8_t dtype = PROMO_NONE;
  double dval = 0.0;
  int32_t minPrice = 1000;
  char badge[20] = {0};
  char text[256] = {0};
  uint32_t basePrice[4] = {0, 0, 0, 0};
  uint32_t promoPrice[4] = {0, 0, 0, 0};

  void clear();
  uint32_t computeVendingPromoPrice(uint32_t baseAmt) const;
};

struct AppSettings {
  String terminalId = "WASHER001";
  String mqttHost = config::MqttHost;
  uint16_t mqttPort = config::MqttPort;
  String mqttUser = config::MqttUser;
  String mqttPassword = config::MqttPassword;
  uint8_t deviceMode = MODE_WASHER;
  uint8_t pulseCount[4] = {3, 4, 5, 1};
  uint16_t durationMinutes[4] = {25, 25, 25, 5};
  uint8_t dryerPulseCount[4] = {6, 6, 1, 1};
  uint16_t dryerDurationMinutes[4] = {28, 28, 5, 5};
  uint8_t singleDryerPulseCount[2] = {6, 1};
  uint16_t singleDryerDurationMinutes[2] = {28, 5};
  String dryerNo[2] = {"1", "2"};
  uint32_t vendingStep = 5000;
  uint32_t vendingMin = 5000;
  uint32_t vendingMax = 100000;
  uint32_t vendingInitial = 10000;
  uint32_t lakPerPulse = 5000;
  uint16_t pulseOnMs = 80;
  uint16_t pulseOffMs = 120;
  uint8_t brightness = 255;
  uint8_t volume = 100;
  bool screenFlipped = false;
  String settingsPin = "8998";
  String wifiSsid = "UNITEL_Kan_plus";
  String wifiPassword = "Kan898998";
  String wifiSsid2 = "Elephant Wash & Dry";
  String wifiPassword2 = "Elephant_wash";
  bool wifiEnabled1 = true;
  bool wifiEnabled2 = true;
  bool gatewayBcelMode = true;

  void load();
  void save() const;
  void saveGatewayMode(bool bcelMode);
  void saveDeviceMode(uint8_t mode);
  void saveDryerNumbers(const String& no1, const String& no2);
  void saveScreenFlip(bool flipped);
  const char* modeString() const;
  static uint8_t parseModeString(const String& str, uint8_t fallback = MODE_WASHER);
};
