#pragma once
#include "Commands.h"
#include <functional>

namespace manduo {

// Pure, deterministic command application. Same snapshot + same commands => same result.
struct ApplyOutcome {
    bool ok{false};
    Sequence sequence;
    std::vector<AppliedChange> changes;
    std::vector<Id> newClipIds;
    OperationError error{};
};

ApplyOutcome applyCommand(Sequence sequence, const Command& command, int index);
using StepObserver=std::function<void(const Command&,const Sequence&,const Sequence&)>;
using SoundProbe=std::function<bool(const Id&)>;
ApplyOutcome applyBatch(Sequence sequence, const std::vector<Command>& operations,const StepObserver& observe={},
                        const SoundProbe& hasSound={});

}  // namespace manduo
