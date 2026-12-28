#pragma once
typedef int gpio_num_t;
#define GPIO_MODE_OUTPUT 0
inline void gpio_reset_pin(gpio_num_t){}
inline void gpio_set_direction(gpio_num_t, int){}
inline void gpio_set_level(gpio_num_t, int){}
