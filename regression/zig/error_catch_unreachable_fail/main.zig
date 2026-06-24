fn inner(b: bool) error{Bad}!u8 {
    if (b) return error.Bad;
    return 10;
}
fn run(b: bool) void {
    const r = inner(b) catch unreachable;
    _ = r;
}
