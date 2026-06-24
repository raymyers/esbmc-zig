fn run() void {
    var i: i32 = 0;
    var count: i32 = 0;
    while (i < 10) {
        i = i + 1;
        if (i == 3) {
            continue;
        }
        if (i == 7) {
            break;
        }
        count = count + 1;
    }
    assert(count == 5);
}
