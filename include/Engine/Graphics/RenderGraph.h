#pragma once

#include <Engine/Graphics/RHITypes.h>
#include <array>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace Zero::RG
{
    constexpr uint32_t Invalid = UINT32_MAX;
    enum class Kind { Image, Buffer };
    enum class Format { Surface, Depth32, RGBA16F, RGBA8, R32F, R32UInt, R11G11B10F, R8UNorm, RG8UNorm };
    enum class Source { Transient, Swapchain, SceneDepth, External };
    enum class Access : uint8_t {
        Sample, StorageRead, StorageWrite, StorageReadWrite, Color, DepthRead,
        DepthWrite, Indirect, Vertex, Index, Uniform, TransferSrc, TransferDst,
        HostRead, Present, External
    };
    enum class Stage : uint8_t { Fixed, Vertex, Fragment, Compute, Task, Mesh };
    enum class Load { Preserve, Clear, Discard };
    enum class Op { DrawList, FullscreenTriangle, Dispatch, FillBuffer, Copy,
                    NativeUI, ImGui, Capture, Present, Export, LegacyPre, LegacyPost };
    enum class Binding { SampledIndex, StorageIndex, Address, Width, Height };

    struct Version {
        uint64_t generation = 0;
        uint32_t resource = Invalid, number = 0;
        bool operator==(const Version&) const = default;
    };
    struct Image : Version {};
    struct Buffer : Version {};
    struct Pass { uint64_t generation = 0; uint32_t index = Invalid; };
    struct Extent {
        // Zero width and height resolve to ceil(view / divisor).
        uint32_t width = 0, height = 0, divisor = 1;
        bool operator==(const Extent&) const = default;
    };
    struct Desc {
        Kind kind = Kind::Image;
        Source source = Source::Transient;
        Format format = Format::RGBA16F;
        Extent extent{};
        uint64_t bytes = 0;
        uint32_t handle = 0;
        bool initialized = false;
        bool operator==(const Desc&) const = default;
    };
    struct Use {
        Version value;
        Access access;
        Stage stage;
        bool write;
        Load load;
    };
    struct Patch { Version value; Binding binding; uint32_t offset; Stage stage; uint64_t addressOffset = 0; };
    struct Command {
        Op op = Op::DrawList;
        PipelineHandle pipeline{};
        RHI::RenderPass first = RHI::RenderPass::DepthPrepass, last = RHI::RenderPass::UI;
        std::array<uint32_t, 3> groups{1,1,1}, localSize{1,1,1};
        Image covering{};
        uint32_t constantSize = 0, fillValue = 0;
        std::array<uint8_t, 128> constants{};
    };
    struct Node {
        std::string name;
        Command command;
        bool sideEffect;
        std::vector<Use> uses;
        std::vector<Pass> after;
        std::vector<Patch> patches;
    };
    struct Resource { std::string name; Desc desc; uint32_t versions = 1; };
    struct Lifetime { uint32_t first = Invalid, last = 0, usages = 0, width = 0, height = 0; };
    enum class Layout { Undefined, Color, Depth, DepthReadOnly, Sampled, General, TransferSrc, TransferDst, Present };
    struct State {
        uint32_t accesses = 0, stages = 0;
        Layout layout = Layout::Undefined;
        // Descriptor layout is a property of the physical image, even across attachment use.
        bool sampleInGeneral = false;
        // Read scopes made visible since the last write, grouped by shader stage.
        uint64_t visibleReads = 0;
    };
    constexpr uint32_t bit(Access a) { return 1u << static_cast<unsigned>(a); }
    constexpr uint32_t bit(Stage s) { return 1u << static_cast<unsigned>(s); }
    struct Barrier { uint32_t resource; State before, after; };
    struct Attachment {
        uint32_t resource = Invalid;
        Load load = Load::Discard;
        bool store = false, readOnly = false;
    };
    struct Step {
        std::vector<Barrier> barriers;
        Attachment color, depth;
        std::vector<uint32_t> passes;
        bool rendering = false;
    };
    struct Edge { uint32_t from, to; Version value; const char* reason; };
    struct Plan {
        std::vector<Lifetime> lifetimes;
        std::vector<State> finalStates;
        std::vector<Step> steps;
        std::vector<Edge> edges;
        std::vector<bool> live;
        std::string error;
        explicit operator bool() const { return error.empty(); }
    };

    class ZERO_API Graph {
    public:
        Graph();
        Graph(const Graph&) = delete;
        Graph& operator=(const Graph&) = delete;
        Graph(Graph&&);
        Graph& operator=(Graph&&);
        void clear();
        Image image(std::string_view name, Desc desc);
        Buffer buffer(std::string_view name, Desc desc);
        Image importTexture(TextureHandle handle, Format format = Format::RGBA16F, Extent extent = {}, bool initialized = true);
        Buffer importBuffer(BufferHandle handle, uint64_t bytes = 0, bool initialized = true);
        Pass add(std::string_view name, Command command, bool sideEffect = false);
        template <typename T>
        static void setConstants(Command& cmd, const T& constants) noexcept {
            static_assert(std::is_trivially_copyable_v<T>);
            static_assert(sizeof(T) <= sizeof(Command::constants));
            cmd.constantSize = static_cast<uint32_t>(sizeof(T));
            std::memcpy(cmd.constants.data(), &constants, sizeof(T));
        }
        template <typename T>
        static Command makeDispatch(PipelineHandle pipeline, const T& constants,
                                    std::array<uint32_t, 3> localSize = {8, 8, 1}) noexcept {
            Command cmd{};
            cmd.op = Op::Dispatch;
            cmd.pipeline = pipeline;
            cmd.localSize = localSize;
            setConstants(cmd, constants);
            return cmd;
        }
        template <typename T>
        static Command makeFullscreen(PipelineHandle pipeline, const T& constants) noexcept {
            Command cmd{};
            cmd.op = Op::FullscreenTriangle;
            cmd.pipeline = pipeline;
            setConstants(cmd, constants);
            return cmd;
        }
        Pass passAt(uint32_t index) const { return {generation_, index}; }
        void after(Pass pass, Pass predecessor);
        void read(Pass pass, Image value, Access access, Stage stage = Stage::Fixed);
        void read(Pass pass, Buffer value, Access access, Stage stage = Stage::Fixed);
        Image write(Pass pass, Image old, Access access, Load load, Stage stage = Stage::Fixed);
        Buffer write(Pass pass, Buffer old, Access access, Load load, Stage stage = Stage::Fixed);
        void patch(Pass pass, Version value, Binding binding, uint32_t offset, Stage stage, uint64_t addressOffset = 0);
        void dispatchCovering(Pass pass, Image output, std::array<uint32_t,3> localSize);
        void exportImage(Image value);
        void exportBuffer(Buffer value);
        void present(Image color);
        Plan compile(uint32_t viewWidth, uint32_t viewHeight, std::span<const State> initial = {}) const;
        bool compileInto(uint32_t viewWidth, uint32_t viewHeight, std::span<const State> initial, Plan& out) const;
        std::string dump(const Plan&) const;
        std::span<const Node> activeNodes() const noexcept { return {nodes_.data(), activeNodeCount_}; }
        std::span<const Resource> activeResources() const noexcept { return {resources_.data(), activeResourceCount_}; }
        std::span<const Node> nodes() const noexcept { return activeNodes(); }
        std::span<const Resource> resources() const noexcept { return activeResources(); }
    private:
        struct ImportEntry { uint64_t key = 0, gen = 0; uint32_t resourceId = Invalid; };
        struct List { uint32_t head = Invalid, tail = Invalid; };
        struct Link { uint32_t value = Invalid, next = Invalid; };
        struct Value { uint32_t writer = Invalid; List readers{}; };
        struct History {
            State lastWrite{}, readers{};
            uint64_t visible = 0;
            Layout layout = Layout::Undefined;
            bool sampleInGeneral = false;
            uint32_t step = Invalid, lastWriteStep = Invalid;
            uint32_t readBarrierStep = Invalid, readBarrierIndex = Invalid;
        };
        struct Demand { State state{}; bool write = false, local = false; };
        struct CompileScratch {
            std::vector<uint32_t> valueOffsets;
            std::vector<Value> values;
            std::vector<Link> readerLinks;
            std::vector<uint32_t> accesses;
            std::vector<List> deps;
            std::vector<Link> depLinks;
            std::vector<List> next;
            std::vector<Link> nextLinks;
            std::vector<uint32_t> degree;
            std::vector<uint32_t> stack;
            std::vector<uint32_t> readers;
            std::vector<std::pair<bool, uint32_t>> ready;
            std::vector<uint32_t> order;
            std::vector<History> history;
            std::vector<std::pair<uint32_t, Demand>> demands;
            std::vector<uint32_t> demandIndex;
            std::vector<uint8_t> needed;
            std::vector<Step> recycledSteps;
        };
        void rehashImports();
        Version declare(std::string_view name, Desc desc);
        Version use(Pass, Version, Kind, Access, Stage, bool write, Load);
        bool check(Pass);
        uint64_t generation_;
        uint64_t importGen_ = 1;
        uint32_t activeResourceCount_ = 0;
        uint32_t activeNodeCount_ = 0;
        uint32_t importCount_ = 0;
        std::string error_;
        std::vector<Resource> resources_;
        std::vector<Node> nodes_;
        std::vector<ImportEntry> imports_;
        mutable CompileScratch scratch_;
    };
}
