#include <Arduino.h>

#if defined(PLATFORM_ESP8266)
  #include <espnow.h>
  #include <ESP8266WiFi.h>
#elif defined(PLATFORM_ESP32)
  #include <esp_now.h>
  #include <esp_wifi.h>
  #include <WiFi.h>
#endif


#include "msp.h"
#include "msptypes.h"
#include "logging.h"
#include "helpers.h"
#include "common.h"
#include "options.h"
#include "config.h"
#include "crsf_protocol.h"

#include "device.h"
#include "devWIFI.h"
#include "devButton.h"
#include "devLED.h"
#include "devHeadTracker.h"

#ifdef RAPIDFIRE_BACKPACK
  #include "rapidfire.h"
#elif defined(RX5808_BACKPACK)
  #include "rx5808.h"
#elif defined(STEADYVIEW_BACKPACK)
  #include "steadyview.h"
#elif defined(FUSION_BACKPACK)
  #include "tbs_fusion.h"
#elif defined(HDZERO_BACKPACK)
  #include "hdzero.h"
#elif defined(SKYZONE_MSP_BACKPACK)
  #include "skyzone_msp.h"
#elif defined(ORQA_BACKPACK)
  #include "orqa.h"
#elif defined(AAT_BACKPACK)
  #include "module_aat.h"
#elif defined(CROSSBOW_BACKPACK)
  #include "mfd_crossbow.h"
#endif

/////////// DEFINES ///////////

#define BINDING_TIMEOUT     30000
#define NO_BINDING_TIMEOUT  120000
#define BINDING_LED_PAUSE   1000

#if !defined(VRX_BOOT_DELAY)
  #define VRX_BOOT_DELAY  0
#endif

#if !defined(VRX_UART_BAUD)
  #define VRX_UART_BAUD  460800
#endif

/////////// GLOBALS ///////////

uint8_t backpackVersion[] = {LATEST_VERSION, 0};

connectionState_e connectionState = starting;
unsigned long bindingStart = 0;
unsigned long rebootTime = 0;

uint8_t cachedIndex = 0;
bool sendChannelChangesToVrx = false;
bool sendHeadTrackingChangesToVrx = false;
bool sendRTCChangesToVrx = false;
bool gotInitialPacket = false;
bool headTrackingEnabled = false;
uint32_t lastSentRequest = 0;

device_t *ui_devices[] = {
#ifdef PIN_LED
  &LED_device,
#endif
#ifdef PIN_BUTTON
  &Button_device,
#endif
  &WIFI_device,
#ifdef HAS_HEADTRACKING
  &HeadTracker_device
#endif
};

#if defined(PLATFORM_ESP32)
// This seems to need to be global, as per this page,
// otherwise we get errors about invalid peer:
// https://rntlab.com/question/espnow-peer-interface-is-invalid/
esp_now_peer_info_t peerInfo;

// Add FreeRTOS queue for recieving espnow messages
QueueHandle_t rxqueue = xQueueCreate(20, sizeof(mspPacket_t));

#endif

/////////// CLASS OBJECTS ///////////

MSP msp;

ELRS_EEPROM eeprom;
VrxBackpackConfig config;

#ifdef RAPIDFIRE_BACKPACK
  Rapidfire vrxModule;
#elif defined(RX5808_BACKPACK)
  RX5808 vrxModule;
#elif defined(STEADYVIEW_BACKPACK)
  SteadyView vrxModule;
#elif defined(FUSION_BACKPACK)
  Fusion vrxModule;
#elif defined(HDZERO_BACKPACK)
  HDZero vrxModule(&Serial);
#elif defined(SKYZONE_MSP_BACKPACK)
  SkyzoneMSP vrxModule(&Serial);
#elif defined(ORQA_BACKPACK)
  Orqa vrxModule;
#elif defined(AAT_BACKPACK)
  AatModule vrxModule(Serial);
#elif defined(CROSSBOW_BACKPACK)
  MFDCrossbow vrxModule(&Serial);
#endif

/////////// FUNCTION DEFS ///////////

void ProcessMSPPacket(mspPacket_t *packet);
void sendMSPViaEspnow(mspPacket_t *packet);
void resetBootCounter();
void SetupEspNow();

#if defined(PLATFORM_ESP32)
// Given by the ESP-NOW send callback once a frame has actually left the radio
SemaphoreHandle_t espnowSendDone;

void OnDataSent(const uint8_t * mac_addr, esp_now_send_status_t status)
{
  xSemaphoreGive(espnowSendDone);
}

// esp_now_send() only queues the frame, and the PHY rate is applied when it is
// transmitted. Wait for it to go out before the caller changes the rate again.
void sendEspnowAndWait(const uint8_t *destAddress, const uint8_t *data, uint8_t len)
{
  xSemaphoreTake(espnowSendDone, 0); // drop any stale completion
  if (esp_now_send(destAddress, data, len) == ESP_OK)
  {
    // timeout so a lost callback can't stall the main loop
    xSemaphoreTake(espnowSendDone, pdMS_TO_TICKS(50));
  }
}
#endif

/////////////////////////////////////

void RebootIntoWifi(wifi_service_t service = WIFI_SERVICE_UPDATE)
{
  DBGLN("Rebooting into wifi update mode...");
  config.SetStartWiFiOnBoot(true);
  config.SetBootCount(0);
  config.Commit();
  rebootTime = millis();
}

// espnow on-receive callback
#if defined(PLATFORM_ESP8266)
void OnDataRecv(uint8_t * mac_addr, uint8_t *data, uint8_t data_len)
#elif defined(PLATFORM_ESP32)
void OnDataRecv(const uint8_t * mac_addr, const uint8_t *data, int data_len)
#endif
{
  MSP recv_msp;
  DBGVLN("ESP NOW DATA:");
  for(int i = 0; i < data_len; i++)
  {
    DBGV("%x,", data[i]); // Debug prints

    if (recv_msp.processReceivedByte(data[i]))
    {
      DBGVLN(""); // Extra line for serial output readability
      // Finished processing a complete packet
      // Only process packets from a bound MAC address
      if (connectionState == binding ||
            (
            firmwareOptions.uid[0] == mac_addr[0] &&
            firmwareOptions.uid[1] == mac_addr[1] &&
            firmwareOptions.uid[2] == mac_addr[2] &&
            firmwareOptions.uid[3] == mac_addr[3] &&
            firmwareOptions.uid[4] == mac_addr[4] &&
            firmwareOptions.uid[5] == mac_addr[5]
            )
          )
      {
        gotInitialPacket = true;
        #if defined(PLATFORM_ESP8266)
          ProcessMSPPacket(recv_msp.getReceivedPacket());
        #elif defined(PLATFORM_ESP32)
          xQueueSend(rxqueue, recv_msp.getReceivedPacket(), (TickType_t)1024);
        #endif
      }
      else
      {
        DBGLN("Failed MAC add check and not in bindingMode.");
      }
      recv_msp.markPacketReceived();
    }
  }
  blinkLED();
}

void ProcessMSPPacket(mspPacket_t *packet)
{
  if (connectionState == binding)
  {
    DBGLN("Processing Binding Packet...");
    if (packet->function == MSP_ELRS_BIND)
    {
      config.SetGroupAddress(packet->payload);
      DBGLN("MSP_ELRS_BIND MAC = ");
      for (int i = 0; i < 6; i++)
      {
        DBG("%x", packet->payload[i]); // Debug prints
        DBG(",");
      }
      DBG(""); // Extra line for serial output readability
      resetBootCounter();
      connectionState = running;
      rebootTime = millis() + 200; // Add 200ms to allow for any response message(s) to be sent back to device
    }
    return;
  }

  switch (packet->function)
  {
  case MSP_SET_VTX_CONFIG:
    DBGLN("Processing MSP_SET_VTX_CONFIG...");
    if (packet->payload[0] < 48) // Standard 48 channel VTx table size e.g. A, B, E, F, R, L
    {
      // cache changes here, to be handled outside this callback, in the main loop
      cachedIndex = packet->payload[0];;
      sendChannelChangesToVrx = true;
    }
    else
    {
      return; // Packets containing frequency in MHz are not yet supported.
    }
    break;
  case MSP_ELRS_SET_VRX_BACKPACK_WIFI_MODE:
    DBGLN("Processing MSP_ELRS_SET_VRX_BACKPACK_WIFI_MODE...");
    RebootIntoWifi();
    break;
  case MSP_ELRS_BACKPACK_SET_RECORDING_STATE:
    DBGLN("Processing MSP_ELRS_BACKPACK_SET_RECORDING_STATE...");
    {
      uint8_t state = packet->readByte();
      uint8_t lowByte = packet->readByte();
      uint8_t highByte = packet->readByte();
      uint16_t delay = lowByte | highByte << 8;
      vrxModule.SetRecordingState(state, delay);
    }
    break;
  case MSP_ELRS_SET_OSD:
    DBGLN("Processing MSP_ELRS_SET_OSD...");
    vrxModule.SetOSD(packet);
    break;
  case MSP_ELRS_BACKPACK_SET_HEAD_TRACKING:
    DBGLN("Processing MSP_ELRS_BACKPACK_SET_HEAD_TRACKING...");
    headTrackingEnabled = packet->readByte();
    #if defined(HAS_HEADTRACKING)
    resetCenter();
    #else
    sendHeadTrackingChangesToVrx = true;
    #endif
    break;
  case MSP_ELRS_BACKPACK_CRSF_TLM:
    DBGV("Processing MSP_ELRS_BACKPACK_CRSF_TLM type %x\n", packet->payload[1]);
    if (packet->payloadSize < 4) {
      DBGLN("CRSF_TLM packet too short")
      break;
    }
    switch (packet->payload[2]) {
    case CRSF_FRAMETYPE_GPS:
      vrxModule.SendGpsTelemetry((crsf_packet_gps_t *)packet->payload);
      break;
    case CRSF_FRAMETYPE_BATTERY_SENSOR:
      vrxModule.SendBatteryTelemetry(packet->payload);
      break;
    case CRSF_FRAMETYPE_LINK_STATISTICS:
      vrxModule.SendLinkTelemetry(packet->payload);
      break;
    }
    break;
  default:
    DBGLN("Unknown command from ESPNOW");
    break;
  }
}

void SetupEspNow()
{
  if (esp_now_init() != 0)
    {
      DBGLN("Error initializing ESP-NOW");
      turnOffLED();
      ESP.restart();
    }

    #if defined(PLATFORM_ESP8266)
      esp_now_set_self_role(ESP_NOW_ROLE_COMBO);
      esp_now_add_peer(firmwareOptions.uid, ESP_NOW_ROLE_COMBO, 1, NULL, 0);
    #elif defined(PLATFORM_ESP32)
      memcpy(peerInfo.peer_addr, firmwareOptions.uid, 6);
      peerInfo.channel = 0;
      peerInfo.encrypt = false;
      if (esp_now_add_peer(&peerInfo) != ESP_OK)
      {
        DBGLN("ESP-NOW failed to add peer");
        return;
      }
      // Optional WiFi LR (long range) PHY rate for ESP-NOW, enabled from the
      // web UI. Every ESP32 backpack in the bind group must enable it too.
      if (config.GetEspnowLR())
      {
        esp_wifi_config_espnow_rate(WIFI_IF_STA, WIFI_PHY_RATE_LORA_500K);
      }
    #endif

    esp_now_register_recv_cb(OnDataRecv);
    #if defined(PLATFORM_ESP32)
      esp_now_register_send_cb(OnDataSent);
    #endif
}

void SetSoftMACAddress()
{
  if (!firmwareOptions.hasUID)
  {
    memcpy(firmwareOptions.uid, config.GetGroupAddress(), 6);
  }
  DBG("EEPROM MAC = ");
  for (int i = 0; i < 6; i++)
  {
    DBG("%x", firmwareOptions.uid[i]); // Debug prints
    DBG(",");
  }
  DBGLN(""); // Extra line for serial output readability

  // MAC address can only be set with unicast, so first byte must be even, not odd
  firmwareOptions.uid[0] = firmwareOptions.uid[0] & ~0x01;

  WiFi.mode(WIFI_STA);
  #if defined(PLATFORM_ESP8266)
    WiFi.setOutputPower(20.5);
  #elif defined(PLATFORM_ESP32)
    WiFi.setTxPower(WIFI_POWER_19_5dBm);
    esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_LR);
  #endif
  WiFi.begin("network-name", "pass-to-network", 1);
  #if defined(CONFIG_IDF_TARGET_ESP32S3)
    // Allow the S3 Wi-Fi task to apply channel 1 before disconnecting.
    delay(10);
  #endif
  WiFi.disconnect();

  // Soft-set the MAC address to the passphrase UID for binding
  #if defined(PLATFORM_ESP8266)
    wifi_set_macaddr(STATION_IF, firmwareOptions.uid);
  #elif defined(PLATFORM_ESP32)
    esp_wifi_set_mac(WIFI_IF_STA, firmwareOptions.uid);
  #endif
}

void RequestVTXPacket()
{
#if !defined(AAT_BACKPACK) and !defined(CROSSBOW_BACKPACK)
  mspPacket_t packet;
  packet.reset();
  packet.makeCommand();
  packet.function = MSP_ELRS_REQU_VTX_PKT;
  packet.addByte(0);  // empty byte

  blinkLED();
  sendMSPViaEspnow(&packet);
#endif
}

void sendMSPViaEspnow(mspPacket_t *packet)
{
  // Do not send while in binding mode.  The currently used firmwareOptions.uid may be garbage.
  if (connectionState == binding)
    return;

  uint8_t packetSize = msp.getTotalPacketSize(packet);
  uint8_t nowDataOutput[packetSize];

  uint8_t result = msp.convertToByteArray(packet, nowDataOutput);

  if (!result)
  {
    // packet could not be converted to array, bail out
    return;
  }

#if defined(PLATFORM_ESP32)
  if (config.GetEspnowLR())
  {
    // The request for the current channel is also sent at the normal rate, so
    // a transmitter backpack that can't decode LR (ESP8266) still answers it.
    if (packet->function == MSP_ELRS_REQU_VTX_PKT)
    {
      esp_wifi_config_espnow_rate(WIFI_IF_STA, WIFI_PHY_RATE_1M_L);
      sendEspnowAndWait(firmwareOptions.uid, nowDataOutput, packetSize);
      esp_wifi_config_espnow_rate(WIFI_IF_STA, WIFI_PHY_RATE_LORA_500K);
    }
    // LR-only packets wait too, so none is still queued at the next rate change
    sendEspnowAndWait(firmwareOptions.uid, nowDataOutput, packetSize);
  }
  else
#endif
  {
    esp_now_send(firmwareOptions.uid, (uint8_t *) &nowDataOutput, packetSize);
  }
}

void resetBootCounter()
{
  config.SetBootCount(0);
  config.Commit();
}

void checkIfInBindingMode()
{
  uint8_t bootCounter = config.GetBootCount();
  bootCounter++;

  if (bootCounter > 2)
  {
    resetBootCounter();

    if (firmwareOptions.hasUID)
    {
      RebootIntoWifi();
    }
    else
    {
      connectionState = binding;
      bindingStart = millis();
    }
  }
  else
  {
    config.SetBootCount(bootCounter);
    config.Commit();
  }

  DBGLN(""); // blank line to clear below prints from serial boot garbage
  DBG("bootCounter = ");
  DBGLN("%x", bootCounter);
  DBG("bindingMode = ");
  DBGLN("%x", connectionState == binding);
}

bool BindingExpired(uint32_t now)
{
  return (connectionState == binding) && ((now - bindingStart) > NO_BINDING_TIMEOUT);
}

#if defined(PLATFORM_ESP8266)
// Called from core's user_rf_pre_init() function (which is called by SDK) before setup()
RF_PRE_INIT()
{
    // Set whether the chip will do RF calibration or not when power up.
    // I believe the Arduino core fakes this (byte 114 of phy_init_data.bin)
    // to be 1, but the TX power calibration can pull over 300mA which can
    // lock up receivers built with a underspeced LDO (such as the EP2 "SDG")
    // Option 2 is just VDD33 measurement
    #if defined(RF_CAL_MODE)
    system_phy_set_powerup_option(RF_CAL_MODE);
    #else
    system_phy_set_powerup_option(2);
    #endif
}
#endif

void setup()
{
  #if !defined(HDZERO_BACKPACK)
    // Serial.begin() seems to prevent the HDZ VRX from booting
    // If we're not on HDZ, init serial early for debug msgs
    // Otherwise, delay it till the end of setup
    Serial.begin(VRX_UART_BAUD);
  #endif

  #if defined(PLATFORM_ESP32)
    espnowSendDone = xSemaphoreCreateBinary();
  #endif

  options_init();

  eeprom.Begin();
  config.SetStorageProvider(&eeprom);
  config.Load();

  devicesInit(ui_devices, ARRAY_SIZE(ui_devices));

  #ifdef DEBUG_ELRS_WIFI
    config.SetStartWiFiOnBoot(true);
  #endif

  if (config.GetStartWiFiOnBoot())
  {
    config.SetStartWiFiOnBoot(false);
    config.Commit();
    connectionState = wifiUpdate;
    devicesTriggerEvent();
  }
  else
  {
#if !defined(NO_AUTOBIND)
    checkIfInBindingMode();
#endif
    SetSoftMACAddress();
    SetupEspNow();
  }

  devicesStart();
  if (connectionState == starting)
  {
    connectionState = running;
  }

  vrxModule.Init();
  #if defined(HDZERO_BACKPACK)
    Serial.begin(VRX_UART_BAUD);
  #endif
  DBGLN("Setup completed");
}

void loop()
{
  uint32_t now = millis();

  devicesUpdate(now);
  vrxModule.Loop(now);

  #if defined(PLATFORM_ESP8266)
    if (rebootTime != 0 && now > rebootTime)
      {
        turnOffLED();
        ESP.restart();
      }
  #elif defined(PLATFORM_ESP32)
    if (rebootTime != 0 && now > rebootTime && uxQueueMessagesWaiting(rxqueue) == 0)
      {
        turnOffLED();
        ESP.restart();
      }
  #endif

  if (BindingExpired(now))
  {
    DBGLN("Binding expired");
#if !defined(NO_AUTOBIND)
    RebootIntoWifi();
#else
    connectionState = running;
#endif
  }

  if (sendChannelChangesToVrx)
  {
    sendChannelChangesToVrx = false;
    vrxModule.SendIndexCmd(cachedIndex);
  }
  if (sendHeadTrackingChangesToVrx)
  {
    sendHeadTrackingChangesToVrx = false;
    vrxModule.SendHeadTrackingEnableCmd(headTrackingEnabled);
  }

#if !defined(NO_AUTOBIND)
  // Power cycle must be done within 30s.  Long timeout to allow goggles to boot and shutdown correctly e.g. Orqa.
  if (now > BINDING_TIMEOUT && config.GetBootCount() > 0)
  {
    DBGLN("resetBootCounter...");
    resetBootCounter();
  }
#endif

  if (connectionState == wifiUpdate)
  {
    if (sendRTCChangesToVrx)
    {
      sendRTCChangesToVrx = false;
      vrxModule.SetRTC();
    }
    return;
  }

  // spam out a bunch of requests for the desired band/channel for the first 5s
  if (!gotInitialPacket && now - VRX_BOOT_DELAY < 5000 && now - lastSentRequest > 1000 && connectionState != binding)
  {
    DBGLN("RequestVTXPacket...");
    RequestVTXPacket();
    lastSentRequest = now;
  }

#if defined(PLATFORM_ESP32)
  if (uxQueueMessagesWaiting(rxqueue) > 0)
    {
      mspPacket_t rxPacket;
      if (xQueueReceive(rxqueue, &rxPacket, (TickType_t)512) == pdTRUE)
        ProcessMSPPacket(&rxPacket);
    }
#endif

}
