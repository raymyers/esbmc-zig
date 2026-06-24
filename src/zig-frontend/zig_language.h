#pragma once

#include <util/language.h>

#include <nlohmann/json.hpp>

class zig_languaget : public languaget
{
public:
  bool parse(const std::string &path) override;

  bool final(contextt &context) override;

  bool typecheck(contextt &context, const std::string &module) override;

  void show_parse(std::ostream &out) override;

  bool from_expr(
    const exprt &expr,
    std::string &code,
    const namespacet &ns,
    unsigned flags) override;

  bool from_type(
    const typet &type,
    std::string &code,
    const namespacet &ns,
    unsigned flags) override;

  std::string id() const override
  {
    return "zig";
  }

  languaget *new_language() const override
  {
    return new zig_languaget;
  }

private:
  std::string ast_output_dir;
  nlohmann::json ast;
};

languaget *new_zig_language();
