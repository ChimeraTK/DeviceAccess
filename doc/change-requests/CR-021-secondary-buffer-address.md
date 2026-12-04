# CR-021: secondaryBufferAddress grammar

Synopsis: Behaviour change: The `secondaryBufferAddress` of a `doubleBuffering`
becomes mandatory and offset-only. A map that states `type` or `channel` on it,
omits its `offset`, or omits the member, stops parsing, as does
`doubleBuffering` on an entry that is not a register with a resolved address.
The same-BAR check disappears. The JSON schema follows.

Baseline: 39c44d7925c7244efe8a8a8c362d5ad42840b0e8

Depends on: CR-018

Status: IMPLEMENTATION REVIEWED

## Requirements

Aspect: `secondaryBufferAddress`. A double-buffered register has two buffers: its
own `address` (the primary) and a second one, given by `secondaryBufferAddress`.
Today a secondary address that resolves to a BAR other than the register's own is
rejected; that rejection goes.

- R1: `secondaryBufferAddress` is mandatory. It gives only `offset`, which is
  required.
  - A `doubleBuffering` without it is rejected.
  - A `secondaryBufferAddress` without `offset` is rejected.
- R2: A `type` or `channel` on a `secondaryBufferAddress` is rejected.
  - The second buffer always lies on the primary's BAR: the parser creates the
    read-only `BUF0` and `BUF1` views of a double-buffered register, and `BUF1`
    copies the primary register's info.
- R3: `doubleBuffering` is rejected on every entry that is not a register with
  a resolved address: a module, also one that inherits an address, and a
  void-typed register.

Aspect: compatibility. The format version stays `1.0`, as in CR-018, and no
migration is provided: a map that states `type` or `channel` on a secondary
address stops parsing.

## Specifications

### JsonAddressSpaceEntry::Address (modified)

Location: src/JsonMapFileParser.cc (modified)

- The struct moves, unchanged, above `DoubleBufferingInfo`: that struct's
  `std::optional<Address>` member needs the complete type.
- Its doc comment names its three uses.
  - An entry's own `address`, where an omitted `type` or `channel` means the entry
    inherits that field from the entry above.
  - The resolved address `getAddress()` returns, which always carries all three
    fields (`type`, `channel`, `offset`).
  - A register's `secondaryBufferAddress`, which carries `offset` only: a `type` or
    `channel` on it is rejected.
- `static size_t barFor(const Address&)` and the
  `ChimeraTK::detail::barFor(AddressType, size_t)` it calls keep their callers and
  stay where they are.

### JsonAddressSpaceEntry::DoubleBufferingInfo (modified)

Location: src/JsonMapFileParser.cc (modified)

- `std::optional<Address> secondaryBufferAddress` (modified).
  - Replaces `SecondAddress secondaryBufferAddress`, which always held a value.
  - The wrapping optional tells an omitted block from a present one, whose
    `Address` then shows whether it gives `offset`.
- `void fill(NumericAddressedRegisterInfo& info) const` (modified).
  - Writes the secondary `offset` into `info.doubleBuffer->address`, the same
    BAR-relative quantity as the register's own `address`. Both members are read
    through `.value()` rather than `->`, so a broken invariant throws instead of
    being undefined behaviour; a comment states that `validate()` guarantees the
    value.
  - The same-BAR check goes. `validate()` owns the grammar, so `fill()` checks
    nothing else.
  - `addSliceWithBufferViews()` stays unchanged: it copies the register info into
    the `BUF1` view and overwrites only the address with the secondary offset, so
    `BUF1` keeps the primary register's BAR.
  - No overlap or range check against the primary buffer is added: a secondary
    offset outside the primary's extent stays undiagnosed, as in the baseline.
  - Channel slices keep shifting the secondary offset by the channel's byte
    offset (`JsonAddressSpaceEntry::createChannelSlices()`); this change does not
    touch it.

### JsonAddressSpaceEntry::DoubleBufferingInfo::SecondAddress (removed)

Location: src/JsonMapFileParser.cc (modified)

- `struct SecondAddress` disappears; `std::optional<Address>` replaces it.
- Its `DMA` type default, its channel `0` default and its `offset` default of
  `0` go with it.

### JsonAddressSpaceEntry (modified)

Location: src/JsonMapFileParser.cc (modified)

- `void validate() const` (modified) adds the double-buffer checks for every entry
  that gives `doubleBuffering`.
  - `doubleBuffering` on an entry that is not a register with a resolved address
    is rejected (R3): a module, and a void-typed register.
  - It rejects a `secondaryBufferAddress` that is missing or gives no `offset` (an
    absent key and an empty block are the same state), and one that gives `type`
    or `channel`.
  - The `offset` check runs first.

### NumericAddressedRegisterInfo::DoubleBufferInfo (modified)

Location: include/NumericAddressedRegisterCatalogue.h (modified)

- The doc comment of `address` states that the value is an offset on the
  register's own `bar`.

### Format documentation (modified)

Location: doc/jmapFormat.dox (modified)

- `\subsection jmap_double_buffering`.
  - `secondaryBufferAddress` is mandatory and gives only `offset`, which lies on
    the primary buffer's BAR.
  - `type` and `channel` on it are invalid.
  - An entry that is not a register with a resolved address is rejected when it
    gives `doubleBuffering`.
  - The example drops the `type` of its `secondaryBufferAddress`. The sentence
    "with the same members as a regular `address`" goes, so the doc no longer
    implies that an omitted `type`/`channel` is inherited there.

### JSON schema (modified)

Location: submodules/jmap-formatter/jmap.schema.json (modified), committed and
pushed on a new branch based on the `jmap-formatter` submodule's `origin/main`;
this repository's pointer (modified) is updated to that commit

- `doubleBuffering` gets a `required` list naming `secondaryBufferAddress`.
- `#/definitions/offset` (new) holds the offset grammar: a non-negative integer
  or a `0x` hex string.
  - `#/definitions/address` and `#/definitions/secondaryBufferAddress` both
    `$ref` it, so the grammar exists once.
  - The description moves here from the `offset` property of
    `#/definitions/address` and is reworded so it fits both uses.
- `#/definitions/secondaryBufferAddress` (new) replaces the `$ref` to
  `#/definitions/address` on `doubleBuffering`'s `secondaryBufferAddress`.
  - It is an object with `properties.offset` pointing at `#/definitions/offset`,
    `required: ["offset"]` and `additionalProperties: false`, so a `type` or
    `channel` is rejected.
  - It keeps the `^_` comment-key allowance of the other definitions.

## Alternatives considered

- Keeping the baseline's completion of an omitted `type`, `channel` and `offset`
  as `DMA`, channel `0` and offset `0`, together with the same-BAR check:
  rejected. The second buffer always lay on the primary's channel, and a
  completed address invented a bar the catalogue cannot hold.
- Leaving `doubleBuffering` on a module unchecked, as in the baseline: rejected.
  `fill()` never consumes a module's block, so it would stay inert and
  unvalidated.
- A schema validation test: rejected. The schema is installed for editors only;
  no parser and no tooling in this repository reads it.
- A dedicated offset-only type for the secondary address: rejected. It would
  ignore a `type` or `channel` the map still gives instead of rejecting it, so
  the optional members of `Address` are what makes R2 enforceable.

## Test plan

Parser cases go into `tests/executables_src/testJsonMapFileParser.cpp`. A rejection
case expects `ChimeraTK::logic_error`; each fault gets its own document, injected
through `parseInjectedInterruptMap`.

- `tests/executables_src/testJsonMapFileParser.cpp` (modified)
  - `TestDoubleBufferingAddressRejected` (new): on `DAQ.MACRO_PULSE_NUMBER` of
    `tests/simpleJsonFile.jmap`, reject a `secondaryBufferAddress` that is
    omitted, lacks `offset`, or gives `type` or `channel`.
    - Each variant writes only the entry's `doubleBuffering` and leaves its own
      `address` untouched: `secondaryBufferAddress` deleted; a block whose
      `secondaryBufferAddress` gives only a `_` comment key; `offset` plus `type`
      `DMA`; `offset` plus `channel` `0`, repeated with `channel` `2`.
    - Covers R1 and R2.
  - `TestVoidRegisterDoubleBuffered` (new): on the void-typed
    `BSP.VOID_INTERRUPT_0` of `tests/simpleJsonFile.jmap`, a complete offset-only
    `doubleBuffering` is rejected. Covers R3 for a void-typed register.
  - `TestModuleDoubleBuffered` (new): reject a complete offset-only
    `doubleBuffering` on a module below `BSP.VOID_INTERRUPT_0` and on a module
    nested in `BSP`, which inherits `BSP`'s address. Covers R3 for modules.
  - `TestDoubleBufferingWithInheritedAddress` (modified): the injected
    `secondaryBufferAddress` becomes `offset` 4608 only, the secondary's own
    offset, which differs from the primary's 4096.
    - Covers the accepted offset-only form under R1. The assertions stay:
      `buf1.address == 4608` pins that `fill()` writes the secondary offset, and
      `buf1.bar == 3 + 13` pins that `BUF1` takes the primary's BAR (channel 3 on
      the DMA base offset 13).
  - `TestIsrDoubleBuffered` (modified): the injected block becomes `offset` 12
    only.
    - The offset-only block passes `validate()`; the case keeps its rejection from
      the ISR child scan, which rejects the auto-generated `BUF0`/`BUF1` children.
  - `TestDoubleBufferDiffBarThrows` (removed): it tests only the removed same-BAR
    check.
- `tests/simpleJsonFile.diffBar.jmap` (removed)
- `tests/simpleJsonFile.jmap`, `tests/muxedDataAccessor.jmap` and
  `tests/groupedDemux.jmap` (modified)
  - Drop the `type`/`channel` of every `secondaryBufferAddress`; R2 rejects them.
    Every dropped value equals the primary's resolved one, so no resolved value
    changes.
  - The suites that read the edited maps re-run unchanged:
    `simpleJsonFile.jmap` (also through `tests/simpleJsonFile.dmap`,
    `tests/dummies.dmap` and `tests/logicalnamemap.dmap`) in
    `testJsonMapFileParser`, `testDoubleBufferAccessor`, `testDeviceToJmap`,
    `testGenericMuxedInterruptDistributor` and
    `testMuxedInterruptDistributorFactory`; `muxedDataAccessor.jmap` in
    `testDataConsistencyRealm`, `testDeviceToJmap`, `testLMapBackendUnified`,
    `testNumericAddressedBackendRegisterAccessor` and
    `testNumericAddressedBackendUnified`; `groupedDemux.jmap` in
    `testGroupedDemultiplexing`.

## Deferred issue

- DI-1 [ACCEPTED] testUioBackendUnified fails in this environment with 'UioMmap
  construction failed'; the test uses no jmap and the failure is an environment
  dependency (kernel UIO device), unrelated to this change request.
- DI-2 [ACCEPTED] src/JsonMapFileParser.cc:161 (doc comment of
  JsonAddressSpaceEntry::Address) still opens with "The same type serves both"
  although the paragraph below now names three uses (own address, resolved
  address, secondaryBufferAddress), so the comment contradicts itself in its
  first sentence. Cosmetic wording only, the comment does name all three uses as
  specified.
- DI-3 [ACCEPTED] include/NumericAddressedRegisterCatalogue.h:79 says "an offset
  on the register's own bar" (lower case), while the same file uses "BAR" at
  line 149 and the new comment in src/JsonMapFileParser.cc uses "BAR" too. The
  wording follows the Specification verbatim ("own `bar`"), so it is a
  document-level wording nit, not an implementation deviation.
- DI-4 [ACCEPTED] The branch carries commit 455c2ee17, a fixup to CR-018's first
  commit that edits
  doc/change-requests/CR-018-per-field-jmap-address-inheritance.md before
  CR-021's first commit. It is outside this change request and touches no code;
  it folds into CR-018 and needs no work here.
