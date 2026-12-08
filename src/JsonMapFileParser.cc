// SPDX-FileCopyrightText: Deutsches Elektronen-Synchrotron DESY, MSK, ChimeraTK Project <chimeratk-support@desy.de>
// SPDX-License-Identifier: LGPL-3.0-or-later

#include "JsonMapFileParser.h"

#include "async/MuxedInterruptDistributor.h"
#include "JsonExtensions.h" // IWYU pragma: keep - used indirectly by nlohmann json
#include "SupportedUserTypes.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cassert>
#include <charconv>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <string>
#include <variant>
#include <vector>

using json = nlohmann::json;

namespace ChimeraTK::detail {

  /********************************************************************************************************************/

  /**
   * Extract the controller type and its description (the dumped value) of an interrupt handler entry's controller
   * object. The entry reader (InterruptHandlerEntry::from_json) erases 'subhandler' and drops underscore-prefixed keys,
   * so exactly the one controller key remains; the check records that invariant rather than asserting it, so a
   * malformed descriptor throws instead of aborting an assertion-enabled build and silently picking the first key in a
   * release build. File-local: only the map file parser interprets the controller descriptors, so the json handling
   * stays out of JsonExtensions.h.
   */
  static std::pair<std::string, std::string> getInterruptControllerNameAndDescription(json const& descriptor) {
    if(!descriptor.is_object() || descriptor.size() != 1) {
      throw ChimeraTK::logic_error(
          "An interrupt controller descriptor must be an object with exactly one controller key.");
    }
    auto controllerType = descriptor.begin().key();
    auto controllerDescription = descriptor.front().dump();
    return {controllerType, controllerDescription};
  }

  struct JsonMapFileParser::Imp {
    std::pair<NumericAddressedRegisterCatalogue, MetadataCatalogue> parse(std::ifstream& stream);

    std::string fileName;
    NumericAddressedRegisterCatalogue catalogue;
    MetadataCatalogue metadata;
  };

  /********************************************************************************************************************/

  JsonMapFileParser::JsonMapFileParser(std::string fileName) : _theImp(std::make_unique<Imp>(std::move(fileName))) {}

  /********************************************************************************************************************/

  JsonMapFileParser::~JsonMapFileParser() = default;

  /********************************************************************************************************************/

  std::pair<NumericAddressedRegisterCatalogue, MetadataCatalogue> JsonMapFileParser::parse(std::ifstream& stream) {
    return _theImp->parse(stream);
  }

  /********************************************************************************************************************/
  /********************************************************************************************************************/

  // map AddressType enum to JSON as strings
  enum AddressType { IO, DMA };
  NLOHMANN_JSON_SERIALIZE_ENUM(AddressType, {{AddressType::IO, "IO"}, {AddressType::DMA, "DMA"}})

  /********************************************************************************************************************/

} // namespace ChimeraTK::detail

// The catalogue enums are serialised from the strings of the map file. The serialisers are declared in namespace
// ChimeraTK, next to the enums, so that NLOHMANN_JSON_SERIALIZE_ENUM finds them by argument-dependent lookup; they live
// in this translation unit, which is the only place the map file parser interprets the strings.
namespace ChimeraTK {

  NLOHMANN_JSON_SERIALIZE_ENUM(NumericAddressedRegisterInfo::Access,
      {{NumericAddressedRegisterInfo::Access::READ_ONLY, "RO"},
          {NumericAddressedRegisterInfo::Access::READ_WRITE, "RW"},
          {NumericAddressedRegisterInfo::Access::WRITE_ONLY, "WO"}})

  /********************************************************************************************************************/

  NLOHMANN_JSON_SERIALIZE_ENUM(NumericAddressedRegisterInfo::Type,
      {{NumericAddressedRegisterInfo::Type::FIXED_POINT, "fixedPoint"},
          {NumericAddressedRegisterInfo::Type::IEEE754, "IEEE754"}, {NumericAddressedRegisterInfo::Type::VOID, "void"},
          {NumericAddressedRegisterInfo::Type::ASCII, "string"}})

  /********************************************************************************************************************/

} // namespace ChimeraTK

namespace ChimeraTK::detail {

  /********************************************************************************************************************/

  using CatalogueAccess = NumericAddressedRegisterInfo::Access;
  using CatalogueType = NumericAddressedRegisterInfo::Type;

  /********************************************************************************************************************/

  // Allow hex string representation of values (but still accept plain int as well)
  struct HexValue {
    size_t v;

    // NOLINTNEXTLINE(readability-identifier-naming)
    friend void from_json(const json& j, HexValue& hv) {
      if(j.is_string()) {
        auto sdata = std::string(j);
        try {
          hv.v = std::stoll(sdata, nullptr, 0);
        }
        catch(std::invalid_argument& e) {
          throw json::type_error::create(0, "Cannot parse string '" + sdata + "' as number.", &j);
        }
        catch(std::out_of_range& e) {
          throw json::type_error::create(0, "Number '" + sdata + "' out of range.", &j);
        }
      }
      else {
        hv.v = j;
      }
    }

    // NOLINTNEXTLINE(readability-identifier-naming)
    friend void to_json(json& j, const HexValue& hv) { j = hv.v; }
  };

  /********************************************************************************************************************/

  /// The storage bar of an address: its channel, plus 13 for a DMA address.
  static size_t barFor(AddressType type, size_t channel) {
    return channel + (type == AddressType::DMA ? 13 : 0);
  }

  /********************************************************************************************************************/

  /// The catalogue form of a JSON selector, with the dotted alternative separator its register path uses.
  static NumericAddressedRegisterInfo::SelectedBy convertSelectedBy(const auto& selectedBy) {
    RegisterPath selectorPath(selectedBy.regPath);
    selectorPath.setAltSeparator(".");
    return {selectorPath, selectedBy.value};
  }

  /********************************************************************************************************************/
  /********************************************************************************************************************/

  /** Representation of an entry in the "addressSpace" section, can be either a register or a module (or both) */

  class JsonAddressSpaceEntry {
   public:
    /**
     * The address of an entry, and the resolved address getAddress() returns. The same type serves both, so a resolved
     * one is only as complete as getAddress() forms it: it carries all three fields, while parsing rejects an own
     * address without an offset.
     *
     * It has three uses. An entry's own \c address gives an offset and optionally the type and channel it does not
     * inherit from the entry above. The resolved address getAddress() returns always carries all three fields. A
     * register's \c secondaryBufferAddress carries the offset only: a type or channel on it is rejected, since the
     * second buffer always lies on the register's own BAR.
     */
    struct Address {
      std::optional<AddressType> type;
      std::optional<size_t> channel;
      std::optional<HexValue> offset;

      NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Address, type, channel, offset)
    };

    // The entry as the map file gives it, the values it inherits from its parent, which are resolved by the getters,
    // and the fill and validate steps. The data members keep the JSON key names, so the macro below derives the keys
    // from the member names.
    struct DoubleBufferingInfo {
      // The optional tells an omitted block from a present one, whose Address then shows whether it gives the offset.
      std::optional<Address> secondaryBufferAddress;
      std::string enableRegister;
      std::string readBufferRegister;
      size_t index{0};

      void fill(NumericAddressedRegisterInfo& info) const {
        // validate() guarantees that the block is present and gives its offset.
        info.doubleBuffer->address = secondaryBufferAddress.value().offset.value().v;
        info.doubleBuffer->enableRegisterPath = enableRegister;
        info.doubleBuffer->inactiveBufferRegisterPath = readBufferRegister;
        info.doubleBuffer->index = index;
      }

      NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(
          DoubleBufferingInfo, secondaryBufferAddress, enableRegister, readBufferRegister, index)
    };

    /// The bar of an entry's address, with the base's IO and channel 0 defaults applied to the omitted fields.
    static size_t barFor(const Address& address);

    // Basic representation without sub elements
    struct Representation {
      CatalogueType type{CatalogueType::FIXED_POINT};
      // An omitted width is told from an own one by the optional; effectiveWidth() resolves it.
      std::optional<uint32_t> width;
      int32_t fractionalBits{0};
      bool isSigned{false};
      uint32_t bitShift{0};

      /// The word of the value in bits: the element width where no own width is given, an own width as given, and
      /// 8 for a string, since a character is one byte whatever the element width.
      [[nodiscard]] uint32_t effectiveWidth(size_t elementWidth) const {
        if(type == CatalogueType::ASCII) {
          return 8;
        }
        return width.value_or(elementWidth);
      }

      void fill(NumericAddressedRegisterInfo& info, size_t offset, size_t bytesPerElem) const {
        info.channels.emplace_back(8 * offset, type, effectiveWidth(bytesPerElem * 8), fractionalBits,
            type != CatalogueType::IEEE754 ? isSigned : true, DataType("int" + std::to_string(bytesPerElem * 8)));
        info.channels.back().bitOffset += bitShift;
        if(bitShift != 0) {
          info.isBitRange = true;
        }
      }

      NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Representation, type, width, fractionalBits, isSigned, bitShift)
    };

    // 'register' is a C++ keyword, so the JSON member is deserialized manually into 'regPath'.
    struct SelectedBy {
      std::string regPath; ///< path of the register selecting this channel
      int64_t value{0};    ///< active when the 'register' equals this value

      // NOLINTNEXTLINE(readability-identifier-naming)
      friend void from_json(const nlohmann::json& j, SelectedBy& s) {
        if(!j.contains("register")) {
          throw ChimeraTK::logic_error("'selectedBy' requires a 'register' member.");
        }
        if(!j.contains("value")) {
          throw ChimeraTK::logic_error("'selectedBy' requires a 'value' member.");
        }
        j.at("register").get_to(s.regPath);
        j.at("value").get_to(s.value);
      }

      // NOLINTNEXTLINE(readability-identifier-naming)
      friend void to_json(nlohmann::json& j, const SelectedBy& s) {
        j = nlohmann::json{{"register", s.regPath}, {"value", s.value}};
      }
    };

    struct ChannelChild;

    struct Channel {
      std::string engineeringUnit;
      std::string description;
      size_t offset;
      size_t bytesPerElement{4};
      Representation representation;
      std::optional<SelectedBy> selectedBy;
      std::map<std::string, ChannelChild> children;

      /// The selector of this channel: its own where it gives one, the inherited one otherwise.
      [[nodiscard]] std::optional<NumericAddressedRegisterInfo::SelectedBy> resolvedSelectedBy(
          const std::optional<SelectedBy>& inherited) const {
        if(selectedBy) {
          return convertSelectedBy(*selectedBy);
        }
        if(inherited) {
          return convertSelectedBy(*inherited);
        }
        return std::nullopt;
      }

      void fill(NumericAddressedRegisterInfo& info, const std::optional<SelectedBy>& inheritedSelectedBy) const {
        representation.fill(info, offset, bytesPerElement);
        info.channels.back().selectedBy = resolvedSelectedBy(inheritedSelectedBy);
      }

      NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(
          Channel, engineeringUnit, description, offset, bytesPerElement, representation, selectedBy, children)
    };

    // A bit-field child of a named channel of a 2D register. Works like the top-level bit-field mechanism of a 1D
    // register, but is interpreted relative to the channel's sample word (the member byte offset/bytesPerElement).
    struct ChannelChild {
      std::string engineeringUnit;
      std::string description;
      Representation representation;

      NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(ChannelChild, engineeringUnit, description, representation)
    };

    /// The fully qualified path of the entry, recorded by addInfos() before it validates the entry.
    [[nodiscard]] const RegisterPath& getPath() const { return _fullPath; }

    /**
     * The address the entry resolves, or std::nullopt where no address applies. An own address keeps its offset and
     * takes type and channel from the parent, or the IO/0 default where no entry above gives one. A void-typed entry
     * has no address, which stops the inheritance for its children.
     */
    [[nodiscard]] std::optional<Address> getAddress() const;

    /// Whether the entry gives a representation of any kind, or an own address.
    [[nodiscard]] bool isRegister() const { return representation.has_value() || address.has_value(); }

    /// Whether a present representation has the type 'void'.
    [[nodiscard]] bool isVoid() const { return representation && representation->type == CatalogueType::VOID; }

    /**
     * The interrupt id the entry resolves, or std::nullopt where it takes none. An own id wins, otherwise the parent's
     * id is taken; an own access suppresses the inheritance, since the pair is inherited together.
     */
    [[nodiscard]] std::optional<NumericAddressedRegisterInfo::InterruptId> getTriggeredByInterrupt() const;

    /// The access the entry resolves: its own, INTERRUPT where it takes an interrupt id, else the parent's, else RW.
    [[nodiscard]] CatalogueAccess getAccess() const;

    /**
     * Whether the entry takes the geometry from its parent: it omits its whole address, gives no channels and has a
     * parent.
     */
    [[nodiscard]] bool inheritsGeometry() const { return !address && channels.empty() && (_parent != nullptr); }

    /// The number of elements the entry resolves, 0 for a void-typed one.
    [[nodiscard]] size_t getNumberOfElements() const;

    /// The size of an element in bytes the entry resolves, 0 for a void-typed one.
    [[nodiscard]] size_t getElementBytes() const;

    /// The element pitch in bits the entry resolves: its own pitch where it gives channels, else its own element size.
    [[nodiscard]] size_t getElementPitchBits() const;

    /// The selector the entry resolves: its own, else the parent's, which reaches every register and channel below the
    /// entry that declares it.
    [[nodiscard]] std::optional<SelectedBy> getSelectedBy() const;

    void validate() const;

    /// Reject an own interrupt that is an empty id array or an empty register name, so no id-less interrupt register
    /// is created. The schema forbids both, but the parser does not validate against it.
    void rejectEmptyTriggeredByInterrupt(const std::string& path) const;

    /// Reject an own width other than 8 on a string representation. A character is one byte, so the map cannot state
    /// any other width for it. 'context' names the entry or channel that carries the representation.
    static void rejectStringWidth(const Representation& rep, const std::string& context);

    void fill(NumericAddressedRegisterInfo& info) const;

    // The channels, sorted by byte offset so that per-channel information (and thus the channel index of a
    // 2D accessor) follows the natural memory order, independent of the lexically sorted map key. Returns the
    // channel names together with the pointers so both the plain fill and the slice creation can use it.
    [[nodiscard]] std::vector<std::pair<std::string, const Channel*>> channelsInOffsetOrder() const {
      std::vector<std::pair<std::string, const Channel*>> result;
      result.reserve(channels.size());
      for(const auto& [channelName, channel] : channels) {
        result.emplace_back(channelName, &channel);
      }
      std::ranges::stable_sort(
          result, [](const auto& a, const auto& b) { return a.second->offset < b.second->offset; });
      return result;
    }

    // Build the ChannelInfo of a channel or bit-field child slice from its 'representation'. The raw type always
    // spans the whole sample word (wordBits), so the slice reads the element with its full word width in the
    // underlying transport and extracts the range via the bit offset/width. Shared by the parent channel slice and
    // the bit-field child slice creation.
    static NumericAddressedRegisterInfo::ChannelInfo makeChannelInfo(const Representation& rep, size_t wordBits,
        const std::optional<NumericAddressedRegisterInfo::SelectedBy>& selectedBy) {
      return {rep.bitShift, rep.type, rep.effectiveWidth(wordBits), rep.fractionalBits,
          rep.type != CatalogueType::IEEE754 ? rep.isSigned : true, DataType("int" + std::to_string(wordBits)),
          selectedBy};
    }

    // Add a slice register to the catalogue and, for a double-buffered register, its two buffer-view registers
    // BUF0/BUF1, exactly as the parent 2D register's BUF0/BUF1 block but folded to the slice. The slice's own
    // (already channel-shifted) secondary buffer address is reused for the BUF1 view, which is why both the parent
    // channel slice and the inherited child slice can share this helper.
    static void addSliceWithBufferViews(NumericAddressedRegisterCatalogue& catalogue,
        NumericAddressedRegisterInfo& slice, const RegisterPath& slicePath) {
      catalogue.addRegister(slice);
      if(!slice.doubleBuffer.has_value()) {
        return;
      }
      NumericAddressedRegisterInfo sliceBuf0 = slice;
      sliceBuf0.pathName = slicePath + "/BUF0";
      sliceBuf0.doubleBuffer.reset();
      sliceBuf0.registerAccess = CatalogueAccess::READ_ONLY;
      sliceBuf0.computeDataDescriptor();
      catalogue.addRegister(sliceBuf0);
      NumericAddressedRegisterInfo sliceBuf1 = slice;
      sliceBuf1.pathName = slicePath + "/BUF1";
      sliceBuf1.doubleBuffer.reset();
      sliceBuf1.address = slice.doubleBuffer->address;
      sliceBuf1.registerAccess = CatalogueAccess::READ_ONLY;
      sliceBuf1.computeDataDescriptor();
      catalogue.addRegister(sliceBuf1);
    }

    void addInfos(
        NumericAddressedRegisterCatalogue& catalogue, const std::string& name, const RegisterPath& parentName);

    void createChannelSlices(
        NumericAddressedRegisterCatalogue& catalogue, const NumericAddressedRegisterInfo& parentInfo) const;

   private:
    NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(JsonAddressSpaceEntry, engineeringUnit, description, access,
        triggeredByInterrupt, numberOfElements, bytesPerElement, pitch, address, representation, children, channels,
        doubleBuffering, selectedBy);

    // The macro above derives each JSON key from the member name, so these members keep the lowercase names of the
    // map format and carry a NOLINT(readability-identifier-naming) comment.
    std::string engineeringUnit;           // NOLINT(readability-identifier-naming)
    std::string description;               // NOLINT(readability-identifier-naming)
    std::optional<CatalogueAccess> access; // NOLINT(readability-identifier-naming)
    // Whether the entry declares an interrupt: a numeric id array or a register name. A present field holds one of
    // the two non-empty forms, which validate() enforces.
    std::optional<NumericAddressedRegisterInfo::InterruptId>
        triggeredByInterrupt;                              // NOLINT(readability-identifier-naming)
    std::optional<size_t> numberOfElements;                // NOLINT(readability-identifier-naming)
    std::optional<size_t> bytesPerElement;                 // NOLINT(readability-identifier-naming)
    size_t pitch{0};                                       // NOLINT(readability-identifier-naming)
    std::optional<Address> address;                        // NOLINT(readability-identifier-naming)
    std::optional<Representation> representation;          // NOLINT(readability-identifier-naming)
    std::map<std::string, JsonAddressSpaceEntry> children; // NOLINT(readability-identifier-naming)
    std::map<std::string, Channel> channels;               // NOLINT(readability-identifier-naming)
    std::optional<DoubleBufferingInfo> doubleBuffering;    // NOLINT(readability-identifier-naming)

    // Register-level selectedBy for scalar/1D (non-2D, non-channels) registers: makes the whole register conditional
    // on a selector. For 2D registers the per-channel `Channel::selectedBy` is used instead; having both set is a map
    // authoring error.
    std::optional<SelectedBy> selectedBy; // NOLINT(readability-identifier-naming)

    /// The direct parent entry, nullptr at the top level. The descent in addInfos() links every child, so a getter
    /// always finds a complete chain up to the top level.
    const JsonAddressSpaceEntry* _parent{nullptr};
    /// The fully qualified path of the entry.
    RegisterPath _fullPath;
  };

  size_t JsonAddressSpaceEntry::barFor(const Address& address) {
    return ChimeraTK::detail::barFor(address.type.value_or(AddressType::IO), address.channel.value_or(0));
  }

  std::optional<JsonAddressSpaceEntry::Address> JsonAddressSpaceEntry::getAddress() const {
    if(isVoid()) {
      return std::nullopt;
    }
    if(!address) {
      return _parent == nullptr ? std::nullopt : _parent->getAddress();
    }
    Address resolved{};
    resolved.offset = address->offset;
    if(address->type) {
      // A channel means something different per type, so an own type drops an inherited channel.
      resolved.type = address->type;
      resolved.channel = address->channel.value_or(0);
      return resolved;
    }
    const auto inherited = _parent == nullptr ? std::nullopt : _parent->getAddress();
    resolved.type = inherited ? inherited->type.value_or(AddressType::IO) : AddressType::IO;
    resolved.channel = inherited ? inherited->channel.value_or(0) : 0;
    if(address->channel) {
      resolved.channel = address->channel;
    }
    return resolved;
  }

  std::optional<NumericAddressedRegisterInfo::InterruptId> JsonAddressSpaceEntry::getTriggeredByInterrupt() const {
    if(access) {
      return std::nullopt;
    }
    if(triggeredByInterrupt) {
      return triggeredByInterrupt;
    }
    return _parent == nullptr ? std::nullopt : _parent->getTriggeredByInterrupt();
  }

  CatalogueAccess JsonAddressSpaceEntry::getAccess() const {
    if(access) {
      return *access;
    }
    if(triggeredByInterrupt) {
      return CatalogueAccess::INTERRUPT;
    }
    return _parent == nullptr ? CatalogueAccess::READ_WRITE : _parent->getAccess();
  }

  size_t JsonAddressSpaceEntry::getNumberOfElements() const {
    if(isVoid()) {
      return 0;
    }
    if(numberOfElements) {
      return *numberOfElements;
    }
    return inheritsGeometry() ? _parent->getNumberOfElements() : 1;
  }

  size_t JsonAddressSpaceEntry::getElementBytes() const {
    if(isVoid()) {
      return 0;
    }
    if(bytesPerElement && *bytesPerElement != 0) {
      return *bytesPerElement;
    }
    return inheritsGeometry() ? _parent->getElementBytes() : 4;
  }

  size_t JsonAddressSpaceEntry::getElementPitchBits() const {
    if(!channels.empty()) {
      return pitch * 8;
    }
    return getElementBytes() * 8;
  }

  std::optional<JsonAddressSpaceEntry::SelectedBy> JsonAddressSpaceEntry::getSelectedBy() const {
    if(selectedBy) {
      return selectedBy;
    }
    return _parent == nullptr ? std::nullopt : _parent->getSelectedBy();
  }

  void JsonAddressSpaceEntry::rejectEmptyTriggeredByInterrupt(const std::string& path) const {
    if(const auto* numericId = std::get_if<std::vector<size_t>>(&*triggeredByInterrupt); numericId != nullptr) {
      if(numericId->empty()) {
        throw ChimeraTK::logic_error("Register " + path + ": 'triggeredByInterrupt' must not be an empty array.");
      }
    }
    if(const auto* target = std::get_if<std::string>(&*triggeredByInterrupt); target != nullptr) {
      if(target->empty()) {
        throw ChimeraTK::logic_error(
            "Register " + path + ": 'triggeredByInterrupt' must not be an empty register name.");
      }
    }
  }

  /**
   * Reject every invalid per-entry case in one place. addInfos() calls it after recording the links and the path and
   * before it fills the entry, so no getter and no fill guards an invalid value.
   */
  void JsonAddressSpaceEntry::validate() const {
    const std::string path = getPath();
    if(isVoid() && address) {
      throw ChimeraTK::logic_error("Address is set for void-typed register " + path);
    }
    // An own address must give its offset, otherwise the resolved address has none and fill() would read an empty
    // optional. A present address with all fields omitted is rejected as well, before the other checks.
    if(address && !address->offset) {
      throw ChimeraTK::logic_error("Address without offset: " + path);
    }
    if(doubleBuffering) {
      // The second buffer lies on the register's own BAR, so the block may only name a register: fill() never
      // consumes it on a module, and a void-typed register has no address it could follow.
      if(!isRegister() || isVoid() || !getAddress()) {
        throw ChimeraTK::logic_error(
            "doubleBuffering may only be given on a register with a resolved address: " + path);
      }
      if(!doubleBuffering->secondaryBufferAddress) {
        throw ChimeraTK::logic_error("secondaryBufferAddress is missing: " + path);
      }
      const Address& secondary = *doubleBuffering->secondaryBufferAddress;
      if(!secondary.offset) {
        throw ChimeraTK::logic_error("secondaryBufferAddress without offset: " + path);
      }
      if(secondary.type || secondary.channel) {
        throw ChimeraTK::logic_error("secondaryBufferAddress takes only an offset, not 'type' or 'channel': " + path);
      }
    }
    if(triggeredByInterrupt) {
      rejectEmptyTriggeredByInterrupt(path);
    }
    if(access && triggeredByInterrupt) {
      throw ChimeraTK::logic_error(
          "Register " + path + ": 'access' and 'triggeredByInterrupt' are mutually exclusive.");
    }
    if(representation) {
      rejectStringWidth(*representation, path);
    }
    for(const auto& [channelName, channel] : channels) {
      rejectStringWidth(channel.representation, path + "/" + channelName);
      for(const auto& [childName, child] : channel.children) {
        rejectStringWidth(child.representation, path + "/" + channelName + "/" + childName);
      }
    }
    if(isRegister() && !isVoid() && !getAddress()) {
      throw ChimeraTK::logic_error("Address not set but representation given in register " + path);
    }
    if(!channels.empty() && !address) {
      throw ChimeraTK::logic_error("Address must be set for entries with channels: register " + path);
    }
    // A selector describes when data is valid to read, so it may only gate a read-only register. A module is not
    // checked, so a selector it declares is not rejected on it.
    const CatalogueAccess resolvedAccess = getAccess();
    if(isRegister() && resolvedAccess != CatalogueAccess::READ_ONLY && resolvedAccess != CatalogueAccess::INTERRUPT) {
      const bool gated = Channel{}.resolvedSelectedBy(getSelectedBy()).has_value();
      const bool gatedChannel = std::ranges::any_of(channels, [this](const auto& namedChannel) {
        return namedChannel.second.resolvedSelectedBy(getSelectedBy()).has_value();
      });
      if(gated || gatedChannel) {
        throw ChimeraTK::logic_error("Register " + path +
            ": 'selectedBy' may only be used on read-only registers (Access::READ_ONLY or Access::INTERRUPT).");
      }
    }
  }

  void JsonAddressSpaceEntry::rejectStringWidth(const Representation& rep, const std::string& context) {
    if(rep.type == CatalogueType::ASCII && rep.width && *rep.width != 8) {
      throw ChimeraTK::logic_error("Register " + context + ": a string representation must have width 8.");
    }
  }

  /**
   * Write the entry into the register info, taking every inherited value from its getters. validate() has run
   * first, so the values are complete.
   */
  void JsonAddressSpaceEntry::fill(NumericAddressedRegisterInfo& info) const {
    info.pathName = getPath();

    info.registerAccess = getAccess();
    if(const auto interruptId = getTriggeredByInterrupt()) {
      info.interruptId = interruptId;
    }

    info.channels.clear(); // the default constructor already creates a channel with default settings...
    if(!isVoid()) {
      // validate() rejected a register without a resolved address, so the optional holds a value here.
      const Address resolvedAddress = getAddress().value();
      info.address = resolvedAddress.offset->v;
      info.bar = barFor(resolvedAddress);
      info.elementPitchBits = getElementPitchBits();
      info.nElements = getNumberOfElements();
      if(channels.empty()) {
        const Representation ownRepresentation = representation.value_or(Representation{});
        ownRepresentation.fill(info, 0, getElementBytes());
        info.channels.back().selectedBy = Channel{}.resolvedSelectedBy(getSelectedBy());
      }
      else {
        // Iterate the channels sorted by byte offset (see channelsInOffsetOrder) so the per-channel information
        // (and hence the channel index of the 2D accessor) stays in the natural memory order.
        for(const auto& [channelName, channel] : channelsInOffsetOrder()) {
          (void)channelName; // the channel name is the map key; the channel data carries its own offset
          channel->fill(info, getSelectedBy());
        }
      }
    }
    else {
      info.channels.emplace_back(0, CatalogueType::VOID, 0, 0, false);
      info.elementPitchBits = 0;
      info.nElements = 0;
      info.dataDescriptor = DataDescriptor{DataDescriptor::FundamentalType::nodata};
    }

    if(doubleBuffering) {
      info.doubleBuffer.emplace();
      doubleBuffering->fill(info);
    }
    else {
      info.doubleBuffer.reset();
    }

    info.description = description;
    info.engineeringUnit = engineeringUnit;
  }

  /**
   * Record the entry's path and the link to its parent, validate it, create its register and recurse into its
   * children. It is non-const only for the two recordings; the getters consult the links afterwards.
   */
  void JsonAddressSpaceEntry::addInfos(
      NumericAddressedRegisterCatalogue& catalogue, const std::string& name, const RegisterPath& parentName) {
    if(name.empty()) {
      throw ChimeraTK::logic_error("Entry in module " + parentName + " has no name.");
    }
    _fullPath = parentName / name;
    _fullPath.setAltSeparator(".");

    validate();

    if(isRegister()) {
      NumericAddressedRegisterInfo my;
      fill(my);
      my.computeDataDescriptor();
      addSliceWithBufferViews(catalogue, my, my.pathName);
      if(!channels.empty()) {
        createChannelSlices(catalogue, my);
      }
    }

    for(auto& [childName, child] : children) {
      assert((child._parent == nullptr) && "an entry linked twice");
      child._parent = this;
      child.addInfos(catalogue, childName, _fullPath);
    }
  }

  /// Create one slice per channel of a 2D register, and one per bit field of a channel.
  void JsonAddressSpaceEntry::createChannelSlices(
      NumericAddressedRegisterCatalogue& catalogue, const NumericAddressedRegisterInfo& parentInfo) const {
    // create one register entry per named channel of the 2D register: a read-only 1D slice of the
    // 2D register. The channel's byte offset is folded into the address (so bitOffset == 0), and the full
    // element pitch is kept as the stride between samples. Iterate sorted by byte offset (see
    // channelsInOffsetOrder) so the created slice registers follow the natural memory order.
    for(const auto& [channelName, channel] : channelsInOffsetOrder()) {
      RegisterPath slicePath = parentInfo.pathName / channelName;
      slicePath.setAltSeparator(".");
      // A channel slice whose path collides with an already existing register is a map authoring error.
      if(catalogue.hasRegister(slicePath)) {
        throw ChimeraTK::logic_error("Channel slice '" + slicePath + "' collides with an already existing register.");
      }
      const auto& rep = channel->representation;
      auto channelSelectedBy = channel->resolvedSelectedBy(getSelectedBy());

      auto wordBits = channel->bytesPerElement * 8;
      // A channel slice of a non-interrupt 2D register is read-only: writing to a single channel of a 2D
      // register would require a read-modify-write cycle across the channels, which is deliberately not
      // supported. A slice of an interrupt-driven 2D register additionally advertises wait_for_new_data,
      // since the whole 2D register (including all its channel slices) updates with the same interrupt.
      auto sliceAccessType = (parentInfo.registerAccess == CatalogueAccess::INTERRUPT) ? CatalogueAccess::INTERRUPT :
                                                                                         CatalogueAccess::READ_ONLY;
      NumericAddressedRegisterInfo slice(slicePath, parentInfo.bar, parentInfo.address + channel->offset,
          parentInfo.nElements, parentInfo.elementPitchBits, {makeChannelInfo(rep, wordBits, channelSelectedBy)},
          sliceAccessType, parentInfo.interruptId, parentInfo.doubleBuffer);
      // The slice's double-buffer configuration inherits the parent's, but its secondary buffer address
      // is the parent's shifted by the channel byte offset, matching the slice's own data address and the
      // slice's BUF1 buffer-view register created below.
      if(slice.doubleBuffer.has_value()) {
        slice.doubleBuffer->address += channel->offset;
      }
      slice.isBitRange = (rep.bitShift != 0);
      slice.computeDataDescriptor();
      slice.engineeringUnit = channel->engineeringUnit;
      slice.description = channel->description;
      addSliceWithBufferViews(catalogue, slice, slicePath);
      // Create one read-only bit-range slice per bit-field child of the channel, at <channel>/<child>.
      // The child slice behaves exactly like the parent channel slice (same address, stride, interrupt and
      // double-buffer inheritance, including the BUF0/BUF1 buffer views), but extracts the child's bit range
      // from every sample word. The word context is the channel's byte offset and bytesPerElement.
      for(const auto& [childName, child] : channel->children) {
        const auto& crep = child.representation;
        // A child that is not a proper bit range of the channel word is unsupported and is ignored, so newer
        // map files that use a not yet supported child feature still parse for the supported parts.
        if((crep.bitShift == 0 && crep.effectiveWidth(wordBits) == wordBits) ||
            (crep.bitShift + crep.effectiveWidth(wordBits) > wordBits)) {
          continue;
        }
        RegisterPath childPath = slicePath / childName;
        childPath.setAltSeparator(".");
        // A child slice whose path collides with an already existing register is a map authoring error.
        if(catalogue.hasRegister(childPath)) {
          throw ChimeraTK::logic_error("Child slice '" + childPath + "' collides with an already existing register.");
        }
        NumericAddressedRegisterInfo childSlice = slice;
        childSlice.pathName = childPath;
        childSlice.channels = {makeChannelInfo(crep, wordBits, channelSelectedBy)};
        childSlice.isBitRange = true;
        childSlice.engineeringUnit = child.engineeringUnit;
        childSlice.description = child.description;
        childSlice.computeDataDescriptor();
        addSliceWithBufferViews(catalogue, childSlice, childPath);
      }
    }
  }

  struct InterruptHandlerEntry {
    // The whole interrupt handler entry except its 'subhandler' member, kept verbatim as backend-specific metadata.
    json raw;

    std::map<std::string, InterruptHandlerEntry> subhandler;

    /**
     * The single traversal of the entry tree: when intId is non-empty it visits the entry with its qualified id and
     * its raw object, then recurses into subhandler, appending std::stoll(subIntId) to the id. Holds the subhandler
     * layout and the qualified-id construction in one place, shared by fill and augmentCatalogue.
     */
    void forEachEntry(std::vector<size_t> const& intId,
        std::function<void(std::vector<size_t> const&, nlohmann::json const&)> const& visitor) const;

    void fill(const std::vector<size_t>& intId, MetadataCatalogue& metadata) const;

    /**
     * Dispatch every entry that carries a controller object to the catalogue augmenter of its controller type. The
     * traversal runs the visitor and the recursion independently, so a nesting-only entry without a controller object
     * still reaches its subhandlers.
     */
    void augmentCatalogue(NumericAddressedRegisterCatalogue& catalogue) const;

    // NOLINTNEXTLINE(readability-identifier-naming)
    friend void from_json(const json& j, InterruptHandlerEntry& e) {
      // An entry must be a JSON object. Its top level carries at most one controller key: the entry reader drops
      // 'subhandler' and the underscore-prefixed keys, so an entry that is not an object, or one whose top level
      // carries several keys, is a map authoring error. A nesting-only entry keeps an empty object and stays valid.
      if(!j.is_object()) {
        throw ChimeraTK::logic_error("An interrupt handler entry must be a JSON object.");
      }
      e.raw = j;
      e.raw.erase("subhandler");
      // Apply the common normalisation to the entry and to each controller data object it carries: drop keys starting
      // with an underscore and default a missing 'version' to 1. The rest of the backend-specific data structure is
      // preserved verbatim and passed on as metadata.
      // First drop underscore-prefixed keys at the entry's top level (e.g. a "_comment" sibling of the controller key).
      for(auto it = e.raw.begin(); it != e.raw.end();) {
        if(!it.key().empty() && it.key().front() == '_') {
          it = e.raw.erase(it);
        }
        else {
          ++it;
        }
      }
      if(e.raw.size() > 1) {
        throw ChimeraTK::logic_error(
            "An interrupt handler entry must carry exactly one controller key at its top level.");
      }
      // Then normalise each controller data object carried by the entry.
      for(auto& value : e.raw) {
        if(!value.is_object()) {
          continue;
        }
        if(!value.contains("version")) {
          value["version"] = 1;
        }
        for(auto it = value.begin(); it != value.end();) {
          if(!it.key().empty() && it.key().front() == '_') {
            it = value.erase(it);
          }
          else {
            ++it;
          }
        }
      }
      if(j.contains("subhandler")) {
        e.subhandler = j.at("subhandler").get<std::map<std::string, InterruptHandlerEntry>>();
      }
    }
  };

  /********************************************************************************************************************/

  void InterruptHandlerEntry::forEachEntry(std::vector<size_t> const& intId,
      std::function<void(std::vector<size_t> const&, nlohmann::json const&)> const& visitor) const {
    if(!intId.empty()) {
      visitor(intId, raw);
    }
    for(const auto& [subIntId, handler] : subhandler) {
      // Copy the parent id and amend it with the sub id, then recurse into potential sub-handlers. Every subhandler
      // needs its own id, so the parent id stays unchanged for the next sibling.
      std::vector<size_t> qualifiedSubIntId = intId;
      qualifiedSubIntId.push_back(std::stoll(subIntId));
      handler.forEachEntry(qualifiedSubIntId, visitor);
    }
  }

  /********************************************************************************************************************/

  void InterruptHandlerEntry::fill(const std::vector<size_t>& intId, MetadataCatalogue& metadata) const {
    forEachEntry(intId, [&metadata](std::vector<size_t> const& id, nlohmann::json const& rawEntry) {
      json jsonIntId;
      jsonIntId = id;
      metadata.addMetadata("!" + jsonIntId.dump(), rawEntry.dump());
    });
  }

  /********************************************************************************************************************/

  void InterruptHandlerEntry::augmentCatalogue(NumericAddressedRegisterCatalogue& catalogue) const {
    forEachEntry({}, [&catalogue](std::vector<size_t> const& id, nlohmann::json const& rawEntry) {
      if(rawEntry.empty()) {
        return;
      }
      auto [controllerType, controllerDescription] = getInterruptControllerNameAndDescription(rawEntry);
      async::MuxedInterruptDistributorFactory::getInstance().augmentCatalogue(
          id, controllerType, controllerDescription, catalogue);
    });
  }

  /********************************************************************************************************************/
  /********************************************************************************************************************/

  std::pair<NumericAddressedRegisterCatalogue, MetadataCatalogue> JsonMapFileParser::Imp::parse(std::ifstream& stream) {
    // read and parse JSON data
    try {
      auto data = json::parse(stream);

      // Supported map format version (MAJOR.MINOR, no patch component).
      constexpr uint32_t supportedMapFormatMajor = 1;
      constexpr uint32_t supportedMapFormatMinor = 0;

      // Check the map format version: an exactly two-component MAJOR.MINOR string whose components are non-empty
      // sequences of decimal digits, compared numerically against the supported version. Each component is parsed with
      // std::from_chars into a uint32_t; a malformed or oversized component is reported through the returned error
      // code or a trailing character rather than by throwing, so no exception escapes the version check.
      std::string ver = data.at("mapFormatVersion").get<std::string>();
      uint32_t major = 0;
      uint32_t minor = 0;

      auto [p, e1] = std::from_chars(ver.data(), ver.data() + ver.size(), major);
      if(e1 != std::errc{} || p == ver.data() + ver.size() || *p++ != '.') {
        throw ChimeraTK::logic_error("Error parsing JMAP file, mapFormatVersion contains wrong version format");
      }

      auto [q, e2] = std::from_chars(p, ver.data() + ver.size(), minor);
      if(e2 != std::errc{} || q != ver.data() + ver.size()) {
        throw ChimeraTK::logic_error("Error parsing JMAP file, mapFormatVersion contains wrong version format");
      }

      if(major != supportedMapFormatMajor || minor != supportedMapFormatMinor) {
        throw ChimeraTK::logic_error("Unsupported map format version '" + ver + "'. Supported version: 1.0");
      }

      // Parse the "addressSpace" entries recursively
      std::map<std::string, JsonAddressSpaceEntry> addressSpace = data.at("addressSpace");
      for(auto& [addressSpaceName, entry] : addressSpace) {
        entry.addInfos(catalogue, addressSpaceName, "/");
      }

      // Scan the catalogue for bit ranges.
      // Afterwards, scan again for registers which have bit shift 0, a width smaller than their element size and that
      // share their starting address with a bit range. They have to become bit ranges as well.
      std::set<std::pair<uint64_t, uint64_t>> addressesWithBitRange;
      for(auto& reg : catalogue) {
        if(reg.isBitRange) {
          addressesWithBitRange.insert({reg.bar, reg.address});
        }
      }
      if(addressesWithBitRange.size()) {
        // Compute the element data width (bytes per element times 8) from the single channel's raw type. This equals
        // the element pitch only for non-strided registers; a strided channel slice has a larger element pitch than
        // its element data width, so such slices must not be reclassified as bit ranges even when their element data
        // width is smaller than the pitch or they share their address with a bit range.
        auto elementDataWidth = [](const NumericAddressedRegisterInfo::ChannelInfo& c) {
          // Obtain the element data width (bytes per element times 8) from the channel's raw type via
          // DataType::getNumberOfBytes(); no std::bad_cast can arise because the switch covers every DataType value.
          return c.getRawType().getNumberOfBytes() * 8;
        };
        for(auto& reg : catalogue) {
          if((reg.channels.size() == 1) && (reg.channels[0].bitOffset == 0) &&
              (reg.channels[0].width < elementDataWidth(reg.channels[0])) &&
              (reg.elementPitchBits == elementDataWidth(reg.channels[0]))) {
            if(addressesWithBitRange.find({reg.bar, reg.address}) != addressesWithBitRange.end()) {
              reg.isBitRange = true;
            }
          }
        }
      }

      // Augment the catalogue from the interrupt handler description: every 'INTC' entry, used or not, makes the
      // qualifying children of its <path>/ISR interrupt registers now, so the ids exist while the map file is parsed.
      // Otherwise the derived registers would be missing from getListOfInterrupts() and their canonical interrupt
      // paths would not resolve. It runs after the bit-range scan so isBitRange is final, and before the catalogue
      // and metadata are returned.
      InterruptHandlerEntry interruptHandlerForAugmentation;
      interruptHandlerForAugmentation.subhandler = data.at("interruptHandler");
      interruptHandlerForAugmentation.augmentCatalogue(catalogue);

      // Finalise the interrupt bookkeeping: this resolves every 'triggeredByInterrupt' register-name reference and
      // builds the interrupt indexes. It runs after the augmentation, so the implicit ISR ids exist and a derived
      // register can be a target. Every id and canonical path is final before the 'selectedBy' validation and the
      // metadata handling walk the catalogue.
      catalogue.finaliseInterruptBookkeeping();

      // Validate every 'selectedBy' selector register referenced by any channel: (a) the referenced selector
      // register must exist in the catalogue, and (b) it must not itself be conditionally enabled by a 'selectedBy'
      // (a selector must be unconditionally readable, otherwise gating would depend on another gate).
      for(const auto& reg : catalogue) {
        for(const auto& channel : reg.channels) {
          if(!channel.selectedBy) {
            continue;
          }
          std::string regPath = channel.selectedBy->regPath;
          std::string channelName = reg.getRegisterName();
          // (a) The selector register must exist in the catalogue.
          if(!catalogue.hasRegister(channel.selectedBy->regPath)) {
            throw ChimeraTK::logic_error("Error parsing JSON map file '" + fileName + "': channel '" + channelName +
                "' is gated by 'selectedBy' referencing undefined register '" + regPath + "'.");
          }
          // (b) The selector register must not itself be conditionally enabled by a 'selectedBy' of its own,
          // since the gate it drives must be readable unconditionally to evaluate the selection.
          auto selectorReg = catalogue.getBackendRegister(channel.selectedBy->regPath);
          for(const auto& selectorChannel : selectorReg.channels) {
            if(selectorChannel.selectedBy) {
              throw ChimeraTK::logic_error("Error parsing JSON map file '" + fileName + "': selector register '" +
                  regPath + "' of channel '" + channelName +
                  "' is itself conditionally enabled by 'selectedBy'; a selector register must not be gated.");
            }
          }
        }
      }

      for(const auto& entry : data.at("metadata").items()) {
        if(entry.key().empty()) {
          throw ChimeraTK::logic_error(
              "Error parsing JSON map file '" + fileName + "': Metadata key must not be empty.");
        }
        if(entry.key()[0] == '_') {
          continue;
        }
        metadata.addMetadata(entry.key(), entry.value());
      }

      // backwards compatibility: interrupt handler description is expected to be in metadata
      interruptHandlerForAugmentation.fill({}, metadata);

      return {std::move(catalogue), std::move(metadata)};
    }
    catch(const ChimeraTK::logic_error& e) {
      throw ChimeraTK::logic_error("Error parsing JSON map file '" + fileName + "': " + e.what());
    }
    catch(const json::exception& e) {
      throw ChimeraTK::logic_error("Error parsing JSON map file '" + fileName + "': " + e.what());
    }
  }

  /********************************************************************************************************************/

} // namespace ChimeraTK::detail
