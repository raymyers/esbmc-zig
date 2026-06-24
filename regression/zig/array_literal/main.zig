fn run() void {
    const a = [_]i32{ 10, 20, 30 };
    assert(a.len == 3);
    assert(a[0] == 10);
    assert(a[2] == 30);
}
