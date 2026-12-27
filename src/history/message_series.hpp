#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <compare>
#include <iterator>
#include <limits>
#include <span>
#include <ranges>

namespace pal::native_v1::history {
// Physical L1 owns immutable message leaves. A publication can share whole
// leaves with its predecessor without pinning the previous record or copying
// its messages. Indices are owner-independent, and a detached series has no
// authority to write to either the table or the underlying IR.
class MessageSeries {
    struct SealKey {};
    struct Leaf {
        ir::MessageBatch batch;
        std::size_t end;
    };

  public:
    class View {
        std::vector<Leaf> leaves_;
        friend class MessageSeries;
        std::size_t leaf_at(std::size_t position) const noexcept {
            if (leaves_.size() == 1)
                return position < leaves_.front().end ? 0 : 1;
            return static_cast<std::size_t>(
                std::ranges::upper_bound(leaves_, position, std::less<>{}, &Leaf::end) -
                leaves_.begin());
        }
        std::size_t start(std::size_t leaf) const noexcept {
            return leaf ? leaves_[leaf - 1].end : 0;
        }

      public:
        View(SealKey, std::vector<Leaf> leaves) noexcept : leaves_(transfer::move(leaves)) {}
        struct Location {
            ir::MessageBatch batch;
            std::size_t index;
        };
        std::size_t size() const noexcept {
            return leaves_.empty() ? 0 : leaves_.back().end;
        }
        bool empty() const noexcept {
            return size() == 0;
        }
        std::size_t leaf_count() const noexcept {
            return leaves_.size();
        }
        // Export a detached leaf pin, never a reference to the index's storage.
        // The caller has already checked the position against this series.
        Location locate(std::size_t position) const noexcept {
            auto leaf = leaf_at(position);
            return {leaves_[leaf].batch, position - start(leaf)};
        }
        ir::Message const* operator[](std::size_t position) const noexcept {
            auto leaf = leaf_at(position);
            return &(*leaves_[leaf].batch.get())[position - start(leaf)];
        }
        ir::Message const* front() const noexcept {
            return (*this)[0];
        }
        ir::Message const* back() const noexcept {
            return (*this)[size() - 1];
        }

      private:
        // The transform borrows this sealed view only. A Series or Location
        // carries the owning pin across a publication boundary.
        struct ReadAt {
            View const* view;
            ir::Message const* operator()(std::size_t i) const noexcept {
                return (*view)[i];
            }
        };
        using Positions = std::ranges::iota_view<std::size_t, std::size_t>;
        using Rows = std::ranges::transform_view<Positions, ReadAt>;
        Rows rows_{Positions(0u, size()), ReadAt{this}};

      public:
        View(View const&) = delete;
        View& operator=(View const&) = delete;
        using Iterator = std::ranges::iterator_t<Rows const>;
        Iterator begin() const noexcept {
            return rows_.begin();
        }
        Iterator from(std::size_t first) const noexcept {
            return begin() + static_cast<std::ptrdiff_t>(std::min(first, size()));
        }
        Iterator end() const noexcept {
            return rows_.end();
        }
        auto rbegin() const noexcept {
            return std::reverse_iterator(end());
        }
        auto rend() const noexcept {
            return std::reverse_iterator(begin());
        }
    };

  private:
    using Pin = flux_foundry::lite_ptr<const View>;
    Pin value_;
    explicit MessageSeries(std::vector<Leaf> leaves)
        : value_(flux_foundry::in_place, SealKey{}, transfer::move(leaves)) {}
    static Pin seal(ir::MessageBatch batch) {
        if (!batch)
            return {};
        std::vector<Leaf> leaves;
        if (!batch->empty()) {
            auto end = batch->size();
            leaves.push_back({transfer::move(batch), end});
        }
        return Pin(flux_foundry::in_place, SealKey{}, transfer::move(leaves));
    }

  public:
    MessageSeries() noexcept = default;
    void publish(MessageSeries replacement) noexcept {
        value_.swap(replacement.value_);
    }
    explicit MessageSeries(ir::MessageBatch batch) : value_(seal(transfer::move(batch))) {}
    explicit operator bool() const noexcept {
        return bool(value_);
    }
    auto operator*() const noexcept {
        return std::ranges::subrange(value_->begin(), value_->end());
    }
    View const* view() const noexcept {
        return value_.get();
    }
    View const* operator->() const noexcept {
        return value_.get();
    }
    bool operator==(MessageSeries other) const noexcept {
        return value_ == other.value_;
    }
    [[nodiscard]] std::size_t shared_prefix(MessageSeries prior, std::size_t limit) const noexcept {
        if (!value_ || !prior.value_)
            return 0;
        limit = std::min({limit, value_->size(), prior.value_->size()});
        if (value_ == prior.value_)
            return limit;
        std::size_t common = 0;
        auto n = std::min(value_->leaves_.size(), prior.value_->leaves_.size());
        for (std::size_t i = 0; i < n && common < limit; ++i) {
            auto const* next = &value_->leaves_[i];
            auto const* old = &prior.value_->leaves_[i];
            if (next->batch != old->batch)
                break;
            common = next->end;
        }
        return std::min(common, limit);
    }
    class Builder {
        std::vector<Leaf> leaves_;
        std::size_t count_ = 0;

      public:
        void reserve(std::size_t count) {
            leaves_.reserve(count);
        }
        ir::Status append(ir::MessageBatch batch) {
            if (!batch)
                return ir::Error{ir::ErrorKind::schema, "missing history message leaf"};
            if (batch->empty())
                return {};
            constexpr auto limit =
                static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max());
            if (batch->size() > limit - count_)
                return ir::Error{ir::ErrorKind::limit, "history message extent overflow"};
            count_ += batch->size();
            leaves_.push_back({transfer::move(batch), count_});
            return {};
        }
        ir::Status append(std::vector<ir::Message> messages) {
            if (messages.empty())
                return {};
            auto sealed = ir::NativeValues::seal_messages(transfer::move(messages));
            if (std::holds_alternative<ir::Error>(sealed))
                return std::get<ir::Error>(transfer::move(sealed));
            return append(std::get<ir::MessageBatch>(transfer::move(sealed)));
        }
        // Partial boundary leaves are resealed: a new suffix must not retain a
        // retired prefix's potentially large payload through a sliced leaf.
        ir::Status append_range(MessageSeries source, std::size_t first, std::size_t last) {
            if (!source || first > last || last > source->size())
                return ir::Error{ir::ErrorKind::schema, "invalid history message range"};
            if (first == last)
                return {};
            auto const* view = source.value_.get();
            for (auto i = view->leaf_at(first); first < last; ++i) {
                auto const* leaf = &view->leaves_[i];
                auto start = view->start(i);
                auto end = std::min(last, leaf->end);
                if (first == start && end == leaf->end) {
                    if (auto error = append(leaf->batch))
                        return error;
                } else {
                    auto slice = std::span(*leaf->batch.get()).subspan(first - start, end - first);
                    std::vector<ir::Message> boundary(slice.begin(), slice.end());
                    if (auto error = append(transfer::move(boundary)))
                        return error;
                }
                first = end;
            }
            return {};
        }
        MessageSeries finish() && {
            return MessageSeries(std::exchange(leaves_, {}));
        }
    };
    [[nodiscard]] ir::Result<MessageSeries>
    append_to_prefix(std::size_t prefix, std::vector<ir::Message> additions) const {
        if (!value_ || prefix > value_->size())
            return ir::Error{ir::ErrorKind::schema, "invalid history prefix"};
        if (prefix == value_->size() && additions.empty())
            return *this;
        Builder builder;
        builder.reserve(value_->leaf_count() + !additions.empty());
        if (auto error = builder.append_range(*this, 0, prefix))
            return *error;
        if (auto error = builder.append(transfer::move(additions)))
            return *error;
        return transfer::move(builder).finish();
    }
    [[nodiscard]] ir::Result<MessageSeries> slice(std::size_t first, std::size_t last) const {
        if (value_ && first == 0 && last == value_->size())
            return *this;
        Builder builder;
        if (auto error = builder.append_range(*this, first, last))
            return *error;
        return transfer::move(builder).finish();
    }
};
static_assert(std::random_access_iterator<MessageSeries::View::Iterator>);
static_assert(std::ranges::random_access_range<MessageSeries::View>);
static_assert(std::is_nothrow_move_assignable_v<MessageSeries>);
}
