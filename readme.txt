1. BUILD

    bison -d parser.y
    flex scanner.l
    gcc -o compiler parser.tab.c lex.yy.c symtab.c semantic.c memory.c tac.c optimize.c codegen.c


2. COMPILE, ASSEMBLE AND RUN THE PROGRAM

    ./compiler <file.src>                              compile; results in outputs/
    gcc -o outputs/program outputs/program.s           assemble and link (x86-64)
    ./outputs/program                                  run (type the input when the program waits, if there any)
    ./outputs/program < <file.in>                      run with input from a file

    outputs/ast.txt              abstract syntax tree
    outputs/symboltable.txt      one table per scope (global, classes, functions, main)
    outputs/semantic_errors.txt  errors and warnings of all passes, in source order
    outputs/code.3ac             three-address code as quadruples (pass 4)
    outputs/dag.txt              basic blocks, flow graph, DAGs and optimised code (pass 5)
    outputs/program.s            x86-64 assembly (pass 6)

    The outputs/ folder is overwritten by every run of ./compiler, so run
    gcc and the program before compiling the next file.


3. CLEAN

    rm -f compiler parser.tab.c parser.tab.h lex.yy.c
    rm -rf outputs
