#pragma once
// Host-only implementation of the RTOS primitives used by production network_stream.cpp.
#include <mutex>
#include <condition_variable>
#include <deque>
#include <vector>
#include <thread>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <cassert>
using TickType_t=unsigned;
constexpr int pdTRUE=1,pdPASS=1;
constexpr TickType_t portMAX_DELAY=~0U;
#define pdMS_TO_TICKS(ms) (ms)
constexpr int MALLOC_CAP_SPIRAM=1,MALLOC_CAP_8BIT=2;
inline std::atomic<int> allocations(0), queues(0);
// Fail one system allocation, including a queue or the receiver stack.
inline int fail_allocation = 0;
inline bool fail_now() { return fail_allocation > 0 && --fail_allocation == 0; }
inline void *heap_caps_malloc(size_t n,int) {
    if (fail_now()) return nullptr;
    void *block = std::malloc(n);
    if (block) ++allocations;
    return block;
}
inline void heap_caps_free(void *p){if(p){--allocations;std::free(p);}}
inline int64_t esp_timer_get_time(){return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
struct Queue {size_t capacity,item;std::mutex mutex;std::condition_variable cv;std::deque<std::vector<char>> entries;};
using QueueHandle_t=Queue*;
inline QueueHandle_t xQueueCreate(size_t n,size_t item){if(fail_now())return nullptr;++queues;auto q=new Queue;q->capacity=n;q->item=item;return q;}
inline int xQueueSend(QueueHandle_t q,const void *p,TickType_t timeout){
 std::unique_lock<std::mutex> l(q->mutex);
 auto available=[&]{return q->entries.size()<q->capacity;};
 if(timeout==portMAX_DELAY)q->cv.wait(l,available);
 else if(!q->cv.wait_for(l,std::chrono::milliseconds(timeout),available))return 0;
 q->entries.emplace_back(static_cast<const char*>(p),static_cast<const char*>(p)+q->item);
 q->cv.notify_all();return pdTRUE;
}
inline int xQueueReceive(QueueHandle_t q,void *p,TickType_t timeout){
 std::unique_lock<std::mutex> l(q->mutex);auto available=[&]{return !q->entries.empty();};
 if(timeout==portMAX_DELAY)q->cv.wait(l,available);
 else if(!q->cv.wait_for(l,std::chrono::milliseconds(timeout),available))return 0;
 memcpy(p,q->entries.front().data(),q->item);q->entries.pop_front();q->cv.notify_all();return pdTRUE;
}
inline void vQueueDelete(QueueHandle_t q){--queues;delete q;}
using SemaphoreHandle_t=QueueHandle_t;
inline SemaphoreHandle_t xSemaphoreCreateBinary(){return xQueueCreate(1,sizeof(int));}
inline void xSemaphoreGive(SemaphoreHandle_t q){int n=1;xQueueSend(q,&n,portMAX_DELAY);}
inline void xSemaphoreTake(SemaphoreHandle_t q,TickType_t t){int n;xQueueReceive(q,&n,t);}
inline void vSemaphoreDelete(SemaphoreHandle_t q){vQueueDelete(q);}
struct Task {std::thread thread;void *stack;};
using TaskHandle_t=Task*;
inline int xTaskCreatePinnedToCoreWithCaps(void (*fn)(void*),const char*,unsigned bytes,void *arg,unsigned,TaskHandle_t *task,int,int caps){
 auto stack=heap_caps_malloc(bytes,caps);
 if (!stack) return 0;
 *task=new Task{std::thread(fn,arg),stack};return pdPASS;
}
inline void vTaskSuspend(void*){}
inline void vTaskDeleteWithCaps(TaskHandle_t task){task->thread.join();heap_caps_free(task->stack);delete task;}
