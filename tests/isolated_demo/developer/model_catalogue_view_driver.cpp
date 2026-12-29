#include "endpoint_configuration_service.hpp"
#include "mount_options.hpp"
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error "Catalogue view must compile without exceptions"
#endif
namespace m = pal::native_v1::model;
namespace ir = pal::native_v1::ir;

m::HostEndpointFacts endpoint(std::string id, std::string shape, std::string model) {
    m::HostEndpointFacts result{id, "digest-" + id, "origin-" + id};
    result.replay_policy = m::replay::Policy{{std::move(shape), std::move(id), std::move(model)},
                                             result.replay_origin,
                                             {},
                                             {},
                                             {},
                                             false};
    return result;
}
int main() {
    std::string origin(64, 'a');
    m::mount_options::Input mount{
        true,
        R"({"vision":true,"response_keepalive":true,"compact_cache_marker_policy":{"empty_scope":"pal:resident"}})",
        origin,
        "detached",
        {"shape", "endpoint", "model"},
        {{"shape", "endpoint", "model"}, {"shape", "old", "model"}},
        {{"old", origin}}};
    auto compiled_mount = m::mount_options::compile(mount);
    if (compiled_mount.code != m::mount_options::Code::ok)
        return 129;
    auto mount_value = ir::parse_json(compiled_mount.options);
    if (!std::holds_alternative<ir::Json>(mount_value))
        return 130;
    auto& mount_options = std::get<ir::Json>(mount_value);
    if (mount_options.contains("response_keepalive") ||
        mount_options["compact_cache_marker_policy"]["empty_scope"] != "detached" ||
        mount_options["replay_aliases"] != ir::Json::array({"old"}))
        return 131;
    mount.cold_options = R"({"replay_bindings":[["shape","foreign","model"]]})";
    if (m::mount_options::compile(mount).code != m::mount_options::Code::replay_conflict)
        return 132;

    auto capture = m::reminder::Capture{{{1, 1, "endpoint", "digest"},
                                         "binding",
                                         {"provider", "model", "shape", "url", "auth", "http"}},
                                        "epoch",
                                        51,
                                        10.};
    m::GenerationEvidence empty_evidence;
    auto local = m::reminder::prepared(capture, &empty_evidence);
    if (local.estimate != 51 || !local.source.lifetime.requested_ttls.empty())
        return 108;
    m::GenerationEvidence marker;
    marker.markers.emplace();
    marker.markers->estimated_context_tokens = 141;
    marker.markers->points.resize(2);
    auto response = m::reminder::prepared(capture, &marker);
    if (response.estimate != 141 ||
        response.source.lifetime.requested_ttls != std::vector<std::string>{"30m", "30m"})
        return 109;
    m::GenerationEvidence anthropic;
    anthropic.anthropic.emplace();
    anthropic.anthropic->estimated_context_tokens = 171;
    if (!anthropic.anthropic->plan.points.push(
            {m::anthropic_cache::Label::stable, m::anthropic_cache::Ttl::hour, {}}) ||
        !anthropic.anthropic->plan.points.push({m::anthropic_cache::Label::frontier_candidate,
                                                m::anthropic_cache::Ttl::five_minutes,
                                                {}}))
        return 110;
    auto economic = m::reminder::prepared(capture, &anthropic);
    if (economic.estimate != 171 ||
        economic.source.lifetime.requested_ttls != std::vector<std::string>{"1h", "5m"})
        return 111;
    m::usage::Facts facts;
    if (m::reminder::input_reported(&facts))
        return 112;
    facts.reported = true;
    facts.legacy_unknown = true;
    if (m::reminder::input_reported(&facts))
        return 113;
    facts.input = 1;
    if (!m::reminder::input_reported(&facts))
        return 114;
    facts.input = 0;
    facts.fields.emplace_back("input_tokens");
    if (!m::reminder::input_reported(&facts))
        return 115;
    auto observed = m::reminder::successful(
        std::move(economic), {300, m::CacheLifetimeSource::request, {}}, 12., "time", false, 0);
    if (observed.basis.ttl != 300 || observed.basis.source != "request_cache_ttl" ||
        observed.basis.estimate != 171 || observed.basis.scope != "pal:resident" ||
        observed.input_reported)
        return 116;

    ir::Usage paid;
    paid.input_tokens = 1000;
    paid.cached_input_tokens = 800;
    paid.cache_write_input_tokens = 100;
    paid.uncached_input_tokens = 100;
    paid.output_tokens = 5;
    paid.reported_fields = {"input_tokens", "cached_input_tokens", "cache_write_input_tokens",
                            "output_tokens"};
    if (m::reminder::paid_usage(&paid))
        return 120; // not a terminal usage receipt
    paid.final = true;
    auto settled = m::reminder::paid_usage(&paid);
    if (!settled || settled->cached != 800 || settled->written != 100 || settled->cost_reported)
        return 121;
    paid.reported_fields.pop_back();
    if (m::reminder::paid_usage(&paid))
        return 122; // no output counter
    paid.reported_fields.emplace_back("output_tokens");
    paid.uncached_input_tokens = 99;
    if (m::reminder::paid_usage(&paid))
        return 123; // contradictory partition
    paid.uncached_input_tokens = 100;
    paid.usage_anomaly = "fixture";
    if (m::reminder::paid_usage(&paid))
        return 124;
    paid.usage_anomaly.clear();
    paid.cached_input_tokens = -1;
    if (m::reminder::paid_usage(&paid))
        return 125;
    {
        m::EndpointConfigurationService routes(11);
        auto route = endpoint("active", "responses", "model");
        route.declared_levels = {"low", "high"};
        route.replay_policy->levels = {"low", "high"};
        route.replay_policy->aliases = {"old", "foreign"};
        route.replay_policy->accepted = {{"responses", "old", "model"},
                                         {"responses", "foreign", "other"}};
        route.replay_policy->updates = route.supports_effort_updates = true;
        route.effort_append = {{"high", {"low", "medium", "high"}}, {"medium", {"low"}}};
        if (routes.commit(routes.prepare({0, {route}})).code != m::HostCatalogCode::ok)
            return 133;
        auto facts = routes.effort_route("active");
        if (!facts || !facts->updates ||
            facts->endpoints != std::vector<std::string>{"active", "old"} ||
            facts->append_from.size() != 1 || facts->append_from.front().first != "high" ||
            facts->append_from.front().second != std::vector<std::string>{"low", "high"} ||
            routes.effort_route("old"))
            return 134;
    }
    m::EndpointConfigurationService owner(1);
    auto a = endpoint("a", "fixture-shape", "first");
    auto b = endpoint("b", "other-shape", "second");
    a.cache_declaration = m::HostCacheDeclaration{"fixture", "", ir::Json::object()};
    b.cache_declaration = m::HostCacheDeclaration{"fixture",
                                                  "https://fixture.invalid",
                                                  {{"enabled", false},
                                                   {"origin", "old"},
                                                   {"generation", "old"},
                                                   {"opaque", {{"wide", std::uint64_t(1) << 63}}}}};
    auto observer_binding = std::string(64, 'a');
    a.cache_declaration->reminder = m::HostCacheReminderDeclaration{"implicit", observer_binding};
    b.cache_declaration->reminder =
        m::HostCacheReminderDeclaration{"disabled", std::string(64, 'b')};
    a.replay_policy->accepted.insert(a.replay_policy->target);
    a.replay_policy->accepted.insert(b.replay_policy->target);
    a.public_declaration =
        m::HostPublicMetadataDeclaration{{true, false, true, false, false},
                                         true,
                                         {b.replay_policy->target, a.replay_policy->target}};
    b.public_declaration =
        m::HostPublicMetadataDeclaration{{false, false, false, false, false}, false, {}};
    auto opaque = std::string("{\"wide\":1") + std::string(400, '0') + "}";
    a.public_declaration->presentation =
        ir::Json{{"context_window", "100000"},
                 {"max_output_tokens", "4096"},
                 {"max_output_tokens_upper_limit", "184467440737095516160"},
                 {"supports_streaming", true},
                 {"supports_tools", true},
                 {"supports_vision", false},
                 {"input_modalities", ir::Json::array({"text"})},
                 {"output_modalities", ir::Json::array({"text"})},
                 {"capabilities_wire", opaque},
                 {"thinking_levels", ir::Json::array()},
                 {"default_thinking_level", nullptr},
                 {"direct_projection", true},
                 {"display_name", "Example"},
                 {"provider", "fixture"},
                 {"priority", "-3"},
                 {"enabled", true},
                 {"transport", "http"}};
    auto pending = owner.prepare({0, {b, a}});
    if (owner.cache_snapshot({0}).snapshot != "{}")
        return 8;
    auto empty = owner.catalogue_view({0}, "a");
    if (empty.code != m::HostCatalogCode::ok || empty.selected != "a" || empty.effective ||
        !empty.entries.empty())
        return 1;
    auto committed = owner.commit(std::move(pending));
    for (auto code : {m::HostCatalogueCompileCode::invalid, m::HostCatalogueCompileCode::digest}) {
        auto rejected =
            owner.prepare({1, {b}, false, m::HostCatalogueCompileRefusal{code, "refused"}});
        auto expected = code == m::HostCatalogueCompileCode::digest
                            ? m::HostCatalogCode::compile_digest
                            : m::HostCatalogCode::compile;
        if (rejected.receipt.code != expected || rejected.receipt.generation != 1 ||
            rejected.receipt.before != 2 || rejected.receipt.count != 2 ||
            rejected.receipt.refused != "refused" || !rejected.entries.empty())
            return 126;
        if (owner.prepare({0, {}, false, m::HostCatalogueCompileRefusal{code, "refused"}})
                .receipt.code != m::HostCatalogCode::stale)
            return 127;
        if (owner.generation() != 1)
            return 128;
    }

    if (committed.code != m::HostCatalogCode::ok || committed.generation != 1)
        return 2;
    auto reminder = owner.reminder_target({1, 10.}, "a");
    if (!std::holds_alternative<std::string>(reminder) ||
        std::get<std::string>(reminder) != observer_binding)
        return 101;
    auto disabled = std::get<m::HostCatalogueReminderReceipt>(owner.reminder_target({1, 10.}, "b"));
    if (disabled.code != m::HostCatalogCode::ok || disabled.generation != 1 ||
        disabled.reason != m::HostCatalogueReminderReason::cache_disabled)
        return 102;
    auto absent_reminder =
        std::get<m::HostCatalogueReminderReceipt>(owner.reminder_target({1, 10.}, "missing"));
    if (absent_reminder.code != m::HostCatalogCode::ok ||
        absent_reminder.reason != m::HostCatalogueReminderReason::no_active_endpoint)
        return 103;
    auto stale_reminder =
        std::get<m::HostCatalogueReminderReceipt>(owner.reminder_target({0, 10.}, "a"));
    if (stale_reminder.code != m::HostCatalogCode::stale)
        return 104;
    auto invalid_observer = a;
    invalid_observer.cache_declaration->reminder->binding = "malformed";
    if (owner.prepare({1, {invalid_observer}}).receipt.code != m::HostCatalogCode::invalid)
        return 105;
    invalid_observer = a;
    invalid_observer.cache_declaration->reminder->mode = "unknown";
    if (owner.prepare({1, {invalid_observer}}).receipt.code != m::HostCatalogCode::invalid)
        return 106;
    invalid_observer = a;
    invalid_observer.cache_declaration->reminder->paid_carrier_capture = true;
    if (owner.prepare({1, {invalid_observer}}).receipt.code != m::HostCatalogCode::invalid)
        return 117;
    if (std::get<std::string>(owner.reminder_target({1, 10.}, "a")) != observer_binding)
        return 107;
    auto view = owner.catalogue_view({1}, "a");
    if (view.code != m::HostCatalogCode::ok || view.selected != "a" || view.effective != "a" ||
        view.entries.size() != 2 || view.entries[0].endpoint != "b" ||
        view.entries[0].model != "second" || view.entries[0].shape != "other-shape" ||
        view.entries[1].endpoint != "a" || view.entries[1].model != "first")
        return 3;
    if (!view.entries[1].public_summary)
        return 24;
    auto summary = ir::parse_json(*view.entries[1].public_summary);
    if (std::holds_alternative<ir::Error>(summary))
        return 25;
    auto public_list = std::get<ir::Json>(std::move(summary));
    if (public_list["display_name"] != "Example" || public_list["priority"] != "-3" ||
        public_list.contains("capabilities_wire") || public_list.contains("base_url") ||
        public_list.contains("credential_ref"))
        return 26;
    auto cache = owner.cache_snapshot({1});
    auto parsed = ir::parse_json(cache.snapshot);
    if (cache.code != m::HostCatalogCode::ok || cache.generation != 1 ||
        std::holds_alternative<ir::Error>(parsed))
        return 9;
    auto policy = std::get<ir::Json>(std::move(parsed));
    if (policy.begin().key() != "b" ||
        policy["a"]["policy"] != ir::Json{{"origin", "default"}, {"generation", "1"}} ||
        policy["b"]["policy"]["origin"] != "endpoint" ||
        policy["b"]["policy"]["generation"] != "1" || policy["b"]["policy"]["enabled"] != false ||
        policy["b"]["policy"]["opaque"]["wide"] != (std::uint64_t(1) << 63))
        return 10;
    auto metadata = owner.metadata_snapshot({1, std::nullopt, false}, "a");
    if (metadata.code != m::HostCatalogCode::ok || metadata.generation != 1 ||
        metadata.selected != "a" || !metadata.snapshot)
        return 16;
    auto decoded = ir::parse_json(*metadata.snapshot);
    if (std::holds_alternative<ir::Error>(decoded))
        return 17;
    auto public_facts = std::get<ir::Json>(std::move(decoded));
    if (public_facts["endpoint_id"] != "a" || public_facts["route_origin"] != "origin-a" ||
        public_facts["supports_request_instructions"] != true ||
        public_facts["supports_response_instructions"] != false ||
        public_facts["effort_append_from"] != ir::Json::object() ||
        public_facts["replay_compatible_bindings"] !=
            ir::Json::array({ir::Json::array({"other-shape", "b", "second"}),
                             ir::Json::array({"fixture-shape", "a", "first"})}))
        return 18;
    if (public_facts["context_window"] != "100000" || public_facts["capabilities_wire"] != opaque ||
        public_facts["max_output_tokens_upper_limit"] != "184467440737095516160" ||
        public_facts["direct_projection"] != true)
        return 22;
    auto incompatible = a;
    (*incompatible.public_declaration->presentation)["thinking_levels"] =
        ir::Json::array({"foreign"});
    if (owner.prepare({1, {incompatible}}).receipt.code != m::HostCatalogCode::invalid ||
        owner.metadata_snapshot({1, std::nullopt, false}, "a").snapshot != metadata.snapshot)
        return 23;
    auto wrong = a;
    wrong.public_declaration->ordered_bindings.pop_back();
    if (owner.prepare({1, {wrong}}).receipt.code != m::HostCatalogCode::invalid ||
        owner.metadata_snapshot({1, std::nullopt, false}, "a").snapshot != metadata.snapshot)
        return 19;
    auto absent = owner.metadata_snapshot({1, "missing", false}, "a");
    if (absent.code != m::HostCatalogCode::ok || absent.selected != "a" || absent.snapshot ||
        owner.metadata_snapshot({0, std::nullopt, false}, "a").code != m::HostCatalogCode::stale)
        return 20;
    auto bad = a;
    bad.cache_declaration->options = ir::Json::array();
    if (owner.prepare({1, {bad}}).receipt.code != m::HostCatalogCode::invalid ||
        owner.cache_snapshot({1}).snapshot != cache.snapshot)
        return 11;
    if (owner.cache_snapshot({0}).code != m::HostCatalogCode::stale)
        return 12;
    auto stale = owner.catalogue_view({0}, "a");
    if (stale.code != m::HostCatalogCode::stale || stale.selected || stale.effective ||
        !stale.entries.empty())
        return 4;
    auto invalid = owner.prepare({1, {a, a}});
    if (invalid.receipt.code != m::HostCatalogCode::invalid ||
        owner.catalogue_view({1}, "a").entries.size() != 2)
        return 5;
    auto retired = owner.commit(owner.prepare({1, {b}}));
    auto missing = owner.catalogue_view({2}, "a");
    if (retired.code != m::HostCatalogCode::ok || missing.code != m::HostCatalogCode::ok ||
        missing.selected != "a" || missing.effective || missing.entries.size() != 1 ||
        missing.entries[0].endpoint != "b")
        return 6;
    auto none = owner.catalogue_view({2}, std::nullopt);
    if (none.code != m::HostCatalogCode::ok || none.selected || none.effective ||
        none.entries.size() != 1)
        return 7;
    auto next = owner.cache_snapshot({2});
    auto value = ir::parse_json(next.snapshot);
    if (next.code != m::HostCatalogCode::ok || std::holds_alternative<ir::Error>(value))
        return 13;
    auto snapshot = std::get<ir::Json>(std::move(value));
    if (snapshot.contains("a") || snapshot["b"]["policy"]["generation"] != "2")
        return 14;
    b.cache_declaration.reset();
    b.public_declaration.reset();
    if (owner.commit(owner.prepare({2, {b}})).code != m::HostCatalogCode::ok ||
        owner.cache_snapshot({3}).code != m::HostCatalogCode::invalid)
        return 15;
    m::EndpointConfigurationService bindings(9);
    auto row = endpoint("bound", "fixture-shape", "model");
    row.replay_policy->accepted.insert(row.replay_policy->target);
    row.replay_policy->accepted.insert({"fixture-shape", "other", "model"});
    m::MountInput source{"shape.so",
                         "bound",
                         "model",
                         "https://fixture.invalid",
                         "fixture-shape",
                         "scope",
                         "{}",
                         "",
                         {},
                         true,
                         "assembly.so",
                         "strategy.so"};
    if (bindings.prepare({0, {row}, true}).receipt.code != m::HostCatalogCode::invalid)
        return 26;
    row.access = m::HostAccessSelection{source.assembly_image,
                                        {source.endpoint_id, source.model_id, source.base_url,
                                         source.shape, "local_provider_auth", "http", "", ""}};
    auto wrong_mount = source;
    wrong_mount.model_id = "other";
    row.mount.emplace(std::move(wrong_mount));
    if (bindings.prepare({0, {row}, true}).receipt.code != m::HostCatalogCode::invalid)
        return 27;
    auto invalid_options = source;
    invalid_options.options = "[]";
    row.mount.emplace(std::move(invalid_options));
    if (bindings.prepare({0, {row}, true}).receipt.code != m::HostCatalogCode::invalid)
        return 28;
    auto conflict = source;
    conflict.options = R"({"replay_bindings":[]})";
    row.mount.emplace(std::move(conflict));
    if (bindings.prepare({0, {row}, true}).receipt.code != m::HostCatalogCode::invalid)
        return 29;
    row.mount.emplace(source);
    row.access.reset();
    if (bindings.prepare({0, {row}, true}).receipt.code != m::HostCatalogCode::invalid)
        return 38;
    m::HostAccessSelection access{source.assembly_image,
                                  {source.endpoint_id, source.model_id, source.base_url,
                                   source.shape, "local_provider_auth", "http", "", ""}};
    row.access = access;
    row.access->image = "different.so";
    if (bindings.prepare({0, {row}, true}).receipt.code != m::HostCatalogCode::invalid)
        return 39;
    row.access = access;
    row.access->input.url = "https://different.invalid";
    if (bindings.prepare({0, {row}, true}).receipt.code != m::HostCatalogCode::invalid)
        return 40;
    row.access = access;
    row.cache_declaration = m::HostCacheDeclaration{
        "fixture", source.base_url, ir::Json::object(),
        m::HostCacheReminderDeclaration{"explicit", observer_binding, true, true}};
    auto prepared = bindings.prepare({0, {row}, true});
    m::replay::CatalogBinding first{9, 1, row.endpoint, row.digest};
    if (prepared.receipt.code != m::HostCatalogCode::ok || bindings.bound_mount(first))
        return 30;
    if (bindings.commit(std::move(prepared)).code != m::HostCatalogCode::ok)
        return 31;
    auto capture_source = bindings.reminder_source(first);
    if (!capture_source || !capture_source->paid_carrier_capture ||
        !capture_source->cache_turn_plan || capture_source->catalog.owner != first.owner ||
        capture_source->catalog.generation != first.generation ||
        capture_source->catalog.endpoint != first.endpoint ||
        capture_source->catalog.digest != first.digest ||
        capture_source->binding != observer_binding ||
        bindings.reminder_source({8, 1, row.endpoint, row.digest}))
        return 118;
    auto bound = bindings.bound_mount(first);
    auto bound_access = bindings.bound_access(first);
    if (!bound_access || !m::same_access_source(&*bound_access, &access) ||
        bindings.bound_access({8, 1, row.endpoint, row.digest}))
        return 41;
    if (!bound || !m::MountRequest(source).matches(*bound) ||
        bindings.bound_mount({8, 1, row.endpoint, row.digest}) ||
        bindings.bound_mount({9, 1, row.endpoint, "unrelated"}))
        return 32;
    auto replaced = source;
    replaced.headers.push_back({"X-Fixture", "new"});
    row.mount.emplace(replaced);
    row.access->input.profile = "new-declaration";
    row.cache_declaration->reminder->paid_carrier_capture = false;
    auto replacement = bindings.prepare({1, {row}, true});
    if (!bindings.bound_mount(first) ||
        !m::MountRequest(source).matches(*bindings.bound_mount(first)))
        return 33;
    if (bindings.commit(std::move(replacement)).code != m::HostCatalogCode::ok ||
        bindings.bound_mount(first))
        return 34;
    auto next_binding = bindings.bound_mount({9, 2, row.endpoint, row.digest});
    auto next_access = bindings.bound_access({9, 2, row.endpoint, row.digest});
    auto next_capture = bindings.reminder_source({9, 2, row.endpoint, row.digest});
    if (!next_capture || next_capture->paid_carrier_capture || !next_capture->cache_turn_plan ||
        bindings.reminder_source(first))
        return 119;
    if (bindings.bound_access(first) || !next_access ||
        !m::same_access_source(&*next_access, &*row.access) ||
        m::same_access_source(&*next_access, &*bound_access))
        return 42;
    if (!next_binding || !m::MountRequest(replaced).matches(*next_binding) ||
        m::MountRequest(source).matches(*next_binding))
        return 35;
    if (!m::MountRequest(source).matches(*bound))
        return 36; // detached immutable source is not republished
    if (bindings.commit(bindings.prepare({2, {}, true})).code != m::HostCatalogCode::ok ||
        bindings.bound_mount({9, 3, row.endpoint, row.digest}))
        return 37;
}
