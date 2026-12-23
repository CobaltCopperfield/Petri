%top{
#define _POSIX_C_SOURCE 200809L
}

%{
#include <stdio.h>
#include <string.h>
#include "parser.tab.h"
#include "semantic.h"

/* Token positioning variable initialization */
static int tok_line = 1, tok_col = 1;

/* Copy matched text and source coordinates into the current token record */
static void set_token(void) {
    strncpy(yylval.tok.lex, yytext, TOKVAL_LEX - 1);
    yylval.tok.lex[TOKVAL_LEX - 1] = '\0';
    yylval.tok.line = tok_line;
    yylval.tok.col  = tok_col;
    yylval.tok.entry = NULL;
    last_token = yylval.tok;
}

/* Fill yylval and return the token code */
#define TOKEN(code)  { set_token(); return code; }

static int cmt_line, cmt_col;      /* where an unclosed comment started */

/* Report a lexical error */
#define LEX_ERROR(...) do { lex_errors++;                                  \
        fprintf(stderr, "Lexical error at line %d, column %d: ", tok_line, tok_col); \
        fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)

/* Macro to update token positioning (counting '\n' keeps line numbers accurate inside multi-line comments) */
#define YY_USER_ACTION                                       \
    tok_line = cur_line; tok_col = cur_col;                  \
    for (int _i = 0; _i < yyleng; _i++) {                    \
        if (yytext[_i] == '\n') { cur_line++; cur_col = 1; } \
        else                    { cur_col++; }               \
    }
%}

%option noyywrap nounput noinput
 /* CMT: inside an unclosed block comment */
%x CMT

/* Named regular definitions */
LETTER      [a-zA-Z]
DIGIT       [0-9]
NONZERO     [1-9]
ALPHANUM    [a-zA-Z0-9_]

INTLIT      ({NONZERO}{DIGIT}*|0)
FRACTION    (\.({DIGIT}*{NONZERO}|0))
FLOATLIT    {INTLIT}{FRACTION}([eE][+-]?{INTLIT})?
ID          {LETTER}{ALPHANUM}*

%%
 /* Whitespace */
[ \t\r\n]+                    { /* skip */ }

 /* Comments */
"//"[^\n]*                    { /* inline comment ignored */ }
"/*"([^*]|\*+[^*/])*\*+"/"    { /* block comment ignored */ }
"/*"                          { cmt_line = tok_line; cmt_col = tok_col; BEGIN(CMT); }
<CMT>(.|\n)                   { /* inside an unterminated comment */ }
<CMT><<EOF>>                  { lex_errors++;
                                fprintf(stderr, "Lexical error at line %d, column %d: "
                                        "block comment is never closed with '*/'\n",
                                        cmt_line, cmt_col);
                                BEGIN(INITIAL);
                                last_token.lex[0] = '\0';
                                last_token.line = cur_line; last_token.col = cur_col;
                                return 0; }

 /* Numbers */
{FLOATLIT}   TOKEN(FLOATNUM)
{INTLIT}     TOKEN(INTNUM)

 /* Malformed numbers */
{DIGIT}+"."{DIGIT}*([eE][+-]?{DIGIT}*)?  {
                 LEX_ERROR("invalid float literal '%s' (no leading zeros, the fraction "
                           "must not end in 0 unless it is .0, and needs a digit)", yytext);
                 TOKEN(FLOATNUM) }
{DIGIT}+     {
                 LEX_ERROR("invalid integer literal '%s' (leading zero)", yytext);
                 TOKEN(INTNUM) }
({DIGIT}+|_){ALPHANUM}* {
                 LEX_ERROR("invalid identifier '%s' (must start with a letter)", yytext);
                 set_token();
                 yylval.tok.entry = install_id(yytext, tok_line, tok_col);
                 return ID; }

 /* Reserved words */
"class"      TOKEN(CLASS)
"inherits"   TOKEN(INHERITS)
"public"     TOKEN(PUBLIC)
"private"    TOKEN(PRIVATE)
"main"       TOKEN(MAIN)
"local"      TOKEN(LOCAL)
"do"         TOKEN(DO)
"end"        TOKEN(END)
"if"         TOKEN(IF)
"then"       TOKEN(THEN)
"else"       TOKEN(ELSE)
"while"      TOKEN(WHILE)
"read"       TOKEN(READ)
"write"      TOKEN(WRITE)
"return"     TOKEN(RETURN)
"not"        TOKEN(NOT)
"and"        TOKEN(AND)
"or"         TOKEN(OR)
"integer"    TOKEN(INTEGER)
"float"      TOKEN(FLOAT)
"void"       TOKEN(VOID)

 /* Identifiers */
{ID}         {
                 set_token();
                 yylval.tok.entry = install_id(yytext, tok_line, tok_col);
                 return ID;
             }

 /* Multi-character operators */
"::"         TOKEN(SR)
"<="         TOKEN(REL_LE)
">="         TOKEN(REL_GE)
"=="         TOKEN(REL_EQ)
"<>"         TOKEN(REL_NE)
"->"         TOKEN(ARROW)

 /* Single-character operators */
"<"          TOKEN(REL_LT)
">"          TOKEN(REL_GT)
"+"          TOKEN(ARITH_ADD)
"-"          TOKEN(ARITH_SUB)
"*"          TOKEN(ARITH_MUL)
"/"          TOKEN(ARITH_DIV)
"="          TOKEN(ASSIGN)

 /* Punctuation */
"("          TOKEN(LPAREN)
")"          TOKEN(RPAREN)
"{"          TOKEN(LBRACE)
"}"          TOKEN(RBRACE)
"["          TOKEN(LBRACK)
"]"          TOKEN(RBRACK)
";"          TOKEN(SEMICOL)
","          TOKEN(COMMA)
":"          TOKEN(COLON)
"."          TOKEN(DOT)

 /* Illegal character */
.            { LEX_ERROR("illegal character '%s'", yytext); }

 /* End of file */
<<EOF>>      {
                 last_token.lex[0] = '\0';
                 last_token.line = cur_line;
                 last_token.col  = cur_col;
                 return 0;
             }
%%
