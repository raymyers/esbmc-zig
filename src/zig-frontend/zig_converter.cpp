#include <zig-frontend/zig_converter.h>

#include <util/arith_tools.h>
#include <util/c_types.h>
#include <util/expr_util.h>
#include <util/std_types.h>

#include <map>
#include <stdexcept>

// All integers in this milestone are modelled as C `int` (32-bit signed).
static typet zig_int_type()
{
  return int_type();
}

void zig_converter::convert()
{
  filename = ast.value("filename", std::string("zig"));

  locationt location;
  location.set_file(filename);

  code_blockt body;

  for (const auto &stmt : ast.at("statements"))
  {
    const std::string kind = stmt.at("kind").get<std::string>();

    if (kind == "decl")
    {
      const std::string name = stmt.at("name").get<std::string>();
      const std::string id = "zig::main::" + name;

      if (context.find_symbol(id) != nullptr)
        throw std::runtime_error("duplicate Zig declaration: " + name);

      // Resolve the initializer before recording the local, so a decl cannot
      // refer to itself (`const x = x;` must fail as an unknown identifier).
      exprt value = convert_expr(stmt.at("value"));

      symbolt symbol;
      symbol.mode = "C";
      symbol.set_type(zig_int_type());
      symbol.name = name;
      symbol.id = id;
      symbol.lvalue = true;
      symbol.static_lifetime = false;
      symbol.file_local = true;
      symbol.is_extern = false;
      symbol.location = location;
      symbol.module = filename;

      const symbolt *added = context.move_symbol_to_context(symbol);
      locals[name] = added;

      exprt sym = symbol_expr(*added);
      code_declt decl(sym);
      decl.location() = location;
      body.move_to_operands(decl);

      code_assignt assign(sym, value);
      assign.location() = location;
      body.move_to_operands(assign);
    }
    else if (kind == "assert")
    {
      exprt cond = to_bool(convert_expr(stmt.at("cond")));
      code_assertt assertion(cond);
      assertion.location() = location;
      body.move_to_operands(assertion);
    }
    else
    {
      throw std::runtime_error("unsupported Zig statement kind: " + kind);
    }
  }

  // Build the universal entry symbol __ESBMC_main.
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
  main_symbol.location = location;
  main_symbol.module = filename;
  main_symbol.set_value(std::move(body));

  if (context.find_symbol("__ESBMC_main") != nullptr)
    throw std::runtime_error("__ESBMC_main is already defined");
  context.move_symbol_to_context(main_symbol);
}

exprt zig_converter::convert_expr(const nlohmann::json &expr)
{
  const std::string kind = expr.at("kind").get<std::string>();

  if (kind == "int")
    return from_integer(BigInt(expr.at("value").get<long>()), zig_int_type());

  if (kind == "ident")
  {
    const std::string name = expr.at("name").get<std::string>();
    auto it = locals.find(name);
    if (it == locals.end())
      throw std::runtime_error("unknown Zig identifier: " + name);
    return symbol_expr(*it->second);
  }

  if (kind == "binop")
  {
    const std::string op = expr.at("op").get<std::string>();
    exprt lhs = convert_expr(expr.at("lhs"));
    exprt rhs = convert_expr(expr.at("rhs"));

    if (op == "+" || op == "-" || op == "*" || op == "/")
    {
      irep_idt id = op == "+"   ? exprt::plus
                    : op == "-" ? exprt::minus
                    : op == "*" ? exprt::mult
                                : exprt::div;
      exprt result(id, zig_int_type());
      result.copy_to_operands(lhs, rhs);
      return result;
    }

    // Relational operators yield a boolean.
    irep_idt id = op == "=="   ? exprt::equality
                  : op == "!=" ? irep_idt("notequal")
                  : op == "<"  ? irep_idt("<")
                  : op == "<=" ? irep_idt("<=")
                  : op == ">"  ? irep_idt(">")
                  : op == ">=" ? irep_idt(">=")
                               : irep_idt();
    if (id == irep_idt())
      throw std::runtime_error("unsupported Zig operator: " + op);

    return binary_relation_exprt(lhs, id, rhs);
  }

  throw std::runtime_error("unsupported Zig expression kind: " + kind);
}

exprt zig_converter::to_bool(const exprt &expr)
{
  if (expr.type().is_bool())
    return expr;

  // Zig `assert` takes a bool; if we were handed an integer expression, compare
  // it against zero so the guard is well-typed.
  exprt zero = from_integer(BigInt(0), expr.type());
  return binary_relation_exprt(expr, "notequal", zero);
}
