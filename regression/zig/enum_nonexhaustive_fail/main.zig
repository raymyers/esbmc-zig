const Dir = enum { north, south, east, west };
fn f(d: Dir) u8 {
    switch (d) {
        .north => return 0,
        .south => return 1,
    }
}
