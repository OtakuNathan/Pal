#pragma once
#include <pal_native/closed_receipt.hpp>
#include <pal_native/interop/posix/loader/credit.hpp>

namespace pal::native_v1::model::closed_receipt {
enum class Boundary { turn, tool_round };
// A receipt owns its source batch and the exact sealed run. No external
// offsets, text or substitute message batch enter the fast capture path.
struct Encoded {
    ir::MessageBatch source;
    http::UploadChunk pin;
    std::vector<std::size_t> ends;
    std::vector<std::size_t> message_ends;
};

using Capture = std::variant<Encoded, Refusal>;
class Encoder {
    std::optional<interop::Library> library_;
    std::optional<Image> image_;
    struct Storage {
        std::optional<std::vector<std::size_t>> ends;
        std::optional<http::UploadChunk> pin;
        bool duplicate = false;
        http::UploadChunk seal(std::string bytes) {
            return http::Pool::seal_upload_chunk(transfer::move(bytes));
        }
        void closed_run(http::UploadChunk sealed, std::vector<std::size_t> offsets) {
            if (pin) {
                duplicate = true;
                return;
            }
            pin.emplace(transfer::move(sealed));
            ends.emplace(transfer::move(offsets));
        }
    };

  public:
    Encoder() noexcept = default;
    Encoder(Encoder const&) = delete;
    Encoder(Encoder&&) = delete;
    Encoder& operator=(Encoder const&) = delete;
    Encoder& operator=(Encoder&&) = delete;
    // The package owner supplies the exact resolved image. This owner retains
    // its own loader credit; neither a pin nor an index refers into the DSO.
    [[nodiscard]] bool bind(char const* path, std::string_view expected, Layout layout,
                            Boundary boundary) noexcept {
        if (!path || library_)
            return false;
        interop::Library candidate(path, RTLD_NOW | RTLD_LOCAL);
        if (!candidate)
            return false;
        auto entry =
            candidate.entry<Entry>(boundary == Boundary::turn ? "pal_model_closed_receipt_v1"
                                                              : "pal_model_round_receipt_v1");
        auto* descriptor = entry ? entry() : nullptr;
        if (!descriptor || descriptor->version != abi || descriptor->size != sizeof(Image) ||
            !descriptor->shape || expected != descriptor->shape || descriptor->layout != layout ||
            !descriptor->encode)
            return false;
        library_.emplace(transfer::move(candidate));
        image_.emplace(*descriptor);
        return true;
    }
    [[nodiscard]] bool close() noexcept {
        image_.reset();
        if (!library_)
            return true;
        bool ok = library_->close();
        library_.reset();
        return ok;
    }
    [[nodiscard]] Capture encode(ir::MessageBatch source, std::size_t previous_items) const {
        if (!image_ || !source)
            return Refusal::unsupported;
        auto storage = flux_foundry::make_lite_ptr<Storage>();
        auto result = image_->encode(source, previous_items, IoPort<WireStorage>(storage));
        if (auto* reason = std::get_if<Refusal>(&result))
            return *reason;
        auto run = std::get<Run>(transfer::move(result));
        if (storage->duplicate || !storage->pin || !*storage->pin || !storage->ends ||
            run.message_ends.empty() || source->size() != run.message_ends.size() ||
            storage->ends->size() != run.message_ends.back())
            return Refusal::freeze;
        return Encoded{transfer::move(source), *std::exchange(storage->pin, std::nullopt),
                       *std::exchange(storage->ends, std::nullopt),
                       transfer::move(run).message_ends};
    }
};
}
