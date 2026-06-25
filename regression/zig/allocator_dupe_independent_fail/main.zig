fn run(allocator: usize) error{OutOfMemory}!u8 {
    const s = try allocator.alloc(u8, 2);
    s[0] = 3;
    s[1] = 5;
    const d = try allocator.dupe(u8, s);
    s[0] = 4;
    const x = d[0];
    allocator.free(s);
    allocator.free(d);
    assert(x == 4);
    return x;
}
