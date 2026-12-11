void test_coop_scaling() {
    namespace cs = cdmp::coop_scaling;
    CHECK(cs::clamp_scale(0.5f) == 1.0f);
    CHECK(cs::clamp_scale(9.0f) == 4.0f);
    CHECK(cs::clamp_scale(std::nanf("")) == 1.0f);
    CHECK(!cs::active(1.0f) && cs::active(1.5f));
    // off: unchanged
    CHECK(cs::guest_damage(28, 1.0f) == 28);
    CHECK(cs::give_back(28.0, 1.0f) == 0);
    // k = 2
    CHECK(cs::guest_damage(28, 2.0f) == 14);
    CHECK(cs::guest_damage(1, 2.0f) == 1);
    CHECK(cs::guest_damage(0, 2.0f) == 0);
    CHECK(cs::give_back(28.0, 2.0f) == 14);
    CHECK(cs::give_back(1.0, 2.0f) == 0);
    CHECK(cs::give_back(0.4, 2.0f) == 0);
    CHECK(cs::give_back(std::nan(""), 2.0f) == 0);
    // k = 1.5: kept + given back = the blow
    CHECK(cs::guest_damage(30, 1.5f) == 20);
    CHECK(cs::give_back(30.0, 1.5f) == 10);
}
