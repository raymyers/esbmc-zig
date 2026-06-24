const Point = struct {
    x: i32,
    y: i32,
};
fn run(a: i32, b: i32) void {
    const p = Point{ .x = a, .y = b };
    assert(p.x == a);
    assert(p.y == b);
}
