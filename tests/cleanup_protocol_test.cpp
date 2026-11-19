#include "../src/cleanup/protocol.h"

#include <cassert>

int main() {
    using namespace memory_cleanup;
    using namespace memory_cleanup::protocol;

    for (DWORD mask = 1; mask <= kAllMask; ++mask)
        assert(DecodeRequest(MakeRequest(mask)) == mask);
    const auto all = MakeRequest(kAllMask);
    assert((all.options == std::array<std::uint8_t, 8>{1, 2, 3, 4, 5, 6, 7, 8}));
    assert(DecodeRequest({}) == 0);

    auto bad = all;
    ++bad.version;
    assert(DecodeRequest(bad) == 0);
    bad = all;
    bad.options[7] = 9;
    assert(DecodeRequest(bad) == 0);
    bad.options[7] = 255;
    assert(DecodeRequest(bad) == 0);
    bad.options[7] = 1;
    assert(DecodeRequest(bad) == 0);
    bad = all;
    bad.options[2] = 0;
    assert(DecodeRequest(bad) == 0);
}
