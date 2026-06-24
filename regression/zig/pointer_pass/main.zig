fn run(x: i32) void {
    var v = x;
    const p = &v;
    assert(p.* == x);
}
