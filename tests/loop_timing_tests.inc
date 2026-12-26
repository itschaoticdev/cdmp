// loop_timing.h: shares of a pass, one line per interval. Included from tests.cpp inside its anonymous namespace.

void test_loop_timing() {
    namespace lt = cdmp::net::loop_timing;
    lt::Meter m;
    CHECK(m.take(1'000'000, 0).empty());  // the first call only starts the interval
    m.mark(lt::Report, 1'000'000);
    int64_t t = 1'000'000;
    std::string line;
    for (int i = 0; i < 100; ++i) {  // 100 ms each: 5 waiting, 25 enemies, 70 the rest
        m.pass();
        m.mark(lt::Wait, t += 5'000);
        m.mark(lt::Enemies, t += 25'000);
        m.mark(lt::CoopRest, t += 70'000);
        line = m.take(t, (i + 1) * 47'500);  // half of the 95 ms outside the wait is CPU
        CHECK(line.empty() == (i < 99));
    }
    CHECK(line.find("100 passes in 10.0 s | CPU 50 %") == 0);
    CHECK(line.find("wait for packets 5 % (max 5 ms)") != std::string::npos);
    CHECK(line.find("enemies/zone 25 % (max 25 ms)") != std::string::npos);
    CHECK(line.find("co-op rest 70 % (max 70 ms)") != std::string::npos);
    CHECK(m.take(t + 1, 0).empty());  // and it starts again
}
