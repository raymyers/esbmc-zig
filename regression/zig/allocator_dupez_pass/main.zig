fn run(allocator: usize, n: usize) error{OutOfMemory}!u8 {
    if (n > 0 and n <= 16) {
        const s = try allocator.alloc(u8, n);
        const d = try allocator.dupeZ(u8, s);
        allocator.free(s);
        assert(d[d.len] == 0);
        allocator.free(d);
    }
    return 0;
}
