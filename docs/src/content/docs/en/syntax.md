---
title: Syntax
description: Packages, functions, variables, comments, operators, and string literals.
---

## Source files

A source file is one `package` declaration followed by top-level `import` statements and function and struct declarations. Statements are separated by newlines, not semicolons. Indentation is not significant.

```agn
package main

import "stdio"

func main() {
    stdio.PrintlnStr("Hello, World!")
}
```

The entry point is a function named `main` in `package main`.

## Comments

Two forms of line comment, both extending to the end of the line:

```agn
// a comment
# also a comment
```

`/* ... */` is a block comment. It can span lines and does not nest.

## Imports

```agn
import "stdio"
import "math"
```

`use` is accepted as an alias for `import`. See [Modules](/en/modules/) for how import paths resolve to files.

## Functions

```agn
func add(a int, b int) int {
    return a + b
}
```

`fn` is accepted as an alias for `func`. Parameters are `name type`, comma-separated. The return type follows the parameter list with no arrow; omit it for a function that returns nothing.

Functions declared in an imported module need the `pub` modifier to be visible to the importer:

```agn
pub fn Max(a int, b int) int {
    if a > b {
        return a
    }
    return b
}
```

A function whose name starts with a capital letter is also visible. Types need `pub`: see [Modules](/en/modules/#visibility). `pub` has no effect in `package main`.

## Constants

```agn
const SIZE = 16
const MASK u8 = 255
const NAME string = "agn"

func main() {
    const HALF = SIZE / 2
    var buf [HALF]i64
}
```

`const name [type] = value` declares a compile-time constant at the top level or inside a block. The value must be computable at compile time. An untyped integer constant behaves like a literal. A typed constant has that type, and the value must fit in it. Constants cannot be assigned to and have no address. An array size can be an integer literal, a constant, or a `comptime` parameter.

A constant in a module is visible to other modules as `module.Name` if it is declared with `pub` or its name is capitalized.

## Variables

```agn
var x int = 5
var y = 5        // type inferred from the initializer
var z int        // zero value
```

The zero value is `0`, `false`, the empty string, the first variant of an enum, an empty `Box`, or an empty function value. Calling an empty function value stops the program with `fatal error: call of an empty function value`. Struct fields left out of a literal and array elements start with their zero values. A name can be declared once in a block.

`let` is accepted as an alias for `var`. A colon between the name and the type (`var x: int = 5`) is accepted and optional.

Assignment to an existing variable, an array element, a struct field, or through a pointer uses `=` with no `var`:

```agn
x = 6
arr[0] = 6
point.x = 6
*ptr = 6
```

### Block scope

A variable is visible from its declaration to the end of the block that declares it. The bodies of `if`, `else`, `for`, and `match` arms are blocks. An inner block can declare a variable with the same name as an outer one, which hides the outer variable until the block ends. A `comptime` block does not open a scope.

## Line breaks

A line break ends a statement. An expression continues on the next line if the line ends with a binary operator or `=`, or if it is inside parentheses. Parameter and argument lists can span lines, with an optional trailing comma.

```agn
var total int = first +
    second
var result int = sum(
    total,
    1,
)
```

## Operators

Arithmetic: `+`, `-`, `*`, `/`, `%`. Comparison: `==`, `!=`, `<`, `<=`, `>`, `>=`. Logical: `&&`, `||`, `!`. Bitwise: `&`, `|`, `^`, `<<`, `>>`. Cast: `as` (see [Casts](/en/types/#casts)). String concatenation: `++`.

`&&` and `||` evaluate the right operand only when the left one does not decide the result, so `v.len > 0 && v[0] > 0` does not read `v[0]` of an empty `Vec`.

`==` and `!=` work on numbers, `bool`, strings, enums, and pointers. `<`, `<=`, `>`, and `>=` work on numbers and strings. Strings are compared byte by byte. Structs, arrays, boxes, and function values cannot be compared.

Integer division or remainder by zero stops the program with `fatal error: division by zero`, and dividing the smallest signed value by `-1` with `fatal error: integer overflow in division`. A constant zero divisor is a compile error.

```agn
var greeting string = "foo" ++ "bar"
```

`a += b` is short for `a = a + b`. The same form exists for `-`, `*`, `/`, `%`, `++`, `&`, `|`, `^`, `<<`, and `>>`. The left side is a variable, a field, a dereferenced pointer, or an element of an array, `Vec`, or [`Map`](/en/types/#map) indexed by a variable, a number, or a string literal. There are no `++` and `--` increment statements.

`++` takes two strings. To put another value into a string, use [interpolation](#string-interpolation). An expression that is not a call cannot be used as a statement.

There is no operator overloading.

## Literals

Integer literals are decimal (`42`), hexadecimal (`0x2A`), or binary (`0b101010`). There are no octal literals or digit separators. A literal larger than `9223372036854775807` is a compile error. Array literals are written `[a, b, c]`, see [Arrays](/en/types/#arrays). A character literal such as `'a'` is an integer literal with the code of one ASCII character. It accepts the `\n`, `\t`, `\r`, `\0`, `\\`, `\'`, and `\"` escapes. A literal with a decimal point (`3.14`) is an `f64` literal; see [Types](/en/types/). `true` and `false` are `bool` literals.

String literals are double-quoted with `\n`, `\t`, `\r`, `\\`, `\"`, and `\'` escapes. Any other escape is a compile error, and a string literal is at most 65535 bytes:

```agn
var s string = "line one\nline two"
```

A string can be indexed to get the byte at that position, as a `u8`. An index outside the string stops the program with `fatal error: index out of range`. Strings cannot be modified through an index.

```agn
var c int = "hello"[0]   // 104, the byte value of 'h'
```

## String interpolation

A string literal containing `$(expr)` is a template string: the expression is evaluated and its text form is spliced in at that point.

```agn
var name string = "Agnostic"
var n int = 42
stdio.PrintlnStr("hello $(name), value=$(n)")
```

An interpolated expression can carry a format spec after a colon: an optional leading `0` for zero-padding, an optional width, and one of `d` (decimal), `x` (lowercase hex), `X` (uppercase hex), or `s` (string).

```agn
stdio.PrintlnStr("value=$(n:05d)")   // value=00042
```

Template strings are evaluated at runtime. A number, `bool`, string, enum, or pointer can be interpolated. An `f64` is printed with 6 decimal places unless the spec gives a precision, and a `bool` as `true` or `false`.
