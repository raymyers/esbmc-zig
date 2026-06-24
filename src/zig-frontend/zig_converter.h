#pragma once

#include <util/context.h>
#include <util/std_code.h>
#include <util/std_expr.h>

#include <nlohmann/json.hpp>

#include <map>
#include <string>

// Minimal Zig -> IRep2 converter for the first milestone: a `main` function
// whose body is a sequence of integer declarations and `assert(...)` calls over
// integer arithmetic. Builds a single `__ESBMC_main` entry symbol (ESBMC's
// universal whole-program entry).
class zig_converter
{
public:
  zig_converter(contextt &_context, const nlohmann::json &_ast)
    : context(_context), ast(_ast)
  {
  }

  void convert();

private:
  exprt convert_expr(const nlohmann::json &expr);
  exprt to_bool(const exprt &expr);

  contextt &context;
  const nlohmann::json &ast;
  std::string filename;
  // Declared variables in `main`, keyed by name.
  std::map<std::string, const symbolt *> locals;
};
