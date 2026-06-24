fn run() void {
    const a = [_]i32{ 1, 2, 3, 4 };
    var s: i32 = 0;
    for (a) |x| {
        s = s + x;
    }
    assert(s == 10);
}
