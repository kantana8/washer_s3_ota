#pragma once

#include <Arduino.h>

namespace config {

constexpr char FirmwareVersion[] = "v2.4";

constexpr char MqttHost[] = "mqtt.elephant-lao.com";
constexpr uint16_t MqttPort = 1883;
constexpr char MqttUser[] = "vending_mqtt";
constexpr char MqttPassword[] = "VendingMqttPass2026!";

// LCDWIKI ES3C35P (ESP32-S3) Expansion 4-pin header exposes IO45 and IO46
// Audio is played via onboard ES8311 I2S Codec + FM8002E PA Speaker, freeing IO46 100% for Lower Dryer #2
constexpr uint8_t RelayPin = 45;   // Upper Dryer #1 / Washer / Vending
constexpr uint8_t RelayPin2 = 46;  // Lower Dryer #2 (dedicated digital output)
constexpr uint8_t BuzzerPin = 46;  // Legacy alias (not pulsed by buzzer)

constexpr uint32_t PageTimeoutMs = 60000;
constexpr uint32_t QrScanTimeoutMs = 60000;
constexpr uint32_t CreditTransferMs = 2200;
constexpr uint32_t PaymentSuccessMs = 2200;
constexpr uint32_t SuccessDelayMs = 5000;

}  // namespace config
