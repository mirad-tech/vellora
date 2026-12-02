// Hands memory the allocator keeps after a large document is opened back to the
// operating system.
//
// Opening or re-planning a document allocates hundreds of megabytes of short-
// lived data: the Rust parse tree and its JSON, the parsed QJsonDocument and
// the copies made while the reading view is built. On glibc most of it is
// allocated on a QtConcurrent worker thread, so it lands in that thread's
// malloc arena, which glibc keeps mapped after it is freed: a 1.2 MB file left
// ~150 MB resident that nothing used. malloc_trim(0) walks every arena and
// returns their free pages. The Windows heap gets the equivalent nudge.
//
// It costs a few milliseconds, so it runs once after an open or plan rebuild
// has been applied, never per keystroke.
#pragma once

#include <QObject>
#include <QTimer>

#if defined(__GLIBC__)
#include <malloc.h>
#elif defined(_WIN32)
#include <malloc.h>
#include <qt_windows.h>
#endif

namespace heap_trim {

// Call once at startup, before threads exist. glibc raises its trim and mmap
// thresholds each time a large block is freed (up to 32 MB / 64 MB), after
// which freed memory at the top of a heap is kept and later large buffers are
// carved from the heaps instead of being unmapped on free. Fixing the trim
// threshold at its 128 KB default turns that off, so freed tops shrink and
// the big transient buffers of a load (document text, bridge JSON) go back to
// the system when freed. Large allocations then always use mmap; that costs a
// few page faults per buffer, which is noise next to parsing or layout.
inline void configure() {
#if defined(__GLIBC__)
  mallopt(M_TRIM_THRESHOLD, 128 * 1024);
#endif
}

inline void releaseFreedMemory() {
#if defined(__GLIBC__)
  malloc_trim(0);
#elif defined(_WIN32)
  _heapmin();
  HeapCompact(GetProcessHeap(), 0);
#endif
}

// After the current event has been handled: the caller's temporaries (the
// bridge payload, the finished QFutureWatcher and its stored result) are freed
// by then, so their pages can be returned as well.
inline void releaseSoon(QObject* context) {
  QTimer::singleShot(0, context, [] { releaseFreedMemory(); });
}

}  // namespace heap_trim
