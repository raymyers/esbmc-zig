fn run(allocator: usize) error{OutOfMemory}!u8 {
    const s = try allocator.alloc(u8, 2);
    s[0] = 3;
    s[1] = 5;
    const d = try allocator.dupe(u8, s);
    allocator.free(s);
    const x = d[0] + d[1];
    assert(x == 8);
    allocator.free(d);
    return x;
}
