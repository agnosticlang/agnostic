---
title: Functions and Closures
description: Function values, closures, and capture semantics.
---

## Function values

A function literal has the same parameter and return syntax as a named function, with no name:

```agn
var double func(i64) -> i64 = func(x i64) -> i64 {
    return x * 2
}
```

A named top-level function can also be used as a value, by referring to it by name with no call parentheses:

```agn
func linuxWrite(fd i64, buf i64, len i64) i64 {
    return 1
}

var writer func(i64, i64, i64) -> i64 = linuxWrite
```

## Closures

A function literal captures the variables it references from its enclosing scope. How it captures them depends on where it is written.

A literal written directly as an argument to a parameter without `own` is borrowed by the call. It captures by reference and can change the captured variables:

```agn
var count int = 0
call(func() {
    count = count + 1
})
stdio.Println(count)       // 1
```

A literal that is stored in a variable, field, or element, returned, or passed to an `own` parameter owns what it captures. Copied types are copied into the closure, and moved types are moved into it. Changes made inside the closure stay in the closure and persist between calls:

```agn
func makeCounter() func() -> i64 {
    var count i64 = 0
    var next func() -> i64 = func() -> i64 {
        count = count + 1
        return count
    }
    return next
}

func main() {
    var counter func() -> i64 = makeCounter()
    stdio.Println(counter())   // 1
    stdio.Println(counter())   // 2
    stdio.Println(counter())   // 3
}
```

An owning closure cannot capture a slice, or a parameter of a moved type that the function does not own.

A function parameter without `own`, `f func(i64) -> i64`, is valid only during the call. It can be called and passed to another such parameter, but not stored or returned.

## Calling a function value

```agn
func apply(f func(i64) -> i64, x i64) i64 {
    return f(x)
}

apply(double, 21)
```

## Parameter modes

| Form | Meaning | At the call site |
|---|---|---|
| `x T` | read only | `f(a)` |
| `x mut T` | read and write | `f(mut a)` |
| `x own T` | takes ownership | `f(own a)` |

A plain parameter cannot be assigned to, and its fields and elements cannot be changed. A `mut` parameter changes the caller's variable, field, or element, so the argument must be one that can be modified, with exactly the parameter's type. A slice argument for a `mut` parameter is written `f(mut a[:])`. `own` is required when the argument is a variable or field holding a value that is moved: a `string`, a function, or a struct or array containing one.

Method receivers take the same modes: `(c Counter)`, `(c mut Counter)`, `(c own Counter)`. Nothing is written before the dot at the call site. A method that changes its receiver needs `mut`.

Function literals, and functions used as values, cannot have `mut` or `own` parameters yet.
