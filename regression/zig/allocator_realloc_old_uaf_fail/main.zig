fn run(allocator: usize, n: usize) error{OutOfMemory}!u8 {
    if (n > 0 and n <= 16) {
        const s = try allocator.alloc(u8, n);
        const old = s;
        const bigger = try allocator.realloc(s, n + 1);
        const x = old[0];
        allocator.free(bigger);
        return x;
    }
    return 0;
}
