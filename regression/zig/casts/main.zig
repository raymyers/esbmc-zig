fn run(x: i32) void {
    const y: i64 = @as(i64, x);
    assert(y == x);
    const z: u8 = @intCast(200);
    assert(z == 200);
}
