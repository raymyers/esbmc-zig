fn classify(x: i32) i32 {
    if (x > 0) {
        return 1;
    } else {
        return 0;
    }
}
fn main(x: i32) void {
    const r = classify(x);
    assert(r == 0 or r == 1);
}
