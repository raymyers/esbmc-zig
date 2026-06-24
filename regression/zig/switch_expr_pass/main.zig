fn run(b: u8) void {
    const x: u8 = switch (b) {
        0 => 10,
        1 => 20,
        else => 0,
    };
    assert(x == 10 or x == 20 or x == 0);
}
