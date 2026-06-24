fn run() void {
    var s: i32 = 0;
    for (0..5) |i| {
        s = s + i;
    }
    assert(s == 10);
}
