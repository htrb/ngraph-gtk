#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <math.h>

#include "shell_arithmetic.h"
#include "shell.h"
#include "object.h"

static long long eval_comma(ShellArithmeticContext *ctx);

#define STR(x) #x
#define MAX_RECURS_LEVEL 1023

static void
clear_var_name(char **var_name)
{
  if (var_name) {
    if (*var_name) g_free(*var_name);
    *var_name = NULL;
  }
}

static void
skip_whitespace(ShellArithmeticContext *ctx)
{
  while (ctx->src[0] == ' ' || ctx->src[0] == '\n' || ctx->src[0] == '\t') {
    ctx->src++;
  }
}

static void
skip_expr(ShellArithmeticContext *ctx, long long (*skip_func)(ShellArithmeticContext *ctx, char **var_name), char **var_name)
{
  int old_skip = ctx->skip;
  ctx->skip = TRUE;
  skip_func(ctx, var_name);
  ctx->skip = old_skip;
  clear_var_name(var_name);
}

static void
update_shell_var(ShellArithmeticContext *ctx, char *var_name, long long val)
{
  if (ctx->skip) return;
  char *val_str = g_strdup_printf("%lld", val);
  addval(ctx->nshell, var_name, val_str);
  g_free(val_str);
}

static long long
get_shell_var(ShellArithmeticContext *ctx, char *var_name)
{
  long long val;
  ShellArithmeticContext nct;

  if (ctx->skip) return 0;
  const char *var_str = getval(ctx->nshell, var_name);
  if (var_str == NULL) return 0;

  if (ctx->depth >= MAX_RECURS_LEVEL) {
    printfstderr("sh: expression recursion level exceeded (error token is 'eq')\n", ctx->src);
    ctx->err = TRUE;
    return 0;
  }

  shell_arithmetic_init(&nct, var_str, ctx->nshell);
  nct.depth = ctx->depth + 1;
  val = shell_arithmetic_eval(&nct);
  if (nct.err) {
    ctx->err = nct.err;
    val = 0;
  }
  return val;
}

static int
is_variable(ShellArithmeticContext *ctx)
{
  return (ctx->src[0] && (isalpha((unsigned char)ctx->src[0]) || ctx->src[0] != '_'));
}

static size_t
variable_length(ShellArithmeticContext *ctx)
{
  const char *start = ctx->src;
  while (isalnum(ctx->src[0]) || ctx->src[0] == '_') ctx->src++;
  return (size_t) (ctx->src - start);
}

static long long
check_var_name(ShellArithmeticContext *ctx, char **pvar_name)
{
  const char *start = ctx->src;
  size_t len = variable_length(ctx);

  char *var_name = g_strndup(start, len);
  long long val = get_shell_var(ctx, var_name);

  if (pvar_name) {
    clear_var_name(pvar_name);
    *pvar_name = var_name;
  } else {
    g_free (var_name);
  }

  return val;
}

// primary: numeric values, variable names, parentheses ( )
static long long
eval_primary(ShellArithmeticContext *ctx, char **pvar_name)
{
  char *endptr;

  if (pvar_name) clear_var_name(pvar_name);
  skip_whitespace(ctx);

  if (ctx->src[0] == '(') {
    ctx->src++;
    long long val = eval_comma(ctx);
    skip_whitespace(ctx);
    if (ctx->src[0] == ')') {
      ctx->src++;
    } else {
      printfstderr("sh: syntax error: rparen expected\n");
      ctx->err = TRUE;
    }
    return val;
  }

  if (isdigit(ctx->src[0])) {
    long long val = strtoll(ctx->src, &endptr, 0);
    ctx->src = endptr;
    return val;
  }

  if (is_variable(ctx)) {
    return check_var_name(ctx, pvar_name);
  }
  if (ctx->src[0]) {
    printfstderr("sh: syntax error: expecting primary (error token is '%s')\n", ctx->src);
    ctx->err = TRUE;
  } else {
    printfstderr("sh: syntax error: operand expected\n");
    ctx->err = TRUE;
  }
  return 0;
}

static int
check_operator(ShellArithmeticContext *ctx, const char *ope)
{
  int len = strlen(ope);
  if (strncmp(ctx->src, ope, len) == 0) {
    ctx->src += len;
    return TRUE;
  }
  return FALSE;
}

// postfix = primary [ "++" | "--" ]
static long long
eval_postfix(ShellArithmeticContext *ctx, char ** var_name)
{
  long long val = eval_primary(ctx, var_name);

  skip_whitespace(ctx);
  if (strncmp(ctx->src, "++", 2) == 0 && var_name && *var_name) {
    ctx->src += 2;
    long long old_val = val;
    update_shell_var(ctx, *var_name, val + 1);
    clear_var_name(var_name);
    return old_val;
  } else if (strncmp(ctx->src, "--", 2) == 0 && var_name && *var_name) {
    ctx->src += 2;
    long long old_val = val;
    update_shell_var(ctx, *var_name, val - 1);
    clear_var_name(var_name);
    return old_val;
  }
  return val;
}

// unary = [ "++" | "--" | "+" | "-" | "~" | "!" ] unary | postfix
static long long
eval_unary(ShellArithmeticContext *ctx, char ** var_name)
{
  long long val;
  skip_whitespace(ctx);

  if (check_operator(ctx, "++")) {
    char *local_var = NULL;
    val = eval_unary(ctx, &local_var);

    if (!local_var) {
      printfstderr("sh: lvalue required...\n");
      clear_var_name(var_name);
      ctx->err = TRUE;
      return 0;
    }

    val++;
    update_shell_var(ctx, local_var, val);
    g_free(local_var);
    clear_var_name(var_name);

    return val;
  }

  if (check_operator(ctx, "--")) {
    char *local_var = NULL;
    val = eval_unary(ctx, &local_var);

    if (!local_var) {
      printfstderr("sh: lvalue required...\n");
      clear_var_name(var_name);
      ctx->err = TRUE;
      return 0;
    }

    val--;
    update_shell_var(ctx, local_var, val);
    g_free(local_var);
    clear_var_name(var_name);

    return val;
  }

  if (ctx->src[0] == '-') {
    ctx->src++;
    val = -eval_unary(ctx, var_name);
    clear_var_name(var_name);
    return val;
  }
  if (ctx->src[0] == '~') {
    ctx->src++;
    val = ~eval_unary(ctx, var_name);
    clear_var_name(var_name);
    return val;
  }
  if (ctx->src[0] == '!') {
    ctx->src++;
    val = !eval_unary(ctx, var_name);
    clear_var_name(var_name);
    return val;
  }
  if (ctx->src[0] == '+') {
    ctx->src++;
    val = eval_unary(ctx, var_name);
    clear_var_name(var_name);
    return val;
  }

  return eval_postfix(ctx, var_name);
}

//   **
static long long
eval_pow(ShellArithmeticContext *ctx, char ** var_name)
{
  long long val = eval_unary(ctx, var_name);
  skip_whitespace(ctx);

  if (ctx->src[0] == '*' && ctx->src[1] == '*') {
    long long rv;
    ctx->src += 2;
    rv = eval_pow(ctx, var_name);
    clear_var_name(var_name);
    if (rv < 0) {
      if (!ctx->skip) {
        printfstderr("sh: arithmetic exception: exponent less than 0 (%ld)\n", rv);
	clear_var_name(var_name);
        ctx->err = TRUE;
      }
      return 0;
    }
    val = pow(val, rv);
  }
  return val;
}

//   *. /, %
static long long
eval_mul(ShellArithmeticContext *ctx, char ** var_name)
{
  long long val = eval_pow(ctx, var_name);
  while (1) {
    if (ctx->err) break;
    skip_whitespace(ctx);

    if (ctx->src[0] == '*' && ctx->src[1] != '=' && ctx->src[1] != '*') {
      ctx->src++;
      val *= eval_pow(ctx, var_name);
      clear_var_name(var_name);
    } else if (ctx->src[0] == '/' && ctx->src[1] != '=') {
      ctx->src++;
      long long denom = eval_pow(ctx, var_name);
      clear_var_name(var_name);
      if (denom == 0) {
        if (!ctx->skip) {
          printfstderr("sh: arithmetic exception: division by zero\n");
          ctx->err = TRUE;
        }
        return 0;
      }
      val /= denom;
    } else if (ctx->src[0] == '%' && ctx->src[1] != '=') {
      ctx->src++;
      long long denom = eval_pow(ctx, var_name);
      clear_var_name(var_name);
      if (denom == 0) {
        if (!ctx->skip) {
          printfstderr("sh: arithmetic exception: division by zero\n");
          ctx->err = TRUE;
        }
        return 0;
      }
      val %= denom;
    } else {
      break;
    }
  }
  return val;
}

// +, -
static long long
eval_add(ShellArithmeticContext *ctx, char ** var_name)
{
  long long val = eval_mul(ctx, var_name);
  while (1) {
    if (ctx->err) break;
    skip_whitespace(ctx);

    if (ctx->src[0] == '+' && ctx->src[1] != '=') {
      ctx->src++;
      val += eval_mul(ctx, var_name);
      clear_var_name(var_name);
    } else if (ctx->src[0] == '-' && ctx->src[1] != '=') {
      ctx->src++;
      val -= eval_mul(ctx, var_name);
      clear_var_name(var_name);
    } else {
      break;
    }
  }
  return val;
}

// shift = add ( "<<" add | ">>" add )*
static long long
eval_shift(ShellArithmeticContext *ctx, char ** var_name)
{
  long long val = eval_add(ctx, var_name);
  while (1) {
    skip_whitespace(ctx);
    if (strncmp(ctx->src, "<<" , 2) == 0 && ctx->src[2] != '=') {
      ctx->src += 2;
      val = (val << eval_add(ctx, var_name));
      clear_var_name(var_name);
    } else if (strncmp(ctx->src, ">>", 2) == 0 && ctx->src[2] != '=') {
      ctx->src += 2;
      val = (val >> eval_add(ctx, var_name));
      clear_var_name(var_name);
    } else {
      break;
    }
  }
  return val;
}

// relational = shift ( "<=" shift | ">=" shift | "<" shift | ">" shift )*
static long long
eval_relational(ShellArithmeticContext *ctx, char ** var_name)
{
  long long val = eval_shift(ctx, var_name);
  while (1) {
    skip_whitespace(ctx);
    if (check_operator(ctx, "<=")) {
      val = (val <= eval_shift(ctx, var_name));
      clear_var_name(var_name);
    } else if (check_operator(ctx, ">=")) {
      val = (val >= eval_shift(ctx, var_name));
      clear_var_name(var_name);
    } else if (ctx->src[0] == '<' && ctx->src[1] != '<') {
      ctx->src++;
      val = (val < eval_shift(ctx, var_name));
      clear_var_name(var_name);
    } else if (ctx->src[0] == '>' && ctx->src[1] != '>') {
      ctx->src++;
      val = (val > eval_shift(ctx, var_name));
      clear_var_name(var_name);
    } else {
      break;
    }
  }
  return val;
}

// equality = relational ( "==" relational | "!=" relational )*
static long long
eval_equality(ShellArithmeticContext *ctx, char **var_name)
{
  long long val = eval_relational(ctx, var_name);
  while (1) {
    skip_whitespace(ctx);
    if (check_operator(ctx, "==")) {
      val = (val == eval_relational(ctx, var_name));
      clear_var_name(var_name);
    } else if (check_operator(ctx, "!=")) {
      val = (val != eval_relational(ctx, var_name));
      clear_var_name(var_name);
    } else {
      break;
    }
  }
  return val;
}

// bit_and = equality ( "&" equality )*
static long long
eval_bit_and(ShellArithmeticContext *ctx, char **var_name)
{
  long long val = eval_equality(ctx, var_name);
  while (1) {
    skip_whitespace(ctx);
    if (ctx->src[0] == '&' && ctx->src[1] != '&' && ctx->src[1] != '=') {
      ctx->src++;
      val = val & eval_equality(ctx, var_name);
      clear_var_name(var_name);
    } else {
      break;
    }
  }
  return val;
}

// bit_xor = bit_and ( "^" bit_and )*
static long long
eval_bit_xor(ShellArithmeticContext *ctx, char **var_name)
{
  long long val = eval_bit_and(ctx, var_name);
  while (1) {
    skip_whitespace(ctx);
    if (ctx->src[0] == '^' && ctx->src[1] != '=') {
      ctx->src++;
      val = val ^ eval_bit_and(ctx, var_name);
      clear_var_name(var_name);
    } else {
      break;
    }
  }
  return val;
}

// bit_or = bit_xor ( "|" bit_xor )*
static long long
eval_bit_or(ShellArithmeticContext *ctx, char **var_name)
{
  long long val = eval_bit_xor(ctx, var_name);
  while (1) {
    skip_whitespace(ctx);
    if (ctx->src[0] == '|' && ctx->src[1] != '|' && ctx->src[1] != '=') {
      ctx->src++;
      val = val | eval_bit_xor(ctx, var_name);
      clear_var_name(var_name);
    } else {
      break;
    }
  }
  return val;
}

// and = bit_or ( "&&" bit_or )*
static long long
eval_logical_and(ShellArithmeticContext *ctx, char **var_name)
{
  long long val = eval_bit_or(ctx, var_name);
  while (1) {
    skip_whitespace(ctx);
    if (check_operator(ctx, "&&")) {
      if (val == 0) {
        skip_expr(ctx, eval_bit_or, var_name);
        val = 0;
      } else {
        long long rhs_val = eval_bit_or(ctx, var_name);
        clear_var_name(var_name);
        val = (rhs_val != 0) ? 1 : 0;
      }
    } else {
      break;
    }
  }
  return val;
}

// or = and ( "||" and )*
static long long
eval_logical_or(ShellArithmeticContext *ctx, char **var_name)
{
  long long val = eval_logical_and(ctx, var_name);
  while (1) {
    skip_whitespace(ctx);
    if (check_operator(ctx, "||")) {
      if (val) {
        skip_expr(ctx, eval_logical_and, var_name);
        val = 1;
      } else {
        long long rhs_val = eval_logical_and(ctx, var_name);
        clear_var_name(var_name);
        val = (rhs_val != 0) ? 1 : 0;
      }
    } else {
      break;
    }
  }
  return val;
}

// conditional = logical_or [ "?" comma ":" conditional ]
// true operand is parsed as comma-expression (bash compatible)
static long long
eval_conditional(ShellArithmeticContext *ctx, char **var_name)
{
  long long condition = eval_logical_or(ctx, var_name);
  skip_whitespace(ctx);
  if (ctx->src[0] == '?') {
    int old_skip = ctx->skip;

    ctx->src++;
    if (condition) {
      long long true_val = eval_comma(ctx);
      if (ctx->src[0] != ':') {
	printfstderr("syntax error\n");
	ctx->err = TRUE;
	clear_var_name(var_name);
	return 0;
      }
      ctx->src++;
      skip_expr(ctx, eval_conditional, var_name);
      return true_val;
    } else {
      long long false_val;
      ctx->skip = TRUE;
      eval_comma(ctx);
      ctx->skip = old_skip;
      skip_whitespace(ctx);
      if (ctx->src[0] != ':') {
	printfstderr("syntax error\n");
	ctx->err = TRUE;
	clear_var_name(var_name);
	return 0;
      }
      ctx->src++;
      false_val = eval_conditional(ctx, var_name);
      clear_var_name(var_name);
      return false_val;
    }
  }
  return condition;
}

// Check if an assignment operator (=, +=, -=, ...) follows, after
// skipping any whitespace
static int
is_assign_op(ShellArithmeticContext *ctx)
{
  skip_whitespace(ctx);
  if (ctx->src[0] == '=' && ctx->src[1] != '=') {
    return TRUE;
  }
  switch (ctx->src[0]) {
  case '+':
  case '-':
  case '*':
  case '/':
  case '%':
  case '&':
  case '|':
  case '^':
    return ctx->src[1] == '=';
  case '<':
  case '>':
    return ctx->src[1] == ctx->src[0] && ctx->src[2] == '=';
  }
  return FALSE;
}

// Reads only the variable name without expanding its value (returns
// the variable name on success and advances ctx->src to just before
// the operator) On failure, restores the original position and
// returns NULL
static char *
parse_lvalue_for_assign(ShellArithmeticContext *ctx)
{
  const char *saved = ctx->src;
  int paren = 0;

  skip_whitespace(ctx);
  while (ctx->src[0] == '(') {
    paren++;
    ctx->src++;
    skip_whitespace(ctx);
  }

  if (!is_variable(ctx)) goto ErrExit;

  const char *name_start = ctx->src;
  size_t name_len = variable_length(ctx);

  while (paren > 0) {
    skip_whitespace(ctx);
    if (ctx->src[0] != ')') goto ErrExit;
    paren--;
    ctx->src++;
  }

  if (is_assign_op(ctx)) {
    return g_strndup(name_start, name_len);
  }

 ErrExit:
  ctx->src = saved;
  return NULL;
}

#define EVAL_ASSIN_OPERATOR(ctx, ope, var_name, lhs_val, check_zero)	\
  do {									\
    if (strncmp(ctx->src, STR(ope) "=", sizeof(STR(ope))) == 0) {	\
      ctx->src += sizeof(STR(ope));					\
      if (!var_name) {							\
        printfstderr("sh: lvalue required... %s\n", ctx->src - sizeof(STR(ope))); \
        ctx->err = TRUE;						\
        return 0;							\
      }									\
      long long rhs_val = eval_assign(ctx);				\
      if (check_zero && rhs_val == 0) {					\
        if (!ctx->skip) {						\
          printfstderr("sh: arithmetic exception: division by zero\n"); \
          ctx->err = TRUE;						\
        }								\
        g_free(var_name);						\
        return 0;							\
      }									\
      long long new_val = lhs_val ope rhs_val;				\
      update_shell_var(ctx, var_name, new_val);				\
      g_free(var_name);							\
      return new_val;							\
    }									\
  } while(0)

// assign = conditional [ ( "=" | "+=" | "-=" | ... ) assign ]
static long long
eval_assign(ShellArithmeticContext *ctx)
{
  long long lhs_val;
  char *var_name = parse_lvalue_for_assign(ctx);
  if (var_name == NULL) {
    lhs_val = eval_conditional(ctx, &var_name);
    clear_var_name(&var_name);
    return lhs_val;
  }
  skip_whitespace(ctx);
  lhs_val = 0;
  if (ctx->src[0] != '=') {
    lhs_val = get_shell_var(ctx, var_name);
    if (ctx->err) {
      g_free(var_name);
      return 0;
    }
  }

  if (ctx->src[0] == '=') {
    ctx->src++;
    long long rhs_val = eval_assign(ctx);
    if (!ctx->err) {
      update_shell_var(ctx, var_name, rhs_val);
    }
    g_free(var_name);
    return ctx->err ? 0 : rhs_val;
  }
  EVAL_ASSIN_OPERATOR(ctx, +, var_name, lhs_val, FALSE);
  EVAL_ASSIN_OPERATOR(ctx, -, var_name, lhs_val, FALSE);
  EVAL_ASSIN_OPERATOR(ctx, *, var_name, lhs_val, FALSE);
  EVAL_ASSIN_OPERATOR(ctx, /, var_name, lhs_val, TRUE);
  EVAL_ASSIN_OPERATOR(ctx, %, var_name, lhs_val, TRUE);
  EVAL_ASSIN_OPERATOR(ctx, &, var_name, lhs_val, FALSE);
  EVAL_ASSIN_OPERATOR(ctx, |, var_name, lhs_val, FALSE);
  EVAL_ASSIN_OPERATOR(ctx, ^, var_name, lhs_val, FALSE);
  EVAL_ASSIN_OPERATOR(ctx, <<, var_name, lhs_val, FALSE);
  EVAL_ASSIN_OPERATOR(ctx, >>, var_name, lhs_val, FALSE);

  g_free(var_name);
  printfstderr("syntax error\n");
  ctx->err = TRUE;
  return 0;
}

// eval_comma (comma = assign ( "," assign )*)
static long long
eval_comma(ShellArithmeticContext *ctx)
{
  long long val = eval_assign(ctx);

  skip_whitespace(ctx);
  while (ctx->src[0] == ',') {
    ctx->src++;
    val = eval_assign(ctx);
    skip_whitespace(ctx);
  }
  return val;
}

// entry point
long long
shell_arithmetic_eval(ShellArithmeticContext *ctx) {
  ctx->err = FALSE;
  ctx->skip = FALSE;
  skip_whitespace(ctx);
  if (ctx->src[0] == '\0') return 0;

  long long val = eval_comma(ctx);
  skip_whitespace(ctx);
  if (*ctx->src != '\0' && !ctx->err) {
    printfstderr("sh: syntax error: unexpected extra token '%s'\n", ctx->src);
    ctx->err = TRUE;
  }
  return ctx->err ? 0 : val;
}

void
shell_arithmetic_init(ShellArithmeticContext *ctx, const char *eq_str, struct nshell *nshell)
{
  ctx->src = eq_str;
  ctx->nshell = nshell;
  ctx->depth = 0;
}
