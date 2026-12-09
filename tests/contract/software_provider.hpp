#pragma once
// CPU-only deterministic reference model. No native transport, SDK or device memory.
#include <mflashkv/batch.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <vector>

namespace research {
using namespace mflashkv;
using Page=std::array<uint8_t,kBlockBytes>;
enum class Fault { None, Nvme, Transport, DirtyTransport };

class HostProvider {
    IoLinkDevice* link_;
    std::vector<Page> store_;
    std::vector<IoRequest> requests_;
    std::vector<Fault> faults_;
    IoBatch batch_{};
    Operation op_=Operation::Read;
    size_t next_=0, end_=0, wave_=0;
    bool active_=false, finished_=false, faulted_=false;
    std::vector<size_t> completion_order_;
    bool start_wave() {
        end_=std::min(requests_.size(),next_+wave_);
        // Reject an invalid wave before any page is accessed.
        for(size_t i=next_;i<end_;++i)
            if(!requests_[i].address || requests_[i].block_id>=store_.size()) return false;
        for(size_t i=next_;i<end_;++i) batch_.results[i].code=IoCode::Pending;
        return true;
    }
public:
    HostProvider(IoLinkDevice* link,size_t blocks):link_(link),store_(blocks) {
        for(size_t i=0;i<blocks;++i)
            for(size_t j=0;j<kBlockBytes;++j)
                store_[i][j]=static_cast<uint8_t>((i*37+j*13)%251);
    }
    const Page& page(size_t i) const {return store_.at(i);}
    const std::vector<size_t>& order() const {return completion_order_;}
    bool faulted() const {return faulted_;}
    bool consumable(size_t i) const {
        return finished_ && i<requests_.size() && batch_.results[i].code==IoCode::Success;
    }
    // Model-level acceptance, not native errno or enqueue semantics.
    bool submit(const IoBatch& b, Operation op,size_t depth,const std::vector<Fault>& injection={}) {
        if(active_) return false; // one execution per link
        finished_=false; requests_.clear(); completion_order_.clear();
        if(b.link!=link_ || !b.requests.count || (b.requests.capacity && (!b.results||!b.requests.items))) return false;
        batch_=b; op_=op;
        const size_t n=*b.requests.count,cap=b.requests.capacity;
        if(n>cap || depth<2) {
            for(size_t i=0;i<cap;++i) b.results[i]=IoStatus{};
            return false;
        }
        for(size_t i=0;i<n;++i) b.results[i]=IoStatus{};
        if(faulted_) {
            for(size_t i=0;i<n;++i) b.results[i].code=IoCode::TransportError;
            return false;
        }
        if(n==0){finished_=true;return true;}
        if(!injection.empty() && injection.size()!=n) return false;
        requests_.assign(b.requests.items,b.requests.items+n);
        faults_=injection.empty()?std::vector<Fault>(n,Fault::None):injection;
        // The caller contract requires distinct write destinations.
        if(op==Operation::Write)
            for(size_t i=0;i<n;++i) for(size_t j=0;j<i;++j)
                if(requests_[i].block_id==requests_[j].block_id) return false;
        wave_=depth-1; next_=0;
        active_=start_wave();
        return active_;
    }
    bool finish() {
        if(!active_) return finished_;
        // Detect descriptor/count drift in the bounded reference model.
        // On actual hardware such mutation is forbidden; no recovery is promised.
        if(*batch_.requests.count!=requests_.size()) {
            for(size_t i=next_;i<end_;++i) batch_.results[i].code=IoCode::NotCompleted;
            active_=false; finished_=true; return false;
        }
        for(size_t i=0;i<requests_.size();++i){
            const auto& x=batch_.requests.items[i]; const auto& y=requests_[i];
            if(x.block_id!=y.block_id || x.address!=y.address || x.lkey!=y.lkey) {
                for(size_t j=next_;j<end_;++j) batch_.results[j].code=IoCode::NotCompleted;
                active_=false;finished_=true;return false;
            }
        }
        bool success=true;
        while(true) {
            bool bad=false;
            // Deterministic reverse order within a wave challenges index association.
            for(size_t k=end_;k>next_;--k){
                const size_t i=k-1; const auto& req=requests_[i]; auto& out=batch_.results[i];
                const auto fault=faults_[i];
                completion_order_.push_back(i);
                if(fault==Fault::DirtyTransport && op_==Operation::Read)
                    std::memcpy(req.address,store_[req.block_id].data(),kBlockBytes/2);
                if(fault==Fault::None){
                    if(op_==Operation::Read) std::memcpy(req.address,store_[req.block_id].data(),kBlockBytes);
                    else std::memcpy(store_[req.block_id].data(),req.address,kBlockBytes);
                    out.code=IoCode::Success;
                } else if(fault==Fault::Nvme) {
                    out.code=IoCode::NvmeError; out.nvme_sct=1;out.nvme_sc=2; bad=true;
                } else {
                    out.code=IoCode::TransportError; faulted_=true;bad=true;
                }
            }
            next_=end_;
            if(bad){success=false;break;}
            if(next_==requests_.size()) break;
            if(!start_wave()){success=false;break;}
        }
        active_=false;finished_=true;
        return success;
    }
};

// Publication reference: external completion/quiescence is an INPUT, never inferred
// from a status code or a CPU/GPU fence. Old mapping is retained until commit.
struct Ticket { size_t slot; uint64_t generation; };
class Publication {
    struct Slot {
        Page page{};
        uint64_t generation=0;
        size_t readers=0;
        bool in_flight=false;
    };
    std::array<Slot,4> slots_{};
    size_t current_=0;
    uint64_t latest_=0;
    bool live(Ticket t) const {
        return t.slot<slots_.size() && slots_[t.slot].in_flight &&
               slots_[t.slot].generation==t.generation;
    }
public:
    Publication(){slots_[0].page.fill(7);}
    size_t current() const {return current_;}
    uint8_t visible() const {return slots_[current_].page[0];}
    bool reusable(size_t i) const {
        return i<slots_.size() && i!=current_ && !slots_[i].in_flight && !slots_[i].readers;
    }
    size_t acquire(){++slots_[current_].readers;return current_;}
    uint8_t read(size_t i) const {
        if(!slots_.at(i).readers) throw std::logic_error("unleased read");
        return slots_[i].page[0];
    }
    void release(size_t i){
        if(!slots_.at(i).readers) throw std::logic_error("unleased release");
        --slots_[i].readers;
    }
    std::optional<Ticket> reserve(){
        for(size_t i=0;i<slots_.size();++i) if(reusable(i)){
            auto& s=slots_[i];s.in_flight=true;s.generation=++latest_;
            return Ticket{i,s.generation};
        }
        return std::nullopt;
    }
    // Represents a write that could arrive before a final transport status.
    bool dma(Ticket t,uint8_t value){
        if(!live(t)) return false;
        slots_[t.slot].page.fill(value);
        return true;
    }
    bool complete(Ticket t,IoCode code,bool transport_quiesced){
        if(!live(t) || !transport_quiesced || code==IoCode::Pending) return false;
        auto& slot=slots_[t.slot];slot.in_flight=false;
        if(code!=IoCode::Success || t.generation!=latest_) return false;
        current_=t.slot;
        return true;
    }
};
}
