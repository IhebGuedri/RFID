#pragma once

#define USE_CUSTOM_SECRETS
#define WIFI_SSID "YOUR_WIFI"
#define WIFI_PASSWORD "YOUR_PASSWORD"

const byte AUTHORIZED_UIDS[][4] = {
  {0xAA, 0xBB, 0xCC, 0xDD},
};
const uint8_t NUM_AUTHORIZED = sizeof(AUTHORIZED_UIDS) / sizeof(AUTHORIZED_UIDS[0]);
