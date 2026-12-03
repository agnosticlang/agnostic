---
title: Types
description: The Agnostic type system.
---

## Scalars

| Type | Meaning |
|---|---|
| `i64` | 64-bit signed integer |
| `i32` | 32-bit signed integer |
| `i8` | 8-bit signed integer |
| `u64` | 64-bit unsigned integer |
| `u32` | 32-bit unsigned integer |
| `u8` | 8-bit unsigned integer |
| `f64` | 64-bit floating point |
| `bool` | boolean |
| `string` | string |
| `int` | alias for `i64` |
| `float` | alias for `f64` |

A literal with a `.` (`3.14`) is `f64`; a literal without one (`3`) is `i64`. An integer literal also
takes the type it is used as when its value fits: `var b u8 = 200` and `3.14 + 2` compile,
`var b u8 = 256` does not. `%` and the bitwise/shift operators do not accept `f64` operands.

There is no `char` type; a byte read from a string index or `stdio.ReadChar` is an `int`.

## Type inference

`var x = expr` infers the type of `x` from `expr`. `var x int = expr` declares the type explicitly and checks `expr` against it. A declaration with no initializer (`var x int`) gets the type's zero value.

## Pointers

`&x` takes the address of `x`. A pointer type is written `*T`, and `*p` reads or writes the value it points to. Reading and writing through a pointer requires [`unsafe`](/en/ownership/#unsafe):

```agn
func set(p *int, v int) {
    unsafe {
        *p = v
    }
}

func main() {
    var x int = 5
    var p *int = &x
    unsafe {
        *p = 99
    }
    set(&x, 7)
}
```

`*[N]T` converts implicitly to `*T`, a pointer to the first element.

```agn
var buf [64]u8
var p *u8 = &buf
```

## Arrays

`[N]T` is a fixed-size array of `N` values of type `T`. It can be the type of a variable, field, parameter, or return value. `N` is a positive integer literal, a constant, or a `comptime` parameter.

```agn
const SIZE = 3

struct Grid {
    cells [SIZE][SIZE]int
}

func first(values [3]int) int {
    return values[0]
}

func main() {
    var a = [1, 2, 3]            // [3]i64
    var b [SIZE]u8 = [10, 20, 'a']
    var rows [2][3]int = [
        [1, 2, 3],
        [4, 5, 6],
    ]
    var grid Grid
    grid.cells[1][2] = a[0] + first(rows[1])
}
```

An array literal lists every element. All elements have one type, and integer constants take the type the literal is used as. An empty literal is not allowed. An array declared without a value gets zero elements.

An array is a value: assigning it or passing it makes a copy, or moves it when its elements are moved types. A `mut` parameter changes the caller's array. A value with more than 4096 elements cannot be copied; pass it as `mut` or as a [slice](#slices).

Indexing is checked. A constant index outside the array is a compile error. Any other bad index stops the program with `fatal error: index out of range`.

## Structs

See [Structs](/en/structs/).

## Vec

`Vec<T>` is a growable array that owns its elements. A `Vec<T>` declared without a value is empty. It is a moved type, and its elements are freed with it.

```agn
var names Vec<string>        // empty
names.push("a")
names.push("b")
names[0] = "c"
var last string = names.pop()
var first string = names.remove(0)
var count int = names.len
names.clear()
```

- `v.len` is the number of elements.
- `v.push(value)` adds an element to the end; a moved value is moved in.
- `v.pop()` removes the last element and returns it. On an empty `Vec` it stops the program with `fatal error: pop from an empty Vec`.
- `v.remove(i)` removes the element at `i`, shifts the rest, and returns it.
- `v.clear()` removes all elements.
- `v[i]` reads or assigns an element. Indexes are checked, as for [arrays](#arrays). A moved element cannot be moved out through an index; use `clone`, `replace`, `pop`, or `remove`.
- `v[low:high]` passes a part of the `Vec` as a [slice](#slices).
- `clone(v)` copies a `Vec` whose elements are copied types.

One call or expression cannot use an element or a slice of a `Vec` and also modify that `Vec`, and the index in `v[i][j]` cannot modify `v`. These are compile errors, because growing a `Vec` moves its elements in memory.

If the program declares its own generic struct named `Vec`, type names refer to it.

## Map

`Map<K, V>` is a table of keys and values that owns both. A `Map<K, V>` declared without a value is empty and allocates no memory. It is a moved type, and its keys and values are freed with it.

```agn
var ages Map<string, int>    // empty
ages["anna"] = 30            // adds or replaces
ages["anna"] += 1
if ages.has("anna") {
    stdio.Println(ages["anna"])
}
var old int = ages.remove("anna")
var count int = ages.len
ages.clear()
```

A key is an integer, a `bool`, a `string`, or an enum without data. A value can have any type.

- `m.len` is the number of entries.
- `m[k] = v` adds an entry or replaces its value; a moved value is moved in. A `string` key is moved in too, so write `m[clone(k)] = v` to keep it. If the key was already there, the old value is freed.
- `m[k]` reads the value. A missing key stops the program with `fatal error: key not found in a Map`.
- `m[k] += v` and `m[k].field = v` change an entry that exists. They only read the key, and a missing key stops the program.
- `m.has(k)` is `true` if the key is there.
- `m.remove(k)` removes the entry and returns its value. A missing key stops the program.
- `m.clear()` removes all entries.
- `m.keys()` returns a `Vec<K>` with copies of the keys, in the order they were added. Replacing a value keeps the order. A key that was removed and added again goes to the end.
- `clone(m)` copies a `Map` whose values are copied types. `string` keys are copied.

A moved value cannot be moved out through `m[k]`; use `remove` or `replace`. As with [`Vec`](#vec), one call or expression cannot use `m[k]` and also modify that `Map`.

```agn
var names Vec<string> = ages.keys()
var i int = 0
for i < names.len {
    stdio.Println(ages[names[i]])
    i += 1
}
```

Reading, writing, and removing take constant time on average. `keys` copies every key.

If the program declares its own generic struct named `Map`, type names refer to it.

## Box

`Box<T>` owns one value of type `T` on the heap. `box(value)` makes it; a value of a moved type is moved into the box. A `Box<T>` declared without a value is empty. A box is a moved type, and its value is freed with it.

- `b.value` reads or assigns the value. A value of a moved type cannot be moved out of the box; use `clone` or `replace`.
- `b.isEmpty` is `true` for an empty box.

Reading or writing `value` of an empty box stops the program with `fatal error: access to an empty box`.

A struct cannot contain itself directly, but it can through a box:

```agn
struct Node {
    value int
    next Box<Node>
}

func total(n Node) -> int {
    if n.next.isEmpty {
        return n.value
    }
    return n.value + total(n.next.value)
}
```

A program that declares its own generic struct named `Box` uses that struct in type names.

## Function types

Written `func(T1, T2) -> R`, or `func() -> R` with no parameters, or `func(T1)` with an inferred `void` return. See [Functions and Closures](/en/functions/).

## Casts

`expr as T` converts a value explicitly:

```agn
var big int = 300
var low u8 = big as u8
var half = 7 as f64 / 2.0
var flag int = true as int
var addr u64 = &big as u64
```

| From | To | Result |
|---|---|---|
| integer | integer | truncated to the target width, or extended: sign-extended from a signed type, zero-extended from an unsigned one |
| integer | `f64` | the nearest `f64` value |
| `f64` | integer | truncated toward zero; the value must fit in the target type |
| `bool` | integer | `0` or `1` |
| pointer or `string` | pointer | the same address with the new type; requires `unsafe` |
| pointer | `string` | a copy of the bytes up to the first zero byte; requires `unsafe` |
| pointer | `i64` or `u64` | the address |
| `i64` or `u64` | pointer | the address; requires `unsafe` |

Any other cast is a compile error. There is no cast from a number to `bool`; compare instead (`x != 0`).

`as` binds tighter than the binary operators and looser than the unary ones: `-x as u8` is `(-x) as u8`, and `a + b as i64` is `a + (b as i64)`.

## Type checking rules

A value converts implicitly only in these cases:

- from a numeric type to one that holds every value of it: `i8` to `i32` to `i64`, `u8` to `u32` to `u64`, an unsigned type to a wider signed one (`u8` to `i32`, `u32` to `i64`), and `i8`, `i32`, `u8`, `u32` to `f64`;
- from an integer literal, or a negated one, to any numeric type that holds its value;
- from `*[N]T` to `*T`.

Any other conversion needs an explicit [cast](#casts) or is a compile error. Narrowing (`i64` to `i8`), changing signedness (`i32` to `u32`), `f64` to an integer, and `i64` or `u64` to `f64` all lose values for some inputs, so they are written with `as`. `bool` and numbers do not convert into each other, and pointers do not convert to or from numbers. The conditions of `if` and `for` and the operands of `!`, `&&`, and `||` must be `bool`. `==` and `!=` need operands of compatible types, and `<`, `<=`, `>`, `>=` need numbers or strings.

The two operands of an arithmetic, bitwise, or comparison operator are brought to one type first. An integer literal takes the type of the other operand (`x + 1` with `x i8` is `i8`); otherwise the operand of the smaller type converts to the other one by the rules above (`i8 + i64` is `i64`). Operands that neither rule unifies, such as `i32` and `u32` or `f64` and `i64`, are a compile error. The right operand of `<<` and `>>` is a shift count and can be any integer type.

The error message suggests the cast or comparison to write:

```
error: type mismatch in variable 'n': declared as i64, initialized with bool (convert explicitly with 'as i64')
error: condition must be bool, got i64 (compare instead, e.g. 'x != 0')
error: type mismatch in variable 'b': declared as u8, initialized with i64 (constant 256 does not fit in u8)
error: mismatched operand types f64 and i64 (convert one side explicitly with 'as')
```

## Generics and pattern matching

Generic *structs*, resolved at compile time by monomorphization, exist — see [Generic
structs](/en/structs/#generic-structs). Generic *functions* exist too, via `comptime` parameters instead
of `<...>` syntax, see [Generic functions](/en/comptime/#generic-functions). [`match`](/en/control-flow/#match) works on enums, integers, and `bool`; there is no general pattern matching.

## Enums

```agn
enum Color {
    Red, Green, Blue
}
```

An enum is a distinct type with named variants, written as `Color.Red`. Variants can be separated by commas or newlines. The zero value is the first variant. Values of the same enum can be compared with `==` and `!=`. `c as int` gives the position of the variant, starting at 0. There is no conversion from an integer to an enum. An enum of another module is written as `module.Color.Red` and must be declared `pub enum`.

Use [`match`](/en/control-flow/#match) to branch on an enum.

### Variants with data

A variant can hold values of any type. Write their types in parentheses.

```agn
enum Shape {
    Circle(f64),
    Rect(f64, f64),
    Empty,
}

func area(s Shape) -> f64 {
    match s {
        Shape.Circle(r) {
            return 3.14 * r * r
        }
        Shape.Rect(w, h) {
            return w * h
        }
        Shape.Empty {
            return 0.0
        }
    }
}

func main() {
    var shapes Vec<Shape>
    shapes.push(Shape.Circle(1.0))
    shapes.push(Shape.Rect(2.0, 3.0))
    var total f64 = area(shapes[0]) + area(shapes[1]) + area(Shape.Empty)
}
```

A value is created with the variant name and its data, `Shape.Rect(2.0, 3.0)`; a moved value is moved in. The data is read only through [`match`](/en/control-flow/#match). The zero value is the first variant with zero data.

If any variant has data, the enum differs from a plain one:

- it cannot be compared with `==` or `!=`, converted with `as int`, or interpolated in a template string;
- it is a moved type if any of its data is moved, and its data is freed with it;
- an enum cannot contain itself directly, only through a [`Box`](#box) or a [`Vec`](#vec);
- it takes as much memory as its tag and the data of its largest variant, because the variants share memory;
- `clone` works if its data consists of copied types, strings, `Vec` and `Map` of copied types, structs whose moved fields are strings, and enums that follow the same rule.

Enums cannot be generic.

## Slices

```agn
func sum(s []int) int {
    var total int = 0
    var i int = 0
    for i < s.len {
        total = total + s[i]
        i = i + 1
    }
    return total
}

func clear(s mut []int) {
    if s.len > 0 {
        s[0] = 0
    }
}

func main() {
    var arr [5]int
    var all int = sum(arr[:])
    clear(mut arr[1:4])
}
```

A slice `[]T` is a view into an array or another slice: a pointer to the first element and a length. It exists only as a parameter, `s []T` or `s mut []T`. It cannot be stored in a variable or a struct field, returned, declared `own`, be part of another type, or have its address taken. A slice is made in the argument of a call with `a[low:high]`, which takes the elements from `low` up to, but not including, `high`. A missing `low` is 0, and a missing `high` is the length of `a`. `a` must be the name of an array or a slice parameter. Writing through a `mut` slice changes the underlying array. `.len` is the only field, and it is read-only.

Indexing a slice and slicing are checked at run time. A bad index stops the program with `fatal error: index out of range`, and bad bounds with `fatal error: slice bounds out of range`, both with exit code 2. Bounds are checked against the length of `a`.

Slices cannot be compared, and an array element type cannot be a slice.
