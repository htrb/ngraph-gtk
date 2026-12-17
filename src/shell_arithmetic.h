#ifndef _SHELL_ARITHMETIC_HEADER
#define _SHELL_ARITHMETIC_HEADER
typedef struct {
  const char *src;
  struct nshell *nshell;
  int err, skip, depth;
} ShellArithmeticContext;

void shell_arithmetic_init(ShellArithmeticContext *ctx, const char *eq_str, struct nshell *nshell);
long long shell_arithmetic_eval(ShellArithmeticContext *ctx);

#endif
