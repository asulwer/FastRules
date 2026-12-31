#pragma once

// Internal: tells ThreadSanitizer that mutexes are destroyed.

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define FASTRULES_HAS_TSAN
#endif
#elif defined(__SANITIZE_THREAD__)
#define FASTRULES_HAS_TSAN
#endif

#ifdef FASTRULES_HAS_TSAN
#include <sanitizer/tsan_interface.h>
#endif

namespace fastrules::detail {

/// Call this in the destructor of an object that is often on the stack.
///
/// The destructors of the standard mutexes do nothing with libstdc++, so
/// ThreadSanitizer takes a later mutex at the same address for the same one. It then
/// combines the lock orders of both and reports deadlocks that cannot happen.
template<typename... Mutexes>
void forgetMutexes([[maybe_unused]] Mutexes&... mutexes) noexcept {
#ifdef FASTRULES_HAS_TSAN
    // No flags: with __tsan_mutex_not_static, it ignores mutexes that were not announced
    // with the same flag before, which those of the standard library are not.
    (__tsan_mutex_destroy(&mutexes, 0), ...);
#endif
}

} // namespace fastrules::detail
