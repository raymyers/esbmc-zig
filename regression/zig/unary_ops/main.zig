fn run(x: i32, b: bool) void {
    const y = -x;
    const z = -y;
    assert(z == x);
    assert(!b or b);
}
