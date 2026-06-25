fn run(allocator: usize, s: []u8) void {
    if (s.len > 0) {
        allocator.free(s);
        const x = s[0];
        _ = x;
    }
}
