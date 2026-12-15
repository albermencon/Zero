#include "../tests/support/RenderGraphWorkloads.h"
#include <cstdio>
#include <cstdlib>
#include <new>

namespace
{
    struct Allocations { size_t count = 0, bytes = 0; };
    thread_local Allocations* tracking = nullptr;
}

// Count requested bytes for ordinary C++ allocations on this thread. The graph
// uses standard containers with default alignment. No timing runs use this hook.
void* operator new(size_t size) {
    auto* p = std::malloc(size ? size : 1);
    if (!p) throw std::bad_alloc();
    if (tracking) {
        ++tracking->count;
        tracking->bytes += size;
    }
    return p;
}
void* operator new[](size_t size) { return ::operator new(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t) noexcept { std::free(p); }

namespace
{
    void measure(const char* name, auto make) {
        auto warm = make();
        if (!warm.compile()) std::abort();
        Allocations build, compile;
        tracking = &build;
        auto w = make();
        tracking = &compile;
        auto plan = w.compile();
        tracking = nullptr;
        if (!plan || !compile.count) std::abort();
        std::printf("%s,%zu,%zu,%zu,%zu\n", name, build.count, build.bytes, compile.count, compile.bytes);
    }
}

int main() {
    using namespace Zero::RG::Stress;
    std::puts("case,setup_allocations,setup_bytes,compile_allocations,compile_bytes");
    measure("fanout", [] { return fanOut(10000); });
    measure("chain", [] { return chain(10000); });
    measure("sparse32", [] { return sparse(32); });
    measure("dead", [] { return dead(10000); });
    measure("lookahead", [] { return lookahead(10000); });
    measure("composites", [] { return composites(1000); });
    measure("mixed", [] { return mixed(10000); });
    measure("random", [] { return randomDag(2048, 137); });
}
