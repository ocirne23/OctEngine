// The oc:: vocabulary: the only file that names the backing library (EASTL or std). Aliases only, one line per type.
// See OcSTL.md. Not aliased: allocator_traits and basic_string/basic_string_view (the arity differs by backing).
// Alias templates cannot be specialized: a std::hash specialization is written in namespace std.
module;

// Backing switch. Comment this out to use the std containers. Core.cpp supplies the hooks EASTL needs.
#define EASTL

// Translated and undefined right away: EASTL is also the include directory name, and an `import <EASTL/x.h>;`
// would otherwise macro-expand its header name.
#ifdef EASTL
    #define OC_EASTL
    #undef EASTL
#endif

#if !defined(_MSC_VER) && defined(OC_EASTL)
// clang (Linux): textual GMF includes. The free operators are re-exported by name at the end of the eastl shims.
#include <EASTL/algorithm.h>
#include <EASTL/allocator.h>
#include <EASTL/array.h>
#include <EASTL/atomic.h>
#include <EASTL/bitset.h>
#include <EASTL/deque.h>
#include <EASTL/functional.h>
#include <EASTL/heap.h>
#include <EASTL/iterator.h>
#include <EASTL/list.h>
#include <EASTL/map.h>
#include <EASTL/memory.h>
#include <EASTL/numeric_limits.h>
#include <EASTL/optional.h>
#include <EASTL/priority_queue.h>
#include <EASTL/queue.h>
#include <EASTL/set.h>
#include <EASTL/shared_ptr.h>
#include <EASTL/sort.h>
#include <EASTL/span.h>
#include <EASTL/stack.h>
#include <EASTL/string.h>
#include <EASTL/string_view.h>
#include <EASTL/tuple.h>
#include <EASTL/unique_ptr.h>
#include <EASTL/unordered_map.h>
#include <EASTL/unordered_set.h>
#include <EASTL/utility.h>
#include <EASTL/variant.h>
#include <EASTL/vector.h>
#include <EASTL/weak_ptr.h>
#endif

export module Core.OcSTL;

#if defined(OC_EASTL) && defined(_MSC_VER)
// Header units, not GMF includes: a GMF include hides EASTL's free operators from importers.
export import <EASTL/algorithm.h>;
export import <EASTL/allocator.h>;
export import <EASTL/array.h>;
export import <EASTL/atomic.h>;
export import <EASTL/bitset.h>;
export import <EASTL/deque.h>;
export import <EASTL/functional.h>;
export import <EASTL/iterator.h>;
export import <EASTL/list.h>;
export import <EASTL/map.h>;
export import <EASTL/memory.h>;
export import <EASTL/numeric_limits.h>;
export import <EASTL/optional.h>;
export import <EASTL/priority_queue.h>; // also carries push_heap/pop_heap/make_heap (heap.h is not importable)
export import <EASTL/queue.h>;
export import <EASTL/set.h>;
export import <EASTL/shared_ptr.h>;
export import <EASTL/sort.h>;
export import <EASTL/span.h>;
export import <EASTL/stack.h>;
export import <EASTL/string.h>;
export import <EASTL/string_view.h>;
export import <EASTL/tuple.h>;
export import <EASTL/unique_ptr.h>;
export import <EASTL/unordered_map.h>;
export import <EASTL/unordered_set.h>;
export import <EASTL/utility.h>;
export import <EASTL/variant.h>;
export import <EASTL/vector.h>;
export import <EASTL/weak_ptr.h>;
#endif

#if !defined(OC_EASTL) && defined(_MSC_VER)
// Private: the headers behind the oc:: aliases. A header unit re-exports its whole include closure, so the
// exported <iostream> below exposes <vector> anyway. The oc:: rule is a convention.
import <algorithm>;
import <array>;
import <bitset>;
import <deque>;
import <functional>;
import <iterator>;
import <limits>;
import <list>;
import <map>;
import <memory>;
import <optional>;
import <queue>;
import <set>;
import <span>;
import <stack>;
import <string>;
import <string_view>;
import <tuple>;
import <unordered_map>;
import <unordered_set>;
import <utility>;
import <variant>;
import <vector>;
#endif

// Needed by both backings: EASTL has no atomic_ref and no initializer_list of its own.
#ifdef _MSC_VER
import <atomic>;
import <initializer_list>;

// Exported std facilities with no oc:: spelling. No <fstream> or <filesystem>: all disk access goes through FileSystem.
export import <iostream>;
export import <sstream>;
export import <format>;
export import <mutex>;
export import <shared_mutex>;
export import <condition_variable>;
export import <thread>;
export import <future>;
export import <coroutine>;
export import <chrono>;
export import <execution>;
export import <charconv>;
export import <type_traits>;
export import <new>;
export import <cmath>;
export import <random>;
#else
// clang (Linux): std.compat replaces the header units. It also exports the global C names (size_t, printf, memcpy).
export import std.compat;
#endif

#ifdef OC_EASTL
// Shims so iostream and format calls accept EASTL strings. In namespace eastl for ADL; the formatters go in std.
export namespace eastl
{
    inline std::ostream& operator<<(std::ostream& stream, const eastl::string& text)
    {
        return stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    inline std::ostream& operator<<(std::ostream& stream, eastl::string_view text)
    {
        return stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    inline std::istream& getline(std::istream& stream, eastl::string& text, char delimiter = '\n')
    {
        std::string line;
        std::getline(stream, line, delimiter);
        text.assign(line.data(), line.size());
        return stream;
    }
}

export namespace std
{
    template<> struct formatter<eastl::string, char> : formatter<string_view, char>
    {
        template<typename Context>
        auto format(const eastl::string& text, Context& context) const
        {
            return formatter<string_view, char>::format(string_view(text.data(), text.size()), context);
        }
    };
    template<> struct formatter<eastl::string_view, char> : formatter<string_view, char>
    {
        template<typename Context>
        auto format(eastl::string_view text, Context& context) const
        {
            return formatter<string_view, char>::format(string_view(text.data(), text.size()), context);
        }
    };
}

#ifndef _MSC_VER
// Re-export EASTL's free operators by name, as libc++'s std.cppm does.
export namespace eastl
{
    using eastl::operator==;
    using eastl::operator!=;
    using eastl::operator<;
    using eastl::operator>;
    using eastl::operator<=;
    using eastl::operator>=;
    using eastl::operator+;
    using eastl::operator-;
    using eastl::swap;
    using eastl::begin;
    using eastl::end;
    using eastl::get;
}
#endif
#endif

// Under EASTL, oc::string is not std::string: every crossing to std is oc::toStd / oc::fromStd, marked at the call site.
// EASTL also lacks C++20 members (contains, starts_with, atomic wait): use oc::contains, oc::startsWith, oc::endsWith.

// The switch. Everything below names this, never std:: or eastl:: directly.
#ifdef OC_EASTL
namespace ocstl = eastl;
#else
namespace ocstl = std;
#endif

export namespace oc
{
    // ---- allocation ----
#ifdef OC_EASTL
    // Element-typed allocator: every block uses alignof(T), and deallocate names the same alignment, since
    // Globals::allocator has no block header. (eastl::allocator frees over-aligned blocks with plain delete[].)
    template<typename T>
    class allocator
    {
    public:
        allocator(const char* = nullptr) noexcept {}
        allocator(const allocator&, const char*) noexcept {}

        void* allocate(size_t n, int = 0) { return allocateBlock(n); }
        void* allocate(size_t n, size_t alignment, [[maybe_unused]] size_t offset, int = 0)
        {
            assert(offset == 0 && alignment <= (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__ ? alignof(T) : __STDCPP_DEFAULT_NEW_ALIGNMENT__)
                && "oc::allocator: a block aligned past its element type");
            return allocateBlock(n);
        }
        void deallocate(void* p, size_t)
        {
            if constexpr (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
                ::operator delete(p, std::align_val_t(alignof(T)));
            else
                ::operator delete(p);
        }

        const char* get_name() const { return "oc::allocator"; }
        void set_name(const char*) {}
        friend bool operator==(const allocator&, const allocator&) { return true; }
        friend bool operator!=(const allocator&, const allocator&) { return false; }

    private:
        static void* allocateBlock(size_t n)
        {
            if constexpr (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
                return ::operator new(n, std::align_val_t(alignof(T)));
            else
                return ::operator new(n);
        }
    };
#else
    template<typename T> using allocator = ocstl::allocator<T>;
#endif

    // Raw array allocation, used by Core.SmallVector. Hides the byte-vs-element difference between backings.
    template<typename T> T* allocateArray(size_t count)
    {
#ifdef OC_EASTL
        return static_cast<T*>(allocator<T>().allocate(count * sizeof(T)));
#else
        return allocator<T>().allocate(count);
#endif
    }
    template<typename T> void deallocateArray(T* pointer, size_t count)
    {
#ifdef OC_EASTL
        allocator<T>().deallocate(pointer, count * sizeof(T));
#else
        allocator<T>().deallocate(pointer, count);
#endif
    }

    // ---- comparators, hashing, traits ----
    template<typename T = void> using less = ocstl::less<T>;
    template<typename T = void> using greater = ocstl::greater<T>;
    template<typename T = void> using equal_to = ocstl::equal_to<T>;
    template<typename T> using hash = ocstl::hash<T>;
    template<typename T> using numeric_limits = ocstl::numeric_limits<T>;
    template<typename T> using initializer_list = std::initializer_list<T>;
    // std in both backings: EASTL has no char_traits.
    template<typename T> using char_traits = std::char_traits<T>;

    // ---- value types ----
    template<typename T1, typename T2> using pair = ocstl::pair<T1, T2>;
    template<typename... Ts> using tuple = ocstl::tuple<Ts...>;
    template<typename T> using optional = ocstl::optional<T>;
    template<typename... Ts> using variant = ocstl::variant<Ts...>;
    using nullopt_t = ocstl::nullopt_t;
    using monostate = ocstl::monostate;
#if defined(OC_EASTL) && !defined(_MSC_VER)
    // eastl::nullopt is a namespace-scope constexpr variable, i.e. internal linkage, which clang refuses to re-export.
    inline constexpr nullopt_t nullopt{ocstl::nullopt_tag_t{}};
#else
    using ocstl::nullopt;
#endif
    using ocstl::get;
    using ocstl::get_if;
    using ocstl::holds_alternative;
    using ocstl::visit;
    using ocstl::make_pair;
    using ocstl::make_tuple;
    using ocstl::tie;

    // ---- strings ----
    using string = ocstl::string;
    using wstring = ocstl::wstring;
    using u8string = ocstl::u8string;
    using ocstl::to_string;
    using ocstl::to_wstring;
    using ocstl::getline;

    // ---- views (non-owning, never allocate) ----
    using string_view = ocstl::string_view;
    using wstring_view = ocstl::wstring_view;
    using u8string_view = ocstl::u8string_view;
#ifdef OC_EASTL
    // eastl::dynamic_extent has internal linkage and is not exported by a header unit.
    inline constexpr size_t dynamic_extent = size_t(-1);
#else
    using ocstl::dynamic_extent;
#endif
    template<typename T, size_t Extent = dynamic_extent> using span = ocstl::span<T, Extent>;

    // Byte view over any span (std::as_bytes rejects eastl::span).
    template<typename T, size_t Extent>
    span<const std::byte> as_bytes(span<T, Extent> source)
    {
        return span<const std::byte>(reinterpret_cast<const std::byte*>(source.data()), source.size() * sizeof(T));
    }

    // ---- sequence containers ----
    template<typename T, typename Alloc = allocator<T>> using vector = ocstl::vector<T, Alloc>;
    template<typename T, size_t N> using array = ocstl::array<T, N>;
    template<typename T, typename Alloc = allocator<T>> using deque = ocstl::deque<T, Alloc>;
    template<typename T, typename Alloc = allocator<T>> using list = ocstl::list<T, Alloc>;
    template<size_t N> using bitset = ocstl::bitset<N>;

    // ---- container adaptors ----
    template<typename T, typename Container = deque<T>> using queue = ocstl::queue<T, Container>;
    template<typename T, typename Container = deque<T>> using stack = ocstl::stack<T, Container>;
    template<typename T, typename Container = vector<T>, typename Compare = less<typename Container::value_type>>
    using priority_queue = ocstl::priority_queue<T, Container, Compare>;

    // ---- associative containers ----
    template<typename K, typename V, typename Compare = less<K>, typename Alloc = allocator<pair<const K, V>>>
    using map = ocstl::map<K, V, Compare, Alloc>;
    template<typename K, typename V, typename Compare = less<K>, typename Alloc = allocator<pair<const K, V>>>
    using multimap = ocstl::multimap<K, V, Compare, Alloc>;
    template<typename K, typename Compare = less<K>, typename Alloc = allocator<K>>
    using set = ocstl::set<K, Compare, Alloc>;
    template<typename K, typename Compare = less<K>, typename Alloc = allocator<K>>
    using multiset = ocstl::multiset<K, Compare, Alloc>;
    template<typename K, typename V, typename Hash = hash<K>, typename Eq = equal_to<K>,
             typename Alloc = allocator<pair<const K, V>>>
    using unordered_map = ocstl::unordered_map<K, V, Hash, Eq, Alloc>;
    template<typename K, typename V, typename Hash = hash<K>, typename Eq = equal_to<K>,
             typename Alloc = allocator<pair<const K, V>>>
    using unordered_multimap = ocstl::unordered_multimap<K, V, Hash, Eq, Alloc>;
    template<typename K, typename Hash = hash<K>, typename Eq = equal_to<K>, typename Alloc = allocator<K>>
    using unordered_set = ocstl::unordered_set<K, Hash, Eq, Alloc>;
    template<typename K, typename Hash = hash<K>, typename Eq = equal_to<K>, typename Alloc = allocator<K>>
    using unordered_multiset = ocstl::unordered_multiset<K, Hash, Eq, Alloc>;

    // ---- smart pointers ----
    template<typename T> using default_delete = ocstl::default_delete<T>;
    template<typename T, typename Deleter = default_delete<T>> using unique_ptr = ocstl::unique_ptr<T, Deleter>;
    template<typename T> using shared_ptr = ocstl::shared_ptr<T>;
    template<typename T> using weak_ptr = ocstl::weak_ptr<T>;
    template<typename T> using enable_shared_from_this = ocstl::enable_shared_from_this<T>;
#ifdef OC_EASTL
    // Both forms are spelled out: EASTL's array make_unique default-initializes, std's value-initializes.
    // Engine code assumes zeroed arrays.
    template<typename T, typename... Args>
    ocstl::enable_if_t<!std::is_array_v<T>, unique_ptr<T>> make_unique(Args&&... args)
    {
        return unique_ptr<T>(new T(ocstl::forward<Args>(args)...)); // qualified: ADL also finds std::forward
    }
    template<typename T>
    ocstl::enable_if_t<std::is_unbounded_array_v<T>, unique_ptr<T>> make_unique(size_t count)
    {
        return unique_ptr<T>(new std::remove_extent_t<T>[count]()); // the () is the whole point
    }
    // eastl::make_shared neither aligns an over-aligned T nor frees it with the matching delete.
    template<typename T, typename... Args>
    shared_ptr<T> make_shared(Args&&... args)
    {
        return ocstl::allocate_shared<T>(allocator<T>(), ocstl::forward<Args>(args)...);
    }
#else
    using ocstl::make_unique;
    using ocstl::make_shared;
#endif
    using ocstl::static_pointer_cast;
    using ocstl::dynamic_pointer_cast;
    using ocstl::const_pointer_cast;
    using ocstl::addressof;

    // ---- callables ----
    template<typename Sig> using function = ocstl::function<Sig>;
    template<typename T> using reference_wrapper = ocstl::reference_wrapper<T>;
    using ocstl::ref;
    using ocstl::cref;
    using ocstl::invoke;

    // ---- atomics ----
    // std in both backings: an atomic is not a container. EASTL lacks atomic_ref and C++20 wait/notify.
    template<typename T> using atomic = std::atomic<T>;
    template<typename T> using atomic_ref = std::atomic_ref<T>;
    using atomic_flag = std::atomic_flag;
    using memory_order = std::memory_order;
    using std::memory_order_relaxed;
    using std::memory_order_consume;
    using std::memory_order_acquire;
    using std::memory_order_release;
    using std::memory_order_acq_rel;
    using std::memory_order_seq_cst;
    using std::atomic_thread_fence;
    using std::atomic_signal_fence;

    // ---- utilities ----
    using ocstl::move;
    using ocstl::forward;
    using ocstl::swap;
    using ocstl::exchange;
    using ocstl::as_const;
    using ocstl::min;
    using ocstl::max;
    using ocstl::minmax;
    using ocstl::clamp;
    using ocstl::next;
    using ocstl::prev;
    using ocstl::distance;
    using ocstl::advance;
    using ocstl::make_move_iterator;
    using ocstl::back_inserter;
    using ocstl::begin;
    using ocstl::end;
    using ocstl::size;
    using ocstl::data;

    // ---- algorithms ----
    using ocstl::sort;
    using ocstl::stable_sort;
    using ocstl::partial_sort;
    using ocstl::nth_element;
    using ocstl::find;
    using ocstl::find_if;
    using ocstl::find_if_not;
    using ocstl::count;
    using ocstl::count_if;
    using ocstl::any_of;
    using ocstl::all_of;
    using ocstl::none_of;
    using ocstl::for_each;
    using ocstl::fill;
    using ocstl::fill_n;
    using ocstl::copy;
    using ocstl::copy_n;
    using ocstl::transform;
    using ocstl::remove;
    using ocstl::remove_if;
    using ocstl::unique;
    using ocstl::reverse;
    using ocstl::rotate;
    using ocstl::push_heap;
    using ocstl::pop_heap;
    using ocstl::make_heap;
    using ocstl::lower_bound;
    using ocstl::upper_bound;
    using ocstl::binary_search;
    using ocstl::partition;
    using ocstl::stable_partition;
    using ocstl::search;
    using ocstl::lexicographical_compare;
    using ocstl::min_element;
    using ocstl::max_element;
    using ocstl::erase;
    using ocstl::erase_if;

    // Works on both backings, unlike member .contains().
    template<typename Container, typename Key>
    bool contains(const Container& container, const Key& key) { return container.find(key) != container.end(); }

    inline bool startsWith(string_view text, string_view prefix)
    {
        return text.size() >= prefix.size() && string_view(text.data(), prefix.size()) == prefix;
    }
    inline bool endsWith(string_view text, string_view suffix)
    {
        return text.size() >= suffix.size() && string_view(text.data() + text.size() - suffix.size(), suffix.size()) == suffix;
    }

    // ---- std interop ----
    // The sanctioned crossings to std. No-op copies under the std backing.
    inline std::string toStd(string_view text) { return std::string(text.data(), text.size()); }
    inline string fromStd(const std::string& text) { return string(text.data(), text.size()); }

    // Through pointers: EASTL's iterator-range constructor rejects MSVC's checked iterators.
    template<typename T> vector<T> fromStd(const std::vector<T>& source) { return vector<T>(source.data(), source.data() + source.size()); }
    template<typename T> std::vector<T> toStd(const vector<T>& source) { return std::vector<T>(source.data(), source.data() + source.size()); }

    // Returns an oc::string. Use this, never std::format.
    template<typename... Args>
    string format(std::format_string<Args...> spec, Args&&... args)
    {
#ifdef _MSC_VER
        return fromStd(std::format(spec, std::forward<Args>(args)...));
#else
        // libc++: vformat avoids the wformat_string overload that std::format instantiates for const char*.
        return fromStd(std::vformat(spec.get(), std::make_format_args(args...)));
#endif
    }
}
