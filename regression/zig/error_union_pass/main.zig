fn inner(b: bool) error{Bad}!u8 {
    if (b) return error.Bad;
    return 10;
}
fn outer(b: bool) error{Bad}!u8 {
    const x = try inner(b);
    return x + 1;
}
fn run(b: bool) void {
    const r = outer(b) catch 0;
    assert(r == 11 or r == 0);
}
