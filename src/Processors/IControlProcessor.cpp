#include "Processors/IControlProcessor.h"

#include "Processors/MainStorageProcessor.h"

namespace sim36::processors {

void IControlProcessor::powerOnReset(const std::function<void()>& clearScheduledEvents)
{
    mainStorage().reset();
    clearScheduledEvents();
    bringUpControlProcessor();
    iplMainProcessor();
}

}  // namespace sim36::processors
