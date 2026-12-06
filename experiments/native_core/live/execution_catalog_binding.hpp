#pragma once
#include "discovery_catalog.hpp"
#include "frozen_surface.hpp"
#ifdef PAL_NATIVE_MODEL_SERVICE
#include "pal_native/prompt_ir.hpp"
#endif
namespace portal::pal_live {
bool catalog_word_alnum(std::uint32_t scalar) noexcept;
class FrozenToolSurface {
    const ::pal::native_v1::execution::FrozenSurface surface_;

  public:
    explicit FrozenToolSurface(::pal::native_v1::execution::SurfaceManifest manifest)
        : surface_(std::move(manifest)) {}
    ::pal::native_v1::execution::SurfaceReceipt status() const {
        return surface_.status();
    }
    ::pal::native_v1::execution::SurfaceReceipt
    validate(::pal::native_v1::execution::SurfaceManifest manifest) const {
        return surface_.validate(std::move(manifest));
    }
#ifdef PAL_NATIVE_MODEL_SERVICE
    ::pal::native_v1::ir::Result<::pal::native_v1::ir::ToolBatch> model_tools() const {
        namespace ir = ::pal::native_v1::ir;
        if (surface_.status().code != ::pal::native_v1::execution::SurfaceCode::ok)
            return ir::Error{ir::ErrorKind::schema, "invalid frozen tool surface"};
        return ir::NativeValues::seal_provider_tools(surface_.contracts());
    }
#endif
    ::pal::native_v1::execution::CatalogBatch contracts() const {
        using namespace ::pal::native_v1::execution;
        if (surface_.status().code != SurfaceCode::ok)
            return {CatalogCode::invalid_manifest, {}};
        return {CatalogCode::ok, surface_.contracts()};
    }
};
class ExecutionCatalog {
    const ::pal::native_v1::execution::DiscoveryCatalog catalog_;

  public:
    explicit ExecutionCatalog(::pal::native_v1::execution::CatalogManifest manifest)
        : catalog_(std::move(manifest)) {}
    ::pal::native_v1::execution::CatalogBuild build_receipt() const noexcept {
        return catalog_.build_receipt();
    }
    ::pal::native_v1::execution::CatalogSelection
    select(::pal::native_v1::execution::CatalogQuery query) const {
        return catalog_.select(std::move(query));
    }
    ::pal::native_v1::execution::CatalogPayload payload(std::string const& alias, int kind) const {
        return catalog_.payload(alias, kind);
    }
    ::pal::native_v1::execution::CatalogBatch provider_batch() const {
        return catalog_.provider_batch();
    }
    ::pal::native_v1::execution::CatalogDomainBatch domain_rows() const {
        return catalog_.domain_rows();
    }
    ::pal::native_v1::execution::CatalogTextProjection domain_prompt() const {
        return catalog_.domain_prompt();
    }
    ::pal::native_v1::execution::CatalogTextProjection
    resolve_domain(::pal::native_v1::execution::CatalogText value) const {
        return catalog_.resolve_domain(std::move(value));
    }
    ::pal::native_v1::execution::CatalogProjectedText
    project_text(::pal::native_v1::execution::CatalogText value) const {
        return catalog_.project_text(std::move(value), catalog_word_alnum);
    }
};
}
