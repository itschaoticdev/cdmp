// 0.5.156: standing still is not riding (common/stand_gate.h). Included by tests.cpp.
void test_stand_gate() {
    namespace sg = stand_gate;
    CHECK(sg::names(sg::kWaitDefault, 0x26107D3Cu, 0x15BA9A2Cu, 0));           // TexasDog 12-24, on foot
    CHECK(sg::names(sg::kWaitDefault, 0xECF9B7D2u, 0xECF9B7D2u, 0x26107D3Cu));  // EqUiNoX 12-24
    CHECK(!sg::names(sg::kWaitDefault, 0x837487D4u, 0x837487D4u, 0x35DD392Fu));
    sg::Gate g;
    CHECK(g.let(5000) && g.let_in() == 1);
    g.note_mount(6000);
    CHECK(!g.let(6001) && !g.let(6000 + sg::Gate::kMountQuietMs - 1));
    CHECK(g.let(6000 + sg::Gate::kMountQuietMs));
    CHECK(!g.note_frozen(9000 + sg::Gate::kFreezeBlameMs + 1) && !g.blocked());  // long after: not blamed
    CHECK(g.let(30000) && g.note_frozen(31000) && g.blocked());
    CHECK(!g.note_frozen(31001) && !g.let(99999999));  // told once; out for good
    sg::Gate none;
    CHECK(!none.note_frozen(1000) && none.let(1000));  // froze with none let in: the rule stays
}
