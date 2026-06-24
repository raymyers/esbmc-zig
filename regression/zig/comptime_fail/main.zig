// Same clamp, but the (too-strong) property `r < cap` is reachable: when
// x == cap, r == cap and the strict inequality fails.
fn run(comptime cap: u8, x: u8) void {
    var r: u8 = x;
    if (x > cap) {
        r = cap;
    }
    assert(r < cap);
}
