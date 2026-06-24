fn run() void {
    var i: i32 = 0;
    var s: i32 = 0;
    while (i < 5) {
        s = s + i;
        i = i + 1;
    }
    assert(s == 10);
}
