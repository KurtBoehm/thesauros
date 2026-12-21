// This file is part of https://github.com/KurtBoehm/thesauros.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#ifndef INCLUDE_THESAUROS_ATOMIC_SHARED_FUTEX_HPP
#define INCLUDE_THESAUROS_ATOMIC_SHARED_FUTEX_HPP

#include <stdexcept>

#include "thesauros/macropolis/platform.hpp"

#if THES_LINUX
#include <atomic>
#include <cerrno>
#include <concepts>
#include <limits>

#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif THES_APPLE
#include <atomic>
#include <bit>
#include <concepts>
#include <cstddef>
#include <type_traits>

#include <os/os_sync_wait_on_address.h>
#endif

namespace thes {
/** Any error connected to `SharedFutex` below. */
struct FutexError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

/**
 * A futex that allows synchronization across processes, in contrast to the corresponding C++20
 * functions `std::atomic::wait`, `notify_one`, and `notify_all` (and their `std::atomic_ref`
 * counterparts). In contrast to the atomic facilities in the standard library, there is no less
 * efficient fallback for unsupported types; each operating system only specializes this class for
 * types of an appropriate size while all other instantiations are incomplete.
 *
 * A complete `SharedFutex` implementation is constructed from a `T*` (very much in constrast to
 * `std::atomic_ref`). The shared interface is based on the futex-style portion of `std::atomic` and
 * its cousins:
 *
 * - `wait(T old)`: Waits until it has been notified (or spuriously awoken) and its value is not
 *   `old`. The value is accessed atomically and read once at the start, avoiding a futex call if
 *   the value is already different.
 * - `notify_one`, `notify_all`: Notifies the corresponding number of waiters.
 *
 * Failure is indicated via a `FutexError`.
 *
 * On Linux, the futex system calls only supports 32-bit values, whereas the futex functions on
 * macOS support both 32- and 64-bit values; the corresponding integer types are therefore
 * supported. A Windows function is not planned, as its futex-style operations (`WaitOnAddress` and
 * cousins) do not appear to support inter-process waiting/waking.
 */
template<typename T>
struct SharedFutex;

#if THES_LINUX
template<std::integral T>
requires(sizeof(T) == 4 && alignof(T) >= 4)
struct SharedFutex<T> {
  using Value = T;

  SharedFutex(T* uaddr) : uaddr_{uaddr} {}

  void wait(T old) {
    // Either use the value itself if it is atomic or wrap it in an `std::atomic_ref`.
    std::atomic_ref<T> atomic{*uaddr_};
    // Acquire ordering is used so that the futex syscall and later accesses are performed after the
    // check.
    while (atomic.load(std::memory_order_acquire) == old) {
      // The return value is `-1` upon an error, which is further specified via `errno`. A few cases
      // treated as errors are, in fact, perfectly okay and only lead to another try:
      // - `EAGAIN`: `*uaddr_` is already `old` at the start. This just means that we are done.
      // - `EINTR`: The syscall was interrupted by, well, an interrupt. Just try again.
      const long ret = syscall(SYS_futex, uaddr_, FUTEX_WAIT, old, nullptr);
      if (ret == -1) {
        switch (errno) {
          case EAGAIN: [[fallthrough]];
          case EINTR: break;
          default: throw FutexError{"FUTEX_WAIT failed."};
        }
      }
    }
  }

  /** The syscall allows the consumer to specify any number of waiters to notify. */
  void notify(int num) {
    if (syscall(SYS_futex, uaddr_, FUTEX_WAKE, num) == -1) {
      throw FutexError{"FUTEX_WAKE failed."};
    }
  }
  void notify_one() {
    notify(1);
  }
  void notify_all() {
    notify(std::numeric_limits<int>::max());
  }

private:
  T* uaddr_;
};

template<typename T>
SharedFutex(T*) -> SharedFutex<T>;
#elif THES_APPLE
template<std::integral T>
requires((sizeof(T) == 4 || sizeof(T) == 8) && alignof(T) >= sizeof(T))
struct SharedFutex<T> {
  using Value = T;
  using UnsignedValue = std::make_unsigned_t<T>;
  static constexpr std::size_t size = sizeof(Value);

  SharedFutex(T* addr) : addr_{addr} {}

  void wait(T old) {
    // Either use the value itself if it is atomic or wrap it in an `std::atomic_ref`.
    std::atomic_ref<T> atomic{*addr_};
    // Acquire ordering is used so that the futex syscall and later accesses are performed after the
    // check.
    while (atomic.load(std::memory_order_acquire) == old) {
      // Cast to the unsigned type of the same size, as `os_sync_wait_on_address` takes a `uint64_t`
      // as the value to compare against.
      const auto value = std::bit_cast<UnsignedValue>(old);
      // The return value is `-1` upon an error, which is further specified via `errno`. The
      // remaining cases are based on the snippet from
      // https://developer.apple.com/documentation/os/os_sync_wait_on_address.
      const long ret = os_sync_wait_on_address(addr_, value, size, OS_SYNC_WAIT_ON_ADDRESS_SHARED);
      if (ret == -1) {
        switch (errno) {
          case EINTR: [[fallthrough]];
          case EFAULT: break;
          default: throw FutexError{"os_sync_wait_on_address failed."};
        }
      }
    }
  }

  void notify_one() {
    if (os_sync_wake_by_address_any(addr_, size, OS_SYNC_WAKE_BY_ADDRESS_SHARED) != 0) {
      throw FutexError{"os_sync_wake_by_address_any failed."};
    }
  }
  void notify_all() {
    if (os_sync_wake_by_address_all(addr_, size, OS_SYNC_WAKE_BY_ADDRESS_SHARED) != 0) {
      throw FutexError{"os_sync_wake_by_address_all failed."};
    }
  }

private:
  T* addr_;
};

template<typename T>
SharedFutex(T*) -> SharedFutex<T>;
#endif
} // namespace thes

#endif // INCLUDE_THESAUROS_ATOMIC_SHARED_FUTEX_HPP
