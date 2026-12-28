#pragma once
/* One task runs beside the screens: the feed (test_logo_ahead.cpp). */
#ifdef __cplusplus
extern "C" {
#endif
typedef void *TaskHandle_t;
void vTaskDelay(uint32_t ms);
uint32_t ulTaskNotifyTake(int clear, uint32_t ms);
int xTaskCreate(void (*fn)(void *), const char *name, unsigned stack, void *arg, unsigned priority, TaskHandle_t *out);
#define xTaskNotifyGive(t) ((void)(t))
#define uxTaskGetStackHighWaterMark(t) 0u
#ifdef __cplusplus
}
#endif
