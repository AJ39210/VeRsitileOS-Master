#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mouse.h"

int main(void)
{
    mouse_event_t event;
    const uint8_t positive[3] = {0x09, 5, 3};
    assert(mouse_decode_ps2_packet(positive, &event));
    assert(event.dx == 5);
    assert(event.dy == -3);
    assert(event.buttons == 1);

    const uint8_t negative[3] = {0x38, 0xFB, 0xFD};
    assert(mouse_decode_ps2_packet(negative, &event));
    assert(event.dx == -5);
    assert(event.dy == 3);
    assert(event.buttons == 0);

    const uint8_t overflow[3] = {0xC9, 0x7F, 0x7F};
    assert(mouse_decode_ps2_packet(overflow, &event));
    assert(event.dx == 0);
    assert(event.dy == 0);
    assert(event.buttons == 1);

    const uint8_t missing_sync[3] = {0x01, 1, 1};
    assert(!mouse_decode_ps2_packet(missing_sync, &event));
    const uint8_t inconsistent_sign[3] = {0x08, 0xFF, 0};
    assert(!mouse_decode_ps2_packet(inconsistent_sign, &event));
    assert(!mouse_decode_ps2_packet(positive, NULL));

    mouse_ps2_parser_t parser;
    mouse_event_t parsed[2];
    mouse_ps2_parser_reset(&parser);
    const uint8_t neutral_packet[3] = {0x08, 0, 0};
    uint32_t parsed_count = 0;
    for (size_t i = 0; i < sizeof(neutral_packet); i++)
        parsed_count = mouse_ps2_parser_feed(
            &parser, neutral_packet[i], parsed);
    assert(parsed_count == 1);
    assert(parsed[0].buttons == 0);

    const uint8_t malformed_with_sync_data[3] = {0x08, 0xFF, 0x09};
    for (size_t i = 0; i < sizeof(malformed_with_sync_data); i++)
        assert(mouse_ps2_parser_feed(
            &parser, malformed_with_sync_data[i], parsed) == 0);

    parsed_count = mouse_ps2_parser_feed(
        &parser, neutral_packet[0], parsed);
    assert(parsed_count == 1);
    assert(parsed[0].buttons == 0);

    for (size_t i = 1; i < sizeof(neutral_packet); i++)
        assert(mouse_ps2_parser_feed(
            &parser, neutral_packet[i], parsed) == 0);

    const uint8_t left_click_packet[3] = {0x09, 0, 0};
    for (size_t i = 0; i < sizeof(left_click_packet); i++)
        parsed_count = mouse_ps2_parser_feed(
            &parser, left_click_packet[i], parsed);
    assert(parsed_count == 1);
    assert(parsed[0].buttons == 1);

    return 0;
}
