fn run(allocator: usize, s: []u8) void {
    allocator.free(s);
    allocator.free(s);
}
