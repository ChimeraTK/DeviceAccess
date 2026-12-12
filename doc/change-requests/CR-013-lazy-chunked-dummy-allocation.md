# CR-013: Lazy chunked allocation of the dummy backends' address space

Synopsis: Behaviour change: The dummy backends allocate each bar's full address
space up front, which is slow for map files with huge, mostly unused address
spaces. The address space is allocated lazily in fixed-size chunks instead, each
materialised SharedDummyBackend chunk gets its own shared-memory object, and the
backdoor accessors work byte-wise through value-semantic proxies.

Baseline: a9868b60659fe59c05ba239d5d5eda9d520212ba

Status: IN PROGRESS (from IMPLEMENTATION REVIEWED)

## Requirements

A bar is an address space of the backends, numbered by the map file. A chunk is
materialised once its storage exists. Nothing outside the chunk arithmetic
depends on the concrete chunk size, the tests included.

- Each bar's address space is no longer fully allocated at construction
  (DummyBackend) resp. first open (SharedDummyBackend), but lazily in chunks.
- The `bar` and `address` parameters of `read`/`write` keep their meaning;
  transfers are stitched transparently across chunk boundaries.
- Reading a never-allocated chunk yields zeros; a read materialises the chunks
  it touches.
- Any address of any bar is valid, whether the map file defines it or not; no
  restriction bounds the range a bar may cover.
- SharedDummyBackend keeps one small home segment (the existing per-instance
  segment) plus one shared-memory object per materialised chunk, created on
  demand, instead of reserving the full map address space in a single segment.
- The materialised chunks are tracked by a chain of segment names, so they can
  be reset and removed without bounding their number.
- Processes running incompatible library versions must never share a segment.
  The layout version is part of every segment name, so an incompatible version
  derives a different name and cannot attach, in either direction.
- A map file with changed content under the same name must not crash or raise
  confusing errors, even when a bar size has grown.
- The bar contents are stored byte-based (`std::byte`), so an element's bytes
  can be accessed directly.
- The backdoor accessors no longer expose references or pointers into the
  internal buffers. They return value-semantic proxies which handle the chunk
  discontinuities and support arbitrary byte-aligned registers (multi-byte
  access via `memcpy`).
- The locking contract of the backdoor accessors stays as it is: the accessors
  take no lock, the caller holds the buffer lock and may perform many accesses
  under one lock. `getBufferLock()` stays available and is not deprecated on
  `DummyRegisterAccessor` and `DummyRegisterRawAccessor`.
- `DummyBackend` gains a deprecated, protected compatibility shim for legacy
  downstream code which indexes the internal bar contents as
  `_barContents[bar][wordIndex]`, so such code keeps compiling with a
  deprecation warning. The chunk map is renamed `_barChunks`.
- Read-only registers from the map file are still rejected on write, by the
  accessor created from the map file (a `logic_error`), not by `DummyBackend`.
  The backend-level read-only members are removed.
- The SharedDummyBackend interrupt storage keeps its current bounded layout and
  is not chunked.

## Specifications

### DummyBackendBase (modified)

Location: backends/DummyBackend/include/DummyBackendBase.h (modified),
src/DummyBackendBase.cc (modified)

- `static constexpr size_t CHUNK_SIZE` (new)
  - 1 MiB. It is the size of every materialised chunk and of every chunk
    vector, and drives all chunk-index arithmetic.
  - Public, so the tests can build addresses relative to it without knowing its
    value.
  - Chunks are always exactly this big, independently of the map file content.
    Chunk indices depend only on the byte offset, and an existing chunk is
    always full size. A process joining a segment created with a different map
    content therefore cannot index out of range, and stale chunks of a formerly
    larger map stay unused.
- `using TransferCallback = std::function<void(size_t, std::byte*, size_t)>`
  (new)
  - Signature of the callback which copies one chunk's part of a transfer.
  - Arguments: bytes of this chunk to transfer, a pointer into that chunk already
    advanced to the transfer start, and the offset into the caller's buffer
    already written or read.
- `static void transferChunked(uint64_t bar, uint64_t byteOffset,
  size_t sizeInBytes, const std::function<std::byte*(uint64_t, uint64_t)>&
  getChunk, const TransferCallback& transfer)` (new)
  - Maps `(bar, byteOffset, sizeInBytes)` onto chunk indices, stitches the
    transfer across chunk boundaries, and calls `getChunk` and `transfer` once
    per touched chunk.
  - Only handles `std::byte*`. The backend-specific storage types stay in the
    derived classes.
  - Static, so it needs no backend instance and `DummyBackendBase` stays free
    of the boost-interprocess types. The storage method comes in as the
    `getChunk` callback.
  - Takes no lock; the caller holds the backend's storage lock: the backend
    `mutex` of `DummyBackend`, the interprocess mutex of
    `SharedDummyBackend`.
  - Used by `DummyBackend::read`/`write`/`writeRegisterWithoutCallback`,
    `SharedDummyBackend::read`/`write` and the backdoor accessors.
  - Public, so it becomes part of the installed `DummyBackendBase` API.
    Removing it later is an accepted API break for downstream subclasses.
- `getBarSizesInBytesFromRegisterMapping()` (removed)
  - Removed together with the up-front sizing of every bar.
  - It carried the only construction-time `elementPitchBits % 8` check at
    DummyBackend level. The check in `NumericAddressedBackendRegisterAccessor`
    covers the accessor path.

### DummyBackend (modified)

Location: backends/DummyBackend/include/DummyBackend.h (modified),
backends/DummyBackend/src/DummyBackend.cc (modified)

- `_barChunks` (new, protected)
  - `std::map<std::pair<uint64_t,uint64_t>, std::vector<std::byte>>`, keyed by
    `(bar, chunkIndex)`; each value is `CHUNK_SIZE` big and zero-initialised.
  - Protected, like the historical member. `_barContents` now names the
    compatibility shim member (see `DummyBackend::BarContentsCompat`).
- `std::byte* getChunk(uint64_t bar, uint64_t chunkIndex)` (new)
  - Returns the chunk, creating it zero-initialised on first access.
  - The only method which touches `_barChunks`; not virtual, it is passed to
    the transfer helper as the callback.
- `uint64_t getBarSizeInBytes(uint64_t bar) const` (new)
  - Size of a bar as far as the map file defines it.
  - It feeds the deprecated shim's element count and the adapted tests; every
    bar is addressable beyond this size.
- `read`, `write`, `writeRegisterWithoutCallback` (changed)
  - Go through `transferChunked`, under `DummyBackend::mutex` as before.
  - A read materialises the touched chunks as well, since both directions go
    through `getChunk`.
  - `write` no longer skips read-only addresses, and neither method uses
    `TRY_REGISTER_ACCESS`, so its `std::out_of_range` handling is unreachable
    and the macro is removed.
- `_readOnlyAddresses`, `setReadOnly` (both overloads), `isReadOnly` (removed)
  - Read-only enforcement moves to the accessor layer: the accessor created
    from a map file with a read-only register throws `logic_error` on write, so
    a write through the normal Device interface never reaches the backend.
  - The programmatic `setReadOnly` restriction is dropped with it; the removed
    members were protected, so this is an accepted source break for downstream
    subclasses. A subclass which wants a read-only address enforces it in its
    own accessor path.
  - Accepted consequence: a direct `DummyBackend::write` to a read-only mapped
    address now succeeds.
- `resizeBarContents()` (removed)
- `isWriteRangeOverlap` (changed)
  - Static, and a pure overlap test; the per-address read-only loop is gone.
- `AddressRange::sizeInBytes` (changed)
  - `uint64_t` instead of `uint32_t`, and the constructor parameter likewise, so
    a span of arbitrary size is never truncated.
  - Accepted ABI break; the header is installed.
- `getRawAccessor` (changed)
  - `template<typename RawType = int32_t> DummyRegisterRawAccessor<RawType>
    getRawAccessor(const std::string& module, const std::string&
    register_name)`.
  - A non-default raw type is obtainable through it, `int32_t` stays the
    default.
- `[[deprecated]] BarContentsCompat _barContents` (new, protected)
  - The member declaration itself, in `DummyBackend.h`. It is protected, as the
    historical member was, so legacy subclasses inherit it.
- `getWholeBarRawAccessor(uint64_t bar)` (new)
  - Builds the register-less raw accessor of a whole bar for the shim.
  - Holds the backend in a `shared_ptr` with a no-op deleter: the backend owns
    the storage and outlives the accessor, so no ownership is shared.
- Friendship (changed)
  - `DummyRegisterRawAccessor` becomes a friend template, and
    `proxies::RawByteAccess` is friended, so the proxies reach `getChunk`
    without making it public.
- Class and `closeImpl` documentation (changed)
  - The read-only wording is dropped; read-only is enforced at the accessor
    layer.

### DummyBackend::BarContentsCompat (new)

Location: backends/DummyBackend/include/DummyBackend.h (modified),
backends/DummyBackend/include/DummyRegisterAccessor.h (modified)

- `explicit BarContentsCompat(DummyBackend*)` (new)
- `auto operator[](uint64_t bar) const` (new, deprecated)
  - Hands out the `DummyRegisterRawAccessor<int32_t>` of the entire bar, so
    `_barContents[bar][wordIndex]` keeps compiling.
  - Defined out of line in `DummyRegisterAccessor.h`, after the raw accessor is
    complete, so the type can stay incomplete in the `DummyBackend` class
    definition. A translation unit which uses the shim must include that header,
    not only `DummyBackend.h`.
  - The accessor is built register-lessly: element pitch 32 bit, byte offset 0,
    word count `getBarSizeInBytes(bar) / sizeof(int32_t)` (rounded down).
    `[wordIndex]` therefore selects the `int32_t` word at byte offset
    `wordIndex * sizeof(int32_t)`, reproducing the historical word-based layout
    of the former `std::map<uint64_t, std::vector<int32_t>>`.
  - The word count is the only map-derived value here and appears solely in
    `getNumberOfElements()`.
  - Value-semantic like the other backdoor accessors: an element access
    materialises chunks through the transfer helper and copies exactly the
    element's bytes, so the access stays byte-granular.
  - Takes no lock, like the other backdoor accessors, so legacy code must hold
    the buffer lock around it. The accessor the shim hands out provides
    `getBufferLock()`, so legacy code can take that lock from it.
  - Bounds-checks nothing: any bar and any word index are valid, consistent
    with the "any address is valid" rule.
- Deprecation
  - The member declaration and the square-bracket operator are marked
    `[[deprecated]]`, so legacy code compiles with a warning.
  - The type itself is not deprecated: decorating it would make
    `DummyBackend`'s own member declaration a use of a deprecated entity and
    warn in the library build. The constructor initialises the member with the
    warning suppressed locally, so the library builds warning-free.
  - `SharedDummyBackend` gets no shim: its former `_barContents` chunk map was
    private, so no downstream code could reach it, and it is only renamed.

### SharedDummyBackend (modified)

Location: backends/SharedDummy/include/SharedDummyBackend.h (modified),
backends/SharedDummy/src/SharedDummyBackend.cc (modified)

- `ShmemByteAllocator`, `SharedMemoryByteVector` (new)
  - `boost::interprocess::allocator<std::byte, ...>` and
    `boost::interprocess::vector<std::byte, ShmemByteAllocator>` for the chunk
    vectors.
  - `ShmemAllocator` stays the `int32_t` allocator of the `PidSet`;
    `SharedMemoryVector` is removed.
- `static constexpr unsigned SHARED_MEMORY_LAYOUT_VERSION = 2` (new)
  - Part of every segment name; bumped on every shared-memory layout change,
    including a change of `CHUNK_SIZE` and of a struct stored in a home or
    chunk segment.
- `static std::string getSharedMemoryName(size_t instanceIdHash,
  const std::string& mapFileName, const std::string& userName)` (new, public)
  - Builds the base name from the instance-id hash, the hash of the absolute
    map file name and the user hash, then appends the layout version:
    `ChimeraTK_SharedDummy_<instanceIdHash>_<mapFileHash>_<userHash>_v<version>`.
  - The single source of every segment name: the home segment, the
    interprocess mutex and every chunk segment derive from it.
  - Used by the constructor, the stale-lock recovery path and the tests, so
    they cannot diverge.
  - Replaces and absorbs `Utilities::createShmName`, which is removed.
- `_barChunks` (new, private)
  - `std::map<std::pair<uint64_t,uint64_t>, SharedMemoryByteVector*>`.
  - Private, as the historical member was.
- `std::byte* getChunk(uint64_t bar, uint64_t chunkIndex)` (new, private)
  - Asks the manager for the chunk, caches the pointer in `_barChunks` and
    returns its bytes. Requires the interprocess mutex.
- Backdoor accessors (unchanged)
  - None on this backend; they exist only on `DummyBackend` and take a
    `DummyBackend&`. All materialisation of a SharedDummyBackend goes through
    its own `read`/`write` under the interprocess mutex.
- `setupBarContents()` (changed)
  - Only clears the per-process `_barChunks` under the interprocess mutex.
  - It no longer creates bar vectors and no longer throws `logic_error` on
    `bad_alloc`; chunk creation reports `ChimeraTK::runtime_error` instead.
- `read`/`write` (changed)
  - Use `transferChunked` under the interprocess mutex, without the per-word
    `TRY_REGISTER_ACCESS`.
- `_barSizesInBytes`, `getTotalRegisterSizeInBytes()`, `SHARED_MEMORY_BAR_PREFIX`
  (removed)
- Nested types and constants (new)
  - `SharedMemoryChunkHeader` (bar, chunk index, name of the next segment) and
    `SharedMemoryChunkList` (head and tail name), both with fixed-size name
    arrays of `SHARED_MEMORY_CHUNK_NAME_LENGTH` (512) bytes.
  - `SHARED_MEMORY_CHUNK_SUFFIX` (`_BAR_`), `SHARED_MEMORY_PID_SET_NAME`,
    `SHARED_MEMORY_CHUNK_LIST_NAME`, `SHARED_MEMORY_CHUNK_VECTOR_NAME` and
    `CHUNK_SEGMENT_SIZE` (`CHUNK_SIZE` plus 64 KiB of header and allocator
    overhead).
  - The anchors store names, not mapped pointers, because mapped addresses
    differ between processes.
- Chunk segment layout
  - One `managed_shared_memory` of `CHUNK_SEGMENT_SIZE` per materialised chunk,
    named `<base>_BAR_<bar>_CHUNK_<chunkIndex>` and removed by that full
    derived name.
  - The header lives at `unique_instance`, the chunk vector is one `CHUNK_SIZE`
    big, zero-initialised vector named `SHARED_MEMORY_CHUNK_VECTOR_NAME`.
  - There is no per-chunk refcount and no upper bound on the number of chunks;
    `/dev/shm` capacity bounds the touched working set, not the map size.
  - The name arrays hold 512 characters. A derived chunk name must fit: a
    truncated name would link to a segment which never existed.
  - Accepted consequence: a layout version bump leaves the segments of the
    previous version behind, since nothing but their own processes removes
    them.
- `getInfoOnMemory()` (unchanged, reinterpreted)
  - It still reports size and free memory of the home segment, not of the
    chunks.

### SharedDummyBackend::SharedMemoryManager (modified)

Location: backends/SharedDummy/include/SharedDummyBackend.h (modified),
backends/SharedDummy/src/SharedMemoryManager.cc (modified)

- `SharedMemoryByteVector* findOrConstructChunk(uint64_t bar,
  uint64_t chunkIndex)` (new)
  - Replaces `findOrConstructVector` (removed).
  - Returns the chunk, creating it zero-initialised on first access. Requires
    the interprocess mutex.
  - Lookup order: the already mapped segment, otherwise the existing segment
    opened `open_only` (fast path of another process), otherwise
    `appendToChain`.
- `_chunkSegments` (new, private)
  - `std::map<std::pair<uint64_t,uint64_t>,
    std::unique_ptr<managed_shared_memory>>`, keeps the mapped segments alive
    for as long as the process uses them.
  - Chunks are never relocated or remapped once created, so cached
    `SharedMemoryByteVector*` pointers stay valid.
  - Segments are removed only when the manager runs recovery in its constructor
    or is destroyed, and `setupBarContents()` clears the backend's pointer cache
    on every open, so no cached pointer outlives its mapping.
- `std::string getChunkSegmentName(uint64_t bar, uint64_t chunkIndex) const`
  (new)
- `static bool chunkSegmentExists(const std::string&)` (new)
  - True when the segment opens `open_only`; a boost `interprocess_exception`
    means it does not exist.
- `static std::string walkToTail(const std::string& startName)` (new)
  - Follows the successor links through existing segments to the last one.
  - An empty start name or a start name whose segment does not exist yields an
    empty string, so the chain is empty. A successor whose segment does not
    exist ends the walk.
  - It is only walked to reset or remove chunks, never to look one up, which
    always goes by the derived name; the order therefore does not matter.
- `void createChunk(uint64_t bar, uint64_t chunkIndex)` (new)
  - Opens or creates the segment, writes the header, constructs the
    zero-initialised chunk vector and stores the mapping.
  - On `interprocess_exception` (e.g. no space or no free inode in the
    shared-memory filesystem) or `bad_alloc` it removes the segment and throws
    `ChimeraTK::runtime_error` with a descriptive message.
- `void appendToChain(uint64_t bar, uint64_t chunkIndex)` (new)
  - Appends the materialised chunk at the tail, in creation order. The chain is
    not sorted by bar or address, so a successor may belong to any bar or
    range. Requires the interprocess mutex.
  - Steps:
    1. Find the true tail, starting at the tail anchor if it names an existing
      segment, otherwise at the head.
    1. Write the link (the head anchor for an empty chain, otherwise the tail's
      successor) before the segment exists.
    1. Create the segment; if that fails, roll the early link back before
      rethrowing.
    1. Advance the tail anchor.
  - Why this order:
    - Walking to the true tail first recovers from a crash before the tail was
      advanced: the walk reaches the segment which exists but is not the tail
      yet, so the append cannot overwrite the link to it. Normally the tail is
      already the true tail and the walk is a single step.
    - Writing the link before the segment exists keeps every created segment
      reachable from the head, so it cannot leak.
    - Advancing the tail only after the segment exists means the tail never
      names a missing segment.
    - A walker which reaches a name whose segment does not exist treats it as
      the end of the chain and so misses nothing; prepending would hide the
      existing chain behind the missing segment.
  - The tail anchor is a hint for O(1) appends; a tail left behind by a crash
    is harmless.
- `void removeAllChunks()` (new)
  - Saves the head, then clears head and tail so a racing process sees an empty
    chain.
  - Removes the segments by walking the saved chain, and clears
    `_chunkSegments`.
  - A link whose segment does not exist is skipped, not mapped with
    `open_only`: a process killed between writing a link and creating its
    segment leaves exactly such a dangling link, and mapping it would throw a
    boost `interprocess_exception` which would reach the `std::terminate()`
    handler and kill an unrelated healthy process on exit.
- `reInitMemory()` (changed)
  - Now `removeAllChunks()`: crash recovery walks the chain and removes the
    chunk segments, instead of `listNamedElements()`, which only ever saw the
    home segment.
  - It no longer destroys the interrupt storage: the surviving pid-based cleanup
    (`cleanupShm(segment, pidSet)`, run directly after recovery) already drops
    the entries of the dead processes, so the removal is redundant.
  - In recovery a dangling link is skipped for the same reason: the exception
    would escape the `SharedMemoryManager` constructor, so a later reopen after
    the crash would fail with a confusing error.
- `getRequiredMemoryWithOverhead()` (changed)
  - The home segment holds only the pid set, the chunk-list anchors and the
    unchanged interrupt storage (`ShmForSems`), plus their allocator overhead.
  - Its size is a fixed base allowance plus `sizeof(ShmForSems)`,
    `sizeof(SharedMemoryChunkList)`, `sizeof(PidSet)` and the pid array, and
    independent of the map file.
- Destructor (changed)
  - When the last process leaves, under the mutex: `removeAllChunks()`, then
    drop `_chunkSegments`, then remove the home segment and the interprocess
    mutex.
  - The chunks therefore go before the home segment, so a racing process
    rebuilds instead of following a chain whose segments are being removed.
- `requiredVersion`, `SHARED_MEMORY_REQUIRED_VERSION_NAME` (removed)
  - The previously unused `RequiredVersion` object.
- `SHARED_MEMORY_CONST_OVERHEAD`, `SHARED_MEMORY_OVERHEAD_PER_VECTOR`,
  `listNamedElements()` (removed)
- `InterruptDispatcherInterface::cleanupShm(managed_shared_memory&)` (removed)
  - The single-argument overload; the overload taking the `PidSet` stays.
  - Accepted consequence: the `lock_exception` recovery path of the
    SharedDummyBackend constructor removes the home segment and the interprocess
    mutex by base name, so the chunk segments of that instance stay behind,
    unreachable because their chain went with the home segment.

### proxies::RawConverterCapsule (modified)

Location: backends/DummyBackend/include/DummyRegisterAccessor.h (modified),
backends/DummyBackend/src/DummyRegisterAccessor.cc (modified)

- `virtual size_t rawSize() const` (new)
  - Size in bytes of the capsule's `RawType`, which equals the element width.
  - The accessors derive the access size from it rather than from the user
    type's width, because a user type may be narrower than one storage element
    (e.g. a single-bit flag stored in a 32-bit word).

### proxies::RawByteAccess (new)

Location: backends/DummyBackend/include/DummyRegisterAccessor.h (modified)

- Holds `(DummyBackend*, bar, byteOffset)` instead of a buffer pointer, and
  performs an element's byte read/write through the transfer helper.
- `void read(std::byte* destination, size_t nbytes) const` and
  `void write(const std::byte* source, size_t nbytes) const`
  - Copy exactly the given bytes via `memcpy`, so neighbouring bytes are never
    modified.
  - Defined inline in the header, not in the `.cc` file, to keep the
    per-element access overhead low.
- Takes no lock; the caller holds the backend's storage lock.

### proxies::DummyRegisterElement (modified)

Location: backends/DummyBackend/include/DummyRegisterAccessor.h (modified)

- Stores `(rc, nbytes, RawByteAccess)` instead of `(rc, nbytes, buffer)`.
  `_nbytes` is 64-bit and the buffer pointer is gone.
- `operator T()` and `operator=(T)` convert into a temporary byte buffer of
  `_nbytes` and read or write it through the byte access.
- Inc/dec read through `operator T()`.

### proxies::DummyRegisterSequence (modified)

Location: backends/DummyBackend/include/DummyRegisterAccessor.h (modified)

- Constructed from `(rc, nbytes, pitch, backend, bar, byteOffset)`.
- `operator[](unsigned int sample)` returns the `DummyRegisterElement` at byte
  offset `byteOffset + pitch * sample`; the `reinterpret_cast` into the buffer
  is gone.
- `_pitch` and `_nbytes` are 64-bit.

### DummyRegisterAccessor (modified)

Location: backends/DummyBackend/include/DummyRegisterAccessor.h (modified)

- `getElement()` (removed) together with its 32-bit alignment checks
  (`address % sizeof(int32_t)` and
  `elementPitchBits % (8 * sizeof(int32_t))`) and its word-strided indexing.
- `getProxy(unsigned int index)` (changed)
  - Returns the element at byte offset
    `address + index * (elementPitchBits / 8)`.
  - Asserts `elementPitchBits % 8 == 0`; sub-byte pitches remain unsupported.
- Constructor (changed)
  - The inherited proxy base is constructed with a placeholder byte access and
    then given its converter capsule, `_nbytes = rawSize()` and the real byte
    access in the constructor body: the base is constructed before the member
    holding the capsule, so `rawSize()` is not available in the initialiser
    list.
- `setWriteCallback` (changed)
  - Passes `bar` and `address` uncast, without the former `uint8_t` and
    `uint32_t` truncation, so addresses above 4 GiB are not truncated.
- `getBufferLock()` (kept)
  - It stays as it is: it returns `std::unique_lock<std::mutex>` on
    `DummyBackend::mutex` and is not deprecated.
  - The caller holds it around every backdoor element access and releases it as
    soon as possible, since it blocks all other functionality of the backend.
    Holding it lets a caller perform many accesses under one lock instead of
    one lock per element.
  - The contract is kept because downstream projects rely on this API.
  - Accepted consequence: an element access performed while another lock is
    held can invert the lock order, as it could before the change.

### DummyMultiplexedRegisterAccessor (modified)

Location: backends/DummyBackend/include/DummyRegisterAccessor.h (modified)

- `_offsets`, `_nbytes`, `_pitch` (changed)
  - 64-bit. `_nbytes` comes from the capsule's `rawSize()` instead of
    `(width - 1) / 8 + 1`; the capsule is made for the channel's raw type, so
    both agree on the channel width.
- `operator[](unsigned int sequence)` (changed)
  - Builds a `DummyRegisterSequence` from the sequence's byte offset instead of
    a `int32_t*` into the internal buffer.
- No `getBufferLock()`, as before the change; a caller locking for it uses an
  accessor of the same backend.

### DummyRegisterRawElement (new)

Location: backends/DummyBackend/include/DummyRegisterAccessor.h (modified)

- Value-semantic element proxy holding
  `(boost::shared_ptr<DummyBackend>, bar, byteOffset)`.
- `RawType get() const` and `void set(RawType)` read and write
  `sizeof(RawType)` bytes through `RawByteAccess`.
- `operator RawType()`, `operator=(RawType)`, the compound assignments `+=`,
  `-=`, `*=`, `/=`, `%=`, `&=`, `|=`, `^=`, `<<=`, `>>=`, pre- and
  post-increment/decrement, and the binary `operator&` and `operator~`
  (returning `RawType`), so existing expressions such as `raw += 5`, `raw++`,
  `raw & mask` and `~raw` keep compiling and update the memory.

### DummyRegisterRawAccessor (modified)

Location: backends/DummyBackend/include/DummyRegisterAccessor.h (modified),
backends/DummyBackend/include/DummyBackend.h (modified)

- `class template<typename RawType = int32_t> DummyRegisterRawAccessor`,
  derived from `DummyRegisterRawElement<RawType>`
  - `static_assert` requires an integral `RawType`.
  - It returns value semantics instead of `int32_t&`.
- `operator[](unsigned int index)` (changed)
  - Returns the `DummyRegisterRawElement<RawType>` at byte offset
    `address + index * (elementPitchBits / 8)`.
- Register map construction (changed)
  - Asserts `elementPitchBits / 8 == sizeof(RawType)`, so a wrong instantiation
    is caught, and takes `bar` and `address` uncast.
- `DummyRegisterRawAccessor(boost::shared_ptr<DummyBackend> const& dev,
  uint64_t bar)` (new)
  - Register-less construction for a whole bar, used by the deprecated shim
    because a whole bar has no register map entry.
- Deduction guide
  - `DummyRegisterRawAccessor(shared_ptr<DeviceBackend> const&,
    std::string const&, std::string const&) -> DummyRegisterRawAccessor<int32_t>`,
    so a deduction-less declaration uses 32-bit elements like `getRawAccessor`.
  - Class template argument deduction does not apply in a non-static data
    member initialiser, so such a member must name
    `DummyRegisterRawAccessor<int32_t>` explicitly. This is part of the test
    adaptation; the guide still serves ordinary variable declarations.
- `getBufferLock()` (kept), not deprecated, same contract as on
  `DummyRegisterAccessor`.
- `std::bit_cast` needs an explicit conversion to `RawType` first, because it
  deduces the argument type and no implicit conversion applies to the
  value-semantic proxy. Conversions use direct-initialisation
  (`RawType(value)`), which the added tests follow as well.

### Utilities (modified)

Location: include/Utilities.h (modified), src/Utilities.cpp (modified)

- `createShmName` (removed)
  - Absorbed by `SharedDummyBackend::getSharedMemoryName`: constructing the
    shared-memory name does not belong in a general-purpose utility.

### Alternatives considered

- Keep `int32_t` as internal storage type: rejected, it keeps the
  `reinterpret_cast`s and blocks byte-aligned accessors.
- Chunk only SharedDummyBackend and keep full per-bar allocation for
  DummyBackend: rejected, although the plain DummyBackend does not suffer the
  construction cost, chunking both keeps them in sync and avoids supporting two
  storage models in the shared transfer helper and the backdoor accessors.
- Reserve the full map address space in the shared segment, or key the segment
  name by a map content hash: rejected. The shared memory filesystem (e.g. a
  64 MiB `/dev/shm` in containers) is often too small and creating the segment
  would be slow. A content hash would additionally split processes which only
  differ in a comment of the map file, and a mismatch diagnostic is not part of
  this change.
- Grow a single shared segment on demand via `managed_shared_memory::grow`:
  rejected, Boost.Interprocess only offers off-line growing (every process must
  unmap first) and it remaps the segment, invalidating the raw pointers which
  address the shared chunks.
- Track the materialised chunks in a fixed registry in the home segment:
  rejected, a `managed_shared_memory` segment cannot grow, so the registry
  would impose an artificial upper bound; the linked chain is unbounded.
- Discover the chunk segments by scanning `/dev/shm` for the name prefix:
  rejected, Boost.Interprocess has no cross-segment enumeration and it would
  add a Linux-only filesystem dependency.
- Create the chunk segment first and link it afterwards: rejected, a crash in
  between leaks the segment, which is not reachable from the chain and whose
  name no process knows.
- Lock the storage inside the backdoor accessors, one lock per element access,
  with the caller holding nothing: rejected, it breaks the locking contract
  downstream projects rely on and rules out many accesses under one lock.
- Chunk the interrupt storage as well: rejected, it is already bounded
  (`maxInterruptEntries`, `SHARED_MEMORY_N_MAX_MEMBER`) and fails loudly when
  full, and the dispatcher caches pointers into the array.

## Test plan

- tests/executables_src/testDummyBackend.cpp (modified)
  - Chunk counts are observed through the `TestableDummyBackend` subclass,
    which exposes `_barChunks`, and addresses are built from the public
    `DummyBackendBase::CHUNK_SIZE`, so the tests depend on neither the concrete
    chunk size nor the container type.
  - testChunkedWriteReadAcrossChunkBoundary
    - A transfer straddling a chunk boundary reads back correctly, only the two
      touched chunks exist, and the bytes before and after the written range
      are still zero. Covers the stitching in `transferChunked` and the
      `DummyBackend` storage.
  - testChunkedReadUntouchedChunkYieldsZeros
    - A read from a never-touched chunk yields zeros and materialises exactly
      that one chunk. Covers the "reads materialise missing chunks too" rule.
  - testChunkedWriteMaterialisesOnlyTouchedChunk
    - A write materialises one chunk. Covers lazy creation by `getChunk`.
  - testChunkedAccessBeyondMapDefinedRange
    - Reading and writing far beyond any map-defined range of an arbitrary bar
      works, and only that bar's chunk exists afterwards. Covers "any address
      is valid".
  - testChunkedBarsAreIndependent
    - The same offset in another bar is unaffected. Covers the `(bar,
      chunkIndex)` key.
  - testDeprecatedBarContentsCompatShim
    - `_barContents[bar][wordIndex]` compiles through a subclass, with the
      deprecation warning suppressed around the legacy expression, and reads
      and writes the `int32_t` word at `wordIndex * sizeof(int32_t)`, also for
      any bar and word index. Covers `BarContentsCompat` and the inherited
      protected access.
  - testChunkedTransferSizeMustBeMultipleOfWordSize
    - `read` and `write` still reject a transfer size which is not a multiple
      of the word size with `logic_error`, and materialise no chunk. Covers the
      remaining size check after `TRY_REGISTER_ACCESS` was dropped.
  - testReadWriteSingleWordRegister, testReadWriteMultiWordRegister,
    testWriteCallbackFunctions
    - Adapted: the address and size previously derived from the bar length now
      come from the map file entry, and the assertions observe lazily
      materialised content. The former `logic_error` expectations for a
      transfer at or beyond the map-defined bar end are dropped, because any
      address is valid now.
  - testOpenClose, testFinalClosing
    - Adapted: they assert that chunks were materialised instead of inspecting
      the former per-bar map, and drop the `_readOnlyAddresses` assertion.
  - testIsWriteRangeOverlap
    - Adapted to the pure overlap semantics; the read-only cases go away with
      the removed members.
  - testReadOnly (removed)
    - The dummy backend no longer has a read-only feature, so the test goes
      with `setReadOnly`, `_readOnlyAddresses` and `isReadOnly`. The property it
      checked, that the backend-level restriction blocks a write, is
      deliberately dropped together with the feature.
    - Read-only enforcement from the map file stays covered by
      testWriteToReadOnlyRegister, which writes through the Device interface and
      expects the accessor-layer `logic_error`.
- tests/executables_src/testDummyRegisterAccessor.cpp (modified)
  - testChunkedBackdoorByteAlignedRegister
    - A register at an odd byte offset with a non-32-bit pitch is read and
      written correctly, and a word just after the register stays untouched.
      The register comes from a temporary map file the test writes. Covers the
      byte-granular element access of `DummyRegisterAccessor` and
      `RawByteAccess`.
  - testChunkedBackdoorRegisterSpanningChunkBoundary
    - A register straddling a chunk boundary works through the backdoor
      accessor, with the address built relative to `CHUNK_SIZE`. Covers the
      chunk discontinuity in the accessor path.
  - testChunkedBackdoorRawAccessorValueSemantics
    - The raw accessor compiles and updates the memory for the
      compound-assignment operators, inc/dec, `&`, `~` and the conversion to
      the underlying type. Covers `DummyRegisterRawElement`.
  - testChunkedBackdoorRawAccessorNonDefaultRawType
    - The raw accessor for a non-default `RawType` (`int16_t`) accesses the
      memory correctly, obtained through the templated `getRawAccessor`.
  - testChunkedBackdoorRawAccessorDeductionGuide
    - A deduction-less declaration resolves to `int32_t`.
  - testChunkedBackdoorLockingContract
    - `getBufferLock()` compiles without a deprecation warning (deprecation
      warnings are errors in this translation unit), and several element
      accesses, including a chunk materialisation, work under one caller-held
      lock. A self-locking accessor would deadlock here, so this covers the
      locking contract.
  - testRegisterAccessor (rewritten)
    - Exercises the public API (ordinary accessors) instead of the backdoor
      accessor against itself; the element reads, writes and inc/dec assertions
      it already made stay.
  - testMuxedRegisterAccessor (adapted)
    - Holds the buffer lock around the backdoor element accesses, taken through
      an accessor of the same backend since
      `DummyMultiplexedRegisterAccessor` has none.
- tests/executables_src/testSharedDummyBackend.cpp (modified)
  - testHugeAddressSpaceMaterialisesOnlyTouchedChunks
    - A temporary `.jmap` file with the mandatory members (`mapFormatVersion`,
      `addressSpace`, `interruptHandler`, `metadata`) places its register at a
      1000 TB byte offset (the element count is 32-bit, so the address space
      comes from the offset); opening it and accessing only the first and the
      last few bytes
      works, exactly two chunk segments exist, and nothing is left behind after
      the last process leaves. Full reservation would exhaust any shared
      memory, so succeeding proves lazy materialisation. Covers the map file
      independence of the chunk size and `getRequiredMemoryWithOverhead`.
  - testChainCleanupRemovesAllChunks
    - Five chunks across three bars, materialised interleaved so the chain is
      not sorted, are all removed when the last process leaves. Covers
      `appendToChain` and `removeAllChunks`.
  - testCleanupRemovesChunkBeyondMapRange
    - A write to a chunk far beyond the map-defined range leaves no chunk
      segment behind after close, because the last process leaving removes
      every segment.
  - testWriteBeyondMapDefinedSize
    - A read beyond the map-defined size yields zeros, and a write there
      materialises chunks on demand and reads back. Covers lazy creation and
      zero initialisation on the shared path.
  - testJoinSegmentWithIncreasedBarSizes
    - A forked process rewrites the same temporary map file under the same name
      with increased bar sizes and joins the existing segment; it reads the
      first process's value, writes into the increased range and does not
      crash. Covers map file independence and the shared-chunk sharing between
      processes.
  - testDanglingChainLinkIsToleratedOnCleanup
    - After a successor segment is removed behind the backend's back, close
      tolerates the dangling link, removes the still-existing chunk and leaves
      nothing behind. Covers the skip in `removeAllChunks`.
- tests/unitTestsNotUnderCtest/testSharedDummyBackendExt.cpp (modified)
  - testLayoutVersionPartOfSegmentName
    - The segment name is the unversioned base plus `_v` and
      `SHARED_MEMORY_LAYOUT_VERSION`, and the name of a process with the next
      layout version differs from it. Covers `getSharedMemoryName` and the
      requirement that incompatible versions cannot attach. The executable is
      not registered with ctest; `tests/scripts/testSharedDummyBackendPidManagement.sh`
      runs its named cases.
  - Name derivation (adapted)
    - The module-level `shmName` comes from
      `SharedDummyBackend::getSharedMemoryName` instead of the removed
      `Utilities::createShmName`.
  - testVerifyMemoryDeleted, testVerifyCleanup (adapted)
    - They assert the absence of the derived chunk segments as well, so the pid
      management script still detects a chunk leaked by a killed process.
- tests/unitTestsNotUnderCtest/testSharedDummyBackendUnifiedExt.cpp (modified)
  - Name derivation (adapted)
    - Same replacement of `Utilities::createShmName`.
- tests/executables_src/testSharedDummyBackendUnified.cpp (modified)
  - Name derivation (adapted)
    - Same replacement of `Utilities::createShmName`.
- tests/executables_src/testMapFileSearch.cpp (modified)
  - SharedDummyShmNameDerivedFromResolvedPath (adapted)
    - Derives the name through `SharedDummyBackend::getSharedMemoryName`; the
      assertion that equivalent map file spellings yield the same name stays.
- tests/executables_src/testLMapBackendUnified.cpp (modified)
  - OneDRegisterDescriptorBase (adapted)
    - The comment on the existing explicit buffer lock is reworded to the new
      contract; the lock itself was already held at the baseline.
- tests/executables_src/testNumericAddressedBackendRegisterAccessor.cpp
  (modified)
  - testConversionTypes (adapted)
    - Wraps the raw element in `int32_t(...)` before `std::bit_cast`, and
      rewords the comment on the existing buffer lock.
- tests/executables_src/testNumericAddressedBackendUnified.cpp (modified)
  - ShortRaw_base (adapted)
    - Names `DummyRegisterRawAccessor<int32_t>` explicitly, because class
      template argument deduction does not apply in a non-static data member
      initialiser.
  - OneDRegisterDescriptorBase (adapted)
    - Comment-only adaptation of the existing explicit buffer lock.

## Deferred issue

- DI-1 [DONE] The internal locking of the dummy backdoor accessors breaks the
  caller-owned buffer-lock contract: the accessors lock the backend mutex
  internally, one lock per element access, so downstream code that relies on
  `getBufferLock()` and performs many element accesses under one lock breaks,
  and nested locking inverts the lock order. Resolution: drop the internal lock
  and restore `getBufferLock()` on the backdoor accessors, so the caller holds
  the lock as before.
- DI-2 [DONE] CR document defect: the deferred-issue entries were truncated
  mid-sentence. Both the affected descriptions and their resolutions are
  restored, and each entry is wrapped over several lines so no writer cuts it
  again. The remaining entries which reported the same truncation are marked
  `DUPLICATE`.
- DI-3 [DONE] `testMuxedRegisterAccessor` in
  tests/executables_src/testDummyRegisterAccessor.cpp accessed the bar contents
  through the backdoor accessors without holding the buffer lock: the raw
  backdoor `muxedBackdoor` and the `someMuxedRegister` element accesses. This
  contradicted the specification (every element access requires the caller to
  hold the lock; `DummyMultiplexedRegisterAccessor` has no `getBufferLock()`, so
  the lock is taken through an accessor of the same backend,
  `device->muxedBackdoor->getBufferLock()`). Resolution: hold that lock around
  the accesses in `testMuxedRegisterAccessor`.
- DI-4 [DONE] Spec/code mismatch: the specification stated each backend
  implements "one virtual storage method returning a `std::byte*` to a chunk"
  and that the transfer helper "calls the virtual storage method for each
  touched chunk", but the implementation has no virtual method at all:
  `DummyBackendBase::transferChunked` is `static` and receives the storage
  method as a callback, and both `DummyBackend::getChunk` and
  `SharedDummyBackend::getChunk` are plain non-virtual member functions.
  Resolution: the specification now describes the static helper plus the
  per-backend `getChunk` callback (see "DummyBackendBase").
- DI-5 [DUPLICATE] Reported the truncated deferred-issue entries of DI-3 and of
  the entries recorded after it, including the missing final newline of the
  file.
- DI-6 [DUPLICATE] Reported that DI-5's correction had not taken effect and that
  DI-3 still ended mid-sentence.
- DI-7 [DUPLICATE] Reported the same truncation again, after DI-6 had been
  marked `FOLDED-IN`.
- DI-8 [DUPLICATE] Reported that the section was truncated from DI-3 on, so the
  entries of DI-4, DI-5 and DI-6 were unreadable. Its correction is the one
  folded as DI-2.
- DI-9 [ACCEPTED] tests/executables_src/testUioBackendUnified.cpp fails on this
  machine: RawUioAccess reports 'UioMmap construction failed'. The test file is
  identical to the baseline and its failure is environmental - the uio_dummy
  device exposes a bogus map size (0x00000000a0804020) without a matching
  /dev/uio0 node, so mmap fails. This is outside the change; the test is a
  pre-existing environmental failure, not a regression.
- DI-10 [DONE] Several new shared-dummy chunk tests touched a whole
  CHUNK_SIZE-sized area per bar, so a single transfer (e.g. write(bar0, 4*CHUNK,
  &word, 4)) spans 4096 chunks. Each materialised chunk costs 1 MiB + 64 KiB,
  the huge-map test alone reserved about 8.25 GiB in /dev/shm, the chain test
  about 3 GiB and testJoinSegmentWithIncreasedBarSizes 4 MiB per process. This
  contradicts Requirements 'Nothing outside the chunk arithmetic depends on the
  concrete chunk size' (the write size did) and the Test plan, whose cases say
  'the first and the last few bytes' and 'only that bar's chunk exists'.
  Observed side effects: several tests wrote the same base name in the same
  second, so they overwrote each other's temporary .jmap files (a one-word map
  replaced by a 4 KiB one), and one scenario crashed a later test with 'semId
  already exists' because the aborted test left the home segment behind.
- DI-11 [ACCEPTED] Chunk tests keep their temporary .jmap files in the working
  directory instead of removing them at the end. testDummyBackend leaves 7 files
  and testDummyRegisterAccessor 6 per run (the unique counter in
  writeSingleRegisterJmap/writeChunkedBackdoorJmap prevents name collisions,
  which fixes the overwrite part of DI-10, but the files accumulate), and one
  file of writeJmap in tests/executables_src/testSharedDummyBackend.cpp is left
  behind by the gtest-less abort path. The files are build-directory clutter
  only; they are not tracked by git and do not influence any other test.
- DI-12 [ACCEPTED] tests/executables_src/testUioBackendUnified.cpp fails on this
  machine with 'UioMmap construction failed'. The file is identical to the
  baseline; the uio_dummy device exposes a bogus map size, so the failure is
  environmental and outside the change (already recorded as DI-9).
- DI-13 [DONE] backends/DummyBackend/include/DummyBackendBase.h still defines
  the `TRY_REGISTER_ACCESS` macro together with its "macro to avoid code
  duplication" comment and `#include <sstream>`. The Specifications of
  `DummyBackend` state that the macro is removed, and nothing in the tree uses
  it any more, so it is dead code in an installed header. Removing it also makes
  `<sstream>` unused there.
- DI-14 [DONE] In tests/executables_src/testDummyRegisterAccessor.cpp the `//
  NOLINTNEXTLINE(readability-convert-member-functions-to-static)` preamble line
  of each of the six new chunked backdoor test cases is 126 columns long. The
  project limit is 120 columns, and clang-format does not reflow comments, so it
  cannot fix these lines. Shorten the trailing rationale (the NOLINT itself
  stays).
- DI-15 [DONE] Two multi-line Doxygen comments in
  backends/DummyBackend/include/DummyRegisterAccessor.h, the ones of
  `DummyRegisterAccessor::getBufferLock()` and of
  `DummyRegisterRawAccessor::getBufferLock()`, close with `*/` at the end of the
  last text line. The style requires the closing token on its own line.
- DI-16 [DONE] Three comments added by the change state something untrue.
  `DummyBackend::getChunk()` in backends/DummyBackend/src/DummyBackend.cc says
  that `operator[]` default-constructs a zero-initialised CHUNK_SIZE big vector
  (it yields an empty vector, and the `resize` fills it).
  `SharedMemoryManager::walkToTail()` in
  backends/SharedDummy/src/SharedMemoryManager.cc says it maps the segment
  read-only, but it opens it read-write. The comment above
  `increasedRangeAddress` in tests/executables_src/testSharedDummyBackend.cpp
  calls the four-element map a "map-defined size of 1024 bytes" (that map
  defines 16 bytes; 1024 is the element count of the increased map).
- DI-17 [DONE] Unused includes were added by the change: `<atomic>` in
  tests/unitTestsNotUnderCtest/testSharedDummyBackendExt.cpp (clang-tidy reports
  it) and `<cstdio>` in tests/executables_src/testDummyBackend.cpp and
  tests/executables_src/testDummyRegisterAccessor.cpp (neither file uses
  std::remove or a printf family function). Remove them.
- DI-18 [DONE] Two redundant constructs are left from the macro removal.
  `DummyBackend::write` in backends/DummyBackend/src/DummyBackend.cc still wraps
  lock, checks and transfer in an extra brace scope that only the removed
  `TRY_REGISTER_ACCESS` needed. `SharedMemoryManager::appendToChain` in
  backends/SharedDummy/src/SharedMemoryManager.cc has an if/else whose
  empty-chain branch calls `clear()` on a just default-constructed string, which
  is a no-op; `std::string previousLinkHolder = tailName;` expresses the same.
- DI-19 [ACCEPTED] `SharedMemoryManager::getRequiredMemoryWithOverhead` in
  backends/SharedDummy/src/SharedMemoryManager.cc keeps the fixed base allowance
  of the home segment as a bare 4096 in the sum. A named constant next to
  `CHUNK_SEGMENT_SIZE` would be clearer, but the value is not wrong and the
  comment explains it.
- DI-20 [DONE] Two includes became dead through the change and clang-tidy-22
  reports them as new misc-include-cleaner warnings: `DummyRegisterAccessor.h`
  in backends/DummyBackend/src/DummyBackend.cc (its only use, the out-of-line
  `DummyBackend::getRawAccessor`, moved into the header) and `Utilities.h` in
  backends/SharedDummy/src/SharedMemoryManager.cc (the removed
  `Utilities::createShmName` was its only use). The no-warnings policy forbids
  new linter warnings. Remove both; DummyBackend.cc then needs `#include
  "DummyBackend.h"`, since it only got the class header through the accessor
  header.
- DI-21 [DONE] clang-tidy-22 reports
  readability-convert-member-functions-to-static for
  `SharedMemoryManager::getRequiredMemoryWithOverhead` in
  backends/SharedDummy/src/SharedMemoryManager.cc. Since the bar sizes went
  away, the function no longer touches a member, so it is a new linter warning:
  make it `static` (the class declaration in
  backends/SharedDummy/include/SharedDummyBackend.h changes accordingly, which
  the Specifications do not forbid) or suppress the warning with a NOLINT and a
  reason.
- DI-22 [ACCEPTED] clang-tidy-22 reports modernize-use-ranges for the
  `std::fill` and `std::all_of` calls of the new
  `testChunkSegmentsAppearAndVanish` in
  tests/unitTestsNotUnderCtest/testSharedDummyBackendExt.cpp: fixable, but the
  same idiom is used throughout the baseline tests (e.g.
  `BOOST_REQUIRE(dummyBackend->_barContents[0].size() >= 13)` era code and other
  `std::all_of` loops), so the new lines follow local practice and do not
  justify another round.
- DI-23 [ACCEPTED] clang-tidy-22 reports
  llvm-prefer-static-over-anonymous-namespace for the new helper
  `chunkSegmentName` in the anonymous namespace of
  tests/unitTestsNotUnderCtest/testSharedDummyBackendExt.cpp. The same file
  already carries this warning at the baseline (for `interrupt_handler`), so the
  helper follows the file's convention; cosmetic only.
- DI-24 [ACCEPTED] tests/executables_src/testUioBackendUnified.cpp fails on this
  machine with 'UioMmap construction failed'. The file is identical to the
  baseline; the uio_dummy device exposes a bogus map size without a matching
  /dev/uio0 node, so the failure is environmental and outside the change
  (already recorded as DI-9 and DI-12).
- DI-25 [ACCEPTED] The new ctest testSharedDummyBackend and the unchanged ctest
  testSharedDummyBackendPidManagement share the same SharedDummyBackend instance
  (same map file path, instance-id 1, user), so the two test executables contend
  for it when ctest schedules them in parallel. This produced a series of
  intermittent failures of the pid-management script
  (boost::interprocess::lock_exception in the recovery path, 'Maximum number of
  accessing members reached', a failed SIGINT shutdown, and chunk segments left
  behind). The change is nonetheless re-runnable: after the previous round had
  aborted, five consecutive full runs (that is, six runs after cleaning /dev/shm
  once) and the isolated, restricted-parallel and fully parallel runs of these
  tests all pass. The contention is inherent to the test setup, which the
  baseline already had, not a behaviour regression of the change (segments now
  carry the layout version, so they no longer survive the base name being
  reused).
- DI-26 [ACCEPTED] Some pre-existing pid-management race conditions are reached
  far more often now, because the number of new shared-dummy cases makes the
  instance busier. Two were observed: (a) the child application started by
  SystemTests/testReadWrite fails with control_before_baseline::lock_exception
  from SharedMemoryManager's constructor; the constructor's lock_exception
  recovery only removes the home segment and the mutex, not the semaphore named
  after the same base (`sem.<name>`, left is retained) and keeps no layout
  version; these can silently consume the reading 'value' of the shared-dummy
  test. (b) testReadWrite with KEEP_RUNNING can ignore SIGINT for up to 20 s
  when 'Maximum number of accessing members reached' is raised, which makes the
  script's bounded SIGINT wait report 'Further results may be corrupted!'. Both
  are timing-only findings; the file involved in (a) is identical to the
  baseline. The code leaves no state after the runs: no segments in /dev/shm,
  worktree clean.
- DI-27 [REJECTED] Invalid: `DummyBackend::write` in
  backends/DummyBackend/src/DummyBackend.cc releases `mutex` before the write
  callbacks run. Its brace scope at lines 97-108 wraps the lock, the checks and
  `transferChunked`, and closes before
  `runWriteCallbackFunctionsForAddressRange()` at line 111, which matches the
  baseline and the comment that describes it. A callback calling
  `writeRegisterWithoutCallback()` therefore does not self-deadlock, as
  `testWriteCallbackRunsWithoutBackendLock` in
  tests/executables_src/testDummyBackend.cpp:363 shows.
- DI-28 [REJECTED] Invalid: DI-27 is resolved. In
  backends/DummyBackend/src/DummyBackend.cc the brace scope at lines 97-108
  closes before `runWriteCallbackFunctionsForAddressRange()` at line 111, so the
  lock is released when the write callbacks run, as at the baseline. The claimed
  reproduction `testWriteCallbackRunsWithoutBackendLock` in
  tests/executables_src/testDummyBackend.cpp:363 calls
  `writeRegisterWithoutCallback()` from the callback and would deadlock if the
  lock were held, so the report contradicts the code and the passing test.
- DI-29 [DONE] tests/executables_src/testDummyBackend.cpp carries an
  uncommitted, unplanned addition: the new test case
  `testWriteCallbackRunsWithoutBackendLock` (symbol in
  tests/executables_src/testDummyBackend.cpp, right after
  `testWriteCallbackFunctions`). It is not named by any bullet of the Test plan,
  is in no commit on the branch, and exists only as a working-tree change. The
  playbook's "One change, one kind" and the implement procedure forbid changing
  anything the specifications do not name, and tests are written in the
  tests-write phase, not here. It was apparently added to support the
  DI-27/DI-28 rejections, but those are already settled from the code itself:
  the brace scope in `DummyBackend::write` is inherited from the baseline and
  closes before `runWriteCallbackFunctionsForAddressRange()`, so the
  callback-lock claim is verifiable without a new test. Remove the test case so
  the tree holds only what the specifications name.
- DI-30 [ACCEPTED] backends/DummyBackend/include/DummyBackend.h, the declaration
  of the deprecated member `_barContents`: its `//
  NOLINTNEXTLINE(misc-non-private-member-variables-in-classes)` suppresses
  nothing, because that check is not enabled by the project's `.clang-tidy`
  (verified: removing the comment yields no warning at that declaration). A
  suppression for a disabled check is dead noise in an installed header, but it
  is cosmetic and does not justify another round.
- DI-31 [IMPLEMENTED] tests/executables_src/testSharedDummyBackend.cpp,
  testHugeAddressSpaceMaterialisesOnlyTouchedChunks: the test passes
  numberOfElements = 1000^5/4 = 250000000000000 to writeJmap(), which far
  exceeds the 32-bit NumericAddressedRegisterInfo::nElements and is silently
  truncated (to 2838601728 elements, about 11.35 GB). The map file therefore
  does not declare the 1000 TB address space; the Test plan requires the
  register to be placed at a 1000 TB byte offset precisely because the element
  count is 32-bit. Consequently the comments 'A map file declaring an
  unreasonably huge address space (1000 TB)' and the 'last bytes, within the
  map-defined range' are untrue. This does not justify another round: the test
  still accesses an address of about 1000 TB, and the
  any-address/lazy-materialisation properties are additionally covered by
  testChunkedAccessBeyondMapDefinedRange, testWriteBeyondMapDefinedSize and the
  huge declared bar. Recommended later correction: keep the element count small
  and declare the register at a 1000 TB offset, as the Test plan states.
- DI-32 [DONE] Two new test cases of the change never execute.
  tests/unitTestsNotUnderCtest/testSharedDummyBackendExt.cpp:274
  (testLayoutVersionPartOfSegmentName) and :295
  (testChunkSegmentsAppearAndVanish) are dead code: the executable is not
  registered with ctest, and
  tests/scripts/testSharedDummyBackendPidManagement.sh (lines 24, 139, 169)
  invokes only Suite/testVerifyCleanup and Suite/testVerifyMemoryDeleted, so
  neither case is ever run. This contradicts the Test-panel bullet of
  testLayoutVersionPartOfSegmentName, which states the script runs its cases,
  and the comment at testSharedDummyBackendExt.cpp:292, which claims the chunk
  test runs inside testVerifyCleanup. The layout-version suffix requirement is
  therefore asserted nowhere at run time
  (tests/unitTestsNotUnderCtest/testSharedDummyBackendExt.cpp:281 is its only
  assertion). Wire both cases into the pid-management script (or fold the
  version-suffix check into an invoked case), and correct or drop the false
  comment; testChunkSegmentsAppearAndVanish is not named by the Test plan, so
  its comment must not describe a wiring that does not exist.
- DI-33 [DONE] The rewritten testRegisterAccessor in
  tests/executables_src/testDummyRegisterAccessor.cpp:229 lost the
  increment/decrement coverage of the backdoor element proxy
  DummyRegisterElement. The Test plan says the element reads, writes and inc/dec
  assertions the old test made stay, but the new body uses the ordinary
  one-dimensional accessor and contains no ++/-- on a backdoor element (the
  baseline test exercised someRegister[1]++/-- and pre-inc/dec). No other test
  covers DummyRegisterElement's inc/dec path (the inc/dec in
  testChunkedBackdoorRawAccessorValueSemantics only covers
  DummyRegisterRawElement), so the change's inc/dec-through-operator T()
  behaviour is untested. Restore those assertions on a DummyRegisterAccessor
  element, under the caller-held buffer lock.
- DI-34 [ACCEPTED] Test plan, testChunkedBackdoorByteAlignedRegister: the bullet
  says a register at an odd byte offset with a non-32-bit pitch. The implemented
  MISALIGNED register has a 4-byte (32-bit) pitch at byte offset 3
  (tests/executables_src/testDummyRegisterAccessor.cpp:50-61). The byte-granular
  behaviour is covered by the odd offset and a 2-byte pitch by the SIXTEEN_BIT
  register, so only the plan wording is imprecise; not worth another round.
- DI-35 [ACCEPTED] Test plan, last bullet for
  tests/unitTestsNotUnderCtest/testSharedDummyBackendExt.cpp says
  testVerifyMemoryDeleted and testVerifyCleanup both assert the absence of the
  derived chunk segments. testVerifyCleanup (line 239) is unchanged and asserts
  nothing about chunk segments; only testVerifyMemoryDeleted (line 259) does,
  together with the unplanned testChunkSegmentsAppearAndVanish. The intended
  coverage exists, so the plan wording alone is off.
- DI-36 [ACCEPTED] DI-18 is marked DONE although its first half was (correctly)
  not applied: DummyBackend::write in
  backends/DummyBackend/src/DummyBackend.cc:96-110 still keeps the brace scope
  around the lock, checks and transferChunked. That scope is inherited from the
  baseline and is required, because the mutex must be released before
  runWriteCallbackFunctionsForAddressRange() runs (as DI-27/DI-28 also state);
  removing it would hold the lock during the callbacks. Only the appendToChain
  half is fixed (std::string previousLinkHolder = tailName at
  SharedMemoryManager.cc:146). DI-18's premise is wrong, so no code change is
  needed, but the item should read REJECTED rather than DONE.
- DI-37 [ACCEPTED] DI-25 recurrence, made more visible by the newly wired cases:
  when ctest runs testSharedDummyBackend and testSharedDummyBackendPidManagement
  together, they contend for the same SharedDummyBackend instance (same map
  file, instance-id 1, user). Observed failure modes: 'Maximum number of
  accessing members reached', 'Interrupted system call', and
  boost::interprocess::lock_exception in testReadWrite,
  testChunkSegmentsAppearAndVanish and testVerifyCleanup; the script reports
  'Shared memory has not been cleaned up properly'. One such run left the home
  segment plus one chunk segment in /dev/shm, which then poisoned the following
  testSharedDummyBackend run. This is the contention already recorded in DI-25
  (inherent to the test setup that the baseline shares, not a behaviour
  regression): sequential runs of both tests, five of six consecutive full
  parallel ctest runs and the isolated runs all pass. Recommended later
  correction: make the script's cleanup hook
  (tests/scripts/testSharedDummyBackendPidManagement.sh) also verify/remove
  leftover chunk segments, as it already re-runs testVerifyCleanup, and keep the
  constraint that limits parallel execution of the two executables.
- DI-38 [DONE] Two includes became dead through the change and clang-tidy-22
  reports them as new misc-include-cleaner warnings, which the no-warnings
  policy forbids (same class of problem as DI-20). 1) `#include <set>` in
  backends/DummyBackend/include/DummyBackend.h: its only user was the removed
  `_readOnlyAddresses` member (`std::set<std::pair<uint64_t, uint64_t>>`), and
  the header no longer mentions `std::set` at all. 2) `#include <vector>` in
  backends/SharedDummy/include/SharedDummyBackend.h: its only user was the
  removed `std::vector<std::string> listNamedElements()` declaration; the header
  now uses only `boost::interprocess::vector` (from containers/vector.hpp).
  Remove both includes. No other new warnings were introduced: every other
  warning on the changed files already exists at the baseline.
- DI-39 [DONE] Untrue comment in
  backends/DummyBackend/include/DummyRegisterAccessor.h, in the out-of-line
  definition of `DummyBackend::getWholeBarRawAccessor`: "(and shared_from_this()
  would be const here)". `getWholeBarRawAccessor` is a non-const member
  function, and `BarContentsCompat::operator[]` reaches it through a non-const
  `DummyBackend*`, so `shared_from_this()` would return an ordinary
  `boost::shared_ptr<DeviceBackend>` (which is exactly what the accessor
  constructor takes) and would not be const. The real reason for the no-op
  deleter is that a backend need not be owned by a shared pointer at all: the
  tests create stack instances, and `shared_from_this()` would throw
  `boost::bad_weak_ptr` there. State that reason instead, so a maintainer does
  not read a false constraint into the installed header.
- DI-40 [DONE] Untrue comment in
  tests/executables_src/testDummyRegisterAccessor.cpp, in
  `testChunkedBackdoorLockingContract`: "The chunk materialisation takes the
  same lock internally, so a self-locking accessor would deadlock here." The
  chunk materialisation takes no lock: `DummyBackend::getChunk` and
  `DummyBackendBase::transferChunked` are lock-free and the caller's buffer lock
  is the only lock involved (the test uses a plain `DummyBackend`, not the
  shared one, whose interprocess mutex would be taken by the backend's own
  `read`/`write` only). The deadlock would come from an accessor which takes
  `DummyBackend::mutex` itself while the caller already holds it; say that
  instead.
- DI-41 [ACCEPTED] Wording error in the comment of
  `testChunkedBackdoorByteAlignedRegister` in
  tests/executables_src/testDummyRegisterAccessor.cpp: "so the low byte of a
  word at offset 0 (bytes 0..2) is zero" describes three bytes as one low byte.
  The assertion (`word & 0x00ffffff == 0`) is correct, and the register's first
  byte at offset 3 is covered as well, so only the wording is off; not worth
  another round.
- DI-42 [DEFECT] Intermittent failure of the pid/robustness robustness scenario
  in backends/SharedDummy/src/SharedMemoryManager.cc. The scenario
  `testReadWrite KEEP_RUNNING` + `testMakeMess` killed within ~0.2 s of starting
  (the script's own 0.2 s delay at
  tests/scripts/testSharedDummyBackendPidManagement.sh:159) leaves the instance
  in a state from which the surviving process aborts: (a) `assert(chunk !=
  nullptr)` in the existing-segment fast path of
  `SharedMemoryManager::findOrConstructChunk` fires, and (b)
  `SharedDummyBackend::SharedMemoryManager::~SharedMemoryManager` catches
  `interprocess_exception` and calls `std::terminate()`. The process also gets
  `lock_exception` from `SharedDummyBackend`'s constructor recovery
  (SharedDummyBackend.cc:28), whose `shared_memory_object::remove` +
  `named_mutex::remove` + `goto retry` window overlaps a live process. Measured
  over the same script repeated 8 times from a clean /dev/shm: baseline branch
  a9868b60 passes 8/8, this branch fails 1/8 (with abort/terminate); over the
  crash scenario repeated 8 times, baseline fails 8/8 while the branch fails
  5/8, so the branch has changed how this contention plays out, exactly the
  regression DI-25 claims does not exist. Consequently the full ctest suite is
  not reliably green: 4 back-to-back `ctest -j8` runs on this branch failed
  testSharedDummyBackendPidManagement and the new testSharedDummyBackend in 2 of
  them, while 4 equivalent runs on the baseline failed only the environmental
  testUioBackendUnified. `std::terminate()` in the destructor is reachable from
  that path, which contradicts the Requirement 'A map file with changed content
  under the same name must not crash or raise confusing errors'. The code needs
  to tolerate a link or chunk segment vanishing while it is being followed (skip
  a dangling link, map chunks defensively, do not terminate from the
  destructor), instead of the current abort/terminate behaviour. Note: DI-25
  through DI-28 and DI-37 recorded this as accepted test-setup contention; that
  assessment does not hold against the baseline comparison above.
- DI-43 [ACCEPTED] DI-31 corrected:
  tests/executables_src/testSharedDummyBackend.cpp,
  testHugeAddressSpaceMaterialisesOnlyTouchedChunks passed 1000^5/4 elements,
  which the 32-bit NumericAddressedRegisterInfo::nElements truncates, so the map
  declared about 11 GB instead of 1000 TB. Fixed in this phase as DI-31's
  recommended correction: the register now sits at a 1000 TB byte offset with 4
  elements, and the case comment says so. The Test plan bullet was not
  imprecise; the implementation of this test deviated from it, and the fault had
  been recorded as acceptable rather than fixed. No other test touched.
- DI-44 [ACCEPTED] DI-34 and DI-41 wording:
  testChunkedBackdoorByteAlignedRegister uses a 4-byte pitch at byte offset 3
  (the 2-byte pitch comes from the SIXTEEN_BIT register), while its comment
  calls three bytes at offsets 0..2 'the low byte of a word'. Behaviour and
  assertions are correct; only the comments are imprecise, so no another round
  is needed.
- DI-45 [DEFECT] DI-42 is only partly resolved. The abort and the
  std::terminate() reachable from a chunk or link segment vanishing while it is
  followed are gone: SharedMemoryManager::findOrConstructChunk in
  backends/SharedDummy/src/SharedMemoryManager.cc now maps a chunk segment only
  when that mapping succeeds (the assert(chunk != nullptr) fast path is replaced
  by a try-map-then-find), recreates a mapped or existing segment that carries
  no CHUNK_SIZE big vector of SHARED_MEMORY_CHUNK_VECTOR_NAME, walkToTail and
  removeAllChunks end the walk on a segment that vanishes instead of letting the
  boost interprocess_exception escape, and appendToChain writes the successor
  link through find_or_construct and rolls a failed link back as best effort. A
  dangling link to a missing chunk is skipped by removeAllChunks
  (testDanglingChainLinkIsToleratedOnCleanup passes). Verified: the script
  repeated 8 times from a clean /dev/shm on this branch has no abort and no
  terminate, and three back-to-back full `ctest -j8` runs fail only the
  environmental testUioBackendUnified. Remaining: the robustness scenario still
  fails intermittently, 1 of 8 script runs from a clean /dev/shm (baseline
  a9868b60: 0 of 8) with 'boost::interprocess::interprocess_exception:
  Interrupted system call' in testReadWrite followed by 'SharedDummyBackend:
  stale lock detected, removing mutex...' and
  'boost::interprocess::lock_exception' in
  testChunkSegmentsAppearAndVanish/testVerifyCleanup, plus a chunk segment left
  behind. The trigger is the SIGINT-delivered interprocess_exception in the
  surviving testReadWrite process (pre-existing at the baseline in
  SharedMemoryManager's lock acquisition and SharedDummyBackend's constructor),
  which now happens while that process holds a SharedMemoryManager and cleans
  up: the constructor recovery path removes the home segment and then the
  named_mutex under a process which just acquired it, so that process re-locks a
  fresh mutex of the new segment via the stale named_mutex binding and ends in
  lock_exception. The fix has to make the recovery and the cleanup tolerate an
  interrupted lock while another process keeps using the instance (e.g.
  re-acquire the named_mutex from its name after a removal, or retry the
  interrupted lock instead of treating it as a stale lock), without falling back
  to std::terminate.
- DI-46 [DEFECT] DI-45 is not resolved. The crash/terminate part of DI-42
  (segment or link vanishing while followed, std::terminate reachable from the
  manager destructor) remains fixed in
  backends/SharedDummy/src/SharedMemoryManager.cc (defensive chunk mapping in
  findOrConstructChunk, walkToTail and removeAllChunks end the walk on a
  vanishing segment, appendToChain writes the successor link through
  find_or_construct and rolls it back best effort), and the full ctest suite now
  passes apart from the environmental testUioBackendUnified (two back-to-back
  ctest -j8 runs: 75/76, only testUioBackendUnified failed). The robustness
  scenario, however, still fails intermittently exactly as DI-45 describes.
  Measured with the script run directly 15 times from a clean /dev/shm: runs 7,
  10 and 15 time out (rc=124, the test binary left in ~1000 'stale lock
  detected' iterations) and leave one or two segment files behind. The captured
  output (scripts/testSharedDummyBackendPidManagement.sh, 'Test removal of dead
  processes from the PID list on deconstruction') shows the chain of events
  claimed to be fixed: 'fatal error: ... testReadWrite:
  boost::interprocess::interprocess_exception: Interrupted system call' in the
  surviving KEEP_RUNNING process, followed by 'SharedDummyBackend: stale lock
  detected, removing mutex...' repeated and then a hang, with the home segment
  (and sometimes a chunk segment) left behind. Full ctest runs of
  testSharedDummyBackendPidManagement also time out in about 3 of 15
  repetitions. The retry and re-acquire fix DI-45 asks for is therefore still
  not working: the interrupted lock of the surviving process still lands in the
  stale-lock removal path of SharedMemoryManager::SharedMemoryManager in
  backends/SharedDummy/src/SharedMemoryManager.cc, which removes the mutex out
  from under the live process, and the process continues to leave its semaphore
  and its pid-set entry behind. I did not find a correct fix within this
  session: several attempts (re-binding the named_mutex by name, a signal-safe
  retry lock over every lock site, removing the mutex only when the wait was not
  interrupted, and a marker for a chain cleared by a concurrent process) either
  did not stop the intermittency or introduced hangs in the first open of a
  fresh instance, so I restored the tree to the minimal, spec-faithful state
  above. The remaining problem needs the recovery and cleanup paths to be made
  robust against an interrupted lock without falling back to std::terminate,
  e.g. by re-acquiring the named_mutex from its name and by keeping the mutex
  locked for the whole cleanup in
  SharedDummyBackend::Shutdown/InterruptDispatcherInterface::~InterruptDispatcherInterface,
  and it needs an interactive design decision rather than another blind round.
- DI-47 [DEFECT] DI-46 is not resolved although the tree now largely changes the
  locking behaviour. The interrupted-lock path is actually addressed:
  SharedDummyBackend.h gains SignalTolerantNamedMutex, which retries a
  signal-interrupted wait instead of letting boost's interprocess_exception
  surface, IpcNamedMutex in backends/SharedDummy/src/SharedMemoryManager.cc
  derives from it so the constructor, the destructor and every lock site of
  SharedDummyBackend.cc (setupBarContents, read, write,
  ~InterruptDispatcherInterface, triggerInterrupt,
  InterruptDispatcherThread::run) tolerate an interrupted wait, the stale-lock
  path re-binds the mutex by name instead of named_mutex::remove plus goto, the
  manager destructor and ~InterruptDispatcherInterface no longer call
  std::terminate(), and the constructor recovery removes a mutex only when no
  process holds it. Verified 9 back-to-back ctest -j8 runs (only
  testSharedDummyBackendPidManagement and the environmental
  testUioBackendUnified fail), no abort and no terminate in any script run, and
  in a clean /dev/shm the script passes repeatedly as long as the shared memory
  is removed between runs. Not resolved: the scenario the item names still fails
  as soon as the surviving process leaves an instance behind (SIGINT arrives
  before its constructor reached pidSet->emplace_back, so it exits with pidSet
  size 1; InterruptDispatcherInterface::cleanupShm then drops that live pid's
  semaphore, and the home segment, mutex and semaphore are removed under the
  next process, which fails with an orphaned non-interrupted lock_exception or
  with its chunk segments left behind: testChunkSegmentsAppearAndVanish,
  testVerifyMemoryDeleted, testVerifyCleanup fail). The same key also changes
  size when a process opens the dmap with the DummyBackend entity, so two
  processes never join and whatever a surviving process holds is afterwards
  removed by a third one. This needs the design decision the item asks for
  (recovery must not drop live pids' semaphores; a process must not lose its
  instance untracked; the key must be stable) and not another implementation
  round.
- DI-48 [FATAL] The Specifications name no type through which the interprocess
  mutex is locked, so the bug that DI-42/DI-45/DI-46 describe cannot be stated
  or fixed: today every lock site names boost::interprocess::named_mutex and an
  interrupted wait throws, and the item's fix (retry, re-bind by name) requires
  a wrapper. The implementation now locks through one; add it to the
  SharedDummyBackend subsection. Replace `std::byte* getChunk(uint64_t bar,
  uint64_t chunkIndex)` (new, private) by `template<typename MutexType> class
  SignalTolerantNamedMutex` (new):
  - Function-level wrapper of the mutex type, used as the lock type of a
    `std::lock_guard`.
  - `lock()` retries a wait that a delivered signal interrupts, because boost
    raises `interprocess_exception` there although the mutex is still owned by
    whoever holds it. A failed `try_lock()` after such an interruption reports a
    mutex which is locked by nobody but cannot be acquired as its
    `lock_exception` instead of waiting forever.
  - `unlock()`, and the protected accessor `mutex()` through which a derived
    wrapper reaches the wrapped type.
  - Lives in the header, so the manager and the backend share it; every lock of
    the interprocess mutex uses it.
  - `std::byte* getChunk(uint64_t bar, uint64_t chunkIndex)` (new, private).
