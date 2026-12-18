# fwd_attach: the global-module rewrite of the Linux build

> Part of the Linux documentation. Read [`CONTEXT.md`](CONTEXT.md) first.

How the Linux build makes clang accept the engine's cross-module forward declarations with no annotation in the
sources: it compiles a rewritten copy of each module unit. What the rewrite changes, how it finds the names, the build
steps, and how to test the tool on Windows.

**Code:** `Linux/FwdAttach/fwd_attach.cpp`, `Linux/FwdAttach/global-names.txt`, `Linux/Linux.cmake` (`oc_fwd_attach`,
`oc_fwd_names`, `oc_fwd_attach_copy`), the root `CMakeLists.txt` (`apply_compile_settings`).

**See also:** [CONTEXT.md](CONTEXT.md) (the rules for code), [SourceLayout.md](../RendererVK/SourceLayout.md) (the
RendererVK State partitions and their friend lines).

## Why

A declaration in a named module is attached to that module, and C++20 makes it ill-formed to declare one entity in two
modules. The `*.fwd.ixx` modules forward-declare engine types inside `extern "C++"` (the global module), so every other
declaration of those types, and the out-of-class definitions of their members, must be in the global module too. clang
(19 on) rejects a mismatch; MSVC accepts it. So the sources are written without `extern "C++"` on those declarations,
and the Linux build adds it. Strong ownership is in the mangled names (`_ZNW1A1X...` against `_ZN1X...`), so a compiler
patch that only turns the errors into warnings would link against two different symbols: rejected.

## What the rewrite changes

For each module unit, `fwd_attach rewrite` writes a copy:

* **`extern "C++"` before every namespace-scope declaration of a global name** (after `export`, before a template head):
  `export extern "C++" class Renderer final : ...`, `export extern "C++" struct SDL_KeyboardEvent;`. Not on an explicit
  specialization, not inside an unnamed namespace, not where one is already (an `extern "C++"` block or prefix).
* **`extern "C++" { ... }` around each run of out-of-class member definitions of a global class** (`void Renderer::f()`,
  `inline` bodies below a class, static data members, `struct Owner::Nested { };`). The owner is found under the enclosing
  namespaces and under each `using namespace` of the file (`Link::update` after `using namespace NodeEditor;`). A run ends at any other declaration,
  at a conditional directive and at a namespace boundary, so a file-local helper between two members stays in the module.
* **The copy keeps every line number**: insertions only. After the module line (`module;` or the module declaration:
  nothing may come before it) a `#line` names the source, so errors, `__FILE__` and debug info point at the real file.
* **A quoted include that resolves next to the source** becomes an absolute path (the copy lives elsewhere).

## Which names are global

`fwd_attach scan` parses every `.ixx` / `.cpp` under `Code/` and collects each namespace-scope class, struct, union and
enum declaration with its module (the primary name: partitions count as their module). A name is global when:

1. **a declaration of it is in `extern "C++"`** (the `*.fwd.ixx` blocks, the Settings domains' blocks);
2. **it is declared in two modules** (a forward declaration in one, the definition in another: `ScriptEventManager`,
   forward-declared by Script for a friend line);
3. **no module unit defines it** (a C library type that a module forward-declares: `SDL_KeyboardEvent`, `aiMesh`,
   `VmaAllocator_T`). An explicit specialization counts as a definition of its template.

**`Linux/FwdAttach/global-names.txt` adds names that the rules do not find** (it is empty). A type that is declared only
in its own module (for example `RendererState`, which RendererVK partitions forward-declare for their friend lines) stays
attached to that module and needs no entry.

The parser is a lexer plus a namespace-scope walker, not a compiler: it reads conditionals as Linux does when the
condition is `_MSC_VER`, `_WIN32`, `__clang__` or `__linux__`, and both branches otherwise. A declaration it cannot read
(a class made by a macro) gets no `extern "C++"`, and clang then reports the mismatch at that declaration.

## The build steps

* **`oc_fwd_attach`**: the tool, a host executable with no engine code (no `COMPILE_OPTIONS`, no module scan).
* **`oc_fwd_names`**: `scan` into `Build-Linux/FwdAttach/names.txt`, after any change of a source under `Code/` or of
  `global-names.txt`. Its output is a stamp; `names.txt` is a byproduct written only when the name set changes, so Ninja
  re-stats it and an unchanged set starts no rewrite. (This relies on CMake's restat for byproducts in Ninja.)
* **`oc_fwd_attach_copy(target source var)`** (called by `apply_compile_settings` for each module unit under `Code/`): one
  custom command per file and target, `rewrite` into `Build-Linux/FwdAttach/<target>/<path>`, depending on the source,
  the tool and `names.txt`. The copy is written on every run, so a changed name set recompiles every module unit once.
  Each target has its own copies (`ScriptEditorSim` compiles UI sources too). The module file set's `BASE_DIRS` includes
  the copies' folder only when the build folder is outside the repo (CMake rejects nested base folders; inside the repo,
  the repo root covers it); `CMP0118` makes the generated files visible across directories.
* **The package** (`nix build`): `Linux/nix/source.nix` lists `Linux/FwdAttach`. A flake built from git sees tracked
  files only, so the folder must be added to git before a git-form build.
* Plain sources (`main.cpp`, the vendored imgui-node-editor `.cpp`s) compile as they are.

## Testing the tool on Windows

The tool builds with MSVC as well (`cl /std:c++20 /EHsc /O2 Linux\FwdAttach\fwd_attach.cpp`, from a VS developer
prompt). With no Linux build at hand:

* `fwd_attach check <Code> <reference Code>` compares, declaration by declaration, the attachment the rewrite gives with
  the one a reference copy of the sources gives, its `OC_FWD_ATTACH` macros expanded as the Linux build expanded them
  (`git archive` of a commit that still had the macros). A difference is printed with its file and line. It also prints
  a SUSPECT: a member definition left in the module whose class name is the last part of a global name (an owner the
  parser could not resolve). The `Node` members of `BitPathTrie.ixx` are a known false one (another class of that name).
* `fwd_attach dump <file>`: the declarations the parser finds in one file.
* `fwd_attach scan` / `rewrite` by hand, then a `diff` of the copy against the source.
