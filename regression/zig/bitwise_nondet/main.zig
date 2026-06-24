fn run(x: u32) void {
    assert((x ^ x) == 0);
    assert((x & x) == x);
    assert((x | 0) == x);
}
