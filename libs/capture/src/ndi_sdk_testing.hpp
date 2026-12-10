#pragma once

#include <memory>

#include <Processing.NDI.Lib.h>
#include <Processing.NDI.DynamicLoad.h>

#include "divergencesplitter/capture/ndi.hpp"

namespace divergencesplitter::detail {

// Test seam for exercising the production SDK adapter against an instrumented
// function table and library lifetime without loading the NDI DLL.
[[nodiscard]] std::shared_ptr<NdiApi> make_ndi_sdk_api_for_testing(
    const NDIlib_v5* functions,
    std::shared_ptr<void> library
);

}  // namespace divergencesplitter::detail
