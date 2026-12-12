// edge_arrow.h: the arrow to the other player when they are off screen (0.5.88).
// Included from tests.cpp inside its anonymous namespace.

void test_edge_arrow() {
    namespace ea = cdmp::edge_arrow;
    const float w = 1920, h = 1080, p00 = 0.98f, p11 = 1.74f;  // ~60 deg vertical fov
    // In front and near the middle: on screen, no arrow.
    CHECK(!ea::place(1.0f, 0.5f, 20.0f, p00, p11, w, h).has_value());
    {   // Far to the right in front: arrow on the right edge, pointing right.
        auto a = ea::place(60.0f, 0.0f, 10.0f, p00, p11, w, h);
        CHECK(a.has_value());
        CHECK(std::fabs(a->x - (w - 48.0f)) < 0.5f);
        CHECK(std::fabs(a->y - h / 2) < 0.5f);
        CHECK(std::fabs(a->angle) < 0.01f);
    }
    {   // Far to the left: left edge, pointing left.
        auto a = ea::place(-60.0f, 0.0f, 10.0f, p00, p11, w, h);
        CHECK(a.has_value());
        CHECK(std::fabs(a->x - 48.0f) < 0.5f);
        CHECK(std::fabs(std::fabs(a->angle) - 3.14159f) < 0.01f);
    }
    {   // Dead behind: bottom edge, pointing down.
        auto a = ea::place(0.0f, 0.0f, -30.0f, p00, p11, w, h);
        CHECK(a.has_value());
        CHECK(std::fabs(a->y - (h - 48.0f)) < 0.5f);
        CHECK(std::fabs(a->x - w / 2) < 0.5f);
        CHECK(std::fabs(a->angle - 1.5708f) < 0.01f);
    }
    {   // Behind and to the left: points left (and down), never right.
        auto a = ea::place(-20.0f, 0.0f, -30.0f, p00, p11, w, h);
        CHECK(a.has_value());
        CHECK(a->x < w / 2);
        CHECK(a->y >= h / 2);
    }
    {   // Behind and above (on a cliff behind us): still drawn on the bottom half.
        auto a = ea::place(0.0f, 40.0f, -5.0f, p00, p11, w, h);
        CHECK(a.has_value());
        CHECK(a->y > h / 2);
    }
    {   // High above in front, off the top: top edge.
        auto a = ea::place(0.0f, 80.0f, 10.0f, p00, p11, w, h);
        CHECK(a.has_value());
        CHECK(std::fabs(a->y - 48.0f) < 0.5f);
    }
    // Every arrow stays inside the margin rectangle.
    for (float r = -50; r <= 50; r += 25)
        for (float d = -50; d <= 50; d += 20) {
            auto a = ea::place(r, 3.0f, d, p00, p11, w, h);
            if (!a) continue;
            CHECK(a->x >= 47.5f && a->x <= w - 47.5f && a->y >= 47.5f && a->y <= h - 47.5f);
        }
    // Bad input: nothing.
    CHECK(!ea::place(NAN, 0, 10, p00, p11, w, h).has_value());
    CHECK(!ea::place(10, 0, 10, p00, p11, 50, 50).has_value());
}
