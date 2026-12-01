# CR-018b: reject map members the parser ignores

Synopsis: The format disallows several members that the parser reads past without
objection: on a module, on a void-typed entry, and in a 2D register with its channels
and bit fields. The change rejects them, so a map carrying them stops parsing, and the
format documentation and the schema state the rejected shapes.

Status: IN PROGRESS

This change is split out of CR-018 and depends on it: it shares CR-018's parse, which
deserialises the entries, then rejects the invalid per-entry cases in a single
`validate()` step, and then fills the register info from `const` getters. The parent
links and `getPath()` are CR-018's, so every rejection names the entry. This document
states only which members are rejected because the parser ignores them today, and
nothing about how the other members are inherited.

## Requirements

Aspect: rejected members. Each rule names members the format disallows and the parser
ignores today, together with the entry they are rejected on.

- R1: A register-level `representation` and `channels` are mutually exclusive, so
  either next to the other is rejected.
- R2: A 2D register has no `children`; `children` next to `channels` is rejected.
- R3: `pitch` is given exactly where `channels` are, one rule covering both
  directions: `channels` without `pitch` is rejected, and so is an own `pitch` without
  `channels`, on any entry. An empty `channels` object counts as omitted, for this
  rule and for every rule that mentions `channels`.
- R4: Each channel gives its own `offset`, `0` included; a channel without `offset` is
  rejected.
- R5: A bit field of a channel gives its own `representation`; a bit field without one
  is rejected.
- R6: A void `representation` on a channel or on a bit field is rejected.
- R7: A void-typed entry holds no data, so `channels`, `numberOfElements`,
  `bytesPerElement` and an own `selectedBy` are rejected on it, while an inherited
  `selectedBy` passes through it.
- R8: A module, an entry that gives neither `representation` nor `channels` and has no
  `offset`, gives only `children`: every own member but `children` is rejected,
  `access`, `triggeredByInterrupt`, `numberOfElements`, `bytesPerElement`,
  `doubleBuffering`, `engineeringUnit`, `description` and `selectedBy` among them. Its
  own `selectedBy` is rejected although an inherited one passes through it.

Aspect: compatibility. The format version stays `1.0`, and a map that violates the
rules above stops parsing. None of the rejected shapes was meaningful, so no migration
follows.

## Specifications

### JsonAddressSpaceEntry (modified)

Location: src/JsonMapFileParser.cc (modified)

- `void validate() const` (new): the one rejection step for the parser's own members,
  which `addInfos` calls after recording the links and the path. It rejects, for every
  entry:
  - a `channels` entry without `pitch`, and an own `pitch` without `channels`,
  - an own `representation` next to `channels`,
  - `children` next to `channels`,
  - on a void-typed entry an own `channels`, `numberOfElements`, `bytesPerElement` and
    an own `selectedBy`,
  - on a module every own member but `children`, so `access`, `triggeredByInterrupt`,
    `numberOfElements`, `bytesPerElement`, `doubleBuffering`, `engineeringUnit`,
    `description` and `selectedBy` among them,
  - what `Channel::validate` rejects for each channel and its bit fields.
  - It calls `Channel::validate` once per channel, because only the channel knows its
    own `children`.
  - Every message names the entry by `getPath()` and is a `logic_error`.

### JsonAddressSpaceEntry::Channel (modified)

Location: src/JsonMapFileParser.cc (modified)

- `Channel::offset` becomes `std::optional<size_t>`, so an omitted `offset` is told
  from `0`, which stays valid. `validate()` rejects an omitted `offset` before
  anything reads or compares the optionals.
  - `Channel::fill` dereferences it, `channelsInOffsetOrder()` sorts by its value, and
    the macro reader keeps reading the key `offset` into the optional, where an absent
    key leaves it `std::nullopt`.
- `ChannelChild::representation` becomes `std::optional<Representation>`, so an
  omitted one is told from a given one; `Channel::validate` rejects `std::nullopt`,
  and the schema requires the key.
- `void validate(const RegisterPath& path) const` (new): rejects, for this channel, an
  omitted `offset` and a void `representation`, and for each of its bit fields an
  omitted `representation`.
  - The bit fields are its own `children`, so `JsonAddressSpaceEntry::validate()`
    calls this once per channel instead of identifying bit fields by their position in
    the entry tree.
  - Every message names the entry by `path` and is a `logic_error`.

### Format documentation (modified)

Location: doc/jmapFormat.dox (modified)

- `jmap_2d`: a 2D register has `channels`, not `children`, and no register-level
  `representation`, the two being mutually exclusive. A `channels` entry gives
  `pitch`, and each channel gives its own `offset`.
- `jmap_channel_bitfields`: a bit field gives its own `representation`, and a void
  `representation` is invalid on a bit field as it is on a channel.
- `jmap_modules`: every member but `children` is rejected: `access`,
  `triggeredByInterrupt`, `numberOfElements`, `bytesPerElement`, `doubleBuffering`,
  `engineeringUnit`, `description` and `selectedBy` among them, an own `selectedBy`
  although an inherited one passes through.
- `jmap_interrupts`: `channels`, `numberOfElements`, `bytesPerElement` and an own
  `selectedBy` on a void-typed entry are invalid.

### JSON schema (modified)

Location: schemas/jmap.schema.json (modified)

- The 2D-register block gains `"children": false` and `"representation": false`, since
  a 2D register has neither.
- `channel` and `channelChild`: a `void` `representation` is rejected on both, since
  such a field carries no width to place the range, and a channel requires `offset`.
  `channelChild` requires `representation`, which the parser rejects when omitted.
- `addressSpaceEntry`: the description states that a module gives no member but
  `children`; an own `selectedBy`, `engineeringUnit` and `description` are rejected on
  it as well, because a per-entry schema cannot tell a module from a grouping register
  that inherits its address. The sentence that allows `selectedBy`, `engineeringUnit`
  and `description` on a module goes.
- The void-typed entry: `channels` and the geometry members `numberOfElements` and
  `bytesPerElement` are rejected as new constraints in the `allOf` block, and an own
  `selectedBy` is rejected there as well.

## Test plan

All cases go into `tests/executables_src/testJsonMapFileParser.cpp`. Each loads
`tests/simpleJsonFile.jmap`, or the fixture it names, and applies its mutation through
the shared helper that injects it, writes a temporary file and parses it, as CR-018's
test plan introduces it. A rejection case expects `ChimeraTK::logic_error` and nothing
more. Each case's `Requirement:` line names the `R` bullets it covers, and its
`Necessary:` line states why no other case covers them. Where a rule covers several
members, one case applies those mutations to the same document and expects each of
them to be rejected.

- `TestChannelsWithOwnRepresentationRejected`: a 2D register that also gives a
  `representation` is rejected.
  - Requirement: R1.
  - Necessary: no fixture gives both, and the parser ignored the `representation`.
- `TestTwoDimensionalEntryWithChildrenRejected`: a 2D register that also gives
  `children` is rejected.
  - Requirement: R2.
  - Necessary: no fixture gives both, and the parser iterated the `children`.
- `TestChannelsEntryWithoutPitchRejected`: a `channels` entry without `pitch` is
  rejected.
  - Requirement: R3.
  - Necessary: the schema requires `pitch` next to `channels`, while the parser
    accepted its absence silently.
- `TestPitchWithoutChannelsRejected`: an own `pitch` on an entry that gives no
  `channels`, a module among them, is rejected.
  - Requirement: R3.
  - Necessary: the other direction of the same rule, and no fixture gives a `pitch`
    without `channels`.
- `TestChannelWithoutOffsetRejected`: a channel of a 2D register with its `offset`
  removed is rejected.
  - Requirement: R4.
  - Necessary: `Channel::offset` is uninitialised today, so no fixture reaches the
    rejection, and the schema's requirement was unenforced by the parser.
- `TestBitFieldWithoutRepresentationRejected`: a bit-field child of a channel that
  gives no `representation` is rejected.
  - Requirement: R5.
  - Necessary: no fixture omits one, and `makeChannelInfo` turned such a child into a
    zero-width slice until now.
- `TestVoidRepresentationOnChannelsRejected`: a channel of a 2D register whose
  `representation` is `void`, and a bit-field child of a channel with a void
  `representation`, are rejected, each as its own mutation.
  - Requirement: R6.
  - Necessary: no fixture has a void channel or bit field, and `Channel::fill` would
    emplace a VOID channel with a width instead of rejecting it.
- `TestVoidEntryWithChannelsRejected`: a VOID-typed entry that gives `channels` is
  rejected.
  - Requirement: R7.
  - Necessary: no fixture VOID entry gives `channels`, and the parser ignored them.
- `TestVoidEntryGeometryRejected`: VOID-typed entries giving an own
  `numberOfElements` and `bytesPerElement` are rejected, each as its own mutation.
  - Requirement: R7.
  - Necessary: no fixture VOID entry gives either of the two, and the void branch read
    neither of them.
- `TestVoidEntrySelectedByRejected`: a VOID-typed entry that gives an own
  `selectedBy` is rejected.
  - Requirement: R7.
  - Necessary: the `selectedBy` half of the void rule, separate from the geometry.
- `TestModuleMembersRejected`: each of `access`, `triggeredByInterrupt`,
  `numberOfElements`, `bytesPerElement`, `doubleBuffering`, `engineeringUnit`,
  `description` and `selectedBy` is given on a module in turn, and each mutation is
  rejected. The `selectedBy` mutation sits on a module below a void-typed entry, which
  passes `INTERRUPT` down, so no other rule rejects that map. `pitch` is not among
  them, since `pitch` without `channels` is rejected on any entry.
  - Requirement: R8.
  - Necessary: `MY_INTC` carries none of the members, so each mutation is needed to
    reach its rejection; the members are independent and no other case reaches the
    descriptive ones.

## Deferred issue

- DI-1 [ACCEPTED] Neither `schemas/jmap.schema.json` nor its agreement with the parser
  is tested, so the constraints this document adds to the schema rest on review.
