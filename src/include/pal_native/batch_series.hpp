#pragma once
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::ir {
// A detached, immutable sequence of exact sealed batches. It retains the
// history selection, not the table or its publication authority.
class BatchSeries {
    std::shared_ptr<const std::vector<MessageBatch>> batches_;
    explicit BatchSeries(std::vector<MessageBatch> batches)
        : batches_(std::make_shared<const std::vector<MessageBatch>>(std::move(batches))) {}

  public:
    class Identity {
        std::weak_ptr<const std::vector<MessageBatch>> owner_;
        friend class BatchSeries;
        explicit Identity(BatchSeries const& source) : owner_(source.batches_) {}

      public:
        bool matches(BatchSeries const& source) const noexcept {
            return bool(source) && !owner_.owner_before(source.batches_) &&
                   !source.batches_.owner_before(owner_);
        }
    };
    BatchSeries() noexcept = default;
    Identity identity() const noexcept {
        return Identity(*this);
    }
    [[nodiscard]] static std::optional<BatchSeries> seal(std::vector<MessageBatch> batches) {
        for (auto const& batch : batches)
            if (!batch)
                return {};
        return BatchSeries(std::move(batches));
    }
    explicit operator bool() const noexcept {
        return bool(batches_);
    }
    std::size_t size() const noexcept {
        return batches_ ? batches_->size() : 0;
    }
    // Synchronous, owner-local access; no reference crosses an owner boundary.
    MessageBatch const& local(std::size_t i) const noexcept {
        return (*batches_)[i];
    }
    friend bool operator==(BatchSeries const&, BatchSeries const&) = default;
};

// Leading batches may differ between the raw budget and sanitized wire
// projections. The immutable settled suffix has identical ownership.
class StableBatchList {
    std::vector<MessageBatch> leading_;
    BatchSeries series_;

  public:
    class Identity {
        std::vector<MessageBatch::Identity> leading_;
        BatchSeries::Identity series_;
        friend class StableBatchList;
        explicit Identity(StableBatchList const& source) : series_(source.series_.identity()) {
            leading_.reserve(source.leading_.size());
            for (auto const& batch : source.leading_)
                leading_.push_back(batch.identity());
        }

      public:
        bool matches(StableBatchList const& source) const noexcept {
            if (!series_.matches(source.series_) || source.leading_.size() != leading_.size())
                return false;
            for (std::size_t i = 0; i < leading_.size(); ++i)
                if (!leading_[i].matches(source.leading_[i]))
                    return false;
            return true;
        }
    };
    StableBatchList() = default;
    std::optional<Identity> identity() const {
        if (!series_)
            return {};
        return Identity(*this);
    }
    bool has_series() const noexcept {
        return bool(series_);
    }
    bool matches_series(BatchSeries expected) const noexcept {
        return series_ == expected;
    }
    // Replace only the exact observed settled component. The fixed leading
    // pins retain their original ownership and identity.
    bool replace_series(BatchSeries expected, BatchSeries replacement) noexcept {
        if (!replacement || !matches_series(std::move(expected)))
            return false;
        series_ = std::move(replacement);
        return true;
    }
    StableBatchList(std::initializer_list<MessageBatch> leading) : leading_(leading) {}
    StableBatchList(std::vector<MessageBatch> leading, BatchSeries series = {})
        : leading_(std::move(leading)), series_(std::move(series)) {}
    std::size_t size() const noexcept {
        return leading_.size() + series_.size();
    }
    bool empty() const noexcept {
        return size() == 0;
    }
    void prepend(MessageBatch batch) {
        leading_.insert(leading_.begin(), std::move(batch));
    }
    void append_leading(MessageBatch batch) {
        leading_.push_back(std::move(batch));
    }
    bool valid() const noexcept {
        for (auto const& batch : leading_)
            if (!batch)
                return false;
        return true; // sealed series cannot contain missing batches
    }
    MessageBatch const& operator[](std::size_t i) const noexcept {
        return i < leading_.size() ? leading_[i] : series_.local(i - leading_.size());
    }
    bool same_seals(StableBatchList const& other) const noexcept {
        return series_ == other.series_ && leading_ == other.leading_;
    }
    bool prefix_of(StableBatchList const& other) const noexcept {
        if (same_seals(other))
            return true;
        if (size() > other.size())
            return false;
        for (std::size_t i = 0; i < size(); ++i)
            if ((*this)[i] != other[i])
                return false;
        return true;
    }
};
}
