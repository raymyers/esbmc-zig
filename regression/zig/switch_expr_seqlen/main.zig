fn seqLen(b: u8) u8 {
    return switch (b) {
        0...0x7F => 1,
        0xC0...0xDF => 2,
        0xE0...0xEF => 3,
        0xF0...0xF7 => 4,
        else => 0,
    };
}
fn run(b: u8) void {
    const n = seqLen(b);
    assert(n <= 4);
}
