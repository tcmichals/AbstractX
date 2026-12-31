// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-TLP-08] docs/DESIGN_SPECIFICATION.md
//
// One number for every packet of a sender on a link, in the header's `sequence`; the receiver counts the numbers
// that never came and says which. No memory, no clock, no lock: one object per link and direction, used from one context.

#ifndef ABSTRACTX_TLP_SEQUENCE_HPP
#define ABSTRACTX_TLP_SEQUENCE_HPP

#include <cstdint>

#include "asp_tlp64.hpp"

namespace abstractx::tlp {

// The sender's end. The first packet gets 1; after 65,535 comes 0, a number like any other.
class SequenceOut {
public:
    void stamp(Tlp64& t) noexcept { t.wire.sequence = static_cast<uint16_t>(++sent_); }
    // Packets numbered so far. Its low 16 bits are the newest number.
    [[nodiscard]] uint32_t sent() const noexcept { return sent_; }

private:
    uint32_t sent_{0};
};

// The receiver's end: take() for every packet, in the order they come.
class SequenceIn {
public:
    static constexpr uint16_t kFarthestAhead = 0x7FFFu;   // farther than this is taken as going back

    struct Gap {
        uint16_t first;   // the first number that did not come
        uint16_t count;   // how many in a row; 0: none
    };

    // The numbers missing in front of this packet. The first packet only sets the place.
    Gap take(uint16_t sequence) noexcept {
        Gap gap{0, 0};
        if (taken_ != 0) {
            const auto ahead = static_cast<uint16_t>(sequence - last_);   // 1: the next one
            if (ahead == 0 || ahead > kFarthestAhead) {
                ++back_;                                                   // the same again, or the sender started again
            } else if (ahead > 1) {
                gap = {static_cast<uint16_t>(last_ + 1u), static_cast<uint16_t>(ahead - 1u)};
                missing_ += gap.count;
            }
        }
        last_ = sequence;
        ++taken_;
        return gap;
    }
    Gap take(const Tlp64& t) noexcept { return take(t.wire.sequence); }

    // The sender is known to have started again: the next packet sets the place and counts as nothing.
    void restart() noexcept { taken_since_ += taken_; taken_ = 0; }

    [[nodiscard]] uint32_t taken() const noexcept { return taken_since_ + taken_; }
    [[nodiscard]] uint32_t missing() const noexcept { return missing_; }
    [[nodiscard]] uint32_t back() const noexcept { return back_; }
    [[nodiscard]] uint16_t last() const noexcept { return last_; }          // of the newest packet taken

private:
    uint32_t taken_{0}, taken_since_{0}, missing_{0}, back_{0};
    uint16_t last_{0};
};

} // namespace abstractx::tlp

#endif // ABSTRACTX_TLP_SEQUENCE_HPP
