void test_ride_math() {
    namespace rm = cdmp::ride_math;
    auto close = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    // A horse at (100, 5, -40) turned 90 degrees about Y; the rider sits 1.2 m up and 0.3 m forward.
    const float s = std::sqrt(0.5f);
    const rm::Pose horse{{100.0f, 5.0f, -40.0f}, {0.0f, s, 0.0f, s}};
    const rm::Pose seat{{0.0f, 1.2f, 0.3f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    // The rider's world pose as the game composes it.
    rm::Pose rider;
    rider.q = rm::mul(horse.q, seat.q);
    const rm::V3 o = rm::rotate(horse.q, seat.p);
    rider.p = {horse.p.x + o.x, horse.p.y + o.y, horse.p.z + o.z};
    CHECK(close(rider.p.y, 6.2f) && close(rider.p.x, 100.3f));  // forward = +X after the turn
    const auto back = rm::horse_from_rider(rider, seat);
    CHECK(back && close(back->p.x, 100.0f) && close(back->p.y, 5.0f) && close(back->p.z, -40.0f));
    CHECK(back && close(back->q.y, s) && close(back->q.w, s));
    // A turned seat too (leaning rider).
    const rm::Pose seat2{{0.1f, 1.1f, -0.2f}, {0.1f, 0.0f, 0.0f, std::sqrt(1.0f - 0.01f)}};
    rm::Pose rider2;
    rider2.q = rm::mul(horse.q, seat2.q);
    const rm::V3 o2 = rm::rotate(horse.q, seat2.p);
    rider2.p = {horse.p.x + o2.x, horse.p.y + o2.y, horse.p.z + o2.z};
    const auto back2 = rm::horse_from_rider(rider2, seat2);
    CHECK(back2 && close(back2->p.x, 100.0f) && close(back2->p.z, -40.0f) && close(back2->q.y, s));
    // Refused: a seat 10 m away, a non-unit quaternion, NaN.
    CHECK(!rm::horse_from_rider(rider, {{0.0f, 10.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}}));
    CHECK(!rm::horse_from_rider({{1, 2, 3}, {0, 0, 0, 0}}, seat));
    CHECK(!rm::horse_from_rider({{std::nanf(""), 2, 3}, {0, 0, 0, 1}}, seat));
}

void test_enemy_ride_filter() {
    namespace el = cdmp::enemy_load;
    std::vector<bool> keep;
    CHECK(el::ride_filter({}, keep) == el::RideFilter::Load && keep.empty());
    CHECK(el::ride_filter({false, false}, keep) == el::RideFilter::Load && keep[0] && keep[1]);
    CHECK(el::ride_filter({false, true}, keep) == el::RideFilter::Wait);   // riding now: wait
    CHECK(el::ride_filter({true, true, false}, keep) == el::RideFilter::Load && !keep[0] && !keep[1] && keep[2]);
    CHECK(el::ride_filter({true}, keep) == el::RideFilter::Wait);
}
