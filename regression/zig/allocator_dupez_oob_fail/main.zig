fn run(allocator: usize, n: usize) error{OutOfMemory}!u8 {
    if (n <= 16) {
        const s = try allocator.alloc(u8, n);
        const d = try allocator.dupeZ(u8, s);
        const x = d[d.len + 1];
        allocator.free(s);
        allocator.free(d);
        return x;
    }
    return 0;
}
