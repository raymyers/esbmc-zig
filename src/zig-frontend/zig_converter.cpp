#include <zig-frontend/zig_converter.h>

#include <util/arith_tools.h>
#include <util/c_types.h>
#include <util/config.h>
#include <util/expr_util.h>
#include <util/migrate.h>
#include <util/mp_arith.h>
#include <util/namespace.h>
#include <util/std_types.h>
#include <util/type_byte_size.h>

#include <cctype>
#include <stdexcept>

using json = nlohmann::json;

locationt zig_converter::loc(const json &n) const
{
  locationt l;
  l.set_file(filename);
  if (n.contains("line") && n["line"].is_number())
    l.set_line(n["line"].get<unsigned>());
  return l;
}

// Trim leading/trailing ASCII whitespace.
static std::string trim(const std::string &s)
{
  size_t b = 0, e = s.size();
  while (b < e && isspace(static_cast<unsigned char>(s[b])))
    ++b;
  while (e > b && isspace(static_cast<unsigned char>(s[e - 1])))
    --e;
  return s.substr(b, e - b);
}

static bool has_suffix(const std::string &s, const std::string &suffix)
{
  return s.size() >= suffix.size() &&
         s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

static std::string type_cache_key(const typet &type)
{
  if (type.is_struct())
    return type.get("tag").as_string();
  if (type.is_pointer())
    return "ptr:" + type_cache_key(type.subtype());
  return type.id_string() + ":" + type.get("width").as_string();
}

static std::string callee_prefix(const std::string &callee)
{
  const size_t dot = callee.rfind('.');
  return dot == std::string::npos ? std::string() : callee.substr(0, dot);
}

static void add_global_static_variable(
  contextt &ctx,
  const typet &type,
  const std::string &name)
{
  const std::string id = "c:@" + name;
  if (ctx.find_symbol(id))
    return;

  symbolt symbol;
  symbol.mode = "C";
  symbol.set_type(type);
  symbol.name = name;
  symbol.id = id;
  symbol.lvalue = true;
  symbol.static_lifetime = true;
  symbol.is_extern = false;
  symbol.file_local = false;

  exprt value = gen_zero(type, true);
  value.zero_initializer(true);
  symbol.set_value(std::move(value));

  ctx.move_symbol_to_context(symbol);
}

typet zig_converter::zig_type(const std::string &name) const
{
  if (name == "bool")
    return bool_type();
  if (name == "void")
    return empty_typet();
  if (name == "std.mem.Allocator")
    return unsignedbv_typet(config.ansi_c.pointer_width());
  // A `comptime T: type` parameter: generic functions need monomorphization,
  // which the nondet harness cannot do (it would have to pick a concrete type).
  if (name == "type")
    throw std::runtime_error(
      "comptime `type` parameter not supported: generic functions require "
      "monomorphization — verify a concrete instantiation instead");
  if (!name.empty() && name[0] == '?') // optional `?T`
    return optional_type(zig_type(trim(name.substr(1))));
  // error union `E!T` / `!T` (the payload type is what follows the first `!`).
  {
    size_t bang = name.find('!');
    if (bang != std::string::npos)
      return error_union_type(zig_type(trim(name.substr(bang + 1))));
  }
  {
    auto it = enum_types.find(name);
    if (it != enum_types.end())
      return it->second;
  }
  {
    auto it = struct_types.find(name);
    if (it != struct_types.end())
      return it->second;
  }
  // Single-item pointer `*T` / `*const T`.
  if (!name.empty() && name[0] == '*')
  {
    std::string rest = trim(name.substr(1));
    if (rest.rfind("const ", 0) == 0)
      rest = trim(rest.substr(6));
    return pointer_typet(zig_type(rest));
  }
  // `[]T` slice, `[*]T` many-item pointer, or `[N]T` fixed-size array.
  if (!name.empty() && name[0] == '[')
  {
    size_t close = name.find(']');
    if (close != std::string::npos)
    {
      const std::string n = trim(name.substr(1, close - 1));
      std::string elem = trim(name.substr(close + 1));
      if (elem.rfind("const ", 0) == 0) // `[]const T` / `[*]const T`
        elem = trim(elem.substr(6));

      if (n.empty()) // []T : slice (fat pointer)
        return slice_type(zig_type(elem));
      if (n.size() > 1 && n[0] == ':') // [:S]T : sentinel slice
        return sentinel_slice_type(zig_type(elem), trim(n.substr(1)));
      if (n == "*") // [*]T : many-item pointer
        return pointer_typet(zig_type(elem));

      bool digits = true;
      for (char c : n)
        if (!isdigit(static_cast<unsigned char>(c)))
          digits = false;
      if (digits)
      {
        unsigned size = std::stoul(n);
        return array_typet(
          zig_type(elem), from_integer(BigInt(size), size_type()));
      }
    }
    throw std::runtime_error("unsupported Zig array type: " + name);
  }
  // usize/isize are pointer-width (64-bit in this build).
  if (name == "usize")
    return unsignedbv_typet(config.ansi_c.pointer_width());
  if (name == "isize")
    return signedbv_typet(config.ansi_c.pointer_width());
  // iN / uN integer types (i8, u32, i128, ...).
  if ((name[0] == 'i' || name[0] == 'u') && name.size() > 1)
  {
    bool all_digits = true;
    for (size_t i = 1; i < name.size(); ++i)
      if (!isdigit(static_cast<unsigned char>(name[i])))
        all_digits = false;
    if (all_digits)
    {
      unsigned width = std::stoul(name.substr(1));
      return name[0] == 'i' ? typet(signedbv_typet(width))
                            : typet(unsignedbv_typet(width));
    }
  }
  throw std::runtime_error("unsupported Zig type: " + name);
}

bool zig_converter::is_slice(const typet &t)
{
  return t.is_struct() &&
         to_struct_type(t).get("tag").as_string().rfind("zig_slice", 0) == 0;
}

bool zig_converter::is_sentinel_slice(const typet &t)
{
  return t.is_struct() && to_struct_type(t).get("tag").as_string().rfind(
                            "zig_slice_sentinel_", 0) == 0;
}

BigInt zig_converter::byte_size(const typet &type) const
{
  namespacet ns(context);
  return type_byte_size(migrate_type(type), &ns);
}

const symbolt &zig_converter::malloc_symbol() const
{
  const symbolt *sym = context.find_symbol("c:@F@malloc");
  if (sym)
    return *sym;

  code_typet malloc_type;
  malloc_type.return_type() = pointer_typet(empty_typet());
  code_typet::argumentt size_arg;
  size_arg.type() = size_type();
  size_arg.cmt_base_name("size");
  malloc_type.arguments().push_back(size_arg);

  symbolt malloc_sym;
  malloc_sym.mode = "C";
  malloc_sym.id = "c:@F@malloc";
  malloc_sym.name = "malloc";
  malloc_sym.set_type(malloc_type);
  malloc_sym.is_extern = true;
  malloc_sym.lvalue = true;
  malloc_sym.file_local = false;
  malloc_sym.static_lifetime = true;

  sym = context.move_symbol_to_context(malloc_sym);
  return *sym;
}

const symbolt &zig_converter::free_symbol() const
{
  const symbolt *sym = context.find_symbol("c:@F@free");
  if (sym)
    return *sym;

  code_typet free_type;
  free_type.return_type() = empty_typet();
  code_typet::argumentt ptr_arg;
  ptr_arg.type() = pointer_typet(empty_typet());
  ptr_arg.cmt_base_name("ptr");
  free_type.arguments().push_back(ptr_arg);

  symbolt free_sym;
  free_sym.mode = "C";
  free_sym.id = "c:@F@free";
  free_sym.name = "free";
  free_sym.set_type(free_type);
  free_sym.is_extern = true;
  free_sym.lvalue = true;
  free_sym.file_local = false;
  free_sym.static_lifetime = true;

  sym = context.move_symbol_to_context(free_sym);
  return *sym;
}

const symbolt &zig_converter::realloc_symbol() const
{
  const symbolt *sym = context.find_symbol("c:@F@realloc");
  if (sym)
    return *sym;

  code_typet realloc_type;
  realloc_type.return_type() = pointer_typet(empty_typet());
  code_typet::argumentt ptr_arg;
  ptr_arg.type() = pointer_typet(empty_typet());
  ptr_arg.cmt_base_name("ptr");
  realloc_type.arguments().push_back(ptr_arg);
  code_typet::argumentt size_arg;
  size_arg.type() = size_type();
  size_arg.cmt_base_name("size");
  realloc_type.arguments().push_back(size_arg);

  symbolt realloc_sym;
  realloc_sym.mode = "C";
  realloc_sym.id = "c:@F@realloc";
  realloc_sym.name = "realloc";
  realloc_sym.set_type(realloc_type);
  realloc_sym.is_extern = true;
  realloc_sym.lvalue = true;
  realloc_sym.file_local = false;
  realloc_sym.static_lifetime = true;

  sym = context.move_symbol_to_context(realloc_sym);
  return *sym;
}

const symbolt &zig_converter::memcpy_symbol() const
{
  const symbolt *sym = context.find_symbol("c:@F@memcpy");
  if (sym)
    return *sym;

  code_typet memcpy_type;
  memcpy_type.return_type() = pointer_typet(empty_typet());
  code_typet::argumentt dst_arg;
  dst_arg.type() = pointer_typet(empty_typet());
  dst_arg.cmt_base_name("dst");
  memcpy_type.arguments().push_back(dst_arg);
  code_typet::argumentt src_arg;
  src_arg.type() = pointer_typet(empty_typet());
  src_arg.cmt_base_name("src");
  memcpy_type.arguments().push_back(src_arg);
  code_typet::argumentt size_arg;
  size_arg.type() = size_type();
  size_arg.cmt_base_name("size");
  memcpy_type.arguments().push_back(size_arg);

  symbolt memcpy_sym;
  memcpy_sym.mode = "C";
  memcpy_sym.id = "c:@F@memcpy";
  memcpy_sym.name = "memcpy";
  memcpy_sym.set_type(memcpy_type);
  memcpy_sym.is_extern = true;
  memcpy_sym.lvalue = true;
  memcpy_sym.file_local = false;
  memcpy_sym.static_lifetime = true;

  sym = context.move_symbol_to_context(memcpy_sym);
  return *sym;
}

void zig_converter::emit_malloc(
  code_blockt &block,
  const exprt &lhs,
  const exprt &bytes,
  const locationt &location) const
{
  code_function_callt call;
  call.lhs() = lhs;
  call.function() = symbol_expr(malloc_symbol());
  call.arguments().push_back(coerce(bytes, size_type()));
  call.location() = location;
  block.move_to_operands(call);
}

void zig_converter::emit_free(
  code_blockt &block,
  const exprt &ptr,
  const locationt &location) const
{
  code_function_callt call;
  call.function() = symbol_expr(free_symbol());
  call.arguments().push_back(coerce(ptr, pointer_typet(empty_typet())));
  call.location() = location;
  block.move_to_operands(call);
}

typet zig_converter::slice_type(const typet &elem) const
{
  const std::string key =
    elem.id_string() + ":" + elem.get("width").as_string();
  auto it = slice_types_.find(key);
  if (it != slice_types_.end())
    return it->second;

  struct_typet st;
  st.set("tag", "zig_slice_" + key);
  struct_typet::componentt ptr("ptr", pointer_typet(elem));
  ptr.set_base_name("ptr");
  ptr.set_pretty_name("ptr");
  st.components().push_back(ptr);
  struct_typet::componentt len("len", size_type());
  len.set_base_name("len");
  len.set_pretty_name("len");
  st.components().push_back(len);

  slice_types_[key] = st;
  return st;
}

typet zig_converter::sentinel_slice_type(
  const typet &elem,
  const std::string &sentinel) const
{
  if (sentinel.empty())
    throw std::runtime_error("sentinel slice expects a sentinel value");

  const std::string key = "sentinel_" + sentinel + "_" + elem.id_string() +
                          ":" + elem.get("width").as_string();
  auto it = slice_types_.find(key);
  if (it != slice_types_.end())
    return it->second;

  struct_typet st;
  st.set("tag", "zig_slice_sentinel_" + key);
  st.set("#sentinel", sentinel);
  struct_typet::componentt ptr("ptr", pointer_typet(elem));
  ptr.set_base_name("ptr");
  ptr.set_pretty_name("ptr");
  st.components().push_back(ptr);
  struct_typet::componentt len("len", size_type());
  len.set_base_name("len");
  len.set_pretty_name("len");
  st.components().push_back(len);

  slice_types_[key] = st;
  return st;
}

bool zig_converter::is_optional(const typet &t)
{
  return t.is_struct() &&
         to_struct_type(t).get("tag").as_string().rfind("zig_opt", 0) == 0;
}

typet zig_converter::optional_type(const typet &elem) const
{
  const std::string key =
    elem.id_string() + ":" + elem.get("width").as_string();
  auto it = optional_types_.find(key);
  if (it != optional_types_.end())
    return it->second;

  struct_typet st;
  st.set("tag", "zig_opt_" + key);
  struct_typet::componentt has("has", bool_type());
  has.set_base_name("has");
  has.set_pretty_name("has");
  st.components().push_back(has);
  struct_typet::componentt val("val", elem);
  val.set_base_name("val");
  val.set_pretty_name("val");
  st.components().push_back(val);

  optional_types_[key] = st;
  return st;
}

bool zig_converter::is_error_union(const typet &t)
{
  return t.is_struct() &&
         to_struct_type(t).get("tag").as_string().rfind("zig_erru", 0) == 0;
}

bool zig_converter::is_enum(const typet &t)
{
  return t.is_unsignedbv() && t.get("tag").as_string().rfind("enum:", 0) == 0;
}

typet zig_converter::error_union_type(const typet &elem) const
{
  const std::string key = type_cache_key(elem);
  auto it = error_union_types_.find(key);
  if (it != error_union_types_.end())
    return it->second;

  struct_typet st;
  st.set("tag", "zig_erru_" + key);
  struct_typet::componentt is_err("is_err", bool_type());
  is_err.set_base_name("is_err");
  is_err.set_pretty_name("is_err");
  st.components().push_back(is_err);
  struct_typet::componentt val("val", elem);
  val.set_base_name("val");
  val.set_pretty_name("val");
  st.components().push_back(val);

  error_union_types_[key] = st;
  return st;
}

exprt zig_converter::coerce(const exprt &e, const typet &target) const
{
  if (e.type() == target)
    return e;
  // Wrap a plain value into a present optional / a success error-union.
  if (is_optional(target) && !is_optional(e.type()))
  {
    const typet vt = to_struct_type(target).get_component("val").type();
    struct_exprt some(target);
    some.operands().push_back(gen_boolean(true));
    some.operands().push_back(coerce(e, vt));
    return some;
  }
  if (is_error_union(target) && !is_error_union(e.type()))
  {
    const typet vt = to_struct_type(target).get_component("val").type();
    struct_exprt ok(target);
    ok.operands().push_back(gen_boolean(false));
    ok.operands().push_back(coerce(e, vt));
    return ok;
  }
  return typecast_exprt(e, target);
}

exprt zig_converter::to_bool(const exprt &e) const
{
  if (e.type().is_bool())
    return e;
  return binary_relation_exprt(
    e, "notequal", from_integer(BigInt(0), e.type()));
}

void zig_converter::convert()
{
  filename = ast.value("filename", std::string("zig"));

  const array_typet bool_array(bool_type(), exprt("infinity"));
  add_global_static_variable(context, bool_array, "__ESBMC_alloc");
  add_global_static_variable(context, bool_array, "__ESBMC_is_dynamic");
  add_global_static_variable(
    context, array_typet(size_type(), exprt("infinity")), "__ESBMC_alloc_size");

  // Named struct types must exist before functions reference them.
  if (ast.contains("types"))
  {
    for (const json &ty : ast.at("types"))
    {
      const std::string name = ty.at("name").get<std::string>();
      if (ty.value("kind", std::string("struct")) == "enum")
      {
        typet et = unsignedbv_typet(32);
        et.set("tag", "enum:" + name);
        enum_types[name] = et;
        long v = 0;
        for (const json &val : ty.at("values"))
          enum_values[name][val.get<std::string>()] = v++;
        continue;
      }
      struct_typet st;
      st.set("tag", name);
      for (const json &f : ty.at("fields"))
      {
        const std::string fname = f.at("name").get<std::string>();
        typet ft = f.at("type").is_null()
                     ? int_type()
                     : zig_type(f.at("type").get<std::string>());
        struct_typet::componentt comp(fname, ft);
        comp.set_base_name(fname);
        comp.set_pretty_name(fname);
        st.components().push_back(comp);
      }
      struct_types[name] = st;
    }
  }

  const json &fns = ast.at("functions");

  // Pass 1: register every function signature so calls can resolve forward
  // references; keep the in-context symbol pointers for body filling.
  std::vector<symbolt *> fn_syms;
  for (const json &fn : fns)
  {
    const std::string name = fn.at("name").get<std::string>();

    code_typet ft;
    ft.return_type() = fn.at("return_type").is_null()
                         ? typet(empty_typet())
                         : zig_type(fn.at("return_type").get<std::string>());
    for (const json &p : fn.at("params"))
    {
      typet pt = p.at("type").is_null()
                   ? int_type()
                   : zig_type(p.at("type").get<std::string>());
      code_typet::argumentt arg;
      arg.type() = pt;
      const std::string pname = p.at("name").get<std::string>();
      const std::string pid = "zig:@F@" + name + "@" + pname;
      arg.cmt_base_name(pname);
      arg.cmt_identifier(pid);
      arg.identifier(pid);
      ft.arguments().push_back(arg);
    }

    symbolt sym;
    sym.mode = "C";
    sym.id = "zig:@F@" + name;
    sym.name = name;
    sym.set_type(ft);
    sym.lvalue = true;
    sym.is_extern = false;
    sym.file_local = false;
    sym.location = loc(fn);
    sym.module = filename;

    symbolt *added = context.move_symbol_to_context(sym);
    if (functions.count(name))
      throw std::runtime_error("duplicate Zig function: " + name);
    functions[name] = added;
    fn_syms.push_back(added);
  }

  // Pass 2: convert bodies.
  size_t i = 0;
  for (const json &fn : fns)
    convert_function(fn, *fn_syms[i++]);

  build_harness();
}

void zig_converter::convert_function(const json &fn, symbolt &fn_symbol)
{
  cur_fn = fn.at("name").get<std::string>();
  cur_ret_type = to_code_type(fn_symbol.get_type()).return_type();
  scope.clear();

  // Register parameter symbols in the current scope.
  for (const json &p : fn.at("params"))
  {
    const std::string pname = p.at("name").get<std::string>();
    const std::string pid = "zig:@F@" + cur_fn + "@" + pname;
    typet pt = p.at("type").is_null()
                 ? int_type()
                 : zig_type(p.at("type").get<std::string>());

    symbolt ps;
    ps.mode = "C";
    ps.id = pid;
    ps.name = pname;
    ps.set_type(pt);
    ps.lvalue = true;
    ps.file_local = true;
    ps.is_parameter = true;
    ps.location = fn_symbol.location;
    ps.module = filename;
    scope[pname] = context.move_symbol_to_context(ps);
  }

  code_blockt body;
  convert_block(fn.at("body"), body);
  fn_symbol.set_value(std::move(body));
}

void zig_converter::convert_block(const json &stmts, code_blockt &block)
{
  for (const json &stmt : stmts)
    convert_stmt(stmt, block);
}

void zig_converter::convert_stmt(const json &stmt, code_blockt &block)
{
  std::vector<exprt> saved_a;
  std::vector<codet> saved_s;
  saved_a.swap(pending_asserts_);
  saved_s.swap(pending_stmts_);
  code_blockt tmp;
  convert_stmt_impl(stmt, tmp);
  // Emit `try` early-returns, then slice-bounds checks, then the statement.
  for (const codet &s : pending_stmts_)
    block.copy_to_operands(s);
  for (const exprt &c : pending_asserts_)
  {
    code_assertt a(c);
    a.location() = loc(stmt);
    block.move_to_operands(a);
  }
  for (const auto &op : tmp.operands())
    block.copy_to_operands(op);
  pending_asserts_.swap(saved_a);
  pending_stmts_.swap(saved_s);
}

void zig_converter::convert_stmt_impl(const json &stmt, code_blockt &block)
{
  const std::string kind = stmt.at("kind").get<std::string>();

  if (kind == "decl")
  {
    const std::string name = stmt.at("name").get<std::string>();
    const std::string id = "zig:@F@" + cur_fn + "@" + name;

    bool has_type = !stmt.at("type").is_null();
    typet declared = has_type ? zig_type(stmt.at("type").get<std::string>())
                              : typet(int_type());

    symbolt s;
    s.mode = "C";
    s.id = id;
    s.name = name;
    s.lvalue = true;
    s.file_local = true;
    s.static_lifetime = false;
    s.location = loc(stmt);
    s.module = filename;

    if (stmt.at("value").is_null())
    {
      // Uninitialised `var x: T = undefined;`-style; symex treats it as nondet.
      s.set_type(declared);
      const symbolt *added = context.move_symbol_to_context(s);
      scope[name] = added;
      code_declt decl(symbol_expr(*added));
      decl.location() = loc(stmt);
      block.move_to_operands(decl);
      return;
    }

    exprt value =
      convert_expr(stmt.at("value"), has_type ? &declared : nullptr);
    typet t = has_type ? declared : value.type();
    value = coerce(value, t);

    s.set_type(t);
    const symbolt *added = context.move_symbol_to_context(s);
    scope[name] = added;

    code_declt decl(symbol_expr(*added));
    decl.location() = loc(stmt);
    block.move_to_operands(decl);

    code_assignt assign(symbol_expr(*added), value);
    assign.location() = loc(stmt);
    block.move_to_operands(assign);
    return;
  }

  if (kind == "assign")
  {
    // `_ = expr;` discards: run a call for its effects, otherwise drop it.
    const json &tgt = stmt.at("target");
    if (tgt.at("kind") == "ident" && tgt.value("name", std::string()) == "_")
    {
      if (stmt.at("value").at("kind") == "call")
        convert_call_stmt(stmt.at("value"), block);
      return;
    }
    exprt target = convert_expr(stmt.at("target"));
    exprt value =
      coerce(convert_expr(stmt.at("value"), &target.type()), target.type());
    code_assignt assign(target, value);
    assign.location() = loc(stmt);
    block.move_to_operands(assign);
    return;
  }

  if (kind == "return")
  {
    code_returnt ret;
    if (!stmt.at("value").is_null())
      ret.return_value() =
        coerce(convert_expr(stmt.at("value"), &cur_ret_type), cur_ret_type);
    ret.location() = loc(stmt);
    block.move_to_operands(ret);
    return;
  }

  if (kind == "if")
  {
    exprt cond;
    code_blockt then_block;

    const bool has_capture =
      stmt.contains("capture") && !stmt.at("capture").is_null();
    if (has_capture)
    {
      exprt opt = convert_expr(stmt.at("cond"));
      if (!is_optional(opt.type()))
        throw std::runtime_error("optional capture on a non-optional");

      const struct_typet &st = to_struct_type(opt.type());
      const typet vt = st.get_component("val").type();

      symbolt tmp;
      tmp.mode = "C";
      tmp.id = "zig:@F@" + cur_fn + "@__ifopt" + std::to_string(tmp_counter++);
      tmp.name = tmp.id;
      tmp.set_type(opt.type());
      tmp.lvalue = true;
      tmp.file_local = true;
      tmp.static_lifetime = false;
      tmp.location = loc(stmt);
      tmp.module = filename;
      const symbolt *tmp_sym = context.move_symbol_to_context(tmp);
      exprt tmp_expr = symbol_expr(*tmp_sym);
      block.copy_to_operands(code_declt(tmp_expr));
      block.copy_to_operands(code_assignt(tmp_expr, opt));

      const std::string cap = stmt.at("capture").get<std::string>();
      symbolt cap_sym;
      cap_sym.mode = "C";
      cap_sym.id =
        "zig:@F@" + cur_fn + "@" + cap + "$" + std::to_string(tmp_counter++);
      cap_sym.name = cap;
      cap_sym.set_type(vt);
      cap_sym.lvalue = true;
      cap_sym.file_local = true;
      cap_sym.static_lifetime = false;
      cap_sym.location = loc(stmt);
      cap_sym.module = filename;
      const symbolt *cap_added = context.move_symbol_to_context(cap_sym);
      exprt cap_expr = symbol_expr(*cap_added);

      code_declt cap_decl(cap_expr);
      cap_decl.location() = loc(stmt);
      then_block.move_to_operands(cap_decl);
      code_assignt cap_assign(cap_expr, member_exprt(tmp_expr, "val", vt));
      cap_assign.location() = loc(stmt);
      then_block.move_to_operands(cap_assign);

      const symbolt *shadowed = nullptr;
      if (auto it = scope.find(cap); it != scope.end())
        shadowed = it->second;
      scope[cap] = cap_added;
      convert_block(stmt.at("then"), then_block);
      if (shadowed)
        scope[cap] = shadowed;
      else
        scope.erase(cap);

      cond = member_exprt(tmp_expr, "has", bool_type());
    }
    else
    {
      cond = to_bool(convert_expr(stmt.at("cond")));
      convert_block(stmt.at("then"), then_block);
    }

    code_ifthenelset ite;
    ite.cond() = cond;
    ite.then_case() = then_block;
    if (!stmt.at("else").is_null())
    {
      code_blockt else_block;
      convert_block(stmt.at("else"), else_block);
      ite.else_case() = else_block;
    }
    ite.location() = loc(stmt);
    block.move_to_operands(ite);
    return;
  }

  if (kind == "while")
  {
    exprt cond = to_bool(convert_expr(stmt.at("cond")));
    code_blockt body_block;
    convert_block(stmt.at("body"), body_block);

    code_whilet w;
    w.cond() = cond;
    w.body() = body_block;
    w.location() = loc(stmt);
    block.move_to_operands(w);
    return;
  }

  if (kind == "for")
  {
    convert_for(stmt, block);
    return;
  }

  if (kind == "switch")
  {
    convert_switch(stmt, block);
    return;
  }

  if (kind == "break")
  {
    code_breakt b;
    b.location() = loc(stmt);
    block.move_to_operands(b);
    return;
  }

  if (kind == "continue")
  {
    code_continuet c;
    c.location() = loc(stmt);
    block.move_to_operands(c);
    return;
  }

  if (kind == "block")
  {
    code_blockt nested;
    convert_block(stmt.at("body"), nested);
    block.move_to_operands(nested);
    return;
  }

  if (kind == "expr")
  {
    const json &e = stmt.at("value");
    const std::string vk = e.at("kind").get<std::string>();
    if (vk == "call")
    {
      convert_call_stmt(e, block);
      return;
    }
    if (vk == "unreachable")
    {
      code_assertt a(gen_boolean(false));
      a.location() = loc(stmt);
      block.move_to_operands(a);
      return;
    }
    if (vk == "try")
    {
      convert_expr(e); // side effects (error check) via pending_stmts
      return;
    }
    // Bare expression statement with no effect we model: drop it.
    return;
  }

  throw std::runtime_error("unsupported Zig statement kind: " + kind);
}

void zig_converter::convert_for(const json &stmt, code_blockt &block)
{
  const json &inputs = stmt.at("inputs");
  const json &captures = stmt.at("captures");
  if (inputs.size() != 1 || captures.size() != 1)
    throw std::runtime_error("only single-iterable `for` is supported");
  const std::string cap = captures[0].get<std::string>();
  const locationt l = loc(stmt);
  const json &input = inputs[0];

  auto make_local = [&](const std::string &base, const typet &t)
  {
    symbolt s;
    s.mode = "C";
    s.id =
      "zig:@F@" + cur_fn + "@" + base + "$" + std::to_string(tmp_counter++);
    s.name = base;
    s.set_type(t);
    s.lvalue = true;
    s.file_local = true;
    s.static_lifetime = false;
    s.location = l;
    s.module = filename;
    return context.move_symbol_to_context(s);
  };

  // Remember any binding the capture name shadows, to restore it afterwards.
  const symbolt *shadowed = nullptr;
  if (auto it = scope.find(cap); it != scope.end())
    shadowed = it->second;

  code_blockt loop;

  if (input.contains("range"))
  {
    const json &r = input.at("range");
    if (r.at("end").is_null())
      throw std::runtime_error("unbounded `for` range is not supported");

    exprt start = convert_expr(r.at("start"));
    typet itype = (start.type().is_signedbv() || start.type().is_unsignedbv())
                    ? start.type()
                    : typet(int_type());
    const symbolt *isym = make_local(cap, itype);
    exprt ie = symbol_expr(*isym);

    code_declt decl(ie);
    decl.location() = l;
    loop.move_to_operands(decl);
    code_assignt init(ie, coerce(start, itype));
    init.location() = l;
    loop.move_to_operands(init);

    exprt end = coerce(convert_expr(r.at("end"), &itype), itype);

    scope[cap] = isym;
    code_blockt body;
    convert_block(stmt.at("body"), body);
    exprt inc(exprt::plus, itype);
    inc.copy_to_operands(ie, from_integer(BigInt(1), itype));
    body.copy_to_operands(code_assignt(ie, inc));

    code_whilet w;
    w.cond() = binary_relation_exprt(ie, "<", end);
    w.body() = body;
    w.location() = l;
    loop.move_to_operands(w);
  }
  else
  {
    exprt arr = convert_expr(input.at("iter"));
    if (!arr.type().is_array())
      throw std::runtime_error("`for` over a non-array is not supported");
    typet elem = to_array_type(arr.type()).subtype();
    exprt len = to_array_type(arr.type()).size();
    typet itype = size_type();

    const symbolt *isym = make_local("__idx", itype);
    const symbolt *csym = make_local(cap, elem);
    exprt ie = symbol_expr(*isym);
    exprt ce = symbol_expr(*csym);

    code_declt di(ie);
    di.location() = l;
    loop.move_to_operands(di);
    loop.copy_to_operands(code_assignt(ie, from_integer(BigInt(0), itype)));
    code_declt dc(ce);
    dc.location() = l;
    loop.move_to_operands(dc);

    scope[cap] = csym;
    code_blockt body;
    body.copy_to_operands(code_assignt(ce, index_exprt(arr, ie)));
    convert_block(stmt.at("body"), body);
    exprt inc(exprt::plus, itype);
    inc.copy_to_operands(ie, from_integer(BigInt(1), itype));
    body.copy_to_operands(code_assignt(ie, inc));

    code_whilet w;
    w.cond() = binary_relation_exprt(ie, "<", coerce(len, itype));
    w.body() = body;
    w.location() = l;
    loop.move_to_operands(w);
  }

  if (shadowed)
    scope[cap] = shadowed;
  else
    scope.erase(cap);

  block.move_to_operands(loop);
}

void zig_converter::convert_switch(const json &stmt, code_blockt &block)
{
  const locationt l = loc(stmt);

  // Evaluate the scrutinee once into a temporary.
  exprt cond = convert_expr(stmt.at("cond"));
  symbolt sw;
  sw.mode = "C";
  sw.id = "zig:@F@" + cur_fn + "@__sw" + std::to_string(tmp_counter++);
  sw.name = sw.id;
  sw.set_type(cond.type());
  sw.lvalue = true;
  sw.file_local = true;
  sw.location = l;
  sw.module = filename;
  const symbolt *sw_sym = context.move_symbol_to_context(sw);
  exprt swe = symbol_expr(*sw_sym);
  {
    code_declt d(swe);
    d.location() = l;
    block.move_to_operands(d);
    code_assignt a(swe, cond);
    a.location() = l;
    block.move_to_operands(a);
  }

  // `__sw` matches one prong's value list. Case values take the scrutinee's
  // type as their expected type so enum literals (`.tag`) resolve.
  const typet swt = swe.type();
  auto match = [&](const json &values)
  {
    exprt result;
    result.make_nil();
    for (const json &item : values)
    {
      exprt m;
      if (item.contains("range"))
        m = and_exprt(
          binary_relation_exprt(
            swe,
            ">=",
            coerce(convert_expr(item.at("range").at("low"), &swt), swt)),
          binary_relation_exprt(
            swe,
            "<=",
            coerce(convert_expr(item.at("range").at("high"), &swt), swt)));
      else
        m = equality_exprt(
          swe, coerce(convert_expr(item.at("value"), &swt), swt));
      result = result.is_nil() ? m : exprt(or_exprt(result, m));
    }
    return result;
  };

  // Default branch: the `else` prong, or assert(false) if the switch has none.
  std::vector<const json *> cases;
  const json *else_case = nullptr;
  for (const json &c : stmt.at("cases"))
  {
    if (c.at("values").empty())
      else_case = &c;
    else
      cases.push_back(&c);
  }

  codet chain;
  {
    code_blockt def;
    if (else_case)
      convert_block(else_case->at("body"), def);
    else
    {
      code_assertt a(gen_boolean(false));
      a.location() = l;
      def.move_to_operands(a);
    }
    chain = def;
  }

  // Fold the value prongs from last to first into a nested if-else.
  for (auto it = cases.rbegin(); it != cases.rend(); ++it)
  {
    code_blockt body;
    convert_block((*it)->at("body"), body);
    code_ifthenelset ite;
    ite.cond() = match((*it)->at("values"));
    ite.then_case() = body;
    ite.else_case() = chain;
    ite.location() = l;
    chain = ite;
  }

  block.move_to_operands(chain);
}

exprt zig_converter::convert_switch_expr(
  const json &stmt,
  const typet *expected)
{
  const locationt l = loc(stmt);
  const json &cases = stmt.at("cases");

  // The value of an expression prong `=> expr` is the single expression
  // statement of its emitted body.
  auto prong_value = [](const json &c) -> const json &
  { return c.at("body").at(0).at("value"); };

  // Scrutinee temp.
  exprt cond = convert_expr(stmt.at("cond"));
  const typet swt = cond.type();
  auto mk = [&](const std::string &base, const typet &t)
  {
    symbolt s;
    s.mode = "C";
    s.id = "zig:@F@" + cur_fn + "@" + base + std::to_string(tmp_counter++);
    s.name = s.id;
    s.set_type(t);
    s.lvalue = true;
    s.file_local = true;
    s.location = l;
    s.module = filename;
    return context.move_symbol_to_context(s);
  };
  exprt swe = symbol_expr(*mk("__swc", swt));
  pending_stmts_.push_back(code_declt(swe));
  pending_stmts_.push_back(code_assignt(swe, cond));

  // Result type: the declared/return type if known, else the first prong's.
  typet rt =
    expected ? *expected : convert_expr(prong_value(cases.at(0))).type();
  exprt re = symbol_expr(*mk("__swr", rt));
  pending_stmts_.push_back(code_declt(re));

  auto match = [&](const json &values)
  {
    exprt result;
    result.make_nil();
    for (const json &item : values)
    {
      exprt m;
      if (item.contains("range"))
        m = and_exprt(
          binary_relation_exprt(
            swe,
            ">=",
            coerce(convert_expr(item.at("range").at("low"), &swt), swt)),
          binary_relation_exprt(
            swe,
            "<=",
            coerce(convert_expr(item.at("range").at("high"), &swt), swt)));
      else
        m = equality_exprt(
          swe, coerce(convert_expr(item.at("value"), &swt), swt));
      result = result.is_nil() ? m : exprt(or_exprt(result, m));
    }
    return result;
  };

  std::vector<const json *> prongs;
  const json *else_case = nullptr;
  for (const json &c : cases)
  {
    if (c.at("values").empty())
      else_case = &c;
    else
      prongs.push_back(&c);
  }

  codet chain;
  {
    code_blockt def;
    if (else_case)
      def.copy_to_operands(code_assignt(
        re, coerce(convert_expr(prong_value(*else_case), &rt), rt)));
    else
    {
      code_assertt a(gen_boolean(false));
      a.location() = l;
      def.move_to_operands(a);
    }
    chain = def;
  }
  for (auto it = prongs.rbegin(); it != prongs.rend(); ++it)
  {
    code_blockt body;
    body.copy_to_operands(
      code_assignt(re, coerce(convert_expr(prong_value(**it), &rt), rt)));
    code_ifthenelset ite;
    ite.cond() = match((*it)->at("values"));
    ite.then_case() = body;
    ite.else_case() = chain;
    ite.location() = l;
    chain = ite;
  }
  pending_stmts_.push_back(chain);
  return re;
}

void zig_converter::convert_call_stmt(const json &call, code_blockt &block)
{
  const std::string callee = call.at("callee").get<std::string>();
  const json &args = call.at("args");

  // assert / std.debug.assert lower to an ESBMC assertion.
  if (callee == "assert" || callee == "std.debug.assert")
  {
    if (args.size() != 1)
      throw std::runtime_error("assert expects one argument");
    code_assertt a(to_bool(convert_expr(args[0])));
    a.location() = loc(call);
    block.move_to_operands(a);
    return;
  }

  if (
    callee == "free" || has_suffix(callee, ".free") || callee == "destroy" ||
    has_suffix(callee, ".destroy"))
  {
    if (args.size() != 1)
      throw std::runtime_error("free/destroy expects one argument");

    exprt arg = convert_expr(args[0]);
    if (is_slice(arg.type()))
    {
      if (callee == "destroy" || has_suffix(callee, ".destroy"))
        throw std::runtime_error("destroy expects a pointer argument");
      const struct_typet &st = to_struct_type(arg.type());
      const typet ptr_t = st.get_component("ptr").type();
      emit_free(block, member_exprt(arg, "ptr", ptr_t), loc(call));
      return;
    }
    if (arg.type().is_pointer())
    {
      emit_free(block, arg, loc(call));
      return;
    }
    throw std::runtime_error(
      "free/destroy expects a pointer or slice argument");
  }

  auto it = functions.find(callee);
  if (it == functions.end())
    throw std::runtime_error("call to unknown function: " + callee);

  const code_typet &ft = to_code_type(it->second->get_type());
  code_function_callt fcall;
  fcall.function() = symbol_expr(*it->second);
  const auto &params = ft.arguments();
  for (size_t i = 0; i < args.size(); ++i)
  {
    exprt a = i < params.size() ? convert_expr(args[i], &params[i].type())
                                : convert_expr(args[i]);
    if (i < params.size())
      a = coerce(a, params[i].type());
    fcall.arguments().push_back(a);
  }
  fcall.location() = loc(call);
  block.move_to_operands(fcall);
}

exprt zig_converter::convert_expr(const json &e, const typet *expected)
{
  const std::string kind = e.at("kind").get<std::string>();

  if (kind == "int")
  {
    typet t =
      (expected && (expected->is_signedbv() || expected->is_unsignedbv()))
        ? *expected
        : typet(int_type());
    return from_integer(BigInt(e.at("value").get<long>()), t);
  }

  if (kind == "bool")
    return gen_boolean(e.at("value").get<bool>());

  if (kind == "switch")
    return convert_switch_expr(e, expected);

  if (kind == "enum_lit")
  {
    if (!expected || !is_enum(*expected))
      throw std::runtime_error(
        "enum literal `." + e.value("name", std::string()) +
        "` requires a known enum type");
    const std::string ename = expected->get("tag").as_string().substr(5);
    const std::string lit = e.at("name").get<std::string>();
    auto vit = enum_values[ename].find(lit);
    if (vit == enum_values[ename].end())
      throw std::runtime_error("no enum value ." + lit + " in " + ename);
    return from_integer(BigInt(vit->second), *expected);
  }

  if (kind == "null")
  {
    if (!expected || !is_optional(*expected))
      throw std::runtime_error("`null` requires a known optional type");
    const typet vt = to_struct_type(*expected).get_component("val").type();
    struct_exprt none(*expected);
    none.operands().push_back(gen_boolean(false));
    none.operands().push_back(gen_zero(vt));
    return none;
  }

  if (kind == "error")
  {
    // `error.X` is the error case of the expected error union.
    if (!expected || !is_error_union(*expected))
      throw std::runtime_error("`error.*` requires a known error-union type");
    const typet vt = to_struct_type(*expected).get_component("val").type();
    struct_exprt err(*expected);
    err.operands().push_back(gen_boolean(true));
    err.operands().push_back(gen_zero(vt));
    return err;
  }

  if (kind == "unreachable")
  {
    // As a value (e.g. `catch unreachable`): assert it is not reached.
    pending_asserts_.push_back(gen_boolean(false));
    return gen_zero(expected ? *expected : typet(int_type()));
  }

  if (kind == "try")
  {
    // try x: if x.is_err, propagate the error from the current function;
    // otherwise the value x.val.
    if (!is_error_union(cur_ret_type))
      throw std::runtime_error("`try` outside an error-returning function");
    exprt x = convert_expr(e.at("operand"));
    if (!is_error_union(x.type()))
      throw std::runtime_error("`try` on a non-error-union");
    const struct_typet &st = to_struct_type(x.type());
    const typet vt = st.get_component("val").type();

    // temp = x (evaluate once)
    symbolt s;
    s.mode = "C";
    s.id = "zig:@F@" + cur_fn + "@__try" + std::to_string(tmp_counter++);
    s.name = s.id;
    s.set_type(x.type());
    s.lvalue = true;
    s.file_local = true;
    s.location = loc(e);
    s.module = filename;
    const symbolt *tsym = context.move_symbol_to_context(s);
    exprt te = symbol_expr(*tsym);
    pending_stmts_.push_back(code_declt(te));
    pending_stmts_.push_back(code_assignt(te, x));

    // if (temp.is_err) return <error of the current return type>;
    struct_exprt propagate(cur_ret_type);
    propagate.operands().push_back(gen_boolean(true));
    propagate.operands().push_back(
      gen_zero(to_struct_type(cur_ret_type).get_component("val").type()));
    code_returnt ret;
    ret.return_value() = propagate;
    code_ifthenelset iff;
    iff.cond() = member_exprt(te, "is_err", bool_type());
    iff.then_case() = ret;
    pending_stmts_.push_back(iff);

    return member_exprt(te, "val", vt);
  }

  if (kind == "catch")
  {
    // x catch d: x.is_err ? d : x.val. (`catch unreachable` asserts no error.)
    exprt x = convert_expr(e.at("lhs"));
    if (!is_error_union(x.type()))
      throw std::runtime_error("`catch` on a non-error-union");
    const struct_typet &st = to_struct_type(x.type());
    const typet vt = st.get_component("val").type();
    exprt is_err = member_exprt(x, "is_err", bool_type());
    exprt val = member_exprt(x, "val", vt);
    if (e.at("rhs").at("kind") == "unreachable")
    {
      pending_asserts_.push_back(not_exprt(is_err));
      return val;
    }
    exprt def = coerce(convert_expr(e.at("rhs"), &vt), vt);
    return if_exprt(is_err, val, def);
  }

  if (kind == "unwrap")
  {
    // o.? -> assert(o.has); o.val. Null-unwrap safety.
    exprt o = convert_expr(e.at("operand"));
    if (!is_optional(o.type()))
      throw std::runtime_error("`.?` on a non-optional");
    const struct_typet &st = to_struct_type(o.type());
    pending_asserts_.push_back(member_exprt(o, "has", bool_type()));
    return member_exprt(o, "val", st.get_component("val").type());
  }

  if (kind == "orelse")
  {
    // o orelse d -> o.has ? o.val : d.
    exprt o = convert_expr(e.at("lhs"));
    if (!is_optional(o.type()))
      throw std::runtime_error("`orelse` on a non-optional");
    const struct_typet &st = to_struct_type(o.type());
    const typet vt = st.get_component("val").type();
    exprt def = coerce(convert_expr(e.at("rhs"), &vt), vt);
    return if_exprt(
      member_exprt(o, "has", bool_type()), member_exprt(o, "val", vt), def);
  }

  if (kind == "ident")
  {
    const std::string name = e.at("name").get<std::string>();
    auto it = scope.find(name);
    if (it == scope.end())
      throw std::runtime_error("unknown Zig identifier: " + name);
    return symbol_expr(*it->second);
  }

  if (kind == "index")
  {
    // a[i] -> index_exprt; ESBMC's bounds check fires automatically.
    // Widen the index to a full-width index type first: the bounds check
    // (idx < len) is evaluated in the index's type, so a narrow index such as
    // `u8` would truncate the array length to its width (e.g. a [256] table
    // indexed by a byte would see length 256 & 0xFF == 0 and report every
    // access out of bounds).
    exprt arr = convert_expr(e.at("array"));
    exprt idx = coerce(convert_expr(e.at("index")), index_type());
    // A slice indexes through its `ptr` member; the symbolic-length backing
    // buffer (set up in the harness) gives the bounds check against `len`.
    if (is_slice(arr.type()))
    {
      const struct_typet &st = to_struct_type(arr.type());
      // Zig bounds rule: i < s.len for normal slices; sentinel slices also
      // permit reading the sentinel slot at i == s.len.
      exprt len = member_exprt(arr, "len", size_type());
      pending_asserts_.push_back(binary_relation_exprt(
        coerce(idx, size_type()),
        is_sentinel_slice(arr.type()) ? "<=" : "<",
        len));
      // Lower s[i] to *(ptr + i): a bare index over a pointer (index2t) feeds a
      // zero-width bitvector to the solver once the index is a merged/symbolic
      // value, so use pointer arithmetic + dereference instead.
      const typet ptr_t = st.get_component("ptr").type();
      exprt ptr = member_exprt(arr, "ptr", ptr_t);
      exprt addr(exprt::plus, ptr_t);
      addr.copy_to_operands(ptr, idx);
      return dereference_exprt(addr, ptr_t);
    }
    return index_exprt(arr, idx);
  }

  if (kind == "slice_expr")
  {
    // a[i..j] -> a new slice { ptr to element i, len = j - i }, with the Zig
    // slice bounds `i <= j <= source.len` asserted.
    exprt src = convert_expr(e.at("sliced"));
    exprt start = coerce(convert_expr(e.at("start")), size_type());

    typet elem;
    typet ptr_t;
    exprt base_ptr;
    exprt src_len;
    if (is_slice(src.type()))
    {
      const struct_typet &st = to_struct_type(src.type());
      ptr_t = st.get_component("ptr").type();
      elem = ptr_t.subtype();
      exprt sptr = member_exprt(src, "ptr", ptr_t);
      base_ptr = exprt(exprt::plus, ptr_t);
      base_ptr.copy_to_operands(sptr, coerce(start, index_type()));
      src_len = member_exprt(src, "len", size_type());
    }
    else if (src.type().is_array())
    {
      elem = to_array_type(src.type()).subtype();
      ptr_t = pointer_typet(elem);
      base_ptr =
        address_of_exprt(index_exprt(src, coerce(start, index_type())));
      src_len = to_array_type(src.type()).size();
    }
    else
      throw std::runtime_error("cannot slice this type");

    exprt end = e.at("end").is_null()
                  ? src_len
                  : coerce(convert_expr(e.at("end")), size_type());
    pending_asserts_.push_back(binary_relation_exprt(start, "<=", end));
    pending_asserts_.push_back(
      binary_relation_exprt(end, "<=", coerce(src_len, size_type())));

    exprt new_len(exprt::minus, size_type());
    new_len.copy_to_operands(end, start);

    struct_exprt result(slice_type(elem));
    result.operands().push_back(base_ptr);
    result.operands().push_back(new_len);
    return result;
  }

  if (kind == "field")
  {
    const std::string field = e.at("field").get<std::string>();
    exprt obj = convert_expr(e.at("object"));
    if (field == "len" && obj.type().is_array())
      return to_array_type(obj.type()).size();
    if (is_slice(obj.type()))
    {
      const struct_typet &st = to_struct_type(obj.type());
      if (st.has_component(field)) // .len or .ptr
        return member_exprt(obj, field, st.get_component(field).type());
    }
    if (obj.type().is_struct())
    {
      const struct_typet &st = to_struct_type(obj.type());
      if (!st.has_component(field))
        throw std::runtime_error("struct has no field: ." + field);
      return member_exprt(obj, field, st.get_component(field).type());
    }
    throw std::runtime_error("unsupported Zig field access: ." + field);
  }

  if (kind == "array_lit")
  {
    // Type string is `[_]T` / `[N]T`; the element type follows the ']'.
    const json &jt = e.at("type");
    const json &elems = e.at("elements");
    typet elem;
    if (jt.is_null())
      elem = (expected && expected->is_array())
               ? to_array_type(*expected).subtype()
               : typet(int_type());
    else
    {
      const std::string tystr = jt.get<std::string>();
      size_t close = tystr.find(']');
      elem = (close != std::string::npos)
               ? zig_type(trim(tystr.substr(close + 1)))
               : typet(int_type());
    }
    array_typet at(elem, from_integer(BigInt(elems.size()), size_type()));
    exprt arr("constant", at);
    for (const json &el : elems)
      arr.copy_to_operands(coerce(convert_expr(el, &elem), elem));
    return arr;
  }

  if (kind == "struct_lit")
  {
    typet struct_type;
    if (e.at("type").is_null())
    {
      if (!expected || !expected->is_struct())
        throw std::runtime_error(
          "anonymous struct literal requires a known struct type");
      struct_type = *expected;
    }
    else
    {
      const std::string tyname = e.at("type").get<std::string>();
      auto it = struct_types.find(tyname);
      if (it == struct_types.end())
        throw std::runtime_error("unknown struct type: " + tyname);
      struct_type = it->second;
    }
    const struct_typet &st = to_struct_type(struct_type);

    std::map<std::string, const json *> fvals;
    for (const json &f : e.at("fields"))
      fvals[f.at("name").get<std::string>()] = &f.at("value");

    struct_exprt result(struct_type);
    for (const auto &comp : st.components())
    {
      auto fv = fvals.find(comp.get_name().as_string());
      if (fv == fvals.end())
        throw std::runtime_error(
          "missing field in struct literal: ." + comp.get_name().as_string());
      result.operands().push_back(
        coerce(convert_expr(*fv->second, &comp.type()), comp.type()));
    }
    return result;
  }

  if (kind == "addr_of")
    return address_of_exprt(convert_expr(e.at("operand")));

  if (kind == "deref")
  {
    // p.* -> dereference; ESBMC's pointer-safety check fires automatically.
    // dereference_exprt's result type is the *pointer* type's subtype, so pass
    // the pointer type (not the element type) as the second argument.
    exprt p = convert_expr(e.at("operand"));
    return dereference_exprt(p, p.type());
  }

  if (kind == "unop")
  {
    const std::string op = e.at("op").get<std::string>();
    exprt v = convert_expr(e.at("operand"), expected);
    if (op == "-")
    {
      exprt neg("unary-", v.type());
      neg.copy_to_operands(v);
      return neg;
    }
    if (op == "!")
      return not_exprt(to_bool(v));
    if (op == "~")
    {
      exprt r(exprt::i_bitnot, v.type());
      r.copy_to_operands(v);
      return r;
    }
    throw std::runtime_error("unsupported Zig unary op: " + op);
  }

  if (kind == "binop")
  {
    const std::string op = e.at("op").get<std::string>();

    if (op == "and" || op == "or")
    {
      exprt l = to_bool(convert_expr(e.at("lhs")));
      exprt r = to_bool(convert_expr(e.at("rhs")));
      return op == "and" ? exprt(and_exprt(l, r)) : exprt(or_exprt(l, r));
    }

    exprt lhs = convert_expr(e.at("lhs"), expected);
    // Give the rhs the lhs type so integer literals match width.
    typet common = lhs.type();
    exprt rhs = coerce(convert_expr(e.at("rhs"), &common), common);
    lhs = coerce(lhs, common);

    // Arithmetic (wrapping `+%` maps to plain arithmetic; ESBMC integers wrap).
    static const std::map<std::string, irep_idt> arith = {
      {"+", exprt::plus},
      {"-", exprt::minus},
      {"*", exprt::mult},
      {"/", exprt::div},
      {"%", "mod"},
      {"+%", exprt::plus},
      {"-%", exprt::minus},
      {"*%", exprt::mult}};
    auto a = arith.find(op);
    if (a != arith.end())
    {
      exprt result(a->second, common);
      result.copy_to_operands(lhs, rhs);
      // Zig's `+ - *` panic on overflow (Debug/ReleaseSafe); assert no overflow.
      // The wrapping `+% -% *%` forms keep two's-complement wraparound.
      if (op == "+" || op == "-" || op == "*")
      {
        exprt ovf(
          op == "+"   ? "overflow-+"
          : op == "-" ? "overflow--"
                      : "overflow-*",
          bool_type());
        ovf.copy_to_operands(lhs, rhs);
        pending_asserts_.push_back(not_exprt(ovf));
      }
      return result;
    }

    // Bitwise (same width, like arithmetic).
    if (op == "&" || op == "|" || op == "^")
    {
      irep_idt id = op == "&"   ? exprt::i_bitand
                    : op == "|" ? exprt::i_bitor
                                : exprt::i_bitxor;
      exprt result(id, common);
      result.copy_to_operands(lhs, rhs);
      return result;
    }

    // Shifts: result keeps the lhs type; `>>` is logical on unsigned operands
    // (Zig), arithmetic on signed.
    if (op == "<<" || op == ">>")
    {
      irep_idt id = op == "<<" ? irep_idt("shl")
                               : (common.is_unsignedbv() ? irep_idt("lshr")
                                                         : irep_idt("ashr"));
      exprt result(id, common);
      result.copy_to_operands(lhs, rhs);
      return result;
    }

    // Relational -> bool.
    static const std::map<std::string, irep_idt> rel = {
      {"==", exprt::equality},
      {"!=", "notequal"},
      {"<", "<"},
      {"<=", "<="},
      {">", ">"},
      {">=", ">="}};
    auto r = rel.find(op);
    if (r != rel.end())
      return binary_relation_exprt(lhs, r->second, rhs);

    throw std::runtime_error("unsupported Zig binary op: " + op);
  }

  if (kind == "builtin")
  {
    const std::string name = e.at("name").get<std::string>();
    const json &args = e.at("args");
    // @as(T, x): cast x to the named type T.
    if (name == "@as" && args.size() == 2 && args[0].at("kind") == "ident")
    {
      typet t = zig_type(args[0].at("name").get<std::string>());
      return coerce(convert_expr(args[1], &t), t);
    }
    // @intCast(x)/@truncate(x): cast to the expected type.
    if (
      (name == "@intCast" || name == "@truncate") && args.size() == 1 &&
      expected != nullptr)
      return coerce(convert_expr(args[0]), *expected);
    // Bit-manipulation builtins.
    if (name == "@popCount" && args.size() == 1)
    {
      exprt v = convert_expr(args[0]);
      exprt r("popcount", v.type());
      r.copy_to_operands(v);
      return r;
    }
    if (name == "@byteSwap" && args.size() == 1)
    {
      exprt v = convert_expr(args[0]);
      exprt r("bswap", v.type());
      r.copy_to_operands(v);
      return r;
    }
    if (name == "@bitCast" && args.size() == 1 && expected != nullptr)
    {
      exprt r("bitcast", *expected);
      r.copy_to_operands(convert_expr(args[0]));
      return r;
    }
    throw std::runtime_error("unsupported Zig builtin: " + name);
  }

  if (kind == "call")
  {
    const std::string callee = e.at("callee").get<std::string>();
    const json &args = e.at("args");

    if (callee == "create" || has_suffix(callee, ".create"))
    {
      if (args.size() != 1 || args[0].at("kind") != "ident")
        throw std::runtime_error("create expects a type");

      const typet elem = zig_type(args[0].at("name").get<std::string>());
      const typet ptr_t = pointer_typet(elem);
      const typet result_t = error_union_type(ptr_t);

      symbolt ptr_sym;
      ptr_sym.mode = "C";
      ptr_sym.id =
        "zig:@F@" + cur_fn + "@__create" + std::to_string(tmp_counter++);
      ptr_sym.name = ptr_sym.id;
      ptr_sym.set_type(ptr_t);
      ptr_sym.lvalue = true;
      ptr_sym.file_local = true;
      ptr_sym.static_lifetime = false;
      ptr_sym.location = loc(e);
      ptr_sym.module = filename;
      const symbolt *ptr_added = context.move_symbol_to_context(ptr_sym);
      exprt ptr = symbol_expr(*ptr_added);
      pending_stmts_.push_back(code_declt(ptr));

      code_function_callt malloc_call;
      malloc_call.lhs() = ptr;
      malloc_call.function() = symbol_expr(malloc_symbol());
      malloc_call.arguments().push_back(
        from_integer(byte_size(elem), size_type()));
      malloc_call.location() = loc(e);
      pending_stmts_.push_back(malloc_call);

      struct_exprt result(result_t);
      result.operands().push_back(equality_exprt(ptr, gen_zero(ptr_t)));
      result.operands().push_back(ptr);
      return result;
    }

    if (callee == "init" || has_suffix(callee, ".init"))
    {
      if (!args.empty())
        throw std::runtime_error("struct init expects no arguments");

      auto st = struct_types.find(callee_prefix(callee));
      if (st != struct_types.end())
        return gen_zero(st->second);
    }

    if (callee == "alloc" || has_suffix(callee, ".alloc"))
    {
      if (args.size() != 2 || args[0].at("kind") != "ident")
        throw std::runtime_error("alloc expects a type and a length");

      const typet elem = zig_type(args[0].at("name").get<std::string>());
      const typet ptr_t = pointer_typet(elem);
      const typet slice_t = slice_type(elem);
      const typet result_t = error_union_type(slice_t);
      exprt len = coerce(convert_expr(args[1]), size_type());

      symbolt ptr_sym;
      ptr_sym.mode = "C";
      ptr_sym.id =
        "zig:@F@" + cur_fn + "@__alloc" + std::to_string(tmp_counter++);
      ptr_sym.name = ptr_sym.id;
      ptr_sym.set_type(ptr_t);
      ptr_sym.lvalue = true;
      ptr_sym.file_local = true;
      ptr_sym.static_lifetime = false;
      ptr_sym.location = loc(e);
      ptr_sym.module = filename;
      const symbolt *ptr_added = context.move_symbol_to_context(ptr_sym);
      exprt ptr = symbol_expr(*ptr_added);
      pending_stmts_.push_back(code_declt(ptr));

      exprt bytes(exprt::mult, size_type());
      bytes.copy_to_operands(len, from_integer(byte_size(elem), size_type()));
      code_function_callt malloc_call;
      malloc_call.lhs() = ptr;
      malloc_call.function() = symbol_expr(malloc_symbol());
      malloc_call.arguments().push_back(coerce(bytes, size_type()));
      malloc_call.location() = loc(e);
      pending_stmts_.push_back(malloc_call);

      struct_exprt slice(slice_t);
      slice.operands().push_back(ptr);
      slice.operands().push_back(len);

      exprt non_empty = binary_relation_exprt(
        len, "notequal", from_integer(BigInt(0), size_type()));
      exprt null_ptr = equality_exprt(ptr, gen_zero(ptr_t));
      struct_exprt result(result_t);
      result.operands().push_back(and_exprt(non_empty, null_ptr));
      result.operands().push_back(slice);
      return result;
    }

    if (callee == "allocSentinel" || has_suffix(callee, ".allocSentinel"))
    {
      if (
        args.size() != 3 || args[0].at("kind") != "ident" ||
        args[2].at("kind") != "int")
        throw std::runtime_error(
          "allocSentinel expects a type, length, and integer sentinel");

      const typet elem = zig_type(args[0].at("name").get<std::string>());
      const typet ptr_t = pointer_typet(elem);
      const std::string sentinel =
        std::to_string(args[2].at("value").get<long>());
      const typet slice_t = sentinel_slice_type(elem, sentinel);
      const typet result_t = error_union_type(slice_t);
      exprt len = coerce(convert_expr(args[1]), size_type());

      symbolt ptr_sym;
      ptr_sym.mode = "C";
      ptr_sym.id =
        "zig:@F@" + cur_fn + "@__allocsent" + std::to_string(tmp_counter++);
      ptr_sym.name = ptr_sym.id;
      ptr_sym.set_type(ptr_t);
      ptr_sym.lvalue = true;
      ptr_sym.file_local = true;
      ptr_sym.static_lifetime = false;
      ptr_sym.location = loc(e);
      ptr_sym.module = filename;
      const symbolt *ptr_added = context.move_symbol_to_context(ptr_sym);
      exprt ptr = symbol_expr(*ptr_added);
      pending_stmts_.push_back(code_declt(ptr));

      exprt alloc_len(exprt::plus, size_type());
      alloc_len.copy_to_operands(len, from_integer(BigInt(1), size_type()));

      exprt bytes(exprt::mult, size_type());
      bytes.copy_to_operands(
        alloc_len, from_integer(byte_size(elem), size_type()));
      code_function_callt malloc_call;
      malloc_call.lhs() = ptr;
      malloc_call.function() = symbol_expr(malloc_symbol());
      malloc_call.arguments().push_back(coerce(bytes, size_type()));
      malloc_call.location() = loc(e);
      pending_stmts_.push_back(malloc_call);

      exprt null_ptr = equality_exprt(ptr, gen_zero(ptr_t));
      exprt non_empty = binary_relation_exprt(
        alloc_len, "notequal", from_integer(BigInt(0), size_type()));

      code_blockt sentinel_block;
      exprt sentinel_addr(exprt::plus, ptr_t);
      sentinel_addr.copy_to_operands(ptr, coerce(len, index_type()));
      sentinel_block.copy_to_operands(code_assignt(
        dereference_exprt(sentinel_addr, ptr_t),
        coerce(convert_expr(args[2], &elem), elem)));

      code_ifthenelset sentinel_if;
      sentinel_if.cond() = and_exprt(non_empty, not_exprt(null_ptr));
      sentinel_if.then_case() = sentinel_block;
      sentinel_if.location() = loc(e);
      pending_stmts_.push_back(sentinel_if);

      struct_exprt slice(slice_t);
      slice.operands().push_back(ptr);
      slice.operands().push_back(len);

      struct_exprt result(result_t);
      result.operands().push_back(and_exprt(non_empty, null_ptr));
      result.operands().push_back(slice);
      return result;
    }

    if (callee == "dupeZ" || has_suffix(callee, ".dupeZ"))
    {
      if (args.size() != 2 || args[0].at("kind") != "ident")
        throw std::runtime_error("dupeZ expects a type and a slice");

      const typet elem = zig_type(args[0].at("name").get<std::string>());
      exprt src = convert_expr(args[1]);
      if (!is_slice(src.type()))
        throw std::runtime_error("dupeZ expects a slice argument");

      const typet ptr_t = pointer_typet(elem);
      const typet src_slice_t = slice_type(elem);
      if (src.type() != src_slice_t)
        throw std::runtime_error("dupeZ type does not match source slice");

      const typet slice_t = sentinel_slice_type(elem, "0");
      const typet result_t = error_union_type(slice_t);
      exprt len = member_exprt(src, "len", size_type());

      symbolt ptr_sym;
      ptr_sym.mode = "C";
      ptr_sym.id =
        "zig:@F@" + cur_fn + "@__dupez" + std::to_string(tmp_counter++);
      ptr_sym.name = ptr_sym.id;
      ptr_sym.set_type(ptr_t);
      ptr_sym.lvalue = true;
      ptr_sym.file_local = true;
      ptr_sym.static_lifetime = false;
      ptr_sym.location = loc(e);
      ptr_sym.module = filename;
      const symbolt *ptr_added = context.move_symbol_to_context(ptr_sym);
      exprt ptr = symbol_expr(*ptr_added);
      pending_stmts_.push_back(code_declt(ptr));

      exprt alloc_len(exprt::plus, size_type());
      alloc_len.copy_to_operands(len, from_integer(BigInt(1), size_type()));

      exprt alloc_bytes(exprt::mult, size_type());
      alloc_bytes.copy_to_operands(
        alloc_len, from_integer(byte_size(elem), size_type()));
      code_function_callt malloc_call;
      malloc_call.lhs() = ptr;
      malloc_call.function() = symbol_expr(malloc_symbol());
      malloc_call.arguments().push_back(coerce(alloc_bytes, size_type()));
      malloc_call.location() = loc(e);
      pending_stmts_.push_back(malloc_call);

      exprt null_ptr = equality_exprt(ptr, gen_zero(ptr_t));

      exprt alloc_non_empty = binary_relation_exprt(
        alloc_len, "notequal", from_integer(BigInt(0), size_type()));
      code_blockt sentinel_block;
      exprt sentinel_addr(exprt::plus, ptr_t);
      sentinel_addr.copy_to_operands(ptr, coerce(len, index_type()));
      sentinel_block.copy_to_operands(code_assignt(
        dereference_exprt(sentinel_addr, ptr_t),
        from_integer(BigInt(0), elem)));

      code_ifthenelset sentinel_if;
      sentinel_if.cond() = and_exprt(alloc_non_empty, not_exprt(null_ptr));
      sentinel_if.then_case() = sentinel_block;
      sentinel_if.location() = loc(e);
      pending_stmts_.push_back(sentinel_if);

      struct_exprt slice(slice_t);
      slice.operands().push_back(ptr);
      slice.operands().push_back(len);

      struct_exprt result(result_t);
      result.operands().push_back(and_exprt(alloc_non_empty, null_ptr));
      result.operands().push_back(slice);
      return result;
    }

    if (callee == "dupe" || has_suffix(callee, ".dupe"))
    {
      if (args.size() != 2 || args[0].at("kind") != "ident")
        throw std::runtime_error("dupe expects a type and a slice");

      const typet elem = zig_type(args[0].at("name").get<std::string>());
      exprt src = convert_expr(args[1]);
      if (!is_slice(src.type()))
        throw std::runtime_error("dupe expects a slice argument");

      const typet ptr_t = pointer_typet(elem);
      const typet slice_t = slice_type(elem);
      if (src.type() != slice_t)
        throw std::runtime_error("dupe type does not match source slice");

      const typet result_t = error_union_type(slice_t);
      exprt len = member_exprt(src, "len", size_type());

      symbolt ptr_sym;
      ptr_sym.mode = "C";
      ptr_sym.id =
        "zig:@F@" + cur_fn + "@__dupe" + std::to_string(tmp_counter++);
      ptr_sym.name = ptr_sym.id;
      ptr_sym.set_type(ptr_t);
      ptr_sym.lvalue = true;
      ptr_sym.file_local = true;
      ptr_sym.static_lifetime = false;
      ptr_sym.location = loc(e);
      ptr_sym.module = filename;
      const symbolt *ptr_added = context.move_symbol_to_context(ptr_sym);
      exprt ptr = symbol_expr(*ptr_added);
      pending_stmts_.push_back(code_declt(ptr));

      exprt bytes(exprt::mult, size_type());
      bytes.copy_to_operands(len, from_integer(byte_size(elem), size_type()));
      code_function_callt malloc_call;
      malloc_call.lhs() = ptr;
      malloc_call.function() = symbol_expr(malloc_symbol());
      malloc_call.arguments().push_back(coerce(bytes, size_type()));
      malloc_call.location() = loc(e);
      pending_stmts_.push_back(malloc_call);

      code_blockt copy_block;
      const typet src_ptr_t =
        to_struct_type(src.type()).get_component("ptr").type();
      exprt src_ptr = member_exprt(src, "ptr", src_ptr_t);

      exprt null_ptr = equality_exprt(ptr, gen_zero(ptr_t));
      exprt non_empty = binary_relation_exprt(
        len, "notequal", from_integer(BigInt(0), size_type()));
      code_function_callt memcpy_call;
      memcpy_call.function() = symbol_expr(memcpy_symbol());
      memcpy_call.arguments().push_back(
        coerce(ptr, pointer_typet(empty_typet())));
      memcpy_call.arguments().push_back(
        coerce(src_ptr, pointer_typet(empty_typet())));
      memcpy_call.arguments().push_back(coerce(bytes, size_type()));
      memcpy_call.location() = loc(e);
      copy_block.move_to_operands(memcpy_call);

      code_ifthenelset copy_if;
      copy_if.cond() = and_exprt(non_empty, not_exprt(null_ptr));
      copy_if.then_case() = copy_block;
      copy_if.location() = loc(e);
      pending_stmts_.push_back(copy_if);

      struct_exprt slice(slice_t);
      slice.operands().push_back(ptr);
      slice.operands().push_back(len);

      struct_exprt result(result_t);
      result.operands().push_back(and_exprt(non_empty, null_ptr));
      result.operands().push_back(slice);
      return result;
    }

    if (callee == "realloc" || has_suffix(callee, ".realloc"))
    {
      if (args.size() != 2)
        throw std::runtime_error("realloc expects a slice and a length");

      exprt old_slice = convert_expr(args[0]);
      if (!is_slice(old_slice.type()))
        throw std::runtime_error("realloc expects a slice argument");

      const struct_typet &st = to_struct_type(old_slice.type());
      const typet ptr_t = st.get_component("ptr").type();
      const typet elem = ptr_t.subtype();
      const typet result_t = error_union_type(old_slice.type());
      exprt len = coerce(convert_expr(args[1]), size_type());

      symbolt ptr_sym;
      ptr_sym.mode = "C";
      ptr_sym.id =
        "zig:@F@" + cur_fn + "@__realloc" + std::to_string(tmp_counter++);
      ptr_sym.name = ptr_sym.id;
      ptr_sym.set_type(ptr_t);
      ptr_sym.lvalue = true;
      ptr_sym.file_local = true;
      ptr_sym.static_lifetime = false;
      ptr_sym.location = loc(e);
      ptr_sym.module = filename;
      const symbolt *ptr_added = context.move_symbol_to_context(ptr_sym);
      exprt ptr = symbol_expr(*ptr_added);
      pending_stmts_.push_back(code_declt(ptr));

      exprt bytes(exprt::mult, size_type());
      bytes.copy_to_operands(len, from_integer(byte_size(elem), size_type()));
      code_function_callt realloc_call;
      realloc_call.lhs() = ptr;
      realloc_call.function() = symbol_expr(realloc_symbol());
      realloc_call.arguments().push_back(coerce(
        member_exprt(old_slice, "ptr", ptr_t), pointer_typet(empty_typet())));
      realloc_call.arguments().push_back(coerce(bytes, size_type()));
      realloc_call.location() = loc(e);
      pending_stmts_.push_back(realloc_call);

      struct_exprt slice(old_slice.type());
      slice.operands().push_back(ptr);
      slice.operands().push_back(len);

      exprt non_empty = binary_relation_exprt(
        len, "notequal", from_integer(BigInt(0), size_type()));
      exprt null_ptr = equality_exprt(ptr, gen_zero(ptr_t));
      struct_exprt result(result_t);
      result.operands().push_back(and_exprt(non_empty, null_ptr));
      result.operands().push_back(slice);
      return result;
    }

    auto it = functions.find(callee);
    if (it == functions.end())
      throw std::runtime_error("call to unknown function: " + callee);
    const code_typet &ft = to_code_type(it->second->get_type());
    side_effect_expr_function_callt fcall;
    fcall.function() = symbol_expr(*it->second);
    fcall.type() = ft.return_type();
    const auto &params = ft.arguments();
    for (size_t i = 0; i < args.size(); ++i)
    {
      exprt a = i < params.size() ? convert_expr(args[i], &params[i].type())
                                  : convert_expr(args[i]);
      if (i < params.size())
        a = coerce(a, params[i].type());
      fcall.arguments().push_back(a);
    }
    return fcall;
  }

  if (kind == "unsupported")
    throw std::runtime_error(
      "unsupported Zig expression node: " + e.value("what", std::string("?")));

  throw std::runtime_error("unsupported Zig expression kind: " + kind);
}

void zig_converter::build_harness()
{
  // Pick the entry function: --function, else `main`, else the only function.
  std::string entry = config.options.get_option("function");
  if (entry.empty())
  {
    if (functions.count("main"))
      entry = "main";
    else if (functions.size() == 1)
      entry = functions.begin()->first;
    else
      throw std::runtime_error(
        "no entry function: specify one with --function");
  }

  auto it = functions.find(entry);
  if (it == functions.end())
    throw std::runtime_error("entry function not found: " + entry);

  const symbolt &entry_sym = *it->second;
  const code_typet &ft = to_code_type(entry_sym.get_type());
  locationt l = entry_sym.location;

  code_blockt main_body;

  // Declare a nondeterministic local for each parameter (an undeclared-value
  // local is explored over all values by symex) and pass them to the entry.
  auto make_local = [&](const typet &t)
  {
    symbolt s;
    s.mode = "C";
    s.id = "zig::harness::v" + std::to_string(tmp_counter++);
    s.name = s.id;
    s.set_type(t);
    s.lvalue = true;
    s.file_local = true;
    s.static_lifetime = false;
    s.location = l;
    s.module = filename;
    const symbolt *added = context.move_symbol_to_context(s);
    code_declt decl(symbol_expr(*added));
    decl.location() = l;
    main_body.move_to_operands(decl);
    return added;
  };

  code_function_callt call;
  call.function() = symbol_expr(entry_sym);
  for (const auto &arg : ft.arguments())
  {
    if (is_slice(arg.type()))
    {
      // Back the slice with ESBMC's core heap model: pass
      // { ptr: malloc(len * sizeof(elem)), len }. Slice indexing still emits
      // Zig's `i < len` assertion separately (see the slice case in
      // convert_expr); the malloc object adds core pointer/object bounds.
      const struct_typet &st = to_struct_type(arg.type());
      const typet ptr_t = st.get_component("ptr").type();
      const typet elem = ptr_t.subtype();

      const symbolt *len = make_local(size_type());
      const symbolt *ptr = make_local(ptr_t);
      const symbolt *sl = make_local(arg.type());

      main_body.copy_to_operands(code_assumet(binary_relation_exprt(
        symbol_expr(*len), "<=", from_integer(BigInt(4096), size_type()))));

      exprt alloc_len = symbol_expr(*len);
      if (is_sentinel_slice(arg.type()))
      {
        alloc_len = exprt(exprt::plus, size_type());
        alloc_len.copy_to_operands(
          symbol_expr(*len), from_integer(BigInt(1), size_type()));
      }

      exprt bytes(exprt::mult, size_type());
      bytes.copy_to_operands(
        alloc_len, from_integer(byte_size(elem), size_type()));
      emit_malloc(main_body, symbol_expr(*ptr), bytes, l);

      exprt empty =
        equality_exprt(alloc_len, from_integer(BigInt(0), size_type()));
      exprt non_null =
        binary_relation_exprt(symbol_expr(*ptr), "notequal", gen_zero(ptr_t));
      main_body.copy_to_operands(code_assumet(or_exprt(empty, non_null)));

      if (is_sentinel_slice(arg.type()))
      {
        exprt sentinel_addr(exprt::plus, ptr_t);
        sentinel_addr.copy_to_operands(
          symbol_expr(*ptr), coerce(symbol_expr(*len), index_type()));
        exprt sentinel_value = from_integer(
          string2integer(arg.type().get("#sentinel").as_string()), elem);
        main_body.copy_to_operands(code_assignt(
          dereference_exprt(sentinel_addr, ptr_t), sentinel_value));
      }

      main_body.copy_to_operands(code_assignt(
        member_exprt(symbol_expr(*sl), "ptr", ptr_t), symbol_expr(*ptr)));
      main_body.copy_to_operands(code_assignt(
        member_exprt(symbol_expr(*sl), "len", size_type()), symbol_expr(*len)));
      call.arguments().push_back(symbol_expr(*sl));
    }
    else
    {
      const symbolt *a = make_local(arg.type());
      // An enum parameter only ranges over its declared values.
      if (is_enum(arg.type()))
      {
        const std::string ename = arg.type().get("tag").as_string().substr(5);
        main_body.copy_to_operands(code_assumet(binary_relation_exprt(
          symbol_expr(*a),
          "<",
          from_integer(BigInt(enum_values[ename].size()), arg.type()))));
      }
      call.arguments().push_back(symbol_expr(*a));
    }
  }
  call.location() = l;
  main_body.move_to_operands(call);

  code_typet main_type;
  main_type.return_type() = empty_typet();

  symbolt main_symbol;
  main_symbol.mode = "C";
  main_symbol.id = "__ESBMC_main";
  main_symbol.name = "__ESBMC_main";
  main_symbol.set_type(main_type);
  main_symbol.lvalue = true;
  main_symbol.is_extern = false;
  main_symbol.file_local = false;
  main_symbol.location = l;
  main_symbol.module = filename;
  main_symbol.set_value(std::move(main_body));

  if (context.find_symbol("__ESBMC_main") != nullptr)
    throw std::runtime_error("__ESBMC_main is already defined");
  context.move_symbol_to_context(main_symbol);
}
