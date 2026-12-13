#pragma once
#include <algorithm>

namespace tto {
// Per-update coast, steering return and traffic rolls use the port's 60 Hz reference cadence.
class TickClock {
public:
    static constexpr double step = 1.0 / 60;
    template<class F> void advance(double seconds, F tick) {
        ticks_ += std::clamp(seconds, 0.0, 0.1) * 60;
        // Avoid losing a boundary tick when the same interval is partitioned across many frames.
        const int due = static_cast<int>(ticks_ + 1e-10);
        ticks_ = std::max(0.0, ticks_ - due);
        for (int i = 0; i < due; ++i) tick();
    }
    float alpha() const { return static_cast<float>(ticks_); }
private:
    double ticks_ = 0;
};
}  // namespace tto
