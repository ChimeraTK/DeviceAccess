# CR-018a: representation widths and channel words

Synopsis: The parser derives the width of the word a register or a channel
carries from the element size and from the `representation` it gives, and states
that one rule once, for every place a `representation` appears.

Status: IN PROGRESS

This change is split out of CR-018
(`doc/change-requests/CR-018-per-field-jmap-address-inheritance.md`) and depends on
it: it shares that change's parse, which deserialises the entries, then rejects the
invalid per-entry cases in a single `validate()` step, and then fills the register
info from `const` getters. It uses CR-018's `validate()` and `Channel::validate()`,
its `getPath()` for the rejection message and its element-size getters. This
document adds the `effectiveRepresentation` helper and states only how the width of
a word
follows from the element size and the `representation`. It changes behaviour that
the base, the code at the branch's merge base, fixes at 32 bits for every
`representation` that omits its `width`, and it lets a register that inherits its
address omit its `representation`, which the base rejected. Both documents stay on
one branch until this one moves to a branch of its own.

## Requirements

Aspect: the word of an element. A `representation` carries a `type` and a `width`
in bits, and the parser writes it into the register info as the word of one
element. This document calls the `bytesPerElement` of an entry or a channel its
element size, in bytes, four bytes where the member is omitted, and eight times
the element size its element width. A channel's element size is its own and never
the entry's. The rules below hold wherever a `representation` appears: on an
entry, on a channel and on a bit field of a channel.

- R1: a register that gives neither `representation` nor `channels` gets a
  fixed-point word whose width is its element size in bits.
- R2: a `representation` that omits `width` takes the element size in bits.
- R3: a `string` `representation` is the exception: its width is always `8`,
  whatever the element size, since a character is one byte and the map states no
  character width in bits. An own `width` other than `8` is rejected, on the
  entry's `representation`, on a channel's and on a bit field's alike.
- R4: a channel without a `representation` gets the fixed-point word of R1, at its
  own element size.
- R5: a bit field may omit its `bitShift`, which is then `0`, and its `width`,
  which is then the element width of its channel.

Aspect: compatibility. Every map that declares the format version obeys the rules
below, and the maps whose behaviour changes are listed and accepted.

- R6: The format version stays `1.0`, and a map that gives a `width` other than
  `8` on a `string` `representation` stops parsing.
- R7: The following maps behave differently after the change. These differences
  are accepted, so no migration follows.
  - A register without a `representation` gets a word of its element size in bits,
    not a 32-bit word, and one that inherits its address parses, where the base
    rejected it for want of a `representation`. A given `representation` that omits
    `width` gets its element size in bits instead of `32`.
  - A channel without a `representation` gets a word of its own element size
    instead of a 32-bit word, and so does a channel's `representation` that omits
    `width`.
  - A `string` `representation` that omits its `width` gets `8` instead of 32
    bits.

## Specifications

The parse deserialises the JSON into the entry objects, rejects the invalid
per-entry cases in `validate()` and then fills the register info from the getters,
as CR-018 specifies. The width part below adds no second rejection step: the
getters resolve the width and never reject, and the one rejection a width needs
sits in the `validate()` clauses named here.

### JsonAddressSpaceEntry::Representation (modified)

Location: src/JsonMapFileParser.cc (modified)

- `width` becomes `std::optional<size_t>`, so an own width is told from an
  omitted one; the member initialiser no longer supplies `32`.
- `Representation::fill` goes: `effectiveRepresentation` supplies the width, `fill`
  creates the register's own channel, and each channel's `fill` and
  `makeChannelInfo` take the resolved representation from `fill`, so one path
  serves the register and its channels.
- A `string` type has width `8`, and `validate()` rejects an own `width` other
  than `8`: for the entry's own `representation` there and, through
  `Channel::validate`, for a channel's and a bit field's.

### JsonAddressSpaceEntry::effectiveRepresentation (new)

Location: src/JsonMapFileParser.cc (modified)

- `Representation effectiveRepresentation(const std::optional<Representation>&
  given, size_t elementBits) const` (new): the given representation with its
  omitted `width` set to `elementBits`, or `8` for a `string`; where the entry
  gives none, a fixed-point representation of `elementBits`. `fill` and the slice
  creation both use it, so the width default of R1, R2 and R4 exists once and not
  per call site.
  - It takes the element width as an argument, so it serves the entry and a
    channel alike: the caller passes the element size it resolved, times eight.
  - It rejects nothing: `validate()` has established the entries before `fill`
    runs, the string rule of R3 included.

### JsonAddressSpaceEntry::fill (modified)

Location: src/JsonMapFileParser.cc (modified)

- Where the entry gives no `channels`, it creates the register's own channel from
  `effectiveRepresentation` above, which supplies the fixed-point word of an entry
  that gives none (R1) and the `width` an own `representation` omits (R2). A
  `channels` entry creates its channels through `Channel::fill`, to which `fill`
  hands the resolved representation as well.
  - It hands `effectiveRepresentation` the entry's element width, which the
    geometry getters of CR-018 resolve as the element size in bytes times eight.

### JsonAddressSpaceEntry::validate (new)

Location: src/JsonMapFileParser.cc (modified)

- It rejects an own `width` other than `8` on its own `string` `representation`
  (R3), and calls `Channel::validate` once per channel, which rejects the same on
  a channel's and on a bit field's.
  - It reads the own `representation` only, so a `string` width is not checked
    twice: `representation` has no inheritance getter, as CR-018 specifies.
  - Every message names the entry by `getPath()` and is a `logic_error`, as
    CR-018 states.

### Slice creation and makeChannelInfo (modified)

Location: src/JsonMapFileParser.cc (modified)

- Channel and bit-field slices are created for every register with `channels`, and
  both take the width default from `effectiveRepresentation` and pass its result
  to `makeChannelInfo`, so the word default of R1, R2 and R4 exists once and not
  separately for the register and the channel. `makeChannelInfo` thus serves the
  slice creation only, the register's channels having come from `Channel::fill`.
  - The channel's element width is its own `bytesPerElement` times eight, four
    bytes where it omits the member.

### JsonAddressSpaceEntry::Channel (modified)

Location: src/JsonMapFileParser.cc (modified)

- `void fill(NumericAddressedRegisterInfo& info, const Representation&
  resolvedRepresentation, const
  std::optional<NumericAddressedRegisterInfo::SelectedBy>& carriedSelector) const`
  (new), of which this document states the representation
  part: it emplaces the channel's single `ChannelInfo` from
  `resolvedRepresentation`, next to the channel's own `bytesPerElement` and the
  carried selector that CR-018 specifies.
  - `JsonAddressSpaceEntry::fill` applies `effectiveRepresentation` to the
    channel's own `representation` and its element size before it calls this, so a
    channel without a `representation` gets the fixed-point word of its element
    size (R4); the word default exists once.
- `void validate(...) const` (new), of which this document states the width
  clauses: it rejects an own `width` other than `8` on a `string`
  `representation` of the channel or of one of its bit fields. The rest of its
  rejections is CR-018's.
  - The channel is the only place that knows its own `children` and its element
    size, so the string rule of R3 for a bit field is checked here and not at the
    entry.
  - An omitted `width` on a bit field is no rejection: it is the element width
    (R5).

### Format documentation (modified)

Location: doc/jmapFormat.dox (modified)

- `jmap_representation`: a register that omits its whole `representation` and
  gives no `channels` gets a fixed-point word of its element size, not a 32-bit
  word, and a `representation` that omits `width` gets that width. A `string`
  `representation` always has width `8`, and an own `width` on it is valid only as
  `8`. A channel without a `representation` gets a word of its own element size.
- `jmap_channel_bitfields`: `bitShift` is optional and `0` where omitted, and
  `width` is optional and the element width where omitted. That the bit field must
  give a `representation` is CR-018's.

### JSON schema (modified)

Location: schemas/jmap.schema.json (modified)

- `width` and the `representation` description: the defaults of
  `jmap_representation` above, including the fixed `8` of a `string` and the
  rejection of an own `width` other than `8` on it. Both sit in the one
  `representation` definition, which the entry, the `channel` and the
  `channelChild` reference, so the rule holds wherever a `representation` appears.

### chimeratk-map-to-jmap (modified)

Location: tools/chimeratk-map-to-jmap (modified)

- Writes an explicit `representation` with its `width`, except for a `string`,
  whose `width` it leaves out because the parser fixes it at `8`. So no register
  changes its word by an omitted `width`.

## Test plan

All cases go into `tests/executables_src/testJsonMapFileParser.cpp`, each loading
`tests/simpleJsonFile.jmap`, or the fixture it names, and applying its mutation
through the mutation helper CR-018 adds, which injects it, writes a temporary file
and parses it. A rejection case expects `ChimeraTK::logic_error` and nothing more.
Each case's `Requirement:` line names the `R` bullets it covers, and its
`Necessary:` line states why no other case covers them; neither appears in the
test source. This change edits no fixture.

The register's own word is asserted by the cases that stay with CR-018,
`TestGoodMapFileParse` and `TestGeometryInheritanceAndOwnSampleWidth`, whose width
assertions belong to this document. They are not repeated here, since both
documents share a branch until this one moves to its own.

- `tests/executables_src/testJsonMapFileParser.cpp` (modified)
  - `TestChannelsEntryInheritsAddressBecomesRegister` (shared with CR-018): the
    case builds an address-less `channels` entry below an address-bearing parent
    on `DMA` channel 3, whose `bytesPerElement` differs from a channel's default.
    This document asserts the words of its channels: a channel that omits its
    `representation` gets a fixed-point word of its own element size, not the
    parent's, and a channel that gives a `representation` with only its `type`
    gets its own element size as its `width`. The address, geometry and slice
    assertions of the case are CR-018's.
    - Requirement: R4, R2, R7.
    - Necessary: every `channels` entry in the existing maps gives each channel a
      `representation`, so a channel's word default and a channel `representation`
      without `width` are untested; the parent's element size differs from the
      channel's default, so a channel that wrongly inherited it fails.
  - `TestRegisterWithoutRepresentation`: a parent with an own `address` and
    `bytesPerElement: 8`, whose address-less child gives no `representation` and gets
    a fixed-point word of `64` bits where the base rejected it; and a top-level
    register with an own `address`, `bytesPerElement: 8` and no `representation`,
    which gets a `64`-bit word instead of the base's `32`.
    - Requirement: R1, R7.
    - Necessary: no fixture leaves out a `representation`, and the element size
      differs from the four-byte default, so a `32`-bit word or a word of the wrong
      size fails.
  - `TestStringWidthRejected`: a `string` `representation` that gives a `width`
    other than `8` is rejected, on the entry's own, on a channel's and on a bit
    field's `representation` alike.
    - Requirement: R3, R6.
    - Necessary: a string's width is fixed at `8`, and a map that states any other
      width must not be overridden silently. The base applied the string width to
      channels and bit fields too, so a rule enforced only on the entry would let
      a channel through.
## Deferred issue

- DI-1 [FOLDED-IN] `makeChannelInfo` needs the resolved width, which its own
  signature does not carry; folded in as the resolved representation the slice
  creation passes from `effectiveRepresentation`.
- DI-2 [ACCEPTED] The register's own word is asserted only by the cases that stay
  with CR-018, `TestGoodMapFileParse` and
  `TestGeometryInheritanceAndOwnSampleWidth`, so the register half of R1 and R2
  rests on those cases until the two documents share one branch, and on review
  for the time being.
- DI-3 [ACCEPTED] `schemas/jmap.schema.json` and `doc/jmapFormat.dox` are not read
  by any test, so the width rules stated there rest on review.
