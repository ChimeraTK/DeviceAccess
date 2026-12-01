# CR-018c: module and void entry members

Synopsis: The parser accepts descriptive, address-bearing and geometry members on
a module and on a void-typed entry, so the change rejects every member those two
cannot carry and states the restriction in the format documentation and the
schema.

Status: IN PROGRESS

This change request is split out of CR-018 (`mhier-agent/CR-018-per-field-jmap-address-inheritance`)
and depends on it: CR-018 defines the register, the grouping entry and the
void-typed entry and states what an address resolution does at a void entry, while
this document defines a module and states only which members the two may give.

## Requirements

Aspect: the members a module and a void-typed entry may give.

- R1: a void-typed entry
  - It holds no data, so `channels`, an own `address`, `numberOfElements`,
    `bytesPerElement`, `pitch` and `doubleBuffering` are rejected.
  - It gives no `selectedBy` of its own, while an inherited one passes through it.
  - `engineeringUnit` and `description` stay allowed on it, although R2 rejects them
    on a module: it describes the interrupt source it represents, while a module
    describes nothing.
  - It must give its own `triggeredByInterrupt`, which gives it `INTERRUPT`. The base
    already rejects a void-typed entry that omits the member, so this rejection is
    unchanged.
- R2: a module, an entry that gives neither `representation` nor `channels` and has
  no `offset`
  - It gives only `children`: every own member but `children` is rejected, `access`,
    `triggeredByInterrupt`, `numberOfElements`, `bytesPerElement`, `doubleBuffering`,
    `engineeringUnit`, `description` and `selectedBy` among them.
  - Its own `selectedBy` is rejected although an inherited one passes through it: a
    selected parent already selects its children.
- R3: compatibility. The format version stays `1.0`, and a map that violates the
  member rules stops parsing. The affected maps are accepted as invalid, so no
  migration follows:
  - a map that gives any member other than `children` on a module,
  - a map that gives a void-typed entry an own `address`, `channels`,
    `numberOfElements`, `bytesPerElement`, `pitch` or `doubleBuffering`, or an own
    `selectedBy`.

## Specifications

### JsonAddressSpaceEntry::validate (modified)

Location: src/JsonMapFileParser.cc (modified)

- `void validate() const` rejects on a void-typed entry and on a module what R1 and
  R2 exclude.
  - On a void-typed entry it rejects an own `channels`, an own `address`,
    `numberOfElements`, `bytesPerElement`, `pitch`, `doubleBuffering` and an own
    `selectedBy`.
  - On a module it rejects every own member but `children`. The base rejects only
    `numberOfElements`, `bytesPerElement`, `pitch`, `doubleBuffering`, `access` and
    `triggeredByInterrupt` there; `engineeringUnit`, `description` and an own
    `selectedBy` join them.
  - `engineeringUnit` and `description` thus stay allowed on a void-typed entry and
    are rejected on a module.
  - The base's rejection of a void-typed entry without an own
    `triggeredByInterrupt` stays, which R1 states as unchanged.

### JSON schema (modified)

Location: schemas/jmap.schema.json (modified)

- `addressSpaceEntry`: the description states that a module gives no member but
  `children`; an own `selectedBy`, `engineeringUnit` and `description` are rejected
  on it as well, because a per-entry schema cannot tell a module from a grouping
  register that inherits its address. The sentence that allows `selectedBy`,
  `engineeringUnit` and `description` on a module goes.
- The void-typed entry: `doubleBuffering`, `channels`, the geometry members
  (`numberOfElements`, `bytesPerElement`, `pitch`) and an own `address` are rejected
  as new constraints in the `allOf` block, and an own `selectedBy` is rejected
  there as well. `triggeredByInterrupt` stays required, as it already is.

### Format documentation (modified)

Location: doc/jmapFormat.dox (modified)

- `jmap_modules`: every member but `children` is rejected: `access`,
  `triggeredByInterrupt`, `numberOfElements`, `bytesPerElement`, `doubleBuffering`,
  `engineeringUnit`, `description` and `selectedBy` among them, an own `selectedBy`
  although an inherited one passes through.
- `jmap_interrupts`: a `doubleBuffering`, `channels`, `numberOfElements`,
  `bytesPerElement`, `pitch`, an own `address` or an own `selectedBy` on a
  void-typed entry is invalid, while `engineeringUnit` and `description` stay
  allowed. Its `triggeredByInterrupt` is mandatory; the base already rejects a map
  that omits it.

## Test plan

The cases go into `tests/executables_src/testJsonMapFileParser.cpp`. Each loads
`tests/simpleJsonFile.jmap`, or the fixture it names, and applies its mutation
through the shared helper that injects it, writes a temporary file and parses it.
A case without `(modified)` or `(removed)` in its title is new, and a rejection
case expects `ChimeraTK::logic_error` and nothing more. Where a rule covers
several members, one case applies those mutations to the same document and expects
each of them to be rejected.

- `TestModuleMembersRejected`: each of `access`, `triggeredByInterrupt`,
  `numberOfElements`, `bytesPerElement`, `doubleBuffering`, `engineeringUnit`,
  `description` and `selectedBy` is given on a module in turn, and each mutation is
  rejected. The `selectedBy` mutation sits on a module below a void-typed entry,
  which passes `INTERRUPT` down, so no other rule rejects that map. `pitch` is not
  among them, since `pitch` without `channels` is rejected on any entry.
  - Requirement: R2.
  - Necessary: `MY_INTC` carries none of the members, so each mutation is needed to
    reach its rejection; the members are independent and no other case reaches the
    descriptive ones.
- `TestVoidEntryWithDoubleBufferingRejected`: a VOID-typed entry that gives
  `doubleBuffering` is rejected.
  - Requirement: R1.
  - Necessary: no fixture VOID entry gives one, and the parser ignored it today.
- `TestVoidEntryWithChannelsRejected`: a VOID-typed entry that gives `channels` and
  a `pitch` is rejected.
  - Requirement: R1.
  - Necessary: no fixture VOID entry gives `channels`.
- `TestVoidEntryWithAddressRejected`: a VOID-typed entry that gives an own
  `address` is rejected.
  - Requirement: R1, R3.
  - Necessary: every fixture VOID entry has none, and the rejection moves from
    `fill` into `validate()`; no case reaches it today.
- `TestVoidEntryGeometryRejected`: VOID-typed entries giving an own
  `numberOfElements` and `bytesPerElement` are rejected, each as its own mutation.
  - Requirement: R1.
  - Necessary: no fixture VOID entry gives either of the two; `pitch` is not among
    them, since `pitch` without `channels` is rejected on any entry.
- `TestVoidEntrySelectedByRejected`: a VOID-typed entry that gives an own
  `selectedBy` is rejected.
  - Requirement: R1.
  - Necessary: the `selectedBy` half of the void rule, separate from the geometry.

No case covers a void-typed entry without its own `triggeredByInterrupt`: the base
already rejects such a map, so it is no change.

## Deferred issue

- DI-1 [ACCEPTED] Neither `schemas/jmap.schema.json` nor its agreement with the
  parser is tested, so the constraints this document adds to the schema rest on
  review.
