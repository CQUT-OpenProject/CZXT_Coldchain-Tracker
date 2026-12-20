#pragma once
#include "bench_store.h"
#include <stddef.h>

enum { JOURNAL_CAPACITY = 2048, TRIP_BYTES = 6 + 8 + 4 + 25 + 33 + 4 };

size_t encode_volume(uint8_t *wire, Volume *data);
bool decode_volume(uint8_t *wire, size_t length, Volume *out);
void encode_trip(uint8_t *wire, const Trip *next);
bool decode_trip(uint8_t *wire, Trip *out);
