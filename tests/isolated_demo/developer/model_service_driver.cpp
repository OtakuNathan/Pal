#include "pal_native/model_registry.hpp"
#include <portal/extensions/flux_foundry/async.h>
#include <executor/uv_executor.h>
#include <uv.h>
#include <dlfcn.h>
#include <iostream>
#include <iterator>
#include <source_location>
#include <cstdlib>

using namespace pal::native_v1;
namespace m=pal::native_v1::model;
void check(bool b,std::source_location loc=std::source_location::current()) { if(!b) { std::cerr<<"check failed "<<loc.line()<<"\n"; std::abort(); } }
struct HostHttp final : m::HttpIo {
    http::Pool pool;
    explicit HostHttp(uv_loop_t& loop):pool(loop,4,{},http::ProxyPolicy::direct) {}
    http::Admission submit(http::Request request) noexcept override { return pool.submit(std::move(request)); }
    http::NextAdmission next(http::RequestId id,http::Receiver& receiver) noexcept override { return pool.next(id,receiver); }
    bool cancel(http::RequestId id) noexcept override { return pool.cancel(id); }
};
template<class R> struct Pending {
    std::optional<R> value;
    std::optional<portal::async_error> error;
    bool done=false;
    void wait(uv_loop_t& loop) { while(!done) uv_run(&loop,UV_RUN_ONCE); }
};
template<class R> void start(m::BoundInvocation<R> call,Pending<R>& pending) {
    portal::ff::start_invocation(std::move(call),[&pending](flux_foundry::result_t<R,portal::async_error> value) noexcept {
        if(value.has_value()) pending.value.emplace(std::move(value).value());
        else pending.error.emplace(std::move(value).error());
        pending.done=true;
    });
}
template<class R> R run(uv_loop_t& loop,m::BoundInvocation<R> call) {
    Pending<R> p; start(std::move(call),p); p.wait(loop); check(p.value.has_value()); return std::move(*p.value);
}
void expect_stale(uv_loop_t& loop,m::BoundInvocation<m::GenerateResult> call) {
    Pending<m::GenerateResult> p; start(std::move(call),p); p.wait(loop);
    check(p.error && p.error->code==std::errc::operation_canceled);
}
void unloaded(char const* path) {
#ifdef RTLD_NOLOAD
    auto handle=::dlopen(path,RTLD_NOW|RTLD_NOLOAD);
    if(handle) ::dlclose(handle);
    check(!handle);
#else
    (void)path;
#endif
}
m::EndpointConfig config(std::string shape,std::string url) {
    return {"endpoint","offline",std::move(url),{std::move(shape)},{{"X-Arbitrary","one"}},ir::Json::object()};
}
m::StreamId opened(uv_loop_t& loop,m::BoundService const& service,ir::RequestRef request,std::string id) {
    auto value=run(loop,service.generate({std::move(request),std::move(id),false,3000}));
    check(std::holds_alternative<m::StreamOpened>(value)); return std::get<m::StreamOpened>(value).id;
}
m::Observation terminal(uv_loop_t& loop,m::BoundService const& service,m::StreamId id,std::optional<m::Observation> first={}) {
    for(unsigned i=0;i<1000;++i) {
        auto value=first?std::move(*first):run(loop,service.next({id})); first.reset();
        if(!std::holds_alternative<m::Activity>(value)) return value;
    }
    std::abort();
}
int main(int argc,char** argv) {
    check(argc==5); std::string input(std::istreambuf_iterator<char>(std::cin),{});
    auto request=ir::decode_request(ir::parse_json(input),1024); auto mode=std::string_view(argv[4]);
    uv_loop_t loop{}; check(uv_loop_init(&loop)==0);
    ir::Json output=ir::Json::array();
    {
        flux_foundry::uv_executor ff(&loop,64);
        HostHttp first(loop),second(loop); m::Registry registry;
        auto first_config=config("openai_completion",argv[3]);
        registry.publish(argv[1],first_config,{&first,nullptr}); auto old=registry.bind("endpoint"); check(bool(old));
        // Wrong shape cannot replace the published generation.
        try { registry.publish(argv[2],first_config,{&second,nullptr}); check(false); } catch(std::runtime_error const&) {}
        if(mode=="unsupported") {
            auto invalid=run(loop,old.generate({request,"invalid",true,3000}));
            check(std::get<m::Failure>(invalid).kind==m::FailureKind::unsupported);
            check(std::get<m::Failure>(run(loop,old.count({request,3000}))).kind==m::FailureKind::unsupported);
            check(std::get<m::Failure>(run(loop,old.compact({request,100,3000}))).kind==m::FailureKind::unsupported);
        } else if(mode=="cancel") {
            auto id=opened(loop,old,request,"cancel-message");
            // Wait for the actual response head before cancelling the blocked
            // body observation, not merely an unissued request.
            check(std::holds_alternative<m::Activity>(run(loop,old.next({id}))));
            Pending<m::Observation> pending; start(old.next({id}),pending);
            check(std::holds_alternative<m::CancelSignalled>(run(loop,old.cancel({id}))));
            pending.wait(loop); check(pending.value && std::holds_alternative<m::Cancelled>(*pending.value));
            check(std::holds_alternative<m::Joined>(run(loop,old.close({id}))));
        } else if(mode=="advanced_response") {
            auto id=opened(loop,old,request,"advanced-message"); auto result=terminal(loop,old,id);
            auto* f=std::get_if<m::Failure>(&result); check(f && f->kind==m::FailureKind::protocol && f->extent==m::Extent::submitted);
            check(std::holds_alternative<m::Joined>(run(loop,old.close({id}))));
        } else if(mode=="error") {
            auto id=opened(loop,old,request,"failure-message"); auto result=terminal(loop,old,id);
            auto* f=std::get_if<m::Failure>(&result); check(f && f->kind==m::FailureKind::provider && f->http_status==429);
            check(f->provider_detail["error"]["code"]=="offline_limit");
            check(std::holds_alternative<m::Joined>(run(loop,old.close({id}))));
        } else {
            auto id=opened(loop,old,request,"old-message");
            auto stale=old.generate({request,"stale-message",false,3000});
            // A native operation is outstanding when a different shape image
            // publishes. It remains pinned under the old generation.
            Pending<m::Observation> pending; start(old.next({id}),pending);
            registry.publish(argv[2],config("anthropic_messages",argv[3]),{&second,nullptr});
            check(registry.retired_count()==1 && registry.collect_retired()==0);
            expect_stale(loop,std::move(stale)); expect_stale(loop,old.generate({request,"new-forbidden",false,3000}));
            auto replacement=registry.bind("endpoint"); auto second_id=opened(loop,replacement,request,"new-message");
            pending.wait(loop); check(pending.value.has_value());
            auto a=terminal(loop,old,id,std::move(pending.value)); check(std::holds_alternative<m::Completed>(a));
            output.push_back(ir::encode_response(*std::get<m::Completed>(a).response));
            check(std::holds_alternative<m::Joined>(run(loop,old.close({id}))));
            old={}; check(registry.collect_retired()==1); unloaded(argv[1]);
            // The native IR value has a core-owned control block, so it is
            // still valid and destructible after its converter image unloads.
            check(std::get<m::Completed>(a).response->message.message_id=="old-message");
            check(!registry.shutdown()); check(!registry.bind("endpoint"));
            auto b=terminal(loop,replacement,second_id); check(std::holds_alternative<m::Completed>(b));
            output.push_back(ir::encode_response(*std::get<m::Completed>(b).response));
            check(std::holds_alternative<m::Joined>(run(loop,replacement.close({second_id})))); replacement={};
        }
        if(mode!="swap") { check(registry.retire("endpoint")); old={}; check(registry.collect_retired()==1); }
        check(registry.shutdown()); unloaded(mode=="swap"?argv[2]:argv[1]);
        try { registry.publish(argv[1],first_config,{&first,nullptr}); check(false); } catch(std::logic_error const&) {}
        first.pool.retire(); second.pool.retire(); ff.close(); uv_run(&loop,UV_RUN_DEFAULT);
    }
    uv_run(&loop,UV_RUN_DEFAULT); check(uv_loop_close(&loop)==0); std::cout<<output.dump()<<'\n';
}
