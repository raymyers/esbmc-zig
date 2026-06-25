fn run(allocator: usize) error{OutOfMemory}!u8 {
    const p = try allocator.create(u8);
    allocator.destroy(p);
    const x = p.*;
    return x;
}
