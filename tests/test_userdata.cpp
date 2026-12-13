#include <gtest/gtest.h>

#include "data/userdata.hpp"

using namespace tto;

TEST(UserData, NewProfileRoundTripsThroughBytes) {
    auto p = new_profile("Çağrı", "Işık", 12, "İstanbul");
    EXPECT_EQ(p.id(), -1);
    std::vector<Profile> all;
    save_profile(all, p, 0);
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(all[0].id(), 1);
    const auto bytes = serialize_profiles(all);
    ASSERT_EQ(bytes.size(), Profile::kSize);
    const auto back = parse_profiles(bytes);
    ASSERT_EQ(back.size(), 1u);
    EXPECT_EQ(back[0].name(), "Çağrı");
    EXPECT_EQ(back[0].surname(), "Işık");
    EXPECT_EQ(back[0].city(), "İstanbul");
    EXPECT_EQ(back[0].age(), 12);
    EXPECT_EQ(back[0].unlocked(), 1);
    EXPECT_FALSE(back[0].licence());
}

TEST(UserData, ReloadKeepsBestKeyButUsesLatestLiveScore) {
    auto p = new_profile("Ada", "", 12, "Ankara");
    std::vector<Profile> all;
    save_profile(all, p, 0);
    EXPECT_TRUE(p.key().empty());
    p.set_licence(true);
    p.set_score(80);
    save_profile(all, p, 0);
    EXPECT_EQ(p.key(), "00001");

    p.set_score(150);
    p.set_unlocked(2);
    save_profile(all, p, 150);
    auto saved = parse_profiles(serialize_profiles(all));
    ASSERT_EQ(saved.size(), 1u);
    EXPECT_EQ(saved.front().key(), "0096B");
    EXPECT_TRUE(saved.front().licence());
    EXPECT_EQ(saved.front().score(), 150);
    EXPECT_EQ(saved.front().unlocked(), 2);

    p = saved.front();
    p.set_score(450);
    save_profile(saved, p, 1350);
    EXPECT_EQ(p.key(), "05460");
    p.set_score(-15);
    save_profile(saved, p, 500);
    const auto reloaded = parse_profiles(serialize_profiles(saved));
    EXPECT_EQ(reloaded.front().score(), -15);
    EXPECT_EQ(reloaded.front().key(), "05460");
}

TEST(UserData, MisnumberedProfileCannotOverwriteAnotherDriver) {
    std::vector<Profile> all;
    auto p = new_profile("Ada", "", 12, "Ankara");
    save_profile(all, p, 0);
    auto second = new_profile("Can", "", 13, "Bursa");
    save_profile(all, second, 0);
    all[1].set_id(1);
    EXPECT_THROW(parse_profiles(serialize_profiles(all)), std::runtime_error);
    second.set_id(-2);
    EXPECT_THROW(save_profile(all, second, 0), std::runtime_error);
    EXPECT_EQ(all.front().name(), "Ada");
}

TEST(UserData, RejectsTruncatedFile) {
    std::vector<std::uint8_t> d(Profile::kSize + 5);
    EXPECT_THROW(parse_profiles(d), std::runtime_error);
    EXPECT_TRUE(parse_profiles({}).empty());
}

TEST(UserData, ScoreKeyFormat) {
    // total 150: digit sum 6 -> (6*7+17) mod 16 = 59 mod 16 = 11 -> 'B'
    EXPECT_EQ(score_key(150), "0096B");
    EXPECT_EQ(score_key(0).size(), 5u);
}
