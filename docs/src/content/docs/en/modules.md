---
title: Modules
description: Folders, imports, visibility, and module resolution.
---

## Modules are folders

A module is a folder. All `.agn` files directly in it form the module, and each of them declares `package` with the name of the folder. The folder can also hold [C++ files](/en/packages/#c-in-modules). Subfolders are separate modules.

```
app/
  main.agn          package main
  geo/
    point.agn       package geo
    area.agn        package geo
    solid/
      cube.agn      package solid
```

## Importing

```agn
import "stdio"
import "geo/solid"
```

`import "path"` looks for the folder `path` in the directory of the source file being compiled, and in the standard library. In a [project](/en/packages/), the directory is the root of the package that contains the import, and a path can also start with the name of a dependency. Every module is looked up from that directory, whichever file imports it. The lookup does not depend on the current working directory. A path consists of names separated by `/`. If both the project and the standard library have the folder, compilation stops with an error.

The standard library is taken from the first of these that exists: `stdlib/` next to the compiler binary, `../share/agnostic/stdlib/` relative to it (the layout of installed packages), and `stdlib/` of the source tree the compiler was built from.

Code refers to an imported module by the last part of its path. `as` gives it another name, which is needed when two imports end with the same name:

```agn
import "geo/solid"            // solid.Cube
import "shapes/solid" as flat  // flat.Square
```

An import applies only to the file it is written in. Importing a module does not make the modules it imports visible.

## Using a module

Functions, constants, and types of a module are written with the module name: `geo.Origin()`, `geo.ORIGIN`, `geo.Point`, `geo.Color.Red`. This includes struct literals, type arguments, and `match` patterns.

```agn
// geo/point.agn
package geo

pub struct Point {
    x int
    y int
}

pub func Origin() -> Point {
    return Point{x: 0, y: 0}
}

pub func (p Point) Sum() -> int {
    return p.x + p.y
}
```

```agn
// main.agn
package main

import "geo"
import "stdio"

func main() {
    var p geo.Point = geo.Point{x: 2, y: 3}
    stdio.Println(p.Sum() + geo.Origin().Sum())
}
```

## Visibility

- Types are visible to other modules only if declared `pub`: `pub struct`, `pub enum`.
- Functions, methods, and constants are visible if declared `pub` or their name starts with a capital letter.
- All fields and enum variants of a visible type are visible.

Everything is visible inside its own module, in all of its files, and is written without a prefix. Two modules can declare the same names.

A method must be declared in the module of its type. A module cannot use declarations of `package main`.

`Option` and `Result` are built in and need no import or prefix.

## Import cycles

Modules must not import each other in a cycle. The compiler stops with `error: import cycle: a -> b -> a`. A module imported from several places is loaded once.

## package main

`package main` is the program being compiled, and `pub` is not needed in it. It is a single file, or all `.agn` files of the root folder of a [project](/en/packages/).
