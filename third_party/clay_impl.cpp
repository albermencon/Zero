#define CLAY_IMPLEMENTATION
#include "clay.h"

extern "C" bool Zero_ClayHasCapacityWarning(const Clay_Context* ctx)
{
    if (!ctx)
        return false;
    return ctx->booleanWarnings.maxElementsExceeded ||
           ctx->booleanWarnings.maxRenderCommandsExceeded ||
           ctx->booleanWarnings.maxTextMeasureCacheExceeded;
}
