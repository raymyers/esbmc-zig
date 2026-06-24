fn run() void {
    const a: u8 = 0xF0;
    const b: u8 = 0x0F;
    assert((a & b) == 0x00);
    assert((a | b) == 0xFF);
    assert((a ^ b) == 0xFF);
    assert(~a == 0x0F);
    assert((b << 4) == 0xF0);
    assert((a >> 4) == 0x0F);
}
