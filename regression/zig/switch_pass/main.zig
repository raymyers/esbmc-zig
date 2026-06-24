fn run(b: u8) void {
    var r: u8 = 99;
    switch (b) {
        0 => { r = 0; },
        1, 2 => { r = 1; },
        3...10 => { r = 2; },
        else => { r = 3; },
    }
    assert(r <= 3);
}
