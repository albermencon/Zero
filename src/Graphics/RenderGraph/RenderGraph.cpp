#include <Engine/Graphics/RenderGraph.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <functional>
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
        constexpr uint32_t writeMask = bit(Access::StorageWrite) | bit(Access::StorageReadWrite) |
            bit(Access::Color) | bit(Access::DepthWrite) | bit(Access::TransferDst);
        constexpr uint32_t storageMask = bit(Access::StorageRead) | bit(Access::StorageWrite) | bit(Access::StorageReadWrite);

        uint64_t readScopes(const State& state) {
            static_assert(static_cast<unsigned>(Access::External) < 16);
            static_assert(static_cast<unsigned>(Stage::Mesh) == 5);
            constexpr uint32_t shaderBits = bit(Access::Sample) | bit(Access::StorageRead) |
                bit(Access::StorageWrite) | bit(Access::StorageReadWrite) | bit(Access::Uniform);
            auto packShaderAccess = [](uint32_t a) constexpr -> uint64_t {
                uint64_t out = 0;
                if (a & bit(Access::Sample)) out |= 1u << 0;
                if (a & bit(Access::StorageRead)) out |= 1u << 1;
                if (a & bit(Access::StorageWrite)) out |= 1u << 2;
                if (a & bit(Access::StorageReadWrite)) out |= 1u << 3;
                if (a & bit(Access::Uniform)) out |= 1u << 4;
                return out;
            };
            uint64_t scopes = 0;
            if (state.stages & bit(Stage::Fixed))
                scopes |= uint64_t(state.accesses & ~shaderBits);
            const uint64_t packed = packShaderAccess(state.accesses);
            for (unsigned stage = 1; stage <= static_cast<unsigned>(Stage::Mesh); ++stage)
                if (state.stages & (1u << stage))
                    scopes |= packed << (16 + 5 * (stage - 1));
            return scopes;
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
        uint64_t hashImportKey(uint64_t k) noexcept {
            k ^= k >> 30;
            k *= 0xbf58476d1ce4e5b9ull;
            k ^= k >> 27;
            k *= 0x94d049bb133111ebull;
            k ^= k >> 31;
            return k;
        }
        std::string_view formatHandleName(char (&buf)[32], std::string_view prefix, uint32_t value) noexcept {
            std::memcpy(buf, prefix.data(), prefix.size());
            auto [ptr, ec] = std::to_chars(buf + prefix.size(), buf + sizeof(buf), value);
            return {buf, static_cast<size_t>(ptr - buf)};
        }
    }

    Graph::Graph() : generation_(nextGeneration++) {}
    Graph::Graph(Graph&& other) : Graph() { *this = std::move(other); }
    Graph& Graph::operator=(Graph&& other) {
        if (this != &other) {
            generation_ = other.generation_;
            importGen_ = other.importGen_;
            activeResourceCount_ = other.activeResourceCount_;
            activeNodeCount_ = other.activeNodeCount_;
            importCount_ = other.importCount_;
            nodes_ = std::move(other.nodes_);
            resources_ = std::move(other.resources_);
            imports_ = std::move(other.imports_);
            error_ = std::move(other.error_);
            scratch_ = std::move(other.scratch_);
            other.clear();
        }
        return *this;
    }
    void Graph::clear() {
        generation_ = nextGeneration++;
        activeResourceCount_ = 0;
        activeNodeCount_ = 0;
        importCount_ = 0;
        if (++importGen_ == 0) {
            importGen_ = 1;
            for (auto& e : imports_) e.gen = 0;
        }
        error_.clear();
    }
    void Graph::rehashImports() {
        const size_t newCap = imports_.empty() ? 32u : imports_.size() * 2u;
        std::vector<ImportEntry> next(newCap);
        const size_t mask = newCap - 1u;
        for (const auto& entry : imports_) {
            if (entry.gen != importGen_) continue;
            size_t idx = static_cast<size_t>(hashImportKey(entry.key)) & mask;
            while (next[idx].gen == importGen_)
                idx = (idx + 1u) & mask;
            next[idx] = entry;
        }
        imports_ = std::move(next);
    }
    Version Graph::declare(std::string_view name, Desc desc) {
        const uint32_t id = activeResourceCount_;
        if (desc.source != Source::Transient) {
            const auto key = uint64_t(desc.kind) << 48 | uint64_t(desc.source) << 32 | desc.handle;
            if ((static_cast<size_t>(importCount_) + 1u) * 2u > imports_.size())
                rehashImports();
            const size_t mask = imports_.size() - 1u;
            size_t idx = static_cast<size_t>(hashImportKey(key)) & mask;
            while (imports_[idx].gen == importGen_) {
                if (imports_[idx].key == key) {
                    const uint32_t existing = imports_[idx].resourceId;
                    if (resources_[existing].desc != desc) {
                        error_.assign(name);
                        error_.append(": inconsistent repeated import");
                    }
                    return {generation_, existing, 0};
                }
                idx = (idx + 1u) & mask;
            }
            imports_[idx] = {key, importGen_, id};
            ++importCount_;
        }
        if (activeResourceCount_ == resources_.size())
            resources_.emplace_back();
        auto& r = resources_[activeResourceCount_++];
        r.name.assign(name);
        r.desc = desc;
        r.versions = 1;
        return {generation_, id, 0};
    }
    Image Graph::image(std::string_view n, Desc d) { d.kind = Kind::Image; return {declare(n, d)}; }
    Buffer Graph::buffer(std::string_view n, Desc d) { d.kind = Kind::Buffer; return {declare(n, d)}; }
    Image Graph::importTexture(TextureHandle h, Format format, Extent extent, bool valid) {
        char buf[32];
        return image(formatHandleName(buf, "Texture ", h.value),
            {.source=Source::External, .format=format, .extent=extent, .handle=h.value, .initialized=valid});
    }
    Buffer Graph::importBuffer(BufferHandle h, uint64_t bytes, bool valid) {
        char buf[32];
        return buffer(formatHandleName(buf, "Buffer ", h.value),
            {.source=Source::External, .bytes=bytes, .handle=h.value, .initialized=valid});
    }
    Pass Graph::add(std::string_view n, Command cmd, bool effect) {
        const uint32_t idx = activeNodeCount_++;
        if (idx == nodes_.size())
            nodes_.emplace_back();
        auto& node = nodes_[idx];
        node.name.assign(n);
        node.command = cmd;
        node.sideEffect = effect;
        node.uses.clear();
        node.after.clear();
        node.patches.clear();
        return {generation_, idx};
    }
    bool Graph::check(Pass p) {
        if (p.generation == generation_ && p.index < activeNodeCount_) return true;
        error_ = "stale or invalid pass"; return false;
    }
    void Graph::after(Pass p, Pass prev) { if (check(p) && check(prev)) nodes_[p.index].after.push_back(prev); }
    Version Graph::use(Pass p, Version v, Kind kind, Access a, Stage s, bool write, Load load) {
        if (!check(p)) return {};
        if (v.generation != generation_ || v.resource >= activeResourceCount_ ||
            resources_[v.resource].desc.kind != kind || v.number >= resources_[v.resource].versions) {
            error_.assign(nodes_[p.index].name);
            error_.append(": stale or invalid version");
            return {};
        }
        auto& r = resources_[v.resource];
        if (write && v.number + 1 != r.versions) {
            error_.assign(nodes_[p.index].name);
            error_.append(": competing writes to ");
            error_.append(r.name);
            return {};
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
    void Graph::patch(Pass p, Version v, Binding b, uint32_t offset, Stage s, uint64_t addressOffset) {
        if (check(p)) nodes_[p.index].patches.push_back({v,b,offset,s,addressOffset});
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
        (void)compileInto(width, height, initial, plan);
        return plan;
    }

    bool Graph::compileInto(uint32_t width, uint32_t height, std::span<const State> initial, Plan& plan) const {
        auto& scratch = scratch_;
        auto recycleSteps = [&]() {
            for (auto& s : plan.steps)
                scratch.recycledSteps.push_back(std::move(s));
            plan.steps.clear();
        };
        plan.lifetimes.clear();
        plan.finalStates.clear();
        plan.edges.clear();
        plan.live.clear();
        plan.error.clear();
        recycleSteps();
        if (!error_.empty()) {
            plan.error.assign(error_);
            return false;
        }
        auto fail = [&](std::string_view a, std::string_view b = {}, std::string_view c = {}) {
            plan.error.assign(a);
            plan.error.append(b);
            plan.error.append(c);
            recycleSteps();
            return false;
        };
        auto appendLink = [](List& list, std::vector<Link>& pool, uint32_t val) {
            const uint32_t idx = static_cast<uint32_t>(pool.size());
            pool.push_back({val, Invalid});
            if (list.tail == Invalid) list.head = idx;
            else pool[list.tail].next = idx;
            list.tail = idx;
        };
        const uint32_t resourceCount = activeResourceCount_;
        scratch.valueOffsets.clear();
        scratch.valueOffsets.reserve(resourceCount);
        scratch.values.clear();
        scratch.readerLinks.clear();
        plan.lifetimes.assign(resourceCount, {});
        for (uint32_t rIdx = 0; rIdx < resourceCount; ++rIdx) {
            const auto& r = resources_[rIdx];
            const auto& d = r.desc;
            if ((d.source == Source::Transient && (d.initialized || (d.kind == Kind::Image && d.format == Format::Surface))) ||
                (d.source == Source::External && !d.handle) ||
                (d.source == Source::Swapchain && (d.format != Format::Surface || d.initialized)) ||
                (d.source == Source::SceneDepth && d.format != Format::Depth32) ||
                (d.kind == Kind::Buffer && d.source == Source::Transient && !d.bytes))
                return fail(r.name, ": invalid descriptor");
            if (d.kind == Kind::Image) {
                if (!d.extent.divisor || (!d.extent.width != !d.extent.height)) return fail(r.name, ": invalid extent");
                auto& life = plan.lifetimes[rIdx];
                life.width = d.extent.width ? d.extent.width : ceilDiv(width,d.extent.divisor);
                life.height = d.extent.height ? d.extent.height : ceilDiv(height,d.extent.divisor);
                if (!life.width || !life.height) return fail(r.name, ": zero extent");
            }
            if (r.versions == 1) {
                scratch.valueOffsets.push_back(Invalid);
            } else {
                scratch.valueOffsets.push_back(static_cast<uint32_t>(scratch.values.size()));
                scratch.values.resize(scratch.values.size() + r.versions);
            }
        }
        const uint32_t count = activeNodeCount_;
        uint32_t present = Invalid, capture = Invalid;
        scratch.accesses.assign(resourceCount, 0u);
        auto& accesses = scratch.accesses;
        for (uint32_t i = 0; i < count; ++i) {
            const auto& n = nodes_[i];
            const auto& cmd = n.command;
            if (cmd.op == Op::Capture) {
                if (capture != Invalid || n.uses.size() != 1 || n.uses.front().access != Access::TransferSrc ||
                    resources_[n.uses.front().value.resource].desc.source != Source::Swapchain)
                    return fail(n.name, ": invalid capture source or duplicate capture");
                capture = i;
            }
            if (cmd.op == Op::Present) {
                if (present != Invalid || n.uses.size() != 1 || n.uses[0].access != Access::Present)
                    return fail(n.name, ": invalid presentation");
                present = i;
            }
            if (cmd.constantSize > cmd.constants.size() || cmd.constantSize % 4) return fail(n.name, ": invalid constants");
            if ((cmd.op == Op::Dispatch || cmd.op == Op::FullscreenTriangle) && !cmd.pipeline.IsValid())
                return fail(n.name, ": missing pipeline");
            if (cmd.op == Op::Dispatch) {
                for (auto v : cmd.groups) if (!v) return fail(n.name, ": empty dispatch");
                for (auto v : cmd.localSize) if (!v) return fail(n.name, ": invalid workgroup size");
            }
            for (const auto& u : n.uses) {
                const auto& r = resources_[u.value.resource];
                if (!allowed(r.desc,u.access) || bool(writeMask & bit(u.access)) != u.write || shader(u.access) != (u.stage != Stage::Fixed) ||
                    (u.access == Access::External && cmd.op != Op::Export) ||
                    (attachment(u.access) && !graphics(cmd.op)) ||
                    (graphics(cmd.op) && u.stage == Stage::Compute) ||
                    (cmd.op == Op::Dispatch && shader(u.access) && u.stage != Stage::Compute) ||
                    (u.access == Access::StorageReadWrite && u.load != Load::Preserve) ||
                    (u.load == Load::Clear && !attachment(u.access)))
                    return fail(n.name, ": invalid access to ", r.name);
                if ((!u.write || u.load == Load::Preserve) && !u.value.number && !r.desc.initialized)
                    return fail(n.name, ": undefined contents of ", r.name);
                auto& mask = accesses[u.value.resource];
                if (mask && (u.write || (mask & writeMask)))
                    return fail(n.name, ": conflicting simultaneous uses of ", r.name);
                mask |= bit(u.access);
                const uint32_t base = scratch.valueOffsets[u.value.resource];
                if (base == Invalid) continue;
                if (u.write) scratch.values[base + u.value.number + 1].writer = i;
                if (!u.write || u.load == Load::Preserve)
                    appendLink(scratch.values[base + u.value.number].readers, scratch.readerLinks, i);
            }
            for (const auto& u : n.uses) accesses[u.value.resource] = 0;
            if (cmd.covering.resource != Invalid && !std::ranges::any_of(n.uses,[&](const Use& u){
                auto out = u.value; ++out.number;
                return u.write && u.access == Access::StorageWrite && out == cmd.covering;
            })) return fail(n.name, ": dispatch extent has no matching output");
            std::array<bool,128> occupied{};
            for (const auto& patch : n.patches) {
                const auto size = patch.binding == Binding::Address ? 8u : 4u;
                if (patch.offset % size || patch.offset > cmd.constantSize || size > cmd.constantSize-patch.offset)
                    return fail(n.name, ": invalid patch offset");
                for (uint32_t b=0;b<size;++b) if (std::exchange(occupied[patch.offset+b],true)) return fail(n.name, ": overlapping patches");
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
                if (!found) return fail(n.name, ": unbound constant patch");
            }
        }
        if (capture != Invalid && (present == Invalid ||
            nodes_[capture].uses.front().value != nodes_[present].uses.front().value))
            return fail(nodes_[capture].name, ": capture must read the presented color version");

        scratch.deps.assign(count, {});
        scratch.depLinks.clear();
        scratch.next.assign(count, {});
        scratch.nextLinks.clear();
        scratch.degree.assign(count, 0u);
        scratch.stack.clear();
        plan.live.assign(count, false);
        for (uint32_t i=0;i<count;++i) {
            const auto& n=nodes_[i];
            if (n.sideEffect || output(n.command.op)) scratch.stack.push_back(i);
            for (auto prev:n.after) appendLink(scratch.deps[i], scratch.depLinks, prev.index);
            for (auto& u:n.uses) if (u.value.number && (!u.write || u.load==Load::Preserve)) {
                const uint32_t base = scratch.valueOffsets[u.value.resource];
                auto p=scratch.values[base + u.value.number].writer;
                if (p!=Invalid) appendLink(scratch.deps[i], scratch.depLinks, p);
            }
        }
        while (!scratch.stack.empty()) {
            auto i=scratch.stack.back(); scratch.stack.pop_back();
            if (plan.live[i]) continue;
            plan.live[i]=true;
            for (uint32_t link = scratch.deps[i].head; link != Invalid; link = scratch.depLinks[link].next)
                scratch.stack.push_back(scratch.depLinks[link].value);
        }
        auto edge=[&](uint32_t from,uint32_t to,Version v,const char* why) {
            if (from==Invalid || to==Invalid || !plan.live[from] || !plan.live[to]) return;
            appendLink(scratch.next[from], scratch.nextLinks, to);
            ++scratch.degree[to];
            plan.edges.push_back({from,to,v,why});
        };
        for (uint32_t i=0;i<count;++i) if(plan.live[i]) {
            for (auto p:nodes_[i].after) edge(p.index,i,{},"order");
            if(i!=present) edge(i,present,{},"terminal");
        }
        auto& readers = scratch.readers;
        for (uint32_t r=0;r<resourceCount;++r) {
            const uint32_t base = scratch.valueOffsets[r];
            if (base == Invalid) continue;
            const uint32_t verCount = resources_[r].versions;
            uint32_t writer=Invalid;
            readers.clear();
            for(uint32_t j=0;j<verCount;++j) {
                const auto& value=scratch.values[base + j];
                Version v{generation_,r,j};
                if(value.writer!=Invalid && plan.live[value.writer]) {
                    edge(writer,value.writer,v,"WAW");
                    for(auto reader:readers) if(reader!=value.writer) edge(reader,value.writer,v,"WAR");
                    readers.clear(); writer=value.writer;
                }
                for (uint32_t link = value.readers.head; link != Invalid; link = scratch.readerLinks[link].next) {
                    const uint32_t reader = scratch.readerLinks[link].value;
                    if(plan.live[reader]) {
                        edge(writer,reader,v,"RAW"); readers.push_back(reader);
                    }
                }
            }
        }
        scratch.ready.clear();
        scratch.order.clear();
        auto& ready = scratch.ready;
        auto& order = scratch.order;
        auto enqueue=[&](uint32_t i){
            ready.emplace_back(graphics(nodes_[i].command.op),i);
            std::push_heap(ready.begin(), ready.end(), std::greater<>{});
        };
        for(uint32_t i=0;i<count;++i) if(plan.live[i] && !scratch.degree[i]) enqueue(i);
        while(!ready.empty()) {
            std::pop_heap(ready.begin(), ready.end(), std::greater<>{});
            auto i=ready.back().second; ready.pop_back(); order.push_back(i);
            for (uint32_t link = scratch.next[i].head; link != Invalid; link = scratch.nextLinks[link].next) {
                const uint32_t dst = scratch.nextLinks[link].value;
                if(!--scratch.degree[dst]) enqueue(dst);
            }
        }
        if(order.size()!=std::ranges::count(plan.live,true)) {
            std::ostringstream s; s<<"cycle";
            for(auto& e:plan.edges) if(scratch.degree[e.from] && scratch.degree[e.to]) {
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

        scratch.history.assign(resourceCount, {});
        auto& history = scratch.history;
        if (!initial.empty() && initial.size()!=resourceCount) return fail("invalid initial states");
        for (size_t r = 0; r < history.size(); ++r) {
            auto& h = history[r];
            const auto prior = initial.empty() ? State{} : initial[r];
            if (prior.accesses & writeMask)
                h.lastWrite = {prior.accesses & writeMask, prior.stages};
            if (prior.accesses & ~writeMask)
                h.readers = {prior.accesses & ~writeMask, prior.stages};
            h.visible = prior.visibleReads;
            h.layout = prior.layout;
            h.sampleInGeneral = prior.sampleInGeneral || prior.layout == Layout::General ||
                (plan.lifetimes[r].usages & storageMask);
        }
        auto combine=[](State& into,State s){into.accesses|=s.accesses; into.stages|=s.stages;};
        scratch.demands.clear();
        scratch.demandIndex.assign(resourceCount, Invalid);
        auto& demands = scratch.demands;
        auto& demandIndex = scratch.demandIndex;
        for(auto id:order) {
            const auto& node=nodes_[id];
            Attachment stepColor{}, stepDepth{};
            const bool stepRendering=graphics(node.command.op);
            demands.clear();
            demands.reserve(node.uses.size());
            for (const auto& u : node.uses) accesses[u.value.resource] |= bit(u.access);
            for(const auto& u:node.uses) {
                if (u.access == Access::External) continue;
                auto r=u.value.resource;
                if (demandIndex[r] == Invalid) {
                    demandIndex[r] = static_cast<uint32_t>(demands.size());
                    demands.emplace_back(r, Demand{});
                }
                auto& demand = demands[demandIndex[r]].second;
                bool sampled = (accesses[r] & bit(Access::Sample)) != 0;
                bool ro=sampled || history[r].layout==Layout::DepthReadOnly;
                auto layout=layoutFor(resources_[r].desc,u.access,history[r].sampleInGeneral,ro);
                if(demand.state.accesses && layout!=demand.state.layout) return fail(node.name, ": incompatible simultaneous layouts");
                demand.state.layout=layout; demand.state.accesses|=bit(u.access); demand.state.stages|=bit(u.stage);
                demand.write|=u.write; demand.local=attachment(u.access) && !sampled;
                if(attachment(u.access)) {
                    auto& att=u.access==Access::Color ? stepColor : stepDepth;
                    if(att.resource!=Invalid) return fail(node.name, ": multiple attachments of the same kind");
                    att={r,u.load,false,layout==Layout::DepthReadOnly};
                }
            }
            if(stepRendering && stepColor.resource==Invalid && stepDepth.resource==Invalid) return fail(node.name, ": missing attachments");
            if(stepColor.resource!=Invalid && stepDepth.resource!=Invalid) {
                auto& c=plan.lifetimes[stepColor.resource]; auto& d=plan.lifetimes[stepDepth.resource];
                if(c.width!=d.width || c.height!=d.height) return fail(node.name, ": incompatible attachment extents");
            }
            bool merge=stepRendering && !plan.steps.empty() && plan.steps.back().rendering;
            if(merge) {
                const auto curIdx = static_cast<uint32_t>(plan.steps.size() - 1);
                const auto& prev=plan.steps.back();
                merge=prev.color.resource==stepColor.resource && prev.depth.resource==stepDepth.resource &&
                    prev.depth.readOnly==stepDepth.readOnly &&
                    (stepColor.resource==Invalid || stepColor.load==Load::Preserve) &&
                    (stepDepth.resource==Invalid || stepDepth.load==Load::Preserve);
                for(auto& [r,d]:demands) {
                    const auto& h=history[r];
                    if(!d.local && h.step==curIdx &&
                       (d.write || h.layout!=d.state.layout || (h.lastWriteStep==curIdx && h.lastWrite.accesses &&
                       (readScopes(d.state) & ~h.visible)))) merge=false;
                }
            }
            if(!merge) {
                if (!scratch.recycledSteps.empty()) {
                    Step recycled = std::move(scratch.recycledSteps.back());
                    scratch.recycledSteps.pop_back();
                    recycled.barriers.clear();
                    recycled.passes.clear();
                    recycled.color = stepColor;
                    recycled.depth = stepDepth;
                    recycled.rendering = stepRendering;
                    plan.steps.push_back(std::move(recycled));
                } else {
                    Step fresh{};
                    fresh.color = stepColor;
                    fresh.depth = stepDepth;
                    fresh.rendering = stepRendering;
                    plan.steps.push_back(std::move(fresh));
                }
            }
            auto& current=plan.steps.back();
            const auto index=static_cast<uint32_t>(plan.steps.size()-1);
            for(auto& [r,d]:demands) {
                accesses[r] = 0;
                demandIndex[r] = Invalid;
                auto& h=history[r];
                bool local=merge && d.local && h.step==index;
                bool layoutChange=h.layout!=d.state.layout;
                // A transition ends the current run of compatible readers. A later
                // return to this layout must synchronize with the new transition.
                if(layoutChange || d.write) {
                    h.readBarrierStep=Invalid;
                    h.visible=0;
                }
                // A previous frame can transition an externally initialized
                // image without a graph writer. Chain new stages to those reads.
                bool needsVisibility=(h.lastWrite.accesses || h.visible) && (readScopes(d.state) & ~h.visible);
                if(h.readBarrierStep!=Invalid) {
                    // The plan is still mutable. Extend the first barrier in place,
                    // using stable indices even if either vector reallocates.
                    auto& dst=plan.steps[h.readBarrierStep].barriers[h.readBarrierIndex].after;
                    combine(dst,d.state);
                    h.visible |= readScopes(dst);
                } else if(!local && (layoutChange || needsVisibility || (d.write && (h.readers.accesses || h.lastWrite.accesses)))) {
                    State src=h.lastWrite;
                    if(layoutChange || d.write || !src.accesses) combine(src,h.readers);
                    src.layout=h.layout;
                    if(!d.write) {
                        h.readBarrierStep=index;
                        h.readBarrierIndex=static_cast<uint32_t>(current.barriers.size());
                        h.visible |= readScopes(d.state);
                    }
                    current.barriers.push_back({r,src,d.state});
                }
                if(d.write) {h.lastWrite=d.state; h.readers={}; h.lastWriteStep=index;}
                else combine(h.readers,d.state);
                h.layout=d.state.layout; h.step=index;
            }
            current.passes.push_back(id);
        }
        plan.finalStates.reserve(history.size());
        for (auto& h:history) {
            State state=h.lastWrite; combine(state,h.readers); state.layout=h.layout;
            state.visibleReads = h.visible;
            state.sampleInGeneral = h.sampleInGeneral;
            plan.finalStates.push_back(state);
        }
        scratch.needed.assign(resourceCount, 0u);
        auto& needed = scratch.needed;
        for(auto it=plan.steps.rbegin();it!=plan.steps.rend();++it) {
            for(auto* a:{&it->color,&it->depth}) if(a->resource!=Invalid) a->store=needed[a->resource] != 0;
            for(auto p=it->passes.rbegin();p!=it->passes.rend();++p) {
                for(auto& u:nodes_[*p].uses)
                    if(u.write && u.load!=Load::Preserve) needed[u.value.resource]=0;
                for(auto& u:nodes_[*p].uses)
                    if(!u.write || u.load==Load::Preserve) needed[u.value.resource]=1;
            }
        }
        return true;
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
