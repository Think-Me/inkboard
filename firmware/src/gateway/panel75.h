#pragma once
#include <stddef.h>
#include <stdint.h>

// One MQTT task owns the receiver. Only the Arduino loop drives the panel.
void panel75Init(bool refreshAtBoot);
bool panel75Presence(char *out, size_t cap);
bool panel75Receive(const char *id, int index, const uint8_t *packet, size_t len,
                    uint8_t *scratch, char proof[65]);
void panel75Poll();
void panel75Request();
void panel75Display();
