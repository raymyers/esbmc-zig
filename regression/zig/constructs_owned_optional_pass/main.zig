const Owned = struct {
    ptr: usize,

    fn init() Owned {
        return Owned{ .ptr = 0 };
    }
};

fn hasPtr(o: Owned) ?usize {
    if (o.ptr == 0) {
        return null;
    }
    return o.ptr;
}

fn takeOwned(o: Owned) usize {
    return o.ptr;
}

fn run(allocator: std.mem.Allocator, raw: usize) void {
    const zero = Owned.init();
    assert(zero.ptr == 0);

    const o: Owned = .{ .ptr = raw };
    assert(takeOwned(.{ .ptr = o.ptr }) == raw);

    const maybe = hasPtr(o);
    if (maybe) |pp| {
        assert(pp == raw);
        assert(pp != 0);
    } else {
        assert(o.ptr == 0);
    }

    _ = allocator;
}
