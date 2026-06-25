fn run(allocator: usize, n: usize) error{OutOfMemory}!u8 {
    if (n > 0 and n <= 16) {
        var s = try allocator.alloc(u8, n);
        s[0] = 7;
        s = try allocator.realloc(s, n + 1);
        const x = s[0];
        allocator.free(s);
        return x;
    }
    return 0;
}
