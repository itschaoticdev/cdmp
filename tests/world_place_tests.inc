// world_place.h: an actor attached to something is where its parent is, not at the map origin.
// Included from tests.cpp inside its anonymous namespace.

void test_world_place() {
    namespace wp = cdmp::world_place;
    const auto close = [](const proto::Vec3& a, float x, float y, float z) {
        return std::fabs(a.x - x) < 0.01f && std::fabs(a.y - y) < 0.01f && std::fabs(a.z - z) < 0.01f;
    };
    wp::Raw r{};
    r.rot[3] = 1.0f;
    r.pos[0] = -546.6f, r.pos[1] = 605.8f, r.pos[2] = -869.0f;
    r.sector[0] = -10, r.sector[1] = -3;
    proto::Vec3 p{};
    proto::Quat q{};
    // No parent part at all (zeros) and the "nothing" parent both leave it as it is.
    CHECK(!wp::parent_ok(r) && wp::position(r, p) && close(p, -10546.6f, 605.8f, -3869.0f));
    for (float& s : r.parent_scale) s = 1.0f;
    r.parent_rot[3] = 1.0f;
    CHECK(wp::parent_ok(r) && wp::position(r, p) && close(p, -10546.6f, 605.8f, -3869.0f));
    CHECK(wp::rotation(r, q) && q.w == 1.0f);
    // KURT 12-25: an enemy held by the player read (-0.1, 0.0, -0.3): it is beside the player.
    r.pos[0] = -0.1f, r.pos[1] = 0.0f, r.pos[2] = -0.3f, r.sector[0] = r.sector[1] = 0;
    r.parent_pos[0] = -558.5f, r.parent_pos[1] = 607.4f, r.parent_pos[2] = -860.2f;
    r.parent_sector[0] = -10, r.parent_sector[1] = -3;
    CHECK(wp::position(r, p) && close(p, -10558.6f, 607.4f, -3860.5f));
    // The parent turned a quarter (about up): one metre ahead (z) of it is one metre along x.
    const float h = std::sqrt(0.5f);
    r.parent_rot[1] = h, r.parent_rot[3] = h;
    r.pos[0] = 0.0f, r.pos[2] = 1.0f;
    CHECK(wp::position(r, p) && close(p, -10557.5f, 607.4f, -3860.2f));
    CHECK(wp::rotation(r, q) && std::fabs(q.y - h) < 1e-5f && std::fabs(q.w - h) < 1e-5f);
    // Garbage in the parent part: not used. Garbage in its own: no position, no rotation.
    r.parent_rot[0] = 5.0f;
    CHECK(!wp::parent_ok(r) && wp::position(r, p) && close(p, 0.0f, 0.0f, 1.0f));
    r.pos[0] = NAN;
    CHECK(!wp::position(r, p));
    r.rot[3] = 3.0f;
    CHECK(!wp::rotation(r, q));
}
