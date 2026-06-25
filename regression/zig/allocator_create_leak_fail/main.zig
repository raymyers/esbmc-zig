fn run(allocator: usize) error{OutOfMemory}!u8 {
    const p = try allocator.create(u8);
    p.* = 11;
    return p.*;
}
