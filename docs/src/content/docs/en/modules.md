---
title: Modules
description: import, module resolution, and calling functions across modules.
---

## Importing

```agn
import "stdio"
import "math"
```

`import "name"` looks for `name.agn`, searched in this order: the directory of the source file being compiled, then a `stdlib/` directory next to the compiler binary, then `../share/agnostic/stdlib/` relative to the compiler binary (the layout used by installed packages), then the `stdlib/` directory of the source tree the compiler was built from (for a compiler run straight out of its build directory). The first match wins. The lookup does not depend on the current working directory.

## Calling into a module

Every function called from outside its own file needs the `pub` modifier (see [Syntax](/en/syntax/)); a function without it is invisible to importers and is not even type-checked when the file that defines it is loaded as a module. Call an imported function with `module.FunctionName(...)`:

```agn
package main

import "math"
import "stdio"

func main() {
    stdio.Println(math.Max(3, 7))
}
```

## Structs and methods

Every struct declared in an imported module, generic ones included, is visible to the whole program under its own name, without a module prefix and without `pub`. Declaring two structs with the same name anywhere in the program is an error. A method declared in a module needs `pub` (or a capitalized name), like any module function.

```agn
// geo.agn
package geo

struct Point {
    x int
    y int
}

pub func (p Point) Sum() int {
    return p.x + p.y
}
```

```agn
import "geo"

func main() {
    var p Point = Point{x: 2, y: 3}
    var total int = p.Sum()
}
```

## Calling within the same module

A function defined in a module file can call a sibling function in that same file by its bare name, with no module prefix:

```agn
// inside string.agn
pub fn is_empty(s string) bool {
    if len(s) == 0 {
        return true
    }
    return false
}
```

`len` here resolves to `string.len` because both functions are declared in the same file. This resolution is based on the file the call is written in, not on `pub`: an unexported helper cannot be called this way either, because it was never compiled in the first place.

## Import cycles

Modules must not import each other in a cycle. The compiler stops with `error: import cycle: a -> b -> a`. A module imported from several places is loaded once.

## package main

`package main` is not itself a module other code imports; it is the entry point compiled directly, and it does not need `pub` on any of its functions.
