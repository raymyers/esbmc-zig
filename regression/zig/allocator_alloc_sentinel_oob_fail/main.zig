fn run(allocator: usize, n: usize) error{OutOfMemory}!u8 {
    if (n <= 16) {
        const s = try allocator.allocSentinel(u8, n, 0);
        const x = s[s.len + 1];
        allocator.free(s);
        return x;
    }
    return 0;
}
