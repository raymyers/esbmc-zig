fn f(s: []const u8, i: usize) u8 {
    if (i >= s.len) return 0;
    var len: usize = 1;
    if (s[i] > 0x80) len = 2;
    if (i + len > s.len) return 0;
    return s[i + len - 1];
}
