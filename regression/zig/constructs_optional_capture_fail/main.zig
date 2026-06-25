fn run(x: usize) void {
    const maybe: ?usize = x;
    if (maybe) |pp| {
        assert(pp != x);
    }
}
