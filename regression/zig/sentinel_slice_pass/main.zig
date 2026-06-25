fn run(s: [:0]u8) u8 {
    assert(s[s.len] == 0);
    return s[s.len];
}
