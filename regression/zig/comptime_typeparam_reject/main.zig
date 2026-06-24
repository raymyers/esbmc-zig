// A `comptime T: type` generic parameter cannot be verified without picking a
// concrete instantiation; the frontend rejects it with a clear diagnostic
// instead of mis-modelling the type parameter.
fn typeSize(comptime T: type) usize {
    return @sizeOf(T);
}
fn run() void {
    const s = typeSize(u8);
    assert(s == 1);
}
