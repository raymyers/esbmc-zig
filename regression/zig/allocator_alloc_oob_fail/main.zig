fn run(allocator: usize, n: usize) error{OutOfMemory}!u8 {
    if (n > 0 and n <= 16) {
        const s = try allocator.alloc(u8, n);
        const x = s[n];
        allocator.free(s);
        return x;
    }
    return 0;
}
