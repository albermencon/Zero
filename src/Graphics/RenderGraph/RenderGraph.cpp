#include <Engine/Graphics/RenderGraph.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <queue>
#include <sstream>
#include <utility>

namespace Zero::RG
{
    namespace
    {
        std::atomic<uint64_t> nextGeneration{1};
        bool graphics(Op op) {
            return op == Op::DrawList || op == Op::FullscreenTriangle || op == Op::NativeUI || op == Op::ImGui;
        }
        bool output(Op op) { return op == Op::Present || op == Op::Export || op == Op::Capture; }
        bool attachment(Access a) { return a == Access::DepthRead || a == Access::DepthWrite || a == Access::Color; }
        bool writes(Access a) {
            return a == Access::StorageWrite || a == Access::StorageReadWrite || a == Access::Color ||
                   a == Access::DepthWrite || a == Access::TransferDst;
        }
        bool shader(Access a) {
            return a == Access::Sample || a == Access::Uniform || a == Access::StorageRead ||
                   a == Access::StorageWrite || a == Access::StorageReadWrite;
        }
        bool allowed(const Desc& d, Access a) {
            if (a == Access::External)
                return d.source != Source::Swapchain;
            if (d.source == Source::Swapchain)
                return a == Access::Color || a == Access::Present || a == Access::TransferSrc;
            if (d.kind == Kind::Buffer)
                return !attachment(a) && a != Access::Sample && a != Access::Present;
            if (a == Access::Sample || a == Access::TransferDst || a == Access::TransferSrc) return true;
            if (d.format == Format::Depth32) return a == Access::DepthRead || a == Access::DepthWrite;
            return a == Access::Color || a == Access::StorageWrite || a == Access::StorageRead || a == Access::StorageReadWrite;
        }
        Layout layoutFor(const Desc& d, Access a, bool storage, bool readOnlyDepth) {
            if (d.kind == Kind::Buffer) return Layout::Undefined;
            switch (a) {
            case Access::Color: return Layout::Color;
            case Access::DepthRead: return readOnlyDepth ? Layout::DepthReadOnly : Layout::Depth;
            case Access::DepthWrite: return Layout::Depth;
            case Access::Present: return Layout::Present;
            case Access::TransferSrc: return Layout::TransferSrc;
            case Access::TransferDst: return Layout::TransferDst;
            case Access::Sample:
                if (d.format == Format::Depth32) return Layout::DepthReadOnly;
                return storage ? Layout::General : Layout::Sampled;
            default: return Layout::General;
            }
        }
        uint32_t ceilDiv(uint32_t n, uint32_t divisor) { return n / divisor + (n % divisor != 0); }
    }

    Graph::Graph() : generation_(nextGeneration++) {}
    Graph::Graph(Graph&& other) : Graph() { *this = std::move(other); }
    Graph& Graph::operator=(Graph&& other) {
        if (this != &other) {
            generation_ = other.generation_;
            nodes_ = std::move(other.nodes_);
            resources_ = std::move(other.resources_);
            imports_ = std::move(other.imports_);
            error_ = std::move(other.error_);
            other.clear();
        }
        return *this;
    }
    void Graph::clear() {
        generation_ = nextGeneration++;
        resources_.clear(); nodes_.clear(); imports_.clear(); error_.clear();
    }
    Version Graph::declare(std::string name, Desc desc) {
        uint32_t id = static_cast<uint32_t>(resources_.size());
        if (desc.source != Source::Transient) {
            const auto key = uint64_t(desc.kind) << 48 | uint64_t(desc.source) << 32 | desc.handle;
            auto [it, inserted] = imports_.emplace(key, id);
            if (!inserted) {
                if (resources_[it->second].desc != desc) error_ = name + ": inconsistent repeated import";
                return {generation_, it->second, 0};
            }
        }
        resources_.push_back({std::move(name), desc});
        return {generation_, id, 0};
    }
    Image Graph::image(std::string n, Desc d) { d.kind = Kind::Image; return {declare(std::move(n), d)}; }
    Buffer Graph::buffer(std::string n, Desc d) { d.kind = Kind::Buffer; return {declare(std::move(n), d)}; }
    Image Graph::importTexture(TextureHandle h, Format format, Extent extent, bool valid) {
        return image("Texture " + std::to_string(h.value),
            {.source=Source::External, .format=format, .extent=extent, .handle=h.value, .initialized=valid});
    }
    Buffer Graph::importBuffer(BufferHandle h, uint64_t bytes, bool valid) {
        return buffer("Buffer " + std::to_string(h.value),
            {.source=Source::External, .bytes=bytes, .handle=h.value, .initialized=valid});
    }
    Pass Graph::add(std::string n, Command cmd, bool effect) {
        nodes_.push_back({std::move(n), cmd, effect});
        return {generation_, static_cast<uint32_t>(nodes_.size()-1)};
    }
    bool Graph::check(Pass p) {
        if (p.generation == generation_ && p.index < nodes_.size()) return true;
        error_ = "stale or invalid pass"; return false;
    }
    void Graph::after(Pass p, Pass prev) { if (check(p) && check(prev)) nodes_[p.index].after.push_back(prev); }
    Version Graph::use(Pass p, Version v, Kind kind, Access a, Stage s, bool write, Load load) {
        if (!check(p)) return {};
        if (v.generation != generation_ || v.resource >= resources_.size() ||
            resources_[v.resource].desc.kind != kind || v.number >= resources_[v.resource].versions) {
            error_ = nodes_[p.index].name + ": stale or invalid version"; return {};
        }
        auto& r = resources_[v.resource];
        if (write && v.number + 1 != r.versions) {
            error_ = nodes_[p.index].name + ": competing writes to " + r.name; return {};
        }
        if (write) ++r.versions;
        nodes_[p.index].uses.push_back({v,a,s,write,load});
        if (write) ++v.number;
        return v;
    }
    void Graph::read(Pass p, Image v, Access a, Stage s) { use(p,v,Kind::Image,a,s,false,Load::Preserve); }
    void Graph::read(Pass p, Buffer v, Access a, Stage s) { use(p,v,Kind::Buffer,a,s,false,Load::Preserve); }
    Image Graph::write(Pass p, Image v, Access a, Load l, Stage s) { return {use(p,v,Kind::Image,a,s,true,l)}; }
    Buffer Graph::write(Pass p, Buffer v, Access a, Load l, Stage s) { return {use(p,v,Kind::Buffer,a,s,true,l)}; }
    void Graph::patch(Pass p, Version v, Binding b, uint32_t offset, Stage s) {
        if (check(p)) nodes_[p.index].patches.push_back({v,b,offset,s});
    }
    void Graph::exportImage(Image value) { read(add("Export image", {.op=Op::Export}), value, Access::External); }
    void Graph::exportBuffer(Buffer value) { read(add("Export buffer", {.op=Op::Export}), value, Access::External); }
    void Graph::present(Image color) { read(add("Present", {.op=Op::Present}), color, Access::Present); }
    void Graph::dispatchCovering(Pass p, Image output, std::array<uint32_t,3> localSize) {
        if (check(p)) {
            nodes_[p.index].command.covering = output;
            nodes_[p.index].command.localSize = localSize;
        }
    }

    Plan Graph::compile(uint32_t width, uint32_t height, std::span<const State> initial) const {
        Plan plan;
        plan.error = error_;
        if (!plan) return plan;
        auto fail = [&](std::string message) { plan.error = std::move(message); return std::move(plan); };
        struct Value { uint32_t writer = Invalid; std::vector<uint32_t> readers; };
        std::vector<std::vector<Value>> values;
        plan.lifetimes.resize(resources_.size());
        for (const auto& r : resources_) {
            const auto& d = r.desc;
            if ((d.source == Source::Transient && (d.initialized || (d.kind == Kind::Image && d.format == Format::Surface))) ||
                (d.source == Source::External && !d.handle) ||
                (d.source == Source::Swapchain && (d.format != Format::Surface || d.initialized)) ||
                (d.source == Source::SceneDepth && d.format != Format::Depth32) ||
                (d.kind == Kind::Buffer && d.source == Source::Transient && !d.bytes))
                return fail(r.name + ": invalid descriptor");
            if (d.kind == Kind::Image) {
                if (!d.extent.divisor || (!d.extent.width != !d.extent.height)) return fail(r.name + ": invalid extent");
                auto& life = plan.lifetimes[values.size()];
                life.width = d.extent.width ? d.extent.width : ceilDiv(width,d.extent.divisor);
                life.height = d.extent.height ? d.extent.height : ceilDiv(height,d.extent.divisor);
                if (!life.width || !life.height) return fail(r.name + ": zero extent");
            }
            values.emplace_back(r.versions);
        }
        const uint32_t count = static_cast<uint32_t>(nodes_.size());
        uint32_t present = Invalid;
        for (uint32_t i = 0; i < count; ++i) {
            const auto& n = nodes_[i];
            const auto& cmd = n.command;
            if (cmd.op == Op::Present) {
                if (present != Invalid || n.uses.size() != 1 || n.uses[0].access != Access::Present)
                    return fail(n.name + ": invalid presentation");
                present = i;
            }
            if (cmd.constantSize > cmd.constants.size() || cmd.constantSize % 4) return fail(n.name + ": invalid constants");
            if ((cmd.op == Op::Dispatch || cmd.op == Op::FullscreenTriangle) && !cmd.pipeline.IsValid())
                return fail(n.name + ": missing pipeline");
            if (cmd.op == Op::Dispatch) {
                for (auto v : cmd.groups) if (!v) return fail(n.name + ": empty dispatch");
                for (auto v : cmd.localSize) if (!v) return fail(n.name + ": invalid workgroup size");
            }
            std::unordered_map<uint32_t, uint32_t> accesses;
            for (const auto& u : n.uses) {
                const auto& r = resources_[u.value.resource];
                if (!allowed(r.desc,u.access) || writes(u.access) != u.write || shader(u.access) != (u.stage != Stage::Fixed) ||
                    (u.access == Access::External && cmd.op != Op::Export) ||
                    (attachment(u.access) && !graphics(cmd.op)) ||
                    (graphics(cmd.op) && u.stage == Stage::Compute) ||
                    (cmd.op == Op::Dispatch && shader(u.access) && u.stage != Stage::Compute) ||
                    (u.access == Access::StorageReadWrite && u.load != Load::Preserve) ||
                    (u.load == Load::Clear && !attachment(u.access)))
                    return fail(n.name + ": invalid access to " + r.name);
                if ((!u.write || u.load == Load::Preserve) && !u.value.number && !r.desc.initialized)
                    return fail(n.name + ": undefined contents of " + r.name);
                auto& mask = accesses[u.value.resource];
                if (mask && (u.write || (mask & (bit(Access::StorageWrite)|bit(Access::StorageReadWrite)|bit(Access::DepthWrite)|bit(Access::Color)|bit(Access::TransferDst)))))
                    return fail(n.name + ": conflicting simultaneous uses of " + r.name);
                mask |= bit(u.access);
                auto& versions = values[u.value.resource];
                if (u.write) versions[u.value.number+1].writer = i;
                if (!u.write || u.load == Load::Preserve) versions[u.value.number].readers.push_back(i);
            }
            if (cmd.covering.resource != Invalid && !std::ranges::any_of(n.uses,[&](const Use& u){
                auto out = u.value; ++out.number;
                return u.write && u.access == Access::StorageWrite && out == cmd.covering;
            })) return fail(n.name + ": dispatch extent has no matching output");
            std::array<bool,128> occupied{};
            for (const auto& patch : n.patches) {
                const auto size = patch.binding == Binding::Address ? 8u : 4u;
                if (patch.offset % size || patch.offset > cmd.constantSize || size > cmd.constantSize-patch.offset)
                    return fail(n.name + ": invalid patch offset");
                for (uint32_t b=0;b<size;++b) if (std::exchange(occupied[patch.offset+b],true)) return fail(n.name + ": overlapping patches");
                const bool found = std::ranges::any_of(n.uses,[&](const Use& u){
                    auto v = u.value;
                    if (u.write) ++v.number;
                    if (v != patch.value || patch.stage != u.stage) return false;
                    const auto kind = resources_[v.resource].desc.kind;
                    switch (patch.binding) {
                    case Binding::Address: return kind == Kind::Buffer && shader(u.access);
                    case Binding::StorageIndex: return kind == Kind::Image && (u.access == Access::StorageWrite || u.access == Access::StorageReadWrite || u.access == Access::StorageRead);
                    case Binding::SampledIndex: return u.access == Access::Sample;
                    default: return kind == Kind::Image;
                    }
                });
                if (!found) return fail(n.name + ": unbound constant patch");
            }
        }
        std::vector<std::vector<uint32_t>> deps(count), next(count);
        std::vector<uint32_t> degree(count), stack;
        plan.live.resize(count);
        for (uint32_t i=0;i<count;++i) {
            const auto& n=nodes_[i];
            if (n.sideEffect || output(n.command.op)) stack.push_back(i);
            for (auto prev:n.after) deps[i].push_back(prev.index);
            for (auto& u:n.uses) if (!u.write || u.load==Load::Preserve) {
                auto p=values[u.value.resource][u.value.number].writer;
                if (p!=Invalid) deps[i].push_back(p);
            }
        }
        while (!stack.empty()) {
            auto i=stack.back(); stack.pop_back();
            if (plan.live[i]) continue;
            plan.live[i]=true;
            stack.insert(stack.end(),deps[i].begin(),deps[i].end());
        }
        auto edge=[&](uint32_t from,uint32_t to,Version v,const char* why) {
            if (from==Invalid || to==Invalid || !plan.live[from] || !plan.live[to]) return;
            next[from].push_back(to); ++degree[to]; plan.edges.push_back({from,to,v,why});
        };
        for (uint32_t i=0;i<count;++i) if(plan.live[i]) {
            for (auto p:nodes_[i].after) edge(p.index,i,{},"order");
            if(i!=present) edge(i,present,{},"terminal");
        }
        for (uint32_t r=0;r<values.size();++r) {
            uint32_t writer=Invalid;
            std::vector<uint32_t> readers;
            for(uint32_t j=0;j<values[r].size();++j) {
                const auto& value=values[r][j];
                Version v{generation_,r,j};
                if(value.writer!=Invalid && plan.live[value.writer]) {
                    edge(writer,value.writer,v,"WAW");
                    for(auto reader:readers) if(reader!=value.writer) edge(reader,value.writer,v,"WAR");
                    readers.clear(); writer=value.writer;
                }
                for(auto reader:value.readers) if(plan.live[reader]) {
                    edge(writer,reader,v,"RAW"); readers.push_back(reader);
                }
            }
        }
        using Ready = std::pair<bool,uint32_t>;
        std::priority_queue<Ready,std::vector<Ready>,std::greater<>> ready;
        auto enqueue=[&](uint32_t i){ready.emplace(graphics(nodes_[i].command.op),i);};
        for(uint32_t i=0;i<count;++i) if(plan.live[i] && !degree[i]) enqueue(i);
        std::vector<uint32_t> order;
        while(!ready.empty()) {
            auto i=ready.top().second; ready.pop(); order.push_back(i);
            for(auto dst:next[i]) if(!--degree[dst]) enqueue(dst);
        }
        if(order.size()!=std::ranges::count(plan.live,true)) {
            std::ostringstream s; s<<"cycle";
            for(auto& e:plan.edges) if(degree[e.from] && degree[e.to]) {
                s<<" ["<<nodes_[e.from].name<<" -> "<<nodes_[e.to].name<<" "<<e.reason;
                if(e.value.resource!=Invalid) s<<" "<<resources_[e.value.resource].name<<" v"<<e.value.number;
                s<<"]";
            }
            return fail(s.str());
        }
        for(uint32_t i=0;i<order.size();++i) for(auto& u:nodes_[order[i]].uses) {
            auto& life=plan.lifetimes[u.value.resource];
            life.first=std::min(life.first,i); life.last=i; life.usages|=bit(u.access);
        }

        struct History { State lastWrite{}, readers{}, visible{}; Layout layout=Layout::Undefined; uint32_t step=Invalid, lastWriteStep=Invalid; };
        std::vector<History> history(resources_.size());
        if (!initial.empty() && initial.size()!=resources_.size()) return fail("invalid initial states");
        for (size_t r=0;r<initial.size();++r) {
            history[r].lastWrite=initial[r];
            history[r].layout=initial[r].layout;
        }
        auto combine=[](State& into,State s){into.accesses|=s.accesses; into.stages|=s.stages;};
        for(size_t oi=0; oi<order.size(); ++oi) {
            const auto id=order[oi];
            const auto& node=nodes_[id];
            Step step; step.rendering=graphics(node.command.op);
            struct Demand { State state{}; bool write=false, local=false; };
            std::vector<std::pair<uint32_t,Demand>> demands;
            std::unordered_map<uint32_t,size_t> demandIndex;
            std::unordered_map<uint32_t,bool> samples;
            for (const auto& u:node.uses) if(u.access==Access::Sample) samples.emplace(u.value.resource,true);
            for(const auto& u:node.uses) {
                if (u.access == Access::External) continue;
                auto r=u.value.resource;
                auto [it,inserted]=demandIndex.emplace(r,demands.size());
                if(inserted) demands.emplace_back(r,Demand{});
                auto& demand=demands[it->second].second;
                bool sampled=samples.contains(r);
                bool ro=sampled || history[r].layout==Layout::DepthReadOnly;
                auto layout=layoutFor(resources_[r].desc,u.access,plan.lifetimes[r].usages &
                    (bit(Access::StorageWrite)|bit(Access::StorageReadWrite)|bit(Access::StorageRead)),ro);
                if(demand.state.accesses && layout!=demand.state.layout) return fail(node.name + ": incompatible simultaneous layouts");
                demand.state.layout=layout; demand.state.accesses|=bit(u.access); demand.state.stages|=bit(u.stage);
                demand.write|=u.write; demand.local=attachment(u.access) && !sampled;
                if(attachment(u.access)) {
                    auto& att=u.access==Access::Color ? step.color : step.depth;
                    if(att.resource!=Invalid) return fail(node.name + ": multiple attachments of the same kind");
                    att={r,u.load,false,layout==Layout::DepthReadOnly};
                }
            }
            if(step.rendering && step.color.resource==Invalid && step.depth.resource==Invalid) return fail(node.name + ": missing attachments");
            if(step.color.resource!=Invalid && step.depth.resource!=Invalid) {
                auto& c=plan.lifetimes[step.color.resource]; auto& d=plan.lifetimes[step.depth.resource];
                if(c.width!=d.width || c.height!=d.height) return fail(node.name + ": incompatible attachment extents");
            }
            bool merge=step.rendering && !plan.steps.empty() && plan.steps.back().rendering;
            if(merge) {
                const auto curIdx = static_cast<uint32_t>(plan.steps.size() - 1);
                const auto& prev=plan.steps.back();
                merge=prev.color.resource==step.color.resource && prev.depth.resource==step.depth.resource &&
                    prev.depth.readOnly==step.depth.readOnly &&
                    (step.color.resource==Invalid || step.color.load==Load::Preserve) &&
                    (step.depth.resource==Invalid || step.depth.load==Load::Preserve);
                for(auto& [r,d]:demands) {
                    const auto& h=history[r];
                    if(!d.local && h.step==curIdx &&
                       (d.write || h.layout!=d.state.layout || (h.lastWriteStep==curIdx && h.lastWrite.accesses &&
                       ((d.state.stages & ~h.visible.stages) || (d.state.accesses & ~h.visible.accesses))))) merge=false;
                }
            }
            if(!merge) plan.steps.push_back(std::move(step));
            auto& current=plan.steps.back();
            const auto index=static_cast<uint32_t>(plan.steps.size()-1);
            for(auto& [r,d]:demands) {
                auto& h=history[r];
                bool local=merge && d.local && h.step==index;
                bool layoutChange=h.layout!=d.state.layout;
                bool needsVisibility=h.lastWrite.accesses && ((d.state.stages & ~h.visible.stages) || (d.state.accesses & ~h.visible.accesses));
                if(!local && (layoutChange || needsVisibility || (d.write && (h.readers.accesses || h.lastWrite.accesses)))) {
                    State src=h.lastWrite;
                    if(layoutChange || d.write) combine(src,h.readers);
                    src.layout=h.layout;
                    State dst=d.state;
                    if(!d.write) {
                        const bool isStorage = (plan.lifetimes[r].usages &
                            (bit(Access::StorageWrite)|bit(Access::StorageReadWrite)|bit(Access::StorageRead))) != 0;
                        for(size_t oj=oi+1; oj<order.size(); ++oj) {
                            const auto& fn=nodes_[order[oj]];
                            bool fWrite=false, fMismatch=false, fSamples=false;
                            for(const auto& fu:fn.uses)
                                if(fu.value.resource==r && fu.access==Access::Sample) fSamples=true;
                            State fRead{};
                            for(const auto& fu:fn.uses) {
                                if(fu.value.resource!=r || fu.access==Access::External) continue;
                                if(fu.write) { fWrite=true; break; }
                                const bool fro = fSamples || dst.layout==Layout::DepthReadOnly;
                                const auto fl = layoutFor(resources_[r].desc, fu.access, isStorage, fro);
                                if(fl!=dst.layout) { fMismatch=true; break; }
                                fRead.accesses |= bit(fu.access);
                                fRead.stages |= bit(fu.stage);
                            }
                            if(fWrite || fMismatch) break;
                            combine(dst, fRead);
                        }
                    }
                    current.barriers.push_back({r,src,dst});
                    combine(h.visible,dst);
                }
                if(d.write) {h.lastWrite=d.state; h.readers={}; h.visible={}; h.lastWriteStep=index;}
                else combine(h.readers,d.state);
                h.layout=d.state.layout; h.step=index;
            }
            current.passes.push_back(id);
        }
        for (auto& h:history) {
            State state=h.lastWrite; combine(state,h.readers); state.layout=h.layout;
            plan.finalStates.push_back(state);
        }
        // Scan backwards: only a read of incoming contents requires the preceding store.
        std::vector<bool> needed(resources_.size());
        for(auto it=plan.steps.rbegin();it!=plan.steps.rend();++it) {
            for(auto* a:{&it->color,&it->depth}) if(a->resource!=Invalid) a->store=needed[a->resource];
            for(auto p=it->passes.rbegin();p!=it->passes.rend();++p) {
                for(auto& u:nodes_[*p].uses)
                    if(u.write && u.load!=Load::Preserve) needed[u.value.resource]=false;
                for(auto& u:nodes_[*p].uses)
                    if(!u.write || u.load==Load::Preserve) needed[u.value.resource]=true;
            }
        }
        return plan;
    }
    std::string Graph::dump(const Plan& plan) const {
        std::ostringstream out;
        if(!plan) out<<plan.error<<'\n';
        for(size_t i=0;i<plan.live.size();++i) out<<(plan.live[i]?"live ":"culled ")<<nodes_[i].name<<'\n';
        for(const auto& e:plan.edges) out<<nodes_[e.from].name<<" -> "<<nodes_[e.to].name<<" "<<e.reason<<" r"<<e.value.resource<<" v"<<e.value.number<<'\n';
        for(const auto& s:plan.steps) {
            for(auto& b:s.barriers) out<<"barrier r"<<b.resource<<" "<<b.before.accesses<<" -> "<<b.after.accesses<<'\n';
            if(s.rendering) out<<"BeginRendering\n";
            for(auto id:s.passes) out<<nodes_[id].name<<'\n';
            if(s.rendering) out<<"EndRendering\n";
        }
        return out.str();
    }
}
