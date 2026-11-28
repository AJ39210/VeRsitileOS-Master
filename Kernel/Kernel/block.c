#include <stddef.h>
#include <stdint.h>

#include "block.h"
#include "timer.h"

static block_device_t devices[BLOCK_DEVICE_LIMIT];
static uint32_t device_count;
static uint32_t write_batch_depth[BLOCK_DEVICE_LIMIT];

bool block_register(const block_device_t *device)
{
    if (!device || !device->name[0] || !device->sector_count ||
        device->sector_size != BLOCK_SECTOR_SIZE || !device->read ||
        (device->writable && !device->write) ||
        device_count >= BLOCK_DEVICE_LIMIT)
        return false;

    size_t i = 0;
    while (i < sizeof(device->name) && device->name[i])
    {
        devices[device_count].name[i] = device->name[i];
        i++;
    }
    if (i == sizeof(device->name))
        return false;
    devices[device_count].name[i] = '\0';
    devices[device_count].sector_count = device->sector_count;
    devices[device_count].sector_size = device->sector_size;
    devices[device_count].writable = device->writable;
    devices[device_count].context = device->context;
    devices[device_count].read = device->read;
    devices[device_count].write = device->write;
    devices[device_count].flush = device->flush;
    device_count++;
    return true;
}

uint32_t block_device_count(void)
{
    return device_count;
}

const block_device_t *block_device_get(uint32_t index)
{
    return index < device_count ? &devices[index] : NULL;
}

bool block_read(
    uint32_t device_index,
    uint64_t lba,
    uint32_t count,
    void *buffer
)
{
    const block_device_t *device = block_device_get(device_index);
    if (!device || !buffer || !count ||
        lba >= device->sector_count ||
        count > device->sector_count - lba)
        return false;
    return device->read(device->context, lba, count, buffer);
}

bool block_write(
    uint32_t device_index,
    uint64_t lba,
    uint32_t count,
    const void *buffer
)
{
    const block_device_t *device = block_device_get(device_index);
    if (!device || !buffer || !count || !device->writable ||
        !device->write || lba >= device->sector_count ||
        count > device->sector_count - lba)
        return false;
    if (!device->write(device->context, lba, count, buffer))
        return false;
    if (write_batch_depth[device_index])
    {
        timer_systemd_watchdog_heartbeat();
        return true;
    }
    return block_flush(device_index);
}

bool block_flush(uint32_t device_index)
{
    const block_device_t *device = block_device_get(device_index);
    if (!device)
        return false;
    if (!device->writable || !device->flush)
        return true;
    return device->flush(device->context);
}

bool block_write_batch_begin(uint32_t device_index)
{
    const block_device_t *device = block_device_get(device_index);
    if (!device || !device->writable ||
        write_batch_depth[device_index] == UINT32_MAX)
        return false;
    write_batch_depth[device_index]++;
    return true;
}

bool block_write_batch_end(uint32_t device_index)
{
    if (device_index >= device_count ||
        !write_batch_depth[device_index])
        return false;
    write_batch_depth[device_index]--;
    return write_batch_depth[device_index] ||
        block_flush(device_index);
}
