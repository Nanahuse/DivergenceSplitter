#pragma once

#include <memory>

#include <Processing.NDI.Lib.h>
#include <Processing.NDI.DynamicLoad.h>

#include "divergencesplitter/capture/ndi.hpp"

namespace divergencesplitter::detail {

// Test seam for exercising the production SDK adapter against an instrumented
// function table and library lifetime without loading the NDI DLL. Setting
// fail_receiver_owner_allocation makes the receiver owner allocation throw
// std::bad_alloc after the SDK receiver has been created.
[[nodiscard]] std::shared_ptr<NdiApi> make_ndi_sdk_api_for_testing(
    const NDIlib_v5* functions,
    std::shared_ptr<void> library,
    bool fail_receiver_owner_allocation = false
);

}  // namespace divergencesplitter::detail
