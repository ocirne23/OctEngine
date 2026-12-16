# Bindings: the engine-exposure registry

Covers: `ScriptBindings` (`Globals::scriptBindings`): how an engine surface becomes DSL vocabulary. Each exposed member names
its C++ emit template. The document model is in [DSLModel.md](DSLModel.md); the transpiler that fills the templates is in
[CONTEXT.md](CONTEXT.md#the-dsl-subsystem).

Code: `Code/Script/Private/DSL/ScriptBindings.ixx`, `Code/Script/Private/DSL/ScriptBindings.cpp`. The base registrations are
in Entity (`Code/Entity/Private/ScriptContext.cpp`, `registerScriptDslBindings`).

## Exposing an engine surface

* A function that already exists on the ScriptContext ABI (`Code/Script/Public/ScriptAPI.h`) costs one `BindingFunc` row.
* New C++ also needs the ABI's own trio: the X-macro row, the thunk, and the constructor init line in Entity's `Code/Entity/Private/ScriptContext.cpp`.
* The registry has NO built-in content, not even `vec2` / `vec3` / `vec4` or `self`. The engine registers the base vocabulary
  first (`registerScriptDslBindings`, called from `main` before anything reads the registry). Other libraries depend on it.
* `registerStruct` / `registerComponentType` return the `DSLType` they assign, usable at once in a later registration.
  `typeByName` / `componentTypeByName` find an existing type. A function may use only types registered before it, so the
  engine order is vec2, vec3, vec4, quat (`vec3.xy` needs vec2; `quat.rotate` needs vec3).
* **Every registration happens before `build()`.** `build()` makes the sidebar and builtin symbols once, from what is
  registered so far. A later registration exists in the registry but gets no symbols. The Script Editor makes the call.
* Symbols are built for every binding, whatever the document requires. `DSL::requiredComponents` only gates what autocomplete
  offers and what the loader and panel accept.

## Emit templates

* `$r` = the receiver's emitted expression. `$1..$9` = the arguments in callee parameter order. `$*` = the variadic tail: each
  extra argument is preceded by `", "`, so `"ctx->logf($1$*)"` works with or without a tail.
* An object's own functions and members call through the real `ctx->` thunks, for example `"ctx->entitySetEnabled($r, $1)"`.
* A component member (`self.physics`) emits `scriptData-><name>`, a pointer the HOST caches after it allocates `ScriptData`
  (see the require slots in [CONTEXT.md](CONTEXT.md#scriptdata-and-the-required-component-slots)). It is meant to be non-null:
  `//@@require` is the script's promise that the entity has the component.
* `BindingMember`:
  * `writable = false` for a getter-call member (see the rule in CONTEXT.md).
  * `selfOnly = true` for a member of the SCRIPT (`self.data` emits `(*scriptData)`). It is legal only directly on `self`,
    with no path walked. Another entity's components go through `ifexist`.
  * `requiredComponent` gates a component member to scripts that require it. A component type's `componentBit` must equal the
    engine's `EComponentID` bit: it sorts the cached-pointer fields and builds the required-components mask.
* A registered component type is fetched off an arbitrary entity by its `fetchEmit` (for example
  `ctx->entityGetPhysicsComponent($r)`), which `ifexist` uses. It can return null.
* Enforcement against the entity (a script assignable only to entities that have every required component) is future work.

## Sequences, lookups and write-back

* A **sequence** is a read-only iterable view (`foreach Entity child in self.scene`). Its DSL spelling is `<element>[]`. Nothing
  is copied: `countEmit` and `atEmit` (with `$i`) run against the receiver. `atEmit` must be range-safe on its own.
* `beginEmit` (optional) resolves the receiver ONCE into a hoisted local. Use it only when the per-element path does real
  lookup work, such as an array's generation-tagged handle.
* `lookupEmit` is a BOOLEAN over `$r`, `$1` (the key) and `$v` (the bound variable). It is not derived from `countEmit`: a
  bounds check built from the count evaluates the receiver twice, and it is the wrong check for a map whose miss is a key miss.
* Writes through a `ref` binding:
  * `elementSetEmit` is a statement over `$r`, `$1`, `$v`. The copy is written back at block end.
  * `elementRefEmit` (an lvalue over `$r` and `$i`) makes a `ref` binding a C++ reference straight into the storage. It is only
    valid while the hoisted local is, so it needs `beginEmit`.
  * `lookupRefEmit` is the `ifexist` twin: a pointer, null on a miss.
  * Without a writable emit, `ref` on the binding is refused.
* **Optional types** (`registerOptionalType`) are spelled `<value>?`. They are reachable only through `ifexist`, and `lookupEmit`
  is a boolean over `$r` and `$v`, for example `($v = $r->parent) != nullptr`.
* **Namespaces** (`registerNamespace`) are binding objects with no runtime value, such as `math.sin(x)`. Their functions require a
  receiver, which is what keeps them behind the prefix. Their emits never mention `$r`.
* `BindingFunc::mutatesContainer` is a safety rule, not a diagnostic: calling it while a foreach or ifexist reads the same
  container is refused (see the container mutation rule in [CONTEXT.md](CONTEXT.md#the-container-mutation-rule)).

## Entry points

`registerEntryPoint` (`EntryPointDef`) lets the sidebar toggle a DSL function to a ScriptAPI entry point (`OnSpawn`, `Update`,
...).

* `dslParams` are the DSL-visible parameters. They are LOCKED: the editor seeds them on toggle and refuses edits.
* `cppSuffix` is the rest of the real exported signature, verbatim. It covers the parameters no DSLType can represent yet:
  `scriptData`, and on `OnPhysicsEvent` the `other` entity and the 64-bit `contactId`. The leading names and types must match
  `dslParams` exactly.
* `registerMacro` is the `REGISTER_*()` call the transpiler emits after the function. It makes a static build find the entry.
* The generated `cppSuffix` names the concrete `ScriptData*`, while the ABI typedefs take `void*`. The host calls through a
  `reinterpret_cast`, which is valid because both are pointer-sized.

## Types

* A struct has a positional constructor, members and functions. Its functions can return `ThisBinding`, which `build()`
  resolves to that struct's own `DSLType`.
* Arrays get their emit templates composed per element type in `build()`, into storage the registry owns.
* `cppTypeName` is the one mapping from a `DSLType` to C++ (`Entity*` for entities, `const char*` for strings).
* A struct's positional constructor emit may reorder its arguments: `quat` takes (x, y, z, w) and emits glm's (w, x, y, z).
