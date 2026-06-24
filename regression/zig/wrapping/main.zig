fn run() void {
    const x: u8 = 255;
    const y = x +% 1;
    assert(y == 0);
}
