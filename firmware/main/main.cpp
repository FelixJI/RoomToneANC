#include "atoms3r.h"
#include "duplex.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifndef CONFIG_IDF_TARGET_ESP32S3
#error "AtomS3R requires ESP32-S3"
#endif

// No physical I/O. Stay stopped until a backend can confirm initialization.
extern "C" void app_main() {
    static audio::SilentDuplex port;
    port.start(false);
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}
