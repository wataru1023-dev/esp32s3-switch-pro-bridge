#include <assert.h>
#include <stdio.h>
#include "ble_link_watch.h"

int main(void)
{
    const int64_t s = 1000000;
    /* Setup phase: input from an earlier session (90 s) must not count. */
    assert(!ble_link_watch_expired(110 * s, 100 * s, 90 * s));
    assert(ble_link_watch_expired(116 * s, 100 * s, 90 * s));
    assert(!ble_link_watch_expired(115 * s, 100 * s, 0));
    /* Streaming phase: short dropouts are left to the radio to recover. */
    assert(!ble_link_watch_expired(203 * s, 100 * s, 200 * s));
    assert(!ble_link_watch_expired(205 * s, 100 * s, 200 * s));
    assert(ble_link_watch_expired(205 * s + 1, 100 * s, 200 * s));
    puts("BLE link watch tests passed");
    return 0;
}
