#include "render_worker.hpp"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>

#include <tracy/Tracy.hpp>

namespace aurora::gfx::render_worker {
namespace {
#ifdef _WIN32
// SH_THREAD_PRIO (1 por defecto = por encima de lo normal, 0 = no, 2 = la mas alta): los hilos del juego y
// del render no ceden la CPU a otros programas (con escritorio remoto o compilando, el render se quedaba sin
// CPU, el juego esperaba 8-15 ms en sus vallas y bajaba de 60).
void boost_thread() {
  static const int prio = [] {
    const char* v = std::getenv("SH_THREAD_PRIO");
    const int m = v != nullptr ? std::atoi(v) : 1;
    return m <= 0 ? 0 : m >= 2 ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_ABOVE_NORMAL;
  }();
  if (prio != 0)
    SetThreadPriority(GetCurrentThread(), prio);
}
#endif
constexpr size_t QueueCapacity = 256;
constexpr auto IdlePumpInterval = std::chrono::milliseconds{1};

BoundedQueue g_queue{QueueCapacity};
std::thread g_thread;
std::atomic_bool g_running = false;
std::atomic_size_t g_pendingItems = 0;
std::thread::id g_workerThreadId;
std::atomic<unsigned long> g_workerOsTid{0};  // SH_PROF=...:worker (Windows)

void complete_sync(const std::shared_ptr<SyncState>& sync) {
  if (!sync) {
    return;
  }
  ZoneScoped;
  {
    std::lock_guard lock{sync->mutex};
    sync->complete = true;
  }
  sync->cv.notify_all();
}

// SH_WCYC=1 (medición): ciclos de CPU del worker por present, separados por paridad del frameId
// (pruebas A/B en el mismo proceso: un modo en los presents pares y otro en los impares), a wcyc.log.
const bool g_wcycOn = std::getenv("SH_WCYC") != nullptr;
uint64_t g_wcyc[2] = {}, g_wcnt[2] = {};
uint64_t g_encCyc = 0, g_encWallNs = 0;
uint64_t thread_cycles() {
#ifdef _WIN32
  ULONG64 c = 0;
  QueryThreadCycleTime(GetCurrentThread(), &c);
  return c;
#else
  timespec ts{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
#endif
}

// Hilo de envío (SH_SUBMIT_THREAD). Los trabajos se ejecutan en orden; drain_submit espera a que la
// cola quede vacía y sin trabajo en curso.
std::atomic<uint64_t> g_scyc[2] = {};  // SH_WCYC: ciclos del hilo de envío por paridad
struct SubmitJob {
  uint64_t frameId = 0;
  WorkCallback work;
};
std::thread g_submitThread;
std::mutex g_subMutex;
std::condition_variable g_subCv;      // hay trabajo o hay que parar
std::condition_variable g_subIdleCv;  // la cola se ha vaciado
std::deque<SubmitJob> g_subJobs;
bool g_subBusy = false;
bool g_subStop = false;
std::atomic_bool g_subRunning = false;
std::thread::id g_submitThreadId;

void submit_main() {
#ifdef _WIN32
  SetThreadDescription(GetCurrentThread(), L"render-submit");
  boost_thread();
#endif
  std::unique_lock lock{g_subMutex};
  while (true) {
    g_subCv.wait(lock, [] { return g_subStop || !g_subJobs.empty(); });
    if (g_subJobs.empty()) {
      break;  // g_subStop
    }
    SubmitJob job = std::move(g_subJobs.front());
    g_subJobs.pop_front();
    g_subBusy = true;
    lock.unlock();
    {
      ZoneScopedN("Submit job");
      const uint64_t c0 = g_wcycOn && job.frameId != 0 ? thread_cycles() : 0;
      job.work();
      if (c0 != 0) {
        g_scyc[job.frameId & 1u].fetch_add(thread_cycles() - c0, std::memory_order_relaxed);
      }
    }
    job.work = nullptr;
    lock.lock();
    g_subBusy = false;
    if (g_subJobs.empty()) {
      g_subIdleCv.notify_all();
    }
  }
  g_subBusy = false;
  g_subIdleCv.notify_all();
}

void start_submit_thread() {
  if (submit_thread_mode() == 0 || g_subRunning) {
    return;
  }
  {
    std::lock_guard lock{g_subMutex};
    g_subStop = false;
    g_subJobs.clear();
    g_subBusy = false;
  }
  g_submitThread = std::thread(submit_main);
  g_submitThreadId = g_submitThread.get_id();
  g_subRunning = true;
}

void stop_submit_thread() {
  if (!g_subRunning) {
    return;
  }
  drain_submit();
  {
    std::lock_guard lock{g_subMutex};
    g_subStop = true;
  }
  g_subCv.notify_all();
  if (g_submitThread.joinable()) {
    g_submitThread.join();
  }
  g_subRunning = false;
}

void worker_main() {
#ifdef _WIN32
  SetThreadDescription(GetCurrentThread(), L"render-worker");
  boost_thread();
  g_workerOsTid.store(GetCurrentThreadId(), std::memory_order_relaxed);
#endif
#ifdef TRACY_ENABLE
  tracy::SetThreadName("Aurora render worker");
#endif
  g_workerThreadId = std::this_thread::get_id();

  while (true) {
    bool closed = false;
    auto item = g_queue.pop_for(IdlePumpInterval, closed);
    if (!item) {
      if (closed) {
        break;
      }
      continue;
    }

    if (item->work) {
      ZoneScopedN("QueueItem work");
      g_curFrameId = item->frameId;
      const uint64_t c0 = g_wcycOn && item->frameId != 0 ? thread_cycles() : 0;
      const auto w0 = c0 != 0 ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
      item->work();
      if (c0 != 0) {
        const int par = static_cast<int>(item->frameId & 1u);
        const uint64_t dc = thread_cycles() - c0;
        g_wcyc[par] += dc;
        if (item->type == ItemType::EncodePass) {  // codificación: tiempo real frente a ciclos (esperas)
          g_encWallNs += static_cast<uint64_t>(
              std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - w0).count());
          g_encCyc += dc;
        }
        if (item->type == ItemType::EndFrame && ++g_wcnt[par] == 3000) {
          static FILE* f = std::fopen("wcyc.log", "a");
          if (f != nullptr) {
            const uint64_t s0 = g_scyc[0].exchange(0), s1 = g_scyc[1].exchange(0);
            const double np = static_cast<double>(g_wcnt[0] + g_wcnt[1]);
            std::fprintf(f,
                         "par %llu: %.1f kcyc/present | par %llu: %.1f kcyc/present | envio %.1f | %.1f | passes: "
                         "%.1f kcyc, %.1f us reales\n",
                         0ull, g_wcnt[0] ? g_wcyc[0] / 1000.0 / g_wcnt[0] : 0.0, 1ull,
                         g_wcnt[1] ? g_wcyc[1] / 1000.0 / g_wcnt[1] : 0.0,
                         g_wcnt[0] ? s0 / 1000.0 / g_wcnt[0] : 0.0, g_wcnt[1] ? s1 / 1000.0 / g_wcnt[1] : 0.0,
                         np > 0 ? g_encCyc / 1000.0 / np : 0.0, np > 0 ? g_encWallNs / 1000.0 / np : 0.0);
            g_encCyc = g_encWallNs = 0;
            std::fflush(f);
          }
          g_wcyc[0] = g_wcyc[1] = g_wcnt[0] = g_wcnt[1] = 0;
        }
      }
      g_curFrameId = 0;
    }
    complete_sync(item->sync);
    g_pendingItems.fetch_sub(1, std::memory_order_acq_rel);
    if (item->type == ItemType::Shutdown) {
      break;
    }
  }

  g_workerThreadId = {};
}

void enqueue(QueueItem item) {
  ZoneScoped;
  if (is_worker_thread()) {
    if (item.work) {
      item.work();
    }
    complete_sync(item.sync);
    return;
  }

  if (!g_running.load(std::memory_order_acquire)) {
    if (item.work) {
      item.work();
    }
    complete_sync(item.sync);
    return;
  }

  g_pendingItems.fetch_add(1, std::memory_order_acq_rel);
  if (!g_queue.push(std::move(item))) {
    g_pendingItems.fetch_sub(1, std::memory_order_acq_rel);
  }
}
} // namespace

BoundedQueue::BoundedQueue(size_t capacity) : m_capacity(capacity) {}

bool BoundedQueue::push(QueueItem item) {
  ZoneScoped;
  std::unique_lock lock{m_mutex};
  m_notFull.wait(lock, [&] { return m_closed || m_items.size() < m_capacity; });
  if (m_closed) {
    return false;
  }
  m_items.emplace_back(std::move(item));
  lock.unlock();
  m_notEmpty.notify_one();
  return true;
}

std::optional<QueueItem> BoundedQueue::pop_for(std::chrono::milliseconds timeout, bool& closed) {
  std::unique_lock lock{m_mutex};
  m_notEmpty.wait_for(lock, timeout, [&] { return m_closed || !m_items.empty(); });
  closed = m_closed && m_items.empty();
  if (m_items.empty()) {
    return std::nullopt;
  }
  auto item = std::move(m_items.front());
  m_items.pop_front();
  lock.unlock();
  m_notFull.notify_one();
  return item;
}

void BoundedQueue::close() {
  {
    std::lock_guard lock{m_mutex};
    m_closed = true;
  }
  m_notEmpty.notify_all();
  m_notFull.notify_all();
}

void BoundedQueue::reset() {
  {
    std::lock_guard lock{m_mutex};
    m_items.clear();
    m_closed = false;
  }
  m_notFull.notify_all();
}

size_t BoundedQueue::size() const {
  std::lock_guard lock{m_mutex};
  return m_items.size();
}

FrameSlotPool::FrameSlotPool(size_t slotCount) : m_freeSlots(slotCount, true) {}

size_t FrameSlotPool::acquire() {
  std::unique_lock lock{m_mutex};
  m_cv.wait(lock, [&] {
    for (const bool free : m_freeSlots) {
      if (free) {
        return true;
      }
    }
    return false;
  });
  for (size_t i = 0; i < m_freeSlots.size(); ++i) {
    if (m_freeSlots[i]) {
      m_freeSlots[i] = false;
      return i;
    }
  }
  return 0;
}

std::optional<size_t> FrameSlotPool::try_acquire() {
  std::lock_guard lock{m_mutex};
  for (size_t i = 0; i < m_freeSlots.size(); ++i) {
    if (m_freeSlots[i]) {
      m_freeSlots[i] = false;
      return i;
    }
  }
  return std::nullopt;
}

void FrameSlotPool::release(size_t slot) {
  {
    std::lock_guard lock{m_mutex};
    if (slot < m_freeSlots.size()) {
      m_freeSlots[slot] = true;
    }
  }
  m_cv.notify_all();
}

void FrameSlotPool::wait_free(size_t count, std::chrono::nanoseconds timeout) {
  std::unique_lock lock{m_mutex};
  m_cv.wait_for(lock, timeout,
                [&] { return m_kick || static_cast<size_t>(std::ranges::count(m_freeSlots, true)) >= count; });
  m_kick = false;
}

void FrameSlotPool::notify() {
  {
    std::lock_guard lock{m_mutex};
    m_kick = true;
  }
  m_cv.notify_all();
}

void FrameSlotPool::reset() {
  {
    std::lock_guard lock{m_mutex};
    std::fill(m_freeSlots.begin(), m_freeSlots.end(), true);
  }
  m_cv.notify_all();
}

size_t FrameSlotPool::free_count() const {
  std::lock_guard lock{m_mutex};
  return static_cast<size_t>(std::ranges::count(m_freeSlots, true));
}

void initialize() {
  if (g_running.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  g_queue.reset();
  g_pendingItems.store(0, std::memory_order_release);
  g_thread = std::thread(worker_main);
  start_submit_thread();
}

void shutdown() {
  if (!g_running.load(std::memory_order_acquire)) {
    return;
  }
  enqueue({
      .type = ItemType::Shutdown,
  });
  if (g_thread.joinable()) {
    g_thread.join();
  }
  stop_submit_thread();
  g_running.store(false, std::memory_order_release);
  g_queue.close();
  g_queue.reset();
  g_pendingItems.store(0, std::memory_order_release);
}

void enqueue_begin_frame(uint64_t frameId, WorkCallback work) {
  enqueue({
      .type = ItemType::BeginFrame,
      .frameId = frameId,
      .work = std::move(work),
  });
}

void enqueue_encode_pass(uint64_t frameId, uint32_t passIndex, WorkCallback work) {
  enqueue({
      .type = ItemType::EncodePass,
      .frameId = frameId,
      .passIndex = passIndex,
      .work = std::move(work),
  });
}

void enqueue_end_frame(uint64_t frameId, WorkCallback work) {
  enqueue({
      .type = ItemType::EndFrame,
      .frameId = frameId,
      .work = std::move(work),
  });
}

void enqueue_work(WorkCallback work) {
  enqueue({
      .type = ItemType::Sync,
      .work = std::move(work),
  });
}

void synchronize() {
  // El hilo de envío es parte del worker (release_surface tras un Present fallido): esperar al worker
  // desde ahí se bloquearía, porque el worker puede estar esperando a este hilo en drain_submit.
  if (is_worker_thread() || std::this_thread::get_id() == g_submitThreadId) {
    return;
  }

  ZoneScoped;
  auto sync = std::make_shared<SyncState>();
  enqueue({
      .type = ItemType::Sync,
      .sync = sync,
  });
  {
    std::unique_lock lock{sync->mutex};
    sync->cv.wait(lock, [&] { return sync->complete; });
  }
  drain_submit();  // y lo que el worker haya pasado al hilo de envío
}

int submit_thread_mode() noexcept {
  static const int mode = [] {
    const char* e = std::getenv("SH_SUBMIT_THREAD");
    return e != nullptr ? std::clamp(std::atoi(e), 0, 2) : 1;
  }();
  return mode;
}

bool submit_async(uint64_t frameId) noexcept {
  switch (submit_thread_mode()) {
  case 1:
    return g_subRunning;
  case 2:
    return g_subRunning && (frameId & 1u) != 0;
  default:
    return false;
  }
}

void post_submit(uint64_t frameId, WorkCallback job, bool async) {
  if (!async || !g_subRunning || std::this_thread::get_id() == g_submitThreadId) {
    drain_submit();
    job();
    return;
  }
  {
    std::lock_guard lock{g_subMutex};
    g_subJobs.push_back({frameId, std::move(job)});
  }
  g_subCv.notify_one();
}

void drain_submit() {
  if (!g_subRunning || std::this_thread::get_id() == g_submitThreadId) {
    return;
  }
  ZoneScopedN("Drain submit");
  std::unique_lock lock{g_subMutex};
  g_subIdleCv.wait(lock, [] { return g_subJobs.empty() && !g_subBusy; });
}

uint64_t g_curFrameId = 0;
bool is_worker_thread() noexcept { return g_workerThreadId == std::this_thread::get_id(); }


bool is_idle() noexcept { return g_pendingItems.load(std::memory_order_acquire) == 0; }

} // namespace aurora::gfx::render_worker

// Ciclos de CPU del hilo que llama (SH_WCYC; aurora_interp mide draw_again por paridad).
extern "C" unsigned long long aurora_thread_cycles() { return aurora::gfx::render_worker::thread_cycles(); }

// OS thread id of the render worker (Windows; 0 elsewhere): the sampling profiler (SH_PROF ...:worker).
extern "C" unsigned long aurora_render_worker_tid() {
  return aurora::gfx::render_worker::g_workerOsTid.load(std::memory_order_relaxed);
}
