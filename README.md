# 🧫 Petri

**A small compiler you can experiment on.**

Petri compiles a compact object-oriented language to x86-64 assembly and writes down what it did along the way. Every successful run leaves the syntax tree, the symbol tables, the three-address code, the optimiser's DAGs and the final assembly on disk as plain text. Change one line of a program, or one line of the compiler, and see exactly which stage reacts.

It is written in C with flex and bison. There is no LLVM underneath and no libraries beyond libc: the type checker, optimiser, register allocator and instruction selection are all here to read and to break.

```mermaid
flowchart LR
    src(["program.src"]) --> parse["Scanner + parser"]
    parse --> sem["Semantic analysis"]
    sem --> mem["Storage layout"]
    mem --> tac["Three-address code"]
    tac --> dag["Blocks + DAGs"]
    dag --> cg["Code generator"]
    cg --> asm(["program.s"])

    parse -.-> o1[/"ast.txt"/]
    sem -.-> o2[/"semantic_errors.txt"/]
    mem -.-> o3[/"symboltable.txt"/]
    tac -.-> o4[/"code.3ac"/]
    dag -.-> o5[/"dag.txt"/]
```

## Watch a program shrink

[`experiments/twins.src`](experiments/twins.src) computes `w * h` twice and adds a pointless zero:

```
a = w * h + 0 ;
b = w * h + 2 * 3 ;
return ( a + b ) ;
```

The front end translates it literally, apart from folding `2 * 3` (`outputs/code.3ac`, last column):

```
t1 = w * h
t2 = t1 + 0
a = t2
t3 = w * h
t4 = t3 + 6
b = t4
t5 = a + b
return t5
```

Then the optimiser builds a DAG. Four names turn out to be the same value, so they share node `[2]` (`outputs/dag.txt`):

```
[0]   leaf w0                      ids: w
[1]   leaf h0                      ids: h
[2]   MULT   ([0], [1])            ids: t1 t2 a t3
[3]   leaf 0
[4]   leaf 6
[5]   ADD    ([2], [4])            ids: t4 b
[6]   ADD    ([2], [5])            ids: t5

summary: 8 -> 4 quadruples; 1 common subexpressions, 1 folded/simplified, 0 dead quadruples removed
```

What survives becomes assembly, with each instruction group labelled by the quadruple it came from (`outputs/program.s`):

```asm
			# (0) t1 = w * h
	movl	16(%rbp), %ebx		# LD w
	movl	20(%rbp), %r12d		# LD h
	imull	%r12d, %ebx
			# (1) t4 = t1 + 6
	movl	%ebx, %r13d
	addl	$6, %r13d
			# (2) t5 = t1 + t4
	addl	%r13d, %ebx
```

## Set up the lab

You need an x86-64 Linux machine (WSL works) with `gcc`, `flex` and `bison`. On Debian or Ubuntu:

```sh
sudo apt install gcc flex bison
```

Build the compiler:

```sh
bison -d parser.y
flex scanner.l
gcc -o compiler parser.tab.c lex.yy.c symtab.c semantic.c memory.c tac.c optimize.c codegen.c
```

Compile a program, assemble the result and run it:

```sh
./compiler experiments/twins.src
gcc -o outputs/program outputs/program.s    // assemble by using gcc
./outputs/program        # prints 46
```

Petri stops at assembly on purpose, so you can read or edit `program.s` before you assemble it. Each run replaces the reports in `outputs/`; copy the folder if you want to compare two runs. If a program has errors, Petri writes only the reports it got as far as producing, and no assembly.

## Experiments

### On programs

**1. Break the sharing.** In `twins.src`, put `w = w + 1 ;` between the two assignments. The two products are no longer equal. Does the DAG notice?

**2. Run out of registers.** `tests/codegen/cg10-spill.src` keeps eleven partial sums alive with only nine integer registers available. Compile it and search `program.s` for `# ST t`, a temporary being stored on the stack. There are 12: eight are evictions, and the last four, just before the `write`, save values that the call to `printf` could destroy.

**3. Look inside an object.** `tests/codegen/cg07-inherit.src` has a class with two bases. In `symboltable.txt`, find `table: BOX`. It reads `inherits NAMED@0, SIZED@4`: the base objects sit inside the derived one, at those byte offsets.

**4. Step off the edge.** `tests/codegen/cg12-bounds.src` walks past the end of an array. The program stops itself:

```
runtime error at line 17: subscript 5 is outside the range 0..4
```

Find the `CHECK` quadruple for line 17 in `code.3ac`, then the single unsigned comparison it became in `program.s`.

### On the compiler

Rebuild after each change. These two have been tried: all 14 programs in `tests/codegen` still print the right answers, so only the generated code changes.

**5. Take registers away.** In `codegen.c`, delete the entries for `%r14`, `%r15` and `%r8` to `%r11` from the `REG` table, leaving three integer registers. Recompile `cg10-spill.src` and count the `# LD` comments. They go from 36 to 44.

**6. Switch off the algebra.** In `optimize.c`, make `return -1;` the first line of `simplify()`. In `twins.src`, `t1 + 0` now survives and the result is 5 quadruples instead of 4.

### Open questions

These are good places to start building (No answers supplied):

- For integers, `x - x` is always 0 and `x * 2` is just `x + x`. Which other identities belong in `simplify()`?
- An empty `else` leaves a `goto` to the very next label. Could a peephole pass remove it?
- The DAG only sees one basic block. What would it take to share a value across a loop?
- `getReg` evicts whatever costs the fewest stores. Would "used furthest in the future" do better?

## The language summary

```
class SHAPE {
  public  integer sides : ;
  public  describe ( ) : void ;
} ;

class SQUARE inherits SHAPE {
  private float edge : ;
  public  init ( float e ) : void ;
  public  area ( ) : float ;
} ;

SQUARE :: area ( ) : float ;
do
  return ( edge * edge ) ;
end
```

The complete, runnable version is [`experiments/tour.src`](experiments/tour.src).

| Feature | How it looks |
| --- | --- |
| Variables | `integer n : ;` and `float x : ;`, declared under `local` |
| Arrays | `integer m : [ 3 ] [ 4 ] ;`, with an open first bound allowed in parameters: `integer a [ ]` |
| Classes | data members, member functions, `public` / `private`, multiple inheritance |
| Functions | recursion; scalars by value, arrays and objects by reference; objects can be returned |
| Control flow | `if ( … ) then … else … ;` and `while ( … ) … ;` |
| Operators | `+ - * /`, `and or not`, `== <> < > <= >=` |
| Input / output | `read ( x ) ;` and `write ( x ) ;` |
| Comments | `// line` and `/* block */` |

A few language habits:

- Variables and data members are declared with a colon, even when no array size follows it. Parameters have none.
- `else` is required, but its branch may be empty: `if ( a < b ) then write ( a ) ; else ;`
- An `if` or `while` condition must be a comparison.
- `1.5` is a valid float and `1.50` is not. The scanner tells you why.
- Locals start at zero.

## When things go wrong

Mistakes in spelling or grammar are reported first, with their line and column, and a syntax error stops the compiler before type checking. After that come 33 kinds of semantic error (`E01` to `E33`) and 12 kinds of warning (`W01` to `W12`), sorted by position in the source. One run can show several:

```
6   :3     ERROR    E14   [pass 2] cannot assign a value of type 'float' to a target of type 'integer'
8   :11    ERROR    E01   [pass 2] 'm' is not declared in this scope
```

Compiled programs check themselves too. Integer division by zero, an array subscript out of range, or input that is not a number stops the program with a line number and exit status 1. Float division by zero does not stop the program; it gives an infinity or a NaN.

## Finding your way around

| File | What it does | What it writes |
| --- | --- | --- |
| `scanner.l` | Tokens and the identifier table | |
| `parser.y` | Grammar, syntax tree, compiler driver | `ast.txt` |
| `symtab.c` | One symbol table per scope | `symboltable.txt` |
| `semantic.c` | Declarations and type checking | `semantic_errors.txt` |
| `memory.c` | Object layouts and stack frames | |
| `tac.c` | Three-address code | `code.3ac` |
| `optimize.c` | Basic blocks, next-use information, DAGs | `dag.txt` |
| `codegen.c` | Register allocation and x86-64 output | `program.s` |

Sample programs live in three places: `experiments/` for the programs used above, `tests/` for the front end (several are wrong on purpose), and `tests/codegen/` for programs to run. Each program in `tests/codegen/` lists its expected output in a comment at the top. Four of them read input from a matching `.in` file:

```sh
./compiler tests/codegen/cg09-io.src
gcc -o outputs/program outputs/program.s
./outputs/program < tests/codegen/cg09-io.in
```

## Limits

Petri is for learning and tinkering, not production.

- It targets x86-64 Linux only.
- Integers are 32-bit. `+`, `-` and `*` wrap around on overflow, but dividing the smallest integer by -1 crashes the program.
- An array has at most 8 dimensions and a function at most 16 parameters.
- Optimisation stays inside a basic block.
- There are no strings, no dynamic allocation and no virtual functions.

## License

Released under the [MIT License](LICENSE).
