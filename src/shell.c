/*
 * $Id: shell.c,v 1.41 2010-04-01 06:08:23 hito Exp $
 *
 * This file is part of "Ngraph for X11".
 *
 * Copyright (C) 2002, Satoshi ISHIZAKA. isizaka@msa.biglobe.ne.jp
 *
 * "Ngraph for X11" is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * "Ngraph for X11" is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
 *
 */

/*
 * SYNTAX:
 *
 *    name1=val1 name2=val2 ... command arg1 arg2 arg3 ...
 *    command || command
 *    command && command
 *
 *    # comment
 *
 *    keyword
 *        for name [in word] do list done
 *        case word in [patterm [|pattern] ...list;;] ... esac
 *        if list then list [elif list then list]...[else list] fi
 *        while list do list done
 *        until list do list done
 *        name() { list; } * { } is needed
 *
 *    command replacement
 *        $(command)
 *        `command`
 *
 *    arithmetic expansion
 *        $((math expression))
 *
 *    parameter replacement
 *        name=value [ name=value ] ...
 *        $# $? $num $* $@
 *        ${parameter}
 *        ${#parameter}
 *        ${parameter:-word}
 *        ${parameter:=word}
 *        ${parameter:?word}
 *        ${parameter:+word}
 *        ${parameter#word}
 *        ${parameter##word}
 *        ${parameter%word}
 *        ${parameter%%word}
 *
 *    object replacement
 *        object:namelist:field=value
 *        ${object:namelist:field=argument}
 *
 *     input & output
 *        < file
 *        << word
 *        > file
 *        >> file
 *
 *     special command
 *        :
 *        .file
 *        break [n]
 *        continue [n]
 *        cd
 *        echo
 *        eval [arg]
 *        exit [n]
 *        export [name]
 *        pwd
 *        quit
 *        read name ...
 *        return [n]
 *        set
 *        shift [n]
 *        test
 *        unset
 *        [
 *        new      object [field:val, ...]
 *        del      object namelist
 *        exist    object namelist
 *        get      object namelist field:argument ...
 *        put      object namelist field:val ...
 *        exe      object namelist field:argument ...
 *        cpy      object sname dnamelist field
 *        move     object sname dname
 *        movetop  object name
 *        moveup   object name
 *        movedown object name
 *        movelast object name
 *        exch     object name1 name2
 *        dexpr
 *        iexpr
 *
 */

#include "common.h"

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <sys/types.h>
#include <fcntl.h>
#include <signal.h>
#include <glib.h>
#include <unistd.h>

#ifdef HAVE_READLINE_READLINE_H
#include <readline/readline.h>
#include <readline/history.h>
#include <readline/tilde.h>
static char *Prompt;
static int MultiLine = FALSE;
#endif	/* HAVE_READLINE_READLINE_H */

#if ! WINDOWS
#include <sys/wait.h>
#include <sys/ioctl.h>
#endif	/* WINDOWS */
#include <sys/time.h>

#include "object.h"
#include "nstring.h"
#include "ioutil.h"
#include "shell.h"
#include "shell_error.h"
#include "shellcm.h"
#include "shellux.h"
#include "math/math_equation.h"
#include "shell_arithmetic.h"

#define TEMPPFX "NGS"

static char *cmderrorlist[] = {
  "unexpected EOF.",
  "bad substitution.",
  "syntax error near unexpected token",
  "unexpected token",
  "invalid identifier",
  "command not found",
  "system call",
  "extra arguments.",
  "not enough argument.",
  "too many arguments.",
  "cannot open file",
  "Use \"exit\" to leave the shell.",
  "no such file",
  "I/O error: read file",
  "I/O error: open file",
  "missing object argument.",
  "missing instance argument.",
  "new instance is specified",
  "illegal field identifier",
  "illegal type of argument",
  "illegal number of specified instance.",
  "no instance specified",
  "no field identifier.",
  "non-numeric argument",
  "unknown option",
  "illegal option",
  "cannot unset",
  "no such directory",
  "syntax error for math.",
  "not allowed function for math.",
  "sum() or dif(): deep nest for math.",
  "illegal argument for math.",
  "fatal error for math.",
  "deep nest.",
  "syntax error.",
  "security check.",
  "cannot allocate enough memory.",
  "Illegal number.",
  "unknown error.",
};

#define ERRNUM (sizeof(cmderrorlist) / sizeof(*cmderrorlist))

#define INT_BUF_SIZE(type) ((sizeof(type) * CHAR_BIT * 3 / 10) + 3)

static char **MainEnviron;
static int Security=FALSE;

#define WRITEBUFSIZE 4096

static char writebuf[WRITEBUFSIZE];
static int writepo;
static int Interrupted = FALSE;

static int storeshhandle(struct nshell *nshell,int fd, char **readbuf,int *readbyte,int *readpo);
static void restoreshhandle(struct nshell *nshell,int fd, char *readbuf,int readbyte,int readpo);
static int cmdexec(struct nshell *nshell,struct cmdlist *cmdroot,int namedfunc);
static char *expand(struct nshell *nshell,const char *str,int *quote,int *bquote, int ifsexp, int force_quote);
static char *wordunsplit(char *str);
static int find_matching_brace(const char *po);
static int find_matching_parenthesis(const char *po);
static struct nshell *newshell_raw(void);

typedef struct {
  int sleep;
  int msec;
} ThreadParam;

gpointer
sleep_thread(gpointer data)
{
  ThreadParam *th;

  th = (ThreadParam *) data;
  msleep(th->msec);
  th->sleep = FALSE;
  return 0;
}

void
nsleep(double a)
{
  ThreadParam th;
  GThread *thread;

  if (a < 0 || a > 100000) {
    return;
  }
  th.sleep = TRUE;
  th.msec = a * 1000;
  if (th.msec < 1) {
    return;
  }
  thread= g_thread_new("sleep", sleep_thread, &th);
  g_thread_join(thread);

  return;
}

void
set_environ(void)
{
  int i, n;
  char **list, **env;

  MainEnviron = NULL;

  env = g_listenv();
  if (env == NULL) {
    MainEnviron = NULL;
    return;
  }

  for (n = 0; env[n]; n++) ;

  list = g_malloc0(sizeof(*list) * (n + 1));
  if (list == NULL) {
    g_strfreev(env);
    return;
  }

  for (i = 0; i < n; i++) {
    char *name;
    const char *val;
    name = env[i];
    val = g_getenv(name);
    list[i] = g_strdup_printf("%s=%s", name, val);
    if (list[i] == NULL) {
      g_strfreev(env);
      g_strfreev(list);
      return;
    }
  }

  MainEnviron = list;

  g_strfreev(env);
}

void
set_security(int state)
{
  Security = state;
}

int
get_security(void)
{
  return Security;
}

static void
unlinkfile(char **file)
{
  if (*file!=NULL) {
    g_unlink(*file);
    g_free(*file);
    *file=NULL;
  }
}

#if ! WINDOWS
int
set_signal(int signal_id, int flags, void (*handler)(int), struct sigaction *oldact)
{
  static struct sigaction act;

  memset(&act, 0, sizeof(act));
  act.sa_handler = handler;
  act.sa_flags = (flags | SA_RESTART);
  sigemptyset(&act.sa_mask);

  return sigaction(signal_id, &act, oldact);
}

static void
childhandler(int sig)
{
  pid_t child_pid;
  (void) sig;

  do {
    child_pid = waitpid(-1, NULL, WNOHANG);
  } while (child_pid > 0);
}

void
set_childhandler(void)
{
  set_signal(SIGCHLD, SA_NOCLDSTOP, childhandler, NULL);
}

void
unset_childhandler(void)
{
  set_signal(SIGCHLD, 0, SIG_DFL, NULL);
}
#endif	/* WINDOWS */

static int
shgetstdin(void)
{
  char buf[2];
  int byte;

  if (nisatty(stdinfd())) {
    do {
      byte=read(stdinfd(),buf,1);
    } while (byte<0);
  } else {
    do {
      byte=read(stdinfd(),buf,1);
      if (byte<=0) return EOF;
    } while (buf[0]=='\r');
  }
  if (byte<=0) return EOF;
  return buf[0];
}

#if HAVE_READLINE_READLINE_H

static void
expand_prompt_escape(struct nshell *nshell,  GString *out, int ch)
{
  const char *tmp;
  char timebuf[128], *ptr;
  time_t the_time;
  struct tm *tm;
  switch (ch) {
  case '[':
    g_string_append_c(out, '\001');
    break;
  case ']':
    g_string_append_c(out, '\002');
    break;
  case 'e':
    g_string_append_c(out, '\033');
    break;
  case 'd':
  case 't':
  case 'T':
  case '@':
  case 'A':
    time(&the_time);
    tm = localtime(&the_time);
    timebuf[0] = '\0';
    if (ch == 'd') strftime(timebuf, sizeof (timebuf), "%a %b %d", tm);
    else if (ch == 't') strftime(timebuf, sizeof (timebuf), "%H:%M:%S", tm);
    else if (ch == 'T') strftime(timebuf, sizeof (timebuf), "%I:%M:%S", tm);
    else if (ch == '@') strftime(timebuf, sizeof (timebuf), "%I:%M %p", tm);
    else if (ch == 'A') strftime(timebuf, sizeof (timebuf), "%H:%M", tm);
    g_string_append(out, timebuf);
    break;
  case 'u':
    tmp = g_get_user_name();
    g_string_append(out, tmp);
    break;
  case 'h':
    tmp = g_get_host_name();
    g_string_append(out, tmp);
    break;
  case 's':
    g_string_append(out, "Ngraph");
    break;
  case 'w':
  case 'W':
    ptr = ngetcwd();
    if (ch == 'w') {
      int tilde;
      const gchar *home = g_get_home_dir();
      int len = strlen(home);
#if WINDOWS
      char w_home[len + 1];
      n_strncpy(w_home, home, len);
      changefilename(w_home);
      home = w_home;
      tilde = (g_ascii_strncasecmp(home, ptr, len) == 0 && (ptr[len] == '/' || ptr[len] == '\0'));
#else
      tilde = (strncmp(home, ptr, len) == 0 && (ptr[len] == '/' || ptr[len] == '\0'));
#endif
      if (tilde) {
	g_string_append_c(out, '~');
	if (ptr[len]) {
	  g_string_append(out, ptr + len);
	}
      } else {
	g_string_append(out, ptr);
      }
    } else {
      char *top = strrchr(ptr, '/');
      g_string_append(out, top + 1);
    }
    g_free(ptr);
    break;
  case 'n':
    g_string_append_c(out, '\n');
    break;
  case 'r':
    g_string_append_c(out, '\r');
    break;
  case 'v':
  case 'V':
    ptr = getval(nshell, "VERSION");
    if (ptr == NULL) break;
    if (ch == 'v') {
      g_string_append(out, ptr);
    } else {
      tmp = strrchr(ptr, '.');
      g_string_append_len(out, ptr, tmp - ptr);
    }
    break;
  case '$':
    g_string_append_c(out, '$');
    break;
  case '#':
    g_string_append_printf(out, "%d", nshell->count);
    break;
  case '\\':
    g_string_append_c(out, '\\');
    break;
  case '!':
    g_string_append_printf(out, "%d", history_length);
    break;
  default:
    g_string_append_c(out, '\\');
    g_string_append_c(out, ch);
    break;
  }
}

static int
expand_prompt_shell(struct nshell *nshell,  GString *out, const char *ps1, int i, int status)
{
  int len = -1, ofst;
  int ch = ps1[i + 1];
  switch (ch) {
  case '{':
    ofst = 3;
    len = find_matching_brace(ps1 + i + ofst -1);
    if (len > 0) len += ofst;
    break;
  case '(':
    ofst = 3;
    len = find_matching_parenthesis(ps1 + i + ofst -1);
    if (len > 0) len += ofst;
    break;
  case '$':
    g_string_append_printf(out, "%d", getpid());
    return i + 1;
  case '?':
    g_string_append_printf(out, "%d", status);
    return i + 1;
  default:
    if (isalpha(ch) || ch == '_') {
      int j = i + 1;
      ofst = 0;
      while (ps1[j] != '\0' && (isalnum((unsigned char)ps1[j]) || ps1[j] == '_')) j++;
      len = j - i;
    }
  }
  if (len > 0) {
    int quote, bquote;
    char str[len + 1];
    n_strncpy(str, ps1 + i, len);
    quote='\0';
    bquote='\0';
    char *exp = expand(nshell, str, &quote, &bquote, FALSE, FALSE);
    if (exp == NULL) return i;

    wordunsplit(exp);
    g_string_append(out, exp);
    g_free(exp);
    return i + len - 1;
  }
  g_string_append_c(out, ps1[i]);
  return i;
}

static char *
expand_prompt(struct nshell *nshell, const char* ps1) {
  static GString *out = NULL;
  int status = nshell->status;

  if (ps1 == NULL) return NULL;

  if (out) {
    g_string_truncate(out, 0);
  } else {
    out = g_string_new("");
  }
  for (size_t i = 0; ps1[i]; i++) {
    if (ps1[i] == '\\' && ps1[i + 1]) {
      i++;
      expand_prompt_escape(nshell, out, ps1[i]);
      continue;
    }
    if (ps1[i] == '$' && ps1[i + 1]) {
      i = expand_prompt_shell(nshell, out, ps1, i, status);
      continue;
    }
    g_string_append_c(out, ps1[i]);
  }
  return out->str;
}

static char *
nreadline(struct nshell *nshell, const char *prompt)
{
  const char *ps1 = expand_prompt(nshell, prompt);
  return readline(ps1);
}
#endif

static void
remove_duplicate_history(const char *str)
{
  HIST_ENTRY *entry;
  int pos;

  for(pos = history_length; pos >= 0; pos--) {
    pos = history_search_pos(str, -1, pos);
    if(pos >= 0 && strcmp0(history_get(pos + history_base)->line, str) == 0) {
      entry = remove_history(pos);
      if (entry) {
	free_history_entry(entry);
      }
      break;
    }
  }
}

static int
shget(struct nshell *nshell)
{
  char buf[2];
  int byte;
#ifdef HAVE_READLINE_READLINE_H
  static char *str_ptr = NULL, *line_str = NULL;
#endif

  if (nisatty(nshell->fd)) {
#ifdef HAVE_READLINE_READLINE_H
    if(str_ptr == NULL){
      str_ptr = line_str = nreadline(nshell, Prompt);
      if(str_ptr == NULL){
	byte = 0;
      } else if(strlen(str_ptr) > 0) {
	if (MultiLine && history_length > 0) {
	  HIST_ENTRY *entry;

	  entry = remove_history(history_length - 1);
	  remove_duplicate_history(str_ptr);
	  if (entry) {
            char *tmp;
	    tmp = g_strdup_printf("%s\n%s", entry->line, str_ptr);
	    free_history_entry(entry);
	    if (tmp) {
	      remove_duplicate_history(tmp);
	      add_history(tmp);
	      g_free(tmp);
	    }
	  }
	} else {
	  remove_duplicate_history(str_ptr);
	  add_history(str_ptr);
	}
      }
    }
    if(str_ptr != NULL){
      if(*line_str == '\0'){
	free(str_ptr);		/* str_ptr is allocated by readline library */
	str_ptr = line_str = NULL;
	buf[0] = '\0';
	byte = 1;
      }else{
	buf[0] = *line_str++;
	byte = 1;
      }
    }
#else  /* HAVE_READLINE_READLINE_H */
    do {
      byte=read(nshell->fd,buf,1);
    } while (byte<0);
#endif	/* HAVE_READLINE_READLINE_H */
  } else {
    do {
      byte=read(nshell->fd,buf,1);
      if (byte<=0) return EOF;
    } while (buf[0]=='\r');
  }
  if (byte<=0) return EOF;
  return buf[0];
}

static int
puts_localized(int fd, const char *str)
{
  int len, r;
  char *localized;

  localized = g_locale_from_utf8(str, -1, NULL, NULL, NULL);
  if (localized == NULL) {
    return 0;
  }

  len = strlen(localized);
  r = write(fd, localized, len);
  g_free(localized);

  return r;
}

static int
shputstdout(const char *s)
{
  int len, r;

  len = puts_localized(stdoutfd(), s);

  r = write(stdoutfd(), "\n", 1);
  if (r >= 0)
    len += r;

  return len;
}

#if WINDOWS
static int
shputstderr(const char *s)
{
  int len, r;

  len=strlen(s);
  r = write(stderrfd(),s,len);
  if (r < 0){
    return r;
  }

  r = write(stderrfd(),"\n",1);
  if (r < 0){
    return r;
  }

  return len + 1;
}
#endif	/* WINDOWS */

static int
shprintfstdout(const char *fmt,...)
{
  int len;
  char *buf;
  va_list ap;

  va_start(ap,fmt);
  buf = g_strdup_vprintf(fmt, ap);
  va_end(ap);

  if (buf == NULL) {
    return 0;
  }

  len = puts_localized(stdoutfd(), buf);
  g_free(buf);

  return len;
}

#ifdef COMPILE_UNUSED_FUNCTIONS
static int
shprintfstderr(const char *fmt,...)
{
  int len;
  char buf[1024];
  va_list ap;

  va_start(ap,fmt);
  len=vsprintf(buf,fmt,ap);
  va_end(ap);
  write(stderrfd(),buf,len);
  return len;
}
#endif /* COMPILE_UNUSED_FUNCTIONS */

struct cmdtabletype cmdtable[] = {
                  {"cd",       cmcd},
                  {"echo",     cmecho},
                  {"basename", cmbasename},
                  {"dirname",  cmdirname},
                  {"seq",      cmseq},
                  {"eval",     cmeval},
                  {"exit",     cmexit},
                  {"export",   cmexport},
                  {"pwd",      cmpwd},
                  {"read",     cmread},
                  {"set",      cmset},
                  {"shift",    cmshift},
                  {"type",     cmtype},
                  {"unset",    cmunset},
                  {":",        cmtrue},
                  {"object",   cmobject},
                  {"derive",   cmderive},
                  {"new",      cmnew},
                  {"exist",    cmexist},
                  {"del",      cmdel},
                  {"get",      cmget},
                  {"put",      cmput},
                  {"cpy",      cmcpy},
                  {"dup",      cmdup},
                  {"move",     cmmove},
                  {"movetop",  cmmovetop},
                  {"moveup",   cmmovetop},
                  {"movedown", cmmovetop},
                  {"movelast", cmmovetop},
                  {"exch",     cmmove},
                  {"exe",      cmexe},
                  {"dexpr",    cmdexpr},
                  {"iexpr",    cmdexpr},
                  {"true",     cmtrue},
                  {"false",    cmfalse},
                  {"[",        cmtest},
                  {"sleep",    cmsleep},
                  {"test",     cmtest},
                  {"which",    cmwhich},
                 };

int CMDNUM = sizeof(cmdtable) / sizeof(*cmdtable);

char *cpcmdtable[] = {
                  ";&|",
                  "if",
                  "then",
                  "else",
                  "elif",
                  "fi",
                  "case",
                  "esac",
                  "for",
                  "while",
                  "until",
                  "do",
                  "done",
                  "{",
                  "}",
};

int CPCMDNUM = sizeof(cpcmdtable) / sizeof(*cpcmdtable);

enum {CPNULL=1,CPIF,CPTHEN,CPELSE,CPELIF,CPFI,CPCASE,CPESAC,
      CPFOR,CPWHILE,CPUNTIL,CPDO,CPDONE,CPBI,CPBO,
      CPPATI,CPPATO,CPFN,CPNO};

enum {PPNULL=0,PPNO,PPSETV,PPSETO,PPSO1,PPSO2,PPSI1,PPSI2,PPPATOR,PPPIPE,
      PPAND,PPANDAND,PPOROR,PPEND};

struct cmdstack {
  int cmdno;
  char *val;
  int ival,iftrue,casetrue,executed;
  char *pat;
  struct prmlist *prm;
  struct cmdlist *cmd;
  void *next;
};

static NHASH CmdTblHash, CpCmdTblHash;

int
eval_script(const char *script, int security)
{
  struct nshell *nshell;
  int security_save;

  nshell = newshell();
  if (nshell == NULL)
    return 1;

  security_save = get_security();
  set_security(security);
  ngraphenvironment(nshell);
  cmdexecute(nshell, script);
  set_security(security_save);
  delshell(nshell);

  return 0;
}

int
init_cmd_tbl(void)
{
  int i, r;

  CmdTblHash = nhash_new();
  if (CmdTblHash == NULL)
    return 1;

  CpCmdTblHash = nhash_new();
  if (CpCmdTblHash == NULL)
    return 1;

  for (i = 0; i < CMDNUM; i++) {
    r = nhash_set_ptr(CmdTblHash, cmdtable[i].name, cmdtable[i].proc);
    if (r) {
      goto Err;
    }
  }

  for (i = 1; i < CPCMDNUM; i++) {
    r = nhash_set_int(CpCmdTblHash, cpcmdtable[i], i);
    if (r) {
      goto Err;
    }
  }

  return 0;

 Err:
  nhash_free(CmdTblHash);
  nhash_free(CpCmdTblHash);

  return 1;
}

shell_proc
check_cmd(const char *name)
{
  shell_proc proc;
  int r;

  r = nhash_get_ptr(CmdTblHash, name, (void **) &proc);
  if (r)
    return NULL;

  return proc;
}

int
check_cpcmd(const char *name)
{
  int r, i;

  r = nhash_get_int(CpCmdTblHash, name, &i);

  if (r)
    i = -1;

  return i;
}

static void
prmfree(struct prmlist *prmroot)
{
  struct prmlist *prmcur;

  if (prmroot==NULL) return;
  prmcur=prmroot;
  while (prmcur!=NULL) {
    struct prmlist *prmdel;
    prmdel=prmcur;
    prmcur=prmcur->next;
    g_free(prmdel->str);
    g_free(prmdel);
  }
}

static void
cmdfree(struct cmdlist *cmdroot)
{
  struct cmdlist *cmdcur;

  cmdcur=cmdroot;
  while (cmdcur!=NULL) {
    struct cmdlist *cmddel;
    prmfree(cmdcur->prm);
    cmddel=cmdcur;
    cmdcur=cmdcur->next;
    g_free(cmddel);
  }
}

static void
cmdstackfree(struct cmdstack *stroot)
{
  struct cmdstack *stcur;

  stcur=stroot;
  while (stcur!=NULL) {
    struct cmdstack *stdel;
    stdel=stcur;
    stcur=stcur->next;
    prmfree(stdel->prm);
    g_free(stdel->pat);		/* hito (mem leak of pat) */
    g_free(stdel);
  }
}

static void *
cmdstackcat(struct cmdstack **stroot,int cmdno)
{
  struct cmdstack *stcur,*stnew;

  if ((stnew=g_malloc(sizeof(struct cmdstack)))==NULL) return NULL;
  stcur=*stroot;
  if (stcur==NULL) *stroot=stnew;
  else {
    while (stcur->next!=NULL) stcur=stcur->next;
    stcur->next=stnew;
  }
  stnew->next=NULL;
  stnew->prm=NULL;
  stnew->cmd=NULL;
  stnew->pat=NULL;		/* hito (mem leak of pat) */
  stnew->cmdno=cmdno;
  return stnew;
}

static struct cmdstack *
cmdstackgetpo(const struct cmdstack *stroot)
{
  const struct cmdstack *stcur,*stprev;

  stcur=stroot;
  stprev=NULL;
  while (stcur!=NULL) {
    stprev=stcur;
    stcur=stcur->next;
  }
  return (struct cmdstack *) stprev;
}

static int
cmdstackgetlast(const struct cmdstack *stroot)
{
  const struct cmdstack *stcur,*stprev;

  stcur=stroot;
  stprev=NULL;
  while (stcur!=NULL) {
    stprev=stcur;
    stcur=stcur->next;
  }
  if (stprev==NULL) return 0;
  else return stprev->cmdno;
}

static void
cmdstackrmlast(struct cmdstack **stroot)
{
  struct cmdstack *stcur,*stprev;

  stcur=*stroot;
  stprev=NULL;
  if (stcur==NULL) return;
  while (stcur->next!=NULL) {
    stprev=stcur;
    stcur=stcur->next;
  }
  if (stprev==NULL) *stroot=NULL;
  else stprev->next=NULL;
  prmfree(stcur->prm);
  g_free(stcur->pat);		/* hito (mem leak of pat) */
  g_free(stcur);
}

static struct vallist *
create_vallist(const char *name, const char *val)
{
  struct vallist *valnew;

  valnew = g_malloc(sizeof(* valnew));
  if (valnew == NULL)
    return NULL;

  valnew->name = g_strdup(name);
  if (valnew->name == NULL) {
    g_free(valnew);
    return NULL;
  }

  if (val) {
    valnew->val.str = g_strdup(val);
    if (valnew->val.str == NULL) {
      g_free(valnew->name);
      g_free(valnew);
      return NULL;
    }
  } else {
    valnew->val.str = NULL;
  }

  return valnew;
}

static void
free_vallist(struct vallist *val)
{
  if (val == NULL)
    return;

  g_free(val->name);
  if (val->func)
    cmdfree(val->val.cmd);
  else
    g_free(val->val.str);
  g_free(val);
}

char *
addval(struct nshell *nshell,const char *name,const char *val)
/* addval() returns NULL on error */
{
  struct vallist *valnew, *valcur;
  int hkey;

  valnew = create_vallist(name, val);
  if (valnew == NULL)
    return NULL;

  valnew->func = FALSE;
  valnew->arg = FALSE;

  hkey = nhash_hkey(name);
  nhash_get_ptr_with_hkey(nshell->valroot, name, hkey, (void **) &valcur);
  if (valcur) {
    free_vallist(valcur);
  }

  nhash_set_ptr_with_hkey(nshell->valroot, valnew->name, hkey, valnew);

  return valnew->name;
}

static char *
saveval(struct nshell *nshell,const char *name,const char *val, struct vallist **newvalroot)
/* saveval() returns NULL on error */
{
  struct vallist *valnew, *valcur;
  int hkey;

  valnew = create_vallist(name, val);
  if (valnew == NULL)
    return NULL;

  valnew->func = FALSE;
  valnew->arg = TRUE;

  hkey = nhash_hkey(name);
  nhash_get_ptr_with_hkey(nshell->valroot, name, hkey, (void **) &valcur);

  if (valcur) {
    valcur->next = NULL;
    if (*newvalroot == NULL) {
      *newvalroot = valcur;
    } else {
      (*newvalroot)->next=valcur;
    }
  }

  nhash_set_ptr_with_hkey(nshell->valroot, name, hkey, valnew);

  return valnew->name;
}

static int
delete_save_val(struct nhash *hash, void *data)
{
  struct vallist *val;
  struct nshell *nshell;

  val = (struct vallist *) hash->val.p;
  nshell = (struct nshell *) data;

  if (val->arg) {
    nhash_del(nshell->valroot, val->name);
    free_vallist(val);
  }

  return 0;
}

static void
restoreval(struct nshell *nshell,struct vallist *newvalroot)
/* restoreval() returns NULL on error */
{
  struct vallist *valcur,*valnext, *valcur2;

  nhash_each(nshell->valroot, delete_save_val, nshell);

  valcur = newvalroot;
  while (valcur) {
    int hk;
    valnext = valcur->next;
    hk = nhash_hkey(valcur->name);
    nhash_get_ptr_with_hkey(nshell->valroot, valcur->name, hk, (void **) &valcur2);

    if (valcur2) {
      free_vallist(valcur);
    } else {
      nhash_set_ptr_with_hkey(nshell->valroot, valcur->name, hk, (void *) valcur);
    }
    valcur = valnext;
  }
}

const char *
addexp(struct nshell *nshell, const char *name)
/* addexp() returns NULL on error */
{
  if (nhash_set_int(nshell->exproot, name, TRUE))
    return NULL;

  return name;
}

int
delval(struct nshell *nshell,const char *name)
{
  struct vallist *val;
  int r, hkey;

  hkey = nhash_hkey(name);
  r = nhash_get_ptr_with_hkey(nshell->valroot, name, hkey, (void **) &val);
  if (r == 0) {
    free_vallist(val);
    nhash_del_with_hkey(nshell->valroot, name, hkey);
    return TRUE;
  }

  return FALSE;
}

char *
getval(struct nshell *nshell,const char *name)
{
  struct vallist *val;

  nhash_get_ptr(nshell->valroot, name, (void **) &val);
  if (val && ! val->func) {
    return val->val.str;
  }
  return NULL;
}

static int
getexp(struct nshell *nshell,const char *name)
{
  int i, r;

  r = nhash_get_int(nshell->exproot, name, &i);
  return ! r;
}

static char *
newfunc(struct nshell *nshell,const char *name)
/* newfunc() returns NULL on error */
{
  struct vallist *valnew, *valcur;
  int hkey;

  valnew = create_vallist(name, NULL);
  if (valnew == NULL)
    return NULL;

  valnew->func = TRUE;
  valnew->arg = FALSE;

  hkey = nhash_hkey(name);
  nhash_get_ptr_with_hkey(nshell->valroot, name, hkey, (void **) &valcur);
  if (valcur) {
    free_vallist(valcur);
  }

  nhash_set_ptr_with_hkey(nshell->valroot, valnew->name, hkey, valnew);

  return valnew->name;
}

static char *
addfunc(struct nshell *nshell,char *name,struct cmdlist *val)
/* addfunc() returns NULL on error */
{
  struct vallist *valcur;
  struct cmdlist *cmdcur,*cmdprev,*cmdnew;
  struct prmlist *prmcur,*prmprev,*prmnew;
  char *snew;

  nhash_get_ptr(nshell->valroot, name, (void **) &valcur);
  if (valcur == NULL) {
    return NULL;
  }

  if (! valcur->func) {
    return NULL;
  }

  cmdcur = valcur->val.cmd;
  cmdprev = NULL;
  while (cmdcur) {
    cmdprev = cmdcur;
    cmdcur = cmdcur->next;
  }

  cmdnew = g_malloc0(sizeof(* cmdnew));
  if (cmdnew == NULL) {
    delval(nshell, name);
    return NULL;
  }

  if (cmdprev == NULL) {
    valcur->val.cmd = cmdnew;
  } else {
    cmdprev->next = cmdnew;
  }

  *cmdnew = *val;
  cmdnew->prm = NULL;
  cmdnew->next = NULL;
  prmcur = val->prm;
  prmprev = NULL;

  while (prmcur) {
    prmnew = g_malloc(sizeof(* prmnew));
    if (prmnew == NULL) {
      delval(nshell, name);
      return NULL;
    }
    if (prmprev == NULL) {
      cmdnew->prm=prmnew;
    } else {
      prmprev->next=prmnew;
    }
    *prmnew = *prmcur;
    prmnew->next = NULL;
    if (prmcur->str) {
      snew = g_strdup(prmcur->str);
      if (snew == NULL) {
	delval(nshell, name);
	return NULL;
      }
      prmnew->str = snew;
    }
    prmprev = prmnew;
    prmcur = prmcur->next;
  }

  return valcur->name;
}

struct cmdlist *
getfunc(struct nshell *nshell,const char *name)
{
  struct vallist *val;

  nhash_get_ptr(nshell->valroot, name, (void **) &val);
  if (val && val->func) {
    return val->val.cmd;
  }
  return FALSE;
}

int
is_dq_special(int ch)
{
  switch (ch) {
  case '"':
  case '\\':
  case '`':
  case '$':
  case '\0': /* for line continuation */
    return TRUE;
  }
  return FALSE;
}

static int
check_quote(int quote, int ch)
{
  return (!quote || ((quote == '"') && is_dq_special(ch)));
}

static int
check_quote_bquote(int quote, int bquote, int ch)
{
  if (!quote && !bquote) return TRUE;
  if (quote == '"' || bquote) return is_dq_special(ch);
  return FALSE;
}

struct matching_delimiter_status {
  int depth;
  int in_squote;
  int in_dquote;
};

static int
find_matching_delimiter(const char *po, char lp, char rp, struct matching_delimiter_status *status)
{
  int i;
  struct matching_delimiter_status st;
  st.depth = 1; // 開始時の '{' を含むため 1 からスタート
  st.in_squote = 0;
  st.in_dquote = 0;

  if (status){
    st = *status;
  }
  for (i = 0; po[i] != '\0'; i++) {
    // skip escaped character
    if (!st.in_squote && po[i] == '\\' && po[i + 1] != '\0') {
      i++;
      continue;
    }

    // check quote
    if (!st.in_dquote && po[i] == '\'') {
      st.in_squote = !st.in_squote;
      continue;
    }
    if (!st.in_squote && po[i] == '"') {
      st.in_dquote = !st.in_dquote;
      continue;
    }

    if (st.in_squote || st.in_dquote) continue;
    // skip {...}
    if (lp != '{' && po[i] == '$' && po[i + 1] == '{') {
      int brace_end = find_matching_brace(po + i + 2);
      if (brace_end >= 0) {
	i += brace_end + 2;
	continue;
      }
    }
    // skip lp...rp
    if (po[i] == lp) {
      st.depth++;
    } else if (po[i] == rp) {
      st.depth--;
      if (st.depth == 0) {
	if (status){
	  *status = st;
	}
	return i; // Returns the position where the overall nesting level reaches 0 (i.e., the outermost rp)
      }
    }
  }

  if (status) {
    *status = st;
    return i;
  }
  return -1;
}

static int
find_matching_brace(const char *po)
{
  return find_matching_delimiter(po, '{', '}', NULL);
}

static int
find_matching_parenthesis(const char *po)
{
  return find_matching_delimiter(po, '(', ')', NULL);
}

static int
find_matching_parenthesis_full(const char *po, struct matching_delimiter_status *status)
{
  return find_matching_delimiter(po, '(', ')', status);
}

struct quote {
  int quote, bquote, escape;
  struct matching_delimiter_status paren;
};

#define check_quote_or_escape(q) ((q)->quote || (q)->bquote || (q)->paren.depth || (q)->escape)

static char *
gettok(char **s,int *len,struct quote *quote,int *cend)
{
  int i;
  char *po,*spo;
  int modifier_end;

  *len = 0;
  if (*s==NULL) return NULL;
  *cend='\0';
  quote->escape=FALSE;
  po=*s;

  /* remove branck */
  for (i=0;(po[i]!='\0') && !quote->quote && (strchr(" \t",po[i])!=NULL);i++);
  /* token ends */
  if ((po[i]=='\0') || (!quote->quote && (po[i]=='#'))) {
    *len=0;
    return NULL;
  }
  spo=po+i;
  if (!quote->quote && !quote->bquote && !quote->paren.depth) {
    /* check speecial character */
    if (strchr(";&|<>()",po[i])!=NULL) {
      if ((po[i]=='&') && (po[i+1]=='&')) {
	i++;
      } else if ((po[i]=='|') && (po[i+1]=='|')) {
	i++;
      } else if (strchr(";&)",po[i])!=NULL) {
	*cend=po[i];
      } else if ((strchr("<>",po[i])!=NULL) && (po[i]==po[i+1])) {
	i++;
	if (po[i] == '<' && po[i + 1] == '-') {
	  i++;
	}
      }
      if ((po[i]==';') && (po[i]==po[i+1])) i++;
      *s+=(i+1);
      *len=*s-spo;
      return spo;
    }
  }

  if (quote->paren.depth) {
    modifier_end = find_matching_parenthesis_full(po + i, &quote->paren);
    i += modifier_end + ((quote->paren.depth) ? 0 : 1);
  }
  for (;(po[i]!='\0') &&
       (check_quote_or_escape(quote) || (strchr(";&|<> \t()",po[i])==NULL));
        i++) {
    /* check escapse */
    if (quote->escape) quote->escape=FALSE;
    else if (po[i]=='\\') {
      if (check_quote_bquote(quote->quote, quote->bquote, po[i + 1])) quote->escape=TRUE;
    /* check back quote */
    } else if (quote->bquote) {
      if (po[i]=='`') quote->bquote='\0';
    } else if ((po[i]=='`') && (quote->quote!='\'')) quote->bquote='`';
    /* check quotation */
    else if ((quote->quote=='"') || (quote->quote=='\'')) {
      if (po[i]==quote->quote) quote->quote='\0';
    } else if (po[i]=='\'' || po[i]=='"') quote->quote=po[i];
    /* check brace (when not in quotes) */
    if (quote->quote != '\'' && po[i] == '$' && po[i+1] == '{') {
      modifier_end = find_matching_brace(po + i + 2);
      if (modifier_end >= 0) {
        i += modifier_end + 2;
      }
    }
    if (quote->quote != '\'' && po[i] == '$' && po[i+1] == '(') {
      quote->paren.depth++;
      modifier_end = find_matching_parenthesis_full(po + i + 2, &quote->paren);
      i += modifier_end + ((quote->paren.depth) ? 1 : 2);
    }
  }

  if (quote->escape) i--;
  *s+=i;
  *len=*s-spo;
  return spo;
}

static char *
getcmdline_fetch_from_str(const char *str, int *istr, int *err, struct cmdlist *cmdroot, struct cmdlist *cmd)
{
  char *tok = NULL;
  int i;
  if (str[*istr]=='\0') {
    if ((cmd!=NULL) || (cmdroot!=NULL)) {
      sherror(ERRUEXPEOF);
      *err=-2;
    } else {
      *err=1;
    }
    return NULL;
  }
  for (i=*istr;(str[i]!='\0') && (str[i]!='\n');i++);
  if ((tok=g_malloc(i-*istr+1))==NULL) {
    return NULL;
  }
  n_strncpy(tok,str+*istr,i-*istr);
  if (str[i]=='\n') {
    *istr=i+1;
  } else {
    *istr=i;
  }
  return tok;
}

static int
getcmdline_fetch_from_tty(struct nshell *nshell, int *eofcount, int *ch, int *err)
{
  char *ignoreeof, *endptr;
  int eofnum;
  (*eofcount)++;
  ignoreeof = getval(nshell,"IGNOREEOF");
  if (ignoreeof == NULL) {
    eofnum=0;
  } else {
    if (ignoreeof[0] == '\0') {
      eofnum = 10;
    } else {
      eofnum = strtol(ignoreeof,&endptr,10);
      if (endptr[0] != '\0')
	eofnum = 10;
    }
  }
  if (*eofcount > eofnum) {
    *err=1;
    putconsole("exit");
    nshell->quit=TRUE;
    return -1;
  } else {
    sherror(ERREOF);
    *ch='\0';
  }
  return 0;
}

static void
getcmdline_show_prompt(struct nshell *nshell, struct cmdlist *cmdroot, struct cmdlist *cmd)
{
  char *prompt;
  if (cmd == NULL && cmdroot == NULL) {
    prompt = getval(nshell, "PS1");
#ifdef HAVE_READLINE_READLINE_H
    MultiLine = FALSE;
#endif
  } else {
    prompt = getval(nshell, "PS2");
#ifdef HAVE_READLINE_READLINE_H
    MultiLine = TRUE;
#endif
  }
#ifdef HAVE_READLINE_READLINE_H
  Prompt = prompt;
#else
  if (prompt!=NULL) printfconsole("%.256s",prompt);
#endif
}

static char *
getcmdline_fetch_from_stdin(struct nshell *nshell, struct cmdlist *cmdroot, struct cmdlist *cmd, int *err)
{
  GString *tok = NULL;
  int ch, eofcount = 0;
  if ((tok = g_string_new(NULL))==NULL) return NULL;
  if (nisatty(nshell->fd)) {
    getcmdline_show_prompt(nshell, cmdroot, cmd);
  }
  do {
    ch=shget(nshell);
    if (ch==EOF) {
      if (tok->len) {
	if (!nisatty(nshell->fd)) break;
	else printfconsole("%c",(char )0x07);
      } else {
	if ((cmd!=NULL) || (cmdroot!=NULL)) {
	  sherror(ERRUEXPEOF);
	  *err=-2;
	  g_string_free(tok, TRUE);
	  return NULL;
	}
	if (!nisatty(nshell->fd)) {
	  *err=1;
	  g_string_free(tok, TRUE);
	  return NULL;
	} else {
	  if (getcmdline_fetch_from_tty(nshell, &eofcount, &ch, err) < 0) {
	    g_string_free(tok, TRUE);
	    return NULL;
	  }
	}
      }
    } else {
      eofcount=0;
      if (ch=='\n') {
	ch='\0';
      } else {
	g_string_append_c(tok, ch);
      }
    }
  } while (ch!='\0');
  return g_string_free(tok, FALSE);
}

static char *
getcmdline_fetch_input(struct nshell *nshell, struct cmdlist *cmdroot, struct cmdlist *cmd, const char *str, int *istr, int *err)
{
  if (str==NULL) {
    return getcmdline_fetch_from_stdin(nshell, cmdroot, cmd, err);
  }
  return getcmdline_fetch_from_str(str, istr, err, cmdroot, cmd);
}

static char *
getcmdline_validate_utf8(char *tok)
{
  if (! g_utf8_validate(tok, -1, NULL)) {
    char *tmp;

    tmp = g_locale_to_utf8(tok, -1, NULL, NULL, NULL);
    if (tmp) {
      g_free(tok);
      tok = tmp;
    }
  }
  return tok;
}

#if 0
/* for debug */
static void
show_prm(struct prmlist *prmcur, int i)
{
  struct prmlist *prm;
  char indent[] = "                       ";
  indent[i] = '\0';
  for (prm = prmcur; prm; prm = prm->next) {
    printfstderr ("%s%s (%d)\n", indent, prm->str, prm->prmno);
  }
}

static void
show_cmd(struct cmdlist *cmdcur)
{
  struct cmdlist *cmd;
  char indent[] = "                       ";
  int i = 0;
  for (cmd = cmdcur; cmd; cmd = cmd->next) {
    indent[i] = '\0';
    printfstderr ("%scmdno=%d, and_or = %c\n", indent, cmd->cmdno, cmd->and_or);
    indent[i] = ' ';
    i++;
    show_prm(cmd->prm, i);
  }
}
#endif

static int
getcmdline_parse_tokens(char *tok2, struct cmdlist **cmdroot, struct cmdlist **pcmdcur, struct prmlist **pprmcur, struct quote *quote, struct quote *quote2, int *cend)
{
  struct cmdlist *cmdcur = *pcmdcur;
  struct prmlist *prmcur = *pprmcur, *prmnew;
  char *spo,*po;
  int l;
  do {
    int len;

    spo=gettok(&tok2,&len,quote,cend);
    if (check_quote_or_escape(quote2)) {
      if (prmcur == NULL || prmcur->str == NULL) {
        return -1;
      }
      l=strlen(prmcur->str);
      if (quote2->quote || quote2->bquote || quote2->paren.depth) l++;
      if ((po=g_malloc(len+l+1))==NULL) return -1;
      strcpy(po,prmcur->str);
      if (quote2->quote || quote2->bquote || quote2->paren.depth) {
	if (quote2->escape) {
	  l--;
	} else {
	  po[l-1] = '\n';
	}
      }
      if (spo) {
	n_strncpy(po + l, spo, len);
      } else {
	po[l] = '\0';
      }
      g_free(prmcur->str);
      prmcur->str=po;
    } else if (spo!=NULL) {
      if (*cmdroot==NULL) {
	if ((cmdcur=g_malloc0(sizeof(struct cmdlist)))==NULL) return -1;
	*cmdroot=cmdcur;
	cmdcur->next=NULL;
	cmdcur->prm=NULL;
      }
      if ((prmnew=g_malloc(sizeof(struct prmlist)))==NULL) return -1;
      if (cmdcur->prm==NULL) cmdcur->prm=prmnew;
      else prmcur->next=prmnew;
      prmcur=prmnew;
      prmcur->next=NULL;
      if ((prmcur->str=g_malloc(len+1))==NULL) return -1;
      n_strncpy(prmcur->str,spo,len);
    }
    if (*cend) {
      if ((cmdcur->next=g_malloc0(sizeof(struct cmdlist)))==NULL)
	return -1;
      cmdcur=cmdcur->next;
      cmdcur->next=NULL;
      cmdcur->prm=NULL;
    }
    *quote2=*quote;
  } while ((spo!=NULL) && !check_quote_or_escape(quote));
  *pcmdcur = cmdcur;
  *pprmcur = prmcur;
  return 0;
}

static int
getcmdline(struct nshell *nshell,
	   struct cmdlist **rcmdroot,struct cmdlist *cmd,
	   const char *str,int *istr)
/* getcmdline() returns
     -2: unexpected eof detected
     -1: fatal error
      0: noerror
      1: eof detected */
{
  struct cmdlist *cmdroot,*cmdcur;
  struct prmlist *prmcur;
  struct quote quote, quote2;
  char *tok;
  int err;
  int cend;

  err=-1;
  quote.escape=FALSE;
  quote.quote=quote.bquote='\0';
  quote.paren.depth = 0;
  quote.paren.in_squote = 0;
  quote.paren.in_dquote = 0;
  quote2 = quote;
  cend='\0';
  cmdroot=NULL;
  cmdcur=NULL;
  prmcur=NULL;
  tok=NULL;
  do {
    g_free(tok);
    tok = getcmdline_fetch_input(nshell, cmdroot, cmd, str, istr, &err);
    if (tok == NULL) goto errexit;

    tok = getcmdline_validate_utf8(tok);
    if (tok == NULL) goto errexit;

    if (getcmdline_parse_tokens(tok, &cmdroot, &cmdcur, &prmcur, &quote, &quote2, &cend) < 0) goto errexit;
  } while (check_quote_or_escape(&quote) || (cmdroot==NULL));
  *rcmdroot=cmdroot;
  g_free(tok);
  return 0;

errexit:
  cmdfree(cmdroot);
  g_free(tok);
  *rcmdroot=NULL;
  return err;
}

/**
 * @brief Escapes special characters and handles IFS substitution for string quoting.
 *
 * @param nshell Pointer to the shell structure.
 * @param s The input string to process.
 * @param quote The current quoting state context.
 * @return char* A newly allocated string with quotes and escapes applied, or NULL on failure.
 */
static char *
quotation(struct nshell *nshell,const char *s,int quote)
{
  int i,j,num;
  char *snew,*ifs;

  ifs=getval(nshell,"IFS");
  num=strlen(s);
  if ((snew=g_malloc(num*2+1))==NULL) return NULL;
  j=0;
  for (i=0;s[i]!='\0';i++) {
    if ((quote!='"') && (ifs!=NULL) && (ifs[0]!='\0')
    && (strchr(ifs,s[i])!=NULL)) snew[j++]=(char )0x01;
    else {
      if (strchr("\"\\'$",s[i])) snew[j++]=(char )0x02; /* escape for fnexpand */
      snew[j++]=s[i];
    }
  }
  snew[j]='\0';
  return snew;
}

/**
 * @brief Removes quotes, handles escapes, and unescapes special control characters from a string.
 *
 * @param s The input string to process.
 * @param quoted Pointer to an integer set to TRUE if quotes were found, FALSE otherwise. can be NULL.
 * @return char* A newly allocated string with quotes removed, or NULL on failure.
 */
static char *
unquotation(char *s,int *quoted)
{
  int escape,quote,i,j;
  char *snew,*po;

  if ((snew=g_malloc(strlen(s)+1))==NULL) return NULL;
  if (quoted) *quoted=FALSE;
  po=s;
  escape=FALSE;
  quote='\0';

  j=0;
  for (i=0;po[i]!='\0';i++) {
    if (escape) {
      escape=FALSE;
      snew[j++]=po[i];
    } else if (po[i]=='\\') {
      if (check_quote(quote, po[i+1])) {
	escape=TRUE;
	if (quoted) *quoted=TRUE;		/* for Backslash-escaped here-document delimiter */
      } else snew[j++]=po[i];
    } else if (po[i]==(char )0x02) escape=TRUE;
    else if (po[i]==(char )0x01) snew[j++]=' ';
    else if ((quote=='"') || (quote=='\'')) {
      if (po[i]==quote) quote='\0';
      else snew[j++]=po[i];
    } else if (po[i]=='\'' || po[i]=='"') {
      quote=po[i];
      if (quoted)*quoted=TRUE;
    } else snew[j++]=po[i];
  }

  snew[j]='\0';
  return snew;
}

/**
 * Expands wildcard characters (globbing) and handles quotes/escapes
 * in a shell argument string.
 *
 * @param nshell Pointer to the shell context.
 * @param str    The target string to be expanded.
 * @return       The expanded string, or NULL on failure.
 */
static char *
fnexpand(struct nshell *nshell,char *str)
{
  int escape,str_expand,str_noexpand,quote,i,j,len,num;
  int has_item, quoted_empty;
  char *po;
  GString *s,*s2;
  char **namelist;

  po=str;
  escape=str_expand=str_noexpand=FALSE;
  has_item=quoted_empty=FALSE;
  quote='\0';
  s = g_string_new(NULL);
  s2 = g_string_new(NULL);
  len=strlen(po);
  for (i=0;i<=len;i++) {
    if (escape && (po[i]!='\0')) {
      escape=FALSE;
      has_item=TRUE;
      g_string_append_c(s,po[i]);
      if (strchr("*?[",po[i])!=NULL) str_noexpand=TRUE;
      continue;
    }
    switch (po[i]) {
    case '\\':
      if (check_quote(quote, po[i+1])) {
	escape=TRUE;
      } else {
        has_item=TRUE;
        g_string_append_c(s,po[i]);
      }
      break;
    case 0x02:
      escape=TRUE;
      has_item=TRUE;
      break;
    case 0x01:
    case '\0':
      if (s->len || has_item || quoted_empty || (po[i]==(char )0x01)) {
#if HAVE_READLINE_READLINE_H
	if (s->str[0] == '~') {
	  char *tilde = tilde_expand(s->str);
	  if (tilde) {
	    changefilename(tilde);
	    g_string_truncate(s, 0);
	    g_string_append(s, tilde);
	    free(tilde);
	  }
	}
#endif
        if (!nshell->optionf && str_expand && !str_noexpand && s->len) {
          if ((num=nglob(s->str,&namelist))==-1) goto errexit;
          for (j=0;j<num;j++) {
            g_string_append(s2, (char *)(namelist[j]));
            g_string_append_c(s2, (char )0x01);
          }
          arg_del(namelist);
        } else {
          g_string_append(s2, s->str);
          g_string_append_c(s2, (char )0x01);
        }
      }
      str_expand=str_noexpand=FALSE;
      has_item=quoted_empty=FALSE;
      g_string_truncate(s, 0);
      break;
    case '\'':
    case '"':
      if (po[i]==quote) {
        if (s->len == 0 && !has_item) quoted_empty=TRUE;
        quote='\0';
        break;
      }
      if (! quote) {
        quote=po[i];
      } else {
        g_string_append_c(s,po[i]);
      }
      has_item=TRUE;
      break;
    default:
      has_item=TRUE;
      g_string_append_c(s,po[i]);
      if (strchr("*?[",po[i])!=NULL) {
        if (quote) str_noexpand=TRUE;
        else str_expand=TRUE;
      }
    }
  }

  g_string_free(s, TRUE);
  g_free(po);
  len = s2->len;
  if ((len != 0) && (s2->str[len-1] == (char )0x01)) g_string_truncate(s2, len-1);
  return g_string_free(s2, FALSE);

errexit:
  g_string_free(s, TRUE);
  g_free(po);
  g_string_free(s2, TRUE);
  return NULL;
}

static int
wordsplit(struct prmlist *prmcur)
{
  int i,num;
  char *po;
  struct prmlist *prmnew;
  GString*s;

  num=0;
  po=prmcur->str;
  if (po==NULL) return 1;
  if ((s=g_string_new(NULL))==NULL) return -1;
  for (i=0;po[i]!='\0';i++) {
    if (po[i]==(char )0x02) {
      i++;
      g_string_append_c(s, po[i]);
    } else if (po[i]==(char )0x01) {
      prmcur->str = g_string_free(s, FALSE);
      if ((s=g_string_new(NULL))==NULL) goto errexit;
      if ((prmnew=g_malloc(sizeof(struct prmlist)))==NULL) goto errexit;
      prmnew->str=NULL;
      prmnew->next=prmcur->next;
      prmnew->prmno=prmcur->prmno;
      prmcur->next=prmnew;
      prmcur=prmnew;
      num++;
    } else g_string_append_c(s, po[i]);
  }
  prmcur->str=g_string_free(s, FALSE);
  num++;
  g_free(po);
  return num;

errexit:
  g_string_free(s, TRUE);
  g_free(po);
  return -1;
}

static char *
wordunsplit(char *str)
{
  int i,j;
  char *po;

  po=str;
  j=0;
  for (i=0;po[i]!='\0';i++)
    if (po[i]==(char )0x01) po[j++]=' ';
    else if (po[i]!=(char )0x02) po[j++]=po[i];
  po[j]='\0';
  return po;
}

struct expand_context {
  int *quote, quote2;
  int *bquote, bquote2;
  int escape;
  int force_quote;
  GString *cmd_buf;			/* command substitution */
  GString *param_buf;			/* parameter expansion */
  char *name, *val, valf, valf2;
  GString *s;
  int skip_next_dquote;
};

#define CHECK_FORCE_QUOTE(cx) ((*(cx)->quote == '\0' && (cx)->force_quote) ? '"' : *(cx)->quote)

static int
append_quoted(struct nshell *nshell, const char *str, struct expand_context *cx)
{
  char *c1;
  int quote = CHECK_FORCE_QUOTE(cx);
  c1 = quotation(nshell, str, quote);
  if (c1 == NULL) return -1;

  g_string_append(cx->s, c1);
  g_free(c1);
  return 0;
}

static struct prmlist *
prmlist_dup(struct prmlist *prmroot)
{
  struct prmlist *prmnew;
  if (prmroot == NULL) return NULL;
  prmnew = g_malloc0(sizeof(*prmnew));
  *prmnew = *prmroot;
  if (prmroot->str) prmnew->str = g_strdup(prmroot->str);
  prmnew->next = prmlist_dup(prmroot->next);
  return prmnew;
}

static struct cmdlist *
cmdlist_dup(struct cmdlist *cmdroot)
{
  struct cmdlist *cmdnew;
  if (cmdroot == NULL) return NULL;
  cmdnew = g_malloc0(sizeof(*cmdnew));
  *cmdnew = *cmdroot;
  if (cmdroot->pipefile) cmdnew->pipefile = g_strdup(cmdroot->pipefile);
  if (cmdroot->prm) cmdnew->prm = prmlist_dup(cmdroot->prm);
  cmdnew->done = NULL;
  cmdnew->next = cmdlist_dup(cmdroot->next);
  return cmdnew;
}

static int
copy_func(struct nshell *nshell, struct nhash *h, struct vallist *val)
{
  struct vallist *new_val;

  if (newfunc(nshell, h->key) == NULL) return -1;
  if (nhash_get_ptr(nshell->valroot, h->key, (void **) &new_val)) return -1;
  if (new_val == NULL) return -1;

  new_val->val.cmd = cmdlist_dup(val->val.cmd);

  return 0;
}

static int
copy_val(struct nhash *h, void *data)
{
  struct vallist *val;
  struct nshell *nshell = data;

  val = (struct vallist *) h->val.p;
  if (val == NULL) return 0;
  if (val->func) {
    return copy_func(nshell, h, val);
  }
  return addval(nshell, h->key, val->val.str) == NULL;
}

static int
copy_exp(struct nhash *h, void *data)
{
  struct nshell *nshell = data;
  return addexp(nshell, h->key) == NULL;
}

static int
execute_sub_shell(struct nshell *parent, const char *script)
{
  struct nshell *nshell;
  int rval;

  nshell = newshell_raw();
  if (nshell == NULL)
    return -1;

  char *cwd = ngetcwd();
  if (cwd == NULL) {
    delshell(nshell);
    return -1;
  }
  if (nhash_each(parent->valroot, copy_val, nshell)) {
    delshell(nshell);
    g_free(cwd);
    return -1;
  }
  if (nhash_each(parent->exproot, copy_exp, nshell)) {
    delshell(nshell);
    g_free(cwd);
    return -1;
  }
  nshell->argc = parent->argc;
  if (parent->argv) {
    GStrvBuilder *svb = g_strv_builder_new();
    g_strv_builder_addv(svb, (const char **) parent->argv);
    nshell->argv = g_strv_builder_unref_to_strv(svb);
  }
  nshell->options = parent->options;
  nshell->optionf = parent->optionf;
  nshell->optione = parent->optione;
  nshell->optionv = parent->optionv;
  nshell->optionx = parent->optionx;

  rval = cmdexecute(nshell, script);
  parent->status = nshell->status;
  delshell(nshell);
  if (nchdir(cwd)) rval = -1;
  g_free(cwd);

  return rval;
}

#define LF_TO_SPACE 0

static int
expand_command(struct nshell *nshell, struct expand_context *cx, const char *cmd)
{
  /* command substitution */
  int sout, sout2, rcode, byte, n, j, ret = -1;
  char *tmpfil;
  GString *buf = NULL;
  // if ((sys=getobject("system"))==NULL) return -1; /* fix-me: assigned value of the variable "sys" is never used */
  sout = n_mkstemp(getval(nshell,"TMPDIR"), TEMPPFX, &tmpfil);
  if (sout < 0) return -1;
  sout2=nredirect(1,sout);
  rcode=execute_sub_shell(nshell, cmd);
  if ((rcode!=0) && (rcode!=1)) goto errexit;
  if ((buf=g_string_new(NULL))==NULL) goto errexit;

  nlseek(stdoutfd(),0L,SEEK_SET);
  while ((byte=nread(stdoutfd(),writebuf,WRITEBUFSIZE-1))>0) {
    writebuf[byte]='\0';
    for (int i = 0; i < byte - 1; i++) {
      /* ignored null byte in input */
      if (writebuf[i] == '\0') {
	int j;
	for (j = 0; writebuf[i + j] == '\0' && i + j < byte - 1; j++);
	memmove(writebuf + i, writebuf + i + j, byte - i - j);
	byte -= j;
	writebuf[byte]='\0';
      }
    }
    g_string_append(buf, writebuf);
  }
  nredirect2(1,sout2);
  sout2 = -1;
  if (byte==-1) goto errexit;
  n = buf->len;
#if LF_TO_SPACE
  for (int u = 0; u < n; u++) {
    if (buf->str[u] == '\n') {
      buf->str[u] = ' ';
    }
  }
  for (j=n-1;(j>=0) && (buf->str[j]==' ');j--);
#else
  for (j=n-1;(j>=0) && (buf->str[j]=='\n');j--);
#endif
  g_string_truncate(buf, j+1);
  if (append_quoted(nshell, buf->str, cx) < 0) goto errexit;
  ret = 0;

 errexit:
  if (sout2 >= 0) nredirect2(1,sout2);
  g_unlink(tmpfil);
  g_free(tmpfil);
  if (buf) g_string_free(buf, TRUE);
  return ret;
}

static int
expand_arithmetic (struct nshell *nshell, struct expand_context *cx, char *str, int len)
{
  int quote, bquote;

  if (str[len - 1] != ')') return -1;
  str[len - 1] = '\0';

  quote='\0';
  bquote='\0';
  char *eq_str = expand(nshell, str + 1, &quote, &bquote, FALSE, FALSE);
  if (eq_str == NULL) {
    sherror(ERRMEMORY);
    return -1;
  }
  if (quote || bquote) {
    g_free(eq_str);
    sherror(ERRUEXPEOF);
    return -1;
  }
  char *tmp = unquotation(eq_str, NULL);
  g_free (eq_str);
  if (tmp == NULL) {
    sherror(ERRMEMORY);
    return -1;
  }
  eq_str = tmp;

  ShellArithmeticContext ctx;
  shell_arithmetic_init(&ctx, eq_str, nshell);
  long long val = shell_arithmetic_eval(&ctx);
  g_free(eq_str);
  if (ctx.err) {
    return -1;
  }

  char result[INT_BUF_SIZE(val)];
  snprintf(result, sizeof(result), "%lld", val);
  if (append_quoted(nshell, result, cx) < 0) return -1 ;

  return 1;
}

static int
expand_dollar_paren (struct nshell *nshell, struct expand_context *cx, const char *po, int *index)
{
  int ret, i = *index;
  if (*cx->quote == '\'' || cx->param_buf != NULL || po[i] != '$' || po[i+1] != '(') return 0;

  int last = find_matching_parenthesis(po + i + 2);
  if (last < 0) {
    sherror(ERRBADSUB);
    return -1;
  }

  char *inner_script = g_strndup(po + i + 2, last);
  if (inner_script == NULL) return -1;

  if (po[i + 2] == '(') {
    ret = expand_arithmetic (nshell, cx, inner_script, last);
    g_free (inner_script);
    if (ret < 0) return -1;
    *index = i + 2 + last;
    return 1;
  }

  ret = expand_command(nshell, cx, inner_script);
  g_free(inner_script);
  if (ret < 0) return -1;

  *index = i + 2 + last;
  return 1;
}

#define g_string_get_string(s) ((s) ? (s)->str : NULL)

static void
add_cmd_ch(struct expand_context *cx, int ch)
{
  if (cx->cmd_buf!=NULL) {
    g_string_append_c(cx->cmd_buf, ch);
  } else {
    g_string_append_c(cx->s, ch);
  }
}

static int
expand_bquote (struct nshell *nshell, struct expand_context *cx, int ch)
{
  if (*cx->bquote) {
    if (ch=='`') {
      *cx->bquote='\0';
      if (cx->param_buf==NULL) {
	int ret = expand_command(nshell, cx, g_string_get_string(cx->cmd_buf));
	if (cx->cmd_buf) g_string_free(cx->cmd_buf, TRUE);
	cx->cmd_buf = NULL;
	if (ret < 0) return -1;
      }
    } else if (cx->param_buf==NULL) {
      add_cmd_ch(cx, ch);
    }
    return 1;
  } else if ((ch=='`') && (*cx->quote!='\'')) {
    *cx->bquote='`';
    if (cx->param_buf==NULL) {
      if ((cx->cmd_buf = g_string_new(NULL))==NULL) return -1;
    }
    return 1;
  }
  return 0;
}

static int
expand_escape(struct expand_context *cx, int ch, int chn)
{
  if (cx->escape) {
    if (cx->param_buf==NULL) add_cmd_ch(cx, ch);
    cx->escape=FALSE;
    return 1;
  }

  if (ch=='\\') {
    if (check_quote_bquote(*cx->quote, *cx->bquote, chn)) {
      cx->escape=TRUE;
      if ((cx->param_buf==NULL) && (cx->cmd_buf==NULL)) {
	g_string_append_c(cx->s, ch);
      }
    } else if (cx->param_buf==NULL) {
      add_cmd_ch(cx, ch);
    }
    return 1;
  }

  if (ch==(char )0x02) {
    cx->escape=TRUE;
    if ((cx->param_buf==NULL) && (cx->cmd_buf==NULL)) {
      g_string_append_c(cx->s, ch);
    }
    return 1;
  }

  return 0; // エスケープ関連ではない文字
}

static int
expand_object_replacement (struct nshell *nshell, struct expand_context *cx)
{
  char *tmp, *tmp2;
  struct narray *sarray;
  char **sdata;
  int snum;
  if ((tmp=unquotation(g_string_get_string(cx->param_buf),NULL))==NULL) return -1;
  if (cx->param_buf) g_string_free(cx->param_buf, TRUE);
  cx->param_buf=NULL;
  tmp2 = g_strdup_printf("%s:%s", cx->name, tmp);
  g_free(tmp);
  if (tmp2 == NULL) return -1;

  sarray=sgetobj(tmp2,FALSE,FALSE,FALSE);
  g_free(tmp2);
  sdata=arraydata(sarray);
  snum=arraynum(sarray);
  for (int j=0;j<snum;j++) {
    if (append_quoted(nshell, sdata[j], cx) < 0) {
      arrayfree2(sarray);
      return -1;
    }
  }
  arrayfree2(sarray);
  return 1;
}

static int
expand_modifier_default(struct nshell *nshell, struct expand_context *cx, char **str)
{
  char *c1 = NULL, *c2;
  if ((cx->val!=NULL) && ((cx->valf2!=':') || (cx->val[0]!='\0'))) {
    switch (cx->valf) {
    case '-':
    case '=':
    case '?':
      c1 = quotation(nshell,cx->val,cx->quote2);
      break;
    case '+':
      c1 = expand(nshell,g_string_get_string(cx->param_buf),&cx->quote2,&cx->bquote2,TRUE, FALSE);
      break;
    }
    *str = c1;
    return c1 ? 0 : -1;
  }

  *str = NULL;
  if (cx->valf == '+') {
    return 0;
  }

  c1 = expand(nshell,g_string_get_string(cx->param_buf),&cx->quote2,&cx->bquote2,TRUE, FALSE);
  if (c1 == NULL) {
    return -1;
  }

  switch (cx->valf) {
  case '=':
    if (cx->param_buf) g_string_free(cx->param_buf, TRUE);
    cx->param_buf = NULL;
    c2 = unquotation(c1,NULL);
    if (c2 == NULL) {
      g_free (c1);
      return -1;
    }
    cx->param_buf = g_string_new_take(c2);
    if (addval(nshell,cx->name, c2)==NULL) {
      g_free (c1);
      return -1;
    }
    break;
  case '?':
    printfstdout("%.256s: %.256s\n",cx->name,c1);
    g_free (c1);
    return -1;
    break;
  }
  *str = c1;
  return 0;
}

static char *
unquotation_escape(char *s)
{
  int escape,quote,i,j;
  char *snew,*po;

  snew = g_malloc(strlen(s) * 2 + 1);
  if (snew == NULL) return NULL;
  po = s;
  escape = FALSE;
  quote = '\0';

  j = 0;
  for (i = 0; po[i]; i++) {
    if (escape) {
      escape = FALSE;
      snew[j++] = po[i];
      continue;
    }
    switch (po[i]) {
    case '\\':
      if ((quote == '"') && po[i + 1] && po[i + 1] != '\\' && is_dq_special(po[i + 1])) {
	escape=TRUE;
	break;
      }
      if ((quote == '"') && (po[i + 1] == '\\')) {
	escape=TRUE;
      } else if (quote) {
	snew[j++] = '\\';
      }
      snew[j++] = po[i];
      break;
    case '[':
    case '*':
    case '?':
      if (quote) {
	snew[j++] = '\\';
      }
      snew[j++] = po[i];
      break;
    case 0x02:
      escape = TRUE;
      if ((quote == '"') && (po[i + 1] == '\\')) {
	snew[j++] = '\\';
      }
      break;
    case 0x01:
      snew[j++] = ' ';
      break;
    case '"':
    case '\'':
      if (quote == po[i]) {
	quote = '\0';
      } else if (quote == '\0') {
	quote = po[i];
      } else {
	snew[j++] = po[i];
      }
      break;
    default:
      snew[j++] = po[i];
    }
  }

  snew[j]='\0';
  return snew;
}

static int
expand_modifier_common (struct nshell *nshell, struct expand_context *cx, char **c1, char **c2)
{
  char *tmp;

  tmp = expand(nshell, g_string_get_string(cx->param_buf), &cx->quote2, &cx->bquote2, TRUE, FALSE);
  if (tmp == NULL) return -1;

  *c1 = unquotation_escape(tmp);
  g_free(tmp);
  if (*c1 == NULL) return -1;

  *c2 = g_strdup(cx->val);
  if (*c2 == NULL) {
    g_free(*c1);
    return -1;
  }

  return strlen(*c2);
}

static char *
expand_modifier_prefix (struct nshell *nshell, struct expand_context *cx)
{
  char *c1, *c2;
  int k, len;
  char ch;
  len = expand_modifier_common (nshell, cx, &c1, &c2);
  if (len < 0) return NULL;
  if (cx->valf2=='#') {
    for (k=len;k>=0;k--) {
      ch=c2[k];
      c2[k]='\0';
      if (wildmatch(c1,c2,0)) {
	c2[k]=ch;
	break;
      }
      c2[k]=ch;
    }
  } else {
    for (k = 0; k <= len; k++) {
      ch=c2[k];
      c2[k]='\0';
      if (wildmatch(c1,c2,0)) {
       c2[k]=ch;
       break;
      }
      c2[k]=ch;
    }
  }
  if (k < 0 || k > len) k = 0;
  g_free(c1);
  c1=quotation(nshell,c2+k,cx->quote2);
  g_free(c2);
  return c1;
}

static char *
expand_modifier_suffix (struct nshell *nshell, struct expand_context *cx)
{
  char *c1, *c2;
  int k, len;
  len = expand_modifier_common (nshell, cx, &c1, &c2);
  if (len < 0) return NULL;
  if (cx->valf2=='%') {
    for (k = 0; k <= len - 1; k++) {
      if (wildmatch(c1,c2+k,WILD_PATHNAME)) break;
    }
  } else {
    for (k=len;k>=0;k--) {
      if (wildmatch(c1,c2+k,WILD_PATHNAME)) break;
    }
  }
  if (k < 0 || k > len) k=len;
  c2[k]='\0';
  g_free(c1);
  c1=quotation(nshell,c2,cx->quote2);
  g_free(c2);
  return c1;
}

static int
expand_parameter_modifier(struct nshell *nshell, struct expand_context *cx)
{
  char *c1 = NULL;
  switch (cx->valf) {
  case 'o':
    return expand_object_replacement (nshell, cx);
    break;
  case '-':
  case '=':
  case '?':
  case '+':
    if (expand_modifier_default(nshell, cx, &c1) < 0) {
      return -1;
    }
    break;
  case '#':
  case '%':
    if (cx->val == NULL || cx->val[0] == '\0') {
      break;
    }
    if (cx->valf == '#') {
      c1 = expand_modifier_prefix (nshell, cx);
    } else {
      c1 = expand_modifier_suffix (nshell, cx);
    }
    if (c1 == NULL) {
      return -1;
    }
    break;
  }
  if (c1!=NULL) {
    g_string_append(cx->s, c1);
    g_free(c1);
  }
  *cx->quote=cx->quote2;
  *cx->bquote=cx->bquote2;
  if (cx->param_buf) g_string_free(cx->param_buf, TRUE);
  cx->param_buf=NULL;
  return 1;
}

static int
expand_positional_main(struct nshell *nshell, struct expand_context *cx, int num)
{
  if (num<nshell->argc) {
    if (append_quoted(nshell, (nshell->argv)[num], cx) < 0) return -1;
  }
  return 1;
}

static int
expand_positional(struct nshell *nshell, struct expand_context *cx, const char *po, int *index)
{
  int num, j;
  const int i = *index;
  for (j=i+1;(po[j]!='\0') && isdigit(po[j]);j++);
  g_free(cx->name);
  if ((cx->name=g_malloc(j-i))==NULL) return -1;
  n_strncpy(cx->name,po+i+1,j-i-1);
  num=atoi(cx->name);
  if (expand_positional_main(nshell, cx, num) < 0) return -1;
  *index=j-1;
  return 1;
}

static int
expand_special(struct nshell *nshell, struct expand_context *cx, const char *po, int *index)
{
  const int i = *index;
  switch (po[i+1]) {
  case '#':
    g_free(cx->name);
    cx->name = g_strdup_printf("%d",nshell->argc-1);
    break;
  case '?':
    g_free(cx->name);
    cx->name = g_strdup_printf("%d",nshell->status);
    break;
  case '$':
    g_free(cx->name);
    cx->name = g_strdup_printf("%d",getpid());
    break;
  }
  if (append_quoted(nshell, cx->name, cx) < 0) return -1;
  *index = i + 1;
  return 1;
}

static int
expand_all_args_main(struct nshell *nshell, struct expand_context *cx, int type)
{
  char ch;
  int j;
  cx->val=getval(nshell,"IFS");
  if (nshell->argc <= 1 && type == '@' && *cx->quote == '"') {
    if (cx->s->len > 0 && cx->s->str[cx->s->len - 1] == '"') {
      g_string_truncate(cx->s, cx->s->len - 1);
      cx->skip_next_dquote = TRUE;
    }
    return 1;
  }
  if (cx->val==NULL) ch='\0';
  else ch=cx->val[0];
  for (j=1;j<nshell->argc;j++) {
    if (append_quoted(nshell, (nshell->argv)[j], cx) < 0) return -1;
    if (j!=(nshell->argc-1)) {
      if ((*cx->quote=='"') && (type=='*')) {
	if (ch!='\0') {
	  if (is_dq_special(ch)) {
	    g_string_append_c(cx->s, '\\');
	  }
	  g_string_append_c(cx->s, ch);
	}
      } else {
	g_string_append_c(cx->s, (char )0x01);
      }
    }
  }
  return 1;
}

static int
expand_all_args(struct nshell *nshell, struct expand_context *cx, const char *po, int *index)
{
  const int i = *index;
  if (expand_all_args_main(nshell, cx, po[i + 1]) < 0) return -1;
  *index = i + 1;
  return 1;
}

static long
n_strlen(const char *str)
{
  long len;
  if (g_utf8_validate(str, -1, NULL)) {
    len = g_utf8_strlen (str, -1);
  } else {
    len = strlen (str);
  }
  return len;
}

static int
expand_braced_special(struct nshell *nshell, struct expand_context *cx, int vlen)
{
  int num, len;
  char *name, buf[INT_BUF_SIZE(len)], *endptr;

  name = cx->name;
  switch (name[0]) {
  case '@': case '*':
    if (! vlen) {
      return expand_all_args_main(nshell, cx, name[0]);
    }
    len = nshell->argc - 1;
    break;
  case '?':
    len = nshell->status;
    if (vlen) len = snprintf(buf, sizeof(buf), "%d", len);
    break;
  case '$':
    len = getpid();
    if (vlen) len = snprintf(buf, sizeof(buf), "%d", len);
    break;
  case '0': case '1': case '2': case '3': case '4':
  case '5': case '6': case '7': case '8': case '9':
    num = strtol(name, &endptr, 10);
    if (endptr[0]!='\0') {
      sherror2(ERRBADSUB, name);
      return -1;
    }
    if (! vlen) return expand_positional_main(nshell, cx, num);
    if (num >= nshell->argc) {
      len = 0;
    } else {
      len = n_strlen(nshell->argv[num]);
    }
    break;
  default:
    return 0;
  }

  snprintf (buf, sizeof(buf), "%d", len);
  if (append_quoted(nshell, buf, cx) < 0) return -1;

  return 1;
}

static int
expand_braced_simple(struct nshell *nshell, struct expand_context *cx, const char *po, int j, int *index, int vlen)
{
  const int i = *index;
  int ofst = vlen ? 3 : 2;
  int ret;
  char *c1 = NULL;
  int quote;
  g_free(cx->name);
  if ((cx->name=g_malloc(j-i-1))==NULL) return -1;
  n_strncpy(cx->name, po + i + ofst, j - i - ofst);
  ret = expand_braced_special(nshell, cx, vlen);
  if (ret < 0) return -1;
  if (ret) {
    *index = j;
    return 1;
  }

  quote = CHECK_FORCE_QUOTE(cx);
  cx->val=getval(nshell,cx->name);
  if (cx->val!=NULL) {
    if (vlen) {
      long len = n_strlen(cx->val);
      char result[INT_BUF_SIZE(len)];
      snprintf(result, sizeof(result), "%ld", len);
      c1 = quotation(nshell, result, quote);
    } else {
      c1=quotation(nshell,cx->val,quote);
    }
    if (c1 == NULL) return -1;
  } else if (vlen) {
    c1 = quotation(nshell, "0", quote);
    if (c1 == NULL) return -1;
  }
  if (c1) {
    g_string_append(cx->s, c1);
    g_free(c1);
  }
  *index=j;
  return 1;
}

static int
expand_braced_expression(struct nshell *nshell, struct expand_context *cx, const char *po, int j)
{
  char *c1;
  int last = find_matching_brace(po + j);
  if (last < 0) {
    sherror(ERRBADSUB);
    return -1;
  }

  char *str = g_strndup(po + j, last);
  if (str == NULL) return -1;
  c1 = expand(nshell, str, &cx->quote2, &cx->bquote2, TRUE, FALSE);
  g_free(str);
  if (c1 == NULL) return -1;

  if (cx->param_buf) g_string_free(cx->param_buf, TRUE);
  cx->param_buf = g_string_new_take(c1);

  if (expand_parameter_modifier(nshell, cx) < 0) return -1;

  return last;
}

static int
expand_braced_modifier(struct nshell *nshell, struct expand_context *cx, const char *po, int j, int *index)
{
  const int i = *index;
  g_free(cx->name);
  if ((cx->name=g_malloc(j-i-1))==NULL) return -1;
  n_strncpy(cx->name,po+i+2,j-i-2);
  cx->val=getval(nshell,cx->name);
  cx->quote2=*cx->quote;
  cx->bquote2=*cx->bquote;
  cx->valf2=' ';
  if (po[j]==':') {
    cx->valf2=':';
    j++;
  }
  if (strchr("-=?+",po[j])!=NULL) {
    cx->valf=po[j];
    j++;
  } else if (strchr("#%",po[j])!=NULL) {
    if (po[j]==po[j+1]) {
      cx->valf2=po[j];
      j++;
    }
    cx->valf=po[j];
    j++;
  } else if (cx->valf != 'o') {
    sherror(ERRBADSUB);
    return -1;
  }

  int last = expand_braced_expression(nshell,  cx, po, j);
  if (last < 0) return -1;

  *index = j + last;
  return 1;
}

static int
find_varname_end(const char *po, int start)
{
  int j;
  for (j = start; (po[j]!='\0') && (isalnum(po[j]) || (po[j]=='_')); j++);
  return j;
}

static int
expand_braced(struct nshell *nshell, struct expand_context *cx, const char *po, int *index)
{
  int j, ofst, vlen;
  const int i = *index;
  vlen = (po[i + 2] == '#') ? 1 : 0;
  ofst = i + (vlen ? 3 : 2);
  if (strchr("*@?$", po[ofst]) && po[ofst + 1] == '}') {
    j = ofst + 1;
  } else {
    j = find_varname_end(po, ofst);
  }
  if ((po[j]=='\0') || (strchr(":-=?+#%}",po[j])==NULL)
      || (po[j - (vlen ? 2 : 1)]=='{')) {
    sherror(ERRBADSUB);
    return -1;
  }
  if (po[j]=='}') {
    return expand_braced_simple(nshell, cx, po, j, index, vlen);
  }
  if ((po[j]==':') && (po[j+1]!='\0') && (strchr("-=?+",po[j+1])==NULL)) {
    cx->valf='o';
  }
  return expand_braced_modifier(nshell, cx, po, j, index);
}

static int
expand_simple(struct nshell *nshell, struct expand_context *cx, const char *po, int *index)
{
  int j;
  const int i = *index;
  j = find_varname_end(po, i + 1);
  g_free(cx->name);
  if ((cx->name=g_malloc(j-i))==NULL) return -1;
  n_strncpy(cx->name,po+i+1,j-i-1);
  if (cx->name[0]=='\0') cx->val="$";
  else cx->val=getval(nshell,cx->name);
  if (cx->val!=NULL) {
    if (append_quoted(nshell, cx->val, cx) < 0) return -1;
  }
  *index=j-1;
  return 1;
}

static int
expand_variable(struct nshell *nshell, struct expand_context *cx, const char *po, int *index)
{
  const int i = *index;
  if ((po[i]=='$') && (po[i+1]!='\0')
      && (*cx->quote!='\'') && (cx->param_buf==NULL)) {
    if (isdigit(po[i+1])) {
      return expand_positional(nshell, cx, po, index);
    }
    if (strchr("#?$",po[i+1])!=NULL) {
      return expand_special(nshell, cx, po, index);
    }
    if (strchr("*@",po[i+1])!=NULL) {
      return expand_all_args(nshell, cx, po, index);
    }
    if (po[i+1]=='{') {
      return expand_braced(nshell, cx, po, index);
    }
    /* simple variable substitution */
    return expand_simple(nshell, cx, po, index);
  }
  if ((po[i]=='}') && (*cx->quote!='\'') && (cx->param_buf!=NULL)) {
    return expand_parameter_modifier(nshell, cx);
  }
  return 0;
}

static int
expand_quotation(struct expand_context *cx, int ch)
{
  if (cx->skip_next_dquote && ch == '"') {
    *cx->quote = '\0';
    cx->skip_next_dquote = FALSE;
    return 1;
  }
  if ((*cx->quote=='"') || (*cx->quote=='\'')) {
    if (ch==*cx->quote) *cx->quote='\0';
    if (cx->param_buf==NULL) {
      g_string_append_c(cx->s, ch);
    }
    return 1;
  } else if (ch=='\'' || ch=='"') {
    *cx->quote=ch;
    if (cx->param_buf==NULL) {
      g_string_append_c(cx->s, ch);
    }
    return 1;
  }
  return 0;
}

static int
expand_ifs (struct expand_context *cx, int ch, char *ifs, int ifsexp)
{
  if (cx->param_buf==NULL) {
    if (ifsexp && (ifs!=NULL) && (ifs[0]!='\0') && (strchr(ifs,ch)!=NULL)) {
      g_string_append_c(cx->s, (char )0x01);
    } else {
      g_string_append_c(cx->s, ch);
    }
    return 1;
  }
  return 0;
}

static char *
expand(struct nshell *nshell,const char *str,int *quote,int *bquote, int ifsexp, int force_quote)
{
  const char *po;
  int i;
  struct expand_context cx;

  if ((po=str)==NULL) return NULL;
  if ((cx.s = g_string_new(NULL))==NULL) return NULL;

  cx.quote = quote;
  cx.bquote = bquote;
  cx.name = NULL;
  cx.cmd_buf = cx.param_buf = NULL;
  cx.escape = FALSE;
  cx.skip_next_dquote = FALSE;
  cx.force_quote = force_quote;
  char *ifs = getval(nshell,"IFS");

  for (i=0;po[i]!='\0';i++) {
    /* check escapse */
    int res;
    res = expand_escape(&cx, po[i], po[i + 1]);
    if (res < 0) goto errexit;
    if (res > 0) goto common_se; // 処理済みなら se蓄積へ

    /* check back quote */
    res = expand_bquote (nshell, &cx, po[i]);
    if (res < 0) goto errexit;
    if (res > 0) goto common_se; // 処理済みなら se蓄積へ

    /* check $() */
    res = expand_dollar_paren(nshell, &cx, po, &i);
    if (res < 0) goto errexit;
    if (res > 0) goto common_se;

    /* check constant variable */
    res = expand_variable(nshell, &cx, po, &i);
    if (res < 0) goto errexit;
    if (res > 0) goto common_se; // 処理済みなら se蓄積へ

    /* check quotation */
    res = expand_quotation(&cx, po[i]);
    if (res < 0) goto errexit;
    if (res > 0) goto common_se; // 処理済みなら se蓄積へ

    res = expand_ifs (&cx, po[i], ifs, ifsexp);
    if (res < 0) goto errexit;
    if (res > 0) goto common_se;

  common_se:
    if (cx.param_buf!=NULL) {
      g_string_append_c(cx.param_buf, po[i]);
    }
  }

  if ((cx.param_buf!=NULL) || (cx.cmd_buf!=NULL)) {
    sherror(ERRBADSUB);
    goto errexit;
  }

  g_free(cx.name);
  if (cx.cmd_buf) g_string_free(cx.cmd_buf, TRUE);
  if (cx.param_buf) g_string_free(cx.param_buf, TRUE);
  return g_string_free(cx.s, FALSE);

errexit:
  g_free(cx.name);
  if (cx.cmd_buf) g_string_free(cx.cmd_buf, TRUE);
  if (cx.param_buf) g_string_free(cx.param_buf, TRUE);
  g_string_free(cx.s, TRUE);
  return NULL;
}

static struct cmdlist *
checkcmd_remove_empty_cmd(struct cmdlist **cmdroot, struct cmdlist *cmdcur, struct cmdlist *cmdprev)
{
  struct cmdlist *cmddel;
  if (cmdprev == NULL) {
    *cmdroot = cmdcur->next;
  } else {
    cmdprev->next = cmdcur->next;
  }
  cmddel = cmdcur;
  cmdcur = cmdcur->next;
  g_free(cmddel);
  return cmdcur;
}

static struct cmdlist *
checkcmd_create_cmdnew(struct cmdlist *cmdcur, struct prmlist *prmcur)
{
  struct cmdlist *cmdnew;
  cmdnew = g_malloc0(sizeof(struct cmdlist));
  if (cmdnew == NULL) return NULL;

  cmdnew->next = cmdcur->next;
  cmdcur->next = cmdnew;
  cmdnew->prm = prmcur->next;
  prmcur->next = NULL;
  cmdnew->cmdno = CPNO;
  cmdnew->and_or = 0;
  return cmdnew;
}

static int
checkcmd_determine_cmdno(struct cmdlist *cmdcur)
{
  struct prmlist *prmcur;
  int cmd,i;
  prmcur=cmdcur->prm;
  cmd=CPNO;
  while (prmcur->next!=NULL) prmcur=prmcur->next;
  if (prmcur->str[0]==')') cmd=CPPATI;
  prmcur=cmdcur->prm;
  if ((prmcur->str[0]!='\0')
      && (strchr(cpcmdtable[0],prmcur->str[0])!=NULL)) cmd=CPNULL;

  if (strcmp0("||", prmcur->str) == 0) cmd = CPNO;
  if (strcmp0("&&", prmcur->str) == 0) cmd = CPNO;

  i = check_cpcmd(prmcur->str);
  if (i >= 0) {
    cmd = i + 1;
  } else {
    prmcur=prmcur->next;
    if ((prmcur!=NULL) && (prmcur->str[0]=='(')) {
      prmcur=prmcur->next;
      if ((prmcur!=NULL) && (prmcur->str[0]==')')) cmd=CPFN;
    }
  }
  cmdcur->cmdno=cmd;
  if ((cmd!=CPNO) && (cmd!=CPCASE) && (cmd!=CPPATI) && (cmd!=CPPATO)
      && (cmd!=CPFOR) && (cmd!=CPFN) && ((cmdcur->prm)->next!=NULL)
      && (strcmp0(";", prmcur->next->str) || ((cmd!=CPESAC) && (cmd!=CPFI) && (cmd!=CPDONE) && (cmd!=CPBO)))) {
    struct cmdlist *cmdnew;
    cmdnew = checkcmd_create_cmdnew(cmdcur, cmdcur->prm);
    if (cmdnew == NULL) return -1;
  }
  return 0;
}

static int
checkcmd_case_prm(struct cmdlist *cmdcur)
{
  struct prmlist *prm, *prmpre = NULL;
  struct prmlist *prmcur = cmdcur->prm;
  for (prm = prmcur; prm; prm = prm->next) {
    if (prm->str && prm->str[0] == ';' && prm->str[1] == ';' && prmpre) {
      struct cmdlist *cmd;
      prmpre->next = prm->next;
      if ((cmd=g_malloc0(sizeof(struct cmdlist)))==NULL) return -1;
      cmd->next = cmdcur->next;
      cmd->prm = prm;
      cmd->cmdno = 0;
      cmdcur->next = cmd;
      cmdcur = cmd;
      break;
    }
    prmpre = prm;
  }
  return 0;
}

static int
checkcmd_case_pattern(struct cmdlist *cmdcur)
{
  struct cmdlist *cmdnew;
  struct prmlist *prmcur, *prmprev;

  if (cmdcur->cmdno != CPCASE) return 0;
  prmcur=cmdcur->prm; /* case */

  if (prmcur->next == NULL) return 0;
  prmcur=prmcur->next; /* word */

  if (prmcur->next == NULL) return 0;
  prmprev=prmcur->next; /* in */

  if (prmprev->next == NULL) return 0;

  cmdnew = checkcmd_create_cmdnew(cmdcur, prmprev);
  if (cmdnew == NULL) return -1;
  return 0;
}

static int
checkcmd_read_heredoc_fast(struct nshell *nshell, int sout, const char *eof, int ignore_indent)
{
  int eoflen, match;
  int ch;
  int remove_tab;
  remove_tab = ignore_indent;
  eoflen=strlen(eof);
  match=0;
  writepo=0;
  while (TRUE) {
    ch=shget(nshell);
    if ((ch==EOF) || (ch=='\0')) break;
    if (remove_tab && ch == '\t') continue;
    remove_tab = FALSE;
    if (ch=='\n') {
      if (match==eoflen) break;
      writebuf[writepo]=ch;
      writepo++;
      if (writepo==WRITEBUFSIZE) {
	nwrite(sout,writebuf,WRITEBUFSIZE);
	writepo=0;
      }
      match=0;
      remove_tab = ignore_indent;
    } else if (match==-1) {
      writebuf[writepo]=ch;
      writepo++;
      if (writepo==WRITEBUFSIZE) {
	nwrite(sout,writebuf,WRITEBUFSIZE);
	writepo=0;
      }
    } else if ((match==eoflen) || (ch!=eof[match])) {
      for (int i=0;i<match;i++) {
	writebuf[writepo]=eof[i];
	writepo++;
	if (writepo==WRITEBUFSIZE) {
	  nwrite(sout,writebuf,WRITEBUFSIZE);
	  writepo=0;
	}
      }
      writebuf[writepo]=ch;
      writepo++;
      if (writepo==WRITEBUFSIZE) {
	nwrite(sout,writebuf,WRITEBUFSIZE);
	writepo=0;
      }
      match=-1;
    } else match++;
  }
  if (writepo!=0) nwrite(sout,writebuf,writepo);
  return 0;
}

static int
check_escaped_linefeed(GString *s)
{
  int i, n = 0;
  for (i = s->len - 1; i >= 0 && s->str[i] == '\\'; i--, n++);
  return (n % 2);
}

static int
checkcmd_read_heredoc_interactive(struct nshell *nshell, int sout, const char *eof, int ignore_indent)
{
  int ch;
  int remove_tab;
  GString *s;
  remove_tab = ignore_indent;
  s = g_string_new(NULL);
  do {
    char *prompt;
    remove_tab = ignore_indent;
    g_string_truncate(s, 0);
    if (nisatty(nshell->fd)) {
      prompt = getval(nshell,"PS2");
#ifdef HAVE_READLINE_READLINE_H
      Prompt = prompt;
      MultiLine = TRUE;
#else
      if (prompt) printfconsole("%.256s", prompt);
#endif
    }
    do {
      ch=shget(nshell);
      if (ch==EOF) {
	if (s->len) {
	  if (!nisatty(nshell->fd)) break;
	  else printfconsole("%c",(char )0x07);
	} else break;
      } else {
	if (ch=='\n') {
	  if (check_escaped_linefeed(s)) {
	    g_string_truncate(s, s->len - 1);
	    continue;
	  }
	  ch='\0';
	}
	if (remove_tab && ch == '\t') continue;
	remove_tab = FALSE;
	if (ch) g_string_append_c(s, ch);
      }
    } while (ch!='\0');
    if (strcmp0(eof,s->str)!=0) {
      int len = s->len;
      s->str[len]='\n';
      nwrite(sout,s->str,len+1);
      s->str[len]='\0';
    } else {
      break;
    }
  } while (ch!=EOF);
  g_string_free(s, TRUE);
  return 0;
}

static int
checkcmd_read_heredoc(struct nshell *nshell, struct prmlist *prmcur)
{
  char *tmpfil;
  int sout, ret;
  int quoted;
  char *eof;
  int ignore_indent;
  struct prmlist *prmnext;
  prmnext = prmcur->next;
  if ((eof=unquotation(prmnext->str,&quoted))==NULL)
    return -1;
  g_free(prmnext->str);
  prmnext->str=eof;
  prmnext->quoted=quoted;
  if (prmcur->str[2] == '-') {
    ignore_indent = TRUE;
  } else {
    ignore_indent = FALSE;
  }

  /* get << contents */

  // if ((sys=getobject("system"))==NULL) return -1; /* fix-me: assigned value of the variable "sys" is never used */
  sout = n_mkstemp(getval(nshell,"TMPDIR"), TEMPPFX, &tmpfil);
  if (sout < 0)
    return -1;
  if ((quoted) && !nisatty(nshell->fd)) {
    ret = checkcmd_read_heredoc_fast(nshell, sout, eof, ignore_indent);
  } else {
    ret = checkcmd_read_heredoc_interactive(nshell, sout, eof, ignore_indent);
  }
  if (ret < 0) {
    nclose(sout);
    unlinkfile(&tmpfil);
    return -1;
  }

  nclose(sout);
  g_free(prmnext->str);
  prmnext->str=tmpfil;
  return 0;
}

static int
checkcmd_next_command(struct prmlist *prmcur)
{
  if ((prmcur->next==NULL) || ((prmcur->next)->str==NULL)
      || (strchr(";&|",(prmcur->next)->str[0])!=NULL)) {
    sherror2(ERRUEXPTOK,prmcur->str);
    return -1;
  }
  return 0;
}

static int
checkcmd_handle_heredoc(struct nshell *nshell, struct prmlist *prmcur)
{
  if (checkcmd_next_command(prmcur) < 0) {
    return 2;
  }
  if (prmcur->str[0]==prmcur->str[1]) {
    if (prmcur->str[0]=='>') {
      prmcur->prmno=PPSO2;
    } else {
      prmcur->prmno=PPSI2;
      if (checkcmd_read_heredoc(nshell, prmcur) < 0) return -1;
    }
  } else {
    if (prmcur->str[0]=='>') {
      prmcur->prmno=PPSO1;
    } else {
      prmcur->prmno=PPSI1;
    }
  }

  (prmcur->next)->prmno=prmcur->prmno;
  return 0;
}

static int
checkcmd_pipe(struct cmdlist *cmdcur, struct prmlist *prmcur)
{
  struct cmdlist *cmdnew;
  if (cmdcur->cmdno==CPPATI) {
    prmcur->prmno=PPPATOR;
    return 0;
  }

  cmdcur->cmdend=PPPIPE;
  prmcur->prmno=PPPIPE;
  if (checkcmd_next_command(prmcur) < 0) {
    return 2;
  }
  cmdnew = checkcmd_create_cmdnew(cmdcur, prmcur);
  if (cmdnew == NULL) return -1;

  return 0;
}

static int
checkcmd_and_or(struct cmdlist *cmdcur, struct prmlist *prmcur, int type)
{
  struct cmdlist *cmdnew;
  cmdcur->cmdend = (type == '|')  ? PPOROR : PPANDAND;
  prmcur->prmno = (type == '|')  ? PPOROR : PPANDAND;
  if (checkcmd_next_command(prmcur) < 0) {
    return 2;
  }
  cmdnew = checkcmd_create_cmdnew(cmdcur, prmcur);
  if (cmdnew == NULL) return -1;

  cmdnew->and_or = type;

  return 0;
}

static void
checkcmd_end(struct cmdlist *cmdcur, struct prmlist *prmcur)
{
  if (prmcur->str[1]==';') {
    cmdcur->cmdno=CPPATO;
    /* how is prmcur->prmno ? */
    prmcur->prmno=PPNULL; /* is it right? */
  } else {
    prmcur->prmno=PPEND;
  }
}

static int
checkcmd_parse_redirects_and_pipes(struct nshell *nshell, struct cmdlist *cmdcur)
{
  struct prmlist *prmcur;

  cmdcur->cmdend=PPEND;
  cmdcur->pipefile=NULL;
  prmcur=cmdcur->prm;
  while (prmcur) {
    if (prmcur->str) {
      int ret;
      switch (prmcur->str[0]) {
      case '>':
      case '<':
	ret = checkcmd_handle_heredoc(nshell, prmcur);
	if (ret) return ret;
	prmcur=prmcur->next;
	break;
      case '|':
	if (prmcur->str[1] == '|') {
	  ret = checkcmd_and_or(cmdcur, prmcur, prmcur->str[1]);
	} else {
	  ret = checkcmd_pipe(cmdcur, prmcur);
	}
	if (ret) return ret;
	break;
      case '&':
	if (prmcur->str[1] == '&') {
	  ret = checkcmd_and_or(cmdcur, prmcur, prmcur->str[1]);
	  if (ret) return ret;
	} else {
	  prmcur->prmno=PPAND;
	  cmdcur->cmdend=PPAND;
	}
	break;
      case ';':
	checkcmd_end(cmdcur, prmcur);
	break;
      default:
	prmcur->prmno=PPNO;
	break;
      }
    } else {
      prmcur->prmno=PPNULL;
    }
    prmcur=prmcur->next;
  }
  return 0;
}

static int
check_ppseto(const struct prmlist *prmcur)
{
  char *po;
  po=prmcur->str;
  if (isobject(&po) && (po[0]=='=')) {
    return 1;
  }
  return 0;
}

static void
checkcmd_variable_setting(struct cmdlist *cmdcur)
{
  struct prmlist *prmcur;
  prmcur=cmdcur->prm;
  while (prmcur!=NULL) {
    if (prmcur->prmno == PPNO) {
      char *po;
      po=prmcur->str;
      if (check_ppseto(prmcur)) {
	prmcur->prmno=PPSETO;
      } else {
	po=prmcur->str;
	int i = find_varname_end(po, 0);
	if ((i!=0) && (po[i]=='=')) prmcur->prmno=PPSETV;
      }
      if (prmcur->prmno==PPNO) break;
    }
    prmcur=prmcur->next;
  }
}

static int
checkcmd(struct nshell *nshell,struct  cmdlist **cmdroot)
/* checkcmd() returns
     -1: fatal error
      0: noerror
      2: error */
{
  struct cmdlist *cmdcur, *cmdprev;

  cmdcur = *cmdroot;
  cmdprev = NULL;
  while (cmdcur) {
    if (cmdcur->prm == NULL) {
      cmdcur = checkcmd_remove_empty_cmd(cmdroot, cmdcur, cmdprev);
      continue;
    }
    /* check combined ;; */
    if (checkcmd_case_prm(cmdcur) < 0) return -1;

    /* remove zero length parameter */
    if (checkcmd_determine_cmdno(cmdcur) < 0) return -1;

    /* check pattern */
    if (checkcmd_case_pattern(cmdcur) < 0) return -1;

    /* check redirect and pipe */
    int ret = checkcmd_parse_redirects_and_pipes(nshell, cmdcur);
    if (ret != 0) return ret;

    /* check variable setting command */
    checkcmd_variable_setting(cmdcur);

    cmdprev = cmdcur;
    cmdcur = cmdcur->next;
  }
  return 0;
}

static int
syntax_if(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  if ((st=cmdstackcat(sx,CPIF))==NULL) return -1;
  st->cmd=cmdcur;
  return 0;
}

static int
syntax_then(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  if (cmdstackgetlast(*sx)!=CPIF) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((st=cmdstackgetpo(*sx))==NULL) return -1;
  (st->cmd)->done=cmdcur;
  cmdstackrmlast(sx);
  if ((st=cmdstackcat(sx,CPTHEN))==NULL) return -1;
  st->cmd=cmdcur;
  return 0;
}

static int
syntax_elif(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  if (cmdstackgetlast(*sx)!=CPTHEN) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((st=cmdstackgetpo(*sx))==NULL) return -1;
  (st->cmd)->done=cmdcur;
  cmdstackrmlast(sx);
  if ((st=cmdstackcat(sx,CPIF))==NULL) return -1;
  st->cmd=cmdcur;
  return 0;
}

static int
syntax_else(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  if (cmdstackgetlast(*sx)!=CPTHEN) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((st=cmdstackgetpo(*sx))==NULL) return -1;
  (st->cmd)->done=cmdcur;
  cmdstackrmlast(sx);
  if ((st=cmdstackcat(sx,CPELSE))==NULL) return -1;
  st->cmd=cmdcur;
  return 0;
}

static int
syntax_fi(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  int c;
  struct cmdstack *st;
  c=cmdstackgetlast(*sx);
  if ((c!=CPTHEN) && (c!=CPELSE)) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((st=cmdstackgetpo(*sx))==NULL) return -1;
  (st->cmd)->done=cmdcur;
  cmdstackrmlast(sx);
  return 0;
}

static int
syntax_case(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct prmlist *prmcur;
  struct cmdstack *st;
  if ((st=cmdstackcat(sx,CPCASE))==NULL) return -1;
  st->cmd=cmdcur;
  prmcur=(cmdcur->prm)->next;
  if ((prmcur==NULL) || (prmcur->next==NULL)) {
    sherror2(ERRSYNTAX,(cmdcur->prm)->str);
    return 2;
  }
  prmcur=prmcur->next;
  if ((prmcur->str==NULL) || (strcmp0("in",prmcur->str)!=0)) {
    sherror2(ERRSYNTAX,prmcur->str);
    return 2;
  }
  if (prmcur->next!=NULL) {
    sherror2(ERRUEXPTOK,(prmcur->next)->str);
    return 2;
  }
  return 0;
}

static int
syntax_pati(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct prmlist *prmcur;
  struct cmdstack *st;
  int c;
  c=cmdstackgetlast(*sx);
  if ((c!=CPCASE) && (c!=CPPATO)) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  prmcur=cmdcur->prm;
  if (prmcur->str[0]=='(' && prmcur->str[1]=='\0') {
    struct prmlist *prm;
    prm = prmcur;
    prmcur = prm->next;
    cmdcur->prm = prmcur;
    g_free(prm->str);
    g_free(prm);
  }
  if (prmcur->str[0]==')') {
    sherror2(ERRUEXPTOK,prmcur->str);
    return 2;
  }
  prmcur=prmcur->next;
  while (TRUE) {
    if (prmcur->str[0]==')') break;
    if (prmcur->prmno!=PPPATOR) {
      sherror2(ERRUEXPTOK,prmcur->str);
      return 2;
    }
    if ((prmcur->next==NULL)
        || ((prmcur->next)->next==NULL)) {
      sherror2(ERRUEXPTOK,prmcur->str);
      return 2;
    }
    prmcur=(prmcur->next)->next;
  }
  if ((st=cmdstackgetpo(*sx))==NULL) return -1;
  (st->cmd)->done=cmdcur;
  cmdstackrmlast(sx);
  if ((st=cmdstackcat(sx,CPPATI))==NULL) return -1;
  st->cmd=cmdcur;
  return 0;
}

static int
syntax_pato(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  if (cmdstackgetlast(*sx)!=CPPATI) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((st=cmdstackgetpo(*sx))==NULL) return -1;
  (st->cmd)->done=cmdcur;
  cmdstackrmlast(sx);
  if ((st=cmdstackcat(sx,CPPATO))==NULL) return -1;
  st->cmd=cmdcur;
  return 0;
}

static int
syntax_esac(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  int c;
  c=cmdstackgetlast(*sx);
  if ((c!=CPCASE) && (c!=CPPATI) && (c!=CPPATO)) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((st=cmdstackgetpo(*sx))==NULL) return -1;
  (st->cmd)->done=cmdcur;
  cmdstackrmlast(sx);
  return 0;
}

static int
syntax_for(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct prmlist *prmcur;
  if (cmdstackcat(sx,CPFOR)==NULL) return -1;
  prmcur=(cmdcur->prm)->next;
  if (prmcur==NULL) {
    sherror2(ERRSYNTAX,(cmdcur->prm)->str);
    return 2;
  }
  prmcur=prmcur->next;
  if (prmcur!=NULL) {
    if (strcmp0("in",prmcur->str)!=0) {
      sherror2(ERRSYNTAX,prmcur->str);
      return 2;
    }
    prmcur=prmcur->next;
    while (prmcur!=NULL) {
      if ((prmcur->prmno!=PPNO) && (prmcur->prmno!=PPEND)) {
	sherror2(ERRUEXPTOK,prmcur->str);
	return 2;
      }
      prmcur=prmcur->next;
    }
  }
  return 0;
}

static int
syntax_do(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  int c;
  c=cmdstackgetlast(*sx);
  if ((c!=CPFOR) && (c!=CPWHILE) && (c!=CPUNTIL)) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  cmdstackrmlast(sx);
  if ((st=cmdstackcat(sx,CPDO))==NULL) return -1;
  st->cmd=cmdcur;
  return 0;
}

static int
syntax_done(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  if (cmdstackgetlast(*sx)!=CPDO) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((st=cmdstackgetpo(*sx))==NULL) return -1;
  (st->cmd)->done=cmdcur;
  cmdstackrmlast(sx);
  return 0;
}

static int
syntax_fn(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  char *s;
  int i;
  s=(cmdcur->prm)->str;
  for (i=0;s[i]!='\0';i++) if (!isalnum(s[i]) && (s[i]!='_')) {
      sherror2(ERRIDENT,s);
      return 2;
    }
  if ((st=cmdstackcat(sx,CPFN))==NULL) return -1;
  st->cmd=cmdcur;
  return 0;
}

static int
syntax_bi(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  if (cmdstackgetlast(*sx)!=CPFN) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((st=cmdstackcat(sx,CPBI))==NULL) return -1;
  st->cmd=cmdcur;
  return 0;
}

static int
syntax_bo(struct cmdlist *cmdcur, struct cmdstack **sx)
{
  struct cmdstack *st;
  if (cmdstackgetlast(*sx)!=CPBI) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((st=cmdstackgetpo(*sx))==NULL) return -1;
  (st->cmd)->done=cmdcur;
  cmdstackrmlast(sx);
  cmdstackrmlast(sx);
  return 0;
}

static int
syntax_check_transition(struct cmdlist *cmdcur, int *needcmd, struct cmdstack **sx, int cmd)
{
  int c;
  c=cmdstackgetlast(*sx);
  if ((c==CPFOR) && (cmd!=CPDO)) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((c==CPCASE) && (cmd!=CPPATI) && (cmd!=CPESAC)) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((c==CPFN) && (cmd!=CPBI)) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((*needcmd) &&
      !((cmd==CPIF) || (cmd==CPCASE) || (cmd==CPFOR) || (cmd==CPWHILE)
	|| (cmd==CPUNTIL) || (cmd==CPFN) || (cmd==CPNO))) {
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
  }
  if ((cmd==CPIF) || (cmd==CPTHEN) || (cmd==CPELSE) || (cmd==CPELIF)
      || (cmd==CPWHILE) || (cmd==CPUNTIL) || (cmd==CPDO) || (cmd==CPBI))
    *needcmd=TRUE;
  else if (cmdcur->cmdend==PPPIPE) *needcmd=TRUE;
  else *needcmd=FALSE;
  return 0;
}

static int
syntax_no(struct cmdlist *cmdcur)
{
  struct prmlist *prm = cmdcur->prm;
  if (cmdcur->and_or && prm && (prm->prmno == PPANDAND || prm->prmno == PPOROR)) {
    sherror2(ERRUEXPTOK, prm->str ? prm->str : "");
    return -1;
  }
  return 0;
}

static int
syntax_check(struct cmdlist *cmdcur, struct cmdstack **sx, int cmd)
{
  int ret;
  switch (cmd) {
  case CPNULL:
    sherror2(ERRUEXPTOK,(cmdcur->prm)->str);
    return 2;
    /* if family */
  case CPIF:
    ret = syntax_if(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPTHEN:
    ret = syntax_then(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPELIF:
    ret = syntax_elif(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPELSE:
    ret = syntax_else(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPFI:
    ret = syntax_fi(cmdcur, sx);
    if (ret) return ret;
    break;
    /* case family */
  case CPCASE:
    ret = syntax_case(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPPATI:
    ret = syntax_pati(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPPATO:
    ret = syntax_pato(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPESAC:
    ret = syntax_esac(cmdcur, sx);
    if (ret) return ret;
    break;
    /* loop family */
  case CPFOR:
    ret = syntax_for(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPWHILE:
    if (cmdstackcat(sx,CPWHILE)==NULL) return -1;
    break;
  case CPUNTIL:
    if (cmdstackcat(sx,CPUNTIL)==NULL) return -1;
    break;
  case CPDO:
    ret = syntax_do(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPDONE:
    ret = syntax_done(cmdcur, sx);
    if (ret) return ret;
    break;
    /* function family */
  case CPFN:
    ret = syntax_fn(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPBI:
    ret = syntax_bi(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPBO:
    ret = syntax_bo(cmdcur, sx);
    if (ret) return ret;
    break;
  case CPNO:
    ret = syntax_no(cmdcur);
    if (ret) return ret;
    break;
  default:
    break;
  }
  return 0;
}

static int
syntax(struct cmdlist *cmdroot,int *needcmd,struct cmdstack **sx)
/* syntax() returns
     -1: fatal error
      0: noerror
      2: syntax error */
{
  struct cmdlist *cmdcur;

  cmdcur=cmdroot;
  while (cmdcur!=NULL) {
    int cmd, ret;
    cmd=cmdcur->cmdno;

    ret = syntax_check_transition(cmdcur, needcmd, sx, cmd);
    if (ret) return ret;

    ret = syntax_check(cmdcur, sx, cmd);
    if (ret) return ret;

    cmdcur=cmdcur->next;
  }
  return 0;
}

struct set_env_arg {
  struct nshell *nshell;
  char ***newenviron;
};

static int
set_env_val(struct nhash *h, void *data)
{
  struct vallist *valcur;
  struct set_env_arg *arg;
  const char *val, *env;
  char *s;
  int r;

  valcur = (struct vallist *) h->val.p;
  arg = (struct set_env_arg *) data;

  if (valcur->func)
    return 0;

  r = getexp(arg->nshell, valcur->name);
  if (r || valcur->arg) {
    val = valcur->val.str;
  } else if ((env = g_getenv(valcur->name))) {
    val = env;
  } else {
    return 0;
  }

  s = g_strdup_printf("%s=%s", valcur->name, val);
  if (s == NULL)
    return 1;

  if (arg_add(arg->newenviron, s) == NULL) {
    g_free(s);
    return 1;
  }

  return 0;
}

int
msleep(int ms)
{
#ifdef HAVE_NANOSLEEP
  struct timespec ts;

  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (ms % 1000) * 1000000;
  return nanosleep(&ts, NULL);
#else
  return usleep(ms * 1000);
#endif
}

#if WINDOWS
static int WaitProc;

static int
windows_proc(const char *ptr, const char *cmdname)
{
  gunichar2 *wcmd, *wapp;
  PROCESS_INFORMATION pi;
  STARTUPINFOW si;
  DWORD exit_code;
  int r;

  wcmd = g_utf8_to_utf16(ptr, -1, NULL, NULL, NULL);
  wapp = g_utf8_to_utf16(cmdname, -1, NULL, NULL, NULL);
  if (wcmd == NULL || wapp == NULL) {
    g_free(wcmd);
    g_free(wapp);
    sherror(ERRMEMORY);
    return -1;
  }

  ZeroMemory(&si, sizeof(si));
  si.cb = sizeof(si);
  r = CreateProcessW(wapp, wcmd, NULL, NULL, TRUE, NORMAL_PRIORITY_CLASS, NULL, NULL, &si, &pi);
  g_free(wcmd);
  g_free(wapp);

  if (r == 0) {
    show_system_error();
    return 126;
  }

  CloseHandle(pi.hThread);
  WaitForSingleObject(pi.hProcess, INFINITE);
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hProcess);

  return exit_code;
}

static char *
quote_args(char **args)
{
  GString *cmd;
  int i;

  if (args == NULL) {
    return NULL;
  }

  cmd = g_string_new(NULL);
  if (cmd == NULL) {
    return NULL;
  }

  for (i = 0; args[i]; i++) {
    const char *p = args[i];

    if (i > 0)
      g_string_append_c(cmd, ' ');

    g_string_append_c(cmd, '"');

    while (*p) {
      int n = 0;

      while (*p == '\\') {
        n++;
        p++;
      }

      if (*p == '"') {
        /* Double backslashes and escape the quote. */
        for (int j = 0; j < n * 2 + 1; j++)
          g_string_append_c(cmd, '\\');

        g_string_append_c(cmd, '"');
        p++;
      } else if (*p == '\0') {
        /* Double trailing backslashes. */
        for (int j = 0; j < n * 2; j++)
          g_string_append_c(cmd, '\\');
      } else {
        /* Preserve backslashes before ordinary characters. */
        for (int j = 0; j < n; j++)
          g_string_append_c(cmd, '\\');

        g_string_append_c(cmd, *p++);
      }
    }
    g_string_append_c(cmd, '"');
  }

  return g_string_free(cmd, FALSE);
}
#endif	/* WINDOWS */

void
set_interrupt(void)
{
  Interrupted = TRUE;
}

void
reset_interrupt(void)
{
  Interrupted = FALSE;
}

int
check_interrupt(void)
{
  int state;
  state = Interrupted;
  Interrupted = FALSE;
  return state;
}

struct cmdexec_fd {
  int sout, sout2, sin, sin2;
  char *fstdout, *fstdin;
  struct vallist *newvalroot;
  struct cmdlist *cmdcur;
  char **newenviron, *tmpfil2;
  struct prmlist *prmnewroot;
  char **env;
};

struct cmdexec_pipe {
  int istdout, istdin, pipef, pnum;
};

static void
cmdparse_redirect_common(struct cmdexec_fd *cmdfd, struct prmlist *prmprev, struct prmlist **prmcur)
{
  struct prmlist *prm;
  if (prmprev == NULL) {
    cmdfd->prmnewroot = (*prmcur)->next;
  } else {
    prmprev->next = (*prmcur)->next;
  }
  prm = *prmcur;
  *prmcur = (*prmcur)->next;
  g_free(prm->str);
  g_free(prm);
}

static int
cmdparse_redirect(struct cmdexec_pipe *pipe, struct cmdexec_fd *cmdfd)
{
  int quoted = FALSE;
  struct prmlist *prmcur, *prmprev, *prm;
  pipe->istdout=pipe->istdin=PPNO;
  pipe->pipef=FALSE;
  prmcur=cmdfd->prmnewroot;
  prmprev=NULL;
  pipe->pnum=0;
  while (prmcur!=NULL) {
    if (prmcur->str==NULL) {
      cmdparse_redirect_common(cmdfd, prmprev, &prmcur);
    } else if ((prmcur->prmno==PPSI1) || (prmcur->prmno==PPSI2)
	       || (prmcur->prmno==PPSO1) || (prmcur->prmno==PPSO2)) {
      cmdparse_redirect_common(cmdfd, prmprev, &prmcur);
      switch (prmcur->prmno) {
      case PPSI1:
	g_free(cmdfd->fstdin);
	cmdfd->fstdin=prmcur->str;
	pipe->istdin=PPSI1;
	break;
      case PPSI2:
	g_free(cmdfd->fstdin);
	cmdfd->fstdin=prmcur->str;
	pipe->istdin=PPSI2;
	quoted=prmcur->quoted;
	break;
      case PPSO1:
	g_free(cmdfd->fstdout);
	cmdfd->fstdout=prmcur->str;
	pipe->istdout=PPSO1;
	break;
      case PPSO2:
	g_free(cmdfd->fstdout);
	cmdfd->fstdout=prmcur->str;
	pipe->istdout=PPSO2;
	break;
      }
      if (prmprev==NULL) cmdfd->prmnewroot=prmcur->next;
      else prmprev->next=prmcur->next;
      prm=prmcur;
      prmcur=prmcur->next;
      g_free(prm);
    } else if (prmcur->prmno==PPPIPE) {
      pipe->pipef=TRUE;
      cmdparse_redirect_common(cmdfd, prmprev, &prmcur);
    } else if (prmcur->prmno==PPOROR ||
	       prmcur->prmno==PPANDAND ||
	       prmcur->prmno==PPEND) {
      cmdparse_redirect_common(cmdfd, prmprev, &prmcur);
    } else if ((prmcur->prmno!=PPSETV) && (prmcur->prmno!=PPSETO)) {
      pipe->pnum++;
      prmprev=prmcur;
      prmcur=prmcur->next;
    } else {
      prmprev=prmcur;
      prmcur=prmcur->next;
    }
  }
  return quoted;
}

static int
cmdexpand(struct nshell *nshell, struct cmdexec_fd *cmdfd)
{
  struct prmlist *prmcur, *prmprev, *prm;
  char *str;
  prmprev=NULL;
  prmcur=cmdfd->cmdcur->prm;
  while (prmcur!=NULL) {
    if (prmcur->prmno!=PPSI2) {
      int quote, bquote;
      quote='\0';
      bquote='\0';
      if ((str=expand(nshell,prmcur->str,&quote,&bquote,FALSE,prmcur->prmno == PPSETV))==NULL)
	return -1;
      if (quote || bquote) {
	g_free(str);
	sherror(ERRUEXPEOF);
	return -1;
      }
      prmcur->quoted=FALSE;
    } else {
      if ((str = g_strdup(prmcur->str))==NULL) return -1;
    }
    if ((prmcur->prmno!=PPNO) || (str[0]!='\0')) {
      if ((prm=g_malloc(sizeof(struct prmlist)))==NULL) return -1;
      if (prmprev==NULL) cmdfd->prmnewroot=prm;
      else prmprev->next=prm;
      prm->next=NULL;
      prm->prmno=prmcur->prmno;
      prm->quoted=prmcur->quoted;
      if (prmcur->prmno!=PPSI2) {
	if ((prm->str=fnexpand(nshell,str))==NULL) return -1;
	if (prm->prmno==PPNO) {
	  int num=wordsplit(prm);
	  if (num==-1) return -1;
	  for (int j=0;j<num;j++) {
	    prmprev=prm;
	    prm->prmno=PPNO;
	    prm=prm->next;
	  }
	} else {
	  wordunsplit(prm->str);
	  prmprev=prm;
	}
      } else {
	prm->str=str;
	prmprev=prm;
      }
    } else g_free(str);
    prmcur=prmcur->next;
  }
  return 0;
}

static int
cmdsetvar(struct nshell *nshell, struct cmdexec_fd *cmdfd, const struct cmdexec_pipe *pipe)
{
  struct prmlist *prmcur,*prmprev,*prm;
  char *name,*val;
  prmcur=cmdfd->prmnewroot;
  prmprev=NULL;
  while (prmcur!=NULL) {
    if (prmcur->prmno==PPSETV) {
      const char *po;
      po=strchr(prmcur->str,'=');
      if ((name=g_malloc(po-prmcur->str+1))==NULL) return -1;
      n_strncpy(name,prmcur->str,po-prmcur->str);
      if ((val=g_malloc(strlen(prmcur->str)-(po-prmcur->str)))==NULL) {
	g_free(name);
	return -1;
      }
      strcpy(val,po+1);
      if (pipe->pnum==0) po=addval(nshell,name,val);
      else po=saveval(nshell,name,val,&cmdfd->newvalroot);
      g_free(name);
      g_free(val);
      if (po==NULL) return -1;
      g_free(prmcur->str);
      if (prmprev==NULL) cmdfd->prmnewroot=prmcur->next;
      else prmprev->next=prmcur->next;
      prm=prmcur;
      prmcur=prmcur->next;
      g_free(prm);
    } else if (prmcur->prmno==PPSETO) {
      /* set object */
      if (sputobj(prmcur->str)==-1) return -1;
      g_free(prmcur->str);
      if (prmprev==NULL) cmdfd->prmnewroot=prmcur->next;
      else prmprev->next=prmcur->next;
      prm=prmcur;
      prmcur=prmcur->next;
      g_free(prm);
    } else {
      prmprev=prmcur;
      prmcur=prmcur->next;
    }
  }
  return 0;
}

static char **
cmdrun_build_argv(const struct prmlist *prmnewroot, const char *arg0)
{
  const struct prmlist *prm;
  char **argv;
  argv = NULL;
  if (arg_add_str(&argv, arg0) == NULL) return NULL;
  prm = prmnewroot;
  while (prm) {
    if (arg_add_str(&argv, prm->str) == NULL) {
      arg_del(argv);
      return NULL;
    }
    prm = prm->next;
  }
  return argv;
}

static int
cmdrun_function(struct nshell *nshell, struct cmdlist *cmdnew, const struct prmlist *prmcur)
{
  struct cmdstack *st;
  char **argvsave, **argvnew;
  int rcode, needcmd;
  int argcsave, argcnew;

  needcmd=FALSE;
  st=NULL;
  rcode=syntax(cmdnew,&needcmd,&st);
  cmdstackfree(st);
  if ((rcode!=0) || (st!=NULL) || (needcmd)) return -1;
  argvnew = cmdrun_build_argv(prmcur->next, (nshell->argv)[0]);
  if (argvnew == NULL) {
    return -1;
  }
  argcnew=getargc(argvnew);
  argcsave=nshell->argc;
  argvsave=nshell->argv;
  nshell->argc=argcnew;
  nshell->argv=argvnew;
  rcode=cmdexec(nshell,cmdnew,TRUE);
  arg_del(nshell->argv);
  nshell->argc=argcsave;
  nshell->argv=argvsave;
  if ((rcode==-1) || (rcode==1)) return -1;

  return 0;
}

static int
cmdrun_dot(struct nshell *nshell, struct cmdexec_fd *cmdfd, const struct prmlist *prmcur)
{
  prmcur=prmcur->next;
  if (prmcur!=NULL) {
    char *cmdname;
    cmdname=nsearchpath(getval(nshell,"PATH"),prmcur->str,TRUE);
    if (cmdname!=NULL) {
      char *readbuf;
      char **argvsave, **argvnew;
      int argcsave, argcnew;
      int readbyte;
      int readpo;

      argvnew = cmdrun_build_argv(prmcur->next, (nshell->argv)[0]);
      if (argvnew == NULL) {
	return -1;
      }
      argcnew=getargc(argvnew);

      cmdfd->sin=nopen(cmdname,O_RDONLY,NFMODE);
      if (cmdfd->sin==NOHANDLE) {
	sherror2(ERROPEN,cmdname);
	g_free(cmdname);
	cmdname=NULL;
	arg_del(argvnew);
	return -1;
      }
      g_free(cmdname);
      cmdname=NULL;

      argcsave=nshell->argc;
      argvsave=nshell->argv;
      nshell->argc=argcnew;
      nshell->argv=argvnew;
      int sin3=storeshhandle(nshell,cmdfd->sin,&readbuf,&readbyte,&readpo);
      int rcode=cmdexecute(nshell,NULL);
      restoreshhandle(nshell,sin3,readbuf,readbyte,readpo);
      nclose(cmdfd->sin);
      arg_del(nshell->argv);
      nshell->argc=argcsave;
      nshell->argv=argvsave;
      if ((rcode!=0) && (rcode!=1)) return -1;
    } else {
      sherror2(ERRNOFIL,prmcur->str);
      return -1;
    }
  }
  return 0;
}

static int
cmdrun_loop_common(const struct cmdexec_pipe *pipe, struct cmdstack **stroot, struct prmlist *prmcur, int *level)
{
  int looplevel;
  const struct cmdstack *stcur;
  if (pipe->pnum>2) {
    sherror(ERREXTARG);
    return -1;
  } else if (pipe->pnum==2) {
    char *arg, *endptr;
    arg=(prmcur->next)->str;
    *level=strtol(arg,&endptr,10);
    if (endptr[0]!='\0') {
      sherror2(ERRNUMERIC,arg);
      return -1;
    }
    if (*level <= 0) {
      sherror2(ERRILNUM, arg);
      return -1;
    }
  } else *level=1;
  looplevel=0;
  stcur=*stroot;
  while (stcur!=NULL) {
    if ((stcur->cmdno==CPFOR) || (stcur->cmdno==CPWHILE)
	|| (stcur->cmdno==CPUNTIL)) looplevel++;
    stcur=stcur->next;
  }
  return looplevel;
}

static int
cmdrun_break(struct cmdexec_fd *cmdfd, const struct cmdexec_pipe *pipe, struct cmdstack **stroot, struct prmlist *prmcur)
{
  int a, looplevel;
  struct cmdstack *stcur;
  looplevel = cmdrun_loop_common(pipe, stroot, prmcur, &a);
  if (looplevel < 0) return -1;
  if (looplevel == 0) return 0;

  while (a>0) {
    if ((stcur=cmdstackgetpo(*stroot))==NULL) break;
    if ((stcur->cmdno==CPFOR) && (stcur->ival==-1)) {
      prmfree(stcur->prm);
      stcur->prm=NULL;
    }
    if ((stcur->cmdno==CPFOR) || (stcur->cmdno==CPWHILE)
	|| (stcur->cmdno==CPUNTIL)) {
      cmdfd->cmdcur=stcur->cmd;
      while (cmdfd->cmdcur->cmdno!=CPDO) cmdfd->cmdcur=cmdfd->cmdcur->next;
      cmdfd->cmdcur=cmdfd->cmdcur->done;
      cmdstackrmlast(stroot);
      a--;
    } else cmdstackrmlast(stroot);
  }
  return 0;
}

static int
cmdrun_continue(struct cmdexec_fd *cmdfd, const struct cmdexec_pipe *pipe, struct cmdstack **stroot, struct prmlist *prmcur)
{
  int a, looplevel;
  struct cmdstack *stcur;
  looplevel = cmdrun_loop_common(pipe, stroot, prmcur, &a);
  if (looplevel < 0) return -1;
  if (looplevel == 0) return 0;

  a = (a > looplevel) ? looplevel : a;
  while (a>0) {
    if ((stcur=cmdstackgetpo(*stroot))==NULL) break;
    if ((stcur->cmdno==CPFOR) || (stcur->cmdno==CPWHILE)
	|| (stcur->cmdno==CPUNTIL)) {
      cmdfd->cmdcur=stcur->cmd;
      a--;
      if (a>0) {
	if ((stcur->cmdno==CPFOR) && (stcur->ival==-1)) {
	  prmfree(stcur->prm);
	  stcur->prm=NULL;
	}
	cmdstackrmlast(stroot);
      }
    } else cmdstackrmlast(stroot);
  }
  return 0;
}

static int
cmdrun_return(struct nshell *nshell, int namedfunc, const struct cmdexec_pipe *pipe, struct prmlist *prmcur, int *err)
{
  if (pipe->pnum>2) {
    sherror(ERREXTARG);
    return -1;
  } else if (pipe->pnum==2) {
    char *arg, *endptr;
    int a;
    arg=(prmcur->next)->str;
    a=strtol(arg,&endptr,10);
    if (endptr[0]!='\0') {
      sherror2(ERRNUMERIC,arg);
      return -1;
    }
    nshell->status=a;
  }
  if (namedfunc) {
    *err=0;
    return -1;
  }
  return 0;
}

static int
cmdrun_set_status(struct nshell *nshell, struct cmdstack **stroot, int errlevel, int *err)
{
  int lastc;
  nshell->status=errlevel;
  lastc=cmdstackgetlast(*stroot);
  if ((lastc!=CPIF) && (lastc!=CPELIF)
      && (lastc!=CPWHILE) && (lastc!=CPUNTIL)
      && (nshell->optione) && (errlevel!=0)) {
    *err=3;
    return -1;
  }
  return 0;
}

static int
cmdrun_object(struct nshell *nshell, const struct prmlist *prmcur, struct cmdstack **stroot, int *err)
{
  const struct prmlist *prm;
  char *str;
  int errlevel;
  int len=0;
  prm=prmcur;
  if (check_ppseto(prm)) {
    if (sputobj(prm->str)==-1) return -1;
    return 0;
  }
  while (prm!=NULL) {
    len+=strlen(prm->str)+1;
    prm=prm->next;
  }
  if ((str=g_malloc(len))==NULL) return -1;
  str[0]='\0';
  prm=prmcur;
  while (prm!=NULL) {
    strcat(str,prm->str);
    if (prm->next!=NULL) strcat(str," ");
    prm=prm->next;
  }
  errlevel=sexeobj(str);
  g_free(str);
  if (errlevel==-1) return -1;
  if (cmdrun_set_status(nshell, stroot, errlevel, err) < 0) return -1;
  if (nshell->quit) return 0;
  return 0;
}

static int
cmdrun_internal(struct nshell *nshell, const struct cmdexec_fd *cmdfd, struct cmdexec_pipe *pipe, shell_proc proc, int *errlevel)
{
  char **argv;
  argv = cmdrun_build_argv(cmdfd->prmnewroot, NULL);
  if (argv == NULL) return -1;
  *errlevel = proc(nshell, pipe->pnum, (char **)argv);
  arg_del(argv);
  return 0;
}

static int
cmdrun_external(struct nshell *nshell, const struct cmdexec_fd *cmdfd, struct prmlist *prmcur, int *errlevel)
{
  char *cmdname;
  char **argv;

  cmdname=nsearchpath(getval(nshell,"PATH"),prmcur->str,FALSE);
  if (cmdname==NULL) {
    sherror2(ERRCFOUND,prmcur->str);
    return -1;
  }

  if (Security) {
    g_free(cmdname);
    sherror(ERRSECURITY);
    return -1;
  }
  argv = cmdrun_build_argv(cmdfd->prmnewroot, NULL);
  if (argv == NULL) {
    g_free(cmdname);
    return -1;
  }
#if WINDOWS
  {
    int exit_code;
    char *ptr;

    ptr = quote_args(argv);
    if (ptr == NULL) {
      g_free(cmdname);
      arg_del(argv);
      sherror(ERRMEMORY);
      return -1;
    }

    exit_code = windows_proc(ptr, cmdname);
    g_free(ptr);
    if (exit_code < 0) {
      g_free(cmdname);
      arg_del(argv);
      return -1;
    }
    *errlevel = exit_code;
  }
#else	/* WINDOWS */
  unset_childhandler();
  pid_t pid = fork();
  if (pid < 0) {
    g_free(cmdname);
    arg_del(argv);
    sherror2(ERRSYSTEM,"fork");
    set_childhandler();
    return -1;
  } else if (pid == 0) {
    *errlevel=execve(cmdname,(char **)argv,MainEnviron);
    printfstderr("shell: %.64s: %.64s",
		 argv[0],g_strerror(errno));
    exit(*errlevel);
  } else {
    waitpid(pid, errlevel, 0);
    *errlevel = WIFEXITED(*errlevel) ? WEXITSTATUS(*errlevel) : 1;
  }
  set_childhandler();
#endif	/* WINDOWS */
  arg_del(argv);
  g_free(cmdname);
  cmdname=NULL;

  return 0;
}

static int
cmdrun_command(struct nshell *nshell, struct cmdexec_fd *cmdfd, struct cmdexec_pipe *pipe, struct cmdstack **stroot, struct prmlist *prmcur, int *err)
{
  shell_proc proc;
  int errlevel;
  proc = check_cmd(prmcur->str);
  if (proc) {
    if (cmdrun_internal(nshell, cmdfd, pipe, proc, &errlevel) < 0) return -1;
  } else {
    if (cmdrun_external(nshell, cmdfd, prmcur, &errlevel) < 0) return -1;
  }
  if (cmdrun_set_status(nshell, stroot, errlevel, err) < 0) return -1;
  if (nshell->quit) return -1;
  return 0;
}

static int
find_matching_char(const char *po, char rp)
{
  return find_matching_delimiter(po, '\0', rp, NULL);
}

static int
heredocs_expand_token(struct nshell *nshell, char *src, size_t *pos, int type, GString *out)
{
  size_t i = *pos;
  int quote = '\0';
  int bquote = '\0';
  int end, ch, ofst;
  char *exp;

  switch (type) {
  case '(':
    ofst = 2;
    end = find_matching_parenthesis(src + i + ofst);
    break;
  case '{':
    ofst = 2;
    end = find_matching_brace(src + i + ofst);
    break;
  default:
    ofst = 1;
    end = find_matching_char(src + i + ofst, type);
    break;
  }
  if (end < 0) {
    sherror(ERRBADSUB);
    return -1;
  }
  ch = src[i + end + ofst + 1];
  src[i + end + ofst + 1] = '\0';
  exp = expand(nshell, src + i, &quote, &bquote, FALSE, FALSE);
  src[i + end + ofst + 1] = ch;
  if (exp == NULL) return -1;
  g_string_append(out, exp);
  g_free(exp);
  *pos = i + end + ofst;
  return 0;
}

static int
heredocs_expand_var(struct nshell *nshell, char *src, size_t *pos, GString *out)
{
  size_t i = *pos;
  int quote = '\0';
  int bquote = '\0';
  size_t start = i;
  size_t j = i + 1;
  if (strchr("#?$!*@", src[j]) != NULL || isdigit((unsigned char)src[j])) {
    j++;
  } else if (isalpha((unsigned char)src[j]) || src[j] == '_') {
    while (src[j] != '\0' && (isalnum((unsigned char)src[j]) || src[j] == '_')) {
      j++;
    }
  } else {
    /* 変数名として続かない単なる '$' */
    g_string_append_c(out, '$');
    *pos = i;
    return 0;
  }

  char ch = src[j];
  src[j] = '\0';
  char *exp = expand(nshell, src + start, &quote, &bquote, FALSE, FALSE);
  src[j] = ch;
  if (exp == NULL) return -1;
  g_string_append(out, exp);
  g_free(exp);
  *pos = j - 1;
  return 0;
}

static int
heredoc_append_expanded_dollar(struct nshell *nshell, char *src, size_t *pos, GString *out)
{
  size_t i = *pos;

  /* $((...)) $(...) ${...} */
  if (src[i] == '$' && (src[i + 1] == '(' || src[i + 1] == '{')) {
    return heredocs_expand_token(nshell, src, pos, src[i + 1], out);
  }

  /* $VAR や $? / $# / $$ / $1 など */
  if (src[i] == '$' && src[i + 1] != '\0') {
    return heredocs_expand_var(nshell, src, pos, out);
  }

  g_string_append_c(out, src[i]);
  return 0;
}

static int
expand_heredoc_line(struct nshell *nshell, char *line, GString *out)
{
  for (size_t i = 0; line[i] != '\0'; i++) {
    if (line[i] == '\\') {
      char next = line[i + 1];
      if (next == '\0') {
        g_string_append_c(out, '\\');
        break;
      }
      if (next == '$' || next == '`' || next == '\\') {
        /* エスケープされた $, `, \ はリテラル出力し、次の文字は展開しない */
        g_string_append_c(out, next);
        i++;
        continue;
      }
      /* その他の文字の前の '\' はそのまま残す */
      g_string_append_c(out, '\\');
      continue;
    }

    if (line[i] == '`') {
      /* バッククォート置換 */
      int ret = heredocs_expand_token(nshell, line, &i, line[i], out);
      if (ret < 0) {
        return -1;
      }
      continue;
    }

    if (line[i] == '$') {
      if (heredoc_append_expanded_dollar(nshell, line, &i, out) < 0) {
        return -1;
      }
      continue;
    }

    g_string_append_c(out, line[i]);
  }

  return 0;
}

static int
cmdrun_prepare_pipe(struct nshell *nshell, struct cmdexec_fd *cmdfd, const struct cmdexec_pipe *pipe, int quoted)
{
  char ch;
  GString *gs, *s;

  if (pipe->istdin==PPSI1) {
    cmdfd->sin=nopen(cmdfd->fstdin,O_RDONLY,NFMODE);
    return 0;
  }

  if (pipe->istdin!=PPSI2) return 0;

  cmdfd->sin=nopen(cmdfd->fstdin,O_RDONLY,NFMODE);

  if (quoted) return 0;

  int fd = n_mkstemp(getval(nshell,"TMPDIR"), TEMPPFX, &cmdfd->tmpfil2);
  if (fd < 0) {
    nclose(cmdfd->sin);
    return -1;
  }

  gs = g_string_new(NULL);
  s = g_string_new(NULL);
  do {
    int ret;
    g_string_truncate(gs, 0);
    do {
      char buf[2];
      if (nread(cmdfd->sin,buf,1)>0) ch=buf[0];
      else ch=EOF;
      if (ch==EOF) break;
      else {
	if (ch=='\n') ch='\0';
	g_string_append_c(gs, ch);
      }
    } while (ch!='\0');
    ret = expand_heredoc_line(nshell, gs->str, s);
    g_string_truncate(gs, 0);
    if (ret < 0) {
      nclose(cmdfd->sin);
      nclose(fd);
      g_string_free(gs, TRUE);
      g_string_free(s, TRUE);
      return -1;
    }
    wordunsplit(s->str);
    int len=strlen(s->str);
    if (ch!=EOF) {
      s->str[len] = '\n';
      len++;
    }
    nwrite(fd,s->str,len);
    g_string_truncate(s, 0);
  } while (ch!=EOF);
  nclose(cmdfd->sin);
  nclose(fd);
  cmdfd->sin=nopen(cmdfd->tmpfil2,O_RDONLY,NFMODE);
  g_string_free(gs, TRUE);
  g_string_free(s, TRUE);

  return 0;
}

static int
cmdrun_prepare_sttdin(struct nshell *nshell, struct cmdexec_fd *cmdfd, const struct cmdexec_pipe *pipe, int quoted)
{
  if (pipe->istdin!=PPNO) {
    if (cmdrun_prepare_pipe(nshell, cmdfd, pipe, quoted) < 0) return -1;
  } else if (cmdfd->cmdcur->pipefile!=NULL) {
    cmdfd->sin=nopen(cmdfd->cmdcur->pipefile,O_RDONLY,NFMODE);
  }
  if (cmdfd->sin!=NOHANDLE) cmdfd->sin2=nredirect(0,cmdfd->sin);
  return 0;
}

static int
cmdrun_prepare_sttdout(struct nshell *nshell, struct cmdexec_fd *cmdfd, const struct cmdexec_pipe *pipe)
{
  /* redirect : stdout */
  if (pipe->istdout!=PPNO) {
    if (Security) {
      sherror(ERRSECURITY);
      return -1;
    }
    if (pipe->istdout==PPSO2)
      cmdfd->sout=nopen(cmdfd->fstdout,O_APPEND|O_CREAT|O_WRONLY,NFMODE);
    else cmdfd->sout=nopen(cmdfd->fstdout,O_CREAT|O_WRONLY|O_TRUNC,NFMODE);
    /* pipe */
  } else if (pipe->pipef) {
    char *tmpfil;
    // struct objlist *sys;
    // if ((sys=getobject("system"))==NULL) return -1; /* fix-me: assigned value of the variable "sys" is never used */
    cmdfd->sout = n_mkstemp(getval(nshell,"TMPDIR"), TEMPPFX, &tmpfil);
    if (cmdfd->sout < 0)
      return -1;
    unlinkfile(&((cmdfd->cmdcur->next)->pipefile));
    (cmdfd->cmdcur->next)->pipefile=tmpfil;
  }
  if (cmdfd->sout!=NOHANDLE) cmdfd->sout2=nredirect(1,cmdfd->sout);
  return 0;
}

static void
print_prm(struct prmlist *prm)
{
  while (prm!=NULL) {
    printfconsole("%.256s ",prm->str);
    prm=prm->next;
  }
  printfconsole("\n");
}

static int
cmdrun (struct nshell *nshell, int namedfunc, struct cmdexec_fd *cmdfd, struct cmdexec_pipe *pipe, int quoted, struct cmdstack **stroot, int *err)
{
  struct prmlist *prmcur;
  struct cmdlist *cmdnew;

  prmcur=cmdfd->prmnewroot;
  if ((prmcur!=NULL) && (prmcur->prmno==PPNO)) {

    /* set environment variable */
    {
      struct set_env_arg se_arg;

      se_arg.nshell = nshell;
      se_arg.newenviron = &cmdfd->newenviron;
      if (nhash_each(nshell->valroot, set_env_val, &se_arg))
	return -1;
    }

    cmdfd->env=MainEnviron;
    MainEnviron=cmdfd->newenviron;
    cmdfd->newenviron=NULL;
    cmdfd->sout=cmdfd->sin=NOHANDLE;
    if (cmdrun_prepare_sttdin(nshell, cmdfd, pipe, quoted) < 0) return -1;
    if (cmdrun_prepare_sttdout(nshell, cmdfd, pipe) < 0) return -1;

    if (nshell->optionx) {
      for (int i=0;i<nshell->cmdexec;i++) printfconsole("+");
      printfconsole(" ");
      print_prm(prmcur);
    }

    char *cmds=prmcur->str;
    /* exec named function */
    if ((cmdnew=getfunc(nshell,cmds))!=NULL) {
      if (cmdrun_function(nshell, cmdnew, prmcur) < 0) return -1;
      /* exec special command */
      /* . */
    } else if (strcmp0(".",cmds)==0) {
      if (cmdrun_dot(nshell, cmdfd, prmcur) < 0) return -1;
      /* break */
    } else if (strcmp0("break",cmds)==0) {
      nshell->status = 0;
      if (cmdrun_break(cmdfd, pipe, stroot, prmcur) < 0) return -1;
      /* continue */
    } else if (strcmp0("continue",cmds)==0) {
      nshell->status = 0;
      if (cmdrun_continue(cmdfd, pipe, stroot, prmcur) < 0) return -1;
      /* return */
    } else if (strcmp0("return",cmds)==0) {
      if (cmdrun_return(nshell, namedfunc, pipe, prmcur, err) < 0) return -1;
      /* execute object */
    } else if (isobject(&cmds)) {
      if (cmdrun_object(nshell, prmcur, stroot, err) < 0) return -1;
      /* exec inner command */
    } else {
      if (cmdrun_command(nshell, cmdfd, pipe, stroot, prmcur, err) < 0) return -1;
    }

    if (cmdfd->sout2!=NOHANDLE) {
      nredirect2(1,cmdfd->sout2);
      cmdfd->sout2=NOHANDLE;
    }
    if (cmdfd->sin2!=NOHANDLE) {
      nredirect2(0,cmdfd->sin2);
      cmdfd->sin2=NOHANDLE;
    }
    unlinkfile(&cmdfd->tmpfil2);
    arg_del(MainEnviron);
    MainEnviron=cmdfd->env;
    cmdfd->env=NULL;
  }
  restoreval(nshell,cmdfd->newvalroot);
  cmdfd->newvalroot=NULL;

  return 0;
}

static int
cmdexec_cpno(struct nshell *nshell, int namedfunc, struct cmdexec_fd *cmdfd, struct cmdstack **stroot, int *err)
{
  struct cmdexec_pipe pipe;
  int quoted;

  if (cmdexpand(nshell, cmdfd)) {
    return -1;
  }

  /* remove null parameter & check redirect and pipe */
  quoted = cmdparse_redirect(&pipe, cmdfd);

  /* set variable */
  if (cmdsetvar(nshell,cmdfd, &pipe) < 0) return -1;

  if (cmdrun(nshell, namedfunc, cmdfd, &pipe, quoted, stroot, err) < 0) return -1;

  prmfree(cmdfd->prmnewroot);
  cmdfd->prmnewroot=NULL;
  g_free(cmdfd->fstdout);
  g_free(cmdfd->fstdin);
  cmdfd->fstdout=cmdfd->fstdin=NULL;
  unlinkfile(&(cmdfd->cmdcur->pipefile));
  cmdfd->cmdcur=cmdfd->cmdcur->next;

  return 0;
}

static int
cmdexec_cpdo(struct nshell *nshell, struct cmdexec_fd *cmdfd, struct cmdstack **stroot)
{
  struct cmdstack *stcur;
  if ((stcur=cmdstackgetpo(*stroot))==NULL) return -1;
  if (stcur->cmdno==CPFOR) {
    if (stcur->ival==-1) {
      struct prmlist *prmcur;
      prmcur=stcur->prm;
      if (prmcur==NULL) {
	cmdfd->cmdcur=cmdfd->cmdcur->done;
	cmdstackrmlast(stroot);
	cmdfd->cmdcur=cmdfd->cmdcur->next;
	return 0;
      }
      if (addval(nshell,stcur->val,prmcur->str)==NULL) return -1;
      stcur->prm=prmcur->next;
      g_free(prmcur->str);
      g_free(prmcur);
    } else {
      stcur->ival++;
      if (stcur->ival<nshell->argc) {
	if (addval(nshell,stcur->val,nshell->argv[stcur->ival])==NULL)
	  return -1;
      } else {
	cmdfd->cmdcur=cmdfd->cmdcur->done;
	cmdstackrmlast(stroot);
	cmdfd->cmdcur=cmdfd->cmdcur->next;
	return 0;
      }
    }
  } else if (stcur->cmdno==CPWHILE) {
    if (nshell->status) {
      if (! stcur->executed) nshell->status = 0;
      cmdfd->cmdcur=cmdfd->cmdcur->done;
      cmdstackrmlast(stroot);
      cmdfd->cmdcur=cmdfd->cmdcur->next;
      return 0;
    }
  } else if (stcur->cmdno==CPUNTIL) {
    if (!nshell->status) {
      if (! stcur->executed) nshell->status = 0;
      cmdfd->cmdcur=cmdfd->cmdcur->done;
      cmdstackrmlast(stroot);
      cmdfd->cmdcur=cmdfd->cmdcur->next;
      return 0;
    }
  }
  stcur->executed = TRUE;
  cmdfd->cmdcur=cmdfd->cmdcur->next;
  return 0;
}

static int
cmdexec_cpfor (struct nshell *nshell, struct cmdexec_fd *cmdfd, struct cmdstack **stroot)
{
  struct cmdstack *stcur;
  struct prmlist *prmcur,*prm;
  int quote,bquote;

  if ((stcur=cmdstackcat(stroot,CPFOR))==NULL) return -1;
  stcur->cmd=cmdfd->cmdcur;
  prmcur=(cmdfd->cmdcur->prm)->next;
  stcur->val=prmcur->str;
  prmcur=prmcur->next;
  if (prmcur==NULL) stcur->ival=0;
  else {
    struct prmlist *prmprev;
    stcur->ival=-1;
    cmdfd->prmnewroot=NULL;
    prmprev=NULL;
    prmcur=prmcur->next;
    while (prmcur!=NULL) {
      char *str;
      if ((prm=g_malloc(sizeof(struct prmlist)))==NULL) return -1;
      if (prmprev==NULL) cmdfd->prmnewroot=prm;
      else prmprev->next=prm;
      prm->next=NULL;
      prm->str=NULL;
      prm->prmno=prmcur->prmno;
      quote='\0';
      bquote='\0';
      if ((str=expand(nshell,prmcur->str,&quote,&bquote,FALSE,FALSE))==NULL)
	return -1;
      if (quote || bquote) {
	sherror(ERRUEXPEOF);
	return -1;
      }
      if (str[0]!='\0') {
	if ((prm->str=fnexpand(nshell,str))==NULL) return -1;
      } else {
	g_free(str);
	prm->str=NULL;
      }
      int num;
      if ((num=wordsplit(prm))==-1) return -1;
      for (int j=0;j<num;j++) {
	prmprev=prm;
	prm=prm->next;
      }
      prmcur=prmcur->next;
    }
    /* remove null parameter and command end */
    prmcur=cmdfd->prmnewroot;
    prmprev=NULL;
    while (prmcur!=NULL) {
      if ((prmcur->str==NULL) || (prmcur->prmno==PPEND)) {
	if (prmprev==NULL) cmdfd->prmnewroot=prmcur->next;
	else prmprev->next=prmcur->next;
	prm=prmcur;
	prmcur=prmcur->next;
	g_free(prm->str);
	g_free(prm);
      } else {
	prmprev=prmcur;
	prmcur=prmcur->next;
      }
    }
    prmfree(stcur->prm);
    stcur->prm=cmdfd->prmnewroot;
    cmdfd->prmnewroot=NULL;
  }
  cmdfd->cmdcur=cmdfd->cmdcur->next;
  return 0;
}

static void
cmdexec_print_options(struct nshell *nshell, struct cmdlist *cmdroot)
{
  struct cmdlist *cmd = cmdroot;
  if (! nshell->optionv) return;

  while (cmd!=NULL) {
    print_prm(cmd->prm);
    cmd=cmd->next;
  }
}

static int
cmdexec_replace_stack_if(struct nshell *nshell, struct cmdexec_fd *cmdfd, struct cmdstack **stroot)
{
  int iftrue, cmdno, executed;
  struct cmdstack *st;
  cmdno = cmdfd->cmdcur->cmdno;
  if ((st=cmdstackgetpo(*stroot))==NULL) return -1;
  iftrue=st->iftrue;
  executed=st->executed;
  switch (cmdno) {
  case CPTHEN:
    if (iftrue || nshell->status) cmdfd->cmdcur=cmdfd->cmdcur->done;
    else {
      executed = TRUE;
      iftrue=TRUE;
      cmdfd->cmdcur=cmdfd->cmdcur->next;
    }
    break;
  case CPELIF:
    cmdno = CPIF;
    /* fall-through */
  case CPELSE:
    if (iftrue) cmdfd->cmdcur=cmdfd->cmdcur->done;
    else cmdfd->cmdcur=cmdfd->cmdcur->next;
    if (cmdno == CPELSE && ! iftrue) executed = TRUE;
    break;
  }
  cmdstackrmlast(stroot);
  if ((st=cmdstackcat(stroot, cmdno))==NULL) return -1;
  st->iftrue=iftrue;
  st->executed=executed;
  return 0;
}

static int
cmdexec_handle_if(struct nshell *nshell, struct cmdexec_fd *cmdfd, struct cmdstack **stroot)
{
  struct cmdstack *st;
  switch (cmdfd->cmdcur->cmdno) {
  case CPIF:
    if ((st=cmdstackcat(stroot,CPIF))==NULL) return -1;
    st->iftrue=FALSE;
    st->executed = FALSE;
    cmdfd->cmdcur=cmdfd->cmdcur->next;
    break;
  case CPTHEN:
  case CPELIF:
  case CPELSE:
    if (cmdexec_replace_stack_if(nshell, cmdfd, stroot) < 0) return -1;
    break;
  case CPFI:
    if ((st=cmdstackgetpo(*stroot))==NULL) return -1;
    if (! st->executed) nshell->status = 0;
    cmdstackrmlast(stroot);
    cmdfd->cmdcur=cmdfd->cmdcur->next;
  }
  return 0;
}

static int
cmdexec_handle_case_pop(struct cmdstack *stroot, struct cmdstack **st, int *casetrue, char **pat)
{
  if ((*st=cmdstackgetpo(stroot))==NULL) return -1;
  *casetrue=(*st)->casetrue;
  *pat=(*st)->pat;
  (*st)->pat = NULL;		/* hito (mem leak of pat) */
  return 0;
}

static int
cmdexec_handle_case_compare (struct nshell *nshell, struct prmlist *prm, const char *pat)
{
  while (prm) {
    int quote, bquote;
    char *estr;
    quote='\0';
    bquote='\0';

    estr = expand(nshell, prm->str, &quote, &bquote, FALSE, FALSE);
    if (estr == NULL) {
      sherror(ERRMEMORY);
      return -1;
    }
    if (quote || bquote) {
      g_free (estr);
      return -1;
    }
    char *tmp = unquotation_escape(estr);
    g_free(estr);
    if (tmp == NULL) {
      sherror(ERRMEMORY);
      return -1;
    }
    estr = tmp;

    if (wildmatch(estr, pat, 0)) {
      g_free (estr);
      break;
    }
    g_free (estr);
    prm=prm->next;
    prm=prm->next;
  }
  return prm ? TRUE : FALSE;
}

static int
cmdexec_handle_case(struct nshell *nshell, struct cmdexec_fd *cmdfd, struct cmdstack **stroot)
{
  struct prmlist *prmcur;
  int quote, bquote;
  int casetrue;
  char *str;
  char *pat;
  struct cmdstack *st;
  switch (cmdfd->cmdcur->cmdno) {
  case CPCASE:
    if ((st=cmdstackcat(stroot,CPCASE))==NULL) return -1;
    st->casetrue=FALSE;
    prmcur=(cmdfd->cmdcur->prm)->next;
    quote='\0';
    bquote='\0';
    if ((str=expand(nshell,prmcur->str,&quote,&bquote,FALSE,FALSE))==NULL)
      return -1;
    if (quote || bquote) {
      sherror(ERRUEXPEOF);
      return -1;
    }
    if ((str=fnexpand(nshell,str))==NULL) return -1;
    wordunsplit(str);
    st->pat=str;
    cmdfd->cmdcur=cmdfd->cmdcur->next;
    break;
  case CPPATI:
    if (cmdexec_handle_case_pop(*stroot, &st, &casetrue, &pat) < 0) return -1;
    if (casetrue) cmdfd->cmdcur=cmdfd->cmdcur->done;
    else {
      int ret = cmdexec_handle_case_compare (nshell, cmdfd->cmdcur->prm, pat);
      if (ret < 0) return -1;
      if (ret) {
	casetrue=TRUE;
	cmdfd->cmdcur=cmdfd->cmdcur->next;
      } else cmdfd->cmdcur=cmdfd->cmdcur->done;
    }
    cmdstackrmlast(stroot);
    if ((st=cmdstackcat(stroot,CPPATI))==NULL) return -1;
    st->casetrue=casetrue;
    st->pat=pat;
    break;
  case CPPATO:
    if (cmdexec_handle_case_pop(*stroot, &st, &casetrue, &pat) < 0) return -1;
    cmdstackrmlast(stroot);
    if ((st=cmdstackcat(stroot,CPPATO))==NULL) return -1;
    st->casetrue=casetrue;
    st->pat=pat;
    cmdfd->cmdcur=cmdfd->cmdcur->done;
    break;
  case CPESAC:
    if (cmdexec_handle_case_pop(*stroot, &st, &casetrue, &pat) < 0) return -1;
    if (! casetrue) nshell->status = 0;
    g_free(pat);
    cmdstackrmlast(stroot);
    cmdfd->cmdcur=cmdfd->cmdcur->next;
    break;
  }
  return 0;
}

static int
cmdexec_cpwhile_until(struct cmdexec_fd *cmdfd, struct cmdstack **stroot)
{
  struct cmdstack *stcur;
  if ((stcur=cmdstackcat(stroot,cmdfd->cmdcur->cmdno))==NULL) return -1;
  stcur->cmd=cmdfd->cmdcur;
  cmdfd->cmdcur=cmdfd->cmdcur->next;
  stcur->executed = FALSE;
  return 0;
}

static void
cmdexec_finalize(struct nshell *nshell, struct cmdlist *cmdroot, struct cmdexec_fd *cmdfd, struct cmdstack *stroot)
{
  cmdstackfree(stroot);
  prmfree(cmdfd->prmnewroot);
  g_free(cmdfd->fstdout);
  g_free(cmdfd->fstdin);
  arg_del(cmdfd->newenviron);
  if (cmdfd->env!=NULL) {
    arg_del(MainEnviron);
    MainEnviron=cmdfd->env;
  }
  if (cmdfd->newvalroot!=NULL) restoreval(nshell,cmdfd->newvalroot);
  if (cmdfd->sout2!=NOHANDLE) nredirect2(1,cmdfd->sout2);
  if (cmdfd->sin2!=NOHANDLE) nredirect2(0,cmdfd->sin2);
  unlinkfile(&cmdfd->tmpfil2);
  cmdfd->cmdcur=cmdroot;
  while (cmdfd->cmdcur!=NULL) {
    struct prmlist *prmcur;
    prmcur=cmdfd->cmdcur->prm;
    while (prmcur!=NULL) {
      if (prmcur->prmno == PPSI2 &&
	  prmcur->next!=NULL &&
	  prmcur->next->str != NULL) {
        g_unlink((prmcur->next)->str);
        prmcur=prmcur->next;
      }
      prmcur=prmcur->next;
    }
    unlinkfile(&(cmdfd->cmdcur->pipefile));
    cmdfd->cmdcur=cmdfd->cmdcur->next;
  }
  nshell->cmdexec--;
}

static int
cmdexec_handle_loop (struct nshell *nshell, struct cmdexec_fd *cmdfd, struct cmdstack **stroot)
{
  struct cmdstack *stcur;
  switch (cmdfd->cmdcur->cmdno) {
  case CPFOR:
    if (cmdexec_cpfor(nshell, cmdfd, stroot)) return -1;
    break;
  case CPWHILE:
  case CPUNTIL:
    if (cmdexec_cpwhile_until(cmdfd, stroot) < 0) return -1;
    break;
  case CPDO:
    if (cmdexec_cpdo(nshell, cmdfd, stroot)) return -1;
    break;
  case CPDONE:
    if ((stcur=cmdstackgetpo(*stroot))==NULL) return -1;
    cmdfd->cmdcur=stcur->cmd;
    cmdfd->cmdcur=cmdfd->cmdcur->next;
    break;
  }
  return 0;
}

static int
cmdexec_handle_function (struct nshell *nshell, struct cmdexec_fd *cmdfd, struct cmdstack **stroot)
{
  struct prmlist *prmcur;
  struct cmdstack *stcur, *st;
  switch (cmdfd->cmdcur->cmdno) {
  case CPFN:
    if ((stcur=cmdstackcat(stroot,CPFN))==NULL) return -1;
    prmcur=cmdfd->cmdcur->prm;
    stcur->val=prmcur->str;
    if (newfunc(nshell,prmcur->str)==NULL) return -1;
    cmdfd->cmdcur=cmdfd->cmdcur->next;
    break;
  case CPBI:
    if ((st=cmdstackgetpo(*stroot))==NULL) return -1;
    if ((stcur=cmdstackcat(stroot,CPBI))==NULL) return -1;
    stcur->val=st->val;
    stcur->cmd=cmdfd->cmdcur->done;
    cmdfd->cmdcur=cmdfd->cmdcur->next;
    break;
  case CPBO:
    cmdstackrmlast(stroot);
    cmdstackrmlast(stroot);
    cmdfd->cmdcur=cmdfd->cmdcur->next;
    break;
  }
  return 0;
}

static int
cmdexec_step(struct nshell *nshell, struct cmdexec_fd *cmdfd, struct cmdstack **stroot, int namedfunc, int *err)
{
  struct cmdstack *stcur;
  if (ninterrupt()) return -1;
  stcur=cmdstackgetpo(*stroot);

  if ((stcur!=NULL) && (stcur->cmdno==CPBI) && (stcur->cmd!=cmdfd->cmdcur)) {
    if (addfunc(nshell,stcur->val,cmdfd->cmdcur)==NULL) return -1;
    cmdfd->cmdcur=cmdfd->cmdcur->next;
    return 0;
  }
  switch (cmdfd->cmdcur->cmdno) {
  case CPNULL:
    cmdfd->cmdcur=cmdfd->cmdcur->next;
    break;
  case CPIF:
  case CPTHEN:
  case CPELIF:
  case CPELSE:
  case CPFI:
    if (cmdexec_handle_if(nshell, cmdfd, stroot) < 0) return -1;
    break;
  case CPCASE:
  case CPPATI:
  case CPPATO:
  case CPESAC:
    if (cmdexec_handle_case(nshell, cmdfd, stroot) < 0) return -1;
    break;
  case CPFOR:
  case CPWHILE:
  case CPUNTIL:
  case CPDO:
  case CPDONE:
    if (cmdexec_handle_loop(nshell, cmdfd, stroot) < 0) return -1;
    break;
  case CPFN:
  case CPBI:
  case CPBO:
    if (cmdexec_handle_function(nshell, cmdfd, stroot) < 0) return -1;
    break;
  case CPNO:
    if (cmdexec_cpno(nshell, namedfunc, cmdfd, stroot, err)) return -1;
    break;
  default:
    unlinkfile(&(cmdfd->cmdcur->pipefile));
    cmdfd->cmdcur=cmdfd->cmdcur->next;
    break;
  }
  return 0;
}

/*
 * Short-circuit evaluation for && and ||.
 *
 * Skip commands belonging to the same logical chain.
 * If a skipped command is part of a pipeline,
 * skip the rest of the pipeline as well.
 */
static void
cmdexec_jump_unused(struct cmdexec_fd *cmdfd, int and_or)
{
  struct cmdlist *previous_cmd = NULL;
  /*
   * Skip subsequent commands connected by the same
   * logical operator. Their execution condition
   * can never become true after short-circuiting.
   */
  while (cmdfd->cmdcur && cmdfd->cmdcur->and_or == and_or) {
    previous_cmd = cmdfd->cmdcur;
    cmdfd->cmdcur = cmdfd->cmdcur->next;
  }
  /* skip remaining commands in same pipeline */
  while (cmdfd->cmdcur && previous_cmd && previous_cmd->cmdend == PPPIPE) {
    previous_cmd = cmdfd->cmdcur;
    cmdfd->cmdcur = cmdfd->cmdcur->next;
  }
  if (cmdfd->cmdcur && cmdfd->cmdcur->and_or == and_or) {
    cmdexec_jump_unused(cmdfd, and_or);
  }
}


static int
cmdexec(struct nshell *nshell,struct cmdlist *cmdroot,int namedfunc)
{
  int err, ret;
  int optione;
  struct cmdstack *stroot;
  struct cmdexec_fd cmdfd;

  reset_interrupt();
  nshell->cmdexec++;
  nshell->count++;
  err=-1;
  stroot=NULL;
  cmdfd.prmnewroot=NULL;
  cmdfd.fstdout=cmdfd.fstdin=NULL;
  cmdfd.env=NULL;
  cmdfd.newenviron=NULL;
  cmdfd.newvalroot=NULL;
  cmdfd.sout=cmdfd.sout2=cmdfd.sin=cmdfd.sin2=NOHANDLE;
  cmdfd.tmpfil2=NULL;

  cmdexec_print_options(nshell, cmdroot);

  optione = nshell->optione;
  nshell->optione_changed = FALSE;
  cmdfd.cmdcur=cmdroot;
  while ((cmdfd.cmdcur!=NULL) && (!(nshell->quit))) {
    int and_or = 0;
    if (cmdfd.cmdcur->next) and_or = cmdfd.cmdcur->next->and_or;
    if (and_or) {
      if (nshell->optione_changed) optione = nshell->optione;
      nshell->optione_changed = FALSE;
      nshell->optione = FALSE;
    }
    if ((ret = cmdexec_step(nshell, &cmdfd, &stroot, namedfunc, &err)) < 0) {
      goto errexit;
    }
    if (cmdfd.cmdcur && cmdfd.cmdcur->and_or) {
      int status = (and_or == '&') ? nshell->status : ! nshell->status;
      if (status) {
	cmdexec_jump_unused(&cmdfd, and_or);
      }
    }
  }
  err=0;

 errexit:
  if (! nshell->optione_changed) nshell->optione = optione;
  cmdexec_finalize(nshell, cmdroot, &cmdfd, stroot);
  return err;
}

int
cmdexecute(struct nshell *nshell, const char *cline)
/* return
     -2: unexpected eof detected
     -1: fatal error
      0: no error
      1: eof detected
      2: syntax error
      3: runtime error  */
{
  struct cmdlist *cmdroot,*cmdcur,*cmdnew;
  struct cmdstack *stroot;
  int needcmd,rcode;
  int istr;

  istr=0;
  nshell->quit=FALSE;
  while (TRUE) {
    needcmd=FALSE;
    cmdroot=NULL;
    cmdcur=cmdroot;
    cmdnew=NULL;
    stroot=NULL;

    if (nshell->deleted) {
      rcode = -1;
      break;
    }

    do {
      if ((rcode=getcmdline(nshell,&cmdnew,cmdroot,cline,&istr))!=0) break;
      if ((rcode=checkcmd(nshell,&cmdnew))!=0) break;
      if ((rcode=syntax(cmdnew,&needcmd,&stroot))!=0) break;
      if (cmdnew!=NULL) {
        if (cmdcur==NULL) cmdroot=cmdnew;
        else cmdcur->next=cmdnew;
        cmdcur=cmdnew;
        while (cmdcur->next!=NULL) cmdcur=cmdcur->next;
        cmdnew=NULL;
      }
    } while ((stroot!=NULL) || (needcmd));
    if (rcode!=0) {
      cmdfree(cmdnew);
      cmdfree(cmdroot);
      cmdstackfree(stroot);
      if (nshell->quit) rcode=0;
      break;
    } else if (cmdroot!=NULL) {
      rcode=cmdexec(nshell,cmdroot,FALSE);
      cmdfree(cmdroot);
      if (nshell->quit) {
        rcode=0;
        break;
      }
      if (rcode!=0) break;
    }
  }
  nshell->quit=FALSE;
  return rcode;
}

void
setshhandle(struct nshell *nshell,int fd)
{
  nshell->fd=fd;
  nshell->readbyte=0;
  nshell->readpo=0;
}

static int
storeshhandle(struct nshell *nshell,int fd,
                     char **readbuf,int *readbyte,int *readpo)
{
  int sfd;

  sfd=nshell->fd;
  *readbuf=nshell->readbuf;
  *readbyte=nshell->readbyte;
  *readpo=nshell->readpo;
  nshell->readbuf=g_malloc(SHELLBUFSIZE);
  nshell->readbyte=0;
  nshell->readpo=0;
  nshell->fd=fd;
  return sfd;
}

static void
restoreshhandle(struct nshell *nshell,int fd,
                     char *readbuf,int readbyte,int readpo)
{
  g_free(nshell->readbuf);
  nshell->fd=fd;
  nshell->readbuf=readbuf;
  nshell->readbyte=readbyte;
  nshell->readpo=readpo;
}


int
getshhandle(struct nshell *nshell)
{
  return nshell->fd;
}

static int
newshell_env(struct nshell *nshell)
{
  char **env,*tok;
  int i,len;

  env = MainEnviron;

  i=0;
  while (env && env[i]) {
    char *name;
    tok=env[i];
    name=getitok2(&tok,&len,"=");
    if (tok[0]=='=') tok++;
    if (addval(nshell,name,tok)==NULL) {
      g_free(name);
      return -1;
    }
    g_free(name);
    i++;
  }

  if ((getval(nshell,"PATH")==NULL) && (g_getenv("Path")!=NULL)) {
    const char *path;
    char *tmp;

    path = g_getenv("Path");
    tmp = g_strdup(path);

    if (tmp) {
      addval(nshell,"PATH", tmp);
      g_free(tmp);
    }
  }
  return 0;
}

static struct nshell *
newshell_raw(void)
{
  struct nshell *nshell;

  nshell = g_malloc(sizeof(struct nshell));
  if (nshell == NULL)
    return NULL;

  nshell->valroot = nhash_new();
  if (nshell->valroot == NULL) {
    g_free(nshell);
    return NULL;
  }

  nshell->exproot = nhash_new();
  if (nshell->exproot == NULL) {
    nhash_free(nshell->valroot);
    g_free(nshell);
    return NULL;
  }

  nshell->argc=0;
  nshell->argv=NULL;
  nshell->cmdexec=0;
  nshell->count=0;
  nshell->status=0;
  nshell->quit=0;
  nshell->fd=stdinfd();
  nshell->options=TRUE;
  nshell->optionf=FALSE;
  nshell->optione=TRUE;
  nshell->optione_changed=FALSE;
  nshell->optionv=FALSE;
  nshell->optionx=FALSE;
  nshell->readbuf=g_malloc(SHELLBUFSIZE);
  nshell->readbyte=0;
  nshell->readpo=0;
  nshell->deleted = 0;

  return nshell;
}

struct nshell *
newshell(void)
{
  struct nshell *nshell = newshell_raw();
  if (nshell == NULL) return NULL;

  if (newshell_env(nshell)) {
    delshell(nshell);
    return NULL;
  }
  return nshell;
}

static int
del_vallist(struct nhash *h, void *data)
{
  struct vallist *val;
  (void) data;

  val = (struct vallist *) h->val.p;
  free_vallist(val);

  return 0;
}

void
delshell(struct nshell *nshell)
{
  if (nshell==NULL) return;

  nhash_each(nshell->valroot, del_vallist, NULL);
  nhash_free(nshell->valroot);

  nhash_free(nshell->exproot);
  arg_del(nshell->argv);
  g_free(nshell->readbuf);
  g_free(nshell);
  return;
}

void
sherror(int code)
{
  printfstderr("shell: %.64s\n",cmderrorlist[code-100]);
}

void
sherror2(int code,const char *mes)
{
  if (mes!=NULL) {
    printfstderr("shell: %.64s `%.64s'.\n",cmderrorlist[code-100],mes);
  } else {
    printfstderr("shell: %.64s.\n",cmderrorlist[code-100]);
  }
}

void
sherror3(const char *cmd,int code,const char *mes)
{
  cmd = CHK_STR(cmd);
  if (mes!=NULL) {
    printfstderr("shell: %.64s: %.64s `%.64s'.\n",
                   cmd,cmderrorlist[code-100],mes);
  } else {
    printfstderr("shell: %.64s: %.64s.\n",cmd,cmderrorlist[code-100]);
  }
}

void
sherror4(const char *cmd,int code)
{
  cmd = CHK_STR(cmd);
  printfstderr("shell: %.64s: %.64s\n",cmd,cmderrorlist[code-100]);
}

void
shellsavestdio(struct nshell *nshell)
{
  nshell->sgetstdin=getstdin;
  nshell->sputstdout=putstdout;
  nshell->sprintfstdout=printfstdout;
  getstdin=shgetstdin;
  putstdout=shputstdout;
  printfstdout=shprintfstdout;
}

void
shellrestorestdio(const struct nshell *nshell)
{
  getstdin=nshell->sgetstdin;
  putstdout=nshell->sputstdout;
  printfstdout=nshell->sprintfstdout;
}

int
setshelloption(struct nshell *nshell,const char *opt)
{
  int flag;

  if ((opt[0]!='-') && (opt[0]!='+')) return 1;
  if (opt[0]=='-') flag=TRUE;
  else flag=FALSE;
  switch (opt[1]) {
  case 's':
    nshell->options=flag;
    break;
  case 'e':
    nshell->optione_changed = TRUE;
    nshell->optione=flag;
    break;
  case 'v':
    nshell->optionv=flag;
    break;
  case 'x':
    nshell->optionx=flag;
    break;
  case 'f':
    nshell->optionf=flag;
    break;
  default:
    sherror2(ERRILOPS,opt);
    return -1;
  }
  return 0;
}

int
getshelloption(struct nshell *nshell,const char opt)
{
  switch (opt) {
  case 's':
    return nshell->options;
  case 'e':
    return nshell->optione;
  case 'v':
    return nshell->optionv;
  case 'x':
    return nshell->optionx;
  case 'f':
    return nshell->optionf;
  default:
    break;
  }
  return 0;
}

int
set_shell_args(struct nshell *nshell, int j, const char *argv0, int argc, char **argv)
{
  char **argv2;
  int argc2;

  argv2 = NULL;
  if (arg_add_str(&argv2, argv0) == NULL) {
    arg_del(argv2);
    return ERRMEMORY;
  }

  for (; j < argc; j++) {
    if (argv[j]) {
      if (arg_add_str(&argv2, argv[j]) == NULL) {
	arg_del(argv2);
	return ERRMEMORY;
      }
    }
  }
  argc2 = getargc(argv2);
  arg_del(nshell->argv);
  nshell->argv = argv2;
  nshell->argc = argc2;

  return 0;
}

#ifdef COMPILE_UNUSED_FUNCTIONS
void
setshellargument(struct nshell *nshell,int argc,char **argv)
{
  arg_del(nshell->argv);
  nshell->argc=argc;
  nshell->argv=argv;
}
#endif  /* COMPILE_UNUSED_FUNCTIONS */

void
ngraphenvironment(struct nshell *nshell)
{
  char *sver,*lib,*home,*conf,*data,*addin;
  struct objlist *sobj;
  char *systemname;

  sobj=chkobject("system");
  getobj(sobj,"name",0,0,NULL,&systemname);
  getobj(sobj,"conf_dir",0,0,NULL,&conf);
  getobj(sobj,"data_dir",0,0,NULL,&data);
  getobj(sobj,"lib_dir",0,0,NULL,&lib);
  getobj(sobj,"home_dir",0,0,NULL,&home);
  sver=getobjver("system");
  addval(nshell,"NGRAPH",systemname);
  addval(nshell,"VERSION",sver);
  addval(nshell,"NGRAPHCONF",conf);
  addval(nshell,"NGRAPHLIB",lib);
  addval(nshell,"NGRAPHHOME",home);
#if WINDOWS
  if (getval(nshell,"PS1")==NULL) addval(nshell,"PS1","Ngraph:\\w\\$ ");
#else
  if (getval(nshell,"PS1")==NULL) addval(nshell,"PS1","\\[\\e[94m\\]Ngraph\\[\\e[0m\\]:\\[\\e[0;32m\\]\\w\\[\\e[0m\\]\\$ ");
#endif
  if (getval(nshell,"PS2")==NULL) addval(nshell,"PS2",">");
  if (getval(nshell,"IFS")==NULL) addval(nshell,"IFS"," \t\n");
  if (getval(nshell,"IGNOREEOF")==NULL) addval(nshell,"IGNOREEOF","10");

  addin = g_strdup_printf("%s/addin", data);
  if (addin) {
    char *pathset;
    pathset = g_strdup_printf("PATH='%s" PATHSEP "%s" PATHSEP "%s" PATHSEP "." PATHSEP "'$PATH", home, addin, lib);
    if (pathset) {
#if WINDOWS
      path_to_win(pathset);
#endif	/* WINDOWS */
      cmdexecute(nshell,pathset);
      g_free(pathset);
    }
    g_free(addin);
  }
}

int
str_calc(const char *str, double *val, int *r, char **err_msg)
{
  int ecode, rcode;
  static MathEquation *eq = NULL;
  MathValue value = {0, 0};

  if (r) {
    *r = MATH_VALUE_ERROR;
  }

  if (err_msg) {
    *err_msg = NULL;
  }

  if (str == NULL || val == NULL) {
    return ERRMILLEGAL;
  }

  *val = 0;

  if (eq == NULL) {
    eq = math_equation_basic_new();
    if (eq == NULL) {
      return ERRMEMORY;
    }
  }

  ecode = math_equation_parse(eq, str);
  if (ecode) {
    if (err_msg) {
      *err_msg = math_err_get_error_message(eq, str, ecode);
    }
    return ERRMSYNTAX;
  }

  rcode = math_equation_calculate(eq, &value);
  ecode = (rcode) ? ERRMFAT : 0;

  *val = value.val;

  if (value.type == MATH_VALUE_NAN || value.type == MATH_VALUE_UNDEF) {
    rcode = value.type;
  }

  if (ecode) {
    return ecode;
  }

  if (r) {
    *r = rcode;
  }

  return 0;
}

#if WINDOWS
void
show_system_error(void)
{
  LPVOID *msg;
  int r;

  r = FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                    FORMAT_MESSAGE_FROM_SYSTEM |
                    FORMAT_MESSAGE_IGNORE_INSERTS,
                    NULL,
                    GetLastError(),
                    MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                    (LPSTR) &msg,
                    0,
                    NULL);

  if (r) {
    shputstderr((char *)msg);
    LocalFree(msg);
  }
}

static void *
system_in_thread(void *ptr)
{
  char *cmd;
  PROCESS_INFORMATION pi;
  STARTUPINFO si;
  int r;

  if (ptr == NULL) {
    return NULL;
  }

  cmd = (char *) ptr;
  ZeroMemory(&si, sizeof(si));
  si.cb = sizeof(si);
  r = CreateProcess(NULL, cmd, NULL, NULL, TRUE, NORMAL_PRIORITY_CLASS, NULL, NULL, &si, &pi);
  if (r == 0) {
    show_system_error();
    return NULL;
  }

  CloseHandle(pi.hThread);
  WaitForSingleObject(pi.hProcess, INFINITE);
  CloseHandle(pi.hProcess);
  g_free(cmd);

  return NULL;
}
#endif	/* WINDOWS */

int
system_bg(const char *cmd)
{
#if WINDOWS
  GThread *thread;
  char *ptr;

  if (cmd == NULL)
    return 1;

  ptr = g_locale_from_utf8(cmd, -1, NULL, NULL, NULL);

  thread= g_thread_new("process", system_in_thread, ptr);
  if (thread == NULL) {
    return 1;
  }
  g_thread_unref(thread);

  return 0;
#else  /* WINDOWS */
  if (cmd == NULL)
    return 1;

  return ! g_spawn_command_line_async(cmd, NULL);
#endif	/* WINDOWS */
}
