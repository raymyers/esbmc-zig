fn maybe(b: bool) ?u8 {
    if (b) return 5;
    return null;
}
fn run(b: bool) void {
    const o = maybe(b);
    const x = o.?;
    _ = x;
}
