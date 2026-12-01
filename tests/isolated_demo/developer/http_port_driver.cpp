#include "pal_native/http_awaitable.hpp"
#include <flow/flow.h>
#include <executor/uv_executor.h>
#include <uv.h>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <source_location>
#include <string_view>

using namespace pal::native_v1::http;
void check(bool condition,std::source_location loc=std::source_location::current()) { if(!condition) { std::cerr<<"check failed: "<<loc.line()<<"\n"; std::abort(); } }

struct Consumer final : Receiver {
    Pool& pool;
    flux_foundry::uv_executor& ff;
    RequestId id{0};
    std::string mode;
    unsigned status=0, events=0, activities=0, completed=0;
    std::string url;
    std::string bytes;
    bool ended=false;
    uv_timer_t cancel_timer{};
    bool timer_open=false;
    Consumer(Pool& p,flux_foundry::uv_executor& e,std::string m):pool(p),ff(e),mode(std::move(m)) {}
    void stop() noexcept {
        ended=true;
        if(timer_open) { uv_timer_stop(&cancel_timer); uv_close(reinterpret_cast<uv_handle_t*>(&cancel_timer),nullptr); timer_open=false; }
        pool.retire(); ff.close();
    }
    void pull() noexcept {
        using namespace flux_foundry;
        auto bp = make_blueprint<Pull,NextFailure>()
            | await<NextAwaitable>()
            | then([this](result_t<Observation,NextFailure>&& r) noexcept {
                check(r.has_value());
                resume(std::move(r).value());
                return result_t<int,NextFailure>(value_tag,0);
            }) | end();
        auto owner=make_lite_ptr<decltype(bp)>(std::move(bp));
        auto runner=make_runner(std::move(owner));
        runner(Pull{&pool,id});
    }
    void resume(Observation&& o) noexcept override {
        if(auto* h=std::get_if<Head>(&o)) {
            status=h->status;
            if(mode=="echo" || mode=="error") {
                unsigned copies=0;
                for(auto const& item:h->headers) if(item.name=="X-Repeated") ++copies;
                check(copies==2);
            }
        } else if(auto* c=std::get_if<Chunk>(&o)) bytes+=c->bytes;
        else if(auto* s=std::get_if<SseEvent>(&o)) {
            if(events==0) check(s->event=="custom" && s->id=="abc" && s->retry_ms==17 && s->data=="[DONE]");
            else if(events==1) check(s->data=="not JSON\nsecond line");
            else check(false);
            ++events;
        } else if(std::holds_alternative<Activity>(o)) ++activities;
        else if(std::holds_alternative<End>(o)) {
            check(mode!="cancel" && mode!="untrusted" && mode!="limit" && mode!="timeout");
            check(status==(mode=="error"?418u:200u));
            if(mode=="echo" || mode=="error" || mode=="tls" || mode=="reuse") check(bytes==std::string("\0\xff\x80",3));
            if(mode=="large") {
                check(bytes.size()==100000);
                for(std::size_t i=0;i<bytes.size();++i) check(bytes[i]==static_cast<char>('0'+i%10));
            }
            if(mode=="sse") check(events==2);
            if(mode=="reuse" && ++completed==1) {
                bytes.clear(); status=0;
                auto a=pool.submit(Request{"POST",url,{{"X-Arbitrary","one"},{"X-Arbitrary","two"}},std::string("\0\xff\x80",3)});
                check(std::holds_alternative<RequestId>(a));
                id=std::get<RequestId>(a); pull(); return;
            }
            stop(); return;
        } else if(std::holds_alternative<Cancelled>(o)) {
            check(mode=="cancel"); stop(); return;
        } else if(auto* f=std::get_if<Failure>(&o)) {
            std::cerr<<"failure "<<static_cast<int>(f->kind)<<" code "<<f->transport_code<<" status "<<status<<"\n";
            check((mode=="limit" && f->kind==FailureKind::limit) || (mode=="untrusted" && status==0) || (mode=="timeout" && f->kind==FailureKind::timeout));
            stop(); return;
        }
        pull();
    }
};
int main(int argc,char** argv) {
    check(argc>=3);
    uv_loop_t loop{};
    check(uv_loop_init(&loop)==0);
    {
        flux_foundry::uv_executor ff(&loop,32);
        Pool pool(loop,2,argc>=4?std::optional<std::string>(argv[3]):std::nullopt,ProxyPolicy::direct);
        Consumer c(pool,ff,argv[2]);
        c.url=argv[1];
        ff.dispatch(flux_foundry::uv_executor::task_t([&]() noexcept {
            Request r{"POST",argv[1],{{"X-Arbitrary","one"},{"X-Arbitrary","two"}},std::string("\0\xff\x80",3),Framing::auto_sse};
            r.timeout_ms=c.mode=="timeout"?100:3000;
            if(c.mode=="limit") r.max_response_bytes=1;
            auto a=pool.submit(std::move(r));
            check(std::holds_alternative<RequestId>(a));
            c.id=std::get<RequestId>(a);
            c.pull();
            check(pool.next(c.id,c)==NextAdmission::busy);
            if(c.mode!="reuse") {
                pool.retire();
                Request refused{"GET",argv[1],{},{}};
                check(std::holds_alternative<Failure>(pool.submit(std::move(refused))));
            }
            if(c.mode=="cancel") {
                check(uv_timer_init(&loop,&c.cancel_timer)==0);
                c.timer_open=true; c.cancel_timer.data=&c;
                check(uv_timer_start(&c.cancel_timer,[](uv_timer_t* timer) noexcept {
                    auto& c=*static_cast<Consumer*>(timer->data);
                    check(c.pool.cancel(c.id));
                },100,0)==0);
            }
        }));
        uv_run(&loop,UV_RUN_DEFAULT);
        check(c.ended && pool.closed() && ff.closed());
    }
    check(uv_loop_close(&loop)==0);
    std::cout<<"passed\n";
}
