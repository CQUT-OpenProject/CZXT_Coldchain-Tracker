#pragma once

#define USER_OFFSET 0x3f3000u
#define USER_SIZE 0x8000u

// Read-only bench diagnostics. The returned status has static lifetime.
const char *flash_probe(void);
