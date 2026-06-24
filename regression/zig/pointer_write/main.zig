fn run(x: i32) void {
    var v = x;
    const p = &v;
    p.* = 42;
    assert(v == 42);
}
