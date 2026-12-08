# CR-022: representation widths and channel words

Synopsis: Behaviour change: A `representation` that omits `width`, and a
register or a channel that omits the whole `representation`, takes the word's
width from its element width. A `string` representation always has width `8`,
and an own `string` `width` other than `8` stops parsing. The rules are stated
once, for every place a `representation` appears, and the format documentation,
the JSON schema and `chimeratk-map-to-jmap` follow them.

Baseline: f8dfe3b111ff3b262791968c829fa412a2f29602

Depends on: CR-018, CR-021

Status: DONE

## Requirements

Aspect: the word of a register or a channel. A `representation` carries a `type`
and a `width` in bits. The parser writes one `ChannelInfo` per register or per
channel, and its `width` member is that register's or channel's word, in bits.
The word is a value width: `rawType` and `elementPitchBits` carry the transport
word, which these rules leave unchanged. An own value is one the map states. This
document calls the `bytesPerElement` of an entry or a channel its element size, in
bytes, and eight times that its element width, in bits. A channel's element size
is its own and never the entry's. The rules below hold wherever a `representation`
appears: on an entry and on a channel.

- R1: an entry with an own `address` (CR-018's register definition) that gives
  neither `representation` nor `channels` gets a fixed-point word whose width is
  its element width.
- R2: a `representation` that omits `width` takes the element width of the entry
  or channel that gives it.
- R3: a `string` `representation` is the exception: its width is always `8`,
  whatever the element width, since a character is one byte and the map states no
  character width in bits. An own `width` other than `8` on it stops parsing.
- R4: a channel without a `representation` gets the fixed-point word of R1, at its
  own element width.

Aspect: compatibility. The base's behaviour is considered a bug wherever it
differs from R1 to R4, so this change considers no compatibility with existing
maps and no migration follows.

Aspect: converter output.

- R5: `chimeratk-map-to-jmap` writes `width` on every fixed-point representation
  and omits it for a `string`, so a converted map parses under R1 to R4 and a
  converted `string` gets the fixed `8`.

## Specifications

### JsonAddressSpaceEntry::Representation (modified)

Location: src/JsonMapFileParser.cc (modified)

- `width` becomes `std::optional<uint32_t>`, so an own width is told from an
  omitted one; the member initialiser no longer supplies `32`.
- `uint32_t effectiveWidth(size_t elementWidth) const` (new): the word in bits. An
  omitted `width` is `elementWidth`; an own `width` is returned as given; a
  `string` resolves to `8`, whatever its own `width` or `elementWidth`.
  - `Representation::fill` and `makeChannelInfo` take the width from it.
- `fill` takes the width from `effectiveWidth(bytesPerElem * 8)` instead of its
  own `width` member.

### JsonAddressSpaceEntry::validate (modified)

Location: src/JsonMapFileParser.cc (modified)

- It adds the width rejection to CR-018's `validate()`: an own `width` other than
  `8` on a `string` `representation` of the entry or of any channel (R3).
  - The message is a `logic_error` that names the entry by `getPath()`, plus the
    channel where the fault sits.

### JsonAddressSpaceEntry::makeChannelInfo (modified)

Location: src/JsonMapFileParser.cc (modified)

- It takes the width from `Representation::effectiveWidth(wordBits)` instead of
  `rep.width`.

### Format documentation (modified)

Location: doc/jmapFormat.dox (modified)

- `jmap_representation` states the width rules of R1 to R4: an omitted `width`
  becomes the element width, a `string` always has width `8` and an own `width`
  on it is valid only as `8`.
  - The `width` description loses its `Default: 32`, and the `representation`
    description loses its 32-bit default sentence.

### JSON schema (modified)

Location: submodules/jmap-formatter/jmap.schema.json (modified), committed and
pushed in the `jmap-formatter` submodule on top of CR-021's schema commit; this
repository's pointer (modified) is updated to that commit

- The `width` and `representation` descriptions state the rules of
  `jmap_representation`.

### chimeratk-map-to-jmap (modified)

Location: tools/chimeratk-map-to-jmap (modified)

- `_make_representation` writes `width` on every fixed-point representation: the
  `if width != 32` suppression and the comment describing it go, so a classic
  width of `32` is written like any other.
- The `ASCII` branch writes `{"type": "string"}` instead of
  `{"type": "string", "width": width}`.

## Test plan

All cases go into `tests/executables_src/testJsonMapFileParser.cpp`. Each loads
`tests/simpleJsonFile.jmap` and applies its mutation through the existing
`parseInjectedInterruptMap`, which writes a temporary file and parses it. A
rejection case expects a `ChimeraTK::logic_error` whose message contains
`getPath()` of the entry that carries the offending `representation`. The
`Requirement:` and `Necessary:` lines are this document's bookkeeping and do not
appear in the test source. This change edits no fixture.

- `tests/executables_src/testJsonMapFileParser.cpp` (modified)
  - `TestGoodMapFileParse` (modified): `BSP.SOME_INFO`, a `string` representation
    without an own `width`, asserts `channels[0].width` `8` instead of the base's
    `32`.
    - Requirement: R3.
    - Necessary: it is the only real fixture with a `string` representation, so it
      pins the positive half of R3.
  - `TestGeometryInheritanceAndOwnSampleWidth` (modified): `OWN_ELEMENT_SIZE`
    asserts `channels[0].width` `16`, `OWN_ELEMENT_COUNT` `64`, and
    `ZERO_ELEMENT_SIZE` `64`.
    - Requirement: R2.
    - Necessary: these registers vary the element size from the four-byte default,
      so only they distinguish R2 from the base's `32`.
  - `TestChannelsEntryWithoutRepresentation` (new): a `channels` entry `CHANNELS`
    below `DAQ/CTRL`, with its own `address` offset `0x200000`,
    `bytesPerElement: 8` and `pitch: 8`, and one channel `CH0` at byte offset `0`
    with `bytesPerElement: 2` and no `representation`. `CH0` gets a `16`-bit word in
    the 2D register and in its slice `<entry>/CH0`, where the base gives `32` and
    the entry's element size would give `64`.
    - Requirement: R4.
    - Necessary: channels without a `representation` already exist in the
      fixtures, but all have four-byte elements, so only a channel element size
      that differs from the entry's and from the four-byte default distinguishes
      R4.
  - `TestRegisterWithoutRepresentation` (new): a register with an own `address`,
    `bytesPerElement: 8` and no `representation` gets a fixed-point word of `64`
    bits, where the base gives `32`.
    - Requirement: R1.
    - Necessary: registers without a `representation` already exist in the
      fixtures, but all have four-byte elements, so only a non-default element
      size distinguishes R1 from the base's `32`-bit word.
  - `TestStringWidthEntryRejected` (new): `BSP.SOME_INFO` gets an own `width` of
    `16` on its `string` `representation`, and the map is rejected.
    - Requirement: R3.
    - Necessary: `TestGoodMapFileParse` pins the accepted `string`, so only this
      case exercises the rejection.
