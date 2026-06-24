// A `comptime` value parameter is verified over ALL instantiations at once
// (the harness makes it nondeterministic) — stronger than Zig, which would
// specialize per call site.
fn run(comptime cap: u8, x: u8) void {
    var r: u8 = x;
    if (x > cap) {
        r = cap;
    }
    assert(r <= cap);
}
