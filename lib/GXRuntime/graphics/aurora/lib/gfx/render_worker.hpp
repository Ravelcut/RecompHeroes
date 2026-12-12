#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace aurora::gfx::render_worker {

enum class ItemType : uint8_t {
  BeginFrame,
  EncodePass,
  EndFrame,
  Sync,
  Shutdown,
};

using WorkCallback = std::function<void()>;

struct SyncState {
  std::mutex mutex;
  std::condition_variable cv;
  bool complete = false;
};

struct QueueItem {
  ItemType type = ItemType::Sync;
  uint64_t frameId = 0;
  uint32_t passIndex = 0;
  WorkCallback work;
  std::shared_ptr<SyncState> sync;
};

class BoundedQueue {
public:
  explicit BoundedQueue(size_t capacity);

  bool push(QueueItem item);
  std::optional<QueueItem> pop_for(std::chrono::milliseconds timeout, bool& closed);
  void close();
  void reset();
  [[nodiscard]] size_t size() const;

private:
  size_t m_capacity = 0;
  mutable std::mutex m_mutex;
  std::condition_variable m_notEmpty;
  std::condition_variable m_notFull;
  std::deque<QueueItem> m_items;
  bool m_closed = false;
};

class FrameSlotPool {
public:
  explicit FrameSlotPool(size_t slotCount);

  size_t acquire();
  std::optional<size_t> try_acquire();
  void release(size_t slot);
  void reset();
  [[nodiscard]] size_t free_count() const;
  // Waits until `count` slots are free, notify() is called or `timeout` passes.
  void wait_free(size_t count, std::chrono::nanoseconds timeout);
  // Wakes wait_free without releasing a slot (a staging buffer finished mapping).
  void notify();

private:
  mutable std::mutex m_mutex;
  std::condition_variable m_cv;
  std::vector<bool> m_freeSlots;
  bool m_kick = false;
};

void initialize();
void shutdown();

void enqueue_begin_frame(uint64_t frameId, WorkCallback work);
void enqueue_encode_pass(uint64_t frameId, uint32_t passIndex, WorkCallback work);
void enqueue_end_frame(uint64_t frameId, WorkCallback work);
void enqueue_work(WorkCallback work);
void synchronize();

bool is_worker_thread() noexcept;
bool is_idle() noexcept;

// Hilo de envío (SH_SUBMIT_THREAD): Submit + Present de cada present en otro hilo, mientras el worker
// codifica los passes del siguiente. Modo: 0 = todo en el worker (como antes), 1 = hilo de envío,
// 2 = uno u otro según la paridad del frameId (verificación).
int submit_thread_mode() noexcept;
// Si el present de este frameId va al hilo de envío (modo y frameId).
bool submit_async(uint64_t frameId) noexcept;
// Encola un trabajo de envío (orden FIFO). Con async = false espera a que se vacíe la cola y lo
// ejecuta aquí mismo, así que el orden de la cola de Dawn se mantiene en los dos modos.
void post_submit(uint64_t frameId, WorkCallback job, bool async);
// Espera a que el hilo de envío haya terminado todo lo encolado (Submit y Present anteriores).
void drain_submit();
// frameId del elemento que ejecuta el worker ahora (0 fuera de un frame).
extern uint64_t g_curFrameId;

} // namespace aurora::gfx::render_worker
