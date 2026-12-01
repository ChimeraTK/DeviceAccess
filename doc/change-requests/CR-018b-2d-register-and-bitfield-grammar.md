# CR-018b: 2D register and bit-field grammar

Synopsis: The 2D register and its channels and bit fields get one grammar whose
invalid shapes the parser rejects, and the format documentation and the schema state
that grammar.

Status: IN PROGRESS

This change is split out of CR-018 and depends on it: it shares CR-018's parse, which
deserialises the entries, then rejects the invalid per-entry cases in a single
`validate()` step, and then fills the register info from `const` getters. The parent
links and `getPath()` are CR-018's. This document states only the grammar and
validation of 2D registers and of their channels and bit fields.

## Requirements

- R1: A register-level `representation` and `channels` are mutually exclusive, so
  either next to the other is rejected.
- R2: A 2D register has no `children`; `children` next to `channels` is rejected.
- R3: `pitch` is given exactly where `channels` are, one rule covering both
  directions: `channels` without `pitch` is rejected, and so is `pitch` without
  `channels`. An empty `channels` object counts as omitted, for this rule and for
  every rule that mentions `channels`.
- R4: Each channel gives its own `offset`, `0` included; a channel without `offset` is
  rejected. Its `bytesPerElement` is optional, never inherited, and four bytes where
  omitted.
- R5: The `children` of a channel are bit fields of its element. A bit field gives a
  `representation`, and `engineeringUnit` or `description` where it wants them; its
  address and element size are the channel's. A further member is not the parser's
  check: the schema rejects it.
- R6: A void `representation` on a channel or a bit field is rejected.

Aspect: compatibility. The format version stays `1.0`, and a map that violates the
rules above stops parsing.

- R7: A map stops parsing where it
  - gives `channels` and a register-level `representation` together,
  - gives `children` next to `channels`,
  - gives `pitch` without `channels`, or `channels` without `pitch`,
  - gives a channel without `offset`,
  - gives a void `representation` on a channel or on a bit field.

  Every map that declares the format version obeys these rules, and the maps that stop
  parsing are accepted: none of the shapes was meaningful before, so no migration
  follows.

## Specifications

### JsonAddressSpaceEntry (modified)

Location: src/JsonMapFileParser.cc (modified)

- `bool isRegister() const` (new): true where `representation` is present (a void one
  included), or where it gives or inherits an `offset`. An entry with neither is not a
  register, and `addInfos` only recurses into it.
- `void validate() const` (new): the one rejection step for the parser's own members,
  which `addInfos` calls after recording the links and the path. It rejects, for every
  entry:
  - a `channels` entry without `pitch`, or an own `pitch` without `channels`,
  - an own `representation` next to `channels`,
  - `children` next to `channels`,
  - what `Channel::validate` rejects for each channel and its bit fields, which
    `validate()` calls once per channel, because only the channel knows its element
    width, its `children` and the selector it carries.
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
  - The bit field's slice is a copy of the channel slice, with `engineeringUnit` and
    `description` taken from the bit field itself.
- `void validate(const RegisterPath& path, const RegisterPath& selectedBySource,
  NumericAddressedRegisterInfo::Access access) const` (new): rejects, for this
  channel, an omitted `offset` and a void `representation`, and for each of its bit
  fields an omitted `representation`.
  - The channel is the only place that knows an element width and its own `children`,
    so `JsonAddressSpaceEntry::validate()` calls this once per channel instead of
    identifying bit fields by their position in the entry tree.

### Format documentation (modified)

Location: doc/jmapFormat.dox (modified)

- `jmap_2d`: a 2D register has `channels`, not `children`, and no register-level
  `representation`, the two being mutually exclusive. A `channels` entry gives
  `pitch`, and each channel gives its own `offset`.
- `jmap_channel_bitfields`: a bit field must give a `representation`, and a further
  member on it is invalid.

### JSON schema (modified)

Location: schemas/jmap.schema.json (modified)

- The 2D-register block gains `"children": false` and `"representation": false`, since
  a 2D register has neither.
- `channel` and `channelChild`: a `void` `representation` is rejected on both, since
  such a field carries no width to place the range, and a channel requires `offset`.
  Its description states that the channel supplies the address and the element size.
  It requires `representation`, which the parser rejects when omitted.

## Test plan

All cases go into `tests/executables_src/testJsonMapFileParser.cpp`. Each loads
`tests/simpleJsonFile.jmap` and applies its mutation through the shared helper that
injects it, writes a temporary file and parses it, as CR-018's test plan introduces
it. A case expects `ChimeraTK::logic_error` and nothing more. Each case's
`Requirement:` line names the `R` bullets it covers, and its `Necessary:` line states
why no other case covers them.

- `TestChannelsWithOwnRepresentationRejected`: a 2D register that also gives a
  `representation` is rejected.
  - Requirement: R1 (`channels` and `representation` are mutually exclusive).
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
- `TestPitchWithoutChannelsRejected`: an own `pitch` on a register that gives no
  `channels` is rejected.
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

## Deferred issue

- DI-1 [ACCEPTED] Neither `schemas/jmap.schema.json` nor its agreement with the parser
  is tested, so the rule that only the schema states, the rejection of a further
  member on a bit field, rests on review.
