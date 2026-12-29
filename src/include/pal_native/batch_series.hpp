#pragma once
#include "transfer.hpp"
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::ir {
// A detached, immutable sequence of exact sealed batches. It retains the
// history selection, not the table or its publication authority.
class BatchSeries {
    using Pin = Ref<std::vector<MessageBatch>>;
    Pin batches_;
    explicit BatchSeries(std::vector<MessageBatch> batches)
        : batches_(std::in_place, transfer::move(batches)) {}

  public:
    class Identity {
        Pin::Identity owner_;
        friend class BatchSeries;
        explicit Identity(Pin::Identity id) : owner_(transfer::move(id)) {}

      public:
        bool matches(BatchSeries source) const noexcept {
            return bool(source) && owner_.matches(transfer::move(source).batches_);
        }
    };
    BatchSeries() noexcept = default;

    Identity identity() const noexcept {
        return Identity(batches_.identity());
    }
    [[nodiscard]] static std::optional<BatchSeries> seal(std::vector<MessageBatch> batches) {
        for (auto batch : batches)
            if (!batch)
                return {};
        return BatchSeries(transfer::move(batches));
    }
    explicit operator bool() const noexcept {
        return bool(batches_);
    }
    std::size_t size() const noexcept {
        return batches_ ? batches_->size() : 0;
    }
    // Synchronous, owner-local access; no reference crosses an owner boundary.
    MessageBatch local(std::size_t i) const noexcept {
        return (*batches_.get())[i];
    }
    friend bool operator==(BatchSeries, BatchSeries) = default;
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
        explicit Identity(StableBatchList const* source) : series_(source->series_.identity()) {
            leading_.reserve(source->leading_.size());
            for (std::size_t i = 0; i < source->leading_.size(); ++i)
                leading_.push_back(source->leading_[i].identity());
        }

      public:
        bool matches(StableBatchList const* source) const noexcept {
            if (!series_.matches(source->series_) || source->leading_.size() != leading_.size())
                return false;
            for (std::size_t i = 0; i < leading_.size(); ++i)
                if (!leading_[i].matches(source->leading_[i]))
                    return false;
            return true;
        }
    };
    StableBatchList() = default;
    std::optional<Identity> identity() const {
        if (!series_)
            return {};
        return Identity(this);
    }
    bool has_series() const noexcept {
        return bool(series_);
    }
    bool matches_series(BatchSeries expected) const noexcept {
        return series_ == expected;
    }
    // Replace only the exact observed settled component. The fixed leading
    // pins retain their original ownership and identity.
    std::optional<BatchSeries> replace_series(BatchSeries expected,
                                              BatchSeries replacement) noexcept {
        if (!replacement || !matches_series(transfer::move(expected)))
            return {};
        return std::exchange(series_, transfer::move(replacement));
    }
    explicit StableBatchList(std::initializer_list<MessageBatch> leading) : leading_(leading) {}
    explicit StableBatchList(std::vector<MessageBatch> leading, BatchSeries series)
        : leading_(transfer::move(leading)), series_(transfer::move(series)) {}
    explicit StableBatchList(std::vector<MessageBatch> leading)
        : StableBatchList(transfer::move(leading), {}) {}

    std::size_t size() const noexcept {
        return leading_.size() + series_.size();
    }
    bool empty() const noexcept {
        return size() == 0;
    }
    void prepend(MessageBatch batch) {
        leading_.insert(leading_.begin(), transfer::move(batch));
    }
    void append_leading(MessageBatch batch) {
        leading_.push_back(transfer::move(batch));
    }
    bool valid() const noexcept {
        for (auto batch : leading_)
            if (!batch)
                return false;
        return true; // sealed series cannot contain missing batches
    }
    MessageBatch operator[](std::size_t i) const noexcept {
        return i < leading_.size() ? leading_[i] : series_.local(i - leading_.size());
    }
    bool same_seals(StableBatchList const* other) const noexcept {
        return series_ == other->series_ && leading_ == other->leading_;
    }
    bool prefix_of(StableBatchList const* other) const noexcept {
        if (same_seals(other))
            return true;
        if (size() > other->size())
            return false;
        for (std::size_t i = 0; i < size(); ++i)
            if ((*this)[i] != (*other)[i])
                return false;
        return true;
    }
};
}
