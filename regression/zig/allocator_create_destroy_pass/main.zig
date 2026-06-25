fn run(allocator: usize) error{OutOfMemory}!u8 {
    const p = try allocator.create(u8);
    p.* = 7;
    const x = p.*;
    allocator.destroy(p);
    return x;
}
