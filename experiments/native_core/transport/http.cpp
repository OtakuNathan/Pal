#include "pal_native/http.hpp"
#include "sse.hpp"
#include "upload_cursor.hpp"
#include "curl_common.hpp"
#include <curl/curl.h>
#include <uv.h>
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <limits>
#include <map>
#include <stdexcept>
#include <thread>
#include <utility>

namespace pal::native_v1::http {
namespace {
using namespace transport_detail;
bool terminal(Observation const& o) { return std::holds_alternative<End>(o) || std::holds_alternative<Cancelled>(o) || std::holds_alternative<Failure>(o); }

}

struct Pool::State : std::enable_shared_from_this<State> {
    struct Transfer {
        State& owner;
        Request request;
        std::optional<detail::UploadCursor> upload;
        CURL* easy = nullptr;
        curl_slist* outgoing = nullptr;
        bool added = false, paused = false, received_head = false;
        std::optional<Head> head;
        std::optional<Observation> done;
        std::optional<FailureKind> callback_failure;
        unsigned status = 0;
        std::vector<Header> incoming;
        std::size_t header_bytes = 0, seen = 0, offset = 0;
        ReceivedFraming framing = ReceivedFraming::bytes;
        std::string raw;
        detail::SseParser sse;
        Receiver* waiting = nullptr;
        Transfer(State& o, Request r) : owner(o), request(std::move(r)), sse(request.max_event_bytes) {
            if(request.chunk_body) { upload.emplace(std::move(*request.chunk_body)); request.chunk_body.reset(); }
        }
        ~Transfer() { if(easy) curl_easy_cleanup(easy); curl_slist_free_all(outgoing); }
        SubmissionExtent extent() const noexcept { return received_head ? SubmissionExtent::headers_received : SubmissionExtent::unknown; }
    };
    struct Poll { uv_poll_t handle{}; State* owner; curl_socket_t socket; };
    uv_loop_t& loop;
    const std::thread::id thread = std::this_thread::get_id();
    const std::size_t capacity;
    const std::optional<std::string> ca_bundle;
    const ProxyPolicy proxy;
    CURLM* multi = nullptr;
    uv_timer_t timer{};
    uv_async_t wake{};
    std::shared_ptr<State> anchor;
    std::map<std::uint64_t,std::unique_ptr<Transfer>> transfers;
    std::map<curl_socket_t,Poll*> polls;
    std::uint64_t next_id = 1;
    std::size_t handles = 0;
    bool retired = false, stopping = false, shutting_handles = false;
    bool timer_ready = false, wake_ready = false;
    explicit State(uv_loop_t& l, std::size_t c, std::optional<std::string> ca, ProxyPolicy p) : loop(l), capacity(c), ca_bundle(std::move(ca)), proxy(p) {}
    ~State() { if(multi) curl_multi_cleanup(multi); }
    bool on_owner() const noexcept { return std::this_thread::get_id()==thread; }
    void notify() noexcept { if(wake_ready && !shutting_handles) (void)uv_async_send(&wake); }
    static void handle_closed(uv_handle_t* h) noexcept {
        auto* s = static_cast<State*>(h->data);
        if(--s->handles==0) { auto keep=std::move(s->anchor); }
    }
    static void poll_closed(uv_handle_t* h) noexcept {
        auto* p=static_cast<Poll*>(h->data);
        auto* s=p->owner;
        delete p;
        if(--s->handles==0) { auto keep=std::move(s->anchor); }
    }
    void remove_poll(curl_socket_t fd) noexcept {
        auto it=polls.find(fd);
        if(it==polls.end()) return;
        auto* p=it->second;
        polls.erase(it);
        (void)uv_poll_stop(&p->handle);
        uv_close(reinterpret_cast<uv_handle_t*>(&p->handle),poll_closed);
    }
    static int socket_cb(CURL*, curl_socket_t fd, int what, void* data, void*) noexcept {
        auto& s=*static_cast<State*>(data);
        if(what==CURL_POLL_REMOVE || what==CURL_POLL_NONE) { s.remove_poll(fd); return 0; }
        try {
            auto i=s.polls.find(fd);
            if(i==s.polls.end()) {
                auto p=std::make_unique<Poll>();
                p->owner=&s; p->socket=fd;
                auto [where,inserted]=s.polls.emplace(fd,p.get());
                if(!inserted) return -1;
                if(uv_poll_init_socket(&s.loop,&p->handle,fd)) { s.polls.erase(where); return -1; }
                p->handle.data=p.get(); ++s.handles;
                (void)p.release(); i=where;
            }
            int events=(what==CURL_POLL_IN || what==CURL_POLL_INOUT ? UV_READABLE : 0) |
                (what==CURL_POLL_OUT || what==CURL_POLL_INOUT ? UV_WRITABLE : 0);
            return uv_poll_start(&i->second->handle,events,[](uv_poll_t* h,int status,int ev) noexcept {
                auto* p=static_cast<Poll*>(h->data);
                p->owner->action(p->socket,status<0 ? CURL_CSELECT_ERR :
                    ((ev&UV_READABLE ? CURL_CSELECT_IN:0)|(ev&UV_WRITABLE ? CURL_CSELECT_OUT:0)));
            }) ? -1 : 0;
        } catch(...) { return -1; }
    }
    static int timer_cb(CURLM*,long ms,void* data) noexcept {
        auto& s=*static_cast<State*>(data);
        if(ms<0) return uv_timer_stop(&s.timer);
        return uv_timer_start(&s.timer,[](uv_timer_t* h) noexcept {
            static_cast<State*>(h->data)->action(CURL_SOCKET_TIMEOUT,0);
        },static_cast<std::uint64_t>(ms),0);
    }
    void initialize() {
        curl_init();
        if(!capacity || capacity>static_cast<std::size_t>(std::numeric_limits<long>::max())) throw std::invalid_argument("invalid pool capacity");
        auto* info=curl_version_info(CURLVERSION_NOW);
        if(!info || !(info->features&CURL_VERSION_ASYNCHDNS) || !info->ssl_version ||
            !std::string_view(info->ssl_version).starts_with("OpenSSL/"))
            throw std::runtime_error("native HTTP requires asynchronous DNS and OpenSSL");
        multi=curl_multi_init();
        if(!multi) throw std::bad_alloc();
        anchor=shared_from_this();
        if(uv_timer_init(&loop,&timer)) { anchor.reset(); throw std::runtime_error("timer init"); }
        timer_ready=true; timer.data=this; ++handles;
        if(uv_async_init(&loop,&wake,[](uv_async_t* h) noexcept { static_cast<State*>(h->data)->pump(); })) {
            close_handles(); throw std::runtime_error("async init");
        }
        wake_ready=true; wake.data=this; ++handles;
        if(curl_multi_setopt(multi,CURLMOPT_SOCKETFUNCTION,socket_cb)!=CURLM_OK ||
           curl_multi_setopt(multi,CURLMOPT_SOCKETDATA,this)!=CURLM_OK ||
           curl_multi_setopt(multi,CURLMOPT_TIMERFUNCTION,timer_cb)!=CURLM_OK ||
           curl_multi_setopt(multi,CURLMOPT_TIMERDATA,this)!=CURLM_OK ||
           curl_multi_setopt(multi,CURLMOPT_PIPELINING,CURLPIPE_NOTHING)!=CURLM_OK ||
           curl_multi_setopt(multi,CURLMOPT_MAX_TOTAL_CONNECTIONS,static_cast<long>(capacity))!=CURLM_OK) {
            close_handles(); throw std::runtime_error("multi options");
        }
    }
    static size_t header_cb(char* ptr,size_t size,size_t count,void* data) noexcept {
        auto& t=*static_cast<Transfer*>(data);
        if(size && count>std::numeric_limits<size_t>::max()/size) return 0;
        size_t n=size*count;
        try {
            if(n>65536-t.header_bytes) { t.callback_failure=FailureKind::limit; return 0; }
            t.header_bytes+=n;
            auto line=trim(std::string_view(ptr,n));
            if(line.starts_with("HTTP/")) {
                auto pos=line.find(' ');
                if(pos==line.npos || line.size()<pos+4) { t.callback_failure=FailureKind::protocol; return 0; }
                auto rc=std::from_chars(line.data()+pos+1,line.data()+pos+4,t.status);
                if(rc.ec!=std::errc{} || rc.ptr!=line.data()+pos+4) { t.callback_failure=FailureKind::protocol; return 0; }
                t.incoming.clear();
            } else if(line.empty() && !t.received_head && t.status>=200) {
                if(t.request.framing==Framing::auto_sse)
                    for(auto const& h:t.incoming)
                        if(same(h.name,"content-type") && same(trim(std::string_view(h.value).substr(0,h.value.find(';'))),"text/event-stream"))
                            t.framing=ReceivedFraming::sse;
                t.head.emplace(Head{t.status,std::move(t.incoming),t.framing});
                t.received_head=true;
                t.owner.notify();
            } else if(!line.empty() && !t.received_head) {
                auto colon=line.find(':');
                if(colon!=line.npos) t.incoming.push_back({std::string(line.substr(0,colon)),std::string(trim(line.substr(colon+1)))});
            }
            return n;
        } catch(...) { t.callback_failure=FailureKind::internal; return 0; }
    }
    static size_t write_cb(char* ptr,size_t size,size_t count,void* data) noexcept {
        auto& t=*static_cast<Transfer*>(data);
        if(size && count>std::numeric_limits<size_t>::max()/size) return 0;
        size_t n=size*count;
        if(!n) return 0;
        if(!t.raw.empty()) { t.paused=true; return CURL_WRITEFUNC_PAUSE; }
        if(n>t.request.max_response_bytes-t.seen) { t.callback_failure=FailureKind::limit; return CURL_WRITEFUNC_ERROR; }
        try {
            t.raw.assign(ptr,n); t.offset=0; t.seen+=n; t.owner.notify();
            return n;
        } catch(...) { t.callback_failure=FailureKind::internal; return CURL_WRITEFUNC_ERROR; }
    }
    static size_t read_cb(char* ptr,size_t size,size_t count,void* data) noexcept {
        auto& t=*static_cast<Transfer*>(data);
        if(!t.upload || (size && count>std::numeric_limits<size_t>::max()/size)) return CURL_READFUNC_ABORT;
        return t.upload->read({ptr,size*count});
    }
    static int seek_cb(void* data,curl_off_t offset,int origin) noexcept {
        auto& t=*static_cast<Transfer*>(data);
        // Source prefixes can already have been released. Do not silently
        // resend a partially consumed upload if libcurl requests a rewind.
        return t.upload && !t.upload->consumed() && origin==SEEK_SET && offset==0
            ? CURL_SEEKFUNC_OK : CURL_SEEKFUNC_FAIL;
    }
    bool configure(Transfer& t) {
        t.easy=curl_easy_init();
        if(!t.easy) return false;
        for(auto const& h:t.request.headers) {
            std::string line=h.name+(h.value.empty()?";":": "+h.value);
            auto* list=curl_slist_append(t.outgoing,line.c_str());
            if(!list) return false;
            t.outgoing=list;
        }
        auto set=[&](CURLoption opt,auto v){ return curl_easy_setopt(t.easy,opt,v)==CURLE_OK; };
        if(!set(CURLOPT_URL,t.request.url.c_str()) || !set(CURLOPT_CUSTOMREQUEST,t.request.method.c_str()) ||
           !set(CURLOPT_PROTOCOLS_STR,"http,https") || !set(CURLOPT_FOLLOWLOCATION,0L) ||
           !set(CURLOPT_FAILONERROR,0L) || !set(CURLOPT_SSL_VERIFYPEER,1L) ||
           !set(CURLOPT_SSL_VERIFYHOST,2L) || !set(CURLOPT_NOSIGNAL,1L) ||
           !set(CURLOPT_TIMEOUT_MS,static_cast<long>(t.request.timeout_ms)) ||
           !set(CURLOPT_SUPPRESS_CONNECT_HEADERS,1L) ||
           !set(CURLOPT_HTTPHEADER,t.outgoing) || !set(CURLOPT_HEADERFUNCTION,header_cb) ||
           !set(CURLOPT_HEADERDATA,&t) || !set(CURLOPT_WRITEFUNCTION,write_cb) ||
           !set(CURLOPT_WRITEDATA,&t) || !set(CURLOPT_PRIVATE,&t)) return false;
        if(ca_bundle && !set(CURLOPT_CAINFO,ca_bundle->c_str())) return false;
        if(proxy==ProxyPolicy::direct && !set(CURLOPT_PROXY,"")) return false;
        if(t.request.method=="HEAD" && !set(CURLOPT_NOBODY,1L)) return false;
        if(t.request.body && (!set(CURLOPT_POSTFIELDS,t.request.body->data()) ||
           !set(CURLOPT_POSTFIELDSIZE_LARGE,static_cast<curl_off_t>(t.request.body->size())))) return false;
        if(t.upload && (!set(CURLOPT_POST,1L) ||
            !set(CURLOPT_POSTFIELDSIZE_LARGE,static_cast<curl_off_t>(t.upload->size())) ||
            !set(CURLOPT_READFUNCTION,read_cb) || !set(CURLOPT_READDATA,&t) ||
            !set(CURLOPT_SEEKFUNCTION,seek_cb) || !set(CURLOPT_SEEKDATA,&t))) return false;
        return true;
    }
    Admission submit(Request r) noexcept {
        if(!on_owner() || retired || stopping) return Failure{FailureKind::closed,SubmissionExtent::not_connected};
        if(transfers.size()>=capacity || next_id==0) return Failure{FailureKind::unavailable,SubmissionExtent::not_connected};
        try {
            if(!token(r.method) || !valid_url(r.url) || !r.timeout_ms || !r.max_response_bytes || !r.max_event_bytes ||
               (r.body && r.body->size()>static_cast<std::size_t>(std::numeric_limits<curl_off_t>::max())) ||
               (r.chunk_body && (r.body || same(r.method,"HEAD") ||
                 std::any_of(r.headers.begin(),r.headers.end(),[](Header const& h) { return same(h.name,"Content-Length") || same(h.name,"Transfer-Encoding"); }))) ||
               !std::all_of(r.headers.begin(),r.headers.end(),[](Header const& h){return token(h.name)&&clean(h.value);}))
                return Failure{FailureKind::invalid_request,SubmissionExtent::not_connected};
            r.max_event_bytes=std::min(r.max_event_bytes,r.max_response_bytes);
            auto t=std::make_unique<Transfer>(*this,std::move(r));
            if(t->upload && t->upload->size()>static_cast<std::size_t>(std::numeric_limits<curl_off_t>::max()))
                return Failure{FailureKind::invalid_request,SubmissionExtent::not_connected};
            if(!configure(*t)) return Failure{FailureKind::unavailable,SubmissionExtent::not_connected};
            const auto id=next_id++;
            auto [it,ok]=transfers.emplace(id,std::move(t));
            if(!ok) return Failure{FailureKind::internal,SubmissionExtent::not_connected};
            auto& tr=*it->second;
            if(curl_multi_add_handle(multi,tr.easy)!=CURLM_OK) { (void)curl_multi_remove_handle(multi,tr.easy); transfers.erase(it); return Failure{FailureKind::unavailable,SubmissionExtent::not_connected}; }
            tr.added=true;
            return RequestId{id};
        } catch(std::invalid_argument const&) { return Failure{FailureKind::invalid_request,SubmissionExtent::not_connected}; }
          catch(...) { return Failure{FailureKind::internal,SubmissionExtent::not_connected}; }
    }
    void detach(Transfer& t) noexcept {
        if(t.added) { (void)curl_multi_remove_handle(multi,t.easy); t.added=false; }
        // The lower request cannot borrow any more source storage once the
        // easy handle is detached. Unread refs are released on both paths.
        t.upload.reset();
    }
    void finish(Transfer& t,Observation result) noexcept {
        if(t.done) return;
        detach(t); t.done.emplace(std::move(result)); notify();
    }
    void action(curl_socket_t fd,int bits) noexcept {
        if(shutting_handles) return;
        int running=0;
        auto rc=curl_multi_socket_action(multi,fd,bits,&running);
        if(rc!=CURLM_OK) {
            retired=true;
            for(auto& [id,t]:transfers) finish(*t,Failure{FailureKind::network,t->extent(),static_cast<int>(rc)});
            return;
        }
        int left=0;
        while(auto* msg=curl_multi_info_read(multi,&left)) {
            if(msg->msg!=CURLMSG_DONE) continue;
            Transfer* t=nullptr;
            (void)curl_easy_getinfo(msg->easy_handle,CURLINFO_PRIVATE,&t);
            if(!t || t->done) continue;
            auto code=msg->data.result;
            if(code==CURLE_OK && t->received_head) finish(*t,End{});
            else {
                auto extent=t->extent();
                if(!t->received_head && (code==CURLE_COULDNT_CONNECT || code==CURLE_COULDNT_RESOLVE_HOST || code==CURLE_COULDNT_RESOLVE_PROXY))
                    extent=SubmissionExtent::not_connected;
                finish(*t,Failure{t->callback_failure.value_or(code==CURLE_OPERATION_TIMEDOUT?FailureKind::timeout:
                    code==CURLE_OK?FailureKind::protocol:FailureKind::network),extent,static_cast<int>(code)});
            }
        }
    }
    std::optional<Observation> observation(Transfer& t) noexcept {
        if(t.head) { auto h=std::move(*t.head); t.head.reset(); return h; }
        if(!t.raw.empty()) {
            try {
                if(t.framing==ReceivedFraming::bytes) {
                    auto bytes=std::move(t.raw); t.raw.clear(); t.offset=0; return Chunk{std::move(bytes)};
                }
                while(t.offset<t.raw.size()) {
                    auto e=t.sse.push(t.raw[t.offset++]);
                    if(e) { if(t.offset==t.raw.size()) { t.raw.clear(); t.offset=0; } return std::move(*e); }
                }
                t.raw.clear(); t.offset=0;
                return Activity{};
            } catch(std::length_error const&) { t.raw.clear(); t.done.reset(); finish(t,Failure{FailureKind::limit,t.extent()}); }
              catch(std::invalid_argument const&) { t.raw.clear(); t.done.reset(); finish(t,Failure{FailureKind::protocol,t.extent()}); }
              catch(...) { t.raw.clear(); t.done.reset(); finish(t,Failure{FailureKind::internal,t.extent()}); }
        }
        if(t.done) return std::move(*t.done);
        return {};
    }
    void pump() noexcept {
        // Walk by numeric identity: a resume may enqueue, cancel or retire.
        // Resume at most once per transfer on each tick.
        for(auto it=transfers.begin();it!=transfers.end();) {
            auto id=it->first;
            auto& t=*it->second;
            if(t.waiting) {
                auto value=observation(t);
                if(value) {
                    auto* r=std::exchange(t.waiting,nullptr);
                    bool end=terminal(*value);
                    if(end) transfers.erase(it);
                    r->resume(std::move(*value));
                    if(!end) notify();
                }
            }
            it=transfers.upper_bound(id);
        }
        for(auto& [id,t]:transfers) {
            if(t->paused && t->raw.empty() && t->added) {
                t->paused=false;
                auto code=curl_easy_pause(t->easy,CURLPAUSE_CONT);
                if(code!=CURLE_OK) finish(*t,Failure{FailureKind::network,t->extent(),static_cast<int>(code)});
            }
        }
        if(stopping) {
            for(auto it=transfers.begin();it!=transfers.end();) {
                if(it->second->waiting) { ++it; continue; }
                it=transfers.erase(it);
            }
        }
        if(retired && transfers.empty()) close_handles();
    }
    void close_handles() noexcept {
        if(shutting_handles) return;
        shutting_handles=true;
        if(multi) { curl_multi_cleanup(multi); multi=nullptr; }
        while(!polls.empty()) remove_poll(polls.begin()->first);
        if(timer_ready) { (void)uv_timer_stop(&timer); uv_close(reinterpret_cast<uv_handle_t*>(&timer),handle_closed); }
        if(wake_ready) uv_close(reinterpret_cast<uv_handle_t*>(&wake),handle_closed);
    }
    void cancel_transfer(Transfer& t) noexcept {
        // A physical terminal already observed by libcurl wins. Early close
        // may discard unread bytes but cannot invent a different outcome.
        detach(t); t.head.reset(); t.raw.clear();
        if(!t.done) t.done.emplace(Cancelled{});
        notify();
    }
};

Pool::Pool(uv_loop_t& loop,std::size_t capacity,std::optional<std::string> ca,ProxyPolicy proxy) : state_(std::make_shared<State>(loop,capacity,std::move(ca),proxy)) { state_->initialize(); }
Pool::~Pool() { shutdown(); }
UploadChunk Pool::seal_upload_chunk(std::string bytes) {
    return UploadChunk(std::make_shared<const std::string>(std::move(bytes)));
}
Admission Pool::submit(Request r) noexcept { return state_->submit(std::move(r)); }
NextAdmission Pool::next(RequestId id,Receiver& receiver) noexcept {
    auto& s=*state_;
    if(!s.on_owner() || s.stopping) return NextAdmission::closed;
    auto it=s.transfers.find(id.value);
    if(it==s.transfers.end()) return NextAdmission::unknown;
    if(it->second->waiting) return NextAdmission::busy;
    it->second->waiting=&receiver; s.notify(); return NextAdmission::queued;
}
bool Pool::cancel(RequestId id) noexcept {
    auto& s=*state_;
    if(!s.on_owner()) return false;
    auto it=s.transfers.find(id.value);
    if(it==s.transfers.end()) return false;
    s.cancel_transfer(*it->second); return true;
}
void Pool::retire() noexcept { if(!state_->on_owner()) std::terminate(); state_->retired=true; state_->notify(); }
void Pool::shutdown() noexcept {
    auto& s=*state_;
    if(!s.on_owner()) std::terminate();
    if(s.stopping || s.shutting_handles) return;
    s.retired=s.stopping=true;
    for(auto& [id,t]:s.transfers) s.cancel_transfer(*t);
    s.notify();
}
bool Pool::closed() const noexcept { return state_->handles==0; }
} // namespace pal::native_v1::http
