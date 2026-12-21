#include "sdkconfig.h"

#if !defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_SPIRAM)
#error "AtomS3R audio requires ESP32-S3 with PSRAM disabled"
#endif

// No implicit permission to capture. A future authorized task can call
// a166_run_muted() explicitly. No automatic restart, even after a fault.
extern "C" void app_main() {}
