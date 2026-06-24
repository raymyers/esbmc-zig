const Dir = enum { north, south, east, west };
fn opposite(d: Dir) Dir {
    switch (d) {
        .north => return .south,
        .south => return .north,
        .east => return .west,
        .west => return .east,
    }
}
fn run(d: Dir) void {
    const o = opposite(d);
    assert(o != d);
}
