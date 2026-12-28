#pragma once
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "pal_native/json_tokens.hpp"
#include <array>
#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

namespace pal::native_v1::model::shapes::selective_wire {
// The grammar owns syntax. These fixed schema slots distinguish presence,
// null, empty and nonempty values independently of their admitted type;
// optional empty container/null extensions are not silently treated as values.
// The previous JSON contract treats every string (even "") as a primitive
// value; preserve that distinction for field allowlists.
enum class Type : std::uint8_t { absent, null, boolean, integer, number, string, object, array };
struct Slot {
    Type type = Type::absent;
    bool nonempty = false;
    std::optional<std::int64_t> counter;
    std::string text;
    ir::Json retained{};
    [[nodiscard]] bool present() const noexcept {
        return type != Type::absent && type != Type::null;
    }
};
using Mask = std::uint64_t;
template <class Field, Field... F>
inline constexpr Mask mask = (Mask{0} | ... | (Mask{1} << static_cast<unsigned>(F)));
template <class Field, std::size_t N> struct Slots {
    static_assert(N < std::numeric_limits<Mask>::digits);
    std::array<Slot, N> values{};
    Mask seen = 0, nonempty = 0;
    bool unknown_nonempty = false;
    std::size_t keys = 0;
    [[nodiscard]] Slot const* get(Field field) const noexcept {
        return &values[static_cast<unsigned>(field)];
    }
    [[nodiscard]] Slot* get(Field field) noexcept {
        return &values[static_cast<unsigned>(field)];
    }
    [[nodiscard]] bool allowed(Mask fields) const noexcept {
        return !(nonempty & ~fields) && !unknown_nonempty;
    }
};
inline ir::Error schema(std::string_view diagnostic) {
    return {ir::ErrorKind::schema, diagnostic};
}
inline ir::Error syntax(std::string_view diagnostic) {
    return {ir::ErrorKind::syntax, diagnostic};
}
inline ir::Error limit(std::string_view diagnostic) {
    return {ir::ErrorKind::limit, diagnostic};
}

// Traits declare the finite field languages and precise open replay
// subtrees. Completion also declares its single-choice array grammar.
// Root/choice/delta are fixed typed slots, not JSON objects. A skipped
// subtree still validates syntax, duplicate keys and resource limits.
template <class Traits> inline constexpr bool has_choices = requires { typename Traits::Choice; };
enum class NoChoice : std::uint8_t { count };
template <class Traits, bool = has_choices<Traits>> struct ChoiceStorage {
    using Choice = NoChoice;
};
template <class Traits> struct ChoiceStorage<Traits, true> {
    using Choice = typename Traits::Choice;
    Slots<Choice, Traits::choice_count> choice;
    std::size_t choices = 0;
    bool choice_object = false;
    // Completion preserves harmless empty extensions in accepted replay.
    ir::Json delta_extras{};
};
template <class Traits> struct Envelope : ChoiceStorage<Traits> {
    using Root = typename Traits::Root;
    using Delta = typename Traits::Delta;
    Slots<Root, Traits::root_count> root;
    Slots<Delta, Traits::delta_count> delta;
};
template <class Traits> class Sink final : public ir::JsonTokenSink {
    using Root = typename Traits::Root;
    using Delta = typename Traits::Delta;
    using Choice = typename ChoiceStorage<Traits>::Choice;
    using Json = ir::Json;
    enum class Scope : std::uint8_t { root, choices, choice, delta };
    struct Capture {
        bool object;
        std::optional<Json> value;
        std::optional<std::string> key;
        std::vector<std::string> ignored_keys;
        std::size_t count = 0;
    };
    Envelope<Traits> result_;
    std::vector<Capture> stack_;
    std::optional<Root> root_field_;
    std::optional<Delta> delta_field_;
    std::optional<Choice> choice_field_;
    std::vector<std::string> root_unknown_, delta_unknown_, choice_unknown_;
    std::size_t nodes_ = 0;
    Scope scope_ = Scope::root;
    bool root_ = false, closed_ = false;
    ir::Status failure_;
    bool refuse(ir::Error error) {
        failure_.emplace(error);
        return false;
    }
    bool node() {
        return ++nodes_ <= 2'000'000 || refuse(limit("IR JSON node limit"));
    }
    [[nodiscard]] std::size_t scope_depth() const noexcept {
        if constexpr (has_choices<Traits>) {
            switch (scope_) {
            case Scope::root:
                return 1;
            case Scope::choices:
                return 2;
            case Scope::choice:
                return 3;
            case Scope::delta:
                return 4;
            }
        }
        return scope_ == Scope::delta ? 2 : 1;
    }
    bool retain() const noexcept {
        if (!stack_.empty())
            return stack_.back().value.has_value();
        if (scope_ == Scope::delta) {
            if (delta_field_)
                return Traits::retain_delta(*delta_field_);
            if constexpr (has_choices<Traits>)
                return true; // exact empty replay extras
            return false;
        }
        if (scope_ != Scope::root)
            return false;
        return root_field_ && Traits::retain_root(*root_field_);
    }
    template <class Field, std::size_t N>
    bool key_field(Slots<Field, N>* slots, std::optional<Field>* field,
                   std::optional<Field> matched, std::vector<std::string>* unknown,
                   std::string* name) {
        ++slots->keys;
        if (matched) {
            auto bit = Mask{1} << static_cast<unsigned>(*matched);
            if (slots->seen & bit)
                return refuse(schema("duplicate or missing JSON key"));
            slots->seen |= bit;
            field->emplace(*matched);
        } else {
            field->reset();
            for (auto prior = (*unknown).cbegin(); prior != (*unknown).cend(); ++prior)
                if (*prior == *name)
                    return refuse(schema("duplicate or missing JSON key"));
            unknown->push_back(std::exchange(*name, {}));
        }
        return true;
    }
    template <class Field, std::size_t N>
    static void assign(Slots<Field, N>* slots, std::optional<Field> field, Slot value) {
        if (field) {
            if (value.nonempty)
                slots->nonempty |= Mask{1} << static_cast<unsigned>(*field);
            // Duplicate field names have already been refused by key_field.
            auto* destination = slots->get(*field);
            destination->type = value.type;
            destination->nonempty = value.nonempty;
            if (value.counter)
                destination->counter.emplace(*value.counter);
            destination->text.assign(std::exchange(value.text, {}));
            wire_json::replace(&destination->retained, transfer::move(value).retained);
        } else
            slots->unknown_nonempty |= value.nonempty;
    }
    void assign_root(Slot value) {
        assign(&result_.root, root_field_, transfer::move(value));
    }
    void assign_value(Slot value) {
        if (scope_ == Scope::delta) {
            if constexpr (has_choices<Traits>)
                if (!delta_field_)
                    wire_json::put(&result_.delta_extras, delta_unknown_.back(),
                                   std::exchange(value.retained, {}));
            assign(&result_.delta, delta_field_, transfer::move(value));
            return;
        }
        if constexpr (has_choices<Traits>) {
            if (scope_ == Scope::choice) {
                assign(&result_.choice, choice_field_, transfer::move(value));
                return;
            }
            if (scope_ == Scope::choices) {
                ++result_.choices;
                return;
            }
        }
        assign_root(transfer::move(value));
    }
    bool captured(Json value) {
        auto* top = &stack_.back();
        ++top->count;
        if (!top->value)
            return true;
        if (!top->object)
            top->value->push_back(transfer::move(value));
        else {
            if (!top->key || top->value->contains(*top->key))
                return refuse(schema("duplicate or missing JSON key"));
            wire_json::put(&*top->value, std::exchange(*top->key, {}), transfer::move(value));
            top->key.reset();
        }
        return true;
    }
    bool scalar_ok() {
        return root_ && !closed_ ? node() : refuse(schema("invalid event object"));
    }
    template <class Value>
    bool scalar(Value value, Type type, bool nonempty, std::optional<std::int64_t> counter = {}) {
        if (!scalar_ok())
            return false;
        if (!stack_.empty())
            return captured(stack_.back().value ? Json(value) : Json{});
        Slot slot;
        slot.type = type;
        slot.nonempty = nonempty;
        if (counter)
            slot.counter.emplace(*counter);
        if (retain())
            wire_json::replace(&slot.retained, Json(value));
        assign_value(transfer::move(slot));
        return true;
    }
    template <class Number> bool integer(Number value) {
        std::optional<std::int64_t> number;
        if constexpr (std::is_signed_v<Number>) {
            if (value >= 0)
                number.emplace(value);
        } else if (value <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            number.emplace(static_cast<std::int64_t>(value));
        return scalar(value, Type::integer, true, number);
    }
    bool begin(bool object) {
        if (!root_) {
            if (!object)
                return refuse(schema("invalid event object"));
            root_ = true;
            return node();
        }
        if (stack_.size() + scope_depth() >= 128)
            return refuse(limit("IR JSON depth limit"));
        if (!node())
            return false;
        if (stack_.empty()) {
            if constexpr (has_choices<Traits>) {
                if (scope_ == Scope::root && root_field_ == Traits::choices_field && !object) {
                    scope_ = Scope::choices;
                    return true;
                }
                // The first choice may be inspected; any further values are still
                // syntax/limit checked, then rejected by the shape after the
                // provider-error branch has had its original precedence.
                if (scope_ == Scope::choices && !result_.choices && object) {
                    scope_ = Scope::choice;
                    result_.choice_object = true;
                    return true;
                }
                if (scope_ == Scope::choice && object && choice_field_ == Traits::delta_field) {
                    scope_ = Scope::delta;
                    return true;
                }
            } else if (scope_ == Scope::root && object && root_field_ == Traits::delta_field) {
                scope_ = Scope::delta;
                return true;
            }
        }
        std::optional<Json> value;
        if (retain())
            value.emplace(object ? Json::object() : Json::array());
        stack_.push_back({object, transfer::move(value), {}, {}, 0});
        return true;
    }
    bool end() {
        if (!stack_.empty()) {
            auto child = std::exchange(stack_.back(), {});
            stack_.pop_back();
            if (!stack_.empty())
                return captured(child.value ? *transfer::move(child).value : Json{});
            Slot slot;
            slot.type = child.object ? Type::object : Type::array;
            slot.nonempty = child.count != 0;
            if (child.value)
                wire_json::replace(&slot.retained, *transfer::move(child).value);
            assign_value(transfer::move(slot));
            return true;
        }
        if (scope_ == Scope::delta) {
            Slot slot;
            slot.type = Type::object;
            slot.nonempty = result_.delta.keys != 0;
            if constexpr (has_choices<Traits>) {
                scope_ = Scope::choice;
                assign(&result_.choice, choice_field_, transfer::move(slot));
            } else {
                scope_ = Scope::root;
                assign_root(transfer::move(slot));
            }
            return true;
        }
        if constexpr (has_choices<Traits>) {
            if (scope_ == Scope::choice) {
                ++result_.choices;
                scope_ = Scope::choices;
                return true;
            }
            if (scope_ == Scope::choices) {
                Slot slot;
                slot.type = Type::array;
                slot.nonempty = result_.choices != 0;
                scope_ = Scope::root;
                assign_root(transfer::move(slot));
                return true;
            }
        }
        closed_ = true;
        return true;
    }

  public:
    bool null() override {
        return scalar(nullptr, Type::null, false);
    }
    bool boolean(bool value) override {
        return scalar(value, Type::boolean, true);
    }
    bool number_integer(number_integer_t value) override {
        return integer(value);
    }
    bool number_unsigned(number_unsigned_t value) override {
        return integer(value);
    }
    bool number_float(number_float_t value, std::string_view lexical) override {
        if (!std::isfinite(value) || lexical.find_first_of(".eE") == lexical.npos)
            return refuse(schema("JSON number outside native range"));
        return scalar(value, Type::number, true);
    }
    bool string(string_t value) override {
        if (!scalar_ok())
            return false;
        if (!stack_.empty())
            return captured(stack_.back().value ? Json(transfer::move(value)) : Json{});
        Slot slot;
        slot.type = Type::string;
        slot.nonempty = true; // ordered_json::empty() is false for all string primitives
        if (retain())
            wire_json::replace(&slot.retained, Json(transfer::move(value)));
        else
            slot.text.assign(transfer::move(value));
        assign_value(transfer::move(slot));
        return true;
    }
    bool start_object(std::size_t) override {
        return begin(true);
    }
    bool start_array(std::size_t) override {
        return begin(false);
    }
    bool end_object() override {
        return end();
    }
    bool end_array() override {
        return end();
    }
    bool key(string_t value) override {
        if (!stack_.empty()) {
            auto* top = &stack_.back();
            if (top->value)
                top->key.emplace(transfer::move(value));
            else {
                if (std::find(top->ignored_keys.begin(), top->ignored_keys.end(), value) !=
                    top->ignored_keys.end())
                    return refuse(schema("duplicate or missing JSON key"));
                top->ignored_keys.push_back(transfer::move(value));
            }
            return true;
        }
        if (scope_ == Scope::delta) {
            return key_field(&result_.delta, &delta_field_, Traits::DeltaDfa::match(value),
                             &delta_unknown_, &value);
        }
        if constexpr (has_choices<Traits>)
            if (scope_ == Scope::choice) {
                return key_field(&result_.choice, &choice_field_, Traits::ChoiceDfa::match(value),
                                 &choice_unknown_, &value);
            }
        return key_field(&result_.root, &root_field_, Traits::RootDfa::match(value), &root_unknown_,
                         &value);
    }
    ir::Status error() const noexcept override {
        return failure_;
    }
    ir::Result<Envelope<Traits>> finish() && {
        if (!root_ || !closed_ || scope_ != Scope::root || !stack_.empty())
            return failure_.value_or(syntax("invalid canonical IR JSON"));
        return std::exchange(result_, {});
    }
};
template <class Traits>
ir::Result<Envelope<Traits>> parse(std::string_view input,
                                   ir::JsonScanMode mode = ir::JsonScanMode::automatic) {
    Sink<Traits> sink;
    if (auto error = ir::scan_json(input, sink.writer(), mode))
        return *error;
    return transfer::move(sink).finish();
}
}
