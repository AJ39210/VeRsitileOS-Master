#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "block.h"
#include "timer.h"

static uint32_t write_count;
static uint32_t flush_count;
static uint32_t heartbeat_count;
static bool fail_next_write;
static uint8_t sector[BLOCK_SECTOR_SIZE];

static bool test_read(
    void *context,
    uint64_t lba,
    uint32_t count,
    void *buffer
)
{
    (void)context;
    (void)lba;
    (void)count;
    (void)buffer;
    return true;
}

static bool test_write(
    void *context,
    uint64_t lba,
    uint32_t count,
    const void *buffer
)
{
    (void)context;
    (void)lba;
    (void)count;
    (void)buffer;
    write_count++;
    bool result = !fail_next_write;
    fail_next_write = false;
    return result;
}

static bool test_flush(void *context)
{
    (void)context;
    flush_count++;
    return true;
}

void timer_systemd_watchdog_heartbeat(void)
{
    heartbeat_count++;
}

static int fail(const char *message)
{
    fprintf(stderr, "block test failed: %s\n", message);
    return 1;
}

int main(void)
{
    block_device_t device = {
        .name = "test-disk",
        .sector_count = 8,
        .sector_size = BLOCK_SECTOR_SIZE,
        .writable = true,
        .read = test_read,
        .write = test_write,
        .flush = test_flush
    };
    if (!block_register(&device))
        return fail("register test device");

    if (!block_write(0, 0, 1, sector) ||
        write_count != 1 || flush_count != 1 || heartbeat_count)
        return fail("flush unbatched writes without watchdog heartbeat");

    if (!block_write_batch_begin(0) ||
        !block_write(0, 1, 1, sector) ||
        write_count != 2 || flush_count != 1 || heartbeat_count != 1)
        return fail("heartbeat after a successful batched write");
    if (!block_write_batch_end(0) ||
        flush_count != 2 || heartbeat_count != 1)
        return fail("flush at the end of a write batch");

    if (!block_write_batch_begin(0))
        return fail("start batch for failed-write check");
    fail_next_write = true;
    if (block_write(0, 2, 1, sector) || heartbeat_count != 1)
        return fail("do not heartbeat after a failed write");
    if (!block_write_batch_end(0) || flush_count != 3)
        return fail("close failed-write batch");

    puts("Block write batching and watchdog heartbeat passed");
    return 0;
}
