fn run(allocator: usize, n: usize) error{OutOfMemory}!u8 {
    if (n <= 16) {
        const s = try allocator.allocSentinel(u8, n, 0);
        assert(s[s.len] == 0);
        allocator.free(s);
    }
    return 0;
}
