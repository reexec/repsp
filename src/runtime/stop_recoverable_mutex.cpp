#include "repsp/runtime/stop_recoverable_mutex.h"

#include "repsp/platform/crash_handler.h"

#include <algorithm>

namespace repsp::runtime
{

namespace
{

struct Registry
{
    std::mutex mutex;
    std::vector<StopRecoverableMutex*> entries;
};

// Function-local so that mutexes defined at namespace scope in other translation units can
// register during static initialization.
Registry& GetRegistry()
{
    static Registry registry;
    return registry;
}

} // namespace

StopRecoverableMutex::StopRecoverableMutex(const char* name)
    : name_(name != nullptr ? name : "unnamed")
{
    auto& reg = GetRegistry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    reg.entries.push_back(this);
}

StopRecoverableMutex::~StopRecoverableMutex()
{
    auto& reg = GetRegistry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    reg.entries.erase(std::remove(reg.entries.begin(), reg.entries.end(), this), reg.entries.end());
}

void StopRecoverableMutex::lock()
{
    mutex_.lock();
    owner_host_tid_.store(platform::GetCurrentHostThreadId(), std::memory_order_release);
}

void StopRecoverableMutex::unlock()
{
    owner_host_tid_.store(0, std::memory_order_release);
    mutex_.unlock();
}

bool StopRecoverableMutex::try_lock()
{
    if (!mutex_.try_lock())
    {
        return false;
    }
    owner_host_tid_.store(platform::GetCurrentHostThreadId(), std::memory_order_release);
    return true;
}

bool StopRecoverableMutex::IsHeldByCurrentThread() const
{
    const uint64_t self = platform::GetCurrentHostThreadId();
    return self != 0 && owner_host_tid_.load(std::memory_order_acquire) == self;
}

std::vector<std::string> ReleaseStopRecoverableMutexesHeldByCurrentThread()
{
    std::vector<std::string> released;
    auto& reg = GetRegistry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    for (StopRecoverableMutex* m : reg.entries)
    {
        if (m->IsHeldByCurrentThread())
        {
            m->unlock();
            released.emplace_back(m->name());
        }
    }
    return released;
}

} // namespace repsp::runtime
