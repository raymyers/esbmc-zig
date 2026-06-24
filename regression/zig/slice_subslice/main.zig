fn run(s: []const u8, i: usize, j: usize) void {
    if (i <= j and j <= s.len) {
        const sub = s[i..j];
        assert(sub.len == j - i);
        if (sub.len > 0) {
            const x = sub[0];
            _ = x;
        }
    }
}
