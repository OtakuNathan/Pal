#pragma once
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <portal/rpc/typed.h>
#ifdef DOCK_LIMITED_CPP
#include <limited_cpp/move.hpp>
#endif

namespace dock {
namespace wire = portal::wire;
namespace rpc = portal::typed_rpc;
namespace detail {
#ifdef DOCK_LIMITED_CPP
using ::lcpp::move;
#else
using ::std::move;
#endif
} // namespace detail
inline constexpr wire::limits limits{2 * 1024 * 1024};
using Id = std::uint64_t;
struct Request {
    Id method{}, attachment{}, serial{};
    std::string body;
};
// Acceptance belongs to this protocol operation. Only the driver can
// interpret its payload or declare an application effect.
struct Receipt {
    Id attachment{}, serial{};
    bool accepted{};
    std::string body;
};
} // namespace dock
#define DOCK_REPLY_FIELDS(X, T)                                                                                \
    X(T, 1, attachment, portal::wire::u64)                                                                     \
    X(T, 2, serial, portal::wire::u64)                                                                         \
    X(T, 3, accepted, portal::wire::boolean) X(T, 4, body, portal::wire::blob<1048576>)
PORTAL_WIRE_RECORD(dock::Receipt, 0x504c1101, 1, DOCK_REPLY_FIELDS);
#undef DOCK_REPLY_FIELDS

namespace dock {
template <Id Code, std::size_t Bound, std::uint32_t Revision = 1>
using Method = rpc::method<Code, Revision, wire::record<Receipt>, wire::u64, wire::u64, wire::blob<Bound>>;

namespace control {
#define DOCK_METHOD(name, code, bound) using name = Method<code, bound>;
#include "control.def"
#undef DOCK_METHOD
} // namespace control

// Descriptors are static driver contracts. No allocation or dynamic
// registration is needed on the transport path.
struct Descriptor {
    Id method, revision, fingerprint;
    template <class M> static consteval Descriptor of() noexcept {
        return {M::id, M::revision, M::fingerprint()};
    }
    constexpr bool matches(Descriptor other) const noexcept {
        return method == other.method && revision == other.revision && fingerprint == other.fingerprint;
    }
};

namespace detail {
template <class M> inline wire::result<Request> unpack(rpc::envelope e) noexcept {
    wire::result<Request> result;
    if (e.method_id != M::id || e.revision != M::revision || e.fingerprint != M::fingerprint()) {
        result.error = wire::errc::incompatible_schema;
        return result;
    }
    typename M::arguments args{};
    wire::reader r(e.payload, limits);
    if (!M::read_args(r, args, std::make_index_sequence<M::arity>{}) || !r.empty() || !std::get<0>(args) ||
        !std::get<1>(args)) {
        result.error = wire::errc::malformed;
        return result;
    }
    return {wire::errc::ok, {M::id, std::get<0>(args), std::get<1>(args), std::get<2>(detail::move(args))}};
}
template <class M> inline wire::errc pack(wire::bytes *bytes, Receipt value) noexcept {
    if (!bytes || !value.attachment || !value.serial)
        return wire::errc::invalid_value;
    return rpc::encode_response<M>(*bytes, value, limits);
}
template <class M> inline wire::result<Receipt> reply(wire::view bytes) noexcept {
    auto result = rpc::decode_response<M>(bytes, limits);
    if (result && (!result.value.attachment || !result.value.serial))
        result.error = wire::errc::malformed;
    return result;
}
struct Entry {
    Descriptor descriptor;
    wire::result<Request> (*unpack)(rpc::envelope) noexcept;
    wire::errc (*pack)(wire::bytes *, Receipt) noexcept;
    wire::result<Receipt> (*reply)(wire::view) noexcept;
};
template <class M> consteval Entry entry() noexcept {
    return {Descriptor::of<M>(), &unpack<M>, &pack<M>, &reply<M>};
}
} // namespace detail

// Each class supplies its own Portal method set. Identity is the full
// method signature, including its revision and Portal fingerprint.
template <class... Methods> struct Interface {
    static_assert(sizeof...(Methods) != 0);
    static constexpr std::array entries{detail::entry<Methods>()...};
};
using Management =
    Interface<control::Handshake, control::Describe, control::ProbeIdle, control::Drain, control::Shutdown>;

namespace detail {
template <class...> struct Combine;
template <class... Methods> struct Combine<Interface<Methods...>> {
    using type = Interface<Methods...>;
};
template <class... A, class... B, class... Rest>
struct Combine<Interface<A...>, Interface<B...>, Rest...> : Combine<Interface<A..., B...>, Rest...> {};
} // namespace detail

template <class... Classes> struct Protocol {
  private:
    using All = typename detail::Combine<Management, Classes...>::type;
    static constexpr auto table = All::entries;
    static_assert(
        [] {
            for (std::size_t i{}; i < table.size(); ++i)
                for (std::size_t j{}; j < i; ++j)
                    if (table[i].descriptor.method == table[j].descriptor.method)
                        return false;
            return true;
        }(),
        "each method must belong to exactly one interface");
    static constexpr auto lookup(Id method) noexcept -> detail::Entry const * {
        for (auto it = table.begin(); it != table.end(); ++it)
            if (it->descriptor.method == method)
                return it;
        return nullptr;
    }

  public:
    static constexpr bool supports(Descriptor d) noexcept {
        auto *row = lookup(d.method);
        return row && row->descriptor.matches(d);
    }
    static wire::result<Request> decode(wire::view bytes) noexcept {
        rpc::envelope e;
        auto error = rpc::read_envelope(bytes, rpc::request_magic, e, limits);
        if (error != wire::errc::ok)
            return {error, {}};
        auto *row = lookup(e.method_id);
        if (!row)
            return {wire::errc::incompatible_schema, {}};
        return row->unpack(e);
    }
    static wire::result<Receipt> read_reply(wire::view bytes, Id method) noexcept {
        auto *row = lookup(method);
        if (!row)
            return {wire::errc::incompatible_schema, {}};
        return row->reply(bytes);
    }
    static wire::errc respond(wire::bytes *bytes, Id method, Receipt value) noexcept {
        auto *row = lookup(method);
        if (!row)
            return wire::errc::incompatible_schema;
        return row->pack(bytes, detail::move(value));
    }
};
} // namespace dock
