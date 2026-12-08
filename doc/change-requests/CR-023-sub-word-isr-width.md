# CR-023: Sub-word channel width on the ISR register

Synopsis: Behaviour change: the `ISR` test in
`async::GenericMuxedInterruptDistributor::augmentCatalogue` stops comparing the
channel width with the element pitch and only checks that the register is
scalar. A map whose `ISR` declares the implemented interrupt bits as its width,
e.g. one 1-byte register with `"representation": { "width": 4 }`, is rejected at
the baseline and parses with this change.

Baseline: 58a99db34ad939bcad01c6e12c85e8b8ec0432ab

Status: DONE

## Requirements

Aspect: acceptance of the `ISR` register of an `INTC` controller.

- `ISR` is accepted when it is scalar: one element, one channel, that channel
  starting at bit 0.
  - The channel width is not compared with the element pitch, so a register
    declaring fewer bits than its element holds parses.
- A multi-element or multi-channel `ISR` still stops parsing.
- An `ISR` channel starting at a bit offset other than 0 still stops parsing:
  such a register is a bit field of another word, not the controller's status
  word.
- A `channels` dictionary with a single channel passes the shape test; whether
  the map parses is then decided by the `ISR` child rules, to which its channel
  slice is subject.

## Specifications

- Bit-range rescan: `detail::JsonMapFileParser::Imp::parse` reclassifies an
  accepted sub-word `ISR` as a bit range of its own address, like any shift-0
  register whose width is below its element data width and whose address carries
  a bit range.
  - That address carries a bit range only when some `ISR` child declares a
    non-zero `bitShift`; without such a child the register stays a plain scalar
    word.
  - Its accessor yields a value of the declared width.

### async::GenericMuxedInterruptDistributor (modified)

Location: src/async/GenericMuxedInterruptDistributor.cc (modified).

- `augmentCatalogue(std::vector<size_t> const&, std::string const&,
  NumericAddressedRegisterCatalogue&)`: the `ISR` condition keeps
  `nElements == 1`, `channels.size() == 1` and
  `channels.front().bitOffset == 0`, and drops
  `channels.front().width != elementPitchBits`.
  - The child checks stay as they are, including the bound of a child's bit
    position by `elementPitchBits`.
- Its `logic_error` names the required shape instead of "must be a scalar
  register without a channel layout", e.g. "INTC {} ISR register '{}' must be a
  scalar register: one element, one channel starting at bit 0".

### Format documentation (modified)

Location: doc/jmapFormat.dox (modified)

- The `jmap_interrupts_isr` paragraph states the scalar shape: one element, one
  channel starting at bit 0, the channel free to declare fewer bits than its
  element holds.
  - A single-channel `channels` dictionary passes that shape, so its channel
    slice must qualify as an `ISR` child for the map to parse.

### Alternatives considered

- Keeping the width comparison: rejected, the width of the status word does not
  decide whether the register is scalar.
- Bounding the children's bit positions by the declared width instead of the
  element pitch: rejected, the child rules stay untouched; a child above the
  declared width yields an interrupt whose bit the accessor never shows.
- Rejecting a `channels` dictionary on `ISR`: impossible from the catalogue,
  which holds no channel names; the width comparison only approximated it.
- Bounding the accepted width, e.g. to 1 to the element width: rejected; a width
  of 0 or one above the element parses and fails only when the distributor
  creates its accessor.

## Test plan

- `tests/executables_src/testJsonMapFileParser.cpp` (modified)
  - `TestDerivedInterruptRegistersFromIsr` (modified): gives `DAQ/ISR`
    `"representation": { "width": 4 }` through the injection helper. The map
    stops parsing at the baseline and parses with the change; the existing
    assertions on the derived registers stay as they are.
    - Covers the acceptance rule; no other case parses an `ISR` narrower than
      its element word.
  - The comment of `TestIsrWithChannels` names the child rule, which rejects its
    16-bit channel slice; the case itself stays unchanged.
