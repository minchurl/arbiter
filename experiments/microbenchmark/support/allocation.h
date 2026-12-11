#pragma once
#include <cstddef>
#include <cstdint>
#include <new>

// The only integration points in the original benchmark: allocate and free.
void* micro_new_site(size_t bytes, uint32_t site);
void micro_delete_array(void* pointer);
