---
title: Control Flow
description: if, for, break, and continue.
---

## if / else

```agn
if x > 0 {
    stdio.Println(1)
} else {
    stdio.Println(0)
}
```

Braces are required. The condition must be a `bool`; to test a number, compare it (`if n != 0`). There is no `else if`; an `else` branch that starts with another `if` must nest it in its own block:

```agn
if x % 15 == 0 {
    stdio.PrintlnStr("FizzBuzz")
} else {
    if x % 3 == 0 {
        stdio.PrintlnStr("Fizz")
    } else {
        stdio.Println(x)
    }
}
```

## for

`for` covers every loop form. With a condition, it behaves like a `while` loop:

```agn
var i int = 0
for i < 10 {
    stdio.Println(i)
    i = i + 1
}
```

With no condition, it loops forever until a `break`:

```agn
for {
    if done() {
        break
    }
}
```

`while` and `loop` are accepted as aliases for `for`; the grammar is the same either way, condition or none. There is no C-style three-part `for (init; cond; step)` form and no `for x in range`.

## break and continue

`break` exits the nearest enclosing loop. `continue` skips to the next iteration's condition check. Both are rejected at type-check time outside a loop, and a `break` or `continue` written inside a closure body only sees loops in that closure's own body, not loops in the function the closure is defined inside.

```agn
var found int = 0
var n int = 2
for found < 10 {
    if math.IsPrime(n) == 0 {
        n = n + 1
        continue
    }
    stdio.Println(n)
    found = found + 1
    n = n + 1
}
```

## return

`return` with no value exits a function that returns nothing. `return expr` exits with a value; the function's declared return type and `expr`'s type must be compatible. A function with a return type must return a value on every path, or the program does not compile. A path also ends at `os.Exit` and at a loop with no condition, or the condition `true`, that has no `break`. `main` can be declared without a return type, and then it exits with status 0.

## match

```agn
match color {
    Color.Red {
        stdio.PrintlnStr("red")
    }
    Color.Green, Color.Blue {
        stdio.PrintlnStr("other")
    }
}
```

`match` branches on an enum, integer, or bool value. A pattern is an enum variant, an integer literal or constant, or `true` or `false`. One arm can list several patterns separated by commas. Only the matching arm runs. A match must be exhaustive: it needs every enum variant or both bool values, or an `else` arm. Matching an integer always needs `else`. A repeated pattern is an error. `break` and `continue` inside an arm apply to the enclosing loop. `match` does not bind the fields of `Result` or `Option`.
