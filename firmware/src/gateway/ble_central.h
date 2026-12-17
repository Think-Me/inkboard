#ifndef INK_BLE_CENTRAL_H
#define INK_BLE_CENTRAL_H

void ble_central_init();
void ble_central_pump();  // call from loop: duty-cycled scan + reconnect cleanup

#endif
