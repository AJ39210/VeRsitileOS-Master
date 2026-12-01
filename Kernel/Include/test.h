#ifndef TEST_H
#define TEST_H

#include <stdbool.h>
#include <stdint.h>

typedef void (*test_progress_callback_t)(
    uint32_t completed,
    uint32_t total
);

bool tests_run(test_progress_callback_t progress_callback);

#endif