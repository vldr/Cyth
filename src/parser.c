#include "parser.h"
#include "array.h"
#include "expression.h"
#include "lexer.h"
#include "memory.h"
#include "statement.h"

#include <math.h>
#include <stdio.h>

static struct
{
  int current;
  unsigned int classes;
  ArrayToken tokens;

  bool error;
  int errors;
  void (*error_callback)(const char* filename, int start_line, int start_column, int end_line,
                         int end_column, const char* message);
} parser;

static void statements(ArrayStmt* stmts);
static void statement(ArrayStmt* stmts);
static Expr* unary(void);
static Expr* expression(void);
static DataTypeToken data_type_array_function(bool* skip_greater_greater);

static void error(Token token, const char* message)
{
  if (!parser.error)
    if (parser.error_callback)
      parser.error_callback(token.filename ? token.filename : "", token.start_line,
                            token.start_column, token.end_line, token.end_column, message);

  parser.error = true;
  parser.errors++;
}

static Token peek(void)
{
  return array_at(&parser.tokens, parser.current);
}

static Token previous(void)
{
  if (!parser.current)
    return TOKEN_EMPTY();

  return array_at(&parser.tokens, parser.current - 1);
}

static void seek(int position)
{
  parser.current = position;
}

static bool check(TokenKind type)
{
  return peek().type == type;
}

static bool eof(void)
{
  return peek().type == TOKEN_EOF;
}

static Token advance(void)
{
  if (!eof())
    parser.current++;

  return previous();
}

static bool match(TokenKind type)
{
  if (check(type))
  {
    advance();
    return true;
  }

  return false;
}

static Token consume(TokenKind type, const char* message)
{
  if (!check(type))
  {
    error(peek(), message);
  }

  return advance();
}

static DataTypeToken data_type_primary(void)
{
  Token token = advance();

  switch (token.type)
  {
  case TOKEN_IDENTIFIER:
  case TOKEN_IDENTIFIER_VOID:
  case TOKEN_IDENTIFIER_CHAR:
  case TOKEN_IDENTIFIER_INT:
  case TOKEN_IDENTIFIER_UINT:
  case TOKEN_IDENTIFIER_LONG:
  case TOKEN_IDENTIFIER_ULONG:
  case TOKEN_IDENTIFIER_FLOAT:
  case TOKEN_IDENTIFIER_DOUBLE:
  case TOKEN_IDENTIFIER_BOOL:
  case TOKEN_IDENTIFIER_STRING: {
    DataTypeToken data_type_token = {
      .type = DATA_TYPE_TOKEN_PRIMITIVE,
      .token = token,
    };

    return data_type_token;
  }
  default:
    return DATA_TYPE_TOKEN_EMPTY();
  }
}

static DataTypeToken data_type_template(bool* skip_greater_greater)
{
  DataTypeToken data_type_token = data_type_primary();
  if (!data_type_token.type)
  {
    return DATA_TYPE_TOKEN_EMPTY();
  }

  if (match(TOKEN_LESS))
  {
    array_init(&data_type_token.types);

    do
    {
      DataTypeToken inner_data_type_token = data_type_array_function(skip_greater_greater);
      if (!inner_data_type_token.type)
      {
        return DATA_TYPE_TOKEN_EMPTY();
      }

      array_add(&data_type_token.types, inner_data_type_token);

    } while (match(TOKEN_COMMA));

    Token closing_tag = peek();

    if (closing_tag.type == TOKEN_GREATER)
    {
      advance();
    }
    else if (closing_tag.type == TOKEN_GREATER_GREATER && *skip_greater_greater)
    {
      advance();

      *skip_greater_greater = false;
    }
    else if (closing_tag.type == TOKEN_GREATER_GREATER && !*skip_greater_greater)
    {
      *skip_greater_greater = true;
    }
    else
    {
      return DATA_TYPE_TOKEN_EMPTY();
    }
  }

  return data_type_token;
}

static Expr* cast_to_array(DataTypeToken type, Expr* expr)
{
  while (expr->type == EXPR_GROUP)
  {
    expr = expr->group.expr;
  }

  if (expr->type == EXPR_ARRAY)
  {
    Expr* cast = EXPR();
    cast->type = EXPR_CAST;
    cast->cast.expr = expr;
    cast->cast.to_data_type = DATA_TYPE(TYPE_VOID);
    cast->cast.from_data_type = DATA_TYPE(TYPE_VOID);
    cast->cast.type = type;
    cast->cast.implicit = false;

    if (cast->cast.type.type != DATA_TYPE_TOKEN_ARRAY)
    {
      cast->cast.type.type = DATA_TYPE_TOKEN_ARRAY;
      cast->cast.type.array.type = ALLOC(DataTypeToken);
      *cast->cast.type.array.type = type;
      cast->cast.type.array.count = 1;
    }
    else
    {
      cast->cast.type.array.count += 1;
    }

    return cast;
  }
  else
  {
    return expr;
  }
}

static Token combine_tokens(Token start_token, Token end_token)
{
  return (Token){
    TOKEN_IDENTIFIER,
    start_token.start_line,
    start_token.start_column,
    end_token.end_line,
    end_token.end_column,
    0,
    "",
    start_token.filename,
  };
}

static DataTypeToken data_type_array_function(bool* skip_greater_greater)
{
  DataTypeToken data_type_token = data_type_template(skip_greater_greater);
  if (!data_type_token.type)
  {
    return DATA_TYPE_TOKEN_EMPTY();
  }

  for (;;)
  {
    if (match(TOKEN_LEFT_BRACKET))
    {
      int count = 0;

      do
      {
        if (!match(TOKEN_RIGHT_BRACKET))
        {
          return DATA_TYPE_TOKEN_EMPTY();
        }

        count++;
      } while (match(TOKEN_LEFT_BRACKET));

      DataTypeToken* inner_data_type_token = ALLOC(DataTypeToken);
      *inner_data_type_token = data_type_token;

      data_type_token.type = DATA_TYPE_TOKEN_ARRAY;
      data_type_token.array.count = count;
      data_type_token.array.type = inner_data_type_token;
    }
    else if (match(TOKEN_LEFT_PAREN))
    {
      DataTypeToken* inner_data_type_token = ALLOC(DataTypeToken);
      *inner_data_type_token = data_type_token;

      data_type_token.type = DATA_TYPE_TOKEN_FUNCTION;
      data_type_token.function.return_value = inner_data_type_token;
      array_init(&data_type_token.function.parameters);

      if (!check(TOKEN_RIGHT_PAREN))
      {
        do
        {
          DataTypeToken parameter_data_type_token = data_type_array_function(skip_greater_greater);
          if (!parameter_data_type_token.type)
          {
            return DATA_TYPE_TOKEN_EMPTY();
          }

          array_add(&data_type_token.function.parameters, parameter_data_type_token);

        } while (match(TOKEN_COMMA));
      }

      if (!match(TOKEN_RIGHT_PAREN))
      {
        return DATA_TYPE_TOKEN_EMPTY();
      }
    }
    else
    {
      break;
    }
  }

  return data_type_token;
}

static bool is_data_type_and_identifier(void)
{
  int current = parser.current;
  bool skip_greater_greater = false;

  DataTypeToken data_type_token = data_type_array_function(&skip_greater_greater);
  Token next = advance();

  seek(current);

  return data_type_token.type && next.type == TOKEN_IDENTIFIER;
}

static bool is_data_type_and_right_paren(void)
{
  int current = parser.current;
  bool skip_greater_greater = false;

  DataTypeToken data_type_token = data_type_array_function(&skip_greater_greater);
  Token next = advance();

  seek(current);

  return data_type_token.type && next.type == TOKEN_RIGHT_PAREN;
}

static DataTypeToken consume_data_type(const char* message)
{
  int current = parser.current;
  bool skip_greater_greater = false;

  DataTypeToken data_type_token = data_type_array_function(&skip_greater_greater);
  if (!data_type_token.type)
  {
    seek(current);
    error(peek(), message);
  }

  return data_type_token;
}

static ArrayDataTypeToken* consume_template_types(void)
{
  ArrayDataTypeToken* template_types = NULL;

  if (check(TOKEN_LESS))
  {
    ArrayDataTypeToken types;
    array_init(&types);

    bool error = false;
    bool right_shift = false;

    int current = parser.current;
    advance();

    do
    {
      DataTypeToken data_type_token = data_type_array_function(&right_shift);

      if (data_type_token.type)
      {
        array_add(&types, data_type_token);
      }
      else
      {
        error = true;
        break;
      }

    } while (match(TOKEN_COMMA));

    if (!match(TOKEN_GREATER) && !(right_shift && match(TOKEN_GREATER_GREATER)))
    {
      error = true;
    }

    if (error)
    {
      seek(current);
    }
    else
    {
      template_types = ALLOC(ArrayDataTypeToken);
      *template_types = types;
    }
  }

  return template_types;
}

static void synchronize(void)
{
  while (!eof())
  {
    if (match(TOKEN_INDENT))
    {
      while (!eof() && peek().type != TOKEN_DEDENT)
        advance();

      match(TOKEN_DEDENT);
    }

    if (previous().type == TOKEN_NEWLINE)
      return;

    switch (peek().type)
    {
    case TOKEN_CLASS:
    case TOKEN_FOR:
    case TOKEN_WHILE:
    case TOKEN_MATCH:
    case TOKEN_IF:
    case TOKEN_BREAK:
    case TOKEN_CONTINUE:
    case TOKEN_RETURN:
      return;
    default:
      advance();
    }
  }
}

static Expr* primary(void)
{
  Expr* expr = EXPR();
  Token token = peek();

  switch (token.type)
  {
  case TOKEN_TRUE:
    advance();

    expr->type = EXPR_LITERAL;
    expr->literal.data_type = DATA_TYPE(TYPE_BOOL);
    expr->literal.boolean = true;

    break;
  case TOKEN_FALSE:
    advance();

    expr->type = EXPR_LITERAL;
    expr->literal.data_type = DATA_TYPE(TYPE_BOOL);
    expr->literal.boolean = false;

    break;
  case TOKEN_NULL:
    advance();

    expr->type = EXPR_LITERAL;
    expr->literal.data_type = DATA_TYPE(TYPE_NULL);
    expr->literal.data_type.null_function = ALLOC(bool);
    *expr->literal.data_type.null_function = false;

    break;
  case TOKEN_INTEGER:
  case TOKEN_HEX_INTEGER:
    advance();

    expr->type = EXPR_LITERAL;
    expr->literal.data_type = DATA_TYPE(TYPE_INTEGER);
    expr->literal.integer = strtoull(token.lexeme, NULL, token.type == TOKEN_INTEGER ? 10 : 16);

    break;
  case TOKEN_FLOAT:
    advance();

    expr->type = EXPR_LITERAL;
    expr->literal.data_type = DATA_TYPE(TYPE_FLOAT);
    expr->literal.floating = strtod(token.lexeme, NULL);

    break;
  case TOKEN_CHAR:
    advance();

    expr->type = EXPR_LITERAL;
    expr->literal.data_type = DATA_TYPE(TYPE_CHAR);
    expr->literal.integer = token.lexeme[0];

    if (token.length > 1)
      error(token, "Character constant cannot have multiple characters.");
    else if (token.length == 0)
      error(token, "Character constant cannot be empty.");

    break;
  case TOKEN_STRING:
    advance();

    expr->type = EXPR_LITERAL;
    expr->literal.data_type = DATA_TYPE(TYPE_STRING);
    expr->literal.string.data = token.lexeme;
    expr->literal.string.length = token.length;

    break;
  case TOKEN_LEFT_PAREN:
    advance();

    if (is_data_type_and_right_paren())
    {
      DataTypeToken type = consume_data_type("Expected a type.");
      consume(TOKEN_RIGHT_PAREN, "Expected a ')' after type.");

      expr->type = EXPR_CAST;
      expr->cast.expr = unary();
      expr->cast.type = type;
      expr->cast.to_data_type = DATA_TYPE(TYPE_VOID);
      expr->cast.from_data_type = DATA_TYPE(TYPE_VOID);
      expr->cast.implicit = false;
    }
    else
    {
      expr->type = EXPR_GROUP;
      expr->group.expr = expression();

      consume(TOKEN_RIGHT_PAREN, "Expected ')' after expression.");
    }

    break;
  case TOKEN_LEFT_BRACKET: {
    Token start_token = advance();

    ArrayToken tokens;
    ArrayExpr values;
    array_init(&tokens);
    array_init(&values);

    if (!check(TOKEN_RIGHT_BRACKET))
    {
      do
      {
        if (check(TOKEN_RIGHT_BRACKET))
          break;

        Token start_token = peek();
        Expr* value = expression();
        Token end_token = previous();
        Token token = combine_tokens(start_token, end_token);

        array_add(&values, value);
        array_add(&tokens, token);
      } while (match(TOKEN_COMMA));
    }

    Token end_token = consume(TOKEN_RIGHT_BRACKET, "Expected ']' at the end of list.");

    expr->type = EXPR_ARRAY;
    expr->array.values = values;
    expr->array.tokens = tokens;
    expr->array.token = combine_tokens(start_token, end_token);

    break;
  }
  case TOKEN_IDENTIFIER:
    advance();

    expr->type = EXPR_VAR;
    expr->var.name = token;
    expr->var.variable = NULL;
    expr->var.template_types = consume_template_types();

    break;
  case TOKEN_INFINITY:
    advance();

    expr->type = EXPR_LITERAL;
    expr->literal.data_type = DATA_TYPE(TYPE_FLOAT);
    expr->literal.floating = INFINITY;

    break;
  case TOKEN_NAN:
    advance();

    expr->type = EXPR_LITERAL;
    expr->literal.data_type = DATA_TYPE(TYPE_FLOAT);
    expr->literal.floating = NAN;

    break;
  default:
    error(token, "Expected an expression.");
    break;
  }

  return expr;
}

static Expr* call(void)
{
  Token start_token = peek();
  Expr* expr = primary();

  for (;;)
  {
    Token end_token = previous();

    if (match(TOKEN_LEFT_PAREN))
    {
      ArrayToken argument_tokens;
      array_init(&argument_tokens);

      ArrayExpr arguments;
      array_init(&arguments);

      if (!check(TOKEN_RIGHT_PAREN))
      {
        do
        {
          Token start_token = peek();

          array_add(&arguments, expression());

          Token end_token = previous();
          Token argument_token = combine_tokens(start_token, end_token);

          array_add(&argument_tokens, argument_token);

        } while (match(TOKEN_COMMA));
      }

      consume(TOKEN_RIGHT_PAREN, "Expected ')' after arguments.");

      Expr* call = EXPR();
      call->type = EXPR_CALL;
      call->call.arguments = arguments;
      call->call.argument_tokens = argument_tokens;
      call->call.callee = expr;
      call->call.callee_token = combine_tokens(start_token, end_token);

      expr = call;
    }
    else if (match(TOKEN_DOT))
    {
      Expr* access = EXPR();
      access->type = EXPR_ACCESS;
      access->access.name = consume(TOKEN_IDENTIFIER, "Expected an identifier.");
      access->access.variable = NULL;
      access->access.template_types = consume_template_types();
      access->access.expr = expr;
      access->access.expr_token = combine_tokens(start_token, end_token);

      start_token = access->access.name;
      expr = access;
    }
    else if (match(TOKEN_LEFT_BRACKET))
    {
      Token start_index_token = peek();
      Expr* index_expr = expression();
      Token end_index_token = previous();

      consume(TOKEN_RIGHT_BRACKET, "Expected ']' after index.");

      Expr* index = EXPR();
      index->type = EXPR_INDEX;
      index->index.index = index_expr;
      index->index.index_token = combine_tokens(start_index_token, end_index_token);

      index->index.expr = expr;
      index->index.expr_token = combine_tokens(start_token, end_token);

      expr = index;
    }
    else if (match(TOKEN_IS))
    {
      Expr* is = EXPR();
      is->type = EXPR_IS;
      is->is.is_data_type_token = consume_data_type("Expected a type after 'is' keyword.");
      is->is.expr = expr;
      is->is.expr_token = combine_tokens(start_token, end_token);

      expr = is;
    }
    else
    {
      break;
    }
  }

  return expr;
}

static Expr* unary(void)
{
  int current = parser.current;

  if (match(TOKEN_BANG) || match(TOKEN_NOT) || match(TOKEN_TILDE) || match(TOKEN_MINUS))
  {
    Token op = previous();
    Expr* expr = unary();

    Expr* unary;
    UNARY_EXPR(unary, op, expr);

    return unary;
  }
  else if (match(TOKEN_PLUS_PLUS) || match(TOKEN_MINUS_MINUS))
  {
    Token op = previous();
    op.type = op.type == TOKEN_PLUS_PLUS ? TOKEN_PLUS : TOKEN_MINUS;

    Expr* left = unary();
    Expr* right = EXPR();
    right->type = EXPR_LITERAL;
    right->literal.data_type = DATA_TYPE(TYPE_INTEGER);
    right->literal.integer = 1;

    Expr* binary;
    BINARY_EXPR(binary, op, left, right);

    seek(current);
    advance();

    Expr* target = unary();
    Expr* expr = EXPR();
    expr->type = EXPR_ASSIGN;
    expr->assign.op = op;
    expr->assign.target = target;
    expr->assign.value = binary;
    expr->assign.variable = NULL;

    return expr;
  }

  Expr* expr = call();

  if (match(TOKEN_PLUS_PLUS) || match(TOKEN_MINUS_MINUS))
  {
    Token binary_op = previous();
    binary_op.type = binary_op.type == TOKEN_PLUS_PLUS ? TOKEN_PLUS : TOKEN_MINUS;

    Expr* right = EXPR();
    right->type = EXPR_LITERAL;
    right->literal.data_type = DATA_TYPE(TYPE_INTEGER);
    right->literal.integer = 1;

    Expr* value;
    BINARY_EXPR(value, binary_op, expr, right);

    seek(current);
    Expr* target = call();
    advance();

    Expr* prefix_expr = EXPR();
    prefix_expr->type = EXPR_ASSIGN;
    prefix_expr->assign.op = binary_op;
    prefix_expr->assign.target = target;
    prefix_expr->assign.value = value;
    prefix_expr->assign.variable = NULL;

    seek(current);
    Expr* postfix_expr = call();
    advance();

    Token unary_op = previous();
    Expr* unary;
    UNARY_POSTFIX_EXPR(unary, unary_op, prefix_expr, postfix_expr);

    return unary;
  }

  return expr;
}

static Expr* factor(void)
{
  Expr* expr = unary();

  while (match(TOKEN_SLASH) || match(TOKEN_STAR) || match(TOKEN_PERCENT))
  {
    Token op = previous();
    Expr* right = unary();

    BINARY_EXPR(expr, op, expr, right);
  }

  return expr;
}

static Expr* term(void)
{
  Expr* expr = factor();

  while (match(TOKEN_MINUS) || match(TOKEN_PLUS))
  {
    Token op = previous();
    Expr* right = factor();

    BINARY_EXPR(expr, op, expr, right);
  }

  return expr;
}

static Expr* bitwise_shift(void)
{
  Expr* expr = term();

  while (match(TOKEN_LESS_LESS) || match(TOKEN_GREATER_GREATER))
  {
    Token op = previous();
    Expr* right = term();

    BINARY_EXPR(expr, op, expr, right);
  }

  return expr;
}

static Expr* comparison(void)
{
  Expr* expr = bitwise_shift();

  while (match(TOKEN_GREATER) || match(TOKEN_GREATER_EQUAL) || match(TOKEN_LESS) ||
         match(TOKEN_LESS_EQUAL))
  {
    Token op = previous();
    Expr* right = bitwise_shift();

    BINARY_EXPR(expr, op, expr, right);
  }

  return expr;
}

static Expr* equality(void)
{
  Expr* expr = comparison();

  while (match(TOKEN_BANG_EQUAL) || match(TOKEN_EQUAL_EQUAL))
  {
    Token op = previous();
    Expr* right = comparison();

    BINARY_EXPR(expr, op, expr, right);
  }

  return expr;
}

static Expr* bitwise_and(void)
{
  Expr* expr = equality();

  while (match(TOKEN_AMPERSAND))
  {
    Token op = previous();
    Expr* right = equality();

    BINARY_EXPR(expr, op, expr, right);
  }

  return expr;
}

static Expr* bitwise_xor(void)
{
  Expr* expr = bitwise_and();

  while (match(TOKEN_CARET))
  {
    Token op = previous();
    Expr* right = bitwise_and();

    BINARY_EXPR(expr, op, expr, right);
  }

  return expr;
}

static Expr* bitwise_or(void)
{
  Expr* expr = bitwise_xor();

  while (match(TOKEN_PIPE))
  {
    Token op = previous();
    Expr* right = bitwise_xor();

    BINARY_EXPR(expr, op, expr, right);
  }

  return expr;
}

static Expr* logic_and(void)
{
  Expr* expr = bitwise_or();

  while (match(TOKEN_AND))
  {
    Token op = previous();
    Expr* right = bitwise_or();

    BINARY_EXPR(expr, op, expr, right);
  }

  return expr;
}

static Expr* logic_or(void)
{
  Expr* expr = logic_and();

  while (match(TOKEN_OR))
  {
    Token op = previous();
    Expr* right = logic_and();

    BINARY_EXPR(expr, op, expr, right);
  }

  return expr;
}

static Expr* assignment(void)
{
  int current = parser.current;
  Token start_token = peek();
  Expr* expr = logic_or();

  switch (peek().type)
  {
  case TOKEN_EQUAL:
  case TOKEN_PLUS_EQUAL:
  case TOKEN_MINUS_EQUAL:
  case TOKEN_STAR_EQUAL:
  case TOKEN_SLASH_EQUAL:
  case TOKEN_PERCENT_EQUAL:
  case TOKEN_AMPERSAND_EQUAL:
  case TOKEN_PIPE_EQUAL:
  case TOKEN_CARET_EQUAL:
  case TOKEN_LESS_LESS_EQUAL:
  case TOKEN_GREATER_GREATER_EQUAL: {
    advance();
    seek(current);

    Expr* expr_copy = logic_or();

    advance();

    Token op = previous();
    Expr* value = assignment();

    switch (op.type)
    {
    case TOKEN_PLUS_EQUAL:
      op.type = TOKEN_PLUS;
      break;
    case TOKEN_MINUS_EQUAL:
      op.type = TOKEN_MINUS;
      break;
    case TOKEN_STAR_EQUAL:
      op.type = TOKEN_STAR;
      break;
    case TOKEN_SLASH_EQUAL:
      op.type = TOKEN_SLASH;
      break;
    case TOKEN_PERCENT_EQUAL:
      op.type = TOKEN_PERCENT;
      break;

    case TOKEN_AMPERSAND_EQUAL:
      op.type = TOKEN_AMPERSAND;
      break;
    case TOKEN_PIPE_EQUAL:
      op.type = TOKEN_PIPE;
      break;
    case TOKEN_CARET_EQUAL:
      op.type = TOKEN_CARET;
      break;
    case TOKEN_LESS_LESS_EQUAL:
      op.type = TOKEN_LESS_LESS;
      break;
    case TOKEN_GREATER_GREATER_EQUAL:
      op.type = TOKEN_GREATER_GREATER;
      break;

    default:
      break;
    }

    if (op.type != TOKEN_EQUAL)
      BINARY_EXPR(value, op, expr, value);

    Expr* var = EXPR();
    var->type = EXPR_ASSIGN;
    var->assign.op = op;
    var->assign.target = expr_copy;
    var->assign.value = value;
    var->assign.variable = NULL;

    return var;
  }
  case TOKEN_QUESTION: {
    Token condition_token = combine_tokens(start_token, previous());
    start_token = advance();

    Expr* left = assignment();

    consume(TOKEN_COLON, "Expected a colon after expression.");

    Expr* right = assignment();
    Token body_token = combine_tokens(start_token, previous());

    Expr* var = EXPR();
    var->type = EXPR_IF;

    var->cond.body_token = body_token;
    var->cond.condition_token = condition_token;
    var->cond.condition = expr;
    var->cond.left = left;
    var->cond.right = right;

    return var;
  }
  default:
    break;
  }

  return expr;
}

static Expr* expression(void)
{
  return assignment();
}

static Stmt* function_declaration_statement(DataTypeToken type, Token name)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_FUNCTION_DECL;
  stmt->func.type = type;
  stmt->func.name = name;
  stmt->func.name_raw = name;
  stmt->func.module_name = NULL;
  stmt->func.import_name = NULL;
  stmt->func.address = 0;
  stmt->func.imported = false;
  stmt->func.item = NULL;
  stmt->func.proto = NULL;
  stmt->func.item_prototype = NULL;
  stmt->func.proto_prototype = NULL;

  array_init(&stmt->func.parameters);
  array_init(&stmt->func.body);
  array_init(&stmt->func.variables);

  consume(TOKEN_LEFT_PAREN, "Expected '(' after function name.");

  if (!check(TOKEN_RIGHT_PAREN))
  {
    do
    {
      DataTypeToken type = consume_data_type("Expected a type after '('");
      Token name = consume(TOKEN_IDENTIFIER, "Expected a parameter name after type.");

      Stmt* parameter = STMT();
      parameter->type = STMT_VARIABLE_DECL;
      parameter->var.type = type;
      parameter->var.name = name;
      parameter->var.index = -1;
      parameter->var.initializer = NULL;
      parameter->var.function = NULL;
      parameter->var.scope = SCOPE_NONE;

      array_add(&stmt->func.parameters, &parameter->var);
    } while (match(TOKEN_COMMA));
  }

  consume(TOKEN_RIGHT_PAREN, "Expected ')' after parameters.");
  consume(TOKEN_NEWLINE, "Expected a newline after ')'.");

  if (check(TOKEN_INDENT))
    statements(&stmt->func.body);

  return stmt;
}

static Stmt* function_template_declaration_statement(DataTypeToken type, Token name)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_FUNCTION_TEMPLATE_DECL;
  stmt->func_template.type = type;
  stmt->func_template.name = name;
  stmt->func_template.class = NULL;
  stmt->func_template.function = NULL;
  stmt->func_template.loop = NULL;
  stmt->func_template.match = NULL;
  stmt->func_template.cond = NULL;
  stmt->func_template.environment = NULL;
  stmt->func_template.tokens = parser.tokens;

  array_init(&stmt->func_template.types);
  array_init(&stmt->func_template.parameters);
  array_init(&stmt->func_template.functions);

  Token start_token = consume(TOKEN_LESS, "Expected a '<'.");

  if (!check(TOKEN_GREATER))
  {
    do
    {
      array_add(&stmt->func_template.types, consume(TOKEN_IDENTIFIER, "Expected an identifier."));
    } while (match(TOKEN_COMMA));
  }

  Token end_token = consume(TOKEN_GREATER, "Expected a '>'.");

  if (!array_size(&stmt->func_template.types))
  {
    Token types_token = combine_tokens(start_token, end_token);

    error(types_token, "The types list cannot be empty.");
  }

  stmt->func_template.count = 0;
  stmt->func_template.offset = parser.current;

  consume(TOKEN_LEFT_PAREN, "Expected '(' after function name.");

  if (!check(TOKEN_RIGHT_PAREN))
  {
    do
    {
      DataTypeToken type = consume_data_type("Expected a type after '('");
      consume(TOKEN_IDENTIFIER, "Expected a parameter name after type.");

      array_add(&stmt->func_template.parameters, type);
    } while (match(TOKEN_COMMA));
  }

  consume(TOKEN_RIGHT_PAREN, "Expected ')' after parameters.");
  consume(TOKEN_NEWLINE, "Expected a newline after ')'.");

  if (check(TOKEN_INDENT))
  {
    ArrayStmt stmts;
    array_init(&stmts);
    statements(&stmts);
  }

  return stmt;
}

static Stmt* variable_declaration_statement(DataTypeToken type, Token name, bool newline)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_VARIABLE_DECL;
  stmt->var.type = type;
  stmt->var.name = name;
  stmt->var.equals = peek();
  stmt->var.function = NULL;
  stmt->var.scope = SCOPE_NONE;

  if (stmt->var.equals.type == TOKEN_EQUAL)
  {
    advance();

    stmt->var.initializer = expression();
  }
  else
  {
    stmt->var.initializer = NULL;
  }

  if (newline)
    consume(TOKEN_NEWLINE, "Expected a newline after variable declaration.");

  return stmt;
}

static Stmt* class_template_declaration_statement(Token keyword, Token name)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_CLASS_TEMPLATE_DECL;
  stmt->class_template.keyword = keyword;
  stmt->class_template.name = name;
  stmt->class_template.tokens = parser.tokens;

  array_init(&stmt->class_template.types);
  array_init(&stmt->class_template.classes);
  array_init(&stmt->class_template.links);

  Token start_token = advance();

  if (!check(TOKEN_GREATER))
  {
    do
    {
      array_add(&stmt->class_template.types, consume(TOKEN_IDENTIFIER, "Expected an identifier."));
    } while (match(TOKEN_COMMA));
  }

  consume(TOKEN_GREATER, "Expected a '>'.");

  stmt->class_template.count = 0;
  stmt->class_template.offset = parser.current;

  Token end_token = previous();
  Token types_token = combine_tokens(start_token, end_token);

  if (!array_size(&stmt->class_template.types))
  {
    error(types_token, "The types list cannot be empty.");
  }

  consume(TOKEN_NEWLINE, "Expected a newline.");

  if (check(TOKEN_INDENT))
  {
    ArrayStmt body_statements;
    array_init(&body_statements);
    statements(&body_statements);

    Stmt* body_statement;
    array_foreach(&body_statements, body_statement)
    {
      if (body_statement->type != STMT_FUNCTION_DECL &&
          body_statement->type != STMT_FUNCTION_TEMPLATE_DECL &&
          body_statement->type != STMT_VARIABLE_DECL)
      {
        error(keyword, "Only functions and variables can appear inside 'class' declarations.");
      }
    }
  }

  return stmt;
}

static Stmt* class_declaration_statement(Token keyword, Token name)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_CLASS_DECL;
  stmt->class.keyword = keyword;
  stmt->class.name = name;
  stmt->class.name_raw = name;
  stmt->class.ref = 0;
  stmt->class.size = 0;
  stmt->class.alignment = 1;
  stmt->class.default_constructor = ALLOC(FuncStmt);
  stmt->class.default_constructor->name = name;
  stmt->class.default_constructor->name_raw = name;

  array_init(&stmt->class.variables);
  array_init(&stmt->class.functions);
  array_init(&stmt->class.function_templates);

  consume(TOKEN_NEWLINE, "Expected a newline.");

  if (check(TOKEN_INDENT))
  {
    ArrayStmt body_statements;
    array_init(&body_statements);
    statements(&body_statements);

    Stmt* body_statement;
    array_foreach(&body_statements, body_statement)
    {
      if (body_statement->type == STMT_FUNCTION_DECL)
      {
        array_add(&stmt->class.functions, &body_statement->func);
      }
      else if (body_statement->type == STMT_FUNCTION_TEMPLATE_DECL)
      {
        array_add(&stmt->class.function_templates, &body_statement->func_template);
      }
      else if (body_statement->type == STMT_VARIABLE_DECL)
      {
        array_add(&stmt->class.variables, &body_statement->var);
      }
      else
      {
        error(keyword, "Only functions and variables can appear inside 'class' declarations.");
      }
    }
  }

  return stmt;
}

static Stmt* expression_statement(bool newline)
{
  Expr* expr = expression();

  if (newline)
    consume(TOKEN_NEWLINE, "Expected a newline after an expression.");

  Stmt* stmt = STMT();
  stmt->type = STMT_EXPR;
  stmt->expr.expr = expr;

  return stmt;
}

static Stmt* return_statement(void)
{
  Token keyword = advance();
  Expr* expr = NULL;

  if (!match(TOKEN_NEWLINE))
  {
    expr = expression();
    consume(TOKEN_NEWLINE, "Expected a newline after 'return' statement.");
  }

  Stmt* stmt = STMT();
  stmt->type = STMT_RETURN;
  stmt->ret.expr = expr;
  stmt->ret.keyword = keyword;

  return stmt;
}

static Stmt* continue_statement(void)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_CONTINUE;
  stmt->cont.keyword = advance();

  consume(TOKEN_NEWLINE, "Expected a newline after continue statement.");

  return stmt;
}

static Stmt* break_statement(void)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_BREAK;
  stmt->cont.keyword = advance();

  consume(TOKEN_NEWLINE, "Expected a newline after break statement.");

  return stmt;
}

static Stmt* if_statement(void)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_IF;
  stmt->cond.keyword = advance();
  stmt->cond.condition = expression();

  array_init(&stmt->cond.then_branch);
  array_init(&stmt->cond.else_branch);

  consume(TOKEN_NEWLINE, "Expected a newline after condition.");

  if (check(TOKEN_INDENT))
    statements(&stmt->cond.then_branch);

  if (match(TOKEN_ELSE))
  {
    if (check(TOKEN_IF))
    {
      array_add(&stmt->cond.else_branch, if_statement());
    }
    else
    {
      consume(TOKEN_NEWLINE, "Expected a newline after else.");

      if (check(TOKEN_INDENT))
        statements(&stmt->cond.else_branch);
    }
  }

  return stmt;
}

static Stmt* while_statement(void)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_WHILE;
  stmt->loop.keyword = advance();
  stmt->loop.condition = expression();

  array_init(&stmt->loop.initializer);
  array_init(&stmt->loop.incrementer);
  array_init(&stmt->loop.body);

  consume(TOKEN_NEWLINE, "Expected a newline after condition.");

  if (check(TOKEN_INDENT))
    statements(&stmt->loop.body);

  return stmt;
}

static Stmt* for_in_statement(bool parenthesis, DataTypeToken type, Token name, Stmt* stmt)
{
  Token start_token = peek();
  Expr* list = cast_to_array(type, expression());
  Token end_token = previous();
  Token list_token = combine_tokens(start_token, end_token);

  Stmt* list_stmt = STMT();
  list_stmt->type = STMT_VARIABLE_DECL;
  list_stmt->var.type = DATA_TYPE_TOKEN_EMPTY();
  list_stmt->var.type.token = TOKEN_EMPTY();
  list_stmt->var.name = name;
  list_stmt->var.name.lexeme = "";
  list_stmt->var.name.length = sizeof("");
  list_stmt->var.equals = TOKEN_EMPTY();
  list_stmt->var.initializer = list;
  list_stmt->var.function = NULL;
  list_stmt->var.scope = SCOPE_NONE;

  array_add(&stmt->loop.initializer, list_stmt);

  Stmt* iterator_stmt;
  {
    Expr* list = EXPR();
    list->type = EXPR_VAR;
    list->var.name = list_stmt->var.name;
    list->var.variable = NULL;
    list->var.template_types = NULL;

    Expr* begin_function = EXPR();
    begin_function->type = EXPR_ACCESS;
    begin_function->access.name = list_token;
    begin_function->access.name.lexeme = "__begin__";
    begin_function->access.name.length = sizeof("__begin__") - 1;
    begin_function->access.variable = NULL;
    begin_function->access.template_types = NULL;
    begin_function->access.expr = list;
    begin_function->access.expr_token = list_token;

    ArrayExpr arguments;
    array_init(&arguments);

    ArrayToken argument_tokens;
    array_init(&argument_tokens);

    Expr* call = EXPR();
    call->type = EXPR_CALL;
    call->call.arguments = arguments;
    call->call.argument_tokens = argument_tokens;
    call->call.callee = begin_function;
    call->call.callee_token = list_token;

    iterator_stmt = STMT();
    iterator_stmt->type = STMT_VARIABLE_DECL;
    iterator_stmt->var.type = DATA_TYPE_TOKEN_EMPTY();
    iterator_stmt->var.type.token = TOKEN_EMPTY();
    iterator_stmt->var.name = name;
    iterator_stmt->var.name.lexeme = "it";
    iterator_stmt->var.name.length = sizeof("it");
    iterator_stmt->var.equals = TOKEN_EMPTY();
    iterator_stmt->var.initializer = call;
    iterator_stmt->var.function = NULL;
    iterator_stmt->var.scope = SCOPE_NONE;

    array_add(&stmt->loop.initializer, iterator_stmt);
  }

  {
    Expr* iterator = EXPR();
    iterator->type = EXPR_VAR;
    iterator->var.name = iterator_stmt->var.name;
    iterator->var.variable = NULL;
    iterator->var.template_types = NULL;

    Expr* list = EXPR();
    list->type = EXPR_VAR;
    list->var.name = list_stmt->var.name;
    list->var.variable = NULL;
    list->var.template_types = NULL;

    Expr* has_next_function = EXPR();
    has_next_function->type = EXPR_ACCESS;
    has_next_function->access.name = list_token;
    has_next_function->access.name.lexeme = "__hasNext__";
    has_next_function->access.name.length = sizeof("__hasNext__") - 1;
    has_next_function->access.variable = NULL;
    has_next_function->access.template_types = NULL;
    has_next_function->access.expr = list;
    has_next_function->access.expr_token = list_token;

    ArrayExpr arguments;
    array_init(&arguments);
    array_add(&arguments, iterator);

    ArrayToken argument_tokens;
    array_init(&argument_tokens);
    array_add(&argument_tokens, list_token);

    Expr* call = EXPR();
    call->type = EXPR_CALL;
    call->call.arguments = arguments;
    call->call.argument_tokens = argument_tokens;
    call->call.callee = has_next_function;
    call->call.callee_token = list_token;

    stmt->loop.condition = call;
  }

  {
    Expr* iterator = EXPR();
    iterator->type = EXPR_VAR;
    iterator->var.name = iterator_stmt->var.name;
    iterator->var.variable = NULL;
    iterator->var.template_types = NULL;

    Expr* list = EXPR();
    list->type = EXPR_VAR;
    list->var.name = list_stmt->var.name;
    list->var.variable = NULL;
    list->var.template_types = NULL;

    Expr* next_function = EXPR();
    next_function->type = EXPR_ACCESS;
    next_function->access.name = list_token;
    next_function->access.name.lexeme = "__next__";
    next_function->access.name.length = sizeof("__next__") - 1;
    next_function->access.variable = NULL;
    next_function->access.template_types = NULL;
    next_function->access.expr = list;
    next_function->access.expr_token = list_token;

    ArrayExpr arguments;
    array_init(&arguments);
    array_add(&arguments, iterator);

    ArrayToken argument_tokens;
    array_init(&argument_tokens);
    array_add(&argument_tokens, list_token);

    Expr* call = EXPR();
    call->type = EXPR_CALL;
    call->call.arguments = arguments;
    call->call.argument_tokens = argument_tokens;
    call->call.callee = next_function;
    call->call.callee_token = list_token;

    Expr* target = EXPR();
    target->type = EXPR_VAR;
    target->var.name = iterator_stmt->var.name;
    target->var.variable = NULL;
    target->var.template_types = NULL;

    Expr* assignment = EXPR();
    assignment->type = EXPR_ASSIGN;
    assignment->assign.op = TOKEN_EMPTY();
    assignment->assign.target = target;
    assignment->assign.value = call;
    assignment->assign.variable = NULL;

    Stmt* incrementer = STMT();
    incrementer->type = STMT_EXPR;
    incrementer->expr.expr = assignment;

    array_add(&stmt->loop.incrementer, incrementer);
  }

  if (parenthesis)
    consume(TOKEN_RIGHT_PAREN, "Expected a ')' at the end of the for-loop.");

  consume(TOKEN_NEWLINE, "Expected a newline at the end of the for-loop.");

  array_init(&stmt->loop.body);
  if (check(TOKEN_INDENT))
    statements(&stmt->loop.body);

  {
    Expr* iterator = EXPR();
    iterator->type = EXPR_VAR;
    iterator->var.name = iterator_stmt->var.name;
    iterator->var.variable = NULL;
    iterator->var.template_types = NULL;

    Expr* list = EXPR();
    list->type = EXPR_VAR;
    list->var.name = list_stmt->var.name;
    list->var.variable = NULL;
    list->var.template_types = NULL;

    Expr* index = EXPR();
    index->type = EXPR_INDEX;
    index->index.index = iterator;
    index->index.index_token = list_token;
    index->index.expr = list;
    index->index.expr_token = list_token;

    Stmt* element_stmt = STMT();
    element_stmt->type = STMT_VARIABLE_DECL;
    element_stmt->var.type = type;
    element_stmt->var.name = name;
    element_stmt->var.equals = name;
    element_stmt->var.initializer = index;
    element_stmt->var.function = NULL;
    element_stmt->var.scope = SCOPE_NONE;

    array_prepend(&stmt->loop.body, element_stmt);
  }

  return stmt;
}

static Stmt* for_statement(void)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_WHILE;
  stmt->loop.keyword = advance();

  bool parenthesis = match(TOKEN_LEFT_PAREN);

  array_init(&stmt->loop.initializer);
  array_init(&stmt->loop.incrementer);

  if (!check(TOKEN_SEMICOLON))
  {
  add_initializer:

    if (is_data_type_and_identifier())
    {
      DataTypeToken type = consume_data_type("Expected a type.");
      Token name = consume(TOKEN_IDENTIFIER, "Expected identifier after type.");

      if (match(TOKEN_IN))
      {
        return for_in_statement(parenthesis, type, name, stmt);
      }
      else
      {
        array_add(&stmt->loop.initializer, variable_declaration_statement(type, name, false));
      }
    }
    else
    {
      array_add(&stmt->loop.initializer, expression_statement(false));
    }

    if (match(TOKEN_COMMA))
    {
      goto add_initializer;
    }
  }

  consume(TOKEN_SEMICOLON, "Expected a semicolon after initializer.");

  if (!check(TOKEN_SEMICOLON))
  {
    stmt->loop.condition = expression();
  }
  else
  {
    Expr* expr = EXPR();
    expr->type = EXPR_LITERAL;
    expr->literal.data_type = DATA_TYPE(TYPE_BOOL);
    expr->literal.boolean = true;

    stmt->loop.condition = expr;
  }

  consume(TOKEN_SEMICOLON, "Expected a semicolon after condition.");

  if (!check(TOKEN_NEWLINE) && !(parenthesis && check(TOKEN_RIGHT_PAREN)))
  {
  add_incrementer:

    array_add(&stmt->loop.incrementer, expression_statement(false));

    if (match(TOKEN_COMMA))
    {
      goto add_incrementer;
    }
  }

  if (parenthesis)
    consume(TOKEN_RIGHT_PAREN, "Expected a ')' at the end of the for-loop.");

  consume(TOKEN_NEWLINE, "Expected a newline at the end of the for-loop.");

  array_init(&stmt->loop.body);

  if (check(TOKEN_INDENT))
    statements(&stmt->loop.body);

  return stmt;
}

static Stmt* match_statement(void)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_MATCH;
  stmt->match.keyword = advance();
  stmt->match.expression = expression();
  stmt->match.default_case = false;

  array_init(&stmt->match.match_bodies);
  array_init(&stmt->match.match_types);
  array_init(&stmt->match.default_body);

  consume(TOKEN_NEWLINE, "Expected a newline after 'match' keyword.");

  bool invalid = false;
  Token invalid_start_token;

  if (match(TOKEN_INDENT))
  {
    while (!eof() && !check(TOKEN_DEDENT))
    {
      Token previous_token = previous();

      if (match(TOKEN_CASE))
      {
        if (invalid)
        {
          error(combine_tokens(invalid_start_token, previous_token),
                "Expected 'case' or 'default' inside match.");

          invalid = false;
          parser.error = false;
        }

        DataTypeToken type = consume_data_type("Expected a type after 'case'.");

        Stmt* parameter = STMT();
        parameter->type = STMT_VARIABLE_DECL;
        parameter->var.type = type;
        parameter->var.index = -1;
        parameter->var.initializer = NULL;
        parameter->var.function = NULL;
        parameter->var.scope = SCOPE_NONE;

        if (stmt->match.expression->type == EXPR_VAR && check(TOKEN_NEWLINE))
          parameter->var.name = stmt->match.expression->var.name;
        else
          parameter->var.name = consume(TOKEN_IDENTIFIER, "Expected a name after type.");

        consume(TOKEN_NEWLINE, "Expected a newline after type.");

        ArrayStmt body;
        array_init(&body);

        if (check(TOKEN_INDENT))
          statements(&body);

        array_add(&stmt->match.match_bodies, body);
        array_add(&stmt->match.match_types, &parameter->var);
      }
      else if (match(TOKEN_DEFAULT))
      {
        if (invalid)
        {
          error(combine_tokens(invalid_start_token, previous_token),
                "Expected 'case' or 'default' inside match.");

          invalid = false;
          parser.error = false;
        }

        if (stmt->match.default_case)
        {
          error(previous(), "Cannot have multiple 'default' cases.");
          parser.error = false;
        }

        consume(TOKEN_NEWLINE, "Expected a newline after 'default'.");

        if (check(TOKEN_INDENT))
          statements(&stmt->match.default_body);

        stmt->match.default_case = true;
      }
      else
      {
        if (!invalid)
        {
          invalid_start_token = peek();
          invalid = true;
        }

        advance();
      }
    }

    if (invalid)
    {
      error(combine_tokens(invalid_start_token, previous()),
            "Expected 'case' or 'default' inside match.");
      parser.error = false;
    }

    consume(TOKEN_DEDENT, "Expected a dedent.");
  }

  return stmt;
}

static Stmt* import_statement(void)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_IMPORT;
  stmt->import.keyword = advance();
  stmt->import.filename = TOKEN_EMPTY();

  Token start_token = peek();
  Expr* value = expression();
  Token end_token = previous();

  stmt->import.filename = combine_tokens(start_token, end_token);

  if (value->type == EXPR_LITERAL && value->literal.data_type.type == TYPE_STRING)
  {
    stmt->import.filename.lexeme = value->literal.string.data;
    stmt->import.filename.length = value->literal.string.length;
  }
  else
  {
    error(stmt->import.keyword, "Expected a string literal after 'import'.");
  }

  consume(TOKEN_NEWLINE, "Expected a newline after import statement.");

  return stmt;
}

static Stmt* alias_statement(void)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_ALIAS;
  stmt->alias.keyword = advance();
  stmt->alias.name = consume(TOKEN_IDENTIFIER, "Expected name after 'alias' keyword.");

  consume(TOKEN_EQUAL, "Expected a '=' after alias name.");

  stmt->alias.data_type_token = consume_data_type("Expected type after alias name.");

  consume(TOKEN_NEWLINE, "Expected a newline after alias statement.");

  return stmt;
}

static Stmt* any_statement(void)
{
  Stmt* stmt = STMT();
  stmt->type = STMT_ANY;
  stmt->any.keyword = advance();
  stmt->any.name = consume(TOKEN_IDENTIFIER, "Expected name after 'any' keyword.");

  array_init(&stmt->any.data_types);
  array_init(&stmt->any.data_type_tokens);

  if (match(TOKEN_EQUAL))
  {
    do
    {
      DataTypeToken data_type_token = consume_data_type("Expected type here.");
      array_add(&stmt->any.data_type_tokens, data_type_token);
    } while (match(TOKEN_PIPE));
  }

  consume(TOKEN_NEWLINE, "Expected a newline after any statement.");

  return stmt;
}

static void statement(ArrayStmt* stmts)
{
  if (is_data_type_and_identifier())
  {
    DataTypeToken type = consume_data_type("Expected a type.");
    Token name = consume(TOKEN_IDENTIFIER, "Expected identifier after type.");
    Token token = peek();

    switch (token.type)
    {
    case TOKEN_LEFT_PAREN:
      array_add(stmts, function_declaration_statement(type, name));
      break;
    case TOKEN_LESS:
      array_add(stmts, function_template_declaration_statement(type, name));
      break;
    default:
      array_add(stmts, variable_declaration_statement(type, name, true));
      break;
    }
  }
  else
  {
    Token token = peek();

    switch (token.type)
    {
    case TOKEN_RETURN:
      array_add(stmts, return_statement());
      break;
    case TOKEN_CONTINUE:
      array_add(stmts, continue_statement());
      break;
    case TOKEN_BREAK:
      array_add(stmts, break_statement());
      break;
    case TOKEN_IF:
      array_add(stmts, if_statement());
      break;
    case TOKEN_WHILE:
      array_add(stmts, while_statement());
      break;
    case TOKEN_FOR:
      array_add(stmts, for_statement());
      break;
    case TOKEN_MATCH:
      array_add(stmts, match_statement());
      break;
    case TOKEN_IMPORT:
      array_add(stmts, import_statement());
      break;
    case TOKEN_ALIAS:
      array_add(stmts, alias_statement());
      break;
    case TOKEN_ANY:
      array_add(stmts, any_statement());
      break;
    case TOKEN_INDENT:
      statements(stmts);
      break;
    case TOKEN_CLASS: {
      Token keyword = advance();
      Token name = consume(TOKEN_IDENTIFIER, "Expected class name.");

      if (check(TOKEN_LESS))
        array_add(stmts, class_template_declaration_statement(keyword, name));
      else
        array_add(stmts, class_declaration_statement(keyword, name));

      break;
    }
    default:
      array_add(stmts, expression_statement(true));
      break;
    }
  }
}

static void statements(ArrayStmt* stmts)
{
  consume(TOKEN_INDENT, "Expected an indent.");

  while (!eof() && !check(TOKEN_DEDENT))
  {
    statement(stmts);

    if (parser.error)
    {
      synchronize();

      parser.error = false;
    }
  }

  consume(TOKEN_DEDENT, "Expected a dedent.");
}

void parser_init(ArrayToken tokens,
                 void (*error_callback)(const char* filename, int start_line, int start_column,
                                        int end_line, int end_column, const char* message))
{
  parser.tokens = tokens;
  parser.classes = 0;
  parser.errors = 0;
  parser.error = false;
  parser.error_callback = error_callback;

  seek(0);
}

int parser_errors(void)
{
  return parser.errors;
}

ArrayStmt parser_parse(void)
{
  ArrayStmt stmts;
  array_init(&stmts);

  while (!eof())
  {
    statement(&stmts);

    if (parser.error)
    {
      synchronize();

      parser.error = false;
    }
  }

  return stmts;
}

Stmt* parser_parse_class_declaration_statement(ClassTemplateStmt* template)
{
  parser.tokens = template->tokens;
  seek(template->offset);

  return class_declaration_statement(template->keyword, template->name);
}

Stmt* parser_parse_function_declaration_statement(FuncTemplateStmt* template)
{
  parser.tokens = template->tokens;
  seek(template->offset);

  return function_declaration_statement(template->type, template->name);
}

Stmt* parser_parse_import_function_declaration_statement(void)
{
  ArrayStmt stmts;
  array_init(&stmts);
  statement(&stmts);

  if (stmts.size != 1)
    return NULL;

  Stmt* statement = stmts.elems[0];
  if (statement->type != STMT_FUNCTION_DECL)
    return NULL;

  FuncStmt* function = &statement->func;
  if (function->body.size)
    return NULL;

  function->imported = true;

  return statement;
}
