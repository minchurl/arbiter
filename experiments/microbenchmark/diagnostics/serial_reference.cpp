// Independent sequential model for the ORIGINAL single-worker checksum.
// No benchmark headers, allocation backend, locks, epochs or worker function.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

static uint64_t draw(uint64_t& state) {
    state = state ^ (state << 13);
    state = state ^ (state >> 7);
    state = state ^ (state << 17);
    return state;
}

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: reference TABLE_ENTRIES BALLAST_MIB READ_PERCENT COMPLETED_OPS\n");
        return 1;
    }
    const size_t entries = std::strtoull(argv[1], nullptr, 10);
    const size_t ballast_words = std::strtoull(argv[2], nullptr, 10) * (1ULL << 17);
    const unsigned read_percent = std::strtoul(argv[3], nullptr, 10);
    const uint64_t operations = std::strtoull(argv[4], nullptr, 10);
    if (!entries || !ballast_words || read_percent > 100 || !operations) return 1;

    std::vector<uint64_t> values(entries), ballast(ballast_words);
    uint64_t initialization = 0xDEADBEEF;
    for (auto& value : values) {
        draw(initialization); // key is initialized but never used by the workload
        value = draw(initialization);
    }
    for (auto& value : ballast) value = draw(initialization);

    uint64_t random = 0xCAFEBABE; // worker 0
    uint64_t table_sum = 0, ballast_sum = 0, writes = 0;
    // Preserve the original uint32 threshold: read_percent=100 wraps to zero.
    const uint32_t threshold = static_cast<uint32_t>((uint64_t(read_percent) * (1ULL << 32)) / 100);
    for (uint64_t operation = 0; operation < operations; ++operation) {
        const size_t entry = draw(random) % entries;
        const uint64_t decision = draw(random) >> 32;
        if (decision < threshold) {
            table_sum += values[entry];
        } else {
            values[entry] = draw(random);
            ++writes;
        }
        ballast_sum += ballast[draw(random) % ballast_words];
    }
    std::printf("reference: ops=%llu writes=%llu table_sum=0x%llx ballast_sum=0x%llx checksum=0x%llx\n",
                (unsigned long long)operations, (unsigned long long)writes,
                (unsigned long long)table_sum, (unsigned long long)ballast_sum,
                (unsigned long long)(table_sum + ballast_sum));
}
