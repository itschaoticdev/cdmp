// copy_place.h: a copy still on its way from the map origin is not "elsewhere".
// Included from tests.cpp inside its anonymous namespace.

void test_copy_place() {
    namespace cp = cdmp::copy_place;
    using V = cp::Verdict;
    // karna 11-29 reads (place, read):
    const proto::Vec3 p0B{-12702.3f, 1174.2f, -3461.7f}, r0B{-10361.6f, 958.0f, -2823.7f};
    const proto::Vec3 p0C{-12704.6f, 1174.2f, -3461.8f}, r0C{-3285.5f, 303.7f, -895.4f};
    const proto::Vec3 p17{-12649.4f, 1026.5f, -3367.5f}, r17{-1270.6f, 103.1f, -338.3f};
    CHECK(cp::judge(r0B, p0B, 300.0f) == V::NotPlacedYet);
    CHECK(cp::judge(r0C, p0C, 300.0f) == V::NotPlacedYet);
    CHECK(cp::judge(r17, p17, 300.0f) == V::NotPlacedYet);
    CHECK(cp::judge({0, 0, 0}, p17, 300.0f) == V::NotPlacedYet);
    // Good ones (1.0 m and 81 m off) are placed.
    CHECK(cp::judge({-12704.0f, 1174.5f, -3459.6f}, p0C, 300.0f) == V::Placed);
    CHECK(cp::judge({-12649.9f, 1026.6f, -3369.5f}, {-12650.0f, 1026.4f, -3450.0f}, 300.0f) == V::Placed);
    // Really elsewhere: 8.5 km off sideways, past its place, behind the origin.
    CHECK(cp::judge({-12649.4f, 1026.5f, 5000.0f}, p17, 300.0f) == V::Elsewhere);
    CHECK(cp::judge({-4000.0f, 1026.5f, -3367.5f}, p17, 300.0f) == V::Elsewhere);
    CHECK(cp::judge({-14000.0f, 1100.0f, -3700.0f}, p17, 300.0f) == V::Elsewhere);
    CHECK(cp::judge({1000.0f, -80.0f, 270.0f}, p17, 300.0f) == V::Elsewhere);
    // Off the line by a little (side 300 m at 6 km along): elsewhere.
    CHECK(cp::judge({-6000.0f, 487.0f, -1597.0f + 300.0f}, p17, 300.0f) == V::Elsewhere);
    // Bad numbers never count as placed.
    CHECK(cp::judge({NAN, 0, 0}, p17, 300.0f) == V::Elsewhere);
    CHECK(cp::judge({0, 0, 0}, {0.1f, 0, 0}, 300.0f) == V::Placed);
}
