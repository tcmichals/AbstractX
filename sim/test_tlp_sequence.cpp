// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @verifies [SPEC-TLP-08] docs/DESIGN_SPECIFICATION.md
#include "abstractx/tlp_sequence.hpp"
#include <cstdio>

using abstractx::Tlp64;
using abstractx::tlp::SequenceIn;
using abstractx::tlp::SequenceOut;

#define CHECK(c) do { if (!(c)) { std::printf("line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main() {
    // Sender and receiver in step, twice round the 16 bits: 0 is a number like any other
    SequenceOut out;
    SequenceIn in;
    Tlp64 t{};
    for (uint32_t n = 1; n <= 140'000; ++n) {
        out.stamp(t);
        CHECK(t.wire.sequence == static_cast<uint16_t>(n));
        CHECK(in.take(t).count == 0);
    }
    CHECK(out.sent() == 140'000 && in.taken() == 140'000 && in.missing() == 0 && in.back() == 0);
    CHECK(in.last() == static_cast<uint16_t>(140'000));

    // One lost, then three in a row: counted at the next packet, with the first number that is missing
    out.stamp(t);                                   // 140,001 is lost
    out.stamp(t);
    SequenceIn::Gap g = in.take(t);
    CHECK(g.count == 1 && g.first == static_cast<uint16_t>(140'001));
    for (int i = 0; i < 3; ++i) out.stamp(t);       // 140,003 to 140,005 are lost
    out.stamp(t);
    g = in.take(t);
    CHECK(g.count == 3 && g.first == static_cast<uint16_t>(140'003));
    CHECK(in.missing() == 4 && in.taken() == 140'002 && in.back() == 0);

    // A gap across the place where the number passes 0
    SequenceIn wrap;
    CHECK(wrap.take(uint16_t{65'534}).count == 0);  // the first packet only sets the place
    CHECK(wrap.missing() == 0);
    g = wrap.take(uint16_t{2});                      // 65,535, 0 and 1 did not come
    CHECK(g.count == 3 && g.first == 65'535 && wrap.missing() == 3);
    CHECK(wrap.take(uint16_t{3}).count == 0);

    // The same packet again, and a sender that started again: counted as that, nothing missing
    SequenceIn again;
    (void)again.take(uint16_t{500});
    CHECK(again.take(uint16_t{500}).count == 0 && again.back() == 1);
    CHECK(again.take(uint16_t{501}).count == 0 && again.back() == 1);
    CHECK(again.take(uint16_t{1}).count == 0 && again.back() == 2 && again.missing() == 0);
    CHECK(again.take(uint16_t{2}).count == 0 && again.take(uint16_t{4}).count == 1);
    CHECK(again.missing() == 1 && again.taken() == 6);

    // The farthest a number may be ahead; one more is taken as going back
    SequenceIn far;
    (void)far.take(uint16_t{10});
    g = far.take(static_cast<uint16_t>(10 + SequenceIn::kFarthestAhead));
    CHECK(g.count == SequenceIn::kFarthestAhead - 1 && g.first == 11 && far.back() == 0);
    SequenceIn farther;
    (void)farther.take(uint16_t{10});
    CHECK(farther.take(static_cast<uint16_t>(11 + SequenceIn::kFarthestAhead)).count == 0);
    CHECK(farther.back() == 1 && farther.missing() == 0);

    // The user knows that the sender started again: a number that happens to be ahead is no gap then
    SequenceIn known;
    (void)known.take(uint16_t{100});
    (void)known.take(uint16_t{101});
    known.restart();
    CHECK(known.take(uint16_t{400}).count == 0 && known.missing() == 0 && known.back() == 0);
    CHECK(known.take(uint16_t{402}).count == 1 && known.taken() == 4);
    known.restart();
    CHECK(known.taken() == 4);
    known.restart();
    CHECK(known.taken() == 4);
    CHECK(known.take(uint16_t{10}).count == 0 && known.missing() == 1 && known.back() == 0 && known.taken() == 5);
    CHECK(known.take(uint16_t{11}).count == 0 && known.taken() == 6);

    std::printf("TLP sequence: PASS\n");
    return 0;
}
