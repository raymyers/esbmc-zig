fn run(x: u8) void {
    const o: ?u8 = x;
    assert(o.? == x);
    const n: ?u8 = null;
    assert((n orelse 7) == 7);
    assert((o orelse 0) == x);
}
