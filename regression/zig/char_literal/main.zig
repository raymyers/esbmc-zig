fn isDigit(c: u8) bool {
    return c >= '0' and c <= '9';
}
fn run(c: u8) void {
    const d = isDigit(c);
    if (c == '5') {
        assert(d);
    }
    if (c == 'a') {
        assert(!d);
    }
}
