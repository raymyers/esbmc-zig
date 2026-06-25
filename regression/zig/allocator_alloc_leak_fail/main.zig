fn run(allocator: usize) error{OutOfMemory}!u8 {
    const s = try allocator.alloc(u8, 2);
    s[0] = 9;
    return s[0];
}
