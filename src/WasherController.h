#pragma once

#include <Arduino.h>
#include <PubSubClient.h>
#include <WiFi.h>

#include "AppSettings.h"
#include "WasherView.h"

class WasherController : public WasherViewListener {
 public:
  WasherController(AppSettings& settings, WasherView& view);
  void begin();
  void update();

  void onOptionSelected(uint8_t option) override;
  void onOptionSelectedWithAmount(uint8_t option, uint32_t amount, uint8_t multiplier = 1) override;
  bool onModeChangeRequested(uint8_t newMode) override;
  void onBankSelected(const char* bankCode) override;
  void onPricePageOpened() override;
  void onBackRequested() override;
  void onSettingsSaved() override;
  void onRelayTest(uint8_t option, uint8_t pulseCount) override;
  void onWifiConnectRequested(uint8_t profile, const String& ssid, const String& password) override;
  void onWifiScanStarted() override;
  void onWifiScanEnded() override;
  void beep(uint8_t count) override;

  static uint32_t wifiScanDoneSeq();
  static uint32_t wifiScanDoneStatus();
  static uint8_t wifiScanDoneNum();

 private:
  static WasherController* instance_;
  static void mqttThunk(char* topic, uint8_t* payload, unsigned int length);

  void handleMqtt(const String& topic, const String& message);
  void reconnectMqtt();
  void subscribeTopics();
  void publish(const String& topic, const String& message, bool retained = false);
  void publishCountdown();
  void publishDryerCountdown(uint8_t cabIdx);
  void publishConfiguration();
  void startWash(uint8_t option, uint8_t multiplier = 1, uint32_t customAmount = 0);
  void resumeWash(uint8_t option, uint32_t seconds);
  void finishWash();
  void stopWash(bool notifyServer);
  void stopDryerCabinet(uint8_t cabIdx, bool notifyServer);
  void beginRelayPulses(uint16_t count, uint8_t pin = config::RelayPin);
  bool isAnyMachineActive() const;
  void serviceWifi();
  void connectWifiProfile(uint8_t profile);
  void saveRuntime();
  void loadRuntime();
  void clearRuntime();
  void handleOtaRequest(const String& payload);
  void performOtaUpdate(const String& url);
  void handlePromoMessage(const String& message);
  void applyParsedPromo(const PromoState& next, const bool slotInPromo[4]);
  void clearPromoAndRestorePrices();
  void checkPromoExpiry();
  void restoreModeFallbackPrices();
  String tidTopic(const String& suffix) const;
  String countdownTopic(uint8_t option) const;

  AppSettings& settings_;
  WasherView& view_;
  WiFiClient wifiClient_;
  PubSubClient mqtt_{wifiClient_};

  uint32_t prices_[4] = {10000, 20000, 30000, 5000};
  bool optionOffline_[4] = {false, false, false, false};
  PromoState promoState_{};
  bool isOffline_ = false;
  bool adminDisabled_ = false;
  uint8_t selectedOption_ = 0;
  uint32_t selectedAmount_ = 0;
  uint8_t selectedMultiplier_ = 1;
  uint8_t activeOption_ = 0;
  uint32_t remainingSeconds_ = 0;
  uint32_t dryerRemSec_[2] = {0, 0};
  uint32_t nextDryerTickAt_ = 0;
  uint8_t pendingDryerDoneMask_ = 0;
  uint32_t pageTimeoutAt_ = 0;
  bool qrCountdownStarted_ = false;
  uint32_t runningPreviewUntil_ = 0;
  uint32_t paymentUntil_ = 0;
  uint32_t paymentSuccessUntil_ = 0;
  uint32_t nonWashPaymentUntil_ = 0;
  uint32_t nonWashPaymentSuccessUntil_ = 0;
  uint32_t lastStartWashAt_ = 0;
  uint32_t successUntil_ = 0;
  bool returnToSelectAfterSuccess_ = false;
  uint32_t nextCountdownAt_ = 0;
  uint32_t nextMqttAttemptAt_ = 0;
  uint32_t mqttRetryBackoffMs_ = 0;
  uint32_t nextUiSyncAt_ = 0;

  uint32_t wifiAttemptStartedAt_ = 0;
  uint32_t wifiStageStartedAt_ = 0;
  uint32_t lastWifiServiceAt_ = 0;
  uint32_t profileActiveSince_ = 0;
  uint32_t mqttDisconnectedAt_ = 0;
  uint8_t wifiProfile_ = 0;
  uint8_t wifiStage_ = 0;
  uint8_t wifiFailedAttempts_ = 0;
  bool wifiWasConnected_ = false;
  bool isScanningWifi_ = false;
  uint8_t pendingWorkingDoneOption_ = 0;
  uint8_t lastFinishedOption_ = 0;
  bool pendingStartTestAck_ = false;
  uint32_t pendingStartTestTarget_ = 0;
  bool isUpdatingOta_ = false;
};
