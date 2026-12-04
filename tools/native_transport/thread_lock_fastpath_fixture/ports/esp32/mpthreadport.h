/* Lock type excerpt from MicroPython v1.27.0, commit
 * 78ff170de9e32c79db6e64d3e33d2bd60002bdcd. */
typedef struct _mp_thread_mutex_t {
    SemaphoreHandle_t handle;
    StaticSemaphore_t buffer;
} mp_thread_mutex_t;

void mp_thread_init(void *stack, uint32_t stack_len);
void mp_thread_gc_others(void);
void mp_thread_deinit(void);
