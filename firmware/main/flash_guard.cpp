#include "flash_guard.h"

#include <esp_cpu.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_memory_utils.h>
#include <esp_pthread.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace t5 {

static const char* TAG = "flash_guard";

namespace {
struct Job {
    const std::function<void()>* fn;
    SemaphoreHandle_t done;
};
QueueHandle_t q = nullptr;

void worker(void*) {
    Job j;
    for (;;) {
        if (xQueueReceive(q, &j, portMAX_DELAY) == pdTRUE) {
            (*j.fn)();
            xSemaphoreGive(j.done);
        }
    }
}
}  // namespace

void flash_guard_start() {
    if (q) return;
    q = xQueueCreate(8, sizeof(Job));
    // Internal-RAM stack (the FreeRTOS default). esp_ota_end hashes the image, so leave room.
    if (!q || xTaskCreatePinnedToCore(worker, "flash", 12 * 1024, nullptr, 5, nullptr, tskNO_AFFINITY) != pdPASS)
        ESP_LOGE(TAG, "couldn't start the flash worker");
}

void use_psram_thread_stacks() {
    esp_pthread_cfg_t c = esp_pthread_get_default_config();
    c.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    c.inherit_cfg = true;
    if (esp_pthread_set_cfg(&c) != ESP_OK) ESP_LOGE(TAG, "couldn't move thread stacks to PSRAM");
}

void on_internal_stack(const std::function<void()>& fn) {
    const void* sp = reinterpret_cast<const void*>(esp_cpu_get_sp());
    if (esp_ptr_in_dram(sp) || !q) {
        fn();
        return;
    }
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    if (!done) {
        ESP_LOGE(TAG, "out of memory for a flash call");
        abort();
    }
    Job j{&fn, done};
    xQueueSend(q, &j, portMAX_DELAY);
    xSemaphoreTake(done, portMAX_DELAY);
    vSemaphoreDelete(done);
}

}  // namespace t5
