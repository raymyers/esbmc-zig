//! Zig -> JSON AST dumper for ESBMC's Zig frontend (Milestone 2).
//!
//! ESBMC runs `zig run dump_ast.zig -- <input.zig> <output.json>` and reads the
//! emitted JSON back into the C++ zig_converter (mirrors the Python frontend).
//!
//! This walks the real parse tree from `std.zig.Ast` (Zig 0.15.2) — robust to
//! the full grammar — and emits the subset the converter currently supports:
//! top-level functions (params + return type + body), typed const/var decls,
//! return / if-else / while / break / continue / expression statements, and an
//! expression grammar of integer & bool literals, identifiers, calls (incl.
//! dotted paths like std.debug.assert), `@builtin(...)` calls, unary ops, and
//! binary ops (checked `+ - *` vs wrapping `+% -% *%`, `/ %`, comparisons,
//! `and`/`or`). Every node carries a 1-based source line for counterexamples.
//!
//! Unsupported constructs are emitted as {"kind":"unsupported","what":...} so
//! the converter can report them precisely rather than the dumper aborting.

const std = @import("std");
const Ast = std.zig.Ast;
const Node = Ast.Node;

// Recursive emit functions need an explicit error set (Zig can't infer it for
// recursion); bufPrint contributes NoSpaceLeft, the buffer contributes OOM.
const Error = error{ OutOfMemory, NoSpaceLeft };

const Dumper = struct {
    tree: Ast,
    gpa: std.mem.Allocator,
    out: *std.ArrayListUnmanaged(u8),

    fn w(d: *Dumper, bytes: []const u8) !void {
        try d.out.appendSlice(d.gpa, bytes);
    }

    fn wJsonStr(d: *Dumper, s: []const u8) !void {
        try d.w("\"");
        for (s) |c| switch (c) {
            '"' => try d.w("\\\""),
            '\\' => try d.w("\\\\"),
            '\n' => try d.w("\\n"),
            else => try d.out.append(d.gpa, c),
        };
        try d.w("\"");
    }

    fn wInt(d: *Dumper, v: i64) !void {
        var buf: [32]u8 = undefined;
        try d.w(try std.fmt.bufPrint(&buf, "{d}", .{v}));
    }

    fn line(d: *Dumper, node: Node.Index) usize {
        const tok = d.tree.firstToken(node);
        return d.tree.tokenLocation(0, tok).line + 1;
    }

    fn wLine(d: *Dumper, node: Node.Index) !void {
        try d.w(",\"line\":");
        try d.wInt(@intCast(d.line(node)));
    }

    fn src(d: *Dumper, node: Node.Index) []const u8 {
        return d.tree.getNodeSource(node);
    }

    // ---- types -------------------------------------------------------------

    fn wTypeOpt(d: *Dumper, opt: Node.OptionalIndex) !void {
        if (opt.unwrap()) |n| {
            try d.wJsonStr(d.src(n));
        } else {
            try d.w("null");
        }
    }

    // ---- expressions -------------------------------------------------------

    // Render a callee as a dotted-path string (identifier or field_access chain).
    fn calleePath(d: *Dumper, node: Node.Index) ![]const u8 {
        return d.src(node); // e.g. "foo" or "std.debug.assert"
    }

    fn emitExpr(d: *Dumper, node: Node.Index) Error!void {
        const tree = d.tree;
        switch (tree.nodeTag(node)) {
            .number_literal => {
                const slice = tree.tokenSlice(tree.nodeMainToken(node));
                const v = parseIntLiteral(d.gpa, slice) catch {
                    try d.w("{\"kind\":\"unsupported\",\"what\":\"number\"}");
                    return;
                };
                try d.w("{\"kind\":\"int\",\"value\":");
                try d.wInt(v);
                try d.w("}");
            },
            .char_literal => {
                const slice = tree.tokenSlice(tree.nodeMainToken(node));
                switch (std.zig.string_literal.parseCharLiteral(slice)) {
                    .success => |cp| {
                        try d.w("{\"kind\":\"int\",\"value\":");
                        try d.wInt(@intCast(cp));
                        try d.w("}");
                    },
                    .failure => try d.w("{\"kind\":\"unsupported\",\"what\":\"char\"}"),
                }
            },
            .identifier => {
                const name = tree.tokenSlice(tree.nodeMainToken(node));
                if (std.mem.eql(u8, name, "true") or std.mem.eql(u8, name, "false")) {
                    try d.w("{\"kind\":\"bool\",\"value\":");
                    try d.w(name);
                    try d.w("}");
                } else if (std.mem.eql(u8, name, "null")) {
                    try d.w("{\"kind\":\"null\"}");
                } else {
                    try d.w("{\"kind\":\"ident\",\"name\":");
                    try d.wJsonStr(name);
                    try d.w("}");
                }
            },
            .grouped_expression => {
                // data: node_and_token (inner expr, rparen)
                try d.emitExpr(tree.nodeData(node).node_and_token[0]);
            },
            .negation => try d.emitUnop(node, "-"),
            .bool_not => try d.emitUnop(node, "!"),
            .address_of => {
                try d.w("{\"kind\":\"addr_of\",\"operand\":");
                try d.emitExpr(tree.nodeData(node).node);
                try d.w("}");
            },
            .deref => {
                try d.w("{\"kind\":\"deref\",\"operand\":");
                try d.emitExpr(tree.nodeData(node).node);
                try d.w("}");
            },
            .add => try d.emitBinop(node, "+"),
            .sub => try d.emitBinop(node, "-"),
            .mul => try d.emitBinop(node, "*"),
            .div => try d.emitBinop(node, "/"),
            .mod => try d.emitBinop(node, "%"),
            .add_wrap => try d.emitBinop(node, "+%"),
            .sub_wrap => try d.emitBinop(node, "-%"),
            .mul_wrap => try d.emitBinop(node, "*%"),
            .equal_equal => try d.emitBinop(node, "=="),
            .bang_equal => try d.emitBinop(node, "!="),
            .less_than => try d.emitBinop(node, "<"),
            .less_or_equal => try d.emitBinop(node, "<="),
            .greater_than => try d.emitBinop(node, ">"),
            .greater_or_equal => try d.emitBinop(node, ">="),
            .bool_and => try d.emitBinop(node, "and"),
            .bool_or => try d.emitBinop(node, "or"),
            .bit_and => try d.emitBinop(node, "&"),
            .bit_or => try d.emitBinop(node, "|"),
            .bit_xor => try d.emitBinop(node, "^"),
            .shl => try d.emitBinop(node, "<<"),
            .shr => try d.emitBinop(node, ">>"),
            .bit_not => try d.emitUnop(node, "~"),
            .unwrap_optional => {
                try d.w("{\"kind\":\"unwrap\",\"operand\":");
                try d.emitExpr(tree.nodeData(node).node_and_token[0]);
                try d.w("}");
            },
            .@"orelse" => {
                const lr = tree.nodeData(node).node_and_node;
                try d.w("{\"kind\":\"orelse\",\"lhs\":");
                try d.emitExpr(lr[0]);
                try d.w(",\"rhs\":");
                try d.emitExpr(lr[1]);
                try d.w("}");
            },
            .@"try" => {
                try d.w("{\"kind\":\"try\",\"operand\":");
                try d.emitExpr(tree.nodeData(node).node);
                try d.w("}");
            },
            .@"catch" => {
                const lr = tree.nodeData(node).node_and_node;
                try d.w("{\"kind\":\"catch\",\"lhs\":");
                try d.emitExpr(lr[0]);
                try d.w(",\"rhs\":");
                try d.emitExpr(lr[1]);
                try d.w("}");
            },
            .error_value => {
                try d.w("{\"kind\":\"error\",\"name\":");
                try d.wJsonStr(tree.tokenSlice(tree.nodeMainToken(node) + 2));
                try d.w("}");
            },
            .unreachable_literal => try d.w("{\"kind\":\"unreachable\"}"),
            .@"comptime" => {
                // `comptime expr` in value position: evaluate the inner
                // expression. Compile-time folding is an over-approximation we
                // leave to symex (nondet over all instantiations is sound).
                try d.emitExpr(tree.nodeData(node).node);
            },
            .enum_literal => {
                try d.w("{\"kind\":\"enum_lit\",\"name\":");
                try d.wJsonStr(tree.tokenSlice(tree.nodeMainToken(node)));
                try d.w("}");
            },
            .@"switch", .switch_comma => try d.emitSwitch(node, tree.fullSwitch(node).?),
            .array_access => {
                const lr = tree.nodeData(node).node_and_node;
                try d.w("{\"kind\":\"index\",\"array\":");
                try d.emitExpr(lr[0]);
                try d.w(",\"index\":");
                try d.emitExpr(lr[1]);
                try d.w("}");
            },
            .slice, .slice_open, .slice_sentinel => {
                const sl = tree.fullSlice(node).?;
                try d.w("{\"kind\":\"slice_expr\",\"sliced\":");
                try d.emitExpr(sl.ast.sliced);
                try d.w(",\"start\":");
                try d.emitExpr(sl.ast.start);
                try d.w(",\"end\":");
                if (sl.ast.end.unwrap()) |en| {
                    try d.emitExpr(en);
                } else {
                    try d.w("null");
                }
                try d.w("}");
            },
            .field_access => {
                const nt = tree.nodeData(node).node_and_token;
                try d.w("{\"kind\":\"field\",\"object\":");
                try d.emitExpr(nt[0]);
                try d.w(",\"field\":");
                try d.wJsonStr(tree.tokenSlice(nt[1]));
                try d.w("}");
            },
            .array_init,
            .array_init_comma,
            .array_init_one,
            .array_init_one_comma,
            .array_init_dot,
            .array_init_dot_comma,
            .array_init_dot_two,
            .array_init_dot_two_comma,
            => {
                var abuf: [2]Node.Index = undefined;
                const ai = tree.fullArrayInit(&abuf, node).?;
                try d.w("{\"kind\":\"array_lit\",\"type\":");
                if (ai.ast.type_expr.unwrap()) |te| {
                    try d.wJsonStr(d.src(te));
                } else {
                    try d.w("null");
                }
                try d.w(",\"elements\":[");
                for (ai.ast.elements, 0..) |el, i| {
                    if (i != 0) try d.w(",");
                    try d.emitExpr(el);
                }
                try d.w("]}");
            },
            .struct_init,
            .struct_init_comma,
            .struct_init_one,
            .struct_init_one_comma,
            .struct_init_dot,
            .struct_init_dot_comma,
            .struct_init_dot_two,
            .struct_init_dot_two_comma,
            => {
                var sbuf: [2]Node.Index = undefined;
                const si = tree.fullStructInit(&sbuf, node).?;
                try d.w("{\"kind\":\"struct_lit\",\"type\":");
                if (si.ast.type_expr.unwrap()) |te| {
                    try d.wJsonStr(d.src(te));
                } else {
                    try d.w("null");
                }
                try d.w(",\"fields\":[");
                for (si.ast.fields, 0..) |f, i| {
                    if (i != 0) try d.w(",");
                    // `.name = value`: the field-name identifier sits two tokens
                    // before the value expression (`.` `name` `=`).
                    const name_tok = tree.firstToken(f) - 2;
                    try d.w("{\"name\":");
                    try d.wJsonStr(tree.tokenSlice(name_tok));
                    try d.w(",\"value\":");
                    try d.emitExpr(f);
                    try d.w("}");
                }
                try d.w("]}");
            },
            .call, .call_comma, .call_one, .call_one_comma => {
                var buf: [1]Node.Index = undefined;
                const c = tree.fullCall(&buf, node).?;
                try d.w("{\"kind\":\"call\",\"callee\":");
                try d.wJsonStr(try d.calleePath(c.ast.fn_expr));
                try d.w(",\"args\":[");
                for (c.ast.params, 0..) |arg, i| {
                    if (i != 0) try d.w(",");
                    try d.emitExpr(arg);
                }
                try d.w("]}");
            },
            .builtin_call, .builtin_call_comma, .builtin_call_two, .builtin_call_two_comma => {
                const name = tree.tokenSlice(tree.nodeMainToken(node));
                try d.w("{\"kind\":\"builtin\",\"name\":");
                try d.wJsonStr(name);
                try d.w(",\"args\":[");
                var buf: [2]Node.Index = undefined;
                const args = tree.builtinCallParams(&buf, node) orelse &[_]Node.Index{};
                for (args, 0..) |arg, i| {
                    if (i != 0) try d.w(",");
                    try d.emitExpr(arg);
                }
                try d.w("]}");
            },
            else => {
                try d.w("{\"kind\":\"unsupported\",\"what\":");
                try d.wJsonStr(@tagName(tree.nodeTag(node)));
                try d.w("}");
            },
        }
    }

    fn emitBinop(d: *Dumper, node: Node.Index, op: []const u8) !void {
        const lr = d.tree.nodeData(node).node_and_node;
        try d.w("{\"kind\":\"binop\",\"op\":");
        try d.wJsonStr(op);
        try d.w(",\"lhs\":");
        try d.emitExpr(lr[0]);
        try d.w(",\"rhs\":");
        try d.emitExpr(lr[1]);
        try d.w("}");
    }

    fn emitUnop(d: *Dumper, node: Node.Index, op: []const u8) !void {
        try d.w("{\"kind\":\"unop\",\"op\":");
        try d.wJsonStr(op);
        try d.w(",\"operand\":");
        try d.emitExpr(d.tree.nodeData(node).node);
        try d.w("}");
    }

    // ---- statements --------------------------------------------------------

    fn emitBlock(d: *Dumper, node: Node.Index) !void {
        var buf: [2]Node.Index = undefined;
        const stmts = d.tree.blockStatements(&buf, node) orelse &[_]Node.Index{};
        try d.w("[");
        for (stmts, 0..) |s, i| {
            if (i != 0) try d.w(",");
            try d.emitStmt(s);
        }
        try d.w("]");
    }

    // A statement may itself be a block (e.g. the then-branch of an if).
    fn emitStmtOrBlock(d: *Dumper, node: Node.Index) !void {
        switch (d.tree.nodeTag(node)) {
            .block, .block_semicolon, .block_two, .block_two_semicolon => try d.emitBlock(node),
            else => {
                try d.w("[");
                try d.emitStmt(node);
                try d.w("]");
            },
        }
    }

    // A switch is an expression in Zig; emitted the same in statement and value
    // position. Each case has either a `value` (expression prong, possibly a
    // single-statement block) or block body; the converter reads the value from
    // its single expression statement for expression-position switch.
    fn emitSwitch(d: *Dumper, node: Node.Index, sw: Ast.full.Switch) Error!void {
        const tree = d.tree;
        try d.w("{\"kind\":\"switch\",\"cond\":");
        try d.emitExpr(sw.ast.condition);
        try d.w(",\"cases\":[");
        for (sw.ast.cases, 0..) |case_node, ci| {
            if (ci != 0) try d.w(",");
            const sc = tree.fullSwitchCase(case_node).?;
            try d.w("{\"values\":[");
            for (sc.ast.values, 0..) |val, vi| {
                if (vi != 0) try d.w(",");
                if (tree.nodeTag(val) == .switch_range) {
                    const r = tree.nodeData(val).node_and_node;
                    try d.w("{\"range\":{\"low\":");
                    try d.emitExpr(r[0]);
                    try d.w(",\"high\":");
                    try d.emitExpr(r[1]);
                    try d.w("}}");
                } else {
                    try d.w("{\"value\":");
                    try d.emitExpr(val);
                    try d.w("}");
                }
            }
            try d.w("],\"body\":");
            try d.emitStmtOrBlock(sc.ast.target_expr);
            try d.w("}");
        }
        try d.w("]");
        try d.wLine(node);
        try d.w("}");
    }

    fn emitStmt(d: *Dumper, node: Node.Index) Error!void {
        const tree = d.tree;
        // const/var declaration
        if (tree.fullVarDecl(node)) |vd| {
            const name = tree.tokenSlice(vd.ast.mut_token + 1);
            const mutable = std.mem.eql(u8, tree.tokenSlice(vd.ast.mut_token), "var");
            try d.w("{\"kind\":\"decl\",\"name\":");
            try d.wJsonStr(name);
            try d.w(",\"mutable\":");
            try d.w(if (mutable) "true" else "false");
            try d.w(",\"type\":");
            try d.wTypeOpt(vd.ast.type_node);
            try d.w(",\"value\":");
            if (vd.ast.init_node.unwrap()) |init| {
                try d.emitExpr(init);
            } else {
                try d.w("null");
            }
            try d.wLine(node);
            try d.w("}");
            return;
        }
        if (tree.fullIf(node)) |iff| {
            try d.w("{\"kind\":\"if\",\"cond\":");
            try d.emitExpr(iff.ast.cond_expr);
            try d.w(",\"capture\":");
            if (iff.payload_token) |payload_token| {
                const ident = payload_token + @intFromBool(tree.tokenTag(payload_token) == .asterisk);
                try d.wJsonStr(tree.tokenSlice(ident));
            } else {
                try d.w("null");
            }
            try d.w(",\"then\":");
            try d.emitStmtOrBlock(iff.ast.then_expr);
            try d.w(",\"else\":");
            if (iff.ast.else_expr.unwrap()) |els| {
                try d.emitStmtOrBlock(els);
            } else {
                try d.w("null");
            }
            try d.wLine(node);
            try d.w("}");
            return;
        }
        if (tree.fullWhile(node)) |wh| {
            try d.w("{\"kind\":\"while\",\"cond\":");
            try d.emitExpr(wh.ast.cond_expr);
            try d.w(",\"body\":");
            try d.emitStmtOrBlock(wh.ast.then_expr);
            try d.wLine(node);
            try d.w("}");
            return;
        }
        if (tree.fullSwitch(node)) |sw| {
            try d.emitSwitch(node, sw);
            return;
        }
        if (tree.fullFor(node)) |fr| {
            try d.w("{\"kind\":\"for\",\"inputs\":[");
            for (fr.ast.inputs, 0..) |inp, i| {
                if (i != 0) try d.w(",");
                if (tree.nodeTag(inp) == .for_range) {
                    const r = tree.nodeData(inp).node_and_opt_node;
                    try d.w("{\"range\":{\"start\":");
                    try d.emitExpr(r[0]);
                    try d.w(",\"end\":");
                    if (r[1].unwrap()) |hi| {
                        try d.emitExpr(hi);
                    } else {
                        try d.w("null");
                    }
                    try d.w("}}");
                } else {
                    try d.w("{\"iter\":");
                    try d.emitExpr(inp);
                    try d.w("}");
                }
            }
            try d.w("],\"captures\":[");
            var tok = fr.payload_token;
            for (fr.ast.inputs, 0..) |_, i| {
                if (i != 0) try d.w(",");
                if (tree.tokenTag(tok) == .asterisk) tok += 1; // by-ref
                try d.wJsonStr(tree.tokenSlice(tok));
                tok += 1;
                if (tree.tokenTag(tok) == .comma) tok += 1;
            }
            try d.w("],\"body\":");
            try d.emitStmtOrBlock(fr.ast.then_expr);
            try d.wLine(node);
            try d.w("}");
            return;
        }
        switch (tree.nodeTag(node)) {
            .@"return" => {
                try d.w("{\"kind\":\"return\",\"value\":");
                if (tree.nodeData(node).opt_node.unwrap()) |v| {
                    try d.emitExpr(v);
                } else {
                    try d.w("null");
                }
                try d.wLine(node);
                try d.w("}");
            },
            .@"break" => {
                try d.w("{\"kind\":\"break\"");
                try d.wLine(node);
                try d.w("}");
            },
            .@"continue" => {
                try d.w("{\"kind\":\"continue\"");
                try d.wLine(node);
                try d.w("}");
            },
            .assign => {
                const lr = tree.nodeData(node).node_and_node;
                try d.w("{\"kind\":\"assign\",\"target\":");
                try d.emitExpr(lr[0]);
                try d.w(",\"value\":");
                try d.emitExpr(lr[1]);
                try d.wLine(node);
                try d.w("}");
            },
            .block, .block_semicolon, .block_two, .block_two_semicolon => {
                try d.w("{\"kind\":\"block\",\"body\":");
                try d.emitBlock(node);
                try d.wLine(node);
                try d.w("}");
            },
            else => {
                // Expression statement (e.g. a call like std.debug.assert(...)).
                try d.w("{\"kind\":\"expr\",\"value\":");
                try d.emitExpr(node);
                try d.wLine(node);
                try d.w("}");
            },
        }
    }

    // ---- functions ---------------------------------------------------------

    // `const Name = struct {...};` / `enum {...}` -> a named type definition.
    fn emitTypeDecl(d: *Dumper, name: []const u8, cd: Ast.full.ContainerDecl) !void {
        const kw = d.tree.tokenSlice(cd.ast.main_token);
        const is_enum = std.mem.eql(u8, kw, "enum");
        try d.w("{\"name\":");
        try d.wJsonStr(name);
        try d.w(if (is_enum) ",\"kind\":\"enum\",\"values\":[" else ",\"kind\":\"struct\",\"fields\":[");
        var first = true;
        for (cd.ast.members) |m| {
            const cf = d.tree.fullContainerField(m) orelse continue;
            if (!first) try d.w(",");
            first = false;
            if (is_enum) {
                try d.wJsonStr(d.tree.tokenSlice(cf.ast.main_token));
            } else {
                try d.w("{\"name\":");
                try d.wJsonStr(d.tree.tokenSlice(cf.ast.main_token));
                try d.w(",\"type\":");
                if (cf.ast.type_expr.unwrap()) |te| {
                    try d.wJsonStr(d.src(te));
                } else {
                    try d.w("null");
                }
                try d.w("}");
            }
        }
        try d.w("]}");
    }

    fn emitFn(d: *Dumper, fn_decl: Node.Index) !void {
        const tree = d.tree;
        const proto_and_body = tree.nodeData(fn_decl).node_and_node;
        const proto = proto_and_body[0];
        const body = proto_and_body[1];

        var buf: [1]Node.Index = undefined;
        const fp = tree.fullFnProto(&buf, proto).?;

        try d.w("{\"name\":");
        try d.wJsonStr(if (fp.name_token) |t| tree.tokenSlice(t) else "");
        try d.w(",\"line\":");
        try d.wInt(@intCast(d.line(fn_decl)));
        try d.w(",\"params\":[");
        var it = fp.iterate(&tree);
        var first = true;
        while (it.next()) |param| {
            if (!first) try d.w(",");
            first = false;
            try d.w("{\"name\":");
            try d.wJsonStr(if (param.name_token) |t| tree.tokenSlice(t) else "");
            try d.w(",\"type\":");
            if (param.type_expr) |te| {
                try d.wJsonStr(d.src(te));
            } else {
                try d.w("null");
            }
            try d.w("}");
        }
        try d.w("],\"return_type\":");
        try d.wTypeOpt(fp.ast.return_type);
        try d.w(",\"body\":");
        try d.emitBlock(body);
        try d.w("}");
    }
};

fn parseIntLiteral(gpa: std.mem.Allocator, raw: []const u8) !i64 {
    var clean: std.ArrayListUnmanaged(u8) = .empty;
    defer clean.deinit(gpa);
    for (raw) |c| {
        if (c != '_') try clean.append(gpa, c);
    }
    return std.fmt.parseInt(i64, clean.items, 0);
}

fn dump(gpa: std.mem.Allocator, tree: Ast, filename: []const u8, out: *std.ArrayListUnmanaged(u8)) !void {
    var d = Dumper{ .tree = tree, .gpa = gpa, .out = out };
    try d.w("{\"filename\":");
    try d.wJsonStr(filename);

    // Named struct types: `const Name = struct { ... };` at the top level.
    try d.w(",\"types\":[");
    var first_ty = true;
    for (tree.rootDecls()) |decl| {
        const vd = tree.fullVarDecl(decl) orelse continue;
        const init = vd.ast.init_node.unwrap() orelse continue;
        var cbuf: [2]Node.Index = undefined;
        const cd = tree.fullContainerDecl(&cbuf, init) orelse continue;
        const kw = tree.tokenSlice(cd.ast.main_token);
        if (!std.mem.eql(u8, kw, "struct") and !std.mem.eql(u8, kw, "enum")) continue;
        if (!first_ty) try d.w(",");
        first_ty = false;
        try d.emitTypeDecl(tree.tokenSlice(vd.ast.mut_token + 1), cd);
    }

    try d.w("],\"functions\":[");
    var first = true;
    for (tree.rootDecls()) |decl| {
        if (tree.nodeTag(decl) == .fn_decl) {
            if (!first) try d.w(",");
            first = false;
            try d.emitFn(decl);
        }
    }
    try d.w("]}");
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

    var in_file = try std.fs.cwd().openFile(argv[1], .{});
    defer in_file.close();
    const stat = try in_file.stat();
    const source = try gpa.allocSentinel(u8, stat.size, 0);
    defer gpa.free(source);
    _ = try in_file.readAll(source);

    var tree = try Ast.parse(gpa, source, .zig);
    defer tree.deinit(gpa);
    if (tree.errors.len != 0) {
        std.debug.print("dump_ast: {s} has parse errors\n", .{argv[1]});
        return error.ParseError;
    }

    var out: std.ArrayListUnmanaged(u8) = .empty;
    defer out.deinit(gpa);
    try dump(gpa, tree, std.fs.path.basename(argv[1]), &out);

    var out_file = try std.fs.cwd().createFile(argv[2], .{});
    defer out_file.close();
    try out_file.writeAll(out.items);
}
