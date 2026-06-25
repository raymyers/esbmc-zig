#pragma once

#include <util/context.h>
#include <util/std_code.h>
#include <util/std_expr.h>

#include <nlohmann/json.hpp>

#include <map>
#include <string>

// Zig -> IRep2 converter (Milestone 2): top-level functions with typed
// parameters, integer/bool types, control flow (if/while), and a `--function`
// verification harness that calls the entry function with nondeterministic
// arguments. Mirrors the Python frontend's direct IRep2 construction.
class zig_converter
{
public:
  zig_converter(contextt &_context, const nlohmann::json &_ast)
    : context(_context), ast(_ast)
  {
  }

  void convert();

private:
  // Map a Zig type name ("i32", "u8", "usize", "bool", "void") to an ESBMC type.
  typet zig_type(const std::string &name) const;

  // A Zig slice `[]T` is modelled as a fat pointer struct { [*]T ptr; usize len; }.
  typet slice_type(const typet &elem) const;
  typet sentinel_slice_type(const typet &elem, const std::string &sentinel)
    const;
  static bool is_slice(const typet &t);
  static bool is_sentinel_slice(const typet &t);

  // A Zig optional `?T` is modelled as struct { bool has; T val; }.
  typet optional_type(const typet &elem) const;
  static bool is_optional(const typet &t);

  // A Zig error union `E!T` is modelled as struct { bool is_err; T val; }.
  typet error_union_type(const typet &elem) const;
  static bool is_error_union(const typet &t);

  // A Zig `enum` is modelled as a tagged unsignedbv with named values.
  static bool is_enum(const typet &t);

  void convert_function(const nlohmann::json &fn, symbolt &fn_symbol);
  void convert_block(const nlohmann::json &stmts, code_blockt &block);
  // convert_stmt wraps convert_stmt_impl to hoist any slice-bounds assertions
  // queued while converting the statement's expressions to just before it.
  void convert_stmt(const nlohmann::json &stmt, code_blockt &block);
  void convert_stmt_impl(const nlohmann::json &stmt, code_blockt &block);
  // Desugar `for (iterable) |x|` / `for (lo..hi) |i|` into an indexed while.
  void convert_for(const nlohmann::json &stmt, code_blockt &block);
  // Desugar `switch (x) { ... }` into an if-else chain; a missing `else` prong
  // becomes `assert(false)` (non-exhaustive / unhandled-case detection).
  void convert_switch(const nlohmann::json &stmt, code_blockt &block);
  // Expression-position `switch`: lower to a result temp assigned per prong,
  // hoisted (via pending_stmts) before the enclosing statement.
  exprt convert_switch_expr(const nlohmann::json &stmt, const typet *expected);

  // expected, when non-null, is the type the surrounding context wants (used to
  // give integer/bool literals the right width without a redundant cast).
  exprt convert_expr(const nlohmann::json &e, const typet *expected = nullptr);

  // Statement-position call (assert intrinsic or void call).
  void convert_call_stmt(const nlohmann::json &call, code_blockt &block);

  exprt coerce(const exprt &e, const typet &target) const;
  exprt to_bool(const exprt &e) const;
  locationt loc(const nlohmann::json &n) const;

  // Build __ESBMC_main: call the entry function with nondet arguments.
  void build_harness();
  BigInt byte_size(const typet &type) const;
  const symbolt &malloc_symbol() const;
  const symbolt &free_symbol() const;
  const symbolt &realloc_symbol() const;
  const symbolt &memcpy_symbol() const;
  void emit_malloc(
    code_blockt &block,
    const exprt &lhs,
    const exprt &bytes,
    const locationt &location) const;
  void emit_free(
    code_blockt &block,
    const exprt &ptr,
    const locationt &location) const;

  contextt &context;
  const nlohmann::json &ast;
  std::string filename;

  // Current function being converted.
  std::string cur_fn;
  typet cur_ret_type;
  std::map<std::string, const symbolt *> scope;     // var name -> symbol
  std::map<std::string, const symbolt *> functions; // fn name -> symbol
  std::map<std::string, typet> struct_types;        // struct name -> struct_typet
  std::map<std::string, typet> enum_types;          // enum name -> tagged uint
  std::map<std::string, std::map<std::string, long>> enum_values; // name -> {tag:val}
  // Slice fat-pointer struct types, cached by element-type key (built lazily
  // from a const context, hence mutable).
  mutable std::map<std::string, typet> slice_types_;
  mutable std::map<std::string, typet> optional_types_;
  mutable std::map<std::string, typet> error_union_types_;
  // Slice-bounds (`i < len`) checks and `try` early-returns queued during
  // expression conversion and flushed before the enclosing statement.
  std::vector<exprt> pending_asserts_;
  std::vector<codet> pending_stmts_;
  unsigned tmp_counter = 0;
};
