#pragma once

#include <cstdio>

#define ARC_LOGI(...)                \
    do {                             \
        std::printf("[I] ");         \
        std::printf(__VA_ARGS__);    \
        std::printf("\n");           \
    } while (0)

#define ARC_LOGE(...)                \
    do {                             \
        std::printf("[E] ");         \
        std::printf(__VA_ARGS__);    \
        std::printf("\n");           \
    } while (0)
