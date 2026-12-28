#include "live_session.hpp"
#include "../kernel/foreground.hpp"
#include "turn_guard_binding.hpp"
#include "../kernel/channel_preview.hpp"
#include "../kernel/round_resource.hpp"
#include "history_cut_binding.hpp"
#include "execution_dispatch_binding.hpp"
#include "execution_catalog_binding.hpp"
#include "../control/command_lexer.hpp"
#include "../control/human_command_protocol.hpp"
#include "../control/route_scope.hpp"
#include "control_routes_binding.hpp"
#include "channel_hub_binding.hpp"
#include "channel_buffer_binding.hpp"
#include "../channel/user_route.hpp"
#include "../kernel/module_roster.hpp"
#include "../history/l3_directory.hpp"
#include "../history/memory_fence.hpp"
#include "../history/catalogue_init.hpp"
#include "../history/catalogue_metadata.hpp"
#include "../history/memory_swap_store.hpp"
#include "../history/memory_swap_precommit.hpp"
#include "../history/memory_swap_publication.hpp"
#include "../history/generation_import.hpp"
#include "../history/generation_data.hpp"
#include "../history/generation_seal.hpp"
#include "../history/generation_reindex.hpp"
#include "../history/embedding_configuration.hpp"
#include "../history/embedding_journal.hpp"
#include "../history/embedding_start.hpp"
#include "../history/revision_archive.hpp"
#include "../history/generation_retention.hpp"
#include "../history/generation_fence.hpp"
#include "../kernel/port_roster.hpp"
#include "../kernel/module_publication.hpp"
#include "../kernel/module_lifecycle.hpp"
#include "pending_control_binding.hpp"
#include "owner_event_refs_binding.hpp"
#include "model_selection_commit_binding.hpp"
#include "../identity/projection.hpp"
#include "identity_repository_binding.hpp"
#include "plugin_data_binding.hpp"
#include "channel_data_binding.hpp"
#include "checklist_binding.hpp"
#include "pal_native/runtime_config.hpp"
#include "../security/archive_redaction.hpp"
#include "pal_native/resident_manifest.hpp"
#include "../persistence/snapshot_transaction.hpp"
#include "pal_native/memory_checkpoint_metadata.hpp"
#include "pal_native/archive_plan.hpp"
#include "pal_native/archive_range.hpp"
#include "pal_native/archive_outbox.hpp"
#include "pal_native/reply_stream.hpp"
#include "../prompt/layout.hpp"
#include "../prompt/fragment_registry.hpp"
#include "../prompt/render.hpp"
#include "../prompt/user_text.hpp"
#include "../prompt/surface.hpp"
#include "execution_rank_binding.hpp"
#include "execution_gate_binding.hpp"
#include "execution_result_binding.hpp"
#include "execution_output_binding.hpp"
#include "persistence_binding.hpp"
#ifdef PAL_NATIVE_MODEL_SERVICE
#include "model_host_binding.hpp"
#include "role_model_read_binding.hpp"
#include "role_endpoint_view_binding.hpp"
#include "role_settings_binding.hpp"
#include "role_semantic_binding.hpp"
#include "role_semantic_aux_binding.hpp"
#include "manager_replay_binding.hpp"
#include "../model/role_replay_proof.hpp"
#include "../model/role_model_identity.hpp"
#include "../model/role_endpoint_admission.hpp"
#include "../model/replay_catalogue.hpp"
#include "../model/catalogue_facts.hpp"
#include "../model/mount_options.hpp"
#include "../model/role_request_admission.hpp"
#include "../model/role_semantic_metadata.hpp"
#endif
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
#include "history_table_binding.hpp"
#include "../history/compact_checkpoint.hpp"
#include "review_store_binding.hpp"
#include "review_state_binding.hpp"
#include "memory_recall_binding.hpp"
#include "role_checkpoint_auth_binding.hpp"
#include "role_checkpoint_replay_binding.hpp"
#include "role_memory_source_binding.hpp"
#include "role_recall_ledger_binding.hpp"
#include "artifact_read_binding.hpp"
#include "artifact_write_binding.hpp"
#endif
#include <Python.h>
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
bool portal::pal_live::stamp_printable(std::uint32_t scalar) noexcept {
    return Py_UNICODE_ISPRINTABLE(scalar);
}
#endif
bool portal::pal_live::catalog_word_alnum(std::uint32_t scalar) noexcept {
    return Py_UNICODE_ISALNUM(scalar);
}
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
#include "pal_native/wire_diagnostics.hpp"
#include "tool_value.hpp"
#include "../model/replay_guard.hpp"
#endif

// Portal's generated native class namespace is nested in portal. Keep that
// adapter detail out of the actual transport and resident contracts.
namespace portal::pal_live {
using ::pal::native_v1::history::InterjectionMember;
using ::pal::native_v1::history::RegisteredBody;
#ifdef PAL_NATIVE_MODEL_SERVICE
inline std::string read_compact_output(::pal::native_v1::model::replay::CompactOutputPin pin) {
    return pin.value->dump();
}
#endif
struct PinnedBody {
    RegisteredBody value;
};
struct BodyRead {
    RegisteredBody value;
};
// Allocate the detached value before any FF offer can transfer the input.
inline PinnedBody pin_interjection_body(std::string event_id, InterjectionMember input) {
    return {RegisteredBody(flux_foundry::in_place, ::pal::native_v1::history::RegisteredIngress{
                                                       std::move(event_id), std::move(input)})};
}
inline BodyRead read_interjection_body(RegisteredBody body) {
    return {std::move(body)};
}
class ChannelPreview : public ::pal::native_v1::presentation::ChannelPreview {
  public:
    using ::pal::native_v1::presentation::ChannelPreview::ChannelPreview;
};
class RoundResource : public ::pal::native_v1::RoundResource {
  public:
    using ::pal::native_v1::RoundResource::RoundResource;
};
class IdentityProjection : public ::pal::native_v1::identity::ProjectionOwner {
  public:
    using ::pal::native_v1::identity::ProjectionOwner::ProjectionOwner;
};
class ReplyStream : public ::pal::native_v1::persistence::reply_stream::Owner {
  public:
    using ::pal::native_v1::persistence::reply_stream::Owner::Owner;
};
class ResidentManifest : public ::pal::native_v1::persistence::manifest::Owner {
  public:
    using ::pal::native_v1::persistence::manifest::Owner::Owner;
};
class ResidentSnapshotTransaction
    : public ::pal::native_v1::persistence::snapshot_transaction::Transaction {
  public:
    using ::pal::native_v1::persistence::snapshot_transaction::Transaction::Transaction;
};
class ModuleRoster {
    using Value = ::pal::native_v1::kernel::SerializedModuleRoster;
    using Code = ::pal::native_v1::kernel::ModuleCode;
    using Receipt = ::pal::native_v1::kernel::ModuleReceipt;
    using View = ::pal::native_v1::kernel::ModuleView;
    // Only the owning interpreter's serialized Portal adapter may touch this
    // shared access token. The independent resident roster remains affine.
    const std::int64_t interpreter_ =
        PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get()));
    const bool valid_;
    Value value_;
    lease::access::exclusive_access<Value, lease::access::shared> access_;
    bool caller() const noexcept {
#ifdef Py_GIL_DISABLED
        return false;
#else
        return PyGILState_Check() &&
               PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get())) ==
                   interpreter_;
#endif
    }

  public:
    explicit ModuleRoster(unsigned version)
        : valid_(version == 1), access_(lease::access::make_rw<lease::access::shared>(value_)) {}
    Receipt claim(::pal::native_v1::kernel::ModuleClaim value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.claim(std::move(value));
        });
    }
    Receipt release(::pal::native_v1::kernel::ModuleRelease value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.release(std::move(value));
        });
    }
    ::pal::native_v1::kernel::ModuleWorkReceipt
    background(::pal::native_v1::kernel::ModuleWorkCommand value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value](Value& owner) { return owner.background(value); });
    }
    Receipt lookup(std::string id) const {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read([id = std::move(id)](Value const& owner) { return owner.lookup(id); });
    }
    View read() const {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read([](Value const& owner) { return owner.read(); });
    }
};
class L3Directory {
    using Value = ::pal::native_v1::memory::SerializedL3Directory;
    using Code = ::pal::native_v1::kernel::ModuleCode;
    using Receipt = ::pal::native_v1::kernel::ModuleReceipt;
    using View = ::pal::native_v1::kernel::ModuleView;
    // Only the owning interpreter's serialized Portal adapter may touch this
    // shared access token. The independent resident roster remains affine.
    const std::int64_t interpreter_ =
        PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get()));
    const bool valid_;
    Value value_;
    lease::access::exclusive_access<Value, lease::access::shared> access_;
    bool caller() const noexcept {
#ifdef Py_GIL_DISABLED
        return false;
#else
        return PyGILState_Check() &&
               PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get())) ==
                   interpreter_;
#endif
    }

  public:
    explicit L3Directory(unsigned version)
        : valid_(version == 2), access_(lease::access::make_rw<lease::access::shared>(value_)) {}
    Receipt claim(::pal::native_v1::kernel::ModuleClaim value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.claim(std::move(value));
        });
    }
    Receipt release(::pal::native_v1::kernel::ModuleRelease value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.release(std::move(value));
        });
    }
    Receipt validate(std::string id) const {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read([id = std::move(id)](Value const& owner) { return owner.validate(id); });
    }
    ::pal::native_v1::memory::ProviderSelectionReceipt selection() const {
        if (!caller())
            return {Code::foreign_owner, {}};
        if (!valid_)
            return {Code::invalid, {}};
        auto access = access_.borrow_ro();
        return access.read([](Value const& owner) { return owner.selection(); });
    }
    ::pal::native_v1::memory::ProviderSelectionReceipt
    adopt(::pal::native_v1::memory::ProviderSelection value) {
        if (!caller())
            return {Code::foreign_owner, {}};
        if (!valid_)
            return {Code::invalid, {}};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.adopt(std::move(value));
        });
    }
    ::pal::native_v1::memory::GenerationDecision
    committed(::pal::native_v1::memory::CommittedGenerationFacts value) const {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read([value = std::move(value)](Value const& owner) mutable {
            return owner.committed(std::move(value));
        });
    }
    ::pal::native_v1::memory::GenerationDecision
    bound(::pal::native_v1::memory::BoundGenerationFacts value) const {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read([value = std::move(value)](Value const& owner) mutable {
            return owner.bound(std::move(value));
        });
    }
    ::pal::native_v1::memory::BindingReceipt binding() const {
        using Code = ::pal::native_v1::memory::BindingCode;
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read([](Value const& owner) { return owner.binding(); });
    }
    ::pal::native_v1::memory::BindingReceipt
    begin_binding(::pal::native_v1::memory::BindingBegin value) {
        using Code = ::pal::native_v1::memory::BindingCode;
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.begin_binding(std::move(value));
        });
    }
    ::pal::native_v1::memory::BindingReceipt
    settle_binding(::pal::native_v1::memory::BindingSettlement value) {
        using Code = ::pal::native_v1::memory::BindingCode;
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.settle_binding(std::move(value));
        });
    }
    Receipt lookup(std::string id) const {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read([id = std::move(id)](Value const& owner) { return owner.lookup(id); });
    }
    View read() const {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read([](Value const& owner) { return owner.read(); });
    }
};
class L3CatalogIdentity {
    using Value = ::pal::native_v1::memory::SerializedL3CatalogIdentity;
    using Code = ::pal::native_v1::memory::CatalogCode;
    const std::int64_t interpreter_ =
        PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get()));
    const bool valid_;
    Value value_;
    lease::access::exclusive_access<Value, lease::access::shared> access_;
    bool caller() const noexcept {
#ifdef Py_GIL_DISABLED
        return false;
#else
        return PyGILState_Check() &&
               PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get())) ==
                   interpreter_;
#endif
    }

  public:
    explicit L3CatalogIdentity(unsigned version)
        : valid_(version == 1), access_(lease::access::make_rw<lease::access::shared>(value_)) {}
    ::pal::native_v1::memory::CatalogReceipt observe(::pal::native_v1::memory::CatalogPath value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.observe(std::move(value));
        });
    }
};
class PortRoster {
    using Value = ::pal::native_v1::kernel::SerializedPortRoster;
    using Code = ::pal::native_v1::kernel::PortCode;
    using Lookup = ::pal::native_v1::kernel::PortLookup;
    using Receipt = ::pal::native_v1::kernel::PortReceipt;
    using View = ::pal::native_v1::kernel::PortView;
    const std::int64_t interpreter_ =
        PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get()));
    const bool valid_;
    Value value_;
    lease::access::exclusive_access<Value, lease::access::shared> access_;
    bool caller() const noexcept {
#ifdef Py_GIL_DISABLED
        return false;
#else
        return PyGILState_Check() &&
               PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get())) ==
                   interpreter_;
#endif
    }

  public:
    explicit PortRoster(unsigned version)
        : valid_(version == 1), access_(lease::access::make_rw<lease::access::shared>(value_)) {}
    Lookup declare(::pal::native_v1::kernel::PortBinding value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.declare(std::move(value));
        });
    }
    Receipt publish(::pal::native_v1::kernel::PortBatch value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.publish(std::move(value));
        });
    }
    Receipt withdraw(::pal::native_v1::kernel::PortBatch value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.withdraw(std::move(value));
        });
    }
    Lookup lookup(std::string name) const {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read(
            [name = std::move(name)](Value const& owner) { return owner.lookup(name); });
    }
    View read() const {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read([](Value const& owner) { return owner.read(); });
    }
};
class ModulePublication {
    using Value = ::pal::native_v1::kernel::publication::SerializedOwner;
    using Code = ::pal::native_v1::kernel::publication::Code;
    using Plan = ::pal::native_v1::kernel::publication::Plan;
    using View = ::pal::native_v1::kernel::publication::View;
    const std::int64_t interpreter_ =
        PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get()));
    const bool valid_;
    Value value_;
    lease::access::exclusive_access<Value, lease::access::shared> access_;
    bool caller() const noexcept {
#ifdef Py_GIL_DISABLED
        return false;
#else
        return PyGILState_Check() &&
               PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get())) ==
                   interpreter_;
#endif
    }

  public:
    explicit ModulePublication(unsigned version)
        : valid_(version == 1), access_(lease::access::make_rw<lease::access::shared>(value_)) {}
    Plan begin(::pal::native_v1::kernel::publication::Request value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.begin(std::move(value));
        });
    }
    Plan settle(::pal::native_v1::kernel::publication::Settlement value) {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.settle(std::move(value));
        });
    }
    View read() const {
        if (!caller())
            return {Code::foreign_owner};
        if (!valid_)
            return {Code::invalid};
        auto access = access_.borrow_ro();
        return access.read([](Value const& owner) { return owner.read(); });
    }
};
class ModuleLifecycleDirectory {
    using Value = ::pal::native_v1::kernel::lifecycle::SerializedDirectory;
    using Code = ::pal::native_v1::kernel::lifecycle::Code;
    using Route = ::pal::native_v1::kernel::lifecycle::Route;
    using Call = ::pal::native_v1::kernel::lifecycle::Call;
    using View = ::pal::native_v1::kernel::lifecycle::View;
    const std::int64_t interpreter_ =
        PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get()));
    const bool valid_;
    Value value_;
    lease::access::exclusive_access<Value, lease::access::shared> access_;
    bool caller() const noexcept {
#ifdef Py_GIL_DISABLED
        return false;
#else
        return PyGILState_Check() &&
               PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get())) ==
                   interpreter_;
#endif
    }
    Code admission() const noexcept {
        return !caller() ? Code::foreign_owner : !valid_ ? Code::invalid : Code::ok;
    }

  public:
    explicit ModuleLifecycleDirectory(unsigned version)
        : valid_(version == 1), access_(lease::access::make_rw<lease::access::shared>(value_)) {}
    unsigned register_owner(::pal::native_v1::kernel::lifecycle::OwnerBinding value) {
        auto code = admission();
        if (code == Code::ok)
            code = access_.write([value = std::move(value)](Value& owner) mutable {
                return owner.register_owner(std::move(value));
            });
        return static_cast<unsigned>(code);
    }
    unsigned bind(::pal::native_v1::kernel::lifecycle::ModuleBinding value) {
        auto code = admission();
        if (code == Code::ok)
            code = access_.write([value = std::move(value)](Value& owner) mutable {
                return owner.bind(std::move(value));
            });
        return static_cast<unsigned>(code);
    }
    Route resolve(std::string name) const {
        if (auto code = admission(); code != Code::ok)
            return {code};
        auto access = access_.borrow_ro();
        return access.read(
            [name = std::move(name)](Value const& owner) { return owner.resolve(name); });
    }
    Route begin(::pal::native_v1::kernel::lifecycle::Request value) {
        if (auto code = admission(); code != Code::ok)
            return {code};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.begin(std::move(value));
        });
    }
    Call select(::pal::native_v1::kernel::lifecycle::Resolution value) {
        if (auto code = admission(); code != Code::ok)
            return {code};
        return access_.write([value = std::move(value)](Value& owner) mutable {
            return owner.select(std::move(value));
        });
    }
    unsigned settle(::pal::native_v1::kernel::lifecycle::Receipt value) {
        auto code = admission();
        if (code == Code::ok)
            code = access_.write([value = std::move(value)](Value& owner) mutable {
                return owner.settle(std::move(value));
            });
        return static_cast<unsigned>(code);
    }
    unsigned abandon(::pal::native_v1::kernel::lifecycle::Ticket value) {
        auto code = admission();
        if (code == Code::ok)
            code = access_.write([value](Value& owner) { return owner.abandon(value); });
        return static_cast<unsigned>(code);
    }
    View read() const {
        if (auto code = admission(); code != Code::ok)
            return {code};
        auto access = access_.borrow_ro();
        return access.read([](Value const& owner) { return owner.read(); });
    }
};
class PromptFragmentRegistry {
    using Value = ::pal::native_v1::prompt::fragments::SerializedAdapterRegistry;
    using Mutation = ::pal::native_v1::prompt::fragments::MutationReceipt;
    using View = ::pal::native_v1::prompt::fragments::View;
    using Code = ::pal::native_v1::prompt::fragments::Code;
    // Existing plugin teardown runs on a Python worker after quiescence.
    // All adapter commands keep the owning interpreter's GIL; an explicitly
    // shared Lease expresses the cross-thread access mode. No native lane,
    // escaping borrow, or asynchronous callback may touch this value.
    const std::int64_t interpreter_ =
        PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get()));
    Value value_;
    lease::access::exclusive_access<Value, lease::access::shared> access_;
    bool caller() const noexcept {
#ifdef Py_GIL_DISABLED
        return false;
#else
        return PyGILState_Check() &&
               PyInterpreterState_GetID(PyThreadState_GetInterpreter(PyThreadState_Get())) ==
                   interpreter_;
#endif
    }

  public:
    explicit PromptFragmentRegistry(unsigned version)
        : value_(version), access_(lease::access::make_rw<lease::access::shared>(value_)) {}
    Mutation insert(std::string provider, std::string module) noexcept {
        if (!caller())
            return {Code::wrong_owner};
        return access_.write(
            [provider = std::move(provider), module = std::move(module)](Value& value) mutable {
                return value.insert(std::move(provider), std::move(module));
            });
    }
    Mutation remove(std::string provider) noexcept {
        if (!caller())
            return {Code::wrong_owner};
        return access_.write([provider = std::move(provider)](Value& value) mutable {
            return value.remove(std::move(provider));
        });
    }
    Mutation remove_module(std::string module) noexcept {
        if (!caller())
            return {Code::wrong_owner};
        return access_.write([module = std::move(module)](Value& value) mutable {
            return value.remove_module(std::move(module));
        });
    }
    View read() const noexcept {
        if (!caller())
            return {Code::wrong_owner};
        auto access = access_.borrow_ro();
        return access.read([](Value const& value) { return value.read(); });
    }
};
class PromptLayout {
    const ::pal::native_v1::prompt::Layout layout_;

  public:
    explicit PromptLayout(unsigned version) : layout_(version) {}
    ::pal::native_v1::prompt::Plan compile(::pal::native_v1::prompt::Manifest manifest) const {
        return layout_.compile(std::move(manifest));
    }
    ::pal::native_v1::prompt::SurfacePlan
    plan_surface(::pal::native_v1::prompt::SurfaceManifest manifest) const {
        return ::pal::native_v1::prompt::plan_surface(std::move(manifest));
    }
    ::pal::native_v1::prompt::CompiledSurface
    compile_surface(::pal::native_v1::prompt::SurfaceCompileInput input) const {
        return ::pal::native_v1::prompt::compile_surface(layout_, std::move(input));
    }
    ::pal::native_v1::prompt::CompiledL1Surface
    compile_l1_surface(::pal::native_v1::prompt::L1SurfaceCompileInput input) const {
        return ::pal::native_v1::prompt::compile_l1_surface(layout_, std::move(input));
    }
    ::pal::native_v1::prompt::RenderGroups
    group(::pal::native_v1::prompt::RenderBlocks blocks) const {
        return ::pal::native_v1::prompt::group_blocks(std::move(blocks));
    }
    ::pal::native_v1::prompt::Rendered render(::pal::native_v1::prompt::RenderGroups groups) const {
        return ::pal::native_v1::prompt::render_groups(std::move(groups));
    }
    std::string render_reminder(std::string body, std::string priority) const {
        return ::pal::native_v1::prompt::render_runtime_reminder(std::move(body),
                                                                 std::move(priority));
    }
    ::pal::native_v1::prompt::ContextTextResult
    render_context_text(::pal::native_v1::prompt::ContextText input) const {
        return ::pal::native_v1::prompt::render_context_text(std::move(input));
    }
    ::pal::native_v1::prompt::UserTextResult
    normalize_user_text(::pal::native_v1::prompt::UserTextInput input) const {
        return ::pal::native_v1::prompt::normalize_user_text(std::move(input));
    }
};
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
class CompactCheckpoint {
    const unsigned version_;

  public:
    explicit CompactCheckpoint(unsigned version) : version_(version) {}
    ::pal::native_v1::history::checkpoint::Validated validate(std::string raw, std::string policy,
                                                              std::string kind, bool candidates,
                                                              std::string references) const {
        if (version_ != 1)
            return ::pal::native_v1::history::checkpoint::refused(
                "unsupported checkpoint contract version",
                ::pal::native_v1::history::checkpoint::Code::capture);
        return ::pal::native_v1::history::checkpoint::validate(
            std::move(raw), std::move(policy), std::move(kind), candidates, std::move(references));
    }
};
class MemoryCandidateNormalizer {
    const bool valid_;

  public:
    explicit MemoryCandidateNormalizer(unsigned version) : valid_(version == 1) {}
    ::pal::native_v1::memory::proposal::Receipt normalize(std::string raw, bool capped,
                                                          unsigned limit) const {
        if (!valid_)
            return {::pal::native_v1::memory::proposal::Code::invalid_version};
        return ::pal::native_v1::memory::proposal::normalize_json(std::move(raw), capped, limit);
    }
};

#endif
struct WithoutGil {
    PyThreadState* state = PyEval_SaveThread();
    ~WithoutGil() {
        PyEval_RestoreThread(state);
    }
    WithoutGil() = default;
    WithoutGil(WithoutGil const&) = delete;
};
::pal::native_v1::memory::metadata::Receipt query_memory_catalogue(std::string root, unsigned kind,
                                                                   std::string generation) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::metadata::query(std::move(root), kind, std::move(generation));
}
::pal::native_v1::memory::metadata::Receipt claim_memory_generation_profile(std::string root,
                                                                            std::string generation,
                                                                            std::string provider,
                                                                            std::string profile) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::metadata::claim(std::move(root), std::move(generation),
                                                     std::move(provider), std::move(profile));
}
::pal::native_v1::memory::swap::Receipt memory_swap_store(std::string root, unsigned op,
                                                          std::string payload, std::string stamp,
                                                          unsigned event, unsigned facts) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::swap::run(std::move(root), op, std::move(payload),
                                               std::move(stamp), event, facts);
}
::pal::native_v1::memory::precommit::Receipt
memory_swap_precommit(std::string root, unsigned action, std::string id, std::string source,
                      std::string candidate, std::string stamp) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::precommit::run(
        std::move(root), static_cast<::pal::native_v1::memory::precommit::Action>(action),
        std::move(id), std::move(source), std::move(candidate), std::move(stamp));
}
int memory_swap_policy(unsigned operation, unsigned phase, unsigned mask) {
    return ::pal::native_v1::memory::swap::policy(operation, phase, mask);
}
::pal::native_v1::memory::catalogue::Receipt initialize_memory_catalogue(std::string root) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::catalogue::initialize(std::move(root));
}
::pal::native_v1::memory::data::Receipt
memory_generation_data(std::string root, unsigned op, std::string source, std::string candidate,
                       ::pal::native_v1::memory::data::Cursor after, std::string stamp) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::data::run(std::move(root), op, std::move(source),
                                               std::move(candidate), after.value, std::move(stamp));
}
class EmbeddingMigration {
    std::string root_;

  public:
    explicit EmbeddingMigration(std::string root) : root_(std::move(root)) {}
    template <class Callback>
    ::pal::native_v1::memory::embedding_resume::Receipt resume(unsigned batch, Callback& callback);
    template <class Callback>
    ::pal::native_v1::memory::embedding_resume::Receipt migrate(std::string file, unsigned batch,
                                                                Callback& callback);
    template <class Callback>
    ::pal::native_v1::memory::embedding_resume::Receipt upgrade(std::string file, bool remote_only,
                                                                Callback& callback);
};
::pal::native_v1::memory::embedding_journal::Receipt
embedding_journal(std::string root, unsigned operation, std::string expected, std::string record) {
    WithoutGil unlock;
    using namespace ::pal::native_v1::memory::embedding_journal;
    return run(std::move(root), static_cast<Operation>(operation), std::move(expected),
               std::move(record));
}
::pal::native_v1::memory::embedding_configuration::Receipt
embedding_configuration(std::string root, std::string patch, std::string before,
                        std::string target) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::embedding_configuration::run(
        std::move(root), std::move(patch), std::move(before),
        target.empty() ? std::nullopt : std::optional<std::string>(std::move(target)));
}
::pal::native_v1::memory::reindex::Receipt
publish_reindexed_generation(std::string root, std::string source, std::string candidate,
                             std::string profile, std::string stamp) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::reindex::publish(std::move(root), std::move(source),
                                                      std::move(candidate), std::move(profile),
                                                      std::move(stamp));
}
::pal::native_v1::memory::revision_archive::Receipt
memory_revision_archive(std::string root, unsigned op, std::string generation, std::string payload,
                        std::string stamp) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::revision_archive::run(
        std::move(root), op, std::move(generation), std::move(payload), std::move(stamp));
}
::pal::native_v1::memory::retention::PinReceipt memory_generation_pin(std::string root, unsigned op,
                                                                      std::string workflow,
                                                                      bool managed,
                                                                      std::string stamp) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::retention::pin_operation(
        std::move(root), op, std::move(workflow), managed, std::move(stamp));
}
::pal::native_v1::memory::retention::RoleBindingReceipt
read_role_memory_binding(std::string root, std::string workflow) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::retention::read_role_binding(std::move(root),
                                                                  std::move(workflow));
}
::pal::native_v1::memory::retention::CollectReceipt
collect_memory_generations(std::string root, ::pal::native_v1::memory::retention::Cutoff cutoff) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::retention::collect(std::move(root), cutoff);
}
class GenerationReadLease {
    ::pal::native_v1::memory::retention::ReadLease owner_;

  public:
    explicit GenerationReadLease(unsigned version) : owner_(version) {}
    ::pal::native_v1::memory::retention::PinReceipt acquire(std::string root,
                                                            std::string workflow) {
        // The containing Portal object is unique and synchronous. Keep the GIL
        // for token state so calls cannot concurrently mutate the same owner.
        return owner_.acquire(std::move(root), std::move(workflow));
    }
    ::pal::native_v1::memory::retention::PinReceipt release() {
        return owner_.release();
    }
};
::pal::native_v1::memory::generation::Receipt seal_memory_generation(std::string root,
                                                                     std::string generation) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::generation::seal_generation(std::move(root),
                                                                 std::move(generation));
}
class GenerationFenceOwner {
    ::pal::native_v1::memory::active_fence::Owner owner_;

  public:
    explicit GenerationFenceOwner(unsigned version) : owner_(version) {}
    ::pal::native_v1::memory::active_fence::Receipt acquire(std::string root,
                                                            std::string generation) {
        WithoutGil unlock;
        return owner_.acquire(std::move(root), std::move(generation));
    }
    ::pal::native_v1::memory::precommit::Receipt verify_swap(std::string root,
                                                             std::string generation, std::string id,
                                                             std::string candidate,
                                                             std::string stamp) {
        // The unique physical fence token stays alive across this exact
        // synchronous read authority. The enclosing repository write lock
        // excludes release while the worker is joined.
        WithoutGil unlock;
        return ::pal::native_v1::memory::precommit::run(
            std::move(root), ::pal::native_v1::memory::precommit::Action::verify, std::move(id),
            std::move(generation), std::move(candidate), std::move(stamp),
            lease::access::make_ro(std::as_const(owner_)));
    }
    ::pal::native_v1::memory::publication::Receipt
    publish_swap(std::string root, std::string generation, std::string id, std::string candidate,
                 std::string rows, std::string stamp) {
        WithoutGil unlock;
        return ::pal::native_v1::memory::publication::run(
            std::move(root), std::move(id), std::move(generation), std::move(candidate),
            std::move(rows), std::move(stamp), lease::access::make_ro(std::as_const(owner_)));
    }
    ::pal::native_v1::memory::active_fence::Receipt release() {
        WithoutGil unlock;
        return owner_.release();
    }
};
::pal::native_v1::memory::generation::Receipt
import_memory_generation(std::string root, std::string legacy, std::string timestamp) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::generation::import_legacy(
        {std::move(root), std::move(legacy), std::move(timestamp)});
}
::pal::native_v1::memory::generation::Receipt publish_memory_generation(std::string root,
                                                                        std::string generation,
                                                                        std::string timestamp,
                                                                        std::string legacy) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::generation::publish_initial(
        {std::move(root), std::move(generation), std::move(timestamp), std::move(legacy)});
}
::pal::native_v1::memory::fence::Receipt recover_memory_fence(std::string root) {
    WithoutGil unlock;
    return ::pal::native_v1::memory::fence::recover(std::move(root));
}
class ChannelUserRoute {
    ::pal::native_v1::channel::UserRouteOwner owner_;

  public:
    explicit ChannelUserRoute(std::string root) : owner_(std::move(root)) {}
    ::pal::native_v1::channel::UserRouteReceipt read() {
        WithoutGil unlock;
        return owner_.read();
    }
    ::pal::native_v1::channel::UserRouteReceipt save(::pal::native_v1::channel::UserRoute value) {
        WithoutGil unlock;
        return owner_.save(std::move(value));
    }
};
inline ::pal::native_v1::persistence::manifest::Receipt
plan_resident_manifest(::pal::native_v1::persistence::manifest::Query value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::manifest::plan(std::move(value));
}
inline ::pal::native_v1::persistence::manifest::HeaderCode
validate_resident_header(::pal::native_v1::persistence::manifest::HeaderQuery value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::manifest::validate_header(std::move(value));
}
class MemoryMetadataOwner {
    ::pal::native_v1::persistence::memory_metadata::Owner owner_;

  public:
    explicit MemoryMetadataOwner(unsigned version) : owner_(version) {}
    ::pal::native_v1::persistence::memory_metadata::Receipt read() const noexcept {
        return owner_.read();
    }
    ::pal::native_v1::persistence::memory_metadata::Receipt
    replace(::pal::native_v1::persistence::memory_metadata::WriteQuery value) noexcept {
        return owner_.replace(std::move(value));
    }
    ::pal::native_v1::persistence::memory_metadata::CaptureReceipt
    capture(::pal::native_v1::persistence::memory_metadata::CaptureQuery value) const noexcept {
        return owner_.capture(std::move(value));
    }
    ::pal::native_v1::persistence::memory_metadata::Receipt
    restore(::pal::native_v1::persistence::memory_metadata::Query value) noexcept {
        WithoutGil unlock;
        return owner_.restore(std::move(value));
    }
    ::pal::native_v1::persistence::memory_metadata::Receipt
    restore_retired(::pal::native_v1::persistence::memory_metadata::Query value) noexcept {
        WithoutGil unlock;
        value.projection = ::pal::native_v1::persistence::memory_metadata::Projection::retired;
        return owner_.restore(std::move(value));
    }
    ::pal::native_v1::persistence::memory_metadata::Receipt
    restore_detached(::pal::native_v1::persistence::memory_metadata::Query value) noexcept {
        WithoutGil unlock;
        value.projection =
            ::pal::native_v1::persistence::memory_metadata::Projection::detached_retired;
        return owner_.restore(std::move(value));
    }
    ::pal::native_v1::persistence::memory_metadata::Receipt
    apply(::pal::native_v1::persistence::memory_metadata::Mutation value) noexcept {
        return owner_.apply(std::move(value));
    }
};
inline ::pal::native_v1::persistence::memory_metadata::Receipt
decode_memory_checkpoint_metadata(::pal::native_v1::persistence::memory_metadata::Query value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::memory_metadata::decode(std::move(value));
}
inline ::pal::native_v1::persistence::memory_metadata::Receipt
decode_retired_memory_checkpoint_metadata(
    ::pal::native_v1::persistence::memory_metadata::Query value) {
    WithoutGil unlock;
    value.projection = ::pal::native_v1::persistence::memory_metadata::Projection::retired;
    return ::pal::native_v1::persistence::memory_metadata::decode(std::move(value));
}
inline ::pal::native_v1::persistence::memory_metadata::Encoded encode_memory_checkpoint_metadata(
    ::pal::native_v1::persistence::memory_metadata::StorageValue value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::memory_metadata::encode(std::move(value.value));
}
inline ::pal::native_v1::persistence::archive::Receipt
plan_archive_reconciliation(::pal::native_v1::persistence::archive::Query value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive::plan(std::move(value));
}
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
inline ::pal::native_v1::history::FrozenArchiveReference
prepare_frozen_archive(::pal::native_v1::history::FrozenSpanPin pin,
                       ::pal::native_v1::persistence::archive_reference::Request request) {
    WithoutGil unlock;
    return ::pal::native_v1::history::prepare_frozen_archive(std::move(pin), std::move(request));
}
#endif
class ArchiveOutbox {
    using Owner = ::pal::native_v1::persistence::archive_outbox::Owner;
    using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
    using ReadReceipt = ::pal::native_v1::persistence::archive_outbox::ReadReceipt;
    using Write = ::pal::native_v1::persistence::archive_outbox::Write;
    std::unique_ptr<Owner> owner_;

  public:
    ArchiveOutbox(std::string root, bool write) {
        WithoutGil unlock;
        owner_ = std::make_unique<Owner>(std::move(root), write);
    }
    Receipt status() const noexcept {
        return owner_->status();
    }
    ReadReceipt read(std::string name) const noexcept {
        WithoutGil unlock;
        return owner_->read(std::move(name));
    }
    ReadReceipt read_all() const noexcept {
        WithoutGil unlock;
        return owner_->read_all();
    }
    Receipt write(Write value) const noexcept {
        WithoutGil unlock;
        return owner_->write(std::move(value));
    }
    Receipt stage(::pal::native_v1::persistence::archive_outbox::Stage value) const noexcept {
        WithoutGil unlock;
        return owner_->stage(std::move(value));
    }
    Receipt stage_prepared(
        ::pal::native_v1::persistence::archive_outbox::PreparedStage value) const noexcept {
        WithoutGil unlock;
        return owner_->stage_prepared(std::move(value));
    }
    Receipt set_reset_target(
        ::pal::native_v1::persistence::archive_outbox::ResetTarget value) const noexcept {
        WithoutGil unlock;
        return owner_->set_reset_target(std::move(value));
    }
    ::pal::native_v1::persistence::archive_outbox::PlanReceipt
    classify(::pal::native_v1::persistence::archive_outbox::Checkpoint value) const noexcept {
        WithoutGil unlock;
        return owner_->classify(std::move(value));
    }
    ::pal::native_v1::persistence::archive_outbox::ReconcileReceipt reconcile_current(
        ::pal::native_v1::persistence::archive_outbox::ReconcileQuery value) const noexcept {
        WithoutGil unlock;
        return owner_->reconcile_current(std::move(value));
    }
    ::pal::native_v1::persistence::archive_outbox::RevisionReceipt
    promote(::pal::native_v1::persistence::archive_outbox::Promotion value) const noexcept {
        WithoutGil unlock;
        return owner_->promote(std::move(value));
    }
    Receipt retire_expected(
        ::pal::native_v1::persistence::archive_outbox::ExpectedRecord value) const noexcept {
        WithoutGil unlock;
        return owner_->retire_expected(std::move(value));
    }
    ::pal::native_v1::persistence::archive_outbox::DailyReceipt complete_calendar(
        ::pal::native_v1::persistence::archive_outbox::CalendarTask value) const noexcept {
        WithoutGil unlock;
        return owner_->complete_calendar(std::move(value));
    }
};
inline ::pal::native_v1::persistence::archive_outbox::Inventory
archive_outbox_inventory(std::string root) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive_outbox::inventory(std::move(root));
}
inline ::pal::native_v1::persistence::archive_outbox::Receipt
archive_outbox_exists(::pal::native_v1::persistence::archive_outbox::NameQuery value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive_outbox::exists(std::move(value));
}
inline ::pal::native_v1::persistence::archive_outbox::Receipt
archive_outbox_sync(std::string root) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive_outbox::synchronize(std::move(root));
}
inline ::pal::native_v1::persistence::archive_outbox::Receipt
archive_outbox_retire(::pal::native_v1::persistence::archive_outbox::NameQuery value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive_outbox::retire(std::move(value));
}
inline ::pal::native_v1::persistence::archive_range::MembershipReceipt
verify_archive_membership(::pal::native_v1::persistence::archive_range::MembershipQuery value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive_range::verify_membership(std::move(value));
}
inline ::pal::native_v1::persistence::archive_range::Receipt
probe_archive_range(::pal::native_v1::persistence::archive_range::Probe value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive_range::probe(std::move(value));
}
inline ::pal::native_v1::persistence::archive_range::Receipt
publish_archive_range(::pal::native_v1::persistence::archive_range::Publish value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive_range::publish(std::move(value));
}
inline ::pal::native_v1::persistence::archive_range::CursorProbe
probe_archive_cursor(::pal::native_v1::persistence::archive_range::Probe value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive_range::probe_cursor(std::move(value));
}
inline ::pal::native_v1::persistence::archive_range::BatchReceipt
publish_archive_batch(::pal::native_v1::persistence::archive_range::PublishBatch value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive_range::publish_batch(std::move(value));
}
inline ::pal::native_v1::persistence::archive::AdmissionReceipt
admit_archive_batch(::pal::native_v1::persistence::archive::AdmissionQuery value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive::admit(std::move(value));
}
inline ::pal::native_v1::persistence::archive::Receipt plan_authenticated_archive_reconciliation(
    ::pal::native_v1::persistence::archive::AuthenticatedQuery value) {
    WithoutGil unlock;
    return ::pal::native_v1::persistence::archive::admit_and_plan(std::move(value));
}
inline ::pal::native_v1::security::ArchiveRedaction redact_service_log(std::string text) {
    WithoutGil unlock;
    return ::pal::native_v1::security::redact_service_log(std::move(text));
}
inline ::pal::native_v1::config::LoadReceipt load_runtime_config(std::string path) {
    WithoutGil unlock;
    return ::pal::native_v1::config::load_runtime_config(std::move(path));
}
class RuntimeConfiguration {
    std::unique_ptr<::pal::native_v1::config::Owner> owner_;

  public:
    explicit RuntimeConfiguration(std::string path) {
        WithoutGil unlock;
        owner_ = std::make_unique<::pal::native_v1::config::Owner>(std::move(path));
    }
    ::pal::native_v1::config::LoadReceipt read() const {
        return owner_->read();
    }
};
using ForegroundRef = ::pal::native_v1::ForegroundPin;
constexpr char foreground_capsule[] = "pal.resident.foreground.v1";
struct SessionPlacement {
    bool persistence;
    ForegroundRef foreground;
};
class LiveSession {
  public:
    LiveSession(unsigned users, unsigned events, bool owner_work, SessionPlacement placement)
        : session_(open(users, events, owner_work, std::move(placement))) {}
    int wake_fd() const {
        return session_.wake_fd();
    }
    std::string post_user(std::string const& id, std::string const& text,
                          std::string const& binding) {
        return session_.post_user(id, text, binding);
    }
    std::string post_user_reference(std::string const& id, std::string const& reference) {
        return session_.post_user_reference(id, reference);
    }
    std::string post_registered_body(std::string const& reference,
                                     ::pal::native_v1::history::RegisteredBody body) {
        return session_.post_registered_body(reference, std::move(body));
    }
    std::string post_user_reference_async(std::string const& id, std::string const& reference) {
        return session_.post_user_reference_async(id, reference);
    }
    std::string post_registered_body_async(std::string const& reference,
                                           ::pal::native_v1::history::RegisteredBody body) {
        return session_.post_registered_body_async(reference, std::move(body));
    }
    std::string offer_background(std::string const& turn, std::string const& ref) {
        return session_.offer_background(turn, ref);
    }
    std::string interrupt(std::string const& turn, std::string const& kind,
                          std::string const& generation) {
        return session_.interrupt(turn, kind, generation);
    }
    std::string barrier(std::string const& name, bool enabled) {
        return session_.barrier(name, enabled);
    }
    std::string set_serving(bool enabled) {
        return session_.set_serving(enabled);
    }
    std::string schedule_timer(std::string const& ref, std::string const& delay) {
        return session_.schedule_timer(ref, delay);
    }
    bool cancel_timer(std::string const& ref) {
        return session_.cancel_timer(ref);
    }
    bool ack_timer(std::string const& ref) {
        return session_.ack_timer(ref);
    }
    bool notify_sources() {
        return session_.notify_sources();
    }
    std::string post_owner_event(std::string const& ref, std::string const& kind) {
        return session_.post_owner_event(ref, kind);
    }
    bool complete_owner_work(std::string const& attempt, std::string const& result) {
        return session_.complete_owner_work(attempt, result);
    }
    bool complete_owner_value(std::string const& attempt,
                              ::pal::native_v1::live::OwnerReceiptValue value) {
        return session_.complete_owner_value(attempt, std::move(value));
    }
    std::string claim_control(std::string const& ref, std::string const& kind,
                              std::string const& origin) {
        return session_.claim_control(ref, kind, origin);
    }
    std::string release_control(std::string const& ref, std::string const& kind) {
        return session_.release_control(ref, kind);
    }
    bool withdraw_control_claim(std::string const& ref) {
        return session_.withdraw_control_claim(ref);
    }
    std::string release_reset(std::string const& ref, bool committed) {
        return session_.release_reset(ref, committed);
    }
    ::pal::native_v1::live::AdmissionRevision admission_revision() const noexcept {
        return {session_.admission_revision()};
    }
    ::pal::native_v1::ControlFacts control_status() const noexcept {
        return session_.control_facts();
    }
    ::pal::native_v1::live::ActiveOwnerValue active_owner() const {
        return session_.active_owner();
    }
    bool control_probe(::pal::native_v1::live::ControlProbe query) const noexcept {
        return session_.control_probe(query);
    }
    bool control_matches(std::string const& reference, std::string const& kind) const noexcept {
        return session_.control_matches(reference, kind);
    }
    ::pal::native_v1::View snapshot_value() const {
        return session_.snapshot_value();
    }
    std::string snapshot_json() const {
        return session_.snapshot_json();
    }
    std::string drain_json() {
        return session_.drain_json();
    }
    ::pal::native_v1::live::NoticeBatchValue drain_values() {
        return session_.drain_values();
    }
    bool complete(std::string const& attempt, std::string const& result) {
        return session_.complete(attempt, result);
    }
    bool complete_effect_value(std::string const& attempt,
                               ::pal::native_v1::live::EffectReceiptValue value) {
        return session_.complete_effect_value(attempt, std::move(value));
    }
    bool http_enabled() const {
        return session_.http_enabled();
    }
    bool transport_values_enabled() const noexcept {
        return session_.transport_values_enabled();
    }
    bool http_idle_timeout_enabled() const noexcept {
        return session_.http_enabled();
    }
    std::string http_submit_value(std::string const& pool, ::pal::native_v1::http::Request value) {
        WithoutGil unlock;
        return session_.http_submit_value(pool, std::move(value));
    }
    ::pal::native_v1::http::Observation http_next_value(std::string const& id) {
        WithoutGil unlock;
        return session_.http_next_value(id);
    }
    std::string ws_stage_value(::pal::native_v1::ws::Connect value) {
        WithoutGil unlock;
        return session_.ws_stage_value(std::move(value));
    }
    ::pal::native_v1::ws::Result ws_perform_value(std::string const& id,
                                                  ::pal::native_v1::ws::Action value) {
        WithoutGil unlock;
        return session_.ws_perform_value(id, std::move(value));
    }
    std::string http_open_pool(bool direct, std::string const& ca) {
        WithoutGil unlock;
        return session_.http_open_pool(direct, ca);
    }
    std::string http_submit(std::string const& pool, std::string const& request) {
        WithoutGil unlock;
        return session_.http_submit(pool, request);
    }
    std::string http_next(std::string const& request) {
        WithoutGil unlock;
        return session_.http_next(request);
    }
    bool http_cancel(std::string const& request) {
        return session_.http_cancel(request);
    }
    bool http_close(std::string const& request) {
        WithoutGil unlock;
        return session_.http_close(request);
    }
    bool http_retire(std::string const& pool) {
        return session_.http_retire(pool);
    }
    std::string ws_stage(std::string const& config) {
        WithoutGil unlock;
        return session_.ws_stage(config);
    }
    std::string ws_perform(std::string const& id, std::string const& action) {
        WithoutGil unlock;
        return session_.ws_perform(id, action);
    }
    bool ws_cancel(std::string const& id) {
        return session_.ws_cancel(id);
    }
    bool ws_close(std::string const& id) {
        WithoutGil unlock;
        return session_.ws_close(id);
    }
    void abandon_owner() {
        WithoutGil unlock;
        session_.abandon_owner();
    }
    void request_stop() {
        session_.request_stop();
    }
    std::string join_json() {
        WithoutGil unlock;
        return session_.join_json();
    }

  private:
    static ::pal::native_v1::live::LiveSession open(unsigned users, unsigned events,
                                                    bool owner_work, SessionPlacement placement) {
        WithoutGil unlock;
        return ::pal::native_v1::live::LiveSession(users, events, owner_work, placement.persistence,
                                                   std::move(placement.foreground));
    }
    ::pal::native_v1::live::LiveSession session_;
};
}

#define PORTAL_EXPORT_DEF "live_export.def"
#define PORTAL_IMPORT_DEF "live_import.def"
#include "portal/portal.h"
#include "portal/backends/python.h"
namespace portal {
template <> struct py_backend::converter<pal_live::SessionPlacement> {
    static optional<pal_live::SessionPlacement> from(context_t&, PyObject* value) {
        if (PyBool_Check(value))
            return pal_live::SessionPlacement{value == Py_True, {}};
        if (!PyCapsule_IsValid(value, pal_live::foreground_capsule))
            return {};
        auto handle = static_cast<pal_live::ForegroundRef*>(
            PyCapsule_GetPointer(value, pal_live::foreground_capsule));
        return pal_live::SessionPlacement{true, *handle};
    }
};
}
#include "history_cut_converters.hpp"
#include "transport_value_converters.hpp"
#include "execution_dispatch_converters.hpp"
#include "execution_catalog_converters.hpp"
#include "control_lexer_converters.hpp"
#include "control_protocol_converters.hpp"
#include "control_routes_converters.hpp"
#include "channel_hub_converters.hpp"
#include "channel_buffer_converters.hpp"
#include "channel_route_converters.hpp"
#include "pending_control_converters.hpp"
#include "owner_event_refs_converters.hpp"
#include "model_selection_commit_converters.hpp"
#include "channel_preview_converters.hpp"
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
#include "native_batch_converters.hpp"
#endif
#include "turn_guard_converters.hpp"
#include "effect_value_converters.hpp"
#include "ingress_converters.hpp"
#include "notice_value_converters.hpp"
#include "prompt_layout_converters.hpp"
#include "prompt_fragment_registry_converters.hpp"
#include "module_roster_converters.hpp"
#include "l3_directory_converters.hpp"
#include "port_roster_converters.hpp"
#include "module_publication_converters.hpp"
#include "module_lifecycle_converters.hpp"
#include "identity_projection_converters.hpp"
#include "identity_repository_converters.hpp"
#include "plugin_data_converters.hpp"
#include "channel_data_converters.hpp"
#include "checklist_converters.hpp"
#include "runtime_config_converters.hpp"
#include "service_log_converters.hpp"
#include "resident_manifest_converters.hpp"
#include "memory_checkpoint_metadata_converters.hpp"
#include "memory_fence_converters.hpp"
#include "memory_catalogue_converters.hpp"
#include "memory_catalogue_metadata_converters.hpp"
#include "memory_swap_store_converters.hpp"
#include "memory_generation_converters.hpp"
#include "generation_data_converters.hpp"
#include "memory_swap_precommit_converters.hpp"
#include "memory_swap_publication_converters.hpp"
#include "revision_archive_converters.hpp"
#include "generation_retention_converters.hpp"
#include "generation_fence_converters.hpp"
#include "generation_reindex_converters.hpp"
#include "embedding_configuration_converters.hpp"
#include "embedding_journal_converters.hpp"
#include "embedding_resume_converters.hpp"
#include "archive_plan_converters.hpp"
#include "archive_range_converters.hpp"
#include "archive_outbox_converters.hpp"
#include "reply_stream_converters.hpp"
#include "execution_rank_converters.hpp"
#include "execution_logical_converters.hpp"
#include "execution_file_registry_converters.hpp"
#include "execution_file_commit_converters.hpp"
#include "execution_file_io_converters.hpp"
#include "execution_file_read_converters.hpp"
#include "execution_file_text_converters.hpp"
#include "execution_file_async_converters.hpp"
namespace portal::pal_live {
#define PAL_FILE_SCOPE_CLASS ExecutionGate
#include "execution_file_scope_binding.inc"
#include "embedding_resume_binding.inc"
#undef PAL_FILE_SCOPE_CLASS
}
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
#include "history_reference_converters.hpp"
#endif
#include "execution_snapshot_converters.hpp"
#include "execution_gate_converters.hpp"
#include "execution_result_converters.hpp"
#include "execution_output_converters.hpp"
#include "persistence_converters.hpp"
#ifdef PAL_NATIVE_MODEL_SERVICE
#include "model_host_converters.hpp"
#include "catalogue_facts_converters.hpp"
#include "mount_options_converters.hpp"
#include "model_settings_converters.hpp"
#include "endpoint_catalog_converters.hpp"
#include "role_model_read_converters.hpp"
#include "role_endpoint_view_converters.hpp"
#include "role_settings_converters.hpp"
#include "role_semantic_converters.hpp"
#include "role_semantic_aux_converters.hpp"
#include "manager_replay_converters.hpp"
#include "role_replay_proof_converters.hpp"
#include "role_model_identity_converters.hpp"
#include "route_origin_converters.hpp"
#include "role_endpoint_admission_converters.hpp"
#include "replay_catalogue_converters.hpp"
#include "role_request_admission_converters.hpp"
#include "role_semantic_metadata_converters.hpp"
#include "model_usage_converters.hpp"
#endif
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
#include "history_table_converters.hpp"
#include "compact_checkpoint_converters.hpp"
#include "review_store_converters.hpp"
#include "review_state_converters.hpp"
#include "review_coordinator_converters.hpp"
#include "review_coordinator_binding.inc"
#include "memory_recall_converters.hpp"
#include "role_checkpoint_auth_converters.hpp"
#include "role_checkpoint_replay_converters.hpp"
#include "role_memory_source_converters.hpp"
#include "role_recall_ledger_converters.hpp"
#include "artifact_read_converters.hpp"
#include "artifact_write_converters.hpp"
#include "mixed_receipt_converters.hpp"
#include "memory_recall_binding.inc"
#endif

#include <exception>
#include <limits>
#include <utility>

namespace {
struct ModuleState {
    portal::py_backend::export_context_t* context;
};
int traverse(PyObject* module, visitproc visit, void* arg) {
    auto* state = static_cast<ModuleState*>(PyModule_GetState(module));
    return state && state->context ? state->context->traverse(visit, arg) : 0;
}
void free_module(void* raw) {
    auto* state = static_cast<ModuleState*>(PyModule_GetState(static_cast<PyObject*>(raw)));
    if (state)
        delete std::exchange(state->context, nullptr);
}
// Only the explicitly sealed, immutable IR pin kinds may leave an fd
// capability result. A generic capsule is not detached value authority.
PyObject* verify_ir_pin(PyObject*, PyObject* args) {
    PyObject* value = nullptr;
    int kind = 0;
    if (!PyArg_ParseTuple(args, "Oi", &value, &kind))
        return nullptr;
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    if (kind == 1 && PyCapsule_IsValid(value, portal::native_response_py_detail::capsule_name)) {
        using namespace portal::native_response_py_detail;
        auto* pin = static_cast<Response*>(PyCapsule_GetPointer(value, capsule_name));
        return PyBool_FromLong(pin && bool(*pin));
    }
    if (kind == 2 && PyCapsule_IsValid(value, portal::native_delta_py_detail::capsule_name)) {
        using namespace portal::native_delta_py_detail;
        auto* pin = static_cast<Delta*>(PyCapsule_GetPointer(value, capsule_name));
        return PyBool_FromLong(pin && bool(*pin));
    }
    if (kind == 3 && PyCapsule_IsValid(value, portal::native_preview_py_detail::capsule_name)) {
        using namespace portal::native_preview_py_detail;
        auto* pin = static_cast<Preview*>(PyCapsule_GetPointer(value, capsule_name));
        return PyBool_FromLong(pin && bool(*pin));
    }
    if (kind == 4)
        return PyBool_FromLong(portal::compact_output_py_detail::get(value) != nullptr);
    if (kind == 5)
        return PyBool_FromLong(portal::compact_marker_py_detail::get(value) != nullptr);
    if (kind == 6)
        return PyBool_FromLong(portal::native_wire_description_py_detail::get(value) != nullptr);
#endif
    return PyBool_FromLong(0);
}
// A model-generation lifetime pin is not an fd or stream handle. The
// exact capsule is an owner-issued, single-use detached receipt.
PyObject* verify_recovery_binding(PyObject*, PyObject* value) {
#ifdef PAL_NATIVE_MODEL_SERVICE
    if (PyCapsule_IsValid(value, portal::recovery_binding_name)) {
        auto* pin = portal::recovery_binding(value);
        return PyBool_FromLong(pin && bool(*pin));
    }
#endif
    return PyBool_FromLong(0);
}
PyObject* release_recovery_binding(PyObject*, PyObject* value) {
#ifdef PAL_NATIVE_MODEL_SERVICE
    if (PyCapsule_IsValid(value, portal::recovery_binding_name)) {
        auto* pin = portal::recovery_binding(value);
        if (pin) {
            *pin = {};
            Py_RETURN_TRUE;
        }
    }
#endif
    Py_RETURN_FALSE;
}
PyObject* compare_wire_diagnostics(PyObject*, PyObject* args) {
    PyObject* before = nullptr;
    PyObject* after = nullptr;
    if (!PyArg_ParseTuple(args, "OO", &before, &after))
        return nullptr;
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    namespace ir = ::pal::native_v1::ir;
    using portal::native_wire_description_py_detail::get;
    auto* current = get(after);
    auto* previous = before == Py_None ? nullptr : get(before);
    if (current && (before == Py_None || previous)) {
        auto comparison = ir::compare_wire_descriptions(
            previous ? *previous : ir::WireDescriptionRef{}, *current);
        auto summary = (*current)->read([](ir::WireDescriptionData const& d) {
            return ir::WireDescriptionSummary{d.components, d.parameters, d.count, d.non_dynamic};
        });
        auto hex = [](ir::WireHash const& hash) {
            static constexpr char digits[] = "0123456789abcdef";
            std::array<char, 64> text{};
            for (std::size_t i = 0; i < hash.size(); ++i) {
                text[2 * i] = digits[hash[i] >> 4];
                text[2 * i + 1] = digits[hash[i] & 15];
            }
            return PyUnicode_FromStringAndSize(text.data(), static_cast<Py_ssize_t>(text.size()));
        };
        auto number = [](std::uint64_t n) { return PyLong_FromUnsignedLongLong(n); };
        auto components = PyTuple_New(static_cast<Py_ssize_t>(summary.components.size()));
        if (!components)
            return nullptr;
        for (std::size_t i = 0; i < summary.components.size(); ++i) {
            auto* item = Py_BuildValue("(NN)", hex(summary.components[i].hash),
                                       number(summary.components[i].bytes));
            if (!item) {
                Py_DECREF(components);
                return nullptr;
            }
            PyTuple_SET_ITEM(components, static_cast<Py_ssize_t>(i), item);
        }
        auto facts = Py_BuildValue(
            "(iONNNNNNNNN)", static_cast<int>(comparison.reason),
            comparison.prefix_preserved ? Py_True : Py_False,
            comparison.dynamic_unchanged ? PyBool_FromLong(*comparison.dynamic_unchanged)
                                         : Py_NewRef(Py_None),
            comparison.first_different_item ? number(*comparison.first_different_item)
                                            : Py_NewRef(Py_None),
            comparison.first_different_component
                ? number(static_cast<unsigned>(*comparison.first_different_component))
                : Py_NewRef(Py_None),
            number(comparison.compared_units), number(comparison.shared_units_skipped),
            number(summary.count), number(summary.non_dynamic), components,
            hex(summary.parameters));
        return facts ? Py_BuildValue("(isN)", 0, "", facts) : nullptr;
    }
#endif
    return Py_BuildValue("(isO)", 1, "invalid native wire description pin", Py_None);
}
// Only used at a route transition. The exported inventory contains no
// provider text, schema, or history payload, merely the old diagnostic units.
PyObject* read_wire_diagnostics(PyObject*, PyObject* value) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    namespace ir = ::pal::native_v1::ir;
    if (auto* pin = portal::native_wire_description_py_detail::get(value)) {
        auto exported = (*pin)->read([](ir::WireDescriptionData const& d) {
            ir::WireDescriptionExport out{{d.components, d.parameters, d.count, d.non_dynamic}, {}};
            out.units.reserve(static_cast<std::size_t>(d.count));
            for (auto const& slice : d.slices)
                for (auto i = slice.begin; i < slice.end; ++i)
                    out.units.push_back(slice.at(i));
            return out;
        });
        auto hex = [](ir::WireHash const& hash) {
            static constexpr char digits[] = "0123456789abcdef";
            std::array<char, 64> text{};
            for (std::size_t i = 0; i < hash.size(); ++i) {
                text[2 * i] = digits[hash[i] >> 4];
                text[2 * i + 1] = digits[hash[i] & 15];
            }
            return PyUnicode_FromStringAndSize(text.data(), static_cast<Py_ssize_t>(text.size()));
        };
        auto* units = PyTuple_New(static_cast<Py_ssize_t>(exported.units.size()));
        if (!units)
            return nullptr;
        for (std::size_t i = 0; i < exported.units.size(); ++i) {
            auto const& u = exported.units[i];
            auto* row = Py_BuildValue("(iNK)", static_cast<int>(u.region), hex(u.digest.hash),
                                      static_cast<unsigned long long>(u.digest.bytes));
            if (!row) {
                Py_DECREF(units);
                return nullptr;
            }
            PyTuple_SET_ITEM(units, static_cast<Py_ssize_t>(i), row);
        }
        auto* components = PyTuple_New(static_cast<Py_ssize_t>(exported.summary.components.size()));
        if (!components) {
            Py_DECREF(units);
            return nullptr;
        }
        for (std::size_t i = 0; i < exported.summary.components.size(); ++i) {
            auto const& d = exported.summary.components[i];
            auto* row =
                Py_BuildValue("(NK)", hex(d.hash), static_cast<unsigned long long>(d.bytes));
            if (!row) {
                Py_DECREF(components);
                Py_DECREF(units);
                return nullptr;
            }
            PyTuple_SET_ITEM(components, static_cast<Py_ssize_t>(i), row);
        }
        auto* facts = Py_BuildValue("(NNN)", units, components, hex(exported.summary.parameters));
        return facts ? Py_BuildValue("(isN)", 0, "", facts) : nullptr;
    }
#endif
    return Py_BuildValue("(isO)", 1, "invalid native wire description pin", Py_None);
}
PyObject* seal_wire_diagnostics(PyObject*, PyObject* args) {
    PyObject *rows = nullptr, *groups = nullptr, *parameters = nullptr;
    if (!PyArg_ParseTuple(args, "OOO", &rows, &groups, &parameters))
        return nullptr;
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    namespace ir = ::pal::native_v1::ir;
    auto refuse = []() {
        PyErr_Clear();
        return Py_BuildValue("(isO)", 1, "invalid portable diagnostic metadata", Py_None);
    };
    auto read_hash = [](PyObject* value, ir::WireHash& out) {
        if (!PyUnicode_CheckExact(value))
            return false;
        Py_ssize_t size = 0;
        auto* text = PyUnicode_AsUTF8AndSize(value, &size);
        if (!text || size != 64)
            return false;
        auto nibble = [](char c) -> int {
            return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        };
        for (std::size_t i = 0; i < out.size(); ++i) {
            auto a = nibble(text[2 * i]), b = nibble(text[2 * i + 1]);
            if (a < 0 || b < 0)
                return false;
            out[i] = static_cast<std::uint8_t>((a << 4) | b);
        }
        return true;
    };
    auto read_number = [](PyObject* value, std::uint64_t& out) {
        if (!PyLong_CheckExact(value))
            return false;
        auto n = PyLong_AsUnsignedLongLong(value);
        if (PyErr_Occurred())
            return false;
        out = n;
        return true;
    };
    ir::WireDescriptionData data;
    if (!PyTuple_CheckExact(rows) || !PyTuple_CheckExact(groups) ||
        PyTuple_GET_SIZE(groups) != static_cast<Py_ssize_t>(data.components.size()) ||
        !read_hash(parameters, data.parameters))
        return refuse();
    std::vector<ir::WireUnit> units;
    units.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(rows)));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
        auto* row = PyTuple_GET_ITEM(rows, i);
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 3)
            return refuse();
        std::uint64_t region = 0;
        ir::WireDigest digest;
        if (!read_number(PyTuple_GET_ITEM(row, 0), region) ||
            region > static_cast<unsigned>(ir::WireComponent::unknown) ||
            !read_hash(PyTuple_GET_ITEM(row, 1), digest.hash) ||
            !read_number(PyTuple_GET_ITEM(row, 2), digest.bytes) || !digest.bytes)
            return refuse();
        auto component = static_cast<ir::WireComponent>(region);
        units.push_back({component, digest});
        ++data.count;
        data.non_dynamic += component != ir::WireComponent::dynamic;
    }
    for (std::size_t i = 0; i < data.components.size(); ++i) {
        auto* row = PyTuple_GET_ITEM(groups, static_cast<Py_ssize_t>(i));
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 2 ||
            !read_hash(PyTuple_GET_ITEM(row, 0), data.components[i].hash) ||
            !read_number(PyTuple_GET_ITEM(row, 1), data.components[i].bytes))
            return refuse();
    }
    if (!units.empty()) {
        auto count = units.size();
        auto batch = ir::NativeValues::seal_wire_units(std::move(units));
        if (!std::holds_alternative<ir::WireUnitBatchRef>(batch))
            return refuse();
        data.slices.push_back({std::move(std::get<0>(batch)), 0, count, false});
    }
    auto sealed = ir::NativeValues::seal_wire_description(std::move(data));
    if (!std::holds_alternative<ir::WireDescriptionRef>(sealed))
        return refuse();
    auto pin = std::unique_ptr<ir::WireDescriptionRef>(
        new (std::nothrow) ir::WireDescriptionRef(std::move(std::get<0>(sealed))));
    if (!pin)
        return PyErr_NoMemory();
    auto* capsule =
        PyCapsule_New(pin.get(), portal::native_wire_description_py_detail::capsule_name,
                      portal::native_wire_description_py_detail::destroy);
    if (!capsule)
        return nullptr;
    (void)pin.release();
    return Py_BuildValue("(isN)", 0, "", capsule);
#endif
    return Py_BuildValue("(isO)", 1, "native wire diagnostic metadata unavailable", Py_None);
}
template <bool Commits> PyObject* read_preview(PyObject*, PyObject* value) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    using namespace portal::native_preview_py_detail;
    using namespace ::pal::native_v1::ir;
    if (PyCapsule_IsValid(value, capsule_name)) {
        auto* pin = static_cast<Preview*>(PyCapsule_GetPointer(value, capsule_name));
        if (pin && *pin) {
            auto result = Commits ? encode_assistant_preview_commits(*pin)
                                  : encode_assistant_preview_parts(*pin);
            if (auto* err = std::get_if<Error>(&result)) {
                auto diagnostic = std::string(err->diagnostic);
                return Py_BuildValue("(iss)", 1, diagnostic.c_str(), "");
            }
            auto encoded = std::get<Json>(result).dump();
            return Py_BuildValue("(iss)", 0, "", encoded.c_str());
        }
    }
#endif
    return Py_BuildValue("(iss)", 1, "invalid assistant preview pin", "");
}
PyObject* read_response_replay(PyObject*, PyObject* args) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    using namespace portal::native_response_py_detail;
    PyObject* value = nullptr;
    PyObject* source = nullptr;
    if (!PyArg_ParseTuple(args, "OO", &value, &source))
        return nullptr;
    if (PyBool_Check(source) && PyCapsule_IsValid(value, capsule_name)) {
        auto* pin = static_cast<Response*>(PyCapsule_GetPointer(value, capsule_name));
        if (pin && *pin && (*pin)->message.replay) {
            auto const& replay = *(*pin)->message.replay;
            if (source == Py_False || replay.source_payload) {
                try {
                    auto encoded =
                        (source == Py_True ? *replay.source_payload : replay.payload).dump();
                    return Py_BuildValue("(iss)", 0, "", encoded.c_str());
                } catch (std::exception const& error) {
                    PyErr_SetString(PyExc_RuntimeError, error.what());
                    return nullptr;
                }
            }
        }
    }
#endif
    return Py_BuildValue("(iss)", 1, "invalid native response replay receipt", "");
}
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
::pal::native_v1::ir::ResponseRef response_pin(PyObject* value) noexcept {
    using namespace portal::native_response_py_detail;
    if (!PyCapsule_IsValid(value, capsule_name))
        return {};
    auto* pin = static_cast<Response*>(PyCapsule_GetPointer(value, capsule_name));
    return pin && *pin ? *pin : Response{};
}
PyObject* response_member(::pal::native_v1::ir::Result<::pal::native_v1::ir::Json> value) {
    namespace ir = ::pal::native_v1::ir;
    if (auto* error = std::get_if<ir::Error>(&value)) {
        auto diagnostic = std::string(error->diagnostic);
        return Py_BuildValue("(iss)", 1, diagnostic.c_str(), "");
    }
    try {
        auto encoded = std::get<ir::Json>(value).dump();
        return Py_BuildValue("(iss)", 0, "", encoded.c_str());
    } catch (std::exception const& error) {
        PyErr_SetString(PyExc_RuntimeError, error.what());
        return nullptr;
    }
}
#endif
PyObject* response_replay_contains(PyObject*, PyObject* args) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    namespace ir = ::pal::native_v1::ir;
    PyObject *value, *source, *key;
    if (!PyArg_ParseTuple(args, "OOO", &value, &source, &key))
        return nullptr;
    if (PyBool_Check(source) && PyUnicode_CheckExact(key)) {
        Py_ssize_t size = 0;
        PyObject* encoded = nullptr;
        char const* bytes;
        if (PyUnicode_IS_ASCII(key))
            bytes = PyUnicode_AsUTF8AndSize(key, &size);
        else {
            // A Python key may include an isolated surrogate. Its surrogatepass
            // spelling cannot match an admitted UTF-8 JSON key.
            encoded = PyUnicode_AsEncodedString(key, "utf-8", "surrogatepass");
            if (!encoded)
                return nullptr;
            bytes = PyBytes_AS_STRING(encoded);
            size = PyBytes_GET_SIZE(encoded);
        }
        if (!bytes)
            return nullptr;
        auto result = ir::response_replay_contains(
            response_pin(value),
            source == Py_True ? ir::ReplayMember::source : ir::ReplayMember::canonical,
            std::string_view(bytes, static_cast<std::size_t>(size)));
        Py_XDECREF(encoded);
        if (auto* error = std::get_if<ir::Error>(&result))
            return Py_BuildValue("(isO)", 1, error->diagnostic.data(), Py_None);
        return Py_BuildValue("(isO)", 0, "", std::get<bool>(result) ? Py_True : Py_False);
    }
#endif
    return Py_BuildValue("(isO)", 1, "invalid native replay key query", Py_None);
}
PyObject* response_part_facts(PyObject*, PyObject* value) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    namespace ir = ::pal::native_v1::ir;
    if (auto pin = response_pin(value)) {
        bool image = false, reasoning = false;
        for (auto const& part : pin->message.parts) {
            image |= std::holds_alternative<ir::Image>(part);
            reasoning |= std::holds_alternative<ir::Reasoning>(part);
        }
        return Py_BuildValue("(is(OO))", 0, "", image ? Py_True : Py_False,
                             reasoning ? Py_True : Py_False);
    }
#endif
    return Py_BuildValue("(isO)", 1, "invalid native response part query", Py_None);
}
PyObject* response_has_image(PyObject*, PyObject* value) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    namespace ir = ::pal::native_v1::ir;
    if (auto pin = response_pin(value)) {
        auto found =
            std::any_of(pin->message.parts.begin(), pin->message.parts.end(),
                        [](auto const& part) { return std::holds_alternative<ir::Image>(part); });
        return Py_BuildValue("(isO)", 0, "", found ? Py_True : Py_False);
    }
#endif
    return Py_BuildValue("(isO)", 1, "invalid native response image query", Py_None);
}
PyObject* read_response_parts(PyObject*, PyObject* value) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    return response_member(::pal::native_v1::ir::read_response_parts(response_pin(value)));
#else
    return Py_BuildValue("(iss)", 1, "native response parts unavailable", "");
#endif
}
PyObject* read_accepted_output(PyObject*, PyObject* args) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    namespace ir = ::pal::native_v1::ir;
    PyObject *pin, *size, *terminal;
    if (!PyArg_ParseTuple(args, "OOO", &pin, &size, &terminal))
        return nullptr;
    if (PyBool_Check(terminal) && PyLong_CheckExact(size)) {
        auto bytes = PyLong_AsSsize_t(size);
        if (PyErr_Occurred())
            return nullptr;
        if (bytes >= 0) {
            auto result = ir::present_terminal_text(
                response_pin(pin), static_cast<std::size_t>(bytes), terminal == Py_True,
                [](std::string_view text, std::string_view reason) {
                    auto* rendered = PyUnicode_DecodeUTF8(
                        text.data(), static_cast<Py_ssize_t>(text.size()), "strict");
                    return rendered ? Py_BuildValue("(isNs)", 0, "", rendered, reason.data())
                                    : nullptr;
                });
            if (auto* error = std::get_if<ir::Error>(&result))
                return Py_BuildValue("(isss)", error->kind == ir::ErrorKind::limit ? 2 : 1,
                                     error->diagnostic.data(), "", "");
            return std::get<PyObject*>(result);
        }
    }
#endif
    return Py_BuildValue("(isss)", 1, "invalid accepted output reference", "", "");
}
PyObject* read_response_text(PyObject*, PyObject* args) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    namespace ir = ::pal::native_v1::ir;
    PyObject *value, *reasoning, *length;
    if (!PyArg_ParseTuple(args, "OOO", &value, &reasoning, &length))
        return nullptr;
    if (PyBool_Check(reasoning) && PyLong_CheckExact(length)) {
        auto size = PyLong_AsSsize_t(length);
        if (PyErr_Occurred())
            return nullptr;
        if (size >= 0) {
            auto decode = [](std::string_view bytes) {
                return PyUnicode_DecodeUTF8(bytes.data(), static_cast<Py_ssize_t>(bytes.size()),
                                            "strict");
            };
            auto result =
                reasoning == Py_True
                    ? ir::read_terminal_text<ir::Reasoning>(response_pin(value), size, decode)
                    : ir::read_terminal_text<ir::Text>(response_pin(value), size, decode);
            if (auto* error = std::get_if<ir::Error>(&result))
                return Py_BuildValue("(iss)", 1, error->diagnostic.data(), "");
            auto* text = std::get<PyObject*>(result);
            return text ? Py_BuildValue("(isN)", 0, "", text) : nullptr;
        }
    }
#endif
    return Py_BuildValue("(iss)", 1, "invalid native terminal text read", "");
}
template <bool Typed> PyObject* read_response_tool_call(PyObject*, PyObject* args) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    PyObject* value = nullptr;
    PyObject* position = nullptr;
    PyObject* call_id = nullptr;
    if (!PyArg_ParseTuple(args, "OOO", &value, &position, &call_id))
        return nullptr;
    if (PyLong_CheckExact(position) && PyUnicode_CheckExact(call_id)) {
        auto index = PyLong_AsUnsignedLongLong(position);
        if (PyErr_Occurred())
            return nullptr;
        Py_ssize_t size = 0;
        auto* text = PyUnicode_AsUTF8AndSize(call_id, &size);
        if (!text)
            return nullptr;
        if (index <= std::numeric_limits<std::size_t>::max()) {
            namespace ir = ::pal::native_v1::ir;
            std::string_view id(text, static_cast<std::size_t>(size));
            if constexpr (Typed) {
                auto result = ir::visit_response_tool_call(
                    response_pin(value), static_cast<std::size_t>(index), id,
                    ::pal::native_v1::live::tool_value::read);
                if (auto* error = std::get_if<ir::Error>(&result))
                    return Py_BuildValue("(isO)", 1, error->diagnostic.data(), Py_None);
                auto* fields = std::get<PyObject*>(result);
                return fields ? Py_BuildValue("(isN)", 0, "", fields) : nullptr;
            } else
                return response_member(ir::read_response_tool_call(
                    response_pin(value), static_cast<std::size_t>(index), std::string(id)));
        }
    }
#endif
    return Py_BuildValue("(iss)", 1, "invalid native response tool locator", "");
}
PyObject* make_foreground(PyObject*, PyObject*) {
    using namespace portal::pal_live;
    try {
        auto handle = std::make_unique<ForegroundRef>(std::in_place);
        if (!*handle)
            return PyErr_NoMemory();
        auto* result = PyCapsule_New(handle.get(), foreground_capsule, [](PyObject* obj) {
            delete static_cast<ForegroundRef*>(PyCapsule_GetPointer(obj, foreground_capsule));
        });
        if (result)
            handle.release();
        return result;
    } catch (std::bad_alloc const&) {
        return PyErr_NoMemory();
    } catch (std::system_error const& error) {
        PyErr_SetString(PyExc_OSError, error.what());
        return nullptr;
    }
}
template <bool Drive> PyObject* foreground_action(PyObject*, PyObject* capsule) {
    using namespace portal::pal_live;
    auto* handle = static_cast<ForegroundRef*>(PyCapsule_GetPointer(capsule, foreground_capsule));
    if (!handle)
        return nullptr;
    if constexpr (Drive) {
        bool ok;
        {
            WithoutGil unlocked;
            ok = (*handle)->drive();
        }
        if (!ok) {
            PyErr_SetString(PyExc_RuntimeError, "invalid foreground resident driver");
            return nullptr;
        }
    } else
        (*handle)->withdraw();
    Py_RETURN_NONE;
}
PyMethodDef module_methods[] = {
    {"make_foreground", make_foreground, METH_NOARGS, nullptr},
    {"drive_foreground", foreground_action<true>, METH_O, nullptr},
    {"withdraw_foreground", foreground_action<false>, METH_O, nullptr},
    {"verify_ir_pin", verify_ir_pin, METH_VARARGS, nullptr},
    {"verify_recovery_binding", verify_recovery_binding, METH_O, nullptr},
    {"release_recovery_binding", release_recovery_binding, METH_O, nullptr},
    {"compare_wire_diagnostics", compare_wire_diagnostics, METH_VARARGS, nullptr},
    {"read_wire_diagnostics", read_wire_diagnostics, METH_O, nullptr},
    {"seal_wire_diagnostics", seal_wire_diagnostics, METH_VARARGS, nullptr},
    {"read_preview_parts", read_preview<false>, METH_O, nullptr},
    {"read_preview_commits", read_preview<true>, METH_O, nullptr},
    {"response_replay_contains", response_replay_contains, METH_VARARGS, nullptr},
    {"read_response_replay", read_response_replay, METH_VARARGS, nullptr},
    {"read_accepted_output", read_accepted_output, METH_VARARGS, nullptr},
    {"read_response_text", read_response_text, METH_VARARGS, nullptr},
    {"read_response_parts", read_response_parts, METH_O, nullptr},
    {"response_has_image", response_has_image, METH_O, nullptr},
    {"response_part_facts", response_part_facts, METH_O, nullptr},
    {"read_response_tool_value", read_response_tool_call<true>, METH_VARARGS, nullptr},
    {"read_response_tool_call", read_response_tool_call<false>, METH_VARARGS, nullptr},
    {nullptr, nullptr, 0, nullptr}};
PyModuleDef definition = {PyModuleDef_HEAD_INIT,
                          "_pal_native_resident",
                          nullptr,
                          sizeof(ModuleState),
                          module_methods,
                          nullptr,
                          traverse,
                          nullptr,
                          free_module};
} // namespace

PyMODINIT_FUNC PyInit__pal_native_resident() {
    auto* object = PyModule_Create(&definition);
    if (!object)
        return nullptr;
    auto* state = static_cast<ModuleState*>(PyModule_GetState(object));
    if (!state) {
        Py_DECREF(object);
        PyErr_SetString(PyExc_RuntimeError, "native module state unavailable");
        return nullptr;
    }
    try {
        portal::py_backend::module_t module(object, portal::py_backend::ref_policy::borrowed);
        state->context = new portal::py_backend::export_context_t(module);
        portal::exports::LiveSession::register_all(*state->context, module);
        portal::exports::HumanControlRoutes::register_all(*state->context, module);
        portal::exports::ChannelHubLifecycle::register_all(*state->context, module);
        portal::exports::ChannelHubDirectory::register_all(*state->context, module);
        portal::exports::ChannelDeliveryBuffer::register_all(*state->context, module);
        portal::exports::ChannelUserRoute::register_all(*state->context, module);
        portal::export_reduce_channel_hub(*state->context, module,
                                          ::pal::native_v1::channel::reduce_hub);
        portal::exports::PendingControlOwner::register_all(*state->context, module);
        portal::exports::OwnerEventRefs::register_all(*state->context, module);
        portal::exports::ModelSelectionCommit::register_all(*state->context, module);
        portal::export_compile_switch_advice(*state->context, module,
                                             ::pal::native_v1::control::switch_advice);
        portal::export_is_control_candidate(
            *state->context, module, +[](std::string text, bool explicit_slash) {
                return ::pal::native_v1::control::slash_candidate(text, explicit_slash);
            });
        portal::export_lex_control_text(
            *state->context, module,
            +[](std::string text) { return ::pal::native_v1::control::lex_command(text); });
        portal::export_lex_explicit_control(*state->context, module,
                                            ::pal::native_v1::control::explicit_command);
        portal::export_lex_human_event(*state->context, module,
                                       ::pal::native_v1::control::lex_human_event);
        portal::export_lex_interaction_key(*state->context, module,
                                           ::pal::native_v1::control::lex_interaction_key);
        portal::export_decode_interaction_dispatch(
            *state->context, module, ::pal::native_v1::control::decode_interaction_dispatch);
        portal::export_derive_human_scope(*state->context, module,
                                          ::pal::native_v1::control::derive_scope);
        portal::exports::HistoryCut::register_all(*state->context, module);
        portal::exports::ExecutionRoutes::register_all(*state->context, module);
        portal::exports::ExecutionCatalog::register_all(*state->context, module);
        portal::exports::FrozenToolSurface::register_all(*state->context, module);
        portal::exports::ChannelPreview::register_all(*state->context, module);
        portal::exports::RoundResource::register_all(*state->context, module);
        portal::exports::TurnStagnation::register_all(*state->context, module);
        portal::exports::PromptLayout::register_all(*state->context, module);
        portal::exports::PromptFragmentRegistry::register_all(*state->context, module);
        portal::exports::ModuleRoster::register_all(*state->context, module);
        portal::exports::L3Directory::register_all(*state->context, module);
        portal::exports::L3CatalogIdentity::register_all(*state->context, module);
        portal::export_recover_memory_fence(*state->context, module,
                                            portal::pal_live::recover_memory_fence);
        portal::export_initialize_memory_catalogue(*state->context, module,
                                                   portal::pal_live::initialize_memory_catalogue);
        portal::export_memory_swap_store(*state->context, module,
                                         portal::pal_live::memory_swap_store);
        portal::export_memory_swap_precommit(*state->context, module,
                                             portal::pal_live::memory_swap_precommit);
        portal::export_memory_swap_policy(*state->context, module,
                                          portal::pal_live::memory_swap_policy);
        portal::export_query_memory_catalogue(*state->context, module,
                                              portal::pal_live::query_memory_catalogue);
        portal::export_claim_memory_generation_profile(
            *state->context, module, portal::pal_live::claim_memory_generation_profile);
        portal::export_import_memory_generation(*state->context, module,
                                                portal::pal_live::import_memory_generation);
        portal::export_memory_generation_data(*state->context, module,
                                              portal::pal_live::memory_generation_data);
        portal::export_publish_reindexed_generation(*state->context, module,
                                                    portal::pal_live::publish_reindexed_generation);
        portal::export_embedding_configuration(*state->context, module,
                                               portal::pal_live::embedding_configuration);
        portal::export_embedding_journal(*state->context, module,
                                         portal::pal_live::embedding_journal);
        portal::exports::EmbeddingMigration::register_all(*state->context, module);
        portal::export_memory_revision_archive(*state->context, module,
                                               portal::pal_live::memory_revision_archive);
        portal::export_memory_generation_pin(*state->context, module,
                                             portal::pal_live::memory_generation_pin);
        portal::export_read_role_memory_binding(*state->context, module,
                                                portal::pal_live::read_role_memory_binding);
        portal::export_collect_memory_generations(*state->context, module,
                                                  portal::pal_live::collect_memory_generations);
        portal::exports::GenerationReadLease::register_all(*state->context, module);
        portal::export_seal_memory_generation(*state->context, module,
                                              portal::pal_live::seal_memory_generation);
        portal::exports::GenerationFenceOwner::register_all(*state->context, module);
        portal::export_publish_memory_generation(*state->context, module,
                                                 portal::pal_live::publish_memory_generation);
        portal::exports::PortRoster::register_all(*state->context, module);
        portal::exports::ModulePublication::register_all(*state->context, module);
        portal::exports::ModuleLifecycleDirectory::register_all(*state->context, module);
        portal::exports::IdentityProjection::register_all(*state->context, module);
        portal::exports::ReplyStream::register_all(*state->context, module);
        portal::exports::IdentityRepository::register_all(*state->context, module);
        portal::exports::PluginAttach::register_all(*state->context, module);
        portal::exports::PluginBatch::register_all(*state->context, module);
        portal::exports::PluginManagement::register_all(*state->context, module);
        portal::exports::PluginRetirement::register_all(*state->context, module);
        portal::exports::PluginScopeCleanup::register_all(*state->context, module);
        portal::exports::PluginPublication::register_all(*state->context, module);
        portal::exports::PluginScopeRollback::register_all(*state->context, module);
        portal::exports::PluginCleanup::register_all(*state->context, module);
        portal::exports::PluginMembership::register_all(*state->context, module);
        portal::exports::PluginRegistration::register_all(*state->context, module);
        portal::exports::PluginData::register_all(*state->context, module);
        portal::exports::ChannelData::register_all(*state->context, module);
        portal::exports::ResidentIdentity::register_all(*state->context, module);
        portal::exports::ResidentChecklist::register_all(*state->context, module);
        portal::export_redact_service_log(*state->context, module,
                                          portal::pal_live::redact_service_log);
        portal::export_load_runtime_config(*state->context, module,
                                           portal::pal_live::load_runtime_config);
        portal::exports::RuntimeConfiguration::register_all(*state->context, module);
        portal::exports::ResidentManifest::register_all(*state->context, module);
        portal::exports::ResidentSnapshotTransaction::register_all(*state->context, module);
        portal::export_plan_resident_manifest(*state->context, module,
                                              portal::pal_live::plan_resident_manifest);
        portal::export_validate_resident_header(*state->context, module,
                                                portal::pal_live::validate_resident_header);
        portal::exports::MemoryMetadataOwner::register_all(*state->context, module);
        portal::export_decode_memory_checkpoint_metadata(
            *state->context, module, portal::pal_live::decode_memory_checkpoint_metadata);
        portal::export_decode_retired_memory_checkpoint_metadata(
            *state->context, module, portal::pal_live::decode_retired_memory_checkpoint_metadata);
        portal::export_encode_memory_checkpoint_metadata(
            *state->context, module, portal::pal_live::encode_memory_checkpoint_metadata);
        portal::export_plan_archive_reconciliation(*state->context, module,
                                                   portal::pal_live::plan_archive_reconciliation);
        portal::exports::ArchiveOutbox::register_all(*state->context, module);
        portal::export_archive_outbox_inventory(*state->context, module,
                                                portal::pal_live::archive_outbox_inventory);
        portal::export_archive_outbox_exists(*state->context, module,
                                             portal::pal_live::archive_outbox_exists);
        portal::export_archive_outbox_sync(*state->context, module,
                                           portal::pal_live::archive_outbox_sync);
        portal::export_archive_outbox_retire(*state->context, module,
                                             portal::pal_live::archive_outbox_retire);
        portal::export_verify_archive_membership(*state->context, module,
                                                 portal::pal_live::verify_archive_membership);
        portal::export_probe_archive_range(*state->context, module,
                                           portal::pal_live::probe_archive_range);
        portal::export_publish_archive_range(*state->context, module,
                                             portal::pal_live::publish_archive_range);
        portal::export_probe_archive_cursor(*state->context, module,
                                            portal::pal_live::probe_archive_cursor);
        portal::export_publish_archive_batch(*state->context, module,
                                             portal::pal_live::publish_archive_batch);
        portal::export_admit_archive_batch(*state->context, module,
                                           portal::pal_live::admit_archive_batch);
        portal::export_plan_authenticated_archive_reconciliation(
            *state->context, module, portal::pal_live::plan_authenticated_archive_reconciliation);
        portal::exports::ExecutionSearchRank::register_all(*state->context, module);
        portal::exports::ExecutionGate::register_all(*state->context, module);
        portal::exports::ExecutionResultPolicy::register_all(*state->context, module);
        portal::exports::ExecutionOutputRules::register_all(*state->context, module);
        portal::exports::ResidentJournal::register_all(*state->context, module);
        portal::exports::AsyncResidentJournal::register_all(*state->context, module);
#ifdef PAL_NATIVE_MODEL_SERVICE
        portal::export_compile_model_retry_policy(*state->context, module,
                                                  ::pal::native_v1::model::retry::compile);
        portal::export_compile_model_recovery_policy(
            *state->context, module, ::pal::native_v1::model::recovery_policy::compile);
        portal::export_model_recovery_committed_tools(
            *state->context, module,
            ::pal::native_v1::model::recovery_policy::response_committed_tools);
        portal::export_compile_retained_request_policy(
            *state->context, module, ::pal::native_v1::model::policy::compile_retained);
        portal::export_compile_request_policy(*state->context, module,
                                              ::pal::native_v1::model::policy::compile);
        portal::export_resolve_effort_setting(
            *state->context, module, ::pal::native_v1::model::policy::resolve_effort_setting);
        portal::export_settle_budget_count(*state->context, module,
                                           ::pal::native_v1::model::settle_budget_count);
        portal::export_read_compact_prefix(*state->context, module,
                                           portal::pal_live::read_compact_prefix);
        portal::export_select_compact_prefix(*state->context, module,
                                             portal::pal_live::select_compact_prefix);
        // Capture the interpreter's decimal classification at bootstrap, never on
        // the FF lane or in the first compact attempt.
        (void)portal::model_host_py_detail::compact_decimals();
        portal::export_seal_compact_marker(*state->context, module,
                                           portal::pal_live::seal_compact_marker);
        portal::export_bound_compact_marker(*state->context, module,
                                            portal::pal_live::bound_compact_marker);
        portal::export_read_compact_marker_fields(*state->context, module,
                                                  portal::pal_live::read_compact_marker_fields);
        portal::export_read_compact_marker_prefix(*state->context, module,
                                                  portal::pal_live::read_compact_marker_prefix);
        portal::export_read_compact_output(*state->context, module,
                                           portal::pal_live::read_compact_output);
        portal::exports::RecoveryTransaction::register_all(*state->context, module);
        portal::exports::CompactAdmission::register_all(*state->context, module);
        portal::export_prepare_replay_policy(*state->context, module,
                                             portal::pal_live::prepare_replay_policy);
        portal::export_prepare_model_mount(*state->context, module,
                                           portal::pal_live::prepare_model_mount);
        portal::exports::ModelHost::register_all(*state->context, module);
        portal::exports::RoleModelRead::register_all(*state->context, module);
        portal::exports::RoleEndpointView::register_all(*state->context, module);
        portal::export_select_role_output_override(
            *state->context, module, ::pal::native_v1::model::role_endpoint_view::select_override);
        portal::exports::RoleSettings::register_all(*state->context, module);
        portal::exports::RoleSemanticReceipt::register_all(*state->context, module);
        portal::exports::RoleSemanticAuxiliary::register_all(*state->context, module);
        portal::exports::ManagerReplayLedger::register_all(*state->context, module);
        portal::export_compile_role_replay_proof(
            *state->context, module, ::pal::native_v1::model::role_replay_proof::compile);
        portal::export_compile_model_mount_options(*state->context, module,
                                                   ::pal::native_v1::model::mount_options::compile);
        portal::export_compile_model_catalogue_facts(
            *state->context, module, ::pal::native_v1::model::catalogue_facts::compile);
        portal::export_compile_model_configuration_identity(
            *state->context, module, ::pal::native_v1::model::role_model_identity::configuration);
        portal::export_compile_role_endpoint_fingerprint(
            *state->context, module, ::pal::native_v1::model::role_model_identity::fingerprint);
        portal::export_compile_role_session_scope(
            *state->context, module, ::pal::native_v1::model::role_model_identity::scope);
        portal::export_compile_model_route_origin(*state->context, module,
                                                  ::pal::native_v1::model::route_origin::compile);
        portal::export_compile_model_replay_catalogue(
            *state->context, module, ::pal::native_v1::model::replay_catalogue::compile);
        portal::export_select_role_endpoint_assignment(
            *state->context, module, ::pal::native_v1::model::role_endpoint_admission::select);
        portal::export_verify_role_endpoint_assignment(
            *state->context, module, ::pal::native_v1::model::role_endpoint_admission::verify);
        portal::export_verify_role_request_envelope(
            *state->context, module, ::pal::native_v1::model::role_request_admission::envelope);
        portal::export_compile_role_request_options(
            *state->context, module, ::pal::native_v1::model::role_request_admission::options);
        portal::export_verify_role_request_auxiliary(
            *state->context, module, ::pal::native_v1::model::role_request_admission::auxiliary);
        portal::export_verify_role_request_body(
            *state->context, module, ::pal::native_v1::model::role_request_admission::body);
        portal::export_verify_role_request_successor(
            *state->context, module, ::pal::native_v1::model::role_request_admission::successor);
        portal::export_verify_role_request_timeout(
            *state->context, module, ::pal::native_v1::model::role_request_admission::timeout);
        portal::export_compile_role_metadata_bind(*state->context, module,
                                                  ::pal::native_v1::model::role_metadata::bind);
        portal::export_compile_role_metadata_prepare(
            *state->context, module, ::pal::native_v1::model::role_metadata::prepare);
        constexpr int role_semantic_aux_version =
            ::pal::native_v1::model::role_semantic_aux::contract_version;
        constexpr int manager_replay_version =
            ::pal::native_v1::model::manager_replay::contract_version;
        constexpr int role_replay_proof_version =
            ::pal::native_v1::model::role_replay_proof::contract_version;
        constexpr int role_identity_version =
            ::pal::native_v1::model::role_model_identity::contract_version;
        constexpr int route_origin_version =
            ::pal::native_v1::model::route_origin::contract_version;
        constexpr int mount_options_version =
            ::pal::native_v1::model::mount_options::contract_version;
        constexpr int catalogue_facts_version =
            ::pal::native_v1::model::catalogue_facts::contract_version;
        constexpr int configuration_identity_version =
            ::pal::native_v1::model::role_model_identity::configuration_version;
        constexpr int replay_catalogue_version =
            ::pal::native_v1::model::replay_catalogue::contract_version;
        constexpr int role_endpoint_admission_version =
            ::pal::native_v1::model::role_endpoint_admission::contract_version;
        constexpr int role_request_admission_version =
            ::pal::native_v1::model::role_request_admission::contract_version;
        constexpr int role_metadata_version =
            ::pal::native_v1::model::role_metadata::contract_version;
        constexpr int role_semantic_version =
            ::pal::native_v1::model::role_semantic::contract_version;
        constexpr int role_settings_version =
            ::pal::native_v1::model::role_settings::contract_version;
        constexpr int role_local_effort_version =
            ::pal::native_v1::model::role_settings::effort_contract_version;
        constexpr int role_usage_version =
            ::pal::native_v1::model::role_data::usage_contract_version;
        constexpr int role_model_read_version =
            ::pal::native_v1::model::role_read::contract_version;
        constexpr int role_endpoint_view_version =
            ::pal::native_v1::model::role_endpoint_view::contract_version;
        constexpr int role_output_override_version =
            ::pal::native_v1::model::role_endpoint_view::override_contract_version;
        constexpr int role_model_observe_version =
            ::pal::native_v1::model::role_read::observation_contract_version;
        constexpr int model_enabled = 1;
#else
        constexpr int model_enabled = 0;
        constexpr int role_model_read_version = 0;
        constexpr int role_endpoint_view_version = 0;
        constexpr int role_output_override_version = 0;
        constexpr int role_model_observe_version = 0;
        constexpr int role_settings_version = 0;
        constexpr int role_local_effort_version = 0;
        constexpr int role_usage_version = 0;
        constexpr int role_semantic_version = 0;
        constexpr int role_semantic_aux_version = 0;
        constexpr int manager_replay_version = 0;
        constexpr int role_replay_proof_version = 0;
        constexpr int role_identity_version = 0;
        constexpr int route_origin_version = 0;
        constexpr int mount_options_version = 0;
        constexpr int catalogue_facts_version = 0;
        constexpr int configuration_identity_version = 0;
        constexpr int replay_catalogue_version = 0;
        constexpr int role_endpoint_admission_version = 0;
        constexpr int role_request_admission_version = 0;
        constexpr int role_metadata_version = 0;
#endif
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
        portal::exports::HistoryTable::register_all(*state->context, module);
        portal::exports::CompactCheckpoint::register_all(*state->context, module);
        portal::exports::MemoryCandidateNormalizer::register_all(*state->context, module);
        portal::exports::MemoryRecall::register_all(*state->context, module);
        portal::exports::RoleCheckpointAuthentication::register_all(*state->context, module);
        portal::exports::RoleCheckpointReplay::register_all(*state->context, module);
        portal::exports::RoleMemorySourceValidation::register_all(*state->context, module);
        portal::exports::RoleRecallLedger::register_all(*state->context, module);
        portal::exports::ArtifactReadRepository::register_all(*state->context, module);
        portal::exports::ArtifactWriteRepository::register_all(*state->context, module);
        portal::exports::MemoryReviewStore::register_all(*state->context, module);
        portal::exports::MemoryReviewState::register_all(*state->context, module);
        portal::export_pin_interjection_body(*state->context, module,
                                             portal::pal_live::pin_interjection_body);
        portal::export_read_interjection_body(*state->context, module,
                                              portal::pal_live::read_interjection_body);
        portal::export_read_submission(*state->context, module, portal::pal_live::read_submission);
        portal::export_read_tool_references(*state->context, module,
                                            portal::pal_live::read_tool_references);
        portal::export_read_cold_recovery_references(
            *state->context, module, portal::pal_live::read_cold_recovery_references);
        portal::export_complete_frozen_source(*state->context, module,
                                              portal::pal_live::complete_frozen_source);
        portal::export_read_frozen_turn(*state->context, module,
                                        portal::pal_live::read_frozen_turn);
        portal::export_read_frozen_archive(*state->context, module,
                                           portal::pal_live::read_frozen_archive);
        portal::export_prepare_frozen_archive(*state->context, module,
                                              portal::pal_live::prepare_frozen_archive);
        portal::export_read_reset_recovery(*state->context, module,
                                           portal::pal_live::read_reset_recovery);
        portal::export_read_checkpoint_payload(*state->context, module,
                                               portal::pal_live::read_checkpoint_payload);
        portal::export_read_diagnostic_right(*state->context, module,
                                             portal::pal_live::read_diagnostic_right);
        portal::export_read_frozen_ids(*state->context, module, portal::pal_live::read_frozen_ids);
        portal::export_project_frozen_compact(*state->context, module,
                                              portal::pal_live::project_frozen_compact);
        portal::export_insert_pinned_compact_seed(*state->context, module,
                                                  portal::pal_live::insert_pinned_compact_seed);
        portal::export_insert_compact_seed(*state->context, module,
                                           portal::pal_live::insert_compact_seed);
        portal::export_read_compact_input(*state->context, module,
                                          portal::pal_live::read_compact_input);
        portal::export_read_frozen_compact_refs(*state->context, module,
                                                portal::pal_live::read_frozen_compact_refs);
        portal::export_compact_conversation_ids(*state->context, module,
                                                portal::pal_live::compact_input_conversation_ids);
        portal::export_compose_history_ranges(*state->context, module,
                                              portal::pal_live::compose_history_ranges);
        portal::export_plan_warm_suffix(*state->context, module,
                                        portal::pal_live::plan_warm_suffix);
        portal::export_read_selected_turn(*state->context, module,
                                          portal::pal_live::read_selected_turn);
        portal::export_read_selected_metadata(*state->context, module,
                                              portal::pal_live::read_selected_metadata);
        portal::export_read_selected_message(*state->context, module,
                                             portal::pal_live::read_selected_message);
        portal::export_read_control_seed(*state->context, module,
                                         portal::pal_live::read_control_seed);
        constexpr int payload_enabled = 1;
        constexpr int role_checkpoint_auth_version =
            ::pal::native_v1::history::role_checkpoint_auth::contract_version;
        constexpr int role_checkpoint_replay_version =
            ::pal::native_v1::history::role_checkpoint_replay::contract_version;
        constexpr int role_memory_source_version =
            ::pal::native_v1::history::role_memory_source::contract_version;
        constexpr int role_recall_ledger_version =
            ::pal::native_v1::history::role_recall::contract_version;
        constexpr int artifact_read_version =
            ::pal::native_v1::artifact::read_repository::contract_version;
        constexpr int artifact_write_version =
            ::pal::native_v1::artifact::read_repository::write_contract_version;
#else
        constexpr int payload_enabled = 0;
        constexpr int role_checkpoint_auth_version = 0;
        constexpr int role_checkpoint_replay_version = 0;
        constexpr int role_memory_source_version = 0;
        constexpr int role_recall_ledger_version = 0;
        constexpr int artifact_read_version = 0;
        constexpr int artifact_write_version = 0;
#endif
#ifdef PAL_NATIVE_HTTP
        constexpr int http_enabled = 1;
#else
        constexpr int http_enabled = 0;
#endif
#ifdef PAL_NATIVE_MODEL_HOST_NOEXCEPT
        constexpr int model_noexcept = 1;
#else
        constexpr int model_noexcept = 0;
#endif
        if (PyModule_AddIntConstant(object, "OWNER_EVENT_REFS_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_SELECTION_COMMIT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PENDING_CONTROL_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "CONTROL_ROUTES_ENABLED", 2) != 0 ||
            PyModule_AddIntConstant(object, "CONTROL_LEXER_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "CONTROL_EVENT_GRAMMAR_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "CONTROL_INTERACTION_GRAMMAR_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "CONTROL_SCOPE_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "REGISTERED_USER_INPUT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "USER_ASYNC_ADMISSION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "CHANNEL_PREVIEW_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PERSISTENCE_V2_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PERSISTENCE_NATIVE_MASTER_KEY_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PERSISTENCE_ARCHIVE_LANE_ENABLED", 2) != 0 ||
            PyModule_AddIntConstant(object, "PERSISTENCE_ASYNC_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "IDENTITY_PROJECTION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "IDENTITY_REPOSITORY_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_DATA_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_GRAPH_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_REGISTRATION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_MEMBERSHIP_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_CLEANUP_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_ATTACH_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_BATCH_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_MANAGEMENT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_RETIREMENT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_SCOPE_CLEANUP_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_PUBLICATION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PLUGIN_SCOPE_ROLLBACK_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "CHANNEL_DATA_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "RESIDENT_IDENTITY_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "RESIDENT_CHECKLIST_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "SERVICE_LOG_REDACTION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "RUNTIME_CONFIG_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "RUNTIME_CONFIG_OWNER_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PERSISTENCE_SNAPSHOT_AUTHORITY_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PERSISTENCE_RECOVERY_VIEW_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PERSISTENCE_TYPED_SHELL_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED", 5) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_FENCE_RECOVERY_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_CATALOGUE_INIT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_CATALOGUE_METADATA_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_SWAP_STORE_ENABLED", 4) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_SWAP_PRECOMMIT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_GENERATION_IMPORT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_GENERATION_DATA_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_GENERATION_REINDEX_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_EMBEDDING_CONFIGURATION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_EMBEDDING_JOURNAL_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_EMBEDDING_RESUME_ENABLED", 2) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_REVISION_ARCHIVE_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_GENERATION_RETENTION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_MEMORY_BINDING_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_GENERATION_LIFECYCLE_ENABLED", 3) != 0 ||
            PyModule_AddIntConstant(object, "PERSISTENCE_TYPED_MEMORY_METADATA_ENABLED", 2) != 0 ||
            PyModule_AddIntConstant(object, "ARCHIVE_MEMBERSHIP_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "ARCHIVE_OUTBOX_ENABLED", 11) != 0 ||
            PyModule_AddIntConstant(object, "ARCHIVE_RANGE_ENABLED", 2) != 0 ||
            PyModule_AddIntConstant(object, "RESIDENT_MANIFEST_ENABLED", 7) != 0 ||
            PyModule_AddIntConstant(object, "RESIDENT_SNAPSHOT_TRANSACTION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "REPLY_STREAM_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "FROZEN_MODEL_TOOLS_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_NOEXCEPT_ENABLED", model_noexcept) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_BATCH_SERIES_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_REPLAY_GUARD_PIN_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_BUDGET_SURFACE_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_BOUNDARY_PROFILE_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_PRESENTATION_POLL_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_FILTERED_PRESENTATION_POLL_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_PREVIEW_COMMITS_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_MOUNT_PIN_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_SERVICE_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_MODEL_READ_ENABLED", role_model_read_version) !=
                0 ||
            PyModule_AddIntConstant(object, "ROLE_ENDPOINT_VIEW_ENABLED",
                                    role_endpoint_view_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_OUTPUT_OVERRIDE_ENABLED",
                                    role_output_override_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_MODEL_OBSERVE_ENABLED",
                                    role_model_observe_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_SETTINGS_ENABLED", role_settings_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_LOCAL_EFFORT_ENABLED",
                                    role_local_effort_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_USAGE_LEDGER_ENABLED", role_usage_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_SEMANTIC_RECEIPT_ENABLED",
                                    role_semantic_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_SEMANTIC_AUX_ENABLED",
                                    role_semantic_aux_version) != 0 ||
            PyModule_AddIntConstant(object, "MANAGER_REPLAY_LEDGER_ENABLED",
                                    manager_replay_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_REPLAY_PROOF_ENABLED",
                                    role_replay_proof_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_MODEL_IDENTITY_ENABLED", role_identity_version) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_ROUTE_ORIGIN_ENABLED", route_origin_version) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_MOUNT_OPTIONS_ENABLED", mount_options_version) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_CATALOGUE_FACTS_ENABLED",
                                    catalogue_facts_version) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_CONFIGURATION_IDENTITY_ENABLED",
                                    configuration_identity_version) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_REPLAY_COMPATIBILITY_VIEW_ENABLED",
                                    replay_catalogue_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_ENDPOINT_ADMISSION_ENABLED",
                                    role_endpoint_admission_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_REQUEST_ADMISSION_ENABLED",
                                    role_request_admission_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_SEMANTIC_METADATA_ENABLED",
                                    role_metadata_version) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_ROOT_INSTRUCTIONS_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_RETRY_POLICY_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_RETRY_DELAY_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_KEEPALIVE_ACCOUNT_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_RETAINED_MARKER_KEEPALIVE_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_CACHE_LIFETIME_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_BINDING_POLICY_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_TYPED_BINDING_POLICY_ENABLED",
                                    model_enabled ? 4 : 0) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_SWITCH_ASSESSMENT_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_SETTINGS_STORE_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_SETTINGS_SNAPSHOT_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_CACHE_CONFIGURATION_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_EFFORT_SETTINGS_OWNER_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_EFFORT_SETTINGS_BATCH_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_SELECTION_SETTINGS_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_SELECTION_TRANSACTION_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_ENDPOINT_CONFIGURATION_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_ENDPOINT_CATALOG_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_ENDPOINT_CATALOG_REVISION_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_CATALOGUE_VIEW_ENABLED",
                                    model_enabled ? 2 : 0) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_CATALOGUE_CACHE_SNAPSHOT_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_CATALOGUE_REMINDER_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_CATALOGUE_METADATA_ENABLED",
                                    model_enabled ? 3 : 0) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_USAGE_LEDGER_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_INITIAL_COUNT_SETTLEMENT_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_ANCHOR_SOURCE_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_LOGICAL_RETRY_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_RECOVERY_TRANSFORM_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_RECOVERY_TRANSACTION_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_RECOVERY_BINDING_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_RECOVERY_REQUEST_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_RECOVERY_BUDGET_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_RECOVERY_PROGRAM_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_GENERATION_USAGE_OWNER_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_GENERATION_LOGICAL_LEDGER_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_GENERATION_CALL_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_SHAPE_POLICY_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_ANTHROPIC_SCOPE_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_AUTOMATIC_CACHE_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_RESPONSE_MARKER_WIRE_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_RESPONSE_MARKER_EVIDENCE_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_RESPONSE_PROVIDER_EVIDENCE_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_RESPONSE_COMPLETE_EVIDENCE_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_FAILURE_FRAME_CAPTURE_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_WIRE_DIAGNOSTICS_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPACT_CACHE_MARKERS_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_MARKER_AUX_MOUNT_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPLETION_MARKER_WIRE_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPLETION_MARKER_EVIDENCE_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPLETION_WIRE_DIAGNOSTICS_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPLETION_PROVIDER_EVIDENCE_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_BUDGET_POLICY_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPACT_SLOTS_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_PINNED_MESSAGE_SLOTS_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPACT_SUCCESSOR_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPACT_REPLAY_OWNER_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_ANTHROPIC_ECONOMIC_WIRE_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_ANTHROPIC_ACCEPTANCE_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_ANTHROPIC_SCOPE_RETIREMENT_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_ANTHROPIC_LEDGER_OBSERVATION_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_ANTHROPIC_KEEPALIVE_HOST_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_ANTHROPIC_COMPACT_CLAIM_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_ANTHROPIC_PROVIDER_EVIDENCE_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_GEMINI_PROVIDER_EVIDENCE_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_VISION_PROJECTION_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_API_KEY_ACCESS_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_SUBSCRIPTION_ACCESS_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_USER_SELECTION_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_SECRET_STORE_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_TRANSPORT_RETIREMENT_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_GENERATION_CONTEXT_ENABLED", model_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "MODEL_ANTHROPIC_WIRE_DIAGNOSTICS_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPACT_MARKER_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPACT_PREPARE_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPACT_SUBMIT_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COMPACT_OWNER_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_SOURCE_PRICE_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_AUX_INPUT_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_GENERATE_INPUT_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_USAGE_PREFIX_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_COUNT_INPUT_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_BUDGET_COUNT_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HTTP_IDLE_TIMEOUT_ENABLED", http_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HTTP_ENABLED", http_enabled) != 0 ||
            PyModule_AddIntConstant(object, "WS_ENABLED", http_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_CUT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_CUT_CHECKPOINT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_RUN_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_PAYLOAD_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_PROJECTION_FACTS_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_INITIAL_SNAPSHOT_REFERENCES_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_COMPACT_REFERENCES_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_CONVERSATION_MEMBERSHIP_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_CONVERSATION_STAMPS_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_LEGACY_PREAMBLE_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_SCOPED_PROMPT_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_GENERATION_FACTS_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_EFFORT_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_TOOL_SUCCESS_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_PREAMBLE_BATCH_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_PREAMBLE_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_CONTEXT_FACTS_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_SELECTION_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_SELECTION_IDENTITY_ENABLED",
                                    payload_enabled ? 2 : 0) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_SELECTED_SEED_ENABLED",
                                    payload_enabled && model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_CONTINUITY_ANCHOR_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_CONTROL_SELECTION_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_SUBMISSION_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_MIXED_SOURCE_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_COMPACT_PREFIX_ENABLED",
                                    model_enabled && payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_COMPACT_SUCCESSOR_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_FROZEN_COMPACT_INPUT_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_FROZEN_COMPACT_REFS_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_COMPACT_PROJECTION_FACTS_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_RANGE_COMPOSITION_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_WARM_SUFFIX_ENABLED",
                                    payload_enabled ? 2 : 0) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_PINNED_RANGE_ENABLED",
                                    model_enabled && payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_FROZEN_SOURCE_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_FROZEN_ARCHIVE_ENABLED",
                                    payload_enabled ? 2 : 0) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_ARCHIVE_REFERENCE_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_RESET_ARCHIVE_ENABLED",
                                    payload_enabled ? 3 : 0) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_ARCHIVE_CHECKPOINT_ENABLED",
                                    payload_enabled ? 7 : 0) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_FROZEN_SPAN_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_DIAGNOSTIC_RIGHT_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_BOUNDARY_READ_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_COMPACT_RESTRICTION_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_COMPACT_INSTALL_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_REFERENCE_BATCH_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_INTERJECTION_PROJECTION_ENABLED",
                                    payload_enabled && model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_ACTIVE_PROJECTION_ENABLED",
                                    payload_enabled && model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_SCOPED_PROJECTION_ENABLED",
                                    payload_enabled && model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_CONTROL_PROJECTION_ENABLED",
                                    payload_enabled && model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "NATIVE_ACCEPTED_OUTPUT_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "TERMINAL_ANSWER_CLASSIFICATION_ENABLED",
                                    model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "NATIVE_BATCH_PIN_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_RIGHT_PIN_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MODEL_RESPONSE_PIN_ENABLED", model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_RESPONSE_PIN_ENABLED",
                                    payload_enabled && model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_DELTA_PIN_ENABLED",
                                    payload_enabled && model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_TOOL_MUTATION_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_TOOL_HINT_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_TYPED_TOOL_RESULT_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_OPENING_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_REGISTERED_OPENING_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "REGISTERED_INTERJECTION_BODY_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_INTERJECTION_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_CONTEXT_MUTATION_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_TOOL_CONTEXT_ENABLED",
                                    payload_enabled && model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_CANDIDATE_NORMALIZER_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_CHECKPOINT_AUTH_ENABLED",
                                    role_checkpoint_auth_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_CHECKPOINT_REPLAY_ENABLED",
                                    role_checkpoint_replay_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_MEMORY_SOURCE_ENABLED",
                                    role_memory_source_version) != 0 ||
            PyModule_AddIntConstant(object, "ROLE_RECALL_LEDGER_ENABLED",
                                    role_recall_ledger_version) != 0 ||
            PyModule_AddIntConstant(object, "ARTIFACT_READ_REPOSITORY_ENABLED",
                                    artifact_read_version) != 0 ||
            PyModule_AddIntConstant(object, "ARTIFACT_WRITE_REPOSITORY_ENABLED",
                                    artifact_write_version) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_RECALL_ENABLED", payload_enabled ? 1 : 0) !=
                0 ||
            PyModule_AddIntConstant(object, "MEMORY_REVIEW_STORE_ENABLED",
                                    payload_enabled ? 2 : 0) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_REVIEW_COORDINATOR_ENABLED",
                                    payload_enabled ? 1 : 0) != 0 ||
            PyModule_AddIntConstant(object, "MEMORY_REVIEW_STATE_ENABLED",
                                    payload_enabled ? 5 : 0) != 0 ||
            PyModule_AddIntConstant(object, "COMPACT_CHECKPOINT_ENABLED",
                                    payload_enabled ? 2 : 0) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_PROMPT_PLAN_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_TEXT_CONTEXT_DIGEST_ENABLED",
                                    payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_RECORD_ACTION_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_REPLAY_REPAIR_ENABLED",
                                    payload_enabled && model_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_COLD_RECORD_ENABLED",
                                    payload_enabled ? 7 : 0) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_ACTIVE_RECORD_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_REFERENCE_TURN_ID_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_ROUND_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "HISTORY_CHECKPOINT_DELTA_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_CHECKPOINT_PIN_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "HISTORY_RESTORE_ROOT_ENABLED", payload_enabled) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_ROUTES_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_CATALOG_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_CATALOG_PRESENTATION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "TURN_STAGNATION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "TURN_STAGNATION_AUTHORED_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "TURN_STAGNATION_ACCEPTED_ENABLED", payload_enabled) !=
                0 ||
            PyModule_AddIntConstant(object, "L3_DIRECTORY_ENABLED", 4) != 0 ||
            PyModule_AddIntConstant(object, "MODULE_ROSTER_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MODULE_BACKGROUND_GATE_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PORT_ROSTER_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MODULE_PUBLICATION_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "MODULE_LIFECYCLE_DIRECTORY_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PROMPT_FRAGMENT_REGISTRY_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "FROZEN_TOOL_SURFACE_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PROMPT_LAYOUT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PROMPT_FRAGMENT_ORDER_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "PROMPT_SURFACE_ENABLED", 2) != 0 ||
            PyModule_AddIntConstant(object, "PROMPT_TEXT_RENDER_ENABLED", 2) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_RANK_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_LOGICAL_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_FILE_REGISTRY_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_FILE_REGISTRY_SCOPE_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_FILE_COMMIT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_FILE_IO_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_FILE_READ_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_FILE_TEXT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_FILE_ASYNC_ENABLED", 2) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_FILE_CANCEL_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_SNAPSHOT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_SNAPSHOT_RESTORE_CONTRACT", 2) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_SNAPSHOT_CAPTURE_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_SNAPSHOT_REAP_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_SNAPSHOT_SWEEP_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_SNAPSHOT_PREVIEW_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_GATE_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_REGISTRY_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_WORKER_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_RESULT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EXECUTION_OUTPUT_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "EFFECT_VALUES_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "TURN_FINALIZATION_OWNER_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "ROUND_RESOURCE_OWNER_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "TURN_POSITION_OWNER_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "RESIDENT_CONTROL_FACTS_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "RESIDENT_VIEW_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "NOTICE_VALUES_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "OWNER_VALUES_ENABLED", 1) != 0 ||
            PyModule_AddIntConstant(object, "CONTRACT_VERSION", 2) != 0) {
            Py_DECREF(object);
            return nullptr;
        }
        return object;
    } catch (portal::py_backend::python_error const& error) {
        Py_DECREF(object);
        error.restore();
        return nullptr;
    } catch (std::exception const& error) {
        Py_DECREF(object);
        PyErr_SetString(PyExc_RuntimeError, error.what());
        return nullptr;
    } catch (...) {
        Py_DECREF(object);
        PyErr_SetString(PyExc_RuntimeError, "native resident export failed");
        return nullptr;
    }
}
