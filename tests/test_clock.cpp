#include <gtest/gtest.h>
#include "game/clock.hpp"

using namespace tto;

TEST(TickClock, RenderPartitionsAndStalls) {
    for (int fps : {60, 120, 144, 165, 240, 317}) {
        TickClock clock;
        int count = 0;
        auto tick = [&] { ++count; };
        for (int i = 0; i < fps * 10; ++i) clock.advance(1.0 / fps, tick);
        EXPECT_EQ(count, 600) << fps;
        EXPECT_NEAR(clock.alpha(), 0, 1e-6);
        clock.advance(TickClock::step / 2, tick);
        clock.advance(10, tick);
        EXPECT_EQ(count, 606);
        EXPECT_FLOAT_EQ(clock.alpha(), 0.5f);
        clock.advance(0, tick);
        EXPECT_EQ(count, 606);
        clock.advance(TickClock::step / 2, tick);
        EXPECT_EQ(count, 607);
    }
}
