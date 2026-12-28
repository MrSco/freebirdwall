#pragma once
/* The simulated tasks change places only where they wait, so a mutex held
 * between two waits needs no more than this. */
typedef void *SemaphoreHandle_t;
#define xSemaphoreCreateMutex() ((SemaphoreHandle_t)1)
#define xSemaphoreTake(m, t) ((void)(m), pdTRUE)
#define xSemaphoreGive(m) ((void)(m))
