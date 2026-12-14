#pragma once
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <compare>
#include <iterator>
#include <limits>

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
            return static_cast<std::size_t>(
                std::upper_bound(leaves_.begin(), leaves_.end(), position,
                                 [](std::size_t i, Leaf const& leaf) { return i < leaf.end; }) -
                leaves_.begin());
        }
        std::size_t start(std::size_t leaf) const noexcept {
            return leaf ? leaves_[leaf - 1].end : 0;
        }

      public:
        View(SealKey, std::vector<Leaf> leaves) noexcept : leaves_(std::move(leaves)) {}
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
        ir::Message const& operator[](std::size_t position) const noexcept {
            auto leaf = leaf_at(position);
            return (*leaves_[leaf].batch)[position - start(leaf)];
        }
        ir::Message const& front() const noexcept {
            return (*this)[0];
        }
        ir::Message const& back() const noexcept {
            return (*this)[size() - 1];
        }
        class Iterator {
            View const* view_ = nullptr;
            std::size_t position_ = 0, leaf_ = 0;
            friend class View;
            Iterator(View const* view, std::size_t position) noexcept
                : view_(view), position_(position), leaf_(view->leaf_at(position)) {}

          public:
            using value_type = ir::Message;
            using difference_type = std::ptrdiff_t;
            using reference = ir::Message const&;
            using pointer = ir::Message const*;
            using iterator_concept = std::random_access_iterator_tag;
            using iterator_category = std::random_access_iterator_tag;
            Iterator() noexcept = default;
            reference operator*() const noexcept {
                return (*view_->leaves_[leaf_].batch)[position_ - view_->start(leaf_)];
            }
            pointer operator->() const noexcept {
                return std::addressof(**this);
            }
            Iterator& operator++() noexcept {
                ++position_;
                if (position_ == view_->leaves_[leaf_].end)
                    ++leaf_;
                return *this;
            }
            Iterator operator++(int) noexcept {
                auto old = *this;
                ++*this;
                return old;
            }
            Iterator& operator--() noexcept {
                if (position_ == view_->start(leaf_))
                    --leaf_;
                --position_;
                return *this;
            }
            Iterator operator--(int) noexcept {
                auto old = *this;
                --*this;
                return old;
            }
            Iterator& operator+=(difference_type n) noexcept {
                position_ = static_cast<std::size_t>(static_cast<difference_type>(position_) + n);
                leaf_ = view_->leaf_at(position_);
                return *this;
            }
            Iterator& operator-=(difference_type n) noexcept {
                return *this += -n;
            }
            friend Iterator operator+(Iterator i, difference_type n) noexcept {
                return i += n;
            }
            friend Iterator operator+(difference_type n, Iterator i) noexcept {
                return i += n;
            }
            friend Iterator operator-(Iterator i, difference_type n) noexcept {
                return i -= n;
            }
            friend difference_type operator-(Iterator a, Iterator b) noexcept {
                return static_cast<difference_type>(a.position_) -
                       static_cast<difference_type>(b.position_);
            }
            reference operator[](difference_type n) const noexcept {
                return *(*this + n);
            }
            friend bool operator==(Iterator a, Iterator b) noexcept {
                return a.view_ == b.view_ && a.position_ == b.position_;
            }
            friend auto operator<=>(Iterator a, Iterator b) noexcept {
                return a.position_ <=> b.position_;
            }
        };
        Iterator begin() const noexcept {
            return {this, 0};
        }
        Iterator end() const noexcept {
            return {this, size()};
        }
        auto rbegin() const noexcept {
            return std::reverse_iterator(end());
        }
        auto rend() const noexcept {
            return std::reverse_iterator(begin());
        }
    };

  private:
    std::shared_ptr<View const> value_;
    explicit MessageSeries(std::vector<Leaf> leaves)
        : value_(std::make_shared<View const>(SealKey{}, std::move(leaves))) {}

  public:
    MessageSeries() noexcept = default;
    // A validated contiguous IR batch may become one physical history leaf.
    // There is intentionally no reverse implicit conversion (which would copy).
    MessageSeries(ir::MessageBatch batch) {
        if (batch) {
            std::vector<Leaf> leaves;
            if (!batch->empty()) {
                auto end = batch->size();
                leaves.push_back({std::move(batch), end});
            }
            value_ = std::make_shared<View const>(SealKey{}, std::move(leaves));
        }
    }
    explicit operator bool() const noexcept {
        return bool(value_);
    }
    View const& operator*() const noexcept {
        return *value_;
    }
    View const* operator->() const noexcept {
        return value_.get();
    }
    friend bool operator==(MessageSeries const&, MessageSeries const&) = default;
    [[nodiscard]] std::size_t shared_prefix(MessageSeries const& prior,
                                            std::size_t limit) const noexcept {
        if (!value_ || !prior.value_)
            return 0;
        limit = std::min({limit, value_->size(), prior.value_->size()});
        if (*this == prior)
            return limit;
        std::size_t common = 0;
        auto n = std::min(value_->leaves_.size(), prior.value_->leaves_.size());
        for (std::size_t i = 0; i < n && common < limit; ++i) {
            auto const& next = value_->leaves_[i];
            auto const& old = prior.value_->leaves_[i];
            if (next.batch != old.batch)
                break;
            common = next.end;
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
            leaves_.push_back({std::move(batch), count_});
            return {};
        }
        ir::Status append(std::vector<ir::Message> messages) {
            if (messages.empty())
                return {};
            auto sealed = ir::NativeValues::seal_messages(std::move(messages));
            if (auto* error = std::get_if<ir::Error>(&sealed))
                return *error;
            return append(std::get<ir::MessageBatch>(std::move(sealed)));
        }
        // Partial boundary leaves are resealed: a new suffix must not retain a
        // retired prefix's potentially large payload through a sliced leaf.
        ir::Status append_range(MessageSeries const& source, std::size_t first, std::size_t last) {
            if (!source || first > last || last > source->size())
                return ir::Error{ir::ErrorKind::schema, "invalid history message range"};
            if (first == last)
                return {};
            auto const& view = *source;
            for (auto i = view.leaf_at(first); first < last; ++i) {
                auto const& leaf = view.leaves_[i];
                auto start = view.start(i);
                auto end = std::min(last, leaf.end);
                if (first == start && end == leaf.end) {
                    if (auto error = append(leaf.batch))
                        return error;
                } else {
                    std::vector<ir::Message> boundary(leaf.batch->begin() + (first - start),
                                                      leaf.batch->begin() + (end - start));
                    if (auto error = append(std::move(boundary)))
                        return error;
                }
                first = end;
            }
            return {};
        }
        MessageSeries finish() && {
            return MessageSeries(std::move(leaves_));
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
        if (auto error = builder.append(std::move(additions)))
            return *error;
        return std::move(builder).finish();
    }
    [[nodiscard]] ir::Result<MessageSeries> slice(std::size_t first, std::size_t last) const {
        if (value_ && first == 0 && last == value_->size())
            return *this;
        Builder builder;
        if (auto error = builder.append_range(*this, first, last))
            return *error;
        return std::move(builder).finish();
    }
};
static_assert(std::random_access_iterator<MessageSeries::View::Iterator>);
static_assert(std::ranges::random_access_range<MessageSeries::View>);
static_assert(std::is_nothrow_move_assignable_v<MessageSeries>);
}
