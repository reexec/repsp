#ifndef REPSP_RUNTIME_STOP_RECOVERABLE_MUTEX_H
#define REPSP_RUNTIME_STOP_RECOVERABLE_MUTEX_H

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace repsp::runtime
{

// A mutex that a guest stop may leave locked. RaiseStop and guest faults unwind through SEH
// (Windows) or siglongjmp (Linux), which skip C++ destructors, so a std::unique_lock taken in
// HLE or GPU code on a guest thread is never released. The scheduler calls
// ReleaseStopRecoverableMutexesHeldByCurrentThread() right after a failed GuardedRun, which
// unlocks every such mutex the thread still holds, so the stop can be reported normally.
// Satisfies Lockable (lock, unlock, try_lock). Instances register themselves for their lifetime.
class StopRecoverableMutex
{
public:
    explicit StopRecoverableMutex(const char* name);
    ~StopRecoverableMutex();
    StopRecoverableMutex(const StopRecoverableMutex&) = delete;
    StopRecoverableMutex& operator=(const StopRecoverableMutex&) = delete;

    void lock();
    void unlock();
    bool try_lock();

    const char* name() const { return name_; }
    bool IsHeldByCurrentThread() const;

private:
    std::mutex mutex_;
    std::atomic<uint64_t> owner_host_tid_{0};
    const char* name_;
};

// Unlocks every registered StopRecoverableMutex held by the calling host thread and returns
// their names (empty when none).
std::vector<std::string> ReleaseStopRecoverableMutexesHeldByCurrentThread();

} // namespace repsp::runtime

#endif // REPSP_RUNTIME_STOP_RECOVERABLE_MUTEX_H
