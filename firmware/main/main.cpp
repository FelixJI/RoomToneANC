#include "sdkconfig.h"

#if !defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_SPIRAM)
#error "Audio requires ESP32-S3 with PSRAM disabled"
#endif

// The selected board entry requires explicit authorization. Never auto-start.
extern "C" void app_main() {}
