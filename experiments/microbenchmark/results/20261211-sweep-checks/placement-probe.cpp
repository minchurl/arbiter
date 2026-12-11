#include "allocation.h"
#include <cstring>
int main() {
    const size_t bytes = 128ULL << 20;
    void* pointer = micro_new_site(bytes, 5);
    std::memset(pointer, 0x5a, bytes);
    micro_delete_array(pointer);
}
