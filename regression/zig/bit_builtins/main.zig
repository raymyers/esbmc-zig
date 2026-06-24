fn run(x: u32) void {
    const p = @popCount(x);
    assert(p <= 32);
    const s = @byteSwap(x);
    assert(@byteSwap(s) == x);
    const f: i32 = @bitCast(x);
    const g: u32 = @bitCast(f);
    assert(g == x);
}
