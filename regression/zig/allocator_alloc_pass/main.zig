fn run(allocator: usize, n: usize) error{OutOfMemory}!u8 {
    if (n <= 16) {
        const s = try allocator.alloc(u8, n);
        allocator.free(s);
    }
    return 0;
}
