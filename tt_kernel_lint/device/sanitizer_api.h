#pragma once

#include "sanitizer/operation.h"
#include "sanitizer/types.h"

/**
 * Replacement for TT-Metal's sanitizer/api.h while tt-contract-check parses a kernel.
 *
 * Every hook becomes a call to an undefined function whose name carries the statement. The analyzer reads the calls
 * from the generated IR. Nothing here runs on a device.
 */
namespace ttkl::marker {

struct Configure;
struct Reconfigure;
struct Init;
struct Execute;
struct Uninit;
struct Keep;
struct Unsupported;
struct ThreadInit;
struct SilentPush;
struct SilentPop;
struct WindowOpen;
struct WindowUse;
struct WindowClose;
struct WindowCover;
struct WindowSet;
struct WindowDrop;
struct WindowUnstated;
struct OperationEnter;
struct OperationLeave;

/** An argument without a field in the model. */
struct Discarded {
    using Type = int;
};

/** An argument that is a number instead of a field. */
struct Number {
    using Type = std::uint32_t;
};

template <class Op, llk::san::Exu E, bool NeedsTeardown, class Record, class Operands, bool MayStayOpen>
struct Operation;

template <class... Operands>
struct Units;

/** Identifies what loads shared registers: a number of the attachment and the template arguments of the function. */
template <std::uint32_t Id, std::uint32_t... Arguments>
struct Owner;

template <class Kind, class Subject, class... Fields>
void Event(typename Fields::Type...) noexcept;

/** Marks a condition that the library asserts. */
void Assertion(bool condition) noexcept;

template <class V>
struct Argument {
    using Field = Discarded;
    static constexpr int Get(const V&) { return 0; }
};

template <class F>
struct Argument<llk::san::StateVal<F>> {
    using Field = F;
    static constexpr typename F::Type Get(const llk::san::StateVal<F>& value) { return value.value; }
};

/** Whether a kernel may end before `Op` is uninitialized. The contracts specialize it. */
template <class Op>
inline constexpr bool kMayStayOpen{false};

template <class Op>
using Describe = Operation<
    Op,
    Op::exu(),
    Op::hoistable() == llk::san::Hoistable::No,
    typename Op::Struct,
    typename llk::san::Operand<Op::exu()>::Struct,
    kMayStayOpen<Op>>;

#if COMPILE_FOR_TRISC == 0
using NativeUnits = Units<llk::san::Operand<llk::san::Exu::Unpack>::Struct>;
#elif COMPILE_FOR_TRISC == 1
using NativeUnits =
    Units<llk::san::Operand<llk::san::Exu::Fpu>::Struct, llk::san::Operand<llk::san::Exu::Sfpu>::Struct>;
#else
using NativeUnits = Units<llk::san::Operand<llk::san::Exu::Pack>::Struct>;
#endif

}  // namespace ttkl::marker

namespace llk::san {

/** Tiles of the destination register section that the thread acquired. Must be given back before the kernel ends. */
struct DestSection;
/** Tiles that the consumer of a circular buffer waited for. */
struct ReadableTiles;
/** Tiles that the producer of a circular buffer reserved. */
struct WritableTiles;
/** Sections that the other thread of the destination register ended and this one did not. */
struct UnmatchedSection;

inline void thread_init() { ttkl::marker::Event<ttkl::marker::ThreadInit, ttkl::marker::NativeUnits>(); }

inline void thread_exit() {}

template <class... Vs>
inline void configure(const Vs&... values) {
    using namespace ttkl::marker;
    Event<ttkl::marker::Configure, void, typename Argument<Vs>::Field...>(Argument<Vs>::Get(values)...);
}

template <class... Vs>
inline void reconfigure(const Vs&... values) {
    using namespace ttkl::marker;
    Event<ttkl::marker::Reconfigure, void, typename Argument<Vs>::Field...>(Argument<Vs>::Get(values)...);
}

template <class Op, class... Vs>
inline void init(const Vs&... values) {
    using namespace ttkl::marker;
    Event<ttkl::marker::Init, Describe<Op>, typename Argument<Vs>::Field...>(Argument<Vs>::Get(values)...);
}

template <class Op, class... Vs>
inline void execute(const Vs&... values) {
    using namespace ttkl::marker;
    Event<ttkl::marker::Execute, Describe<Op>, typename Argument<Vs>::Field...>(Argument<Vs>::Get(values)...);
}

template <class Op, class... Vs>
inline void uninit(const Vs&... values) {
    using namespace ttkl::marker;
    Event<ttkl::marker::Uninit, Describe<Op>, typename Argument<Vs>::Field...>(Argument<Vs>::Get(values)...);
}

/**
 * The enclosing function writes registers of these operand fields, but callers can rely on the fields as before. This
 * holds for a function that restores what it changed, and for an initialization that the uninitialization undoes.
 */
template <class... Fields>
inline void keeps() {
    ttkl::marker::Event<ttkl::marker::Keep, void, Fields...>(typename Fields::Type{}...);
}

/** The enclosing function has no contract. The analyzer derives its effect from the instructions. */
inline void unsupported() { ttkl::marker::Event<ttkl::marker::Unsupported, void>(); }

/** Waits until `count` items of instance `index` are usable. */
template <class W>
inline void window_open(const std::uint32_t index, const std::uint32_t count) {
    using namespace ttkl::marker;
    Event<WindowOpen, W, Number, Number>(index, count);
}

/** Uses item `item`. */
template <class W>
inline void window_use(const std::uint32_t index, const std::uint32_t item) {
    using namespace ttkl::marker;
    Event<WindowUse, W, Number, Number>(index, item);
}

/** Uses the first `count` items. */
template <class W>
inline void window_cover(const std::uint32_t index, const std::uint32_t count) {
    using namespace ttkl::marker;
    Event<WindowCover, W, Number, Number>(index, count);
}

/** Gives `count` items back. */
template <class W>
inline void window_close(const std::uint32_t index, const std::uint32_t count) {
    using namespace ttkl::marker;
    Event<WindowClose, W, Number, Number>(index, count);
}

/** States that `count` items of instance `index` are held now. */
template <class W>
inline void window_set(const std::uint32_t index, const std::uint32_t count) {
    using namespace ttkl::marker;
    Event<WindowSet, W, Number, Number>(index, count);
}

/** Gives all items back. */
template <class W>
inline void window_drop(const std::uint32_t index) {
    using namespace ttkl::marker;
    Event<WindowDrop, W, Number>(index);
}

/**
 * Returns the number of pages that `tiles` tiles take in a buffer of row-major data.
 *
 * The host may choose a page of one tile, of one row of datums, or of any other size.
 *
 * @param tile_bytes Size of a tile in the format of the buffer.
 * @param page_size The `fifo_page_size` of the buffer, which counts units of 16 bytes.
 */
constexpr std::uint32_t row_major_pages(
    const std::uint32_t tiles, const std::uint32_t tile_bytes, const std::uint32_t page_size) {
    constexpr std::uint32_t kUnitBytes{16};
    return (tiles * (tile_bytes / kUnitBytes) + page_size - 1) / page_size;
}

/** The enclosing function addresses a buffer, but nothing states which tiles it uses. */
inline void window_unstated() { ttkl::marker::Event<ttkl::marker::WindowUnstated, void>(); }

/** Tiles of the current section, one bit for each. Only the pack thread keeps them up to date. */
inline std::uint32_t ordinary_tiles{0};

/** Whether the section holds a tile of which every datum counts. */
inline bool has_ordinary_tile{false};

/** Whether the section holds the result of a reduction, which leaves the other datums of its tile without meaning. */
inline bool has_reduced_tile{false};

/** Value of pack_reads_per_xy_plane that the thread programmed last. */
inline std::uint32_t pack_reads_per_plane{1};

/** Returns the bits of `count` tiles from `first`. */
constexpr std::uint32_t tile_bits(const std::uint32_t first, const std::uint32_t count) {
    return (count < 32 ? (1U << count) - 1 : ~0U) << (first % 32);
}

/** How many more sections of the destination register the other thread ended than this one. */
inline std::int32_t unmatched_sections{0};

/** Sections that the packer gives back before it is past the last one whose tiles were written too early to follow. */
inline std::int32_t sections_with_unknown_tiles{0};

/**
 * Whether tiles that are written now belong to the next section that the packer gives back.
 *
 * The threads run at the same time. A section that the math thread writes before the packer gave back an earlier one
 * counts as unknown until the packer is past it.
 */
inline bool writes_section_of_packer() {
    if (unmatched_sections > 0 && sections_with_unknown_tiles <= unmatched_sections) {
        sections_with_unknown_tiles = unmatched_sections + 1;
    }
    return unmatched_sections == 0;
}

/** An operation wrote all datums of `count` tiles from `first`. */
inline void dest_receives_tiles(const std::uint32_t first, const std::uint32_t count) {
    if (writes_section_of_packer()) {
        has_ordinary_tile = true;
        ordinary_tiles |= tile_bits(first, count);
    }
}

/** A reduction used `count` tiles from `first` for its result. */
inline void dest_receives_reduction(const std::uint32_t first, const std::uint32_t count) {
    if (writes_section_of_packer()) {
        has_reduced_tile = true;
        ordinary_tiles &= ~tile_bits(first, count);
    }
}

/** An operation copied the tile `from` over the tile `to`. */
inline void dest_copies_tile(const std::uint32_t from, const std::uint32_t to) {
    if (writes_section_of_packer()) {
        const bool is_ordinary{(ordinary_tiles & tile_bits(from, 1)) != 0};
        ordinary_tiles = is_ordinary ? ordinary_tiles | tile_bits(to, 1) : ordinary_tiles & ~tile_bits(to, 1);
    }
}

/** Whether reduce_init prepares the packer, which leaves the content of the section to a later reduce_tile. */
inline bool reduce_tile_follows{false};

/** The kernel calls reduce_init. */
inline void reduce_init_starts() { reduce_tile_follows = true; }

/** The section holds no tile that a hook described. */
inline void dest_is_empty() {
    ordinary_tiles = 0;
    has_ordinary_tile = false;
    has_reduced_tile = false;
}

/** The packer gave the section back. */
inline void dest_released() {
    dest_is_empty();
    if (sections_with_unknown_tiles > 0) {
        --sections_with_unknown_tiles;
    }
}

/**
 * The packer is prepared for a reduction.
 *
 * Without reduce_init, a function that the pack thread does not see reduces the tiles of the section in place.
 */
inline void dest_reduction_starts() {
    if (!reduce_tile_follows) {
        dest_is_empty();
    }
    reduce_tile_follows = false;
}

/** Whether the thread programmed the edge masks of a reduction last. */
inline bool packer_is_masked{false};

/** The thread programmed the edge masks. */
inline void reduce_mask_set(const bool is_masked) { packer_is_masked = is_masked; }

/** Whether the hooks describe all tiles of the section that the packer reads next. */
inline bool knows_tiles_of_packer() {
    return sections_with_unknown_tiles == 0 && (unmatched_sections > 0 || has_ordinary_tile || has_reduced_tile);
}

/** Whether the packer may need every datum of one of `count` tiles from `first`. */
inline bool dest_may_hold_tiles(const std::uint32_t first, const std::uint32_t count) {
    if (!knows_tiles_of_packer()) {
        return packer_is_masked;
    }
    return has_ordinary_tile && (!has_reduced_tile || (ordinary_tiles & tile_bits(first, count)) != 0);
}

/** A number that the analyzer cannot know. */
inline volatile std::uint32_t any_number{0};

/** Returns the edge masks that the packer needs if dest_may_hold_tiles() is true. */
inline std::uint32_t needed_reduce_mask() { return knows_tiles_of_packer() ? 0 : any_number; }

/**
 * The other one of the math and pack threads ends a section at this point of the kernel.
 *
 * The threads run at the same time, so only the numbers of sections at the end of the kernel have to agree.
 */
inline void partner_ends_section() {
    ++unmatched_sections;
    window_set<UnmatchedSection>(0, unmatched_sections > 0 ? unmatched_sections : 0);
}

/** This thread ends a section. */
inline void section_ends() {
    --unmatched_sections;
    window_set<UnmatchedSection>(0, unmatched_sections > 0 ? unmatched_sections : 0);
}

/** Whether the math thread initialized a reduction that nothing uninitialized yet. */
inline bool reduction_is_active{false};

/** Whether the pack thread initialized an untilizing pack that nothing uninitialized yet. */
inline bool pack_untilize_is_active{false};

/** Number of tiles that each buffer got in order since the last push. */
inline std::uint32_t packed_tiles[64]{};

/** Returns the position where the packer writes the next tile in order, and moves it by `count`. */
inline std::uint32_t next_pack_position(const std::uint32_t output, const std::uint32_t count) {
    const std::uint32_t position{packed_tiles[output]};
    packed_tiles[output] = position + count;
    return position;
}

/** A push starts the next tiles in order at the front again. */
inline void pack_position_restarts(const std::uint32_t output) { packed_tiles[output] = 0; }

/** The packer advances its row position after `count` reads. */
inline void pack_reads_set(const std::uint32_t count) { pack_reads_per_plane = count; }

class SilentZone {
public:
    SilentZone() { ttkl::marker::Event<ttkl::marker::SilentPush, void>(); }
    ~SilentZone() { ttkl::marker::Event<ttkl::marker::SilentPop, void>(); }
};

/**
 * Spans a function of the operation `Owner`.
 *
 * What the function loads into shared registers belongs to the owner, and what it reads before loading it must still
 * be what a function of the same owner loaded. Scopes inside another scope belong to the outer one.
 */
template <class Owner>
class OperationScope {
public:
    OperationScope() { ttkl::marker::Event<ttkl::marker::OperationEnter, Owner>(); }
    ~OperationScope() { ttkl::marker::Event<ttkl::marker::OperationLeave, Owner>(); }
};

}  // namespace llk::san

#define LLK_OPERATION(...) \
    [[maybe_unused]] const llk::san::OperationScope<ttkl::marker::Owner<__VA_ARGS__>> _operation_scope_
#define LLK_SAN_FUNCTION() ((void)0)
#define LLK_SAN_SILENT_ZONE() [[maybe_unused]] llk::san::SilentZone _silent_zone_
#define SAN_HOOK(...)             \
    do {                          \
        using namespace llk::san; \
        using llk::san::Operand;  \
        __VA_ARGS__;              \
    } while (false)
