const Point = struct {
    x: i32,
    y: i32,
};
fn run(a: i32) void {
    var p = Point{ .x = a, .y = 0 };
    p.x = 42;
    assert(p.x == 42);
    assert(p.y == 0);
}
