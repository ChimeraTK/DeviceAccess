# CR-022: representation widths and channel words

Synopsis: Behaviour change: The parser derives the width of the word a register
or a channel carries from the element size and from the `representation` it
gives, fixes a `string` at `8`, rejects an own `string` width other than `8`,
and states these rules once, for every place a `representation` appears.

Baseline: 71eb95333cd1e426c78f7476ffb1bc871c586069

Depends on: CR-018, CR-021

Status: IN PROGRESS

## Requirements

Aspect: the word of an element. A `representation` carries a `type` and a `width`
in bits, and the parser writes it into the register info as the word of one
element, a `ChannelInfo`. An own value is one the map states. This document calls
the `bytesPerElement` of an entry or
a channel its element size, in bytes: an entry takes its own, or the parent's
where CR-018 inherits the geometry, and four bytes where neither gives one; a
channel takes its own, four bytes where it omits the member. Eight times the
element size is its element width, in bits. A channel's element size is its own
and never the entry's. The rules below hold wherever a `representation` appears:
on an entry, on a channel and on a bit field of a channel.

- R1: a register that gives neither `representation` nor `channels` has an own
  `address` by CR-018's register definition and gets a fixed-point word whose
  width is its element width.
- R2: a `representation` that omits `width` takes the element width of the entry
  or channel that gives it; a bit field takes the element width of its channel.
- R3: a `string` `representation` is the exception: its width is always `8`,
  whatever the element width, since a character is one byte and the map states no
  character width in bits. An own `width` other than `8` is rejected, on the
  entry's `representation`, on a channel's and on a bit field's alike.
- R4: a channel without a `representation` gets the fixed-point word of R1, at its
  own element width.

Aspect: compatibility. Every map that declares the format version obeys the rules
below, and the maps whose behaviour changes are listed and accepted.

- R5: The format version stays `1.0`, and a map that gives a `width` other than
  `8` on a `string` `representation` stops parsing.
  - An `IEEE754` representation whose omitted `width` resolves to a value other
    than `32` or `64` stops parsing in the existing data-descriptor check.
- R6: The following maps behave differently after the change. These differences
  are accepted, so no migration follows.
  - R1: a register with an own `address`, no `representation` and no `channels`
    gets a word of its element width, not a 32-bit word. CR-018 leaves this case at the
    baseline's 32-bit default; this change alters exactly that.
  - R2: a given `representation` that omits `width` gets its element width
    instead of `32`.
  - R4: a channel without a `representation` gets a word of its own element
    width instead of a 32-bit word.
  - R3: a `string` `representation` that omits its `width` gets `8` instead of
    `32` bits.
- R7: `chimeratk-map-to-jmap` keeps its output parseable: it writes an explicit
  `width` on every fixed-point and IEEE754 representation, so those registers
  keep their word, and omits `width` for `void` and `string`, so a `string` gets
  the fixed `8`.

## Specifications

The parse deserialises the JSON into the entry objects, rejects the invalid
per-entry cases in `validate()` and then fills the register info from the getters,
as CR-018 specifies. The width is resolved in `Representation::effectiveWidth`,
which cannot fail; the only width rejection is the `string` check in `validate()`
below.

### JsonAddressSpaceEntry::Representation (modified)

Location: src/JsonMapFileParser.cc (modified)

- `width` becomes `std::optional<size_t>`, so an own width is told from an
  omitted one; the member initialiser no longer supplies `32`.
- `size_t effectiveWidth(size_t elementWidth) const` (new): the width to emit.
  An omitted `width` is `elementWidth`; an own `width` is returned as given. A
  `string` always resolves to `8`, whatever its own `width` or `elementWidth`.
  - It rejects nothing: `validate()` has rejected an own `string` width other
    than `8` before `fill` runs.
  - `Representation::fill` and `makeChannelInfo` call it, so the width rule of
    R1, R2, R3 and R4 exists once and not per call site.
  - Its result narrows to `ChannelInfo::width`, a `uint32_t`, as in the base.
  - A file-local `constexpr size_t stringWidth = 8` is the one value
    `effectiveWidth` and `validate` use.
- `void fill(NumericAddressedRegisterInfo& info, size_t offset, size_t
  bytesPerElem) const` stays: it takes the width from
  `effectiveWidth(bytesPerElem * 8)` and keeps its `bitOffset` and `isBitRange`
  writes. The register's own channel and every channel of a `channels` entry still
  get their `ChannelInfo` from it through `Channel::fill`.
  - An entry that gives no `representation` passes a default-constructed one to
    `fill`, so R1's word comes from the same resolver.
  - `computeDataDescriptor()` keeps its `IEEE754` width check, which R5 names.
- `Channel::representation` stays a `Representation` by value. A map that omits
  the member leaves the default fixed-point representation, whose omitted `width`
  `effectiveWidth` resolves to the channel's element width (R4).

### JsonAddressSpaceEntry::Channel (modified)

Location: src/JsonMapFileParser.cc (modified)

- `size_t elementWidth() const` (new): `bytesPerElement * 8`, so the slice
  creation and any other caller use the channel's own size without repeating the
  conversion.

### JsonAddressSpaceEntry::validate (modified)

Location: src/JsonMapFileParser.cc (modified)

- It adds the width rejection to CR-018's `validate()`: an own `width` other than
  `8` on a `string` `representation` of the entry, of any channel, or of any bit
  field of a channel (R3).
  - It reads the own `representation` only; `representation` has no inheritance
    getter, as CR-018 specifies.
  - Every message is a `logic_error` and names the entry by `getPath()`, plus the
    channel and the bit field where the fault sits.
- It keeps the clauses CR-018 adds and the double-buffer clauses CR-021 adds.

### JsonAddressSpaceEntry::makeChannelInfo (modified)

Location: src/JsonMapFileParser.cc (modified)

- `makeChannelInfo` keeps its signature and takes the slice's width from
  `Representation::effectiveWidth(wordBits)`.
- The proper-bit-range check before a child slice is created reads the same
  resolved width, so the value that decides whether a child is a bit range is the
  value written into its `ChannelInfo`.
  - The slice's `wordBits` comes from `Channel::elementWidth()`.
    `bytesPerElement` is a `size_t` defaulting to four, so an omitted member is
    that default, not an absent value.

### Format documentation (modified)

Location: doc/jmapFormat.dox (modified)

- `jmap_representation`: a register that omits its whole `representation` and
  gives no `channels` gets a fixed-point word of its element width, not a 32-bit
  word, and a `representation` that omits `width` gets that width. A `string`
  `representation` always has width `8`, and an own `width` on it is valid only as
  `8`. A channel without a `representation` gets a word of its own element width.
  - The existing note that a `fixedPoint` width may be smaller than the element
    width stays; this change adds no check for a larger one.
- `jmap_bitfields` and `jmap_channel_bitfields` keep referring to
  `jmap_representation` for the width; no separate default is stated there.
- The map format version stays `1.0`, so no version text changes (R5).

### JSON schema (modified)

Location: submodules/jmap-formatter/jmap.schema.json (modified), committed and
pushed in the `jmap-formatter` submodule on top of CR-021's schema commit; this
repository's pointer (modified) is updated to that commit

- `width` and the `representation` description: the defaults of
  `jmap_representation` above, including the fixed `8` of a `string` and the
  rejection of an own `width` other than `8` on it. Both sit in the one
  `representation` definition, which the entry, the `channel` and the
  `channelChild` reference, so the rule holds wherever a `representation` appears.
  - The string restriction stays descriptive: the schema gains no conditional
    clause and no new numeric bound.

### chimeratk-map-to-jmap (modified)

Location: tools/chimeratk-map-to-jmap (modified)

- Writes an explicit `width` on every fixed-point and IEEE754 representation, so
  a converted map does not depend on the width default. A `void` representation
  stays `{"type": "void"}` and a `string` omits `width`, since `effectiveWidth`
  fixes it at `8`.
  - The `if width != 32` suppression in `_make_representation` goes: a classic
    width of `32` is written like any other.
  - A converted `string` register changes its word from the classic width to `8`;
    that is R3's fixed width, not an omitted-width default.
  - The other writer, `tools/src/chimeratk-device-to-jmap.cc`, already writes an
    explicit width for non-string and omits it for `string`; it needs no change.

## Test plan

All cases go into `tests/executables_src/testJsonMapFileParser.cpp`. Each loads
`tests/simpleJsonFile.jmap` and applies its mutation through the existing
`parseInjectedInterruptMap`, which writes a temporary file and parses it. A
rejection case expects `ChimeraTK::logic_error` and nothing more. Each case's
`Requirement:` line names the `R` bullets it covers, and its `Necessary:` line
states why no other case covers them; neither appears in the test source. This
change edits no fixture.

- `tests/executables_src/testJsonMapFileParser.cpp` (modified)
  - `TestGoodMapFileParse` (modified): `BSP.SOME_INFO`, a `string` representation
    without an own `width`, asserts `channels[0].width` `8` instead of the base's
    `32`.
    - Requirement: R3, R6.
    - Necessary: it is the only real fixture with a `string` representation, so
      it pins the positive half of R3 that `TestStringWidthEntryRejected` cannot.
  - `TestGeometryInheritanceAndOwnSampleWidth` (modified): the three registers
    with an omitted `representation` width assert `channels[0].width` `16`, `64`
    and `64`, next to their raw types.
    - Requirement: R2, R6.
    - Necessary: the case already varies the element size from the four-byte
      default; without the `width` assertions it only proves the raw type, which
      does not observe the width rule.
  - `TestChannelsEntryWithoutRepresentation`: a `channels` entry with an own
    `address` (an offset, below an address-bearing parent on `DMA` channel 3),
    `bytesPerElement: 8` and `pitch: 8`, with two channels at offsets `0` and
    `2`, each `bytesPerElement: 2`. The first omits its `representation`; the
    second gives only `type: fixedPoint`. Both channels get a `16`-bit word and
    the `int16` raw type, where the base gives `32` and a wrong inheritance from
    the entry gives `64`.
    - Requirement: R4, R2, R6.
    - Necessary: channels without a `representation` already exist in the
      fixtures, but all have four-byte elements, so only a channel element size
      that differs from the entry's and from the four-byte default distinguishes
      R4 and R2.
  - `TestRegisterWithoutRepresentation`: a register with an own `address`,
    `bytesPerElement: 8` and no `representation` gets a fixed-point word of `64`
    bits, where the base and CR-018 give `32`.
    - Requirement: R1, R6.
    - Necessary: registers without a `representation` already exist in the
      fixtures, but all have four-byte elements, so only a non-default element
      size distinguishes R1 from the base's `32`-bit word.
  - `TestStringWidthEntryRejected`: `BSP.SOME_INFO` gets an own `width` of `16`
    on its `string` `representation`, and the map is rejected.
    - Requirement: R3, R5.
    - Necessary: the entry-level clause is one of three separate rejection sites;
      a single case cannot reach the other two after the first throw.
  - `TestStringWidthChannelRejected`: `DAQ/CTRL/status` gets a `string`
    `representation` with `width: 16`, and the map is rejected.
    - Requirement: R3, R5.
    - Necessary: the channel clause is a separate site from the entry and the
    bit field, and no fixture carries a `string` channel `representation`.
  - `TestStringWidthBitFieldRejected`: `DAQ/CTRL/status/ProbeLimiter` gets a
    `string` `representation` with `width: 16`, and the map is rejected.
    - Requirement: R3, R5.
    - Necessary: the bit-field clause is reached only through the channel's
      `children`, and no fixture carries a `string` bit-field `representation`.

## Deferred issue

- DI-3 [ACCEPTED] `submodules/jmap-formatter/jmap.schema.json` and
  `doc/jmapFormat.dox` are not read by any test, so the width rules stated there
  rest on review.
- DI-4 [ACCEPTED] `tools/chimeratk-map-to-jmap` is installed but no test runs it,
  so its output rests on review.
