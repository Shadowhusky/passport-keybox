#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "ssh_ask.h"

// The badge's own SSH key. The private half is made here, kept encrypted, and has no way out: no backup, no command reads it.
bool ssh_key_point(uint8_t out[SSH_POINT]);          // false: there is no key yet
bool ssh_key_make(const uint32_t noise[8]);          // replaces the old one; noise: from the microphone, on top of the chip's own
void ssh_key_forget(void);
bool ssh_key_sign(const uint8_t hash[32], uint8_t sig[64]);    // r and s
