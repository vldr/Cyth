#include "checker.h"
#include "array.h"
#include "expression.h"
#include "lexer.h"
#include "main.h"
#include "map.h"
#include "memory.h"
#include "parser.h"
#include "statement.h"

typedef struct _TOKEN_LINK
{
  Token token;
  struct _TOKEN_LINK* previous;
} TokenLink;

typedef struct _ENVIRONMENT
{
  MapVarStmt variables;
  struct _ENVIRONMENT* parent;
} Environment;

static struct
{
  ArrayArrayStmt statements_list;
  ArrayLiteralArrayExpr literal_arrays;

  Environment* environment;
  Environment* global_environment;
  ArrayVarStmt global_locals;

  FuncStmt* function;
  ClassStmt* class;
  ClassTemplateStmt* class_template;
  IfStmt* cond;
  TokenLink* template;
  WhileStmt* loop;
  MatchStmt* match;
  AssignExpr* assignment;
  CallExpr* call;

  bool error;
  int errors;

  void (*error_callback)(const char* filename, int start_line, int start_column, int end_line,
                         int end_column, const char* message);
  void (*link_callback)(const char* ref_filename, int ref_line, int ref_column,
                        const char* def_filename, int def_line, int def_column, int length);
} checker;

static void check_statement(Stmt* statement, bool synchronize);
static DataType check_expression(Expr* expression);

static void init_function_declaration(FuncStmt* statement);
static void check_function_declaration(FuncStmt* statement);

static void init_class_declaration(ClassStmt* statement);
static void init_class_declaration_body(ClassStmt* statement);
static void check_class_declaration(ClassStmt* statement);

static bool analyze_statement(Stmt* statement);
static bool analyze_statements(ArrayStmt statements);

static bool autocast(Expr** expression, DataType* from, DataType* to);

static const char* data_type_token_to_string(DataTypeToken type, ArrayChar* string);
static DataType data_type_token_to_data_type(DataTypeToken type);

static void error(Token token, const char* message)
{
  if (checker.template)
  {
    TokenLink* template = checker.template;
    while (template)
    {
      message = memory_sprintf("%s\n* occurred when creating %s at %s%s%d:%d", message,
                               template->token.lexeme,
                               template->token.filename ? template->token.filename : "",
                               template->token.filename ? ":" : "", template->token.start_line,
                               template->token.start_column);

      template = template->previous;
    }
  }

  if (!checker.error)
    if (checker.error_callback)
      checker.error_callback(token.filename ? token.filename : "", token.start_line,
                             token.start_column, token.end_line, token.end_column, message);

  checker.error = true;
  checker.errors++;
}

static void link(Token reference, Token definition, int reference_length)
{
  if (checker.link_callback)
    checker.link_callback(reference.filename ? reference.filename : "", reference.start_line,
                          reference.start_column, definition.filename ? definition.filename : "",
                          definition.start_line, definition.start_column, reference_length);
}

static void error_type_mismatch(Token token, DataType expected, DataType got)
{
  error(token, memory_sprintf("Mismatched types, expected '%s' but got '%s'.",
                              data_type_to_string(expected), data_type_to_string(got)));
}

static void error_should_not_return_value_in_top_level(Token token)
{
  error(token, "Should not return a value here.");
}

static void error_should_not_return_value(Token token, const char* function_name)
{
  error(token, memory_sprintf("Void function '%s' should not return a value.", function_name));
}

static void error_should_return_value(Token token, const char* function_name)
{
  error(token, memory_sprintf("Non-void function '%s' should return a value.", function_name));
}

static void error_operation_not_defined(Token token, DataType data_type)
{
  error(token, memory_sprintf("Operator '%s' is not defined for '%s'.", token.lexeme,
                              data_type_to_string(data_type)));
}

static void error_unknown_operation(Token token)
{
  error(token, memory_sprintf("Operator '%s' is not valid.", token.lexeme));
}

static void error_missing_operator_overload(Token token, DataType left_data_type,
                                            DataType right_data_type, const char* function_name)
{
  error(token, memory_sprintf("Operator '%s' is not defined for '%s' and '%s' (missing %s method).",
                              token.lexeme, data_type_to_string(left_data_type),
                              data_type_to_string(right_data_type), function_name));
}

static void error_name_already_exists(Token token, const char* name)
{
  error(token, memory_sprintf("The name '%s' already exists.", name));
}

static void error_missing_template_types(Token token)
{
  error(token, "Missing template types here.");
}

static void error_type_cannot_be_void(Token token)
{
  error(token, "The type cannot be 'void' here.");
}

static void error_cannot_find_name(Token token, const char* name)
{
  error(token, memory_sprintf("Undeclared identifier '%s'.", name));
}

static void error_name_inaccessible(Token token, const char* name)
{
  error(token, memory_sprintf("Cannot access '%s' because it is inaccessible.", name));
}

static void error_cannot_access_name_outside_function(Token token, const char* name)
{
  error(token, memory_sprintf("Cannot access '%s' because it is outside of the function.", name));
}

static void error_cannot_find_member_name(Token token, const char* name, DataType data_type)
{
  error(token,
        memory_sprintf("No member named '%s' in '%s'.", name, data_type_to_string(data_type)));
}

static void error_cannot_find_type(Token token, const char* name)
{
  error(token, memory_sprintf("Undeclared type '%s'.", name));
}

static void error_not_a_template_type(Token token, const char* name)
{
  error(token, memory_sprintf("'%s' is not a template type.", name));
}

static void error_not_a_type(Token token, const char* name)
{
  error(token, memory_sprintf("The name '%s' is not a type.", name));
}

static void error_invalid_template_arity(Token token, int expected, int got)
{
  error(token, memory_sprintf("Expected %d template %s but got %d.", expected,
                              expected == 1 ? "argument" : "arguments", got));
}

static void error_recursive_template_type(Token token, const char* name)
{
  error(token, memory_sprintf("Cannot instiantiate '%s' template, recursion limit reached.", name));
}

static void error_not_callable(Token token)
{
  error(token, "The expression is not callable.");
}

static void error_not_an_object(Token token)
{
  error(token, "The expression is not an object.");
}

static void error_not_indexable(Token token, DataType data_type)
{
  error(token, memory_sprintf("Cannot index into type '%s'.", data_type_to_string(data_type)));
}

static void error_not_indexable_missing_overload(Token token, DataType index_data_type,
                                                 DataType value_data_type)
{
  if (checker.assignment)
    error(token, memory_sprintf("The object cannot be indexed and assigned to, missing "
                                "'__set__' method that takes '%s' and '%s'.",
                                data_type_to_string(index_data_type),
                                data_type_to_string(value_data_type)));
  else
    error(token,
          memory_sprintf("The object cannot be indexed, missing '__get__' method that takes '%s'.",
                         data_type_to_string(index_data_type)));
}

static void error_index_not_an_integral(Token token)
{
  error(token, "The index must be an 'int', 'uint', 'long' or 'ulong'.");
}

static void error_not_assignable(Token token)
{
  error(token, "The expression is not assignable.");
}

static void error_unexpected_class(Token token)
{
  error(token, "A class declaration is not allowed here.");
}

static void error_unexpected_continue(Token token)
{
  error(token, "A continue statement can only appear inside a loop.");
}

static void error_unexpected_break(Token token)
{
  error(token, "A break statement can only appear inside a loop.");
}

static void error_condition_is_not_bool(Token token)
{
  error(token, "The condition expression must evaluate to a boolean.");
}

static void error_invalid_initializer_return_type(Token token)
{
  error(token, "The return type of '__init__' must be 'void'.");
}

static void error_invalid_str_return_type(Token token)
{
  error(token, "The return type of '__str__' must be 'string'.");
}

static void error_invalid_get_arity(Token token)
{
  error(token, "The '__get__' method must have one argument.");
}

static void error_invalid_set_arity(Token token)
{
  error(token, "The '__set__' method must have two arguments.");
}

static void error_invalid_str_arity(Token token)
{
  error(token, "The '__str__' method must have no arguments.");
}

static void error_invalid_binary_arity(Token token, const char* name)
{
  error(token, memory_sprintf("The '%s' method must have one argument.", name));
}

static void error_invalid_arity(Token token, int expected, int got)
{
  error(token, memory_sprintf("Expected %d %s but got %d.", expected,
                              expected == 1 ? "parameter" : "parameters", got));
}

static void error_invalid_one_or_more_arity(Token token, int got)
{
  error(token, memory_sprintf("Expected 0 or 1 parameter but got %d.", got));
}

static void error_invalid_type_conversion(Token token, DataType from, DataType to)
{
  error(token, memory_sprintf("Invalid type conversion from '%s' to '%s'.",
                              data_type_to_string(from), data_type_to_string(to)));
}

static void error_imported_functions_cannot_have_bodies(Token token)
{
  error(token, "An imported function cannot have a body.");
}

static void error_no_return(Token token)
{
  error(token, "Non-void function must return a value.");
}

static void error_array_type_is_unresolved(Token token)
{
  error(token, "The array type is unresolved; add a cast to declare its type.");
}

static void error_type_is_not_assignable(Token token, DataType from, DataType to)
{
  error(token, memory_sprintf("The type '%s' is not assignable to '%s'.", data_type_to_string(from),
                              data_type_to_string(to)));
}

static void error_ternary_type_mismatch(Token token, DataType left, DataType right)
{
  error(token, memory_sprintf("The ternary true type '%s' doesn't match the false type '%s'.",
                              data_type_to_string(left), data_type_to_string(right)));
}

static void error_cannot_find_suitable_overload(Token name, DataType data_type)
{
  error(name,
        memory_sprintf("Cannot find a suitable overload: %s", data_type_to_string(data_type)));
}

static void error_overload_conflict(Token token, const char* name)
{
  error(token, memory_sprintf(
                 "Cannot overload '%s', parameter types conflict with another function.", name));
}

static void error_ambiguous_call(Token token, const char* name)
{
  error(token, memory_sprintf("Call of overloaded '%s' is ambiguous; "
                              "parameter types conflict with another function.",
                              name));
}

static void error_case_already_exists(Token token, DataType data_type)
{
  error(token, memory_sprintf("A case for '%s' already exists.", data_type_to_string(data_type)));
}

static void error_only_any_and_template_type(Token token, DataType data_type)
{
  error(token, memory_sprintf("Cannot match on '%s', only 'any' and template types are supported.",
                              data_type_to_string(data_type)));
}

static void error_name_cannot_appear_after_type_when_template_type(Token token)
{
  error(token, memory_sprintf("A name cannot be appear here when matching on a template type."));
}

static void error_unexpected_import(Token token)
{
  error(token, "An 'import' statement can only appear inside the top-level scope.");
}

static void error_unexpected_alias(Token token)
{
  error(token, "An 'alias' statement can only appear inside the top-level scope.");
}

static void error_unexpected_any(Token token)
{
  error(token, "An 'any' statement can only appear inside the top-level scope.");
}

static void error_is_only_works_on_any(Token token)
{
  error(token, "The 'is' statement cannot be used on this type.");
}

static void error_duplicate_any_type(Token token, const char* data_type_string)
{
  error(token, memory_sprintf("The type '%s' already exists.", data_type_string));
}

static void error_not_compatible_with_any(Token token, const char* data_type_string)
{
  error(token, memory_sprintf("The type '%s' cannot be used.", data_type_string));
}

static void error_match_not_exhaustive(Token token, ArrayStr missing_cases)
{
  const char* message = "Not all cases covered, add a 'default' case or these:";

  const char* missing_case;
  array_foreach(&missing_cases, missing_case)
  {
    message = memory_sprintf("%s%s'%s'", message, _i == 0 ? " " : ", ", missing_case);
  }

  error(token, message);
}

static Environment* environment_init(Environment* parent)
{
  Environment* environment = ALLOC(Environment);
  environment->parent = parent;
  map_init_var_stmt(&environment->variables, 0, 0);

  return environment;
}

static bool environment_check_variable(Environment* environment, const char* name)
{
  return map_get_var_stmt(&environment->variables, name) != NULL;
}

static VarStmt* environment_get_variable(Environment* environment, const char* name)
{
  while (environment)
  {
    VarStmt* variable = map_get_var_stmt(&environment->variables, name);
    if (variable)
      return variable;

    environment = environment->parent;
  }

  return NULL;
}

static void environment_set_variable(Environment* environment, const char* name, VarStmt* variable)
{
  map_put_var_stmt(&environment->variables, name, variable);
}

static inline int align(int value, int alignment)
{
  return ((value + alignment - 1) / alignment) * alignment;
}

ArrayVarStmt checker_global_locals(void)
{
  return checker.global_locals;
}

const char* function_data_type_to_string(const char* name, DataType data_type,
                                         bool include_return_type)
{
  switch (data_type.type)
  {
  case TYPE_FUNCTION:
  case TYPE_FUNCTION_MEMBER: {
    unsigned int offset = data_type.type == TYPE_FUNCTION_MEMBER ? 1 : 0;
    FuncStmt* function = data_type.type == TYPE_FUNCTION_MEMBER ? data_type.function_member.function
                                                                : data_type.function;

    ArrayChar string;
    array_init(&string);

    const char* c = name;
    while (*c)
      array_add(&string, *c++);

    if (include_return_type)
    {
      array_add(&string, '.');

      c = data_type_to_string(function->data_type);
      while (*c)
        array_add(&string, *c++);
    }
    array_add(&string, '(');

    for (unsigned int i = offset; i < function->parameters.size; i++)
    {
      c = data_type_to_string(function->parameters.elems[i]->data_type);
      while (*c)
        array_add(&string, *c++);

      if (i < function->parameters.size - 1)
      {
        array_add(&string, ',');
        array_add(&string, ' ');
      }
    }

    array_add(&string, ')');
    array_add(&string, '\0');

    return string.elems;
  }
  default:
    UNREACHABLE("Unexpected function data type");
  }
}

const char* data_type_to_string(DataType data_type)
{
  switch (data_type.type)
  {
  case TYPE_VOID:
    return "void";
  case TYPE_NULL:
    return "null";
  case TYPE_BOOL:
    return "bool";
  case TYPE_CHAR:
    return "char";
  case TYPE_INTEGER:
    return "int";
  case TYPE_UNSIGNED_INTEGER:
    return "uint";
  case TYPE_LONG:
    return "long";
  case TYPE_UNSIGNED_LONG:
    return "ulong";
  case TYPE_FLOAT:
    return "float";
  case TYPE_DOUBLE:
    return "double";
  case TYPE_STRING:
    return "string";
  case TYPE_ALIAS:
    return data_type_to_string(*data_type.alias.data_type);
  case TYPE_OBJECT:
    return data_type.class->name.lexeme;
  case TYPE_ANY:
    return data_type.any->name.lexeme;
  case TYPE_PROTOTYPE:
    return memory_sprintf("class %s", data_type.class->name.lexeme);
  case TYPE_FUNCTION_TEMPLATE:
  case TYPE_PROTOTYPE_TEMPLATE: {
    ArrayChar string;
    array_init(&string);

    ArrayToken types;
    const char* name;
    const char* prefix;

    if (data_type.type == TYPE_PROTOTYPE_TEMPLATE)
    {
      types = data_type.class_template->types;
      name = data_type.class_template->name.lexeme;
      prefix = "class ";
    }
    else
    {
      types = data_type.function_template.function->types;
      name = "";
      prefix = data_type_token_to_string(data_type.function_template.function->type, NULL);
    }

    const char* c = prefix;
    while (*c)
      array_add(&string, *c++);

    c = name;
    while (*c)
      array_add(&string, *c++);

    array_add(&string, '<');

    for (unsigned i = 0; i < types.size; i++)
    {
      const char* c = types.elems[i].lexeme;
      while (*c)
        array_add(&string, *c++);

      if (i < types.size - 1)
      {
        array_add(&string, ',');
        array_add(&string, ' ');
      }
    }

    array_add(&string, '>');

    if (data_type.type == TYPE_FUNCTION_TEMPLATE)
    {
      array_add(&string, '(');

      DataTypeToken data_type_token;
      array_foreach(&data_type.function_template.function->parameters, data_type_token)
      {
        const char* c = data_type_token_to_string(data_type_token, NULL);
        while (*c)
          array_add(&string, *c++);

        if (_i + 1 != data_type.function_template.function->parameters.size)
        {
          array_add(&string, ',');
          array_add(&string, ' ');
        }
      }

      array_add(&string, ')');
    }

    array_add(&string, '\0');

    return string.elems;
  }
  case TYPE_FUNCTION:
  case TYPE_FUNCTION_MEMBER:
  case TYPE_FUNCTION_INTERNAL:
  case TYPE_FUNCTION_POINTER: {
    DataType return_data_type;
    ArrayDataType parameter_types;
    expand_function_data_type(data_type, &return_data_type, &parameter_types);

    ArrayChar string;
    array_init(&string);

    const char* c = data_type_to_string(return_data_type);
    while (*c)
      array_add(&string, *c++);

    array_add(&string, '(');

    for (unsigned int i = 0; i < parameter_types.size; i++)
    {
      const char* c = data_type_to_string(parameter_types.elems[i]);
      while (*c)
        array_add(&string, *c++);

      if (i < parameter_types.size - 1)
      {
        array_add(&string, ',');
        array_add(&string, ' ');
      }
    }

    array_add(&string, ')');
    array_add(&string, '\0');

    return string.elems;
  }
  case TYPE_ARRAY: {
    ArrayChar string;
    array_init(&string);

    const char* c = data_type_to_string(*data_type.array.data_type);
    while (*c)
      array_add(&string, *c++);

    for (int i = 0; i < *data_type.array.count; i++)
    {
      array_add(&string, '[');
      array_add(&string, ']');
    }

    array_add(&string, '\0');

    return string.elems;
  }
  case TYPE_FUNCTION_GROUP: {
    ArrayChar string;
    array_init(&string);

    for (unsigned int i = 0; i < data_type.function_group.size; i++)
    {
      const char* c = data_type_to_string(data_type.function_group.elems[i]);
      while (*c)
        array_add(&string, *c++);

      if (i + 1 != data_type.function_group.size)
      {
        array_add(&string, ',');
        array_add(&string, ' ');
      }
    }

    array_add(&string, '\0');

    return string.elems;
  }
  }

  UNREACHABLE("Unexpected data type to string");
}

void expand_function_data_type(DataType data_type, DataType* return_data_type,
                               ArrayDataType* parameter_types)
{
  assert(data_type.type == TYPE_FUNCTION || data_type.type == TYPE_FUNCTION_INTERNAL ||
         data_type.type == TYPE_FUNCTION_MEMBER || data_type.type == TYPE_FUNCTION_POINTER);

  array_init(parameter_types);

  if (data_type.type == TYPE_FUNCTION || data_type.type == TYPE_FUNCTION_MEMBER)
  {
    FuncStmt* function =
      data_type.type == TYPE_FUNCTION ? data_type.function : data_type.function_member.function;

    for (unsigned int i = 0; i < function->parameters.size; i++)
      array_add(parameter_types, function->parameters.elems[i]->data_type);

    *return_data_type = function->data_type;
  }
  else
  {
    *parameter_types = data_type.function_internal.parameter_types;
    *return_data_type = *data_type.function_internal.return_type;
  }
}

bool equal_data_type(DataType left, DataType right)
{
  if (left.type == TYPE_OBJECT && right.type == TYPE_OBJECT)
    return left.class == right.class;

  if (left.type == TYPE_ANY && right.type == TYPE_ANY)
    return left.any == right.any;

  if (left.type == TYPE_ARRAY && right.type == TYPE_ARRAY)
    return *left.array.count == *right.array.count &&
           equal_data_type(*left.array.data_type, *right.array.data_type);

  if ((left.type == TYPE_FUNCTION || left.type == TYPE_FUNCTION_MEMBER ||
       left.type == TYPE_FUNCTION_INTERNAL || left.type == TYPE_FUNCTION_POINTER) &&
      (right.type == TYPE_FUNCTION || right.type == TYPE_FUNCTION_MEMBER ||
       right.type == TYPE_FUNCTION_INTERNAL || right.type == TYPE_FUNCTION_POINTER))
  {
    DataType left_return_data_type;
    ArrayDataType left_parameter_types;
    expand_function_data_type(left, &left_return_data_type, &left_parameter_types);

    DataType right_return_data_type;
    ArrayDataType right_parameter_types;
    expand_function_data_type(right, &right_return_data_type, &right_parameter_types);

    if (!equal_data_type(left_return_data_type, right_return_data_type))
      return false;

    if (left_parameter_types.size != right_parameter_types.size)
      return false;

    for (unsigned int i = 0; i < left_parameter_types.size; i++)
      if (!equal_data_type(array_at(&left_parameter_types, i), array_at(&right_parameter_types, i)))
        return false;

    return true;
  }

  return left.type == right.type;
}

bool nullable_data_type(DataType data_type)
{
  return data_type.type == TYPE_ANY || data_type.type == TYPE_OBJECT ||
         data_type.type == TYPE_NULL || data_type.type == TYPE_FUNCTION_POINTER;
}

bool boolable_data_type(DataType data_type)
{
  return nullable_data_type(data_type) || data_type.type == TYPE_ARRAY ||
         data_type.type == TYPE_INTEGER || data_type.type == TYPE_UNSIGNED_INTEGER ||
         data_type.type == TYPE_LONG || data_type.type == TYPE_UNSIGNED_LONG ||
         data_type.type == TYPE_STRING || data_type.type == TYPE_BOOL;
}

bool assignable_to_any(DataType destination, DataType source)
{
  assert(destination.type == TYPE_ANY);

  if (destination.type == TYPE_ANY)
  {
    if (source.type == TYPE_NULL)
      return true;

    if (equal_data_type(destination, source))
      return true;

    DataType data_type;
    array_foreach(&destination.any->data_types, data_type)
    {
      if (equal_data_type(data_type, source))
        return true;
    }
  }

  return false;
}

bool assignable_data_type(DataType destination, DataType source)
{
  switch (destination.type)
  {
  case TYPE_ANY:
    return assignable_to_any(destination, source);

  case TYPE_OBJECT:
  case TYPE_FUNCTION_POINTER:
    return source.type == TYPE_NULL;

  case TYPE_INTEGER:
  case TYPE_UNSIGNED_INTEGER:
  case TYPE_UNSIGNED_LONG:
    return source.type == TYPE_CHAR;

  case TYPE_LONG:
    return source.type == TYPE_INTEGER || source.type == TYPE_CHAR;

  default:
    return false;
  }
}

int size_data_type(DataType data_type)
{
  switch (data_type.type)
  {
  case TYPE_VOID:
  case TYPE_NULL:
  case TYPE_ALIAS:
  case TYPE_FUNCTION:
  case TYPE_FUNCTION_MEMBER:
  case TYPE_FUNCTION_INTERNAL:
  case TYPE_FUNCTION_TEMPLATE:
  case TYPE_FUNCTION_GROUP:
  case TYPE_PROTOTYPE:
  case TYPE_PROTOTYPE_TEMPLATE:
    return 1;
  case TYPE_BOOL:
    return sizeof(bool);
  case TYPE_CHAR:
    return sizeof(char);
  case TYPE_INTEGER:
  case TYPE_UNSIGNED_INTEGER:
    return sizeof(int);
  case TYPE_FLOAT:
    return sizeof(float);
  case TYPE_DOUBLE:
    return sizeof(double);
  case TYPE_STRING:
  case TYPE_OBJECT:
  case TYPE_ARRAY:
  case TYPE_ANY:
  case TYPE_FUNCTION_POINTER:
  case TYPE_LONG:
  case TYPE_UNSIGNED_LONG:
    return sizeof(uint64_t);
  }
  UNREACHABLE("Unexpected data type size");
}

DataType array_data_type_element(DataType array_data_type)
{
  assert(array_data_type.type == TYPE_ARRAY);
  assert(*array_data_type.array.count >= 1);

  if (*array_data_type.array.count == 1)
  {
    return *array_data_type.array.data_type;
  }
  else
  {
    DataType element_data_type = DATA_TYPE(TYPE_ARRAY);
    element_data_type.array.data_type = array_data_type.array.data_type;
    element_data_type.array.count = ALLOC(unsigned char);
    *element_data_type.array.count = *array_data_type.array.count - 1;

    return element_data_type;
  }
}

static bool is_int_data_type(DataType data_type)
{
  return data_type.type == TYPE_INTEGER || data_type.type == TYPE_UNSIGNED_INTEGER ||
         data_type.type == TYPE_LONG || data_type.type == TYPE_UNSIGNED_LONG;
}

static bool is_float_data_type(DataType data_type)
{
  return data_type.type == TYPE_FLOAT || data_type.type == TYPE_DOUBLE;
}

static bool can_retype_literal(Expr* expr, DataType target)
{
  switch (expr->type)
  {
  case EXPR_LITERAL: {
    DataType from = expr->literal.data_type;
    if (from.type == target.type)
      return true;

    if (is_int_data_type(from))
    {
      uint64_t value = expr->literal.integer;

      switch (target.type)
      {
      case TYPE_CHAR:
        return value <= UINT8_MAX;

      case TYPE_INTEGER:
        return value <= INT32_MAX;

      case TYPE_UNSIGNED_INTEGER:
        return value <= UINT32_MAX;

      case TYPE_LONG:
      case TYPE_UNSIGNED_LONG:
        return true;

      case TYPE_FLOAT:
      case TYPE_DOUBLE:
        return true;

      default:
        return false;
      }
    }

    if (from.type == TYPE_FLOAT)
      return target.type == TYPE_DOUBLE;

    return false;
  }

  case EXPR_GROUP:
    return can_retype_literal(expr->group.expr, target);

  case EXPR_UNARY:
    if (expr->unary.op.type == TOKEN_MINUS)
      return (is_int_data_type(target) || is_float_data_type(target)) &&
             can_retype_literal(expr->unary.expr, target);

    if (expr->unary.op.type == TOKEN_TILDE)
      return is_int_data_type(target) && can_retype_literal(expr->unary.expr, target);

    return false;

  case EXPR_BINARY:
    if (expr->binary.function != NULL)
      return false;

    switch (expr->binary.op.type)
    {
    case TOKEN_PLUS:
    case TOKEN_MINUS:
    case TOKEN_STAR:
    case TOKEN_SLASH:
      if (!is_int_data_type(target) && !is_float_data_type(target))
        return false;

      break;
    case TOKEN_PERCENT:
    case TOKEN_AMPERSAND:
    case TOKEN_PIPE:
    case TOKEN_CARET:
    case TOKEN_LESS_LESS:
    case TOKEN_GREATER_GREATER:
      if (!is_int_data_type(target))
        return false;
      break;

    default:
      return false;
    }

    return can_retype_literal(expr->binary.left, target) &&
           can_retype_literal(expr->binary.right, target);

  case EXPR_IF:
    return can_retype_literal(expr->cond.left, target) &&
           can_retype_literal(expr->cond.right, target);

  default:
    return false;
  }
}

static void retype_literal(Expr* expr, DataType target)
{
  switch (expr->type)
  {
  case EXPR_LITERAL:
    if (is_int_data_type(expr->literal.data_type) && is_float_data_type(target))
      expr->literal.floating = (double)expr->literal.integer;

    expr->literal.data_type = target;
    break;

  case EXPR_GROUP:
    retype_literal(expr->group.expr, target);

    expr->group.data_type = target;
    break;

  case EXPR_UNARY:
    retype_literal(expr->unary.expr, target);

    expr->unary.data_type = target;
    break;

  case EXPR_BINARY:
    retype_literal(expr->binary.left, target);
    retype_literal(expr->binary.right, target);

    expr->binary.left_data_type = target;
    expr->binary.right_data_type = target;
    expr->binary.return_data_type = target;
    break;

  case EXPR_IF:
    retype_literal(expr->cond.left, target);
    retype_literal(expr->cond.right, target);

    expr->cond.data_type = target;
    break;

  default:
    UNREACHABLE("Unexpected retype expression");
  }
}

static void data_type_inference(Expr** source_expression, DataType* source, DataType* target)
{

  if (source->type == TYPE_ARRAY && source->array.data_type->type == TYPE_VOID)
  {
    if (target->type != TYPE_ARRAY)
      return;

    *source->array.data_type = *target->array.data_type;
    *source->array.count = *target->array.count;

    DataType element_data_type = array_data_type_element(*source);

    for (unsigned int i = 0; i < source->array.values.size; i++)
    {
      Expr* value = source->array.values.elems[i];
      Token token = source->array.tokens.elems[i];

      DataType data_type = check_expression(value);

      data_type_inference(&source->array.values.elems[i], &data_type, &element_data_type);

      if (!equal_data_type(element_data_type, data_type) &&
          !assignable_data_type(element_data_type, data_type))
      {
        error_type_mismatch(token, element_data_type, data_type);
        checker.error = false;
      }
    }
  }
  else if (source->type == TYPE_NULL && source->null_function &&
           target->type == TYPE_FUNCTION_POINTER)
  {
    *source->null_function = true;
  }
  else if (source_expression && *source_expression && !equal_data_type(*source, *target) &&
           can_retype_literal(*source_expression, *target))
  {
    retype_literal(*source_expression, *target);
    *source = *target;
  }
  else if (target->type == TYPE_ANY && assignable_to_any(*target, *source))
  {
    autocast(source_expression, source, target);
  }
  else if ((target->type == TYPE_LONG && source->type == TYPE_INTEGER) ||
           (target->type == TYPE_INTEGER && source->type == TYPE_CHAR) ||
           (target->type == TYPE_UNSIGNED_INTEGER && source->type == TYPE_CHAR) ||
           (target->type == TYPE_LONG && source->type == TYPE_CHAR) ||
           (target->type == TYPE_UNSIGNED_LONG && source->type == TYPE_CHAR))
  {
    autocast(source_expression, source, target);
  }
}

static DataType token_to_data_type(Token token)
{
  switch (token.type)
  {
  case TOKEN_IDENTIFIER_BOOL:
    return DATA_TYPE(TYPE_BOOL);
  case TOKEN_IDENTIFIER_VOID:
    return DATA_TYPE(TYPE_VOID);
  case TOKEN_IDENTIFIER_INT:
    return DATA_TYPE(TYPE_INTEGER);
  case TOKEN_IDENTIFIER_UINT:
    return DATA_TYPE(TYPE_UNSIGNED_INTEGER);
  case TOKEN_IDENTIFIER_LONG:
    return DATA_TYPE(TYPE_LONG);
  case TOKEN_IDENTIFIER_ULONG:
    return DATA_TYPE(TYPE_UNSIGNED_LONG);
  case TOKEN_IDENTIFIER_FLOAT:
    return DATA_TYPE(TYPE_FLOAT);
  case TOKEN_IDENTIFIER_DOUBLE:
    return DATA_TYPE(TYPE_DOUBLE);
  case TOKEN_IDENTIFIER_CHAR:
    return DATA_TYPE(TYPE_CHAR);
  case TOKEN_IDENTIFIER_STRING:
    return DATA_TYPE(TYPE_STRING);

  case TOKEN_IDENTIFIER: {
    VarStmt* variable = environment_get_variable(checker.environment, token.lexeme);
    if (!variable)
    {
      error_cannot_find_type(token, token.lexeme);
      return DATA_TYPE(TYPE_VOID);
    }

    if (variable->data_type.type == TYPE_PROTOTYPE)
    {
      DataType object = DATA_TYPE(TYPE_OBJECT);
      object.class = variable->data_type.class;

      link(token, object.class->name_raw, object.class->name_raw.length);
      return object;
    }
    else if (variable->data_type.type == TYPE_ALIAS)
    {
      link(token, variable->data_type.alias.name, variable->data_type.alias.name.length);
      return *variable->data_type.alias.data_type;
    }
    else if (variable->data_type.type == TYPE_ANY)
    {
      link(token, variable->data_type.any->name, variable->data_type.any->name.length);
      return variable->data_type;
    }
    else
    {
      error_not_a_type(token, token.lexeme);
      return DATA_TYPE(TYPE_VOID);
    }
  }
  default:
    UNREACHABLE("Unhandled data type");
  }
}

static DataType class_template_to_data_type(DataType template, DataTypeToken template_type)
{
  const char* name = data_type_token_to_string(template_type, NULL);
  VarStmt* variable = environment_get_variable(checker.environment, name);

  if (variable && variable->data_type.type == TYPE_PROTOTYPE)
  {
    if (checker.link_callback)
    {
      for (unsigned int i = 0; i < template.class_template->types.size; i++)
        data_type_token_to_data_type(array_at(&template_type.types, i));
    }

    return variable->data_type;
  }

  static const int RECURSION_LIMIT = 32;
  if (template.class_template->count >= RECURSION_LIMIT)
  {
    error_recursive_template_type(template_type.token, name);
    return DATA_TYPE(TYPE_VOID);
  }

  template.class_template->count++;

  Stmt* statement = parser_parse_class_declaration_statement(template.class_template);

  ClassStmt* class_statement = &statement->class;
  class_statement->name.lexeme = name;
  class_statement->name.length = strlen(name);
  class_statement->name.start_line = template_type.token.start_line;
  class_statement->name.end_line = template_type.token.end_line;
  class_statement->name.start_column = template_type.token.start_column;
  class_statement->name.end_column = template_type.token.end_column;

  ClassStmt* previous_class = checker.class;
  FuncStmt* previous_function = checker.function;
  WhileStmt* previous_loop = checker.loop;
  MatchStmt* previous_match = checker.match;
  IfStmt* previous_cond = checker.cond;
  Environment* previous_environment = checker.environment;

  checker.class = NULL;
  checker.function = NULL;
  checker.loop = NULL;
  checker.match = NULL;
  checker.cond = NULL;
  checker.environment = checker.global_environment;

  TokenLink* next_template = ALLOC(TokenLink);
  next_template->token = class_statement->name;
  next_template->previous = checker.template;

  checker.template = next_template;

  init_class_declaration(class_statement);

  checker.environment = environment_init(previous_environment);

  for (unsigned int i = 0; i < template.class_template->types.size; i++)
  {
    Token name = template.class_template->types.elems[i];
    DataTypeToken actual_data_type_token = array_at(&template_type.types, i);

    VarStmt* variable = ALLOC(VarStmt);
    variable->name = name;
    variable->type = DATA_TYPE_TOKEN_EMPTY();
    variable->function = NULL;
    variable->initializer = NULL;
    variable->scope = SCOPE_GLOBAL;
    variable->index = -1;
    variable->data_type.type = TYPE_ALIAS;
    variable->data_type.alias.name = name;
    variable->data_type.alias.token = actual_data_type_token;
    variable->data_type.alias.data_type = ALLOC(DataType);
    *variable->data_type.alias.data_type = data_type_token_to_data_type(actual_data_type_token);

    environment_set_variable(checker.environment, variable->name.lexeme, variable);
  }

  init_class_declaration_body(class_statement);

  if (checker.class_template)
    check_class_declaration(class_statement);

  array_add(&template.class_template->classes, class_statement);
  array_add(&template.class_template->links, checker.template);

  template.class_template->count--;

  checker.class = previous_class;
  checker.function = previous_function;
  checker.loop = previous_loop;
  checker.match = previous_match;
  checker.cond = previous_cond;
  checker.environment = previous_environment;
  checker.template = checker.template->previous;

  variable = environment_get_variable(checker.environment, name);
  assert(variable && variable->data_type.type == TYPE_PROTOTYPE);

  return variable->data_type;
}

static DataType function_template_to_data_type(DataType template, DataTypeToken function_type)
{
  const char* name = data_type_token_to_string(function_type, NULL);
  VarStmt* variable =
    environment_get_variable(template.function_template.function->environment, name);

  if (variable && (variable->data_type.type == TYPE_FUNCTION ||
                   variable->data_type.type == TYPE_FUNCTION_MEMBER))
  {
    if (checker.link_callback)
    {
      for (unsigned int i = 0; i < template.function_template.function->types.size; i++)
        data_type_token_to_data_type(array_at(&function_type.types, i));
    }

    return variable->data_type;
  }

  DataType** template_data_types =
    alloca(template.function_template.function->types.size * sizeof(DataType*));

  for (unsigned int i = 0; i < template.function_template.function->types.size; i++)
  {
    DataType template_data_type = data_type_token_to_data_type(array_at(&function_type.types, i));

    if (checker.error)
      return DATA_TYPE(TYPE_VOID);

    template_data_types[i] = ALLOC(DataType);
    *template_data_types[i] = template_data_type;
  }

  Stmt* statement =
    parser_parse_function_declaration_statement(template.function_template.function);

  FuncStmt* function_statement = &statement->func;
  function_statement->name.lexeme = name;
  function_statement->name.length = strlen(name);
  function_statement->name.start_line = function_type.token.start_line;
  function_statement->name.end_line = function_type.token.end_line;
  function_statement->name.start_column = function_type.token.start_column;
  function_statement->name.end_column = function_type.token.end_column;

  ClassStmt* previous_class = checker.class;
  FuncStmt* previous_function = checker.function;
  WhileStmt* previous_loop = checker.loop;
  MatchStmt* previous_match = checker.match;
  IfStmt* previous_cond = checker.cond;

  Environment* previous_environment = checker.environment;

  checker.class = template.function_template.function->class;
  checker.function = template.function_template.function->function;
  checker.loop = template.function_template.function->loop;
  checker.match = template.function_template.function->match;
  checker.cond = template.function_template.function->cond;
  checker.environment = template.function_template.function->environment;

  TokenLink* next_template = ALLOC(TokenLink);
  next_template->token = function_statement->name;
  next_template->previous = checker.template;

  checker.template = next_template;

  for (unsigned int i = 0; i < template.function_template.function->types.size; i++)
  {
    Token name = template.function_template.function->types.elems[i];
    DataTypeToken data_type_token = array_at(&function_type.types, i);

    VarStmt* variable = ALLOC(VarStmt);
    variable->name = name;
    variable->type = DATA_TYPE_TOKEN_EMPTY();
    variable->function = NULL;
    variable->initializer = NULL;
    variable->scope = SCOPE_GLOBAL;
    variable->index = -1;
    variable->data_type.type = TYPE_ALIAS;
    variable->data_type.alias.name = name;
    variable->data_type.alias.token = data_type_token;
    variable->data_type.alias.data_type = template_data_types[i];

    environment_set_variable(checker.environment, variable->name.lexeme, variable);
  }

  if (!checker.function && !checker.loop && !checker.match && !checker.cond)
    init_function_declaration(function_statement);

  check_function_declaration(function_statement);

  array_add(&template.function_template.function->functions, function_statement);

  checker.class = previous_class;
  checker.function = previous_function;
  checker.loop = previous_loop;
  checker.match = previous_match;
  checker.cond = previous_cond;
  checker.environment = previous_environment;
  checker.template = checker.template->previous;

  variable = environment_get_variable(template.function_template.function->environment, name);
  assert(variable && (variable->data_type.type == TYPE_FUNCTION ||
                      variable->data_type.type == TYPE_FUNCTION_MEMBER));

  return variable->data_type;
}

static const char* data_type_token_to_string(DataTypeToken data_type_token, ArrayChar* string)
{
  if (string == NULL)
  {
    ArrayChar string;
    array_init(&string);
    data_type_token_to_string(data_type_token, &string);
    array_add(&string, '\0');

    return string.elems;
  }
  else
  {
    switch (data_type_token.type)
    {
    case DATA_TYPE_TOKEN_PRIMITIVE: {
      const char* c = data_type_token.token.lexeme;
      while (*c)
        array_add(string, *c++);

      if (array_size(&data_type_token.types))
      {
        array_add(string, '<');

        for (unsigned int i = 0; i < array_size(&data_type_token.types); i++)
        {
          data_type_token_to_string(array_at(&data_type_token.types, i), string);

          if (i != array_size(&data_type_token.types) - 1)
          {
            array_add(string, ',');
            array_add(string, ' ');
          }
        }

        array_add(string, '>');
      }

      break;
    }

    case DATA_TYPE_TOKEN_ARRAY: {
      data_type_token_to_string(*data_type_token.array.type, string);

      for (int i = 0; i < data_type_token.array.count; i++)
      {
        array_add(string, '[');
        array_add(string, ']');
      }

      break;
    }

    case DATA_TYPE_TOKEN_FUNCTION: {
      data_type_token_to_string(*data_type_token.function.return_value, string);

      array_add(string, '(');

      for (unsigned int i = 0; i < data_type_token.function.parameters.size; i++)
      {
        data_type_token_to_string(data_type_token.function.parameters.elems[i], string);

        if (i + 1 < data_type_token.function.parameters.size)
        {
          array_add(string, ',');
          array_add(string, ' ');
        }
      }

      array_add(string, ')');
      break;
    }

    default:
      UNREACHABLE("Unexpected data type token");
    }

    return string->elems;
  }
}

static void data_type_token_unalias(ArrayDataTypeToken* types)
{
  for (unsigned int i = 0; i < types->size; i++)
  {
    VarStmt* variable =
      environment_get_variable(checker.environment, array_at(types, i).token.lexeme);

    if (variable && variable->data_type.type == TYPE_ALIAS)
    {
      link(array_at(types, i).token, variable->data_type.alias.name,
           variable->data_type.alias.name.length);

      array_at(types, i) = variable->data_type.alias.token;
    }

    data_type_token_unalias(&array_at(types, i).types);
  }
}

static DataType data_type_token_to_data_type(DataTypeToken data_type_token)
{
  switch (data_type_token.type)
  {
  case DATA_TYPE_TOKEN_PRIMITIVE: {
    Token token = data_type_token.token;
    ArrayDataTypeToken* types = &data_type_token.types;

    if (array_size(types))
    {
      if (token.type != TOKEN_IDENTIFIER)
      {
        error_not_a_template_type(token, token.lexeme);
        return DATA_TYPE(TYPE_VOID);
      }

      VarStmt* variable = environment_get_variable(checker.environment, token.lexeme);
      if (!variable)
      {
        error_cannot_find_type(token, token.lexeme);
        return DATA_TYPE(TYPE_VOID);
      }

      if (variable->data_type.type != TYPE_PROTOTYPE_TEMPLATE)
      {
        error_not_a_template_type(token, token.lexeme);
        return DATA_TYPE(TYPE_VOID);
      }

      int expected = array_size(&variable->data_type.class_template->types);
      int got = array_size(types);

      if (expected != got)
      {
        error_invalid_template_arity(token, expected, got);
        return DATA_TYPE(TYPE_VOID);
      }

      data_type_token_unalias(types);

      DataType data_type = class_template_to_data_type(variable->data_type, data_type_token);
      if (data_type.type == TYPE_VOID)
        return DATA_TYPE(TYPE_VOID);

      token.lexeme = data_type.class->name.lexeme;
      token.length = data_type.class->name.length;
    }

    return token_to_data_type(token);
  }

  case DATA_TYPE_TOKEN_ARRAY: {
    DataType data_type = DATA_TYPE(TYPE_ARRAY);
    data_type.array.data_type = ALLOC(DataType);
    data_type.array.count = ALLOC(unsigned char);
    *data_type.array.count = data_type_token.array.count;

    DataType element_data_type = data_type_token_to_data_type(*data_type_token.array.type);
    if (element_data_type.type == TYPE_VOID)
    {
      error_type_cannot_be_void(data_type_token.token);
      return DATA_TYPE(TYPE_VOID);
    }

    if (element_data_type.type == TYPE_ARRAY)
    {
      *data_type.array.count += *element_data_type.array.count;
      *data_type.array.data_type = *element_data_type.array.data_type;
    }
    else
    {
      *data_type.array.data_type = element_data_type;
    }

    return data_type;
  }

  case DATA_TYPE_TOKEN_FUNCTION: {
    DataType data_type = DATA_TYPE(TYPE_FUNCTION_POINTER);
    array_init(&data_type.function_internal.parameter_types);

    DataTypeToken parameter_data_type_token;
    array_foreach(&data_type_token.function.parameters, parameter_data_type_token)
    {
      array_add(&data_type.function_internal.parameter_types,
                data_type_token_to_data_type(parameter_data_type_token));
    }

    data_type.function_internal.return_type = ALLOC(DataType);
    *data_type.function_internal.return_type =
      data_type_token_to_data_type(*data_type_token.function.return_value);

    data_type.function_internal.name = data_type_to_string(data_type);

    return data_type;
  }

  default:
    UNREACHABLE("Unexpected data type token");
  }
}

static Expr* cast_to_bool(Expr* expression, DataType data_type)
{
  if (boolable_data_type(data_type))
  {
    Expr* cast_expression = EXPR();
    cast_expression->type = EXPR_CAST;
    cast_expression->cast.type = DATA_TYPE_TOKEN_EMPTY();
    cast_expression->cast.from_data_type = data_type;
    cast_expression->cast.to_data_type = DATA_TYPE(TYPE_BOOL);
    cast_expression->cast.expr = expression;
    cast_expression->cast.implicit = true;

    return cast_expression;
  }

  return NULL;
}

static bool upcast(BinaryExpr* expression, DataType* left, DataType* right, DataType from,
                   DataType to)
{
  Expr** target;
  DataType* target_type;

  if (left->type == from.type && right->type == to.type)
  {
    from = *left;
    target_type = left;
    target = &expression->left;
  }
  else if (left->type == to.type && right->type == from.type)
  {
    from = *right;
    target_type = right;
    target = &expression->right;
  }
  else
  {
    return false;
  }

  Expr* cast_expression = EXPR();
  cast_expression->type = EXPR_CAST;
  cast_expression->cast.type = DATA_TYPE_TOKEN_EMPTY();
  cast_expression->cast.from_data_type = from;
  cast_expression->cast.to_data_type = to;
  cast_expression->cast.expr = *target;
  cast_expression->cast.implicit = true;

  *target = cast_expression;
  *target_type = to;

  return true;
}

static bool autocast(Expr** expression, DataType* from, DataType* to)
{
  if (expression == NULL)
    return true;

  Expr* cast_expression = EXPR();
  cast_expression->type = EXPR_CAST;
  cast_expression->cast.type = DATA_TYPE_TOKEN_EMPTY();
  cast_expression->cast.from_data_type = *from;
  cast_expression->cast.to_data_type = *to;
  cast_expression->cast.expr = *expression;
  cast_expression->cast.implicit = true;

  *expression = cast_expression;
  *from = *to;

  return true;
}

static bool upcast_boolable_to_bool(BinaryExpr* expression, DataType* left, DataType* right,
                                    DataType from)
{
  if (expression->op.type != TOKEN_AND && expression->op.type != TOKEN_OR)
    return false;

  if (!boolable_data_type(*left) && !boolable_data_type(*right))
    return false;

  return upcast(expression, left, right, from, DATA_TYPE(TYPE_BOOL));
}

static void expand_function_group(DataType* data_type, Expr** arguments,
                                  DataType* argument_data_types, unsigned int number_of_arguments)
{
  if (data_type->type == TYPE_FUNCTION_GROUP)
  {
    ArrayDataType function_group = data_type->function_group;
    DataType function_data_type;

    array_foreach(&function_group, function_data_type)
    {
      if (function_data_type.type == TYPE_FUNCTION ||
          function_data_type.type == TYPE_FUNCTION_MEMBER)
      {
        FuncStmt* function = function_data_type.type == TYPE_FUNCTION
                               ? function_data_type.function
                               : function_data_type.function_member.function;

        int offset = function_data_type.type == TYPE_FUNCTION_MEMBER ? 1 : 0;
        bool match = true;

        if (function->parameters.size - offset == number_of_arguments)
        {
          for (unsigned int i = offset; i < function->parameters.size; i++)
          {
            DataType argument_data_type = argument_data_types[i - offset];
            DataType parameter_data_type = function->parameters.elems[i]->data_type;

            if (!equal_data_type(parameter_data_type, argument_data_type) &&
                !assignable_data_type(parameter_data_type, argument_data_type) &&
                !can_retype_literal(arguments[i - offset], parameter_data_type))
            {
              match = false;
              break;
            }
          }
        }
        else
        {
          match = false;
        }

        if (match)
          *data_type = function_data_type;
      }
    }

    array_foreach(&function_group, function_data_type)
    {
      if (function_data_type.type == TYPE_FUNCTION ||
          function_data_type.type == TYPE_FUNCTION_MEMBER)
      {
        FuncStmt* function = function_data_type.type == TYPE_FUNCTION
                               ? function_data_type.function
                               : function_data_type.function_member.function;

        int offset = function_data_type.type == TYPE_FUNCTION_MEMBER ? 1 : 0;
        bool match = true;

        if (function->parameters.size - offset == number_of_arguments)
        {
          for (unsigned int i = offset; i < function->parameters.size; i++)
          {
            DataType argument_data_type = argument_data_types[i - offset];
            DataType parameter_data_type = function->parameters.elems[i]->data_type;

            if (!equal_data_type(parameter_data_type, argument_data_type))
            {
              match = false;
              break;
            }
          }
        }
        else
        {
          match = false;
        }

        if (match)
          *data_type = function_data_type;
      }
    }
  }
}

static void expand_exact_function_group(DataType* data_type, DataType* argument_data_types,
                                        unsigned int number_of_arguments)
{
  if (data_type->type == TYPE_FUNCTION_GROUP)
  {
    ArrayDataType function_group = data_type->function_group;
    DataType function_data_type;

    array_foreach(&function_group, function_data_type)
    {
      if (function_data_type.type == TYPE_FUNCTION ||
          function_data_type.type == TYPE_FUNCTION_MEMBER)
      {
        FuncStmt* function = function_data_type.type == TYPE_FUNCTION
                               ? function_data_type.function
                               : function_data_type.function_member.function;

        bool match = true;

        if (function->parameters.size == number_of_arguments)
        {
          for (unsigned int i = 0; i < function->parameters.size; i++)
          {
            DataType argument_data_type = argument_data_types[i];
            DataType parameter_data_type = function->parameters.elems[i]->data_type;

            if (!equal_data_type(parameter_data_type, argument_data_type))
            {
              match = false;
              break;
            }
          }
        }
        else
        {
          match = false;
        }

        if (match)
          *data_type = function_data_type;
      }
    }
  }
}

static void expand_template_types(ArrayDataTypeToken* types, DataType* data_type, Token name)
{
  if (!types)
    return;

  if (data_type->type == TYPE_PROTOTYPE_TEMPLATE)
  {
    int expected = array_size(&data_type->class_template->types);
    int got = array_size(types);

    if (expected != got)
    {
      error_invalid_template_arity(name, expected, got);

      *data_type = DATA_TYPE(TYPE_VOID);
      return;
    }

    data_type_token_unalias(types);

    DataTypeToken class_type = {
      .type = DATA_TYPE_TOKEN_PRIMITIVE,
      .token = data_type->class_template->name,
      .types = *types,
    };

    class_type.token.start_line = name.start_line;
    class_type.token.start_column = name.start_column;
    class_type.token.end_line = name.end_line;
    class_type.token.end_column = name.end_column;

    *data_type = class_template_to_data_type(*data_type, class_type);
  }
  else if (data_type->type == TYPE_FUNCTION_TEMPLATE)
  {
    int expected = array_size(&data_type->function_template.function->types);
    int got = array_size(types);

    if (expected != got)
    {
      error_invalid_template_arity(name, expected, got);

      *data_type = DATA_TYPE(TYPE_VOID);
      return;
    }

    data_type_token_unalias(types);

    DataTypeToken function_type = {
      .type = DATA_TYPE_TOKEN_PRIMITIVE,
      .token = data_type->function_template.function->name,
      .types = *types,
    };

    function_type.token.start_line = name.start_line;
    function_type.token.start_column = name.start_column;
    function_type.token.end_line = name.end_line;
    function_type.token.end_column = name.end_column;

    *data_type = function_template_to_data_type(*data_type, function_type);
  }
  else if (data_type->type == TYPE_FUNCTION_GROUP)
  {
    data_type_token_unalias(types);

    DataType function_group_data_type = DATA_TYPE(TYPE_FUNCTION_GROUP);
    array_init(&function_group_data_type.function_group);

    MapSInt function_set;
    map_init_sint(&function_set, 0, 0);

    DataType function_template_data_type;
    array_foreach(&data_type->function_group, function_template_data_type)
    {
      if (function_template_data_type.type == TYPE_FUNCTION_TEMPLATE)
      {
        int expected = array_size(&function_template_data_type.function_template.function->types);
        int got = array_size(types);

        if (expected == got)
        {
          DataTypeToken function_type = {
            .type = DATA_TYPE_TOKEN_PRIMITIVE,
            .token = function_template_data_type.function_template.function->name,
            .types = *types,
          };

          function_type.token.start_line = name.start_line;
          function_type.token.start_column = name.start_column;
          function_type.token.end_line = name.end_line;
          function_type.token.end_column = name.end_column;

          DataType function_data_type =
            function_template_to_data_type(function_template_data_type, function_type);

          if (checker.error)
          {
            checker.error = false;
            continue;
          }

          FuncStmt* function = function_data_type.type == TYPE_FUNCTION_MEMBER
                                 ? function_data_type.function_member.function
                                 : function_data_type.function;

          if (map_get_sint(&function_set, function->name.lexeme))
          {
            error_ambiguous_call(name, function->name.lexeme);
          }
          else
          {
            map_put_sint(&function_set, function->name.lexeme, true);
            array_add(&function_group_data_type.function_group, function_data_type);
          }
        }
      }
    }

    *data_type = function_group_data_type;
    return;
  }
  else
  {
    error_not_a_template_type(name, data_type_to_string(*data_type));

    *data_type = DATA_TYPE(TYPE_VOID);
    return;
  }
}

static void init_function_declaration(FuncStmt* statement)
{
  const char* name = statement->name.lexeme;

  if (checker.class)
  {
    if (strcmp(name, "__init__") == 0 && statement->type.token.type != TOKEN_IDENTIFIER_VOID)
    {
      error_invalid_initializer_return_type(statement->name);
      return;
    }

    VarStmt* parameter = ALLOC(VarStmt);
    parameter->name = checker.class->name_raw;
    parameter->name.lexeme = "this";
    parameter->name.length = sizeof("this") - 1;
    parameter->type = (DataTypeToken){
      .type = DATA_TYPE_TOKEN_PRIMITIVE,
      .token = checker.class->name,
    };
    parameter->function = NULL;
    parameter->initializer = NULL;
    parameter->index = 0;
    parameter->scope = SCOPE_LOCAL;
    parameter->data_type = DATA_TYPE(TYPE_OBJECT);
    parameter->data_type.class = checker.class;

    array_prepend(&statement->parameters, parameter);
  }

  VarStmt* parameter;
  array_foreach(&statement->parameters, parameter)
  {
    parameter->data_type = data_type_token_to_data_type(parameter->type);

    if (parameter->data_type.type == TYPE_VOID)
    {
      error_type_cannot_be_void(parameter->type.token);
    }
  }

  statement->data_type = data_type_token_to_data_type(statement->type);

  if (checker.class)
  {
    statement->function_data_type = DATA_TYPE(TYPE_FUNCTION_MEMBER);
    statement->function_data_type.function_member.function = statement;
    statement->function_data_type.function_member.this = NULL;
  }
  else
  {
    statement->function_data_type = DATA_TYPE(TYPE_FUNCTION);
    statement->function_data_type.function = statement;
  }

  statement->name.lexeme = function_data_type_to_string(name, statement->function_data_type, true);
  statement->name.length = strlen(statement->name.lexeme);

  if (checker.function || checker.loop || checker.match || checker.cond)
  {
    statement->name.lexeme =
      memory_sprintf("%s[%d:%d]", statement->name.lexeme, statement->name.start_line,
                     statement->name.start_column);
    statement->name.length = strlen(statement->name.lexeme);

    if (checker.class)
    {
      statement->name.lexeme =
        memory_sprintf("%s.%s", checker.class->name.lexeme, statement->name.lexeme);
      statement->name.length = strlen(statement->name.lexeme);
    }
  }

  if (environment_check_variable(checker.environment, name))
  {
    VarStmt* variable = environment_get_variable(checker.environment, name);

    if (variable->data_type.type == TYPE_FUNCTION ||
        variable->data_type.type == TYPE_FUNCTION_MEMBER ||
        variable->data_type.type == TYPE_FUNCTION_TEMPLATE ||
        variable->data_type.type == TYPE_FUNCTION_GROUP)
    {
      if (variable->data_type.type != TYPE_FUNCTION_GROUP)
      {
        DataType function_data_type = variable->data_type;
        variable->data_type = DATA_TYPE(TYPE_FUNCTION_GROUP);

        array_init(&variable->data_type.function_group);
        array_add(&variable->data_type.function_group, function_data_type);
      }

      DataType function_data_type;
      array_foreach(&variable->data_type.function_group, function_data_type)
      {
        if (function_data_type.type == TYPE_FUNCTION ||
            function_data_type.type == TYPE_FUNCTION_MEMBER)
        {
          FuncStmt* function = function_data_type.type == TYPE_FUNCTION
                                 ? function_data_type.function
                                 : function_data_type.function_member.function;

          if (function->parameters.size == statement->parameters.size)
          {
            bool equal = true;

            for (unsigned int i = 0; i < function->parameters.size; i++)
            {
              if (!equal_data_type(function->parameters.elems[i]->data_type,
                                   statement->parameters.elems[i]->data_type))
              {
                equal = false;
                break;
              }
            }

            if (equal)
            {
              error_overload_conflict(statement->imported && !function->imported ? function->name
                                                                                 : statement->name,
                                      name);
              return;
            }
          }
        }
      }

      array_add(&variable->data_type.function_group, statement->function_data_type);
    }
    else
    {
      error_name_already_exists(statement->name, name);
    }
  }
  else
  {
    VarStmt* variable = ALLOC(VarStmt);
    variable->name = statement->name;
    variable->type = DATA_TYPE_TOKEN_EMPTY();
    variable->scope = SCOPE_GLOBAL;
    variable->initializer = NULL;
    variable->function = NULL;
    variable->data_type = statement->function_data_type;

    environment_set_variable(checker.environment, name, variable);
  }
}

static void init_class_template_declaration(ClassTemplateStmt* statement)
{
  const char* name = statement->name.lexeme;

  MapSInt type_set;
  map_init_sint(&type_set, 0, 0);

  Token type;
  array_foreach(&statement->types, type)
  {
    if (map_get_sint(&type_set, type.lexeme))
      error_name_already_exists(type, type.lexeme);
    else
      map_put_sint(&type_set, type.lexeme, true);
  }

  VarStmt* variable = ALLOC(VarStmt);
  variable->name = statement->name;
  variable->type = (DataTypeToken){
    .type = DATA_TYPE_TOKEN_PRIMITIVE,
    .token = statement->name,
  };
  variable->initializer = NULL;
  variable->function = NULL;
  variable->scope = SCOPE_GLOBAL;
  variable->index = -1;
  variable->data_type = DATA_TYPE(TYPE_PROTOTYPE_TEMPLATE);
  variable->data_type.class_template = statement;

  if (environment_check_variable(checker.environment, name))
    error_name_already_exists(statement->name, name);
  else
    environment_set_variable(checker.environment, name, variable);
}

static void init_function_template_declaration(FuncTemplateStmt* statement)
{
  const char* name = statement->name.lexeme;
  statement->function = checker.function;
  statement->class = checker.class;
  statement->loop = checker.loop;
  statement->match = checker.match;
  statement->cond = checker.cond;
  statement->environment = environment_init(checker.environment);

  MapSInt type_set;
  map_init_sint(&type_set, 0, 0);

  Token type;
  array_foreach(&statement->types, type)
  {
    if (map_get_sint(&type_set, type.lexeme))
      error_name_already_exists(type, type.lexeme);
    else
      map_put_sint(&type_set, type.lexeme, true);
  }

  if (environment_check_variable(checker.environment, name))
  {
    VarStmt* variable = environment_get_variable(checker.environment, name);

    if (variable->data_type.type == TYPE_FUNCTION ||
        variable->data_type.type == TYPE_FUNCTION_MEMBER ||
        variable->data_type.type == TYPE_FUNCTION_TEMPLATE ||
        variable->data_type.type == TYPE_FUNCTION_GROUP)
    {
      if (variable->data_type.type != TYPE_FUNCTION_GROUP)
      {
        DataType function_data_type = variable->data_type;
        variable->data_type = DATA_TYPE(TYPE_FUNCTION_GROUP);

        array_init(&variable->data_type.function_group);
        array_add(&variable->data_type.function_group, function_data_type);
      }

      DataType function_template_data_type = DATA_TYPE(TYPE_FUNCTION_TEMPLATE);
      function_template_data_type.function_template.function = statement;
      function_template_data_type.function_template.this = NULL;

      array_add(&variable->data_type.function_group, function_template_data_type);
    }
    else
    {
      error_name_already_exists(statement->name, name);
    }
  }
  else
  {
    VarStmt* variable = ALLOC(VarStmt);
    variable->name = statement->name;
    variable->type = (DataTypeToken){
      .type = DATA_TYPE_TOKEN_PRIMITIVE,
      .token = statement->name,
    };
    variable->initializer = NULL;
    variable->function = NULL;
    variable->scope = SCOPE_GLOBAL;
    variable->index = -1;
    variable->data_type = DATA_TYPE(TYPE_FUNCTION_TEMPLATE);
    variable->data_type.function_template.function = statement;
    variable->data_type.function_template.this = NULL;

    environment_set_variable(checker.environment, name, variable);
  }
}

static void init_class_declaration(ClassStmt* statement)
{
  const char* name = statement->name.lexeme;

  VarStmt* variable = ALLOC(VarStmt);
  variable->name = statement->name;
  variable->type = (DataTypeToken){
    .type = DATA_TYPE_TOKEN_PRIMITIVE,
    .token = statement->name,
  };
  variable->initializer = NULL;
  variable->function = NULL;
  variable->scope = SCOPE_GLOBAL;
  variable->index = -1;
  variable->data_type = DATA_TYPE(TYPE_PROTOTYPE);
  variable->data_type.class = statement;

  if (environment_check_variable(checker.environment, name))
    error_name_already_exists(statement->name, name);
  else
    environment_set_variable(checker.environment, name, variable);
}

static void init_variable_declaration(VarStmt* statement)
{
  Environment* environment = checker.environment;
  const char* name = statement->name.lexeme;

  if (checker.function)
  {
    statement->function = checker.function;
    statement->scope = SCOPE_LOCAL;
    statement->index =
      array_size(&checker.function->variables) + array_size(&checker.function->parameters);
  }
  else if (checker.class)
  {
    statement->scope = SCOPE_CLASS;
  }
  else
  {
    if (environment == checker.global_environment)
      statement->scope = SCOPE_GLOBAL;
    else
      statement->scope = SCOPE_LOCAL;

    statement->index = array_size(&checker.global_locals);
    array_add(&checker.global_locals, statement);
  }

  if (statement->type.type == DATA_TYPE_TOKEN_NONE)
  {
    statement->data_type = statement->initializer_data_type;
  }
  else
  {
    statement->data_type = data_type_token_to_data_type(statement->type);

    if (statement->data_type.type == TYPE_VOID)
    {
      error_type_cannot_be_void(statement->type.token);
    }
  }

  if (checker.function)
  {
    array_add(&checker.function->variables, statement);
  }

  if (environment_check_variable(environment, name))
    error_name_already_exists(statement->name, name);
  else
    environment_set_variable(environment, name, statement);
}

static void init_alias_statement(AliasStmt* statement)
{
  const char* name = statement->name.lexeme;

  DataType data_type = data_type_token_to_data_type(statement->data_type_token);
  if (data_type.type == TYPE_VOID)
  {
    error_type_cannot_be_void(statement->data_type_token.token);
    checker.error = false;
  }

  VarStmt* variable = ALLOC(VarStmt);
  variable->name = statement->name;
  variable->type = statement->data_type_token;
  variable->initializer = NULL;
  variable->function = NULL;
  variable->scope = SCOPE_GLOBAL;
  variable->index = -1;
  variable->data_type.type = TYPE_ALIAS;
  variable->data_type.alias.name = statement->name;
  variable->data_type.alias.token = statement->data_type_token;
  variable->data_type.alias.data_type = ALLOC(DataType);
  *variable->data_type.alias.data_type = data_type;

  if (environment_check_variable(checker.environment, name))
    error_name_already_exists(statement->name, name);
  else
    environment_set_variable(checker.environment, name, variable);
}

static void init_any_statement(AnyStmt* statement)
{
  const char* name = statement->name.lexeme;

  VarStmt* variable = ALLOC(VarStmt);
  variable->name = statement->name;
  variable->type = (DataTypeToken){
    .type = DATA_TYPE_TOKEN_PRIMITIVE,
    .token = statement->name,
  };
  variable->initializer = NULL;
  variable->function = NULL;
  variable->scope = SCOPE_NONE;
  variable->index = -1;
  variable->data_type.type = TYPE_ANY;
  variable->data_type.any = statement;

  if (environment_check_variable(checker.environment, name))
    error_name_already_exists(statement->name, name);
  else
    environment_set_variable(checker.environment, name, variable);
}

static void init_any_statement_body(AnyStmt* statement)
{
  MapSInt type_set;
  map_init_sint(&type_set, 0, 0);

  DataTypeToken data_type_token;
  array_foreach(&statement->data_type_tokens, data_type_token)
  {
    DataType data_type = data_type_token_to_data_type(data_type_token);
    array_add(&statement->data_types, data_type);

    const char* data_type_string = data_type_to_string(data_type);
    if (map_get_sint(&type_set, data_type_string))
    {
      error_duplicate_any_type(data_type_token.token, data_type_string);
      checker.error = false;
    }
    else
    {
      map_put_sint(&type_set, data_type_string, true);
    }

    switch (data_type.type)
    {
    case TYPE_BOOL:
    case TYPE_CHAR:
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_FLOAT:
    case TYPE_STRING:
    case TYPE_ARRAY:
    case TYPE_OBJECT:
    case TYPE_FUNCTION_POINTER:
      break;

    default:
      error_not_compatible_with_any(data_type_token.token, data_type_string);
      checker.error = false;
      break;
    }
  }
}

static void init_class_declaration_body(ClassStmt* statement)
{
  Environment* previous_environment = checker.environment;
  checker.environment = environment_init(checker.environment);

  ClassStmt* previous_class = checker.class;
  checker.class = statement;
  checker.class->environment = checker.environment;
  checker.class->members = &checker.environment->variables;

  FuncStmt* function_statement;
  array_foreach(&statement->functions, function_statement)
  {
    init_function_declaration(function_statement);

    const char* class_name = statement->name.lexeme;
    const char* function_name = function_statement->name.lexeme;

    function_statement->name.lexeme = memory_sprintf("%s.%s", class_name, function_name);
    function_statement->name.length = strlen(function_statement->name.lexeme);
  }

  FuncTemplateStmt* function_template;
  array_foreach(&statement->function_templates, function_template)
  {
    init_function_template_declaration(function_template);

    const char* class_name = statement->name.lexeme;
    const char* function_name = function_template->name.lexeme;

    function_template->name.lexeme = memory_sprintf("%s.%s", class_name, function_name);
    function_template->name.length = strlen(function_template->name.lexeme);
  }

  int count = 0;
  VarStmt* variable_statement;
  array_foreach(&statement->variables, variable_statement)
  {
    variable_statement->index = count++;

    init_variable_declaration(variable_statement);
  }

  checker.class = previous_class;
  checker.environment = previous_environment;
}

static DataType check_cast_expression(CastExpr* expression)
{
  if (expression->from_data_type.type == TYPE_VOID && expression->to_data_type.type == TYPE_VOID)
  {
    expression->from_data_type = check_expression(expression->expr);
    expression->to_data_type = data_type_token_to_data_type(expression->type);

    data_type_inference(&expression->expr, &expression->from_data_type, &expression->to_data_type);

    bool valid = false;
    switch (expression->from_data_type.type)
    {
    case TYPE_CHAR:
      switch (expression->to_data_type.type)
      {
      case TYPE_CHAR:
      case TYPE_INTEGER:
      case TYPE_UNSIGNED_INTEGER:
      case TYPE_LONG:
      case TYPE_UNSIGNED_LONG:
      case TYPE_STRING:
        valid = true;
        break;

      case TYPE_ANY:
        valid = assignable_to_any(expression->to_data_type, expression->from_data_type);
        break;

      default:
        break;
      }

      break;
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
      switch (expression->to_data_type.type)
      {
      case TYPE_INTEGER:
      case TYPE_UNSIGNED_INTEGER:
      case TYPE_LONG:
      case TYPE_UNSIGNED_LONG:
      case TYPE_BOOL:
      case TYPE_FLOAT:
      case TYPE_DOUBLE:
      case TYPE_STRING:
      case TYPE_CHAR:
        valid = true;
        break;

      case TYPE_ANY:
        valid = assignable_to_any(expression->to_data_type, expression->from_data_type);
        break;

      default:
        break;
      }

      break;
    case TYPE_FLOAT:
    case TYPE_DOUBLE:
      switch (expression->to_data_type.type)
      {
      case TYPE_FLOAT:
      case TYPE_DOUBLE:
      case TYPE_BOOL:
      case TYPE_INTEGER:
      case TYPE_UNSIGNED_INTEGER:
      case TYPE_LONG:
      case TYPE_UNSIGNED_LONG:
      case TYPE_STRING:
        valid = true;
        break;

      case TYPE_ANY:
        valid = assignable_to_any(expression->to_data_type, expression->from_data_type);
        break;

      default:
        break;
      }

      break;
    case TYPE_BOOL:
      switch (expression->to_data_type.type)
      {
      case TYPE_BOOL:
      case TYPE_FLOAT:
      case TYPE_DOUBLE:
      case TYPE_INTEGER:
      case TYPE_STRING:
      case TYPE_UNSIGNED_INTEGER:
      case TYPE_LONG:
      case TYPE_UNSIGNED_LONG:
        valid = true;
        break;

      case TYPE_ANY:
        valid = assignable_to_any(expression->to_data_type, expression->from_data_type);
        break;

      default:
        break;
      }

      break;
    case TYPE_STRING:
      switch (expression->to_data_type.type)
      {
      case TYPE_STRING:
      case TYPE_BOOL:
        valid = true;
        break;

      case TYPE_ANY:
        valid = assignable_to_any(expression->to_data_type, expression->from_data_type);
        break;

      default:
        break;
      }

      break;
    case TYPE_ARRAY:
      switch (expression->to_data_type.type)
      {
      case TYPE_ANY:
        valid = assignable_to_any(expression->to_data_type, expression->from_data_type);
        break;

      case TYPE_ARRAY:
        valid = equal_data_type(expression->from_data_type, expression->to_data_type);
        break;

      case TYPE_STRING:
        valid = true;
        break;

      default:
        break;
      }

      break;
    case TYPE_OBJECT:
      switch (expression->to_data_type.type)
      {
      case TYPE_ANY:
        valid = assignable_to_any(expression->to_data_type, expression->from_data_type);
        break;

      case TYPE_OBJECT:
        valid = equal_data_type(expression->from_data_type, expression->to_data_type);
        break;

      case TYPE_STRING:
        valid = true;
        break;

      default:
        break;
      }

      break;

    case TYPE_ANY:
      valid = assignable_to_any(expression->from_data_type, expression->to_data_type);
      break;

    case TYPE_NULL:
      switch (expression->to_data_type.type)
      {
      case TYPE_OBJECT:
      case TYPE_FUNCTION_POINTER:
      case TYPE_ANY:
        valid = true;
        break;

      default:
        break;
      }

      break;
    case TYPE_FUNCTION_POINTER:
      switch (expression->to_data_type.type)
      {
      case TYPE_NULL:
      case TYPE_STRING:
      case TYPE_BOOL:
        valid = true;
        break;

      case TYPE_ANY:
        valid = assignable_to_any(expression->to_data_type, expression->from_data_type);
        break;

      default:
        break;
      }

      break;

    case TYPE_FUNCTION_GROUP:
      switch (expression->to_data_type.type)
      {
      case TYPE_FUNCTION_POINTER: {
        DataType function_data_type = expression->from_data_type;
        expand_exact_function_group(
          &function_data_type, expression->to_data_type.function_internal.parameter_types.elems,
          expression->to_data_type.function_internal.parameter_types.size);

        if (function_data_type.type != TYPE_FUNCTION_GROUP)
        {
          expression->from_data_type = function_data_type;
          valid = true;
        }
        else
        {
          valid = false;
        }

        break;
      }

      case TYPE_STRING:
        valid = true;
        break;

      default:
        break;
      }

      break;

    case TYPE_ALIAS:
    case TYPE_FUNCTION_TEMPLATE:
    case TYPE_PROTOTYPE:
    case TYPE_PROTOTYPE_TEMPLATE:
      switch (expression->to_data_type.type)
      {
      case TYPE_STRING:
        valid = true;
        break;

      default:
        break;
      }

      break;

    case TYPE_FUNCTION:
    case TYPE_FUNCTION_MEMBER:
    case TYPE_FUNCTION_INTERNAL:
      switch (expression->to_data_type.type)
      {
      case TYPE_ANY:
        valid = assignable_to_any(expression->to_data_type, expression->from_data_type);
        break;

      case TYPE_FUNCTION_POINTER:
        valid = equal_data_type(expression->from_data_type, expression->to_data_type);
        break;

      case TYPE_STRING:
        valid = true;
        break;

      default:
        break;
      }

      break;

    default:
      break;
    }

    if (!valid)
    {
      error_invalid_type_conversion(expression->type.token, expression->from_data_type,
                                    expression->to_data_type);
    }
  }

  return expression->to_data_type;
}

static DataType check_literal_expression(LiteralExpr* expression)
{
  return expression->data_type;
}

static DataType check_group_expression(GroupExpr* expression)
{
  expression->data_type = check_expression(expression->expr);

  return expression->data_type;
}

static DataType check_unary_expression(UnaryExpr* expression)
{
  DataType data_type =
    check_expression(expression->postfix_expr ? expression->postfix_expr : expression->expr);
  Token op = expression->op;

  switch (op.type)
  {
  case TOKEN_MINUS:
    switch (data_type.type)
    {
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
    case TYPE_FLOAT:
    case TYPE_DOUBLE:
      break;
    default:
      error_operation_not_defined(op, data_type);
      break;
    }

    expression->data_type = data_type;
    break;

  case TOKEN_TILDE:
    switch (data_type.type)
    {
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
      break;
    default:
      error_operation_not_defined(op, data_type);
      break;
    }

    expression->data_type = data_type;
    break;

  case TOKEN_NOT:
  case TOKEN_BANG:
    if (data_type.type != TYPE_BOOL)
    {
      Expr* cast_expression = cast_to_bool(expression->expr, data_type);
      if (cast_expression)
        expression->expr = cast_expression;
      else
        error_type_mismatch(op, DATA_TYPE(TYPE_BOOL), data_type);
    }

    expression->data_type = DATA_TYPE(TYPE_BOOL);
    break;

  case TOKEN_PLUS_PLUS:
  case TOKEN_MINUS_MINUS:
    switch (data_type.type)
    {
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
    case TYPE_FLOAT:
    case TYPE_DOUBLE:
      break;
    default:
      error_operation_not_defined(op, data_type);
      break;
    }

    expression->data_type = check_expression(expression->expr);
    break;

  default:
    UNREACHABLE("Unexpected unary operator");
  }

  return expression->data_type;
}

static DataType check_binary_expression(BinaryExpr* expression)
{
  Token op = expression->op;
  DataType left = check_expression(expression->left);
  DataType right = check_expression(expression->right);

  bool left_nullable = left.type == TYPE_NULL && nullable_data_type(right);
  bool right_nullable = right.type == TYPE_NULL && nullable_data_type(left);

  if ((op.type == TOKEN_EQUAL_EQUAL || op.type == TOKEN_BANG_EQUAL) &&
      (left_nullable || right_nullable))
  {
    Expr* expr;

    if (left.type == TYPE_NULL)
      expr = cast_to_bool(expression->right, right);
    else
      expr = cast_to_bool(expression->left, left);

    expression->left = expr;

    expression->right = EXPR();
    expression->right->type = EXPR_LITERAL;
    expression->right->literal.data_type = DATA_TYPE(TYPE_BOOL);
    expression->right->literal.boolean = false;

    expression->left_data_type = DATA_TYPE(TYPE_BOOL);
    expression->right_data_type = DATA_TYPE(TYPE_BOOL);
    expression->return_data_type = DATA_TYPE(TYPE_BOOL);

    return DATA_TYPE(TYPE_BOOL);
  }

  if (left.type == TYPE_OBJECT)
  {
    ClassStmt* class = left.class;
    char* name;

    switch (op.type)
    {
    case TOKEN_PLUS:
      name = "__add__";
      break;
    case TOKEN_MINUS:
      name = "__sub__";
      break;
    case TOKEN_SLASH:
      name = "__div__";
      break;
    case TOKEN_STAR:
      name = "__mul__";
      break;

    case TOKEN_PERCENT:
      name = "__mod__";
      break;
    case TOKEN_AMPERSAND:
      name = "__and__";
      break;
    case TOKEN_PIPE:
      name = "__or__";
      break;
    case TOKEN_CARET:
      name = "__xor__";
      break;
    case TOKEN_LESS_LESS:
      name = "__lshift__";
      break;
    case TOKEN_GREATER_GREATER:
      name = "__rshift__";
      break;

    case TOKEN_LESS:
      name = "__lt__";
      break;
    case TOKEN_LESS_EQUAL:
      name = "__le__";
      break;
    case TOKEN_GREATER:
      name = "__gt__";
      break;
    case TOKEN_GREATER_EQUAL:
      name = "__ge__";
      break;
    case TOKEN_EQUAL_EQUAL:
      name = "__eq__";
      break;
    case TOKEN_BANG_EQUAL:
      name = "__ne__";
      break;
    default:
      goto skip;
    }

    VarStmt* variable = map_get_var_stmt(class->members, name);
    if (!variable || (variable->data_type.type != TYPE_FUNCTION_MEMBER &&
                      variable->data_type.type != TYPE_FUNCTION_GROUP))
    {
      if (op.type == TOKEN_EQUAL_EQUAL || op.type == TOKEN_BANG_EQUAL)
      {
        goto skip;
      }

      error_missing_operator_overload(op, left, right, name);
      return DATA_TYPE(TYPE_VOID);
    }

    DataType function_data_type = variable->data_type;
    expand_function_group(&function_data_type, &expression->right, &right, 1);

    if (function_data_type.type == TYPE_FUNCTION_GROUP)
    {
      error_missing_operator_overload(op, left, right, name);
      return DATA_TYPE(TYPE_VOID);
    }

    FuncStmt* function = function_data_type.function_member.function;
    if (function->parameters.size != 2)
    {
      error_missing_operator_overload(op, left, right, name);
      return DATA_TYPE(TYPE_VOID);
    }

    data_type_inference(&expression->right, &right, &array_at(&function->parameters, 1)->data_type);

    if (!equal_data_type(right, array_at(&function->parameters, 1)->data_type) &&
        !assignable_data_type(array_at(&function->parameters, 1)->data_type, right))
    {
      error_type_mismatch(op, array_at(&function->parameters, 1)->data_type, right);
      return DATA_TYPE(TYPE_VOID);
    }

    expression->function = function;
    expression->return_data_type = function->data_type;
    expression->left_data_type = left;
    expression->right_data_type = right;

    link(expression->op, expression->function->name, expression->op.length);
    return expression->return_data_type;
  }

skip:

  if (!equal_data_type(left, right))
  {
    if (can_retype_literal(expression->left, right))
    {
      retype_literal(expression->left, right);
      left = right;
    }
    else if (can_retype_literal(expression->right, left))
    {
      retype_literal(expression->right, left);
      right = left;
    }
    else if (!upcast(expression, &left, &right, DATA_TYPE(TYPE_INTEGER), DATA_TYPE(TYPE_FLOAT)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_UNSIGNED_INTEGER),
                     DATA_TYPE(TYPE_FLOAT)) &&

             !upcast(expression, &left, &right, DATA_TYPE(TYPE_INTEGER), DATA_TYPE(TYPE_LONG)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_INTEGER), DATA_TYPE(TYPE_DOUBLE)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_UNSIGNED_INTEGER),
                     DATA_TYPE(TYPE_DOUBLE)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_LONG), DATA_TYPE(TYPE_DOUBLE)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_UNSIGNED_LONG),
                     DATA_TYPE(TYPE_DOUBLE)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_FLOAT), DATA_TYPE(TYPE_DOUBLE)) &&

             !upcast(expression, &left, &right, DATA_TYPE(TYPE_CHAR), DATA_TYPE(TYPE_INTEGER)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_CHAR),
                     DATA_TYPE(TYPE_UNSIGNED_INTEGER)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_CHAR), DATA_TYPE(TYPE_LONG)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_CHAR),
                     DATA_TYPE(TYPE_UNSIGNED_LONG)) &&

             !upcast(expression, &left, &right, DATA_TYPE(TYPE_CHAR), DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_INTEGER), DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_UNSIGNED_INTEGER),
                     DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_LONG), DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_UNSIGNED_LONG),
                     DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_FLOAT), DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_DOUBLE), DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_BOOL), DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_ARRAY), DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_OBJECT), DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_ALIAS), DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_FUNCTION), DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_FUNCTION_POINTER),
                     DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_FUNCTION_MEMBER),
                     DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_FUNCTION_INTERNAL),
                     DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_FUNCTION_TEMPLATE),
                     DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_FUNCTION_GROUP),
                     DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_PROTOTYPE),
                     DATA_TYPE(TYPE_STRING)) &&
             !upcast(expression, &left, &right, DATA_TYPE(TYPE_PROTOTYPE_TEMPLATE),
                     DATA_TYPE(TYPE_STRING)) &&

             !upcast_boolable_to_bool(expression, &left, &right, DATA_TYPE(TYPE_INTEGER)) &&
             !upcast_boolable_to_bool(expression, &left, &right,
                                      DATA_TYPE(TYPE_UNSIGNED_INTEGER)) &&
             !upcast_boolable_to_bool(expression, &left, &right, DATA_TYPE(TYPE_LONG)) &&
             !upcast_boolable_to_bool(expression, &left, &right, DATA_TYPE(TYPE_UNSIGNED_LONG)) &&
             !upcast_boolable_to_bool(expression, &left, &right, DATA_TYPE(TYPE_STRING)) &&
             !upcast_boolable_to_bool(expression, &left, &right,
                                      DATA_TYPE(TYPE_FUNCTION_POINTER)) &&
             !upcast_boolable_to_bool(expression, &left, &right, DATA_TYPE(TYPE_OBJECT)) &&
             !upcast_boolable_to_bool(expression, &left, &right, DATA_TYPE(TYPE_ARRAY)) &&
             !upcast_boolable_to_bool(expression, &left, &right, DATA_TYPE(TYPE_ANY)) &&
             !upcast_boolable_to_bool(expression, &left, &right, DATA_TYPE(TYPE_NULL)))
    {
      error_type_mismatch(expression->op, left, right);
    }
  }

  expression->function = NULL;
  expression->left_data_type = left;
  expression->right_data_type = right;
  expression->return_data_type = left;

  switch (op.type)
  {
  case TOKEN_AND:
  case TOKEN_OR:
    if (left.type != TYPE_BOOL)
    {
      Expr* left_cast_expression = cast_to_bool(expression->left, left);
      Expr* right_cast_expression = cast_to_bool(expression->right, right);

      if (!left_cast_expression)
      {
        error_operation_not_defined(op, left);
      }
      else if (!right_cast_expression)
      {
        error_operation_not_defined(op, right);
      }
      else
      {
        expression->left = left_cast_expression;
        expression->right = right_cast_expression;
      }
    }

    expression->left_data_type = DATA_TYPE(TYPE_BOOL);
    expression->right_data_type = DATA_TYPE(TYPE_BOOL);
    expression->return_data_type = DATA_TYPE(TYPE_BOOL);
    break;

  case TOKEN_EQUAL_EQUAL:
  case TOKEN_BANG_EQUAL:
    switch (left.type)
    {
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
    case TYPE_FLOAT:
    case TYPE_DOUBLE:
    case TYPE_BOOL:
    case TYPE_OBJECT:
    case TYPE_CHAR:
    case TYPE_STRING:
      expression->return_data_type = DATA_TYPE(TYPE_BOOL);
      break;
    default:
      error_operation_not_defined(op, left);
      break;
    }

    break;

  case TOKEN_GREATER:
  case TOKEN_GREATER_EQUAL:
  case TOKEN_LESS:
  case TOKEN_LESS_EQUAL:
    switch (left.type)
    {
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
    case TYPE_FLOAT:
    case TYPE_DOUBLE:
    case TYPE_CHAR:
      expression->return_data_type = DATA_TYPE(TYPE_BOOL);
      break;
    default:
      error_operation_not_defined(op, left);
      break;
    }
    break;

  case TOKEN_PLUS:
    switch (left.type)
    {
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
    case TYPE_FLOAT:
    case TYPE_DOUBLE:
    case TYPE_STRING:
      break;
    case TYPE_CHAR:
      expression->return_data_type = DATA_TYPE(TYPE_INTEGER);
      break;
    default:
      error_operation_not_defined(op, left);
      break;
    }
    break;

  case TOKEN_MINUS:
  case TOKEN_STAR:
  case TOKEN_SLASH:
    switch (left.type)
    {
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
    case TYPE_FLOAT:
    case TYPE_DOUBLE:
      break;
    case TYPE_CHAR:
      expression->return_data_type = DATA_TYPE(TYPE_INTEGER);
      break;
    default:
      error_operation_not_defined(op, left);
      break;
    }
    break;

  case TOKEN_PERCENT:
  case TOKEN_AMPERSAND:
  case TOKEN_PIPE:
  case TOKEN_CARET:
  case TOKEN_LESS_LESS:
  case TOKEN_GREATER_GREATER:
    switch (left.type)
    {
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
      break;
    case TYPE_CHAR:
      expression->return_data_type = DATA_TYPE(TYPE_INTEGER);
      break;
    default:
      error_operation_not_defined(op, left);
      break;
    }

    break;
  default:
    error_unknown_operation(op);
  }

  return expression->return_data_type;
}

static DataType check_variable_expression(VarExpr* expression)
{
  const char* name = expression->name.lexeme;

  VarStmt* variable = environment_get_variable(checker.environment, name);
  if (!variable)
  {
    error_cannot_find_name(expression->name, name);
    return DATA_TYPE(TYPE_VOID);
  }

  if (variable->scope == SCOPE_NONE)
  {
    error_name_inaccessible(expression->name, name);
    return DATA_TYPE(TYPE_VOID);
  }

  if (variable->scope != SCOPE_GLOBAL && variable->scope != SCOPE_CLASS &&
      variable->function != checker.function)
  {
    error_cannot_access_name_outside_function(expression->name, name);
    return DATA_TYPE(TYPE_VOID);
  }

  if (variable->scope == SCOPE_GLOBAL && (checker.function != NULL || checker.class != NULL))
  {
    variable->index = -1;
  }

  expression->variable = variable;
  expression->data_type = variable->data_type;

  expand_template_types(expression->template_types, &expression->data_type, expression->name);

  if (!checker.call || (expression->data_type.type != TYPE_FUNCTION &&
                        expression->data_type.type != TYPE_FUNCTION_MEMBER &&
                        expression->data_type.type != TYPE_FUNCTION_GROUP &&
                        expression->data_type.type != TYPE_PROTOTYPE))
    link(expression->name, variable->name, expression->name.length);

  return expression->data_type;
}

static DataType check_assignment_expression(AssignExpr* expression)
{
  DataType value_data_type = check_expression(expression->value);
  expression->value_data_type = value_data_type;

  AssignExpr* previous_assignment = checker.assignment;
  checker.assignment = expression;

  Expr* target = expression->target;
  DataType target_data_type = check_expression(target);

  checker.assignment = previous_assignment;

  if (target_data_type.type == TYPE_VOID || target_data_type.type == TYPE_ALIAS ||
      target_data_type.type == TYPE_PROTOTYPE || target_data_type.type == TYPE_PROTOTYPE_TEMPLATE ||
      target_data_type.type == TYPE_FUNCTION_TEMPLATE || target_data_type.type == TYPE_FUNCTION ||
      target_data_type.type == TYPE_FUNCTION_MEMBER ||
      target_data_type.type == TYPE_FUNCTION_GROUP ||
      target_data_type.type == TYPE_FUNCTION_INTERNAL)
  {
    error_not_assignable(expression->op);
    return DATA_TYPE(TYPE_VOID);
  }

  data_type_inference(&expression->value, &value_data_type, &target_data_type);

  if (!equal_data_type(target_data_type, value_data_type) &&
      !assignable_data_type(target_data_type, value_data_type))
  {
    error_type_mismatch(expression->op, target_data_type, value_data_type);
    return DATA_TYPE(TYPE_VOID);
  }

  expression->value_data_type = value_data_type;

  if (target->type == EXPR_VAR)
  {
    VarStmt* variable = target->var.variable;
    expression->variable = variable;
    expression->data_type = variable->data_type;

    return expression->data_type;
  }
  else if (target->type == EXPR_ACCESS)
  {
    if (!target->access.variable)
    {
      error_not_assignable(expression->op);
      return DATA_TYPE(TYPE_VOID);
    }

    VarStmt* variable = target->access.variable;
    expression->variable = variable;
    expression->data_type = variable->data_type;

    return expression->data_type;
  }
  else if (target->type == EXPR_INDEX)
  {
    if (target->index.expr_data_type.type == TYPE_STRING)
    {
      error_not_assignable(expression->op);
      return DATA_TYPE(TYPE_VOID);
    }

    if (target->index.expr_data_type.type == TYPE_OBJECT)
    {
      expression->function = target->index.function;
      expression->data_type = target->index.data_type;
    }
    else
    {
      expression->data_type = value_data_type;
    }

    expression->variable = NULL;

    return expression->data_type;
  }

  error_not_assignable(expression->op);
  return DATA_TYPE(TYPE_VOID);
}

static DataType check_call_expression(CallExpr* expression)
{
  CallExpr* previous_call = checker.call;
  checker.call = expression;

  Expr* callee = expression->callee;
  DataType callee_data_type = check_expression(callee);

  checker.call = previous_call;

  bool alias = false;
  if (callee_data_type.type == TYPE_ALIAS && callee_data_type.alias.data_type->type == TYPE_OBJECT)
  {
    callee_data_type = *callee_data_type.alias.data_type;
    callee_data_type.type = TYPE_PROTOTYPE;

    alias = true;
  }

  DataType* argument_data_types = alloca(expression->arguments.size * sizeof(DataType));
  for (unsigned int i = 0; i < expression->arguments.size; i++)
    argument_data_types[i] = check_expression(expression->arguments.elems[i]);

  expand_function_group(&callee_data_type, expression->arguments.elems, argument_data_types,
                        expression->arguments.size);

  if (callee_data_type.type == TYPE_FUNCTION_GROUP)
  {
    error_cannot_find_suitable_overload(expression->callee_token, callee_data_type);
    return DATA_TYPE(TYPE_VOID);
  }
  else if (callee_data_type.type == TYPE_FUNCTION_TEMPLATE ||
           callee_data_type.type == TYPE_PROTOTYPE_TEMPLATE)
  {
    error_missing_template_types(expression->callee_token);
    return DATA_TYPE(TYPE_VOID);
  }
  else if (callee_data_type.type == TYPE_FUNCTION_MEMBER)
  {
    FuncStmt* function = callee_data_type.function_member.function;
    Expr* argument;

    if (callee_data_type.function_member.this)
    {
      argument = callee_data_type.function_member.this;
    }
    else
    {
      argument = EXPR();
      argument->type = EXPR_VAR;
      argument->var.name = (Token){
        .length = sizeof("this") - 1,
        .lexeme = "this",
        .filename = function->name.filename,
      };
      argument->var.variable = ALLOC(VarStmt);
      argument->var.variable->scope = SCOPE_THIS;
      argument->var.template_types = NULL;
      argument->var.data_type = DATA_TYPE(TYPE_OBJECT);
      argument->var.data_type.class = checker.class;
    }

    array_prepend(&expression->arguments, argument);

    int number_of_arguments = array_size(&expression->arguments);
    int expected_number_of_arguments = array_size(&function->parameters);

    if (number_of_arguments != expected_number_of_arguments)
    {
      error_invalid_arity(expression->callee_token, expected_number_of_arguments - 1,
                          number_of_arguments - 1);
      return DATA_TYPE(TYPE_VOID);
    }

    for (int i = 1; i < number_of_arguments; i++)
    {
      VarStmt* parameter = function->parameters.elems[i];

      DataType argument_data_type = argument_data_types[i - 1];
      DataType parameter_data_type = parameter->data_type;

      data_type_inference(&expression->arguments.elems[i], &argument_data_type,
                          &parameter_data_type);

      if (!equal_data_type(argument_data_type, parameter_data_type) &&
          !assignable_data_type(parameter_data_type, argument_data_type))
      {
        error_type_mismatch(expression->argument_tokens.elems[i - 1], parameter_data_type,
                            argument_data_type);
        checker.error = false;
      }
    }

    link(expression->callee_token, function->name_raw, function->name_raw.length);

    expression->function = function;
    expression->return_data_type = function->data_type;
    expression->callee_data_type = callee_data_type;

    return expression->return_data_type;
  }
  else if (callee_data_type.type == TYPE_FUNCTION)
  {
    FuncStmt* function = callee_data_type.function;
    int number_of_arguments = array_size(&expression->arguments);
    int expected_number_of_arguments = array_size(&function->parameters);

    if (number_of_arguments != expected_number_of_arguments)
    {
      error_invalid_arity(expression->callee_token, expected_number_of_arguments,
                          number_of_arguments);
      return DATA_TYPE(TYPE_VOID);
    }

    for (int i = 0; i < number_of_arguments; i++)
    {
      VarStmt* parameter = function->parameters.elems[i];

      DataType argument_data_type = argument_data_types[i];
      DataType parameter_data_type = parameter->data_type;

      data_type_inference(&expression->arguments.elems[i], &argument_data_type,
                          &parameter_data_type);

      if (!equal_data_type(argument_data_type, parameter_data_type) &&
          !assignable_data_type(parameter_data_type, argument_data_type))
      {
        error_type_mismatch(expression->argument_tokens.elems[i], parameter_data_type,
                            argument_data_type);
        checker.error = false;
      }
    }

    if (!function->imported)
      link(expression->callee_token, function->name_raw, function->name_raw.length);

    expression->function = function;
    expression->return_data_type = function->data_type;
    expression->callee_data_type = callee_data_type;

    return expression->return_data_type;
  }
  else if (callee_data_type.type == TYPE_FUNCTION_INTERNAL ||
           callee_data_type.type == TYPE_FUNCTION_POINTER)
  {
    if (callee_data_type.function_internal.this)
    {
      Expr* argument = callee_data_type.function_internal.this;

      array_prepend(&expression->arguments, argument);
    }

    int number_of_arguments = array_size(&expression->arguments);
    int expected_number_of_arguments =
      array_size(&callee_data_type.function_internal.parameter_types);

    if (number_of_arguments != expected_number_of_arguments)
    {
      if (callee_data_type.function_internal.this)
      {
        number_of_arguments--;
        expected_number_of_arguments--;
      }

      error_invalid_arity(expression->callee_token, expected_number_of_arguments,
                          number_of_arguments);
      return DATA_TYPE(TYPE_VOID);
    }

    int offset = 0;
    if (callee_data_type.type == TYPE_FUNCTION_INTERNAL && callee_data_type.function_internal.this)
      offset = 1;

    for (int i = offset; i < number_of_arguments; i++)
    {
      DataType argument_data_type = argument_data_types[i - offset];
      DataType parameter_data_type = callee_data_type.function_internal.parameter_types.elems[i];

      data_type_inference(&expression->arguments.elems[i], &argument_data_type,
                          &parameter_data_type);

      if (!equal_data_type(argument_data_type, parameter_data_type) &&
          !assignable_data_type(parameter_data_type, argument_data_type))
      {
        Token argument_token;

        if (callee_data_type.function_internal.this)
          argument_token = expression->argument_tokens.elems[i - 1];
        else
          argument_token = expression->argument_tokens.elems[i];

        error_type_mismatch(argument_token, parameter_data_type, argument_data_type);
        checker.error = false;
      }
    }

    if (callee_data_type.type == TYPE_FUNCTION_INTERNAL)
      expression->function_name = callee_data_type.function_internal.name;

    expression->return_data_type = *callee_data_type.function_internal.return_type;
    expression->callee_data_type = callee_data_type;

    return expression->return_data_type;
  }
  else if (callee_data_type.type == TYPE_PROTOTYPE)
  {
    ClassStmt* class = callee_data_type.class;
    VarStmt* variable = map_get_var_stmt(class->members, "__init__");

    if (variable && (variable->data_type.type == TYPE_FUNCTION_MEMBER ||
                     variable->data_type.type == TYPE_FUNCTION_GROUP))
    {
      DataType function_data_type = variable->data_type;
      expand_function_group(&function_data_type, expression->arguments.elems, argument_data_types,
                            expression->arguments.size);

      if (function_data_type.type == TYPE_FUNCTION_GROUP)
      {
        error_cannot_find_suitable_overload(expression->callee_token, function_data_type);
        return DATA_TYPE(TYPE_VOID);
      }

      FuncStmt* function = function_data_type.type == TYPE_FUNCTION
                             ? function_data_type.function
                             : function_data_type.function_member.function;
      int number_of_arguments = array_size(&expression->arguments);
      int expected_number_of_arguments = array_size(&function->parameters) - 1;

      if (number_of_arguments != expected_number_of_arguments)
      {
        error_invalid_arity(expression->callee_token, expected_number_of_arguments,
                            number_of_arguments);
        return DATA_TYPE(TYPE_VOID);
      }

      for (int i = 0; i < number_of_arguments; i++)
      {
        VarStmt* parameter = function->parameters.elems[i + 1];

        DataType argument_data_type = argument_data_types[i];
        DataType parameter_data_type = parameter->data_type;

        data_type_inference(&expression->arguments.elems[i], &argument_data_type,
                            &parameter_data_type);

        if (!equal_data_type(argument_data_type, parameter_data_type) &&
            !assignable_data_type(parameter_data_type, argument_data_type))
        {
          error_type_mismatch(expression->argument_tokens.elems[i], parameter_data_type,
                              argument_data_type);
          checker.error = false;
        }
      }

      expression->function_name =
        function_data_type_to_string(class->name.lexeme, function_data_type, false);
      expression->function = function;
    }
    else
    {
      int number_of_arguments = array_size(&expression->arguments);
      if (number_of_arguments > 0)
      {
        error_invalid_arity(expression->callee_token, 0, number_of_arguments);
        return DATA_TYPE(TYPE_VOID);
      }

      expression->function_name = memory_sprintf("%s()", class->name.lexeme);
      expression->function = class->default_constructor;
    }

    link(expression->callee_token, expression->function->name,
         alias ? expression->callee_token.end_column - expression->callee_token.start_column
               : class->name_raw.length);

    expression->callee_data_type = callee_data_type;
    expression->return_data_type = token_to_data_type(class->name);

    return expression->return_data_type;
  }
  else if (callee_data_type.type == TYPE_ALIAS)
  {
    DataType data_type = *callee_data_type.alias.data_type;

    int number_of_arguments = array_size(&expression->arguments);
    if (number_of_arguments == 1)
    {
      DataType argument_data_type = argument_data_types[0];

      data_type_inference(&expression->arguments.elems[0], &argument_data_type, &data_type);

      if (!equal_data_type(argument_data_type, data_type) &&
          !assignable_data_type(data_type, argument_data_type))
      {
        error_type_mismatch(expression->argument_tokens.elems[0], data_type, argument_data_type);
        checker.error = false;
      }
    }
    else if (number_of_arguments != 0)
    {
      error_invalid_one_or_more_arity(expression->callee_token, number_of_arguments);
    }

    expression->callee_data_type = callee_data_type;
    expression->return_data_type = data_type;

    return expression->return_data_type;
  }
  else
  {
    error_not_callable(expression->callee_token);
    return DATA_TYPE(TYPE_VOID);
  }
}

static DataType check_access_expression(AccessExpr* expression)
{
  DataType data_type = check_expression(expression->expr);

  if (data_type.type != TYPE_OBJECT && data_type.type != TYPE_PROTOTYPE &&
      expression->template_types)
  {
    error_not_a_template_type(expression->name, expression->name.lexeme);
    return DATA_TYPE(TYPE_VOID);
  }

  if (data_type.type == TYPE_OBJECT || data_type.type == TYPE_PROTOTYPE)
  {
    const char* name = expression->name.lexeme;

    ClassStmt* class = data_type.class;
    VarStmt* variable = map_get_var_stmt(class->members, name);

    if (!variable)
    {
      error_cannot_find_member_name(expression->name, name, data_type);
      return DATA_TYPE(TYPE_VOID);
    }

    if (data_type.type == TYPE_PROTOTYPE && (variable->data_type.type != TYPE_FUNCTION_TEMPLATE &&
                                             variable->data_type.type != TYPE_FUNCTION_MEMBER &&
                                             variable->data_type.type != TYPE_FUNCTION_GROUP))
    {
      error_cannot_find_member_name(expression->name, name, data_type);
      return DATA_TYPE(TYPE_VOID);
    }

    expression->variable = variable;
    expression->data_type = variable->data_type;
    expression->expr_data_type = data_type;

    expand_template_types(expression->template_types, &expression->data_type, expression->name);

    if (expression->data_type.type == TYPE_FUNCTION_MEMBER)
    {
      if (data_type.type == TYPE_PROTOTYPE)
      {
        expression->data_type.type = TYPE_FUNCTION;
        expression->data_type.function = expression->data_type.function_member.function;
      }
      else
      {
        expression->data_type.function_member.this = expression->expr;
      }
    }
    else if (expression->data_type.type == TYPE_FUNCTION_GROUP)
    {
      DataType expression_data_type = DATA_TYPE(TYPE_FUNCTION_GROUP);
      array_init(&expression_data_type.function_group);

      DataType item;
      array_foreach(&expression->data_type.function_group, item)
      {
        if (item.type == TYPE_FUNCTION_MEMBER)
        {
          DataType function_data_type = item;

          if (data_type.type == TYPE_PROTOTYPE)
          {
            function_data_type.type = TYPE_FUNCTION;
            function_data_type.function = item.function_member.function;
          }
          else
          {
            function_data_type.function_member.this = expression->expr;
          }

          array_add(&expression_data_type.function_group, function_data_type);
        }
      }

      expression->data_type = expression_data_type;
    }

    if (expression->data_type.type != TYPE_FUNCTION &&
        expression->data_type.type != TYPE_FUNCTION_MEMBER &&
        expression->data_type.type != TYPE_FUNCTION_GROUP)
      link(expression->name, variable->name, expression->name.length);

    return expression->data_type;
  }
  else if (data_type.type == TYPE_ARRAY)
  {
    const char* name = expression->name.lexeme;
    if (strcmp("length", name) == 0 || strcmp("capacity", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_INTEGER);
      expression->expr_data_type = data_type;
      expression->variable = NULL;

      return expression->data_type;
    }
    else if (strcmp("__begin__", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "array.begin";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_INTEGER;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("__hasNext__", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "array.has_next";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_BOOL;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_INTEGER));

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("__next__", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "array.next";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_INTEGER;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_INTEGER));

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("push", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "array.push";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_VOID;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types,
                array_data_type_element(data_type));

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("pushString", name) == 0)
    {
      if (array_data_type_element(data_type).type != TYPE_CHAR)
      {
        error_cannot_find_member_name(expression->name, name, data_type);
        return DATA_TYPE(TYPE_VOID);
      }

      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "array.push_string";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_VOID;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_STRING));

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("pop", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "array.pop";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      *expression->data_type.function_internal.return_type = array_data_type_element(data_type);

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("clear", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "array.clear";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_VOID;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("reserve", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "array.reserve";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_VOID;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      for (int i = 0; i < *data_type.array.count; i++)
      {
        array_add(&expression->data_type.function_internal.parameter_types,
                  DATA_TYPE(TYPE_INTEGER));
      }

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("remove", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "array.remove";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      *expression->data_type.function_internal.return_type = array_data_type_element(data_type);

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_INTEGER));

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("toString", name) == 0)
    {
      if (array_data_type_element(data_type).type != TYPE_CHAR)
      {
        error_cannot_find_member_name(expression->name, name, data_type);
        return DATA_TYPE(TYPE_VOID);
      }

      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "array.to_string";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_STRING;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("join", name) == 0)
    {
      if (array_data_type_element(data_type).type != TYPE_STRING)
      {
        error_cannot_find_member_name(expression->name, name, data_type);
        return DATA_TYPE(TYPE_VOID);
      }

      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.join";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_STRING;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_STRING));

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }

    error_cannot_find_member_name(expression->name, name, data_type);
    return DATA_TYPE(TYPE_VOID);
  }
  else if (data_type.type == TYPE_STRING)
  {
    const char* name = expression->name.lexeme;
    if (strcmp("length", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_INTEGER);
      expression->expr_data_type = data_type;
      expression->variable = NULL;

      return expression->data_type;
    }
    else if (strcmp("__begin__", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.begin";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_INTEGER;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("__hasNext__", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.has_next";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_BOOL;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_INTEGER));

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("__next__", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.next";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_INTEGER;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_INTEGER));

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("hash", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.hash";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_UNSIGNED_LONG;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("indexOf", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.index_of";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_INTEGER;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("split", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.split";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_ARRAY;
      expression->data_type.function_internal.return_type->array.data_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->array.data_type->type = TYPE_STRING;
      expression->data_type.function_internal.return_type->array.count = ALLOC(unsigned char);
      *expression->data_type.function_internal.return_type->array.count = 1;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_STRING));

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("trim", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.trim";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_STRING;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("contains", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.contains";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_BOOL;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("count", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.count";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_INTEGER;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("replace", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.replace";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_STRING;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("startsWith", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.starts_with";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_BOOL;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("endsWith", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.ends_with";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_BOOL;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("toArray", name) == 0)
    {
      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = "string.to_array";
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_ARRAY;
      expression->data_type.function_internal.return_type->array.data_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->array.data_type->type = TYPE_CHAR;
      expression->data_type.function_internal.return_type->array.count = ALLOC(unsigned char);
      *expression->data_type.function_internal.return_type->array.count = 1;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }

    error_cannot_find_member_name(expression->name, name, data_type);
    return DATA_TYPE(TYPE_VOID);
  }
  else if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_UNSIGNED_INTEGER ||
           data_type.type == TYPE_LONG || data_type.type == TYPE_UNSIGNED_LONG ||
           data_type.type == TYPE_FLOAT || data_type.type == TYPE_DOUBLE ||
           data_type.type == TYPE_CHAR || data_type.type == TYPE_BOOL)
  {
    const char* name = expression->name.lexeme;

    if (strcmp("hash", name) == 0)
    {
      const char* function_name;

      switch (data_type.type)
      {
      case TYPE_BOOL:
      case TYPE_CHAR:
      case TYPE_INTEGER:
      case TYPE_UNSIGNED_INTEGER:
        function_name = "int.hash";
        break;
      case TYPE_FLOAT:
        function_name = "float.hash";
        break;

      case TYPE_LONG:
      case TYPE_UNSIGNED_LONG:
        function_name = "long.hash";
        break;
      case TYPE_DOUBLE:
        function_name = "double.hash";
        break;

      default:
        UNREACHABLE("Unknown data type hash");
      }

      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = function_name;
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = TYPE_UNSIGNED_LONG;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }
    else if (strcmp("sqrt", name) == 0)
    {
      const char* function_name;
      switch (data_type.type)
      {

      case TYPE_BOOL:
      case TYPE_CHAR:
      case TYPE_INTEGER:
      case TYPE_UNSIGNED_INTEGER:
      case TYPE_LONG:
      case TYPE_UNSIGNED_LONG:
        error_cannot_find_member_name(expression->name, name, data_type);
        return DATA_TYPE(TYPE_VOID);
      case TYPE_FLOAT:
        function_name = "float.sqrt";
        break;
      case TYPE_DOUBLE:
        function_name = "double.sqrt";
        break;
      default:
        UNREACHABLE("Unknown data type hash");
      }

      expression->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
      expression->data_type.function_internal.name = function_name;
      expression->data_type.function_internal.this = expression->expr;
      expression->data_type.function_internal.return_type = ALLOC(DataType);
      expression->data_type.function_internal.return_type->type = data_type.type;

      array_init(&expression->data_type.function_internal.parameter_types);
      array_add(&expression->data_type.function_internal.parameter_types, data_type);

      expression->variable = NULL;
      expression->expr_data_type = data_type;

      return expression->data_type;
    }

    error_cannot_find_member_name(expression->name, name, data_type);
    return DATA_TYPE(TYPE_VOID);
  }
  else
  {
    error_not_an_object(expression->expr_token);
    return DATA_TYPE(TYPE_VOID);
  }
}

static DataType check_index_expression(IndexExpr* expression)
{
  DataType index_data_type = check_expression(expression->index);
  DataType expr_data_type = check_expression(expression->expr);

  if (expr_data_type.type == TYPE_STRING)
  {
    if (!is_int_data_type(index_data_type))
    {
      error_index_not_an_integral(expression->expr_token);
      return DATA_TYPE(TYPE_VOID);
    }

    expression->data_type = DATA_TYPE(TYPE_CHAR);
    expression->expr_data_type = expr_data_type;
    expression->index_data_type = index_data_type;

    return expression->data_type;
  }
  else if (expr_data_type.type == TYPE_ARRAY)
  {
    if (!is_int_data_type(index_data_type))
    {
      error_index_not_an_integral(expression->expr_token);
      return DATA_TYPE(TYPE_VOID);
    }

    expression->data_type = array_data_type_element(expr_data_type);
    expression->expr_data_type = expr_data_type;
    expression->index_data_type = index_data_type;

    return expression->data_type;
  }
  else if (expr_data_type.type == TYPE_OBJECT)
  {
    ClassStmt* class = expr_data_type.class;
    VarStmt* variable =
      map_get_var_stmt(class->members, checker.assignment ? "__set__" : "__get__");
    DataType value_data_type =
      checker.assignment ? checker.assignment->value_data_type : DATA_TYPE(TYPE_VOID);

    if (!variable || (variable->data_type.type != TYPE_FUNCTION_MEMBER &&
                      variable->data_type.type != TYPE_FUNCTION_GROUP))
    {
      error_not_indexable_missing_overload(expression->expr_token, index_data_type,
                                           value_data_type);
      return DATA_TYPE(TYPE_VOID);
    }

    DataType function_data_type = variable->data_type;

    if (checker.assignment)
      expand_function_group(&function_data_type,
                            (Expr*[]){ expression->index, checker.assignment->value },
                            (DataType[]){ index_data_type, value_data_type }, 2);
    else
      expand_function_group(&function_data_type, (Expr*[]){ expression->index }, &index_data_type,
                            1);

    if (function_data_type.type == TYPE_FUNCTION_GROUP)
    {
      error_not_indexable_missing_overload(expression->expr_token, index_data_type,
                                           value_data_type);
      return DATA_TYPE(TYPE_VOID);
    }

    FuncStmt* function = function_data_type.function_member.function;
    if (function->parameters.size < 2)
    {
      error_not_indexable_missing_overload(expression->expr_token, index_data_type,
                                           value_data_type);
      return DATA_TYPE(TYPE_VOID);
    }

    data_type_inference(&expression->index, &index_data_type,
                        &array_at(&function->parameters, 1)->data_type);

    if (!equal_data_type(index_data_type, array_at(&function->parameters, 1)->data_type) &&
        !assignable_data_type(array_at(&function->parameters, 1)->data_type, index_data_type))
    {
      error_not_indexable_missing_overload(expression->expr_token, index_data_type,
                                           value_data_type);
      return DATA_TYPE(TYPE_VOID);
    }

    if (checker.assignment)
    {
      if (function->parameters.size < 3)
      {
        error_not_indexable_missing_overload(expression->expr_token, index_data_type,
                                             value_data_type);
        return DATA_TYPE(TYPE_VOID);
      }

      data_type_inference(&checker.assignment->value, &value_data_type,
                          &array_at(&function->parameters, 2)->data_type);

      if (!equal_data_type(value_data_type, array_at(&function->parameters, 2)->data_type) &&
          !assignable_data_type(array_at(&function->parameters, 2)->data_type, value_data_type))
      {
        error_not_indexable_missing_overload(expression->expr_token, index_data_type,
                                             value_data_type);
        return DATA_TYPE(TYPE_VOID);
      }

      link(checker.assignment->op, function->name, checker.assignment->op.length);
    }

    expression->function = function;
    expression->data_type = function->data_type;
    expression->expr_data_type = expr_data_type;
    expression->index_data_type = index_data_type;

    return checker.assignment ? value_data_type : function->data_type;
  }

  error_not_indexable(expression->expr_token, expr_data_type);
  return DATA_TYPE(TYPE_VOID);
}

static DataType check_array_expression(LiteralArrayExpr* expression)
{
  expression->data_type = DATA_TYPE(TYPE_ARRAY);
  expression->data_type.array.data_type = ALLOC(DataType);
  expression->data_type.array.count = ALLOC(unsigned char);
  expression->data_type.array.token = expression->token;
  expression->data_type.array.values = expression->values;
  expression->data_type.array.tokens = expression->tokens;

  *expression->data_type.array.count = 1;
  *expression->data_type.array.data_type = DATA_TYPE(TYPE_VOID);

  array_add(&checker.literal_arrays, expression);

  return expression->data_type;
}

static DataType check_is_expression(IsExpr* expression)
{
  expression->expr_data_type = check_expression(expression->expr);
  expression->is_data_type = data_type_token_to_data_type(expression->is_data_type_token);

  switch (expression->expr_data_type.type)
  {
  case TYPE_ANY:
    if (!assignable_to_any(expression->expr_data_type, expression->is_data_type))
    {
      error_type_is_not_assignable(expression->is_data_type_token.token, expression->is_data_type,
                                   expression->expr_data_type);
      return DATA_TYPE(TYPE_VOID);
    }

    break;

  default:
    error_is_only_works_on_any(expression->expr_token);
    return DATA_TYPE(TYPE_VOID);
  }

  return DATA_TYPE(TYPE_BOOL);
}

static DataType check_if_expression(IfExpr* expression)
{
  DataType data_type = check_expression(expression->condition);
  if (data_type.type != TYPE_BOOL)
  {
    Expr* cast_expression = cast_to_bool(expression->condition, data_type);
    if (cast_expression)
      expression->condition = cast_expression;
    else
      error_condition_is_not_bool(expression->condition_token);
  }

  DataType left_data_type = check_expression(expression->left);
  DataType right_data_type = check_expression(expression->right);

  data_type_inference(&expression->right, &right_data_type, &left_data_type);

  if (!equal_data_type(left_data_type, right_data_type) &&
      !assignable_data_type(left_data_type, right_data_type))
  {
    error_ternary_type_mismatch(expression->body_token, left_data_type, right_data_type);
  }

  return left_data_type;
}

static DataType check_expression(Expr* expression)
{
  switch (expression->type)
  {
  case EXPR_CAST:
    return check_cast_expression(&expression->cast);
  case EXPR_LITERAL:
    return check_literal_expression(&expression->literal);
  case EXPR_GROUP:
    return check_group_expression(&expression->group);
  case EXPR_BINARY:
    return check_binary_expression(&expression->binary);
  case EXPR_UNARY:
    return check_unary_expression(&expression->unary);
  case EXPR_VAR:
    return check_variable_expression(&expression->var);
  case EXPR_ASSIGN:
    return check_assignment_expression(&expression->assign);
  case EXPR_CALL:
    return check_call_expression(&expression->call);
  case EXPR_ACCESS:
    return check_access_expression(&expression->access);
  case EXPR_INDEX:
    return check_index_expression(&expression->index);
  case EXPR_ARRAY:
    return check_array_expression(&expression->array);
  case EXPR_IS:
    return check_is_expression(&expression->is);
  case EXPR_IF:
    return check_if_expression(&expression->cond);
  }

  UNREACHABLE("Unhandled expression");
}

static void check_expression_statement(ExprStmt* statement)
{
  statement->data_type = check_expression(statement->expr);
}

static void check_return_statement(ReturnStmt* statement)
{
  if (!checker.function)
  {
    if (statement->expr)
    {
      error_should_not_return_value_in_top_level(statement->keyword);
      return;
    }

    return;
  }

  if (statement->expr)
  {
    if (checker.function->data_type.type == TYPE_VOID)
    {
      error_should_not_return_value(statement->keyword, checker.function->name.lexeme);
      return;
    }

    DataType data_type = check_expression(statement->expr);
    data_type_inference(&statement->expr, &data_type, &checker.function->data_type);

    if (!equal_data_type(checker.function->data_type, data_type) &&
        !assignable_data_type(checker.function->data_type, data_type))
    {
      error_type_mismatch(statement->keyword, checker.function->data_type, data_type);
      return;
    }
  }
  else
  {
    if (checker.function->data_type.type != TYPE_VOID)
    {
      error_should_return_value(statement->keyword, checker.function->name.lexeme);
      return;
    }
  }
}

static void check_continue_statement(ContinueStmt* statement)
{
  if (!checker.loop)
  {
    error_unexpected_continue(statement->keyword);
  }
}

static void check_break_statement(BreakStmt* statement)
{
  if (!checker.loop)
  {
    error_unexpected_break(statement->keyword);
  }
}

static void check_import_statement(ImportStmt* statement)
{
  if (checker.environment != checker.global_environment)
  {
    error_unexpected_import(statement->keyword);
    return;
  }

  Token definition;
  definition.type = TOKEN_NONE;
  definition.start_line = 1;
  definition.start_column = 1;
  definition.end_line = 1;
  definition.end_column = 1;
  definition.filename = statement->filename.lexeme;
  definition.length = statement->filename.length;

  link(statement->filename, definition,
       statement->filename.end_column - statement->filename.start_column);
}

static void check_alias_statement(AliasStmt* statement)
{
  if (checker.environment != checker.global_environment)
  {
    error_unexpected_alias(statement->keyword);
    return;
  }
}

static void check_any_statement(AnyStmt* statement)
{
  if (checker.environment != checker.global_environment)
  {
    error_unexpected_any(statement->keyword);
    return;
  }
}

static void check_if_statement(IfStmt* statement)
{
  DataType data_type = check_expression(statement->condition);
  if (data_type.type != TYPE_BOOL)
  {
    Expr* cast_expression = cast_to_bool(statement->condition, data_type);
    if (cast_expression)
      statement->condition = cast_expression;
    else
      error_condition_is_not_bool(statement->keyword);
  }

  IfStmt* previous_cond = checker.cond;
  checker.cond = statement;
  checker.environment = environment_init(checker.environment);

  Stmt* body_statement;
  array_foreach(&statement->then_branch, body_statement)
  {
    check_statement(body_statement, true);
  }

  checker.environment = checker.environment->parent;

  if (statement->else_branch.elems)
  {
    checker.environment = environment_init(checker.environment);

    Stmt* body_statement;
    array_foreach(&statement->else_branch, body_statement)
    {
      check_statement(body_statement, true);
    }

    checker.environment = checker.environment->parent;
  }

  checker.cond = previous_cond;
}

static void check_while_statement(WhileStmt* statement)
{
  checker.environment = environment_init(checker.environment);

  Stmt* initializer_statement;
  array_foreach(&statement->initializer, initializer_statement)
  {
    check_statement(initializer_statement, true);
  }

  DataType data_type = check_expression(statement->condition);
  if (data_type.type != TYPE_BOOL)
  {
    Expr* cast_expression = cast_to_bool(statement->condition, data_type);
    if (cast_expression)
      statement->condition = cast_expression;
    else
      error_condition_is_not_bool(statement->keyword);
  }

  WhileStmt* previous_loop = checker.loop;
  checker.loop = statement;
  checker.environment = environment_init(checker.environment);

  Stmt* body_statement;
  array_foreach(&statement->body, body_statement)
  {
    check_statement(body_statement, true);
  }

  checker.loop = previous_loop;
  checker.environment = checker.environment->parent;

  Stmt* incrementer_statement;
  array_foreach(&statement->incrementer, incrementer_statement)
  {
    check_statement(incrementer_statement, true);
  }

  checker.environment = checker.environment->parent;
}

static void check_variable_declaration(VarStmt* statement)
{
  if (statement->initializer)
  {
    statement->initializer_data_type = check_expression(statement->initializer);
  }

  if (statement->scope == SCOPE_NONE)
  {
    init_variable_declaration(statement);
  }

  if (statement->initializer)
  {
    data_type_inference(&statement->initializer, &statement->initializer_data_type,
                        &statement->data_type);

    if (!equal_data_type(statement->data_type, statement->initializer_data_type) &&
        !assignable_data_type(statement->data_type, statement->initializer_data_type))
    {
      error_type_mismatch(statement->equals, statement->data_type,
                          statement->initializer_data_type);
    }
  }
}

static void check_match_statement(MatchStmt* statement)
{
  DataType data_type = check_expression(statement->expression);
  statement->data_type = data_type;

  if (data_type.type != TYPE_ANY && data_type.type != TYPE_ALIAS)
  {
    error_only_any_and_template_type(statement->keyword, data_type);
    return;
  }

  MatchStmt* previous_match = checker.match;
  checker.match = statement;

  MapSInt type_set;
  map_init_sint(&type_set, 0, 0);

  ArrayStmt body;
  array_foreach(&statement->match_bodies, body)
  {
    checker.environment = environment_init(checker.environment);

    VarStmt* variable_statement = statement->match_types.elems[_i];
    check_variable_declaration(variable_statement);

    const char* variable_data_type_string = data_type_to_string(variable_statement->data_type);
    if (map_get_sint(&type_set, variable_data_type_string))
    {
      error_case_already_exists(variable_statement->type.token, variable_statement->data_type);
      checker.error = false;
    }
    else
    {
      map_put_sint(&type_set, variable_data_type_string, true);
    }

    if (data_type.type == TYPE_ALIAS)
    {
      checker.environment = checker.environment->parent;

      if (memcmp(&variable_statement->name, &statement->expression->var.name, sizeof(Token)) != 0)
      {
        error_name_cannot_appear_after_type_when_template_type(variable_statement->name);
        checker.error = false;
      }

      if (!equal_data_type(variable_statement->data_type, *data_type.alias.data_type))
      {
        continue;
      }
    }
    else
    {
      if (variable_statement->data_type.type == TYPE_ANY)
      {
        error_not_compatible_with_any(variable_statement->type.token, variable_data_type_string);
        checker.error = false;
      }

      if (!assignable_to_any(data_type, variable_statement->data_type))
      {
        error_type_is_not_assignable(variable_statement->type.token, variable_statement->data_type,
                                     data_type);
        checker.error = false;
      }
    }

    Stmt* body_statement;
    array_foreach(&body, body_statement)
    {
      check_statement(body_statement, true);
    }

    if (data_type.type == TYPE_ANY)
    {
      checker.environment = checker.environment->parent;
    }
  }

  if (data_type.type == TYPE_ANY && !statement->default_case)
  {
    ArrayStr missing_cases;
    array_init(&missing_cases);

    DataType case_data_type;
    array_foreach(&data_type.any->data_types, case_data_type)
    {
      const char* data_type_string = data_type_to_string(case_data_type);

      if (!map_get_sint(&type_set, data_type_string))
      {
        array_add(&missing_cases, data_type_string);
      }
    }

    if (missing_cases.size)
    {
      error_match_not_exhaustive(statement->keyword, missing_cases);
    }
  }

  checker.environment = environment_init(checker.environment);

  Stmt* body_statement;
  array_foreach(&statement->default_body, body_statement)
  {
    check_statement(body_statement, true);
  }

  checker.environment = checker.environment->parent;
  checker.match = previous_match;
}

static void check_get_function_declaration(FuncStmt* function)
{
  if (strcmp(function->name_raw.lexeme, "__get__") == 0)
  {
    int got = array_size(&function->parameters);
    int expected = 2;

    if (expected != got)
    {
      error_invalid_get_arity(function->name);

      checker.error = false;
      return;
    }
  }
}

static void check_set_function_declaration(FuncStmt* function)
{
  if (strcmp(function->name_raw.lexeme, "__set__") == 0)
  {
    int got = array_size(&function->parameters);
    int expected = 3;

    if (expected != got)
    {
      error_invalid_set_arity(function->name);

      checker.error = false;
      return;
    }
  }
}

static void check_str_function_declaration(FuncStmt* function)
{
  if (strcmp(function->name_raw.lexeme, "__str__") == 0)
  {
    int got = array_size(&function->parameters);
    int expected = 1;

    if (expected != got)
    {
      error_invalid_str_arity(function->name);

      checker.error = false;
      return;
    }

    if (function->data_type.type != TYPE_STRING)
    {
      error_invalid_str_return_type(function->name);

      checker.error = false;
      return;
    }
  }
}

static void check_binary_overload_function_declaration(FuncStmt* function, const char* name)
{
  if (strcmp(function->name_raw.lexeme, name) == 0)
  {
    int got = array_size(&function->parameters);
    int expected = 2;

    if (expected != got)
    {
      error_invalid_binary_arity(function->name, name);

      checker.error = false;
      return;
    }
  }
}

static void check_function_declaration(FuncStmt* statement)
{
  if (checker.function || checker.loop || checker.match || checker.cond)
  {
    init_function_declaration(statement);
  }

  if (statement->body.size && statement->imported)
  {
    error_imported_functions_cannot_have_bodies(statement->name);
    return;
  }

  FuncStmt* previous_function = checker.function;
  checker.function = statement;

  Environment* previous_environment = checker.environment;
  checker.environment = environment_init(checker.environment);

  int index = 0;
  VarStmt* parameter;

  array_foreach(&statement->parameters, parameter)
  {
    const char* name = parameter->name.lexeme;
    if (environment_check_variable(checker.environment, name))
    {
      error_name_already_exists(parameter->name, name);
      continue;
    }

    parameter->scope = SCOPE_LOCAL;
    parameter->index = index++;
    parameter->function = statement;

    environment_set_variable(checker.environment, name, parameter);
  }

  if (!statement->imported && statement->data_type.type != TYPE_VOID &&
      !analyze_statements(statement->body))
  {
    error_no_return(statement->name);
  }

  Stmt* body_statement;
  array_foreach(&statement->body, body_statement)
  {
    check_statement(body_statement, true);
  }

  if (checker.class)
  {
    check_get_function_declaration(statement);
    check_set_function_declaration(statement);
    check_str_function_declaration(statement);

    check_binary_overload_function_declaration(statement, "__add__");
    check_binary_overload_function_declaration(statement, "__sub__");
    check_binary_overload_function_declaration(statement, "__div__");
    check_binary_overload_function_declaration(statement, "__mul__");

    check_binary_overload_function_declaration(statement, "__mod__");
    check_binary_overload_function_declaration(statement, "__and__");
    check_binary_overload_function_declaration(statement, "__or__");
    check_binary_overload_function_declaration(statement, "__xor__");
    check_binary_overload_function_declaration(statement, "__lshift__");
    check_binary_overload_function_declaration(statement, "__rshift__");

    check_binary_overload_function_declaration(statement, "__lt__");
    check_binary_overload_function_declaration(statement, "__le__");
    check_binary_overload_function_declaration(statement, "__gt__");
    check_binary_overload_function_declaration(statement, "__ge__");
    check_binary_overload_function_declaration(statement, "__eq__");
    check_binary_overload_function_declaration(statement, "__ne__");
  }

  checker.environment = previous_environment;
  checker.function = previous_function;
}

static void check_class_declaration(ClassStmt* statement)
{
  if (checker.function || checker.loop || checker.match || checker.class || checker.cond)
  {
    error_unexpected_class(statement->name);
    return;
  }

  ClassStmt* previous_class = checker.class;
  checker.class = statement;

  Environment* previous_environment = checker.environment;
  checker.environment = statement->environment;

  int offset = 0;
  VarStmt* variable_statement;
  array_foreach(&statement->variables, variable_statement)
  {
    check_variable_declaration(variable_statement);

    const int size = size_data_type(variable_statement->data_type);
    if (size > statement->alignment)
      statement->alignment = size;

    variable_statement->offset = align(offset, size);
    offset = size + variable_statement->offset;
  }

  statement->size = align(offset, statement->alignment);

  FuncStmt* function_statement;
  array_foreach(&statement->functions, function_statement)
  {
    check_function_declaration(function_statement);
  }

  checker.environment = previous_environment;
  checker.class = previous_class;
}

static void check_class_template_declaration(ClassTemplateStmt* statement)
{
  checker.class_template = statement;

  ClassStmt* class_statement;
  array_foreach(&statement->classes, class_statement)
  {
    TokenLink* previous_template = checker.template;
    checker.template = statement->links.elems[_i];

    check_class_declaration(class_statement);

    checker.template = previous_template;
  }

  checker.class_template = NULL;
}

static void check_statement(Stmt* statement, bool synchronize)
{
  if (synchronize)
    checker.error = false;

  switch (statement->type)
  {
  case STMT_EXPR:
    check_expression_statement(&statement->expr);
    return;
  case STMT_IF:
    check_if_statement(&statement->cond);
    return;
  case STMT_WHILE:
    check_while_statement(&statement->loop);
    return;
  case STMT_MATCH:
    check_match_statement(&statement->match);
    return;
  case STMT_RETURN:
    check_return_statement(&statement->ret);
    return;
  case STMT_CONTINUE:
    check_continue_statement(&statement->cont);
    return;
  case STMT_BREAK:
    check_break_statement(&statement->brk);
    return;
  case STMT_IMPORT:
    check_import_statement(&statement->import);
    return;
  case STMT_ALIAS:
    check_alias_statement(&statement->alias);
    return;
  case STMT_ANY:
    check_any_statement(&statement->any);
    return;
  case STMT_FUNCTION_DECL:
    check_function_declaration(&statement->func);
    return;
  case STMT_VARIABLE_DECL:
    check_variable_declaration(&statement->var);
    return;
  case STMT_CLASS_DECL:
    check_class_declaration(&statement->class);
    return;
  case STMT_FUNCTION_TEMPLATE_DECL:
    if (checker.function || checker.loop || checker.match || checker.cond)
      init_function_template_declaration(&statement->func_template);

    return;

  case STMT_CLASS_TEMPLATE_DECL:
    return;
  }

  UNREACHABLE("Unhandled statement");
}

static bool analyze_statement(Stmt* statement)
{
  switch (statement->type)
  {
  case STMT_RETURN:
    return true;

  case STMT_IF:
    return analyze_statements(statement->cond.then_branch) &&
           analyze_statements(statement->cond.else_branch);

  case STMT_MATCH: {
    ArrayStmt body;
    array_foreach(&statement->match.match_bodies, body)
    {
      if (!analyze_statements(body))
        return false;
    }

    if (!analyze_statements(statement->match.default_body))
      return false;

    return true;
  }

  case STMT_WHILE:
  case STMT_EXPR:
  case STMT_CONTINUE:
  case STMT_BREAK:
  case STMT_IMPORT:
  case STMT_ALIAS:
  case STMT_ANY:
  case STMT_FUNCTION_DECL:
  case STMT_VARIABLE_DECL:
  case STMT_CLASS_DECL:
  case STMT_CLASS_TEMPLATE_DECL:
  case STMT_FUNCTION_TEMPLATE_DECL:
    return false;
  }

  UNREACHABLE("Unexpected statement to analyze");
}

static bool analyze_statements(ArrayStmt statements)
{
  Stmt* statement;
  array_foreach(&statements, statement)
  {
    if (analyze_statement(statement))
      return true;
  }

  return false;
}

static void init_globals(void)
{
  VarStmt* variable = ALLOC(VarStmt);
  variable->name = TOKEN_EMPTY();
  variable->type = DATA_TYPE_TOKEN_EMPTY();
  variable->function = NULL;
  variable->initializer = NULL;
  variable->scope = SCOPE_GLOBAL;
  variable->index = -1;
  variable->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
  variable->data_type.function_internal.name = "panic";
  variable->data_type.function_internal.this = NULL;
  variable->data_type.function_internal.return_type = ALLOC(DataType);
  variable->data_type.function_internal.return_type->type = TYPE_VOID;

  array_init(&variable->data_type.function_internal.parameter_types);
  array_add(&variable->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_STRING));

  environment_set_variable(checker.environment, variable->data_type.function_internal.name,
                           variable);
}

void checker_init(ArrayArrayStmt statements_list,
                  void (*error_callback)(const char* filename, int start_line, int start_column,
                                         int end_line, int end_column, const char* message),
                  void (*link_callback)(const char* ref_filename, int ref_line, int ref_column,
                                        const char* def_filename, int def_line, int def_column,
                                        int length))
{
  checker.statements_list = statements_list;
  checker.error_callback = error_callback;
  checker.link_callback = link_callback;
  checker.function = NULL;
  checker.template = NULL;
  checker.class = NULL;
  checker.class_template = NULL;
  checker.loop = NULL;
  checker.match = NULL;
  checker.cond = NULL;
  checker.assignment = NULL;
  checker.call = NULL;
  checker.errors = 0;
  checker.error = false;

  checker.environment = environment_init(NULL);
  checker.global_environment = checker.environment;

  array_init(&checker.global_locals);
  array_init(&checker.literal_arrays);

  init_globals();
}

void checker_init_memory_functions(void)
{
  {
    VarStmt* variable = ALLOC(VarStmt);
    variable->name = TOKEN_EMPTY();
    variable->type = DATA_TYPE_TOKEN_EMPTY();
    variable->function = NULL;
    variable->initializer = NULL;
    variable->scope = SCOPE_GLOBAL;
    variable->index = -1;
    variable->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
    variable->data_type.function_internal.name = "alloc";
    variable->data_type.function_internal.this = NULL;
    variable->data_type.function_internal.return_type = ALLOC(DataType);
    variable->data_type.function_internal.return_type->type = TYPE_INTEGER;

    array_init(&variable->data_type.function_internal.parameter_types);
    array_add(&variable->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_INTEGER));

    environment_set_variable(checker.environment, variable->data_type.function_internal.name,
                             variable);
  }

  {
    VarStmt* variable = ALLOC(VarStmt);
    variable->name = TOKEN_EMPTY();
    variable->type = DATA_TYPE_TOKEN_EMPTY();
    variable->function = NULL;
    variable->initializer = NULL;
    variable->scope = SCOPE_GLOBAL;
    variable->index = -1;
    variable->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
    variable->data_type.function_internal.name = "allocReset";
    variable->data_type.function_internal.this = NULL;
    variable->data_type.function_internal.return_type = ALLOC(DataType);
    variable->data_type.function_internal.return_type->type = TYPE_VOID;

    array_init(&variable->data_type.function_internal.parameter_types);

    environment_set_variable(checker.environment, variable->data_type.function_internal.name,
                             variable);
  }

  const char* writers[] = {
    "writeInt",
    "writeInt8",
    "writeInt16",
    "writeFloat",
  };
  DataType writer_param_types[] = {
    DATA_TYPE(TYPE_INTEGER),
    DATA_TYPE(TYPE_INTEGER),
    DATA_TYPE(TYPE_INTEGER),
    DATA_TYPE(TYPE_FLOAT),
  };

  for (unsigned int i = 0; i < sizeof(writers) / sizeof_ptr(writers); i++)
  {
    const char* name = writers[i];
    DataType param_type = writer_param_types[i];

    VarStmt* variable = ALLOC(VarStmt);
    variable->name = TOKEN_EMPTY();
    variable->type = DATA_TYPE_TOKEN_EMPTY();
    variable->function = NULL;
    variable->initializer = NULL;
    variable->scope = SCOPE_GLOBAL;
    variable->index = -1;
    variable->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
    variable->data_type.function_internal.name = name;
    variable->data_type.function_internal.this = NULL;
    variable->data_type.function_internal.return_type = ALLOC(DataType);
    variable->data_type.function_internal.return_type->type = TYPE_VOID;

    array_init(&variable->data_type.function_internal.parameter_types);
    array_add(&variable->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_INTEGER));
    array_add(&variable->data_type.function_internal.parameter_types, param_type);

    environment_set_variable(checker.environment, variable->data_type.function_internal.name,
                             variable);
  }

  const char* readers[] = {
    "readInt",
    "readInt8",
    "readInt16",
    "readFloat",
  };
  DataType reader_return_types[] = {
    DATA_TYPE(TYPE_INTEGER),
    DATA_TYPE(TYPE_INTEGER),
    DATA_TYPE(TYPE_INTEGER),
    DATA_TYPE(TYPE_FLOAT),
  };

  for (unsigned int i = 0; i < sizeof(readers) / sizeof_ptr(readers); i++)
  {
    const char* name = readers[i];
    DataType return_type = reader_return_types[i];

    VarStmt* variable = ALLOC(VarStmt);
    variable->name = TOKEN_EMPTY();
    variable->type = DATA_TYPE_TOKEN_EMPTY();
    variable->function = NULL;
    variable->initializer = NULL;
    variable->scope = SCOPE_GLOBAL;
    variable->index = -1;
    variable->data_type = DATA_TYPE(TYPE_FUNCTION_INTERNAL);
    variable->data_type.function_internal.name = name;
    variable->data_type.function_internal.this = NULL;
    variable->data_type.function_internal.return_type = ALLOC(DataType);
    *variable->data_type.function_internal.return_type = return_type;

    array_init(&variable->data_type.function_internal.parameter_types);
    array_add(&variable->data_type.function_internal.parameter_types, DATA_TYPE(TYPE_INTEGER));

    environment_set_variable(checker.environment, variable->data_type.function_internal.name,
                             variable);
  }
}

int checker_errors(void)
{
  return checker.errors;
}

void checker_validate(void)
{
  ArrayStmt statements;
  array_foreach(&checker.statements_list, statements)
  {
    Stmt* statement;
    array_foreach(&statements, statement)
    {
      checker.error = false;

      switch (statement->type)
      {
      case STMT_CLASS_DECL:
        init_class_declaration(&statement->class);
        break;
      case STMT_CLASS_TEMPLATE_DECL:
        init_class_template_declaration(&statement->class_template);
        break;
      case STMT_FUNCTION_TEMPLATE_DECL:
        init_function_template_declaration(&statement->func_template);
        break;
      case STMT_ANY:
        init_any_statement(&statement->any);
        break;

      default:
        break;
      }
    }
  }

  array_foreach(&checker.statements_list, statements)
  {
    Stmt* statement;
    array_foreach(&statements, statement)
    {
      checker.error = false;

      switch (statement->type)
      {
      case STMT_ALIAS:
        init_alias_statement(&statement->alias);
        break;

      default:
        break;
      }
    }
  }

  array_foreach(&checker.statements_list, statements)
  {
    Stmt* statement;
    array_foreach(&statements, statement)
    {
      checker.error = false;

      switch (statement->type)
      {
      case STMT_FUNCTION_DECL:
        init_function_declaration(&statement->func);
        break;
      case STMT_CLASS_DECL:
        init_class_declaration_body(&statement->class);
        break;
      case STMT_ANY:
        init_any_statement_body(&statement->any);
        break;
      case STMT_VARIABLE_DECL:
        init_variable_declaration(&statement->var);
        break;

      default:
        break;
      }
    }
  }

  array_foreach(&checker.statements_list, statements)
  {
    Stmt* statement;
    array_foreach(&statements, statement)
    {
      check_statement(statement, true);
    }
  }

  array_foreach(&checker.statements_list, statements)
  {
    Stmt* statement;
    array_foreach(&statements, statement)
    {
      checker.error = false;

      switch (statement->type)
      {
      case STMT_CLASS_TEMPLATE_DECL:
        check_class_template_declaration(&statement->class_template);
        break;

      default:
        break;
      }
    }
  }

  LiteralArrayExpr* array_expression;
  array_foreach(&checker.literal_arrays, array_expression)
  {
    if (array_expression->data_type.array.data_type->type == TYPE_VOID)
    {
      checker.error = false;
      error_array_type_is_unresolved(array_expression->token);
    }
  }
}
