// copy_retry.h: waiting longer between loads of a copy that never appears (0.5.89).
// Included from tests.cpp inside its anonymous namespace.

void test_copy_retry() {
    namespace cr = cdmp::copy_retry;
    CHECK(cr::wait_ms(0) == 0);
    CHECK(cr::wait_ms(1) == 0);
    CHECK(cr::wait_ms(2) == 0);
    CHECK(cr::wait_ms(3) == 15000);
    CHECK(cr::wait_ms(4) == 30000);
    CHECK(cr::wait_ms(5) == 60000);
    CHECK(cr::wait_ms(6) == 120000);
    CHECK(cr::wait_ms(7) == 120000);
    CHECK(cr::wait_ms(40) == 120000);   // no shift overflow on long sessions
    CHECK(cr::wait_ms(-1) == 0);
    // An 80-minute session of failures: about 45 loads instead of ~440 at one per 11 s.
    uint32_t t = 0;
    int loads = 0;
    for (int f = 1; t < 80u * 60u * 1000u; ++f) {
        t += 11000 + cr::wait_ms(f);
        ++loads;
    }
    CHECK(loads < 60);
}
