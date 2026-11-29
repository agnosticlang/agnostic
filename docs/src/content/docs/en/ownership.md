---
title: Ownership
description: moves, clone, replace, and swap.
---

Every value has one owner.

## Copied and moved types

Integers, floats, `bool`, enums without data, raw pointers, and slices are copied. `string`, function values, [`Vec<T>`](/en/types/#vec), [`Map<K, V>`](/en/types/#map), and [`Box<T>`](/en/types/#box) are moved. A struct, [enum with data](/en/types/#variants-with-data), or array is copied if all its parts are copied, and moved otherwise.

## Moves

Initializing or assigning a variable, field, or element, returning a value, building a struct literal, and passing an argument to an `own` parameter or receiver move a value of a moved type. The source variable cannot be used until it is assigned again.

```agn
var a string = "x"
var b string = a
stdio.PrintlnStr(a)        // error: use of moved value 'a'
a = "z"
```

A value moved on any branch of an `if` or `match` counts as moved after it. A loop cannot move a variable declared outside it unless the variable is assigned again before the next iteration. A field or element cannot be moved out of its owner. A parameter without `own` cannot be moved. A closure cannot move a variable it captures.

## clone, replace, swap

- `clone(x)` returns a copy. It works for copied types, strings, and a struct variable whose moved fields are all strings.
- `replace(mut place, value)` stores `value` in `place` and returns the old value.
- `swap(mut a, mut b)` exchanges two values of the same type.

```agn
var name string = replace(mut person.name, "")
```

A function declared with one of these names takes precedence over the built-in.

## Exclusive access

Within one call, overlapping data can be read several times, or passed once as `mut` or `own`. The method receiver counts as an argument. A variable that a function literal argument captures counts as modified.

```agn
f(mut p.x, mut p.y)        // allowed: different fields
f(mut p, p.name)           // error: p.name is part of p
f(mut a[i], mut a[j])      // error: i and j can be equal
f(mut v, v.count)          // allowed: count is copied before the call
```

`swap` is exempt, so `swap(mut a[i], mut a[j])` is allowed.

## Freeing memory

A value is freed when its owner ends:

- a variable at the end of its block, in reverse order of declaration, including when the block is left by `return`, `break`, or `continue`;
- an `own` parameter or receiver at the end of the function;
- the old value of a variable, field, or element when a new one is assigned, after the new one is computed;
- a temporary, such as an intermediate string or a discarded result, at the end of its statement;
- the copies held by an owning closure together with the closure.

A moved variable is left empty, so a value moved on only one branch is freed exactly once. String literals are static and are not freed. There are no user-defined destructors.

Writing through a raw pointer, `*p = value`, also frees the old value at `p`, so `p` must point to a valid value or to zeroed memory.

Within one expression, a value cannot be read in one operand and moved or modified in another: `name ++ take(own name)` and `show(name, take(own name))` are errors.

## unsafe

These operations are allowed only inside an `unsafe` block or an `unsafe func`:

- reading or writing through a raw pointer, `*p`;
- a cast to a pointer type that changes the type, from an integer, a `string`, or another pointer;
- a cast from a pointer to `string`, which copies the bytes up to the first zero byte;
- building a slice from a pointer, `p[low:high]`, where `high` is required and is not checked against the real size;
- calling an `unsafe func`.

```agn
unsafe func first(p *int) int {
    return *p
}

func main() {
    var x int = 5
    unsafe {
        stdio.Println(first(&x))
    }
}
```

Taking an address with `&x` and storing the pointer are allowed anywhere. Move and exclusive access checks apply inside `unsafe` too. The compiler does not track what a raw pointer points to, so the program is responsible for not using it after the value is gone. An `unsafe func` cannot be used as a function value. A value of a moved type cannot be moved out through a pointer; use `clone` or `replace(mut *p, value)`.

A pointer does not convert to `string` implicitly.
