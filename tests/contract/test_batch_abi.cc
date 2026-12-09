#include "software_provider.hpp"
#include <cstddef>
#include <iostream>
#include <string>
#include <type_traits>
using namespace research;
using namespace mflashkv;

static_assert(sizeof(void*)==8);
static_assert(kBlockBytes==4096);
static_assert(sizeof(IoRequest)==24 && alignof(IoRequest)==8);
static_assert(offsetof(IoRequest,block_id)==0 && offsetof(IoRequest,address)==8 && offsetof(IoRequest,lkey)==16);
static_assert(sizeof(IoStatus)==64 && alignof(IoStatus)==64);
static_assert(offsetof(IoStatus,code)==0 && offsetof(IoStatus,nvme_sct)==4 && offsetof(IoStatus,nvme_sc)==5);
static_assert(sizeof(RequestView)==24 && offsetof(RequestView,count)==8 && offsetof(RequestView,capacity)==16);
static_assert(sizeof(IoBatch)==40 && offsetof(IoBatch,requests)==8 && offsetof(IoBatch,results)==32);
static_assert(std::is_trivially_copyable_v<IoBatch> && std::is_trivially_copyable_v<IoRequest>);
static_assert(static_cast<uint32_t>(IoCode::Pending)==0 && static_cast<uint32_t>(IoCode::Success)==1 &&
              static_cast<uint32_t>(IoCode::NvmeError)==2 && static_cast<uint32_t>(IoCode::TransportError)==3 &&
              static_cast<uint32_t>(IoCode::NotCompleted)==4);

static unsigned checks=0,failures=0;
#define CHECK(x) do { if(!(x)) throw std::runtime_error(#x); ++checks; } while(0)

struct Fixture {
    IoLinkDevice link{};
    HostProvider provider{&link,8};
    std::array<Page,5> buffers{};
    std::array<IoRequest,5> req{};
    std::array<IoStatus,6> results{};
    uint32_t count=5;
    Fixture(){
        for(size_t i=0;i<req.size();++i){
            buffers[i].fill(0xee);
            req[i]={i,buffers[i].data(),123};
        }
        results[5].code=IoCode::Success; // canary outside capacity
    }
    IoBatch batch(){return IoBatch{&link,{req.data(),&count,5},results.data()};}
    void canary(){CHECK(results[5].code==IoCode::Success);}
};

static void abi(){
    IoStatus s{};
    CHECK(s.code==IoCode::NotCompleted && s.nvme_sct==0 && s.nvme_sc==0);
    std::array<IoStatus,2> a{};
    CHECK(reinterpret_cast<uintptr_t>(a.data())%64==0);
    CHECK(reinterpret_cast<uintptr_t>(&a[1])-reinterpret_cast<uintptr_t>(&a[0])==64);
}
static void reverse_waves(){
    Fixture f;
    CHECK(f.provider.submit(f.batch(),Operation::Read,3));
    CHECK(f.results[0].code==IoCode::Pending && f.results[1].code==IoCode::Pending);
    CHECK(f.results[2].code==IoCode::NotCompleted && !f.provider.consumable(0));
    CHECK(!f.provider.submit(f.batch(),Operation::Read,3));
    CHECK(f.provider.finish());
    CHECK((f.provider.order()==std::vector<size_t>{1,0,3,2,4}));
    for(size_t i=0;i<5;++i){CHECK(f.provider.consumable(i));CHECK(f.buffers[i]==f.provider.page(i));}
    f.canary();
}
static void zero_and_replay(){
    Fixture f;f.count=0;
    CHECK(f.provider.submit(f.batch(),Operation::Read,2));CHECK(f.provider.finish());CHECK(f.provider.order().empty());
    f.count=1;f.req[0].block_id=7;
    CHECK(f.provider.submit(f.batch(),Operation::Read,2));CHECK(f.provider.finish());
    CHECK(f.buffers[0]==f.provider.page(7));
    f.count=2;f.req[0].block_id=6;
    CHECK(f.provider.submit(f.batch(),Operation::Read,3));CHECK(f.provider.finish());
    CHECK(f.buffers[0]==f.provider.page(6));CHECK(f.buffers[1]==f.provider.page(1));f.canary();
}
static void oversized(){
    Fixture f;f.count=6;
    CHECK(!f.provider.submit(f.batch(),Operation::Read,3));
    for(size_t i=0;i<5;++i)CHECK(f.results[i].code==IoCode::NotCompleted);
    f.canary();
    f.count=1;CHECK(!f.provider.submit(f.batch(),Operation::Read,1));
    CHECK(f.results[0].code==IoCode::NotCompleted);
}
static void invalid_later_wave(){
    Fixture f;f.req[3].block_id=8;
    CHECK(f.provider.submit(f.batch(),Operation::Read,3));CHECK(!f.provider.finish());
    for(size_t i=0;i<2;++i) CHECK(f.provider.consumable(i));
    for(size_t i=2;i<5;++i){CHECK(f.results[i].code==IoCode::NotCompleted);CHECK(!f.provider.consumable(i));}
    f.canary();
}
static void nvme_error(){
    Fixture f;
    std::vector<Fault> v(5,Fault::None);v[2]=Fault::Nvme;
    CHECK(f.provider.submit(f.batch(),Operation::Read,3,v));CHECK(!f.provider.finish());
    CHECK(f.provider.consumable(0)&&f.provider.consumable(1));
    CHECK(f.results[2].code==IoCode::NvmeError && f.results[2].nvme_sct==1 && f.results[2].nvme_sc==2);
    CHECK(!f.provider.consumable(2));CHECK(f.results[4].code==IoCode::NotCompleted);CHECK(!f.provider.faulted());
    f.canary();
}
static void dirty_transport(){
    Fixture f;std::vector<Fault> v(5,Fault::None);v[2]=Fault::DirtyTransport;
    CHECK(f.provider.submit(f.batch(),Operation::Read,3,v));CHECK(!f.provider.finish());
    CHECK(f.provider.consumable(0)&&f.provider.consumable(1));
    CHECK(f.results[2].code==IoCode::TransportError && !f.provider.consumable(2));
    CHECK(f.buffers[2][0]==f.provider.page(2)[0] && f.buffers[2][kBlockBytes-1]==0xee);
    CHECK(f.results[4].code==IoCode::NotCompleted && f.provider.faulted());
    Fixture independent;
    CHECK(independent.provider.submit(independent.batch(),Operation::Read,3));CHECK(independent.provider.finish());
    CHECK(!f.provider.submit(f.batch(),Operation::Read,3));f.canary();
}
static void stable_descriptors(){
    Fixture f;CHECK(f.provider.submit(f.batch(),Operation::Read,3));
    f.req[0].block_id=7;CHECK(!f.provider.finish());CHECK(!f.provider.consumable(0));f.canary();
    Fixture g;CHECK(g.provider.submit(g.batch(),Operation::Read,3));--g.count;
    CHECK(!g.provider.finish());CHECK(!g.provider.consumable(0));g.canary();
}
static void write_and_read(){
    Fixture f;f.count=2;f.buffers[0].fill(19);f.buffers[1].fill(42);
    CHECK(f.provider.submit(f.batch(),Operation::Write,2));CHECK(f.provider.finish());
    CHECK(f.provider.page(0)==f.buffers[0]);CHECK(f.provider.page(1)==f.buffers[1]);
    f.buffers[0].fill(0);f.buffers[1].fill(0);
    CHECK(f.provider.submit(f.batch(),Operation::Read,2));CHECK(f.provider.finish());
    CHECK(f.buffers[0][100]==19 && f.buffers[1][100]==42);
    f.req[1].block_id=0;CHECK(!f.provider.submit(f.batch(),Operation::Write,3));f.canary();
}
static void failure_preserves_mapping(){
    Publication p;const auto x=p.reserve();CHECK(x.has_value());
    CHECK(p.dma(*x,11));CHECK(p.visible()==7);
    CHECK(!p.complete(*x,IoCode::TransportError,false));CHECK(!p.reusable(x->slot));
    CHECK(p.dma(*x,12));CHECK(p.visible()==7); // late physical write still targets reserved scratch
    CHECK(!p.complete(*x,IoCode::TransportError,true));CHECK(p.reusable(x->slot));
    CHECK(p.visible()==7);CHECK(!p.dma(*x,99));
    const auto retry=p.reserve();CHECK(retry.has_value());CHECK(p.dma(*retry,13));
    CHECK(!p.complete(*retry,IoCode::Success,false));CHECK(p.visible()==7);
    CHECK(p.complete(*retry,IoCode::Success,true));CHECK(p.visible()==13);
}
static void generations_and_readers(){
    Publication p;size_t old=p.acquire();
    auto a=p.reserve(),b=p.reserve();CHECK(a.has_value()&&b.has_value());CHECK(a->slot!=b->slot);
    CHECK(p.dma(*b,21));CHECK(p.complete(*b,IoCode::Success,true));CHECK(p.visible()==21);
    CHECK(!p.reusable(a->slot));CHECK(p.dma(*a,20));CHECK(!p.complete(*a,IoCode::Success,true));
    CHECK(p.visible()==21 && p.read(old)==7);CHECK(!p.reusable(old));p.release(old);CHECK(p.reusable(old));
    auto c=p.reserve();CHECK(c.has_value());CHECK(!p.dma(*a,99));CHECK(!p.complete(*a,IoCode::Success,true));
    CHECK(p.dma(*c,31));CHECK(p.complete(*c,IoCode::Success,true));CHECK(p.visible()==31);
}
static void staging_exhaustion(){
    Publication p;auto a=p.reserve(),b=p.reserve(),c=p.reserve();
    CHECK(a&&b&&c);CHECK(!p.reserve());CHECK(!p.complete(*a,IoCode::Pending,true));CHECK(!p.reserve());
    CHECK(!p.complete(*a,IoCode::NotCompleted,false));CHECK(!p.reserve());
    CHECK(!p.complete(*a,IoCode::NotCompleted,true));CHECK(p.reserve().has_value());
}
template<typename F> static void run(const char* name,F fn){
    checks=0;
    try{fn();std::cout<<"PASS "<<name<<" "<<checks<<"\n";}
    catch(const std::exception& e){++failures;std::cout<<"FAIL "<<name<<" "<<checks<<" "<<e.what()<<"\n";}
}
int main(){
    run("ABI",abi);run("reverse_waves",reverse_waves);run("zero_and_replay",zero_and_replay);
    run("oversized",oversized);run("invalid_later_wave",invalid_later_wave);run("nvme_error",nvme_error);
    run("dirty_transport",dirty_transport);run("stable_descriptors",stable_descriptors);run("write_and_read",write_and_read);
    run("failure_preserves_mapping",failure_preserves_mapping);run("generations_and_readers",generations_and_readers);
    run("staging_exhaustion",staging_exhaustion);
    return failures?1:0;
}
