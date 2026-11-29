---
title: Ownership
description: moves, clone, replace, and swap.
---

Every value has one owner.

## Copied and moved types

Integers, floats, `bool`, enums, raw pointers, and slices are copied. `string` and function values are moved. A struct or array is copied if all its parts are copied, and moved otherwise.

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
