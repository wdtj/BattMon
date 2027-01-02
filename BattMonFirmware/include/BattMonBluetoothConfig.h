#pragma once
#include <sdkconfig.h>

// Applied to both the application and the ESP-IDF Bluetooth sources.
#undef CONFIG_BT_ACL_CONNECTIONS
#define CONFIG_BT_ACL_CONNECTIONS 5
