fn get(a: [5]i32, i: u32) i32 {
    if (i < 5) {
        return a[i];
    }
    return 0;
}
