# CR-018: per-field inheritance of JMAP addresses

Synopsis: Behaviour change: The parser resolves the values an entry takes from its
ancestors ad hoc, and differently per value. The change gives each inherited value
one rule, resolves it in a `const` getter, and rejects the invalid cases in a single
`validate()` step, apart from two checks that cannot move into it: the BAR comparison
of a doubly buffered register, which needs both addresses, and the checks across
registers that `Imp::parse` makes after the parse. `chimeratk-map-to-jmap` writes the
values a converted map would otherwise resolve.

Depends on: CR-020
Baseline: b9c845c9b

Status: DONE

## Requirements

Aspect: inheritance. The values R1 to R4 name are inherited. `selectedBy`
keeps the base's inheritance; every other member is the entry's own or the parser's
default.

- The terms below are used in this document:
  - **entry**: an object in `addressSpace` or in a `children` object.
  - **parent**: the entry whose `children` hold this entry.
  - **top-level entry**: an entry that has no parent.
  - **own value**: a value an entry gives itself.
  - **inherited value**: a value an entry takes from its parent. Inheritance repeats
    up the chain, so a parent that gives no value of its own passes on the one it
    inherited.
  - **base**: the code at the branch's merge base.
  - **void-typed entry**: an entry whose `representation` has the `type` `void`.
  - **register**: an entry that gives a `representation` (a void one included), or
  that gives an own `address`.
  - **module**: an entry that is no register, so it gives neither `representation` nor
  an own `address`. A `channels` entry is a register, since R1 makes it give its own
  `address`.
  - **selector**: the `selectedBy` an entry or a channel declares; it reads the channel
  only while a register above it holds the given value.
  - **slice**: a read-only register the parser creates for one channel of a 2D register,
  or for one bit field of such a channel, and which the catalogue exposes beside the
  2D register itself.

- R1: `address`
  - An omitted `address` is inherited as a whole, `offset` included.
  - An own `address` must give `offset`; a map that omits it is rejected. Only
    `type` and `channel` may be omitted in it, and they are inherited.
  - An own `type` drops the inherited `channel`; an omitted `channel` is then `0`,
    since a channel means something different per `type`.
  - An own `channel` is kept, whatever the `type` resolves to.
  - Where no entry above gives an address, `type` is `IO` and `channel` is `0`.
  - A `channels` entry gives its own `address`, and its channel slices are created
    there; a map that omits it is rejected.
- R2: `access` and `triggeredByInterrupt`
  - The pair is inherited together: an entry that gives neither takes the parent's
    `access`, and with it the parent's `triggeredByInterrupt` and the `INTERRUPT`
    access that implies.
  - An own `access` suppresses the inheritance: the entry keeps its own access and
    inherits no `triggeredByInterrupt`, so no interrupt id reaches it.
  - An entry that gives both an own `access` and an own `triggeredByInterrupt` is
    rejected, whatever its kind: the two are mutually exclusive.
- R3: the geometry, `numberOfElements` and `bytesPerElement`
  - Both are inherited only where the entry omits its whole `address` and gives no
    `channels`; otherwise the entry's own values apply, one element and 4 bytes
    where it omits them.
  - An own `bytesPerElement` sets the element pitch from its own size; the pitch is
    not taken over from above.
  - A `bytesPerElement` of `0` is no value: it means not given, as in the base, so the
    entry falls back as for an omitted one.
- R4: a void-typed entry
  - It holds no data, so it has no `offset`, and it gives none to its children: for
    the address, its children are in the position of top-level entries.
  - It needs no own `triggeredByInterrupt`: it takes the id from above like any
    entry, and where none resolves it is a void register without an interrupt.
  - It passes `access`, `triggeredByInterrupt` and `selectedBy` on, which an
    interrupt source needs no address for, so its children inherit all three. An
    address-bearing child that gives neither `access` nor an id is therefore an
    `INTERRUPT` register on the source's id.

Aspect: compatibility. The map format is not yet used in production, so
incompatibilities are accepted: the format version stays `1.0`, and no migration
follows.

Aspect: documentation and tools. The format documentation and the conversion tool
follow the rules above. The JSON schema lives in the `submodules/jmap-formatter`
submodule, which is canonical, and states the superseded rules; updating it is
deferred (DI-15).

- R5: `doc/jmapFormat.dox` states every inheritance rule above, each rule in the
  section of the member it concerns.
- R6: `tools/chimeratk-map-to-jmap` writes the values a converted map would
  otherwise resolve, so that map does not depend on inheritance: `type` and `access`
  on every register it writes, and `triggeredByInterrupt` instead of `access` on a
  register it marks interrupt-driven. The geometry and the selector need no writing,
  since every register the tool writes gives an own `address`, and the selector
  inheritance is unchanged.

## Specifications

The parse runs in three steps, kept apart. The JSON deserialises into the entry
objects, `validate()` then rejects every invalid per-entry case in one place, and
only then `fill()` copies the data into the register info, taking each value from a
getter. The getters resolve inheritance and never reject: they assume valid entries,
which `validate()` has established, and `addInfos` has linked their parents
beforehand. `JsonMapFileParser::Imp::parse` keeps its checks across registers after
the parse, since a per-entry validator cannot make them.

### JsonAddressSpaceEntry (modified)

Location: src/JsonMapFileParser.cc (modified)

The bullets pair each data member with its getter, then `fill()`, `validate()` and
`addInfos()`. Every getter bullet gives the signature and names the result as an own
value or a resolved one; a resolved value states its inheritance rules in
sub-bullets.

- Data members of `JsonAddressSpaceEntry` itself become private and keep their JSON
  key names.
  - Each of them carries a `// NOLINT(readability-identifier-naming)` comment, since
    the macro derives the key from the member name and the project's naming rule
    would otherwise reject the member.
  - Every getter starts with `get`, so a member and its getter cannot share a name.
    The nested JSON shapes (`Address`, `Representation`, `Channel`, `ChannelChild`,
    `DoubleBufferingInfo`) keep their names and their macro reader. Of them, `Address`
    doubles as the return type of `getAddress()`; the others are reached only through
    `fill`.
  - All inheritance is resolved by `const` getters that consult `_parent`, and each
    rule is stated in one getter only. The only non-`const` steps are the recursion
    in `addInfos` recording `_fullPath` and each child's parent link.
  - A value the map does not give is `std::nullopt`. `0` never stands for an absent
    value, except for `pitch` and `bytesPerElement`, which keep the base's meaning of
    `0`: not given, and for the geometry a void entry resolves, which is `0` because
    the entry holds no data (R4).
  - `_parent` and `_fullPath` are not JSON keys, so they are absent from the macro's
    key list and are neither read from nor written to JSON.
- `const JsonAddressSpaceEntry* _parent` (new): the direct parent entry, and
  `nullptr` at the top level.
  - The recursion in `addInfos` assigns `_parent` on every child where it recurses,
    so a getter always finds a complete chain.
  - The assignment is the only place that links an entry, so it asserts that the entry
    it links has no `_parent` yet, which catches a child linked twice. An entry the
    descent never reaches has `_parent == nullptr` and resolves the top-level defaults,
    as a top-level entry does.
  - The pointer refers into the tree of entries, which `parse` owns for the whole
    parse, so a parent outlives its child and no pointer leaves the tree.
- `RegisterPath _fullPath` (new): the entry's fully qualified path.
  - `addInfos` records it from its `name` and `parentName` arguments, with the dotted
    alt separator, before it calls `validate()`, so every rejection message names the
    entry.
- `const RegisterPath& getPath() const` (new): own value.
  - It returns `_fullPath`, the entry's fully qualified path.
  - It replaces the `name` and `parentName` arguments of `fill`, and is what the
    error messages and `info.pathName` use.
- `std::optional<Address> address` (modified): an omitted `address` is a
  `std::nullopt` and an `address: {}` is a present value whose fields are all omitted.
  - `AddressType` (`IO`/`DMA`) stays parser-local, having no catalogue counterpart.
- `std::optional<Address> getAddress() const` (new): resolved value;
  `std::nullopt` where no address applies.
  - It is `_parent->getAddress()` where the entry gives no `address`, and
    `std::nullopt` where `_parent` is null, so an entry without an own `address`
    and with no entry above giving one resolves none.
  - An own `address` takes `type` and `channel` from `_parent->getAddress()` where
    that resolves one, and is `IO` and channel `0` otherwise, `_parent` null
    included: this is R1's default where no entry above gives an address, so a
    top-level entry with an own `address`, a `channels` entry for instance,
    resolves `IO` and `0` rather than `std::nullopt`.
  - An own `type` replaces that pair by its type and channel `0`.
  - An own `channel` replaces the inherited channel.
  - `offset` is always the own one, so a present result carries all three fields;
    `validate()` rejects an own `address` without it.
  - It is `std::nullopt` where `isVoid()` holds, whatever `_parent->getAddress()`
    gives, so the search stops at a void entry and its children find no address.
- `std::optional<Representation> representation` (modified): the map's absence is
  `std::nullopt`, while a void `representation` stays a present value. Its `type`
  uses the catalogue's `NumericAddressedRegisterInfo::Type`; the parser's
  `RepresentationType` enum goes, since the two enums have the same enumerators and
  one enum per value avoids a second mapping.
  - The JSON strings map through `NLOHMANN_JSON_SERIALIZE_ENUM` declared for the
    catalogue enums in `namespace ChimeraTK` in `src/JsonMapFileParser.cc`, because
    the serialiser finds them by argument-dependent lookup there; the overloads exist
    in that translation unit only.
  - `Representation`'s `type` keeps defaulting to `FIXED_POINT` and its `width` to 32,
    so a register that gives no `representation` keeps the base's default channel; the
    `representationNotSet` fallback branch in `Representation::fill` goes with the
    sentinel.
  - A `representation` object given with all fields omitted is a present value, so the
    entry is a register and needs an address, where the base's `representationNotSet`
    default made it a module. It gives the default `FIXED_POINT` channel of width 32.
- `bool isRegister() const` (new): own value.
  - It is true where the entry gives a `representation`, a void one included, or an
    own `address`.
  - An entry with neither is a module, as in the base, even where it
    inherits an `offset`: `addInfos` only recurses into it, and its `children`
    resolve their address through it.
  - A register is filled and recursed into, so the registers of its `children` are
    created as well.
- `bool isVoid() const` (new): own value.
  - True where a present `representation` has the `type` `void`.
  - The address and geometry getters ask it, and so do `fill()` and `validate()`, so
    each void rule lives here once.
- `std::optional<NumericAddressedRegisterInfo::InterruptId>
  getTriggeredByInterrupt() const` (new): resolved value.
  - It is the own `triggeredByInterrupt` where present.
  - Otherwise it is `_parent->getTriggeredByInterrupt()`, and empty where `_parent`
    is null.
  - A void entry passes the value on: only the address stops there (R4).
  - It is empty where the own `access` is set, which suppresses the inheritance.
  - `fill` writes it into `info.interruptId`. `InterruptId` and the optional
    `interruptId` member come with CR-020, which resolves the id into an interrupt
    after the parse (see `Depends on`).
  - The rejection of the pair is not repeated here: `validate()` rejects an own
    `access` next to an own `triggeredByInterrupt`, so an entry that reaches this
    getter gives at most one of the two.
- `std::optional<NumericAddressedRegisterInfo::Access> access` (modified): the
  absence is `std::nullopt`; the parser's `Access` enum with its `accessNotSet` goes,
  since that value collided with the catalogue's `INTERRUPT`.
  - An unknown string, `INTERRUPT` among them, falls back to the first listed
    `Access` value, which is `READ_ONLY`.
- `NumericAddressedRegisterInfo::Access getAccess() const` (new): resolved value.
  - It is the own `access` where present.
  - Otherwise it is `INTERRUPT` where `getTriggeredByInterrupt()` is non-empty.
  - Otherwise it is `_parent->getAccess()`, and `READ_WRITE` where `_parent` is null.
  - A void entry passes the value on, as it passes `triggeredByInterrupt` on (R4).
  - The return type is the catalogue's enum because it has an `INTERRUPT` value,
    which the member shares, so the member's value needs no conversion.
- `numberOfElements` and `bytesPerElement` become `std::optional<size_t>`, so an own
  value is told from an omitted one. `pitch` stays a `size_t` of `0`, since an
  omitted `pitch` and `0` mean the same: no word pitch.
  - A `bytesPerElement` of `0` keeps the base's meaning of not given, so
    `getElementBytes()` falls back as for an omitted value and `getElementPitchBits()`
    follows it.
- `bool inheritsGeometry() const` (new): the one predicate behind R3. It is true
  where the entry omits its whole `address`, has no `channels` object, an empty one
  included, and `_parent` is non-null.
- `size_t getNumberOfElements() const` (new): resolved value.
  - It is `0` where `isVoid()` holds, which `fill` writes.
  - It is the own `numberOfElements` where present.
  - Otherwise it is `_parent->getNumberOfElements()` where `inheritsGeometry()`
    holds.
  - Otherwise it is `1`.
- `size_t getElementBytes() const` (new): resolved value.
  - It is `0` where `isVoid()` holds, which `fill` writes.
  - It is the own `bytesPerElement` where present and non-zero.
  - Otherwise it is `_parent->getElementBytes()` where `inheritsGeometry()` holds.
  - Otherwise it is `4`.
- `size_t getElementPitchBits() const` (new): resolved value, in bits.
  - It is the own `pitch` in bytes times 8 where the entry has non-empty `channels`.
  - Otherwise it is `getElementBytes() * 8`.
  - An own `bytesPerElement` hence sets the pitch from its own size, while the number
    of elements stays as inherited.
  - `_parent->getElementPitchBits()` is never consulted: a `pitch` describes the
    sample stride of the register that gives `channels` and is not an inherited value.
- `std::optional<SelectedBy> getSelectedBy() const` (new): resolved value.
  - It is the own `selectedBy` where present.
  - Otherwise it is `_parent->getSelectedBy()`, and `std::nullopt` where `_parent` is
    null. A void entry passes the value on (R4).
  - It keeps the base's rule, which forwarded the declaration down its recursion: a
    selector reaches every register and channel below the entry that declares it.
  - The `offset` plays no part: an entry without one still inherits the selector for
    its children.
- `representation`, `engineeringUnit`, `description`, `doubleBuffering` and
  `channels` are read from the entry itself and get no inheritance getter.
- `void fill(NumericAddressedRegisterInfo& info) const` (modified): writes
  `info.pathName` from `getPath()` and the non-inheritable members, and takes every
  other value from the getters. It holds no inheritance logic, needs no path
  argument, and delegates most rejections to `validate()`, which has run first; the
  BAR comparison of `DoubleBufferingInfo::fill` stays where it is.
  - It writes `info.address` and `info.bar` from the one `getAddress()` result, the bar
    with a helper `barFor(const Address&)` that applies the base's formula to a
    resolved address, an omitted type counting as `IO` and an omitted channel as `0`.
    The formula itself, `channel` plus 13 where the type is `DMA`, is the file-local
    primitive `barFor(AddressType, size_t)`. A void-typed entry leaves the address and
    the bar at their defaults.
  - The bar is written before the double-buffering fill, which forms the secondary bar
    from `DoubleBufferingInfo::SecondAddress` with the same primitive and compares it
    against `info.bar`, since a secondary address carries no optional fields.
  - Where the entry gives no `channels` and is no void entry, it writes the register's
    selector into the channel it creates from `getSelectedBy()`. The base's
    `applyRegisterSelectedBy` helper, which chose between an own and an inherited
    selector, is inlined: the `fill` has one path and that choice has gone.
  - Two file-local helpers carry a selector to every place that needs it, so that no
    caller repeats the choice or the conversion: `convertSelectedBy` turns the JSON
    `SelectedBy` into the catalogue's, with its dotted alt separator, and
    `Channel::resolvedSelectedBy(const std::optional<SelectedBy>& inherited)` converts
    the channel's own `selectedBy` where it gives one and the inherited selector
    otherwise. `Channel::fill`, the register channel in `fill`, the slice loop in
    `addInfos` and `validate()` call the second, and only it calls the first.
  - Where the entry gives no `channels`, it creates the register's own channel from
    its `representation`, as the base did; a register that gives no `representation`
    keeps the base's default channel, which a default-constructed `Representation`
    supplies. A `channels` entry creates its channels through `Channel::fill`, which
    also receives the selector `resolvedSelectedBy` returns for each channel.
  - It marks `info.isBitRange` where the entry's own `representation` or a channel's
    gives a non-`0` `bitShift`.
  - It clears `info.channels` before filling; `addInfos` no longer does.
  - A void-typed entry writes `elementPitchBits` 0, `nElements` 0, the `nodata`
    descriptor and the base's single channel `(0, VOID, 0, 0, false)`, whose width is
    `0`, which replaces the cleared `info.channels`, and leaves the address empty. Its
    access and its interrupt id come from the getters as for every entry: `INTERRUPT`
    with the resolved id, and the inherited access where none resolves.
- `void validate() const` (new): the one rejection step for the rules of the
  parser's own members. `addInfos` calls it after recording the links and the path
  and before it fills or recurses, so no getter and no `fill` guards an invalid
  value.
  - It rejects, for every entry:
    - an own `address` without `offset` on a non-void entry, with the message
      `Address without offset: <path>`, the path appended after a colon and a space;
      only an own `Address::offset` is validated, since `Channel::offset` is a plain
      `size_t` and `ChannelChild` has no `offset` member, so channel and channel-child
      offsets are not validated; a void-typed entry is checked by the void rules below
      first,
    - a non-void register whose `getAddress()` is empty, with the message `Address
      not set but representation given`, which the base threw in `fill`,
    - a `channels` entry without an own `address`, with the base's message `Address
      must be set for entries with channels`, which the base threw in `fill` where an
      address existed above and which now rejects it wherever it is missing,
    - an own `address` on a void-typed entry, with the message the base used in
      `fill`, `Address is set for void-typed register`; `getAddress()` drops such an
      address, so only this step can reject it,
    - an own `access` next to an own `triggeredByInterrupt`, on any entry,
    - an own `triggeredByInterrupt` that is an empty array or an empty register name,
      with the base's messages `'triggeredByInterrupt' must not be an empty array` and
      `'triggeredByInterrupt' must not be an empty register name`, which the base threw
      in `fill` for registers only,
    - a resolved `selectedBy` on a register, or on a channel of a register, whose
      `getAccess()` is neither `READ_ONLY` nor `INTERRUPT`, for its own selector and
      for an inherited one alike, which `fill` rejected until now; a module is not
      checked, so a selector it declares is not rejected on it.
  - Every message names the entry by `getPath()` and is a `logic_error`. The
    `selectedBy` message names the gated register only; DI-16 records that the base
    also named the entry that declared the selector.
- `void addInfos(NumericAddressedRegisterCatalogue& catalogue, const std::string&
  name, const RegisterPath& parentName)` (modified): records `_fullPath` and the
  parent links, calls `validate()`, creates a register for `isRegister()` entries
  through `fill` and recurses into the sub-entries.
  - It is non-`const` only for those two recordings. It keeps its `name` and
    `parentName` arguments: a top-level entry has no `_parent` to ask for its path,
    and the empty-name check needs `name`.
  - The `addressSetByParent`, `inheritedSelectedBy` and
    `inheritedSelectedBySource` arguments are gone: the getters reach the parent
    through the link.
  - It enters every register through `addSliceWithBufferViews`, so a register with
    an inherited address gets its `BUF0`/`BUF1` views as well.
  - After `fill` it calls `info.computeDataDescriptor()`, as the base did, and so for
    every slice it creates.
  - After `fill`, it creates the channel slices and the bit-field child slices for a
    `channels` entry, on the address `fill` wrote, with the collision checks the base
    made in its own-`address` branch. Each slice gets the selector its channel
    carries, its own where it gives one, else the entry's resolved one.

### JsonAddressSpaceEntry::Address (modified)

Location: src/JsonMapFileParser.cc (modified)

- `std::optional<AddressType> type`, `std::optional<size_t> channel` and
  `std::optional<HexValue> offset`. `AddressType::addressTypeNotSet` goes with them,
  since no code needs the sentinel any more; every former comparison against it
  becomes a check on the optional.
- It keeps its members only: `Address::fill` goes, since `getAddress()` resolves the
  fields, the bar included, and `fill` writes the result. The same type serves as the
  resolved address, though its fields stay optional and only `getAddress()` guarantees
  a full one.

### JsonMapFileParser::parse (modified)

Location: src/JsonMapFileParser.cc (modified)

- Calls `addInfos` for every top-level entry straight after parsing. That loop and
  the recursion in `addInfos` bind their entries by `auto&` instead of `const auto&`,
  since `addInfos` records the parent link and the path of the sub-entries.

### Format documentation (modified)

Location: doc/jmapFormat.dox (modified)

- `jmap_access`: a register that gives no `access` inherits the parent's access,
  and with it the parent's `triggeredByInterrupt`. A register with an own `address`
  inherits in the same way, and an own `access` suppresses the inheritance.
- `jmap_elements`: `numberOfElements` and `bytesPerElement` are inherited from the
  parent where the entry omits its whole `address` and gives no `channels`, with own
  values overriding the inherited ones; otherwise they default to `1` and `4`. An own
  `bytesPerElement` sets the element pitch from its own size, and a `bytesPerElement`
  of `0` still means not given.
- `jmap_modules`: a module is an entry that gives neither a `representation` nor an
  own `address`, which replaces the old rule that an entry without an `address` is a
  module. It stays a module where an `offset` exists above it, as in the base, and its
  `children` resolve that address through it (R1). A register that resolves no
  `address` is rejected.
- `jmap_register` and `jmap_simple_modules`: the rule that an entry without an
  `address` is a module no longer holds where the entry gives a `representation`: such
  an entry takes the `address` of the entry above it and becomes a register. The
  module rule is stated where it belongs, in `jmap_modules`.
- `jmap_address`: a present `address` gives its own `offset`, while `type` and
  `channel` may be omitted and are inherited, which `jmap_address_inheritance` states
  in full.
- `jmap_address_inheritance`: the `type`, `channel` and `offset` bullets of the
  `address` object. A present `address` must give `offset`, and a map that omits it is
  rejected; only `type` and `channel` may be omitted. Both are inherited from the
  parent. If the entry gives its own `type`, the inherited `channel` is dropped and
  an omitted `channel` is `0`. Only where no entry above gives an address do they
  default to `IO`/`0`.
- The `jmap_address_inheritance` example: its `STATUS` child resolves
  `numberOfElements: 2` from `APP`, and the example states that.
- `jmap_2d`: a register with `channels` must give its own `address`, and a map that
  omits it is rejected.
- `jmap_interrupts`: the void-typed entry forbids an own `address` and takes no
  `offset` from its ancestry, so its children inherit none from it. It may take its
  `triggeredByInterrupt` from above; where none resolves, it is a void register
  without an interrupt. A child that gives no `access` of its own is interrupt-driven
  on the id the void entry resolves.

### chimeratk-map-to-jmap (modified)

Location: tools/chimeratk-map-to-jmap (modified)

- Writes `type` and `access` on every register, because a converted map would resolve
  them differently below a `DMA`, `RO` or interrupt-bearing parent. A register the
  tool marks interrupt-driven writes `triggeredByInterrupt` and no `access`, which is
  required because the two are mutually exclusive; the void branch writes neither, a
  void-typed entry carrying no access. Both remaining branches, the 2D one and the
  scalar one, emit the two keys through the one place that adds them.
- Drops `_ensure_void_parents`: a top-level void-typed entry parses without the
  synthetic parent, which gives an `address` and therefore stays a register, adding a
  spurious one to the converted map.

### Alternatives considered

- Caching the resolved values per entry in a `Derived` member written by a
  `derive()` pass: rejected.
  - It would need non-`const` passes and a mutable cache duplicating state the tree
    already holds, and both `derive()` and `fill` would encode inheritance rules
    again.
  - The address-less register had to copy its parent's register out of the
    catalogue, which only works while the direct parent is a register.
  - `fill` had to carry an `addressSetByParent` flag next to the resolved address
    and the parent state.
- Threading the resolved values forward through the recursion, in a struct of
  address, access, interrupt id, geometry and selector: rejected. It is a second
  data structure that duplicates what the parent already holds and needs a field for
  every inherited value. With recursive resolution, each rule appears in exactly one
  getter.
- A linking pass that stores the parent pointer before `addInfos`, with a `linked`
  flag and assertions on move and copy: rejected. The descent assigns the pointer
  itself, so no state the assertions guard can arise.
- Holding the parent as `std::shared_ptr` with `enable_shared_from_this`: rejected.
  The child-to-parent direction closes a cycle and needs a `weak_ptr`, each getter
  would lock it, the children container becomes a map of pointers, and every entry
  needs an allocation - all for a tree that lives inside one function call.
- Making the entries non-movable through `std::unique_ptr` sub-entries or a
  hand-written deserialiser for the children map: rejected. Parsing moves each entry
  into its `std::map` node, and both alternatives cost a custom parsing path without
  removing the need for the parent pointer.
- Getters that throw instead of asserting: rejected. A rejection belongs in
  `validate()`, which names the entry through `getPath()`; a throwing getter would
  keep the same check in a second place.
- Requiring a void-typed entry to have an address in its ancestry, as a register is
  located by one: rejected. A void-typed entry carries no data to locate. Taking the
  parent's address instead would make the top-level interrupt example of
  `doc/jmapFormat.dox` an error and force both generators to invent an
  address-bearing parent. Letting it inherit nothing stops the inheritance, which
  leaves its children in the position of top-level entries.
- Inheriting the `channel` even where the entry gives its own `type`: rejected. A
  channel means something different per `type`, so an inherited channel across a
  type change is meaningless.
- Making `pitch` inherited like the rest of the geometry: rejected. A `pitch`
  describes the sample stride of the register that gives `channels`, and a register
  without `channels` derives its pitch from its own element size.
- Keeping the parser-local `RepresentationType` and swapping only `Access` to the
  catalogue's enum: rejected. Two enums for the same value set would keep an
  unnecessary class and a second mapping, and would leave the two members asymmetric;
  both use the catalogue enums, as `Access` must for `INTERRUPT`.
- Letting a `channels` entry inherit its `address`: rejected. The base rejects a
  `channels` entry without an own `address`, and this change keeps that rejection.
- Rejecting an entry that gives both `channels` and `children`: rejected. That shape
  is a base matter, not a rule of this change; a child of it resolves from R1 and R3.
- Requiring a void-typed entry to give its own `triggeredByInterrupt`: rejected. It
  inherits the id like any entry (R4); where none resolves, it is a void register
  without an interrupt.
- Moving `tools/chimeratk-map-to-jmap` to a change request of its own: rejected. Its
  output would resolve `type` and `access` differently below a `DMA`, `RO` or
  interrupt-bearing parent, so writing them belongs to this change.

## Test plan

All parser cases go into `tests/executables_src/testJsonMapFileParser.cpp`. Each case
loads `tests/simpleJsonFile.jmap`, or the fixture it names, applies its mutation and
passes the resulting document to one shared helper that writes a temporary file and
parses it. That helper is the existing `parseInjectedInterruptMap`, used unchanged,
so no helper is added and no existing call site is rewritten.
`parseWithMapFormatVersion` stays as it is. No fixture is added or
edited and no existing case of `testJsonMapFileParser.cpp` changes, so every case
below is new. The other executables parse the same fixtures, so the change is
re-run against them; DI-17 records that no case of theirs is examined for a value
that follows from these rules.

Each case's `Requirement:` line names the `R` bullets it covers, or `none` where it
guards a base rule the change relocates, and its `Necessary:` line states why no
other case covers them; neither appears in the test source. A rejection case expects
`ChimeraTK::logic_error` and nothing more. One case
collects the entries that differ only in the value they resolve, so a rule with
several branches is covered without a case per branch; combinations that no rule
distinguishes are not tested. `selectedBy` keeps the base's inheritance, one selector
declaration reaching every register and channel below it, so it adds no case.

- `tests/executables_src/testJsonMapFileParser.cpp` (modified)
  - `TestAddressInheritanceOwnAddress`: an address-bearing parent on `DMA` channel 5
    with `triggeredByInterrupt`, whose children give an own `address` carrying the
    required `offset` and one of the inherited fields each: the first omits both and
    resolves to `DMA` and channel `5`, the second gives `channel: 2` and keeps the
    inherited `DMA`, the third gives `type: IO` and drops the inherited channel, its
    `channel` being `0`. The first gives no own `access`, so it inherits the parent's
    interrupt id with the `INTERRUPT` access that implies.
    - Requirement: R1, R2.
    - Necessary: `tests/selectedByInheritance.jmap` has an own-`address` child below an
      address-bearing parent, but neither an inherited `DMA`/channel nor an omitted
      `access`; no fixture combines an own `address` with an omitted `access` below a
      parent that resolves an interrupt id, where the base applied its `IO`/`0` and
      `READ_WRITE` defaults.
  - `TestAddressWithoutOffsetRejected`: an entry below a parent with an `offset`
    that gives its own `address` without one is rejected.
    - Requirement: R1.
    - Necessary: no existing map has an address without `offset`, and the base fell
      back to its `SIZE_MAX` default for a missing one instead of rejecting the map.
  - `TestChannelsEntryWithoutOwnAddressRejected`: a `channels` entry that gives no
    own `address`, below an address-bearing parent and at top level, is rejected.
    - Requirement: R1.
    - Necessary: the base rejected the first shape only and skipped the second, and no
      fixture has a `channels` entry without an own `address`.
  - `TestDoubleBufferingWithInheritedAddress`: a `doubleBuffering` register without
    an own `address` and without `channels`, below an address-bearing entry on `DMA`
    channel 3 at a non-zero offset, inherits that address and the parent's
    `READ_ONLY` access. `DoubleBufferingInfo::SecondAddress` stays without
    inheritance, its `type` and `channel` defaulting to `DMA` and `0`, so the case
    gives the secondary buffer's channel as `3` explicitly; left at the default, the
    secondary bar would be `13` while the register's inherited bar is `3 + 13`, and
    the base's BAR comparison rejects that. The register gets its `BUF0` view on the
    resolved address and its `BUF1` view on the address from
    `secondaryBufferAddress`.
    - Requirement: R1.
    - Necessary: every existing `doubleBuffering` gives its own `address`, so an
      inherited one with its views is untested. The register gives no `channels`,
      which needs no parser change: `addInfos` enters every register through
      `addSliceWithBufferViews`, so the views already exist. The earlier diagnosis
      that the parser dropped the register was wrong: the case failed because its
      `doubleBuffering` block named enable and read-buffer registers that do not
      exist.
  - `TestTriggeredByInterruptInheritance`: an address-bearing parent on `DMA`
    channel 3 at a non-zero offset with `triggeredByInterrupt` and three descendants
    that give a `representation`: the address-less child without `access` is an
    `INTERRUPT` register on the inherited address with the parent's id, the
    address-less child giving `access: RO` is `READ_ONLY` on the inherited address
    without an interrupt id, and a grandchild below an intermediate entry that gives
    only `children` carries the parent's id as well.
    - Requirement: R2.
    - Necessary: the base copied the parent's interrupt id into an address-less
      child and left it there even where the child gave its own `access`, and it
      never created the intermediate entry, so a register below it found nothing to
      inherit from; no other case has an entry the base skipped in the chain.
  - `TestAccessAndTriggeredByInterruptRejected`: a module that gives both `access` and
    `triggeredByInterrupt` is rejected.
    - Requirement: R2.
    - Necessary: the base rejected the pair only while filling a register, a module was
      never filled, and no test reaches the check for a module today.
  - `TestSelectorOnWritableRegisterRejected`: an own `selectedBy` on a register whose
    own `access` is `WRITE_ONLY` is rejected, a selector a writable register inherits
    from above is rejected, and a `channels` entry whose one channel gives a
    `selectedBy` while the entry's access is writable is rejected as well.
    - Requirement: none; it guards the base's rejection, which moves from `fill` into
      `validate()` and now covers every entry and every channel.
    - Necessary: the base reached the check inside `fill`, so the relocation and the
      cases of a per-channel and an inherited selector are untested.
  - `TestGeometryInheritanceAndOwnSampleWidth`: an address-bearing parent with
    `numberOfElements: 2` and `bytesPerElement: 8` and three address-less children that
    give a `representation`: the first gives `bytesPerElement: 2` and keeps the
    inherited `2` elements, the second gives `numberOfElements: 3`, which supersedes
    the inherited `2`, and the third gives `bytesPerElement: 0`, which counts as not
    given and keeps the inherited `8`.
    - Requirement: R3 (an own `bytesPerElement` sets the element pitch from its own
      size, which `elementPitchBits` shows, and `0` means not given).
    - Necessary: no case overrides one of the two inherited geometry values below a
      parent with a non-default geometry; `BSP.VERSION` and `BSP.SOME_INFO` give
      their own `address`, so they cannot show it, and the base ignored an own
      `numberOfElements` below an inherited address and kept a copied pitch next to
      an own `bytesPerElement`.
  - `TestRegisterBelowModuleInheritsAddress`: an address-bearing entry on
    `DMA` channel 3 at a non-zero offset whose child gives only `children` and stays
    a module without a register of its own, with an address-less grandchild carrying
    a `representation` that becomes a register on the inherited address.
    - Requirement: R1.
    - Necessary: the existing maps have modules above a register-bearing entry
      (`APP`, `MY_INTC`) and a module without any address (`MY_INTC.SUB0`), but no
      register below an address-less module, which the base could not create
      since it looked the parent register up in the catalogue and found none.
  - `TestVoidEntryCarriesNoAddress`: a VOID-typed entry below an address-bearing
    parent on `DMA` channel 3 at a non-zero offset is a register with `address` 0,
    `nElements` 0, `bar` 0 and `elementPitchBits` 0, the last two being what the
    base copied from the parent register and `nElements` what its VOID branch set; a
    module below it stays a module although an address exists further up, since the
    VOID entry stops the search, and a register below that module resolves its own
    address.
    - Requirement: R4.
    - Necessary: the fixture's VOID entries (`BSP.VOID_INTERRUPT_0` and
      `BSP.VOID_INTERRUPT_3_0_1`) sit below an address-bearing entry, and no case
      asserts a `bar` or a pitch for either of them, so the values the base copied
      from the parent register are unobserved; a search that ran to the top
      regardless of a VOID entry would pass every existing case.
  - `TestVoidEntryChildWithoutAddressRejected`: a VOID entry below a parent on `DMA`
    channel 3 that gives its own `triggeredByInterrupt`, with one child that gives a
    `representation` but no own `address`; the child is rejected with
    `Address not set but representation given`, since the VOID entry passes no address
    on.
    - Requirement: R4.
    - Necessary: no fixture has children below a VOID entry, so the rejection is
      reached nowhere else.
  - `TestVoidEntryWithOwnAddressRejected`: a VOID entry that gives its own `address` is
    rejected.
    - Requirement: R4.
    - Necessary: `getAddress()` drops such an address, so only `validate()` can reject
      it, and no fixture has a void entry with an own `address`.
  - `TestVoidEntryPassesAccessAndSelector`: a VOID entry below a parent with
    `access: RO` and a `selectedBy` declaration, with two children that give an own
    `address`: the first gives no `access` and is a `READ_ONLY` register carrying the
    parent's selector, the second gives `access: RW` and is a writable register without
    a selector, since its own access suppresses the pair.
    - Requirement: R4, R2.
    - Necessary: the pass-on of `access` and `selectedBy` through a void entry is only
      visible below one, and the child of `TestVoidEntryChildDefaultsBehindIt` resolves
      the inherited id, so it never reaches the inherited access.
  - `TestVoidEntryChildDefaultsBehindIt`: a VOID entry below a parent on `DMA`
    channel 3 that gives its own `triggeredByInterrupt`, `numberOfElements: 2` and
    `bytesPerElement: 8`, with a child whose `address` gives only `offset` parses as an
    `INTERRUPT` register on the inherited id, resolved to `IO` and channel `0` and
    with one element of 4 bytes, which only the default behind the VOID entry can
    supply.
    - Requirement: R4, R1, R3.
    - Necessary: the default behind a VOID entry is reached nowhere else, the base
      gave that child `READ_WRITE` and no id, the base's rejection of
      `representation` inherited with the address no longer applies, and this
      own-`address` child below a non-default geometry is also the only case of R3's
      non-inheritance branch; `TestVoidEntryCarriesNoAddress` asserts the VOID entry and
      a module below it, which resolve neither geometry nor access.
  - `TestTopLevelVoidEntryParses`: a top-level VOID entry with its own
    `triggeredByInterrupt`, injected into `tests/simpleJsonFile.jmap`, parses.
    - Requirement: R4.
    - Necessary: no fixture has a top-level VOID entry, and the base looked the
      parent register up in the catalogue for it, so it failed to parse.
  - `TestVoidEntryInheritsInterrupt`: a VOID entry without an own
    `triggeredByInterrupt` below a parent that gives one is an `INTERRUPT` register
    with the inherited id, and a VOID entry with no id anywhere above it parses as a
    void register without an interrupt.
    - Requirement: R4.
    - Necessary: the base required an own id and rejected both shapes, and no fixture
      has a void entry that inherits one or resolves none.
