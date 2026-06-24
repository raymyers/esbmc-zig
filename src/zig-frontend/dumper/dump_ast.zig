//! Minimal Zig -> JSON AST dumper for ESBMC's Zig frontend (first milestone).
//!
//! ESBMC shells out to `zig run dump_ast.zig -- <input.zig> <output.json>` and
//! reads the emitted JSON back into the C++ `zig_converter`. Mirrors how the
//! Python frontend shells out to `parser/__main__.py`.
//!
//! Scope is deliberately tiny: a `main` function whose body is a sequence of
//! integer `const`/`var` declarations and `assert(...)` calls over integer
//! arithmetic. We tokenize with `std.zig.Tokenizer` -- the tokenizer is stable
//! across Zig releases, whereas the `std.zig.Ast` node layout churned in 0.15 --
//! and run a small recursive-descent parser over the supported grammar. Broader
//! coverage (control flow, structs, the standard library) is future work and is
//! the point at which a full `std.zig.Ast` traversal becomes worthwhile.
//!
//! Emitted JSON schema:
//!   { "filename": "<name>",
//!     "statements": [
//!       { "kind": "decl",   "name": "<id>", "value": <expr> },
//!       { "kind": "assert", "cond": <expr> } ] }
//! where <expr> is one of:
//!   { "kind": "int",   "value": <i64> }
//!   { "kind": "ident", "name": "<id>" }
//!   { "kind": "binop", "op": "<op>", "lhs": <expr>, "rhs": <expr> }

const std = @import("std");
const Tokenizer = std.zig.Tokenizer;
const Tag = std.zig.Token.Tag;

const Token = struct {
    tag: Tag,
    slice: []const u8,
};

const Parser = struct {
    toks: []const Token,
    pos: usize = 0,
    out: *std.ArrayListUnmanaged(u8),
    gpa: std.mem.Allocator,

    fn peek(p: *Parser) Tag {
        return p.toks[p.pos].tag;
    }

    fn slice(p: *Parser) []const u8 {
        return p.toks[p.pos].slice;
    }

    fn advance(p: *Parser) Token {
        const t = p.toks[p.pos];
        if (p.pos + 1 < p.toks.len) p.pos += 1;
        return t;
    }

    fn expect(p: *Parser, tag: Tag) !Token {
        if (p.peek() != tag) return error.UnexpectedToken;
        return p.advance();
    }

    fn write(p: *Parser, bytes: []const u8) !void {
        try p.out.appendSlice(p.gpa, bytes);
    }

    // expr := cmp
    fn parseExpr(p: *Parser) !void {
        try p.parseCmp();
    }

    // cmp := add ( (== != < <= > >=) add )?
    fn parseCmp(p: *Parser) !void {
        // Buffer the left operand so we can wrap it if an operator follows.
        var left: std.ArrayListUnmanaged(u8) = .empty;
        defer left.deinit(p.gpa);
        try p.captureInto(&left, parseAdd);

        const op: ?[]const u8 = switch (p.peek()) {
            .equal_equal => "==",
            .bang_equal => "!=",
            .angle_bracket_left => "<",
            .angle_bracket_left_equal => "<=",
            .angle_bracket_right => ">",
            .angle_bracket_right_equal => ">=",
            else => null,
        };
        if (op == null) {
            try p.write(left.items);
            return;
        }
        _ = p.advance();
        try p.write("{\"kind\":\"binop\",\"op\":\"");
        try p.write(op.?);
        try p.write("\",\"lhs\":");
        try p.write(left.items);
        try p.write(",\"rhs\":");
        try p.parseAdd();
        try p.write("}");
    }

    // add := mul ( (+ -) mul )*
    fn parseAdd(p: *Parser) anyerror!void {
        try p.parseBinLevel(parseMul, &.{ .{ .tag = .plus, .op = "+" }, .{ .tag = .minus, .op = "-" } });
    }

    // mul := unary ( (* /) unary )*
    fn parseMul(p: *Parser) anyerror!void {
        try p.parseBinLevel(parseUnary, &.{ .{ .tag = .asterisk, .op = "*" }, .{ .tag = .slash, .op = "/" } });
    }

    const OpEntry = struct { tag: Tag, op: []const u8 };

    // Left-associative chain of one precedence level.
    fn parseBinLevel(
        p: *Parser,
        comptime next: fn (*Parser) anyerror!void,
        ops: []const OpEntry,
    ) anyerror!void {
        var acc: std.ArrayListUnmanaged(u8) = .empty;
        defer acc.deinit(p.gpa);
        try p.captureInto(&acc, next);

        while (true) {
            var matched: ?[]const u8 = null;
            for (ops) |e| {
                if (p.peek() == e.tag) {
                    matched = e.op;
                    break;
                }
            }
            if (matched == null) break;
            _ = p.advance();

            var rhs: std.ArrayListUnmanaged(u8) = .empty;
            defer rhs.deinit(p.gpa);
            try p.captureInto(&rhs, next);

            var combined: std.ArrayListUnmanaged(u8) = .empty;
            defer combined.deinit(p.gpa);
            try combined.appendSlice(p.gpa, "{\"kind\":\"binop\",\"op\":\"");
            try combined.appendSlice(p.gpa, matched.?);
            try combined.appendSlice(p.gpa, "\",\"lhs\":");
            try combined.appendSlice(p.gpa, acc.items);
            try combined.appendSlice(p.gpa, ",\"rhs\":");
            try combined.appendSlice(p.gpa, rhs.items);
            try combined.appendSlice(p.gpa, "}");

            acc.clearRetainingCapacity();
            try acc.appendSlice(p.gpa, combined.items);
        }
        try p.write(acc.items);
    }

    // unary := "(" expr ")" | NUMBER | IDENT
    fn parseUnary(p: *Parser) anyerror!void {
        switch (p.peek()) {
            .l_paren => {
                _ = p.advance();
                try p.parseExpr();
                _ = try p.expect(.r_paren);
            },
            .number_literal => {
                const t = p.advance();
                const v = try parseIntLiteral(p.gpa, t.slice);
                var numbuf: [32]u8 = undefined;
                const s = try std.fmt.bufPrint(&numbuf, "{d}", .{v});
                try p.write("{\"kind\":\"int\",\"value\":");
                try p.write(s);
                try p.write("}");
            },
            .identifier => {
                const t = p.advance();
                try p.write("{\"kind\":\"ident\",\"name\":\"");
                try p.write(t.slice);
                try p.write("\"}");
            },
            else => return error.UnexpectedToken,
        }
    }

    // Run `f`, but redirect its output into `dst` instead of the main buffer.
    fn captureInto(
        p: *Parser,
        dst: *std.ArrayListUnmanaged(u8),
        comptime f: fn (*Parser) anyerror!void,
    ) anyerror!void {
        const saved = p.out;
        p.out = dst;
        defer p.out = saved;
        try f(p);
    }
};

fn parseIntLiteral(gpa: std.mem.Allocator, raw: []const u8) !i64 {
    // Strip Zig digit separators ('_') and let parseInt auto-detect 0x/0o/0b.
    var clean: std.ArrayListUnmanaged(u8) = .empty;
    defer clean.deinit(gpa);
    for (raw) |c| {
        if (c != '_') try clean.append(gpa, c);
    }
    return std.fmt.parseInt(i64, clean.items, 0);
}

fn collectTokens(gpa: std.mem.Allocator, source: [:0]const u8) ![]Token {
    var list: std.ArrayListUnmanaged(Token) = .empty;
    var tz = Tokenizer.init(source);
    while (true) {
        const t = tz.next();
        try list.append(gpa, .{ .tag = t.tag, .slice = source[t.loc.start..t.loc.end] });
        if (t.tag == .eof) break;
    }
    return list.toOwnedSlice(gpa);
}

fn dump(gpa: std.mem.Allocator, source: [:0]const u8, filename: []const u8, out: *std.ArrayListUnmanaged(u8)) !void {
    const toks = try collectTokens(gpa, source);
    defer gpa.free(toks);

    var p = Parser{ .toks = toks, .out = out, .gpa = gpa };

    try out.appendSlice(gpa, "{\"filename\":\"");
    try out.appendSlice(gpa, filename);
    try out.appendSlice(gpa, "\",\"statements\":[");

    // Find `fn main` (possibly `pub fn main`) at the top level and parse its body.
    var found_main = false;
    while (p.peek() != .eof) {
        if (p.peek() == .keyword_fn) {
            _ = p.advance(); // fn
            if (p.peek() == .identifier and std.mem.eql(u8, p.slice(), "main")) {
                _ = p.advance(); // main
                // Skip the signature up to the body's '{'.
                while (p.peek() != .l_brace and p.peek() != .eof) _ = p.advance();
                if (p.peek() == .eof) break;
                _ = p.advance(); // {
                try parseBody(&p);
                found_main = true;
                break;
            }
        } else {
            _ = p.advance();
        }
    }

    try out.appendSlice(gpa, "]}");

    if (!found_main) {
        std.debug.print("dump_ast: no `fn main` found in {s}\n", .{filename});
        return error.NoMain;
    }
}

fn parseBody(p: *Parser) !void {
    var first = true;
    while (p.peek() != .r_brace and p.peek() != .eof) {
        const emitted = try parseStatement(p, &first);
        if (!emitted) {
            // Unsupported statement: skip to the next ';' so a single
            // unsupported construct does not abort the whole file.
            while (p.peek() != .semicolon and p.peek() != .r_brace and p.peek() != .eof)
                _ = p.advance();
            if (p.peek() == .semicolon) _ = p.advance();
        }
    }
    if (p.peek() == .r_brace) _ = p.advance();
}

// Returns true if a statement was emitted.
fn parseStatement(p: *Parser, first: *bool) !bool {
    switch (p.peek()) {
        .keyword_const, .keyword_var => {
            _ = p.advance(); // const/var
            const name = try p.expect(.identifier);
            // Optional `: type` -- skip the type tokens.
            if (p.peek() == .colon) {
                _ = p.advance();
                while (p.peek() != .equal and p.peek() != .semicolon and p.peek() != .eof)
                    _ = p.advance();
            }
            _ = try p.expect(.equal);
            if (!first.*) try p.write(",");
            first.* = false;
            try p.write("{\"kind\":\"decl\",\"name\":\"");
            try p.write(name.slice);
            try p.write("\",\"value\":");
            try p.parseExpr();
            try p.write("}");
            _ = try p.expect(.semicolon);
            return true;
        },
        .identifier => {
            // Expression statement -- only `assert(...)` (optionally dotted,
            // e.g. std.debug.assert) is supported in this milestone.
            var last = p.slice();
            _ = p.advance();
            while (p.peek() == .period) {
                _ = p.advance();
                const id = try p.expect(.identifier);
                last = id.slice;
            }
            if (!std.mem.eql(u8, last, "assert")) return false;
            _ = try p.expect(.l_paren);
            if (!first.*) try p.write(",");
            first.* = false;
            try p.write("{\"kind\":\"assert\",\"cond\":");
            try p.parseExpr();
            try p.write("}");
            _ = try p.expect(.r_paren);
            _ = try p.expect(.semicolon);
            return true;
        },
        else => return false,
    }
}

pub fn main() !void {
    var gpa_state = std.heap.GeneralPurposeAllocator(.{}){};
    defer _ = gpa_state.deinit();
    const gpa = gpa_state.allocator();

    const argv = try std.process.argsAlloc(gpa);
    defer std.process.argsFree(gpa, argv);
    if (argv.len != 3) {
        std.debug.print("usage: dump_ast <input.zig> <output.json>\n", .{});
        return error.BadUsage;
    }
    const in_path = argv[1];
    const out_path = argv[2];

    // Read the whole source with a trailing 0 sentinel (Tokenizer wants [:0]u8).
    var in_file = try std.fs.cwd().openFile(in_path, .{});
    defer in_file.close();
    const stat = try in_file.stat();
    const source = try gpa.allocSentinel(u8, stat.size, 0);
    defer gpa.free(source);
    _ = try in_file.readAll(source);

    const basename = std.fs.path.basename(in_path);

    var out: std.ArrayListUnmanaged(u8) = .empty;
    defer out.deinit(gpa);
    try dump(gpa, source, basename, &out);

    var out_file = try std.fs.cwd().createFile(out_path, .{});
    defer out_file.close();
    try out_file.writeAll(out.items);
}
