/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan red/green test for the sheng init-wait glue under QcomIris#13 (the retried firmware init).
 *
 * QcomIris#13 lets the caller retry a refused or silent firmware init after a clean rollback, and makes the core's
 * system-error path signal the init waiter, so a watchdog during the init wait wakes it instead of letting it run to the
 * timeout. The sheng glue (package/VideoProbe.cpp) carries one latch for that signal, v.initSignalled, and waitInit used to
 * clear it AFTER the wait: a system error outside any init (a runtime watchdog, which now signals too) left the latch set, and
 * the recovery's next init returned "answered" while the firmware had said nothing.
 *
 * Built twice against the real core (IrisCore.c, IrisSystem.c, IrisHfi.c, IrisSession.c, IrisBuffers.c, iris_vpu_buffer.c):
 *   -DGLUE_CLEAR_BEFORE=0  the old glue: asserts the defect (init done while the firmware is silent)
 *   -DGLUE_CLEAR_BEFORE=1  the new glue: asserts the contract (init waits for the answer; a silent firmware times out)
 * Both must pass: the first shows the second is not vacuous. The VPU register wrapper and the firmware are models written here
 * (the core's qcom_iris_vpu_* calls are stubbed; no IrisVpu.c and no SMMU kit), as is the glue: one mutex held by the init
 * caller and by the two worker threads, which the wait drops while it sleeps (IOLockSleepDeadline). The irq thread
 * (qcom_iris_core_thread under the lock) and the deferred recovery (qcom_iris_core_recover under the lock, once due) run when
 * the model pumps them: only while the waiter sleeps or between the caller's steps. The clock is simulated. */
#include "QcomIrisCore.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GLUE_CLEAR_BEFORE
#define GLUE_CLEAR_BEFORE 1
#endif

static int g_checks = 0;
#define CHECK(cond)                                                               \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(cond)) {                                                                \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
      exit(1);                                                                    \
    }                                                                             \
  } while (0)

/* What a step must produce: `fixed` with the new glue, `stale` with the old one. */
#define OUTCOME(fixed, stale) (GLUE_CLEAR_BEFORE ? (fixed) : (stale))

/* ---- the clock and the glue's one mutex (v.lock) ---- */
static uint64_t now_ms;
static bool lock_held;
static void glue_lock(void) { CHECK(!lock_held); lock_held = true; }
static void glue_unlock(void) { CHECK(lock_held); lock_held = false; }

/* ---- queue memory: the table, then the command, message and debug queues (QcomIrisHfi.h's layout) ---- */
static _Alignas(4096) uint8_t g_queue_memory[QCOM_IRIS_QUEUE_BYTES];
static uint32_t g_sfr[QCOM_IRIS_SFR_SIZE / 4];
static volatile struct qcom_iris_queue_table *const g_table = (volatile struct qcom_iris_queue_table *)g_queue_memory;
static volatile uint8_t *queue_data(unsigned id) {
  return g_queue_memory + sizeof(struct qcom_iris_queue_table) + id * QCOM_IRIS_IFACEQ_QUEUE_SIZE;
}

static struct qcom_iris_core g_core;
static char last_log[128];

/* ---- the VPU wrapper's interrupt side and the deferred work, as a model ---- */
#define IRQ_RESPONSE 1u   /* the firmware wrote to the message queue */
#define IRQ_WATCHDOG 8u   /* the firmware's watchdog */
static uint32_t wrapper_status;   /* what the next interrupt clear returns */
static bool irq_pending, irq_line;
static unsigned boots, doorbells;
static uint64_t watchdog_at, recovery_at;   /* 0: none */
static void pump(void);

/* ---- the firmware ---- */
static struct {
  bool silent;          /* takes the init and never answers */
  bool refuse;          /* answers the init with an error */
  unsigned boot_failures, answer_ms;   /* answer_ms: how long after the init it answers */
  bool answer_due;
  uint64_t answer_at;
  unsigned inits_taken, inits_answered;
} fw;

/* The firmware's side of the queues: it takes the messages at the head of the command queue and puts its own at the tail of
 * the message queue; a message starts with its size in bytes and the indices count words. Neither queue wraps in this model. */
static void firmware_take_commands(void) {
  volatile struct qcom_iris_queue_header *h = &g_table->q_hdr[QcomIrisCmdQ];
  while (h->read_idx != h->write_idx) {
    const uint32_t at = h->read_idx * 4u;
    uint8_t message[QCOM_IRIS_IFACEQ_MAX_PKT_SIZE * 4];
    uint32_t size = 0;
    for (unsigned i = 0; i < 4; i++) size |= (uint32_t)queue_data(QcomIrisCmdQ)[at + i] << (8 * i);
    CHECK(size >= sizeof(struct qcom_iris_hfi_header) && !(size & 3) && size <= sizeof message &&
          at + size <= QCOM_IRIS_IFACEQ_QUEUE_SIZE);
    for (uint32_t i = 0; i < size; i++) message[i] = queue_data(QcomIrisCmdQ)[at + i];
    if (qcom_iris_hfi_valid(message, size)) {
      for (const struct qcom_iris_hfi_packet *p = qcom_iris_hfi_next(message, NULL); p; p = qcom_iris_hfi_next(message, p)) {
        if (p->type != HFI_CMD_INIT) continue;
        fw.inits_taken++;
        fw.answer_due = !fw.silent;
        fw.answer_at = now_ms + fw.answer_ms;
      }
    }
    h->read_idx = (at + size) / 4u;
  }
}

static void firmware_put(const uint8_t *message, uint32_t size) {
  volatile struct qcom_iris_queue_header *h = &g_table->q_hdr[QcomIrisMsgQ];
  const uint32_t at = h->write_idx * 4u;
  CHECK(size && !(size & 3) && at + size <= QCOM_IRIS_IFACEQ_QUEUE_SIZE);
  for (uint32_t i = 0; i < size; i++) queue_data(QcomIrisMsgQ)[at + i] = message[i];
  h->write_idx = (at + size) / 4u;
}

/* The answer to the init: the init's result, then the image version; then the message-queue interrupt. */
static void firmware_answer(void) {
  if (!fw.answer_due || now_ms < fw.answer_at) return;
  fw.answer_due = false;
  uint8_t message[QCOM_IRIS_IFACEQ_MAX_PKT_SIZE];
  struct qcom_iris_hfi_writer w;
  qcom_iris_hfi_begin(&w, message, sizeof message, 0, 0);
  qcom_iris_hfi_add(&w, HFI_CMD_INIT, fw.refuse ? 0 : HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE, HFI_PORT_NONE, 0, NULL, 0);
  CHECK(qcom_iris_hfi_size(&w) > 0);
  firmware_put(message, qcom_iris_hfi_size(&w));
  char version[128] = "video-firmware.glue";
  qcom_iris_hfi_begin(&w, message, sizeof message, 0, 0);
  qcom_iris_hfi_add(&w, HFI_PROP_IMAGE_VERSION, 0, HFI_PAYLOAD_STRING, HFI_PORT_NONE, 0, version, sizeof version);
  CHECK(qcom_iris_hfi_size(&w) > 0);
  firmware_put(message, qcom_iris_hfi_size(&w));
  fw.inits_answered++;
  wrapper_status |= IRQ_RESPONSE;
  irq_pending = true;
}

/* ---- the VPU register wrapper, as a model: no registers, only what the core asks of it ---- */
void qcom_iris_vpu_preset(const struct qcom_iris_vpu_io *io) { (void)io; }
int qcom_iris_vpu_boot(const struct qcom_iris_vpu_io *io, uint32_t queue_device_addr, uint32_t uc_region_size,
                       uint32_t sfr_device_addr, uint32_t *status) {
  (void)io; (void)queue_device_addr; (void)uc_region_size; (void)sfr_device_addr;
  boots++;
  *status = 0;
  if (fw.boot_failures) { fw.boot_failures--; return -2; }   /* the firmware never reports */
  return 0;
}
void qcom_iris_vpu_raise(const struct qcom_iris_vpu_io *io) {
  (void)io;
  doorbells++;
  firmware_take_commands();   /* the host rang the doorbell under the lock: the firmware takes the command queue now */
}
uint32_t qcom_iris_vpu_clear(const struct qcom_iris_vpu_io *io) {
  (void)io;
  const uint32_t status = wrapper_status;
  wrapper_status = 0;
  return status;
}
bool qcom_iris_vpu_watchdog(uint32_t status) { return (status & IRQ_WATCHDOG) != 0; }
enum qcom_iris_pc qcom_iris_vpu_pc_state(const struct qcom_iris_vpu_io *io) { (void)io; return QcomIrisPcBusy; }   /* never idle here */
bool qcom_iris_vpu_pc_wait(const struct qcom_iris_vpu_io *io) { (void)io; return false; }
void qcom_iris_vpu3_power_off_hardware(const struct qcom_iris_vpu_io *io, unsigned num_vpp_pipe) { (void)io; (void)num_vpp_pipe; }
void qcom_iris_vpu_power_off_controller(const struct qcom_iris_vpu_io *io) { (void)io; }

/* ---- the glue (package/VideoProbe.cpp): the init latch, its wait and its signal ---- */
static bool init_signalled;   /* v.initSignalled */
static bool glue_wait_init(void *context, unsigned ms) {
  (void)context;
  const uint64_t deadline = now_ms + ms;
  CHECK(lock_held && ms == QCOM_IRIS_RESPONSE_TIMEOUT_MS);   /* the caller holds v.lock; IOLockSleepDeadline drops it */
#if GLUE_CLEAR_BEFORE
  init_signalled = false;   /* a signal that came while nothing waited (a system error's) must not answer this wait */
#endif
  while (!init_signalled && now_ms < deadline) {
    glue_unlock();
    now_ms++;               /* asleep until the signal, the deadline, or (here) the next millisecond */
    pump();
    glue_lock();
  }
#if GLUE_CLEAR_BEFORE
  return init_signalled;
#else
  const bool signalled = init_signalled;
  init_signalled = false;
  return signalled;
#endif
}
static void glue_signal_init(void *context) { (void)context; init_signalled = true; }

/* ---- the platform ops ---- */
static int ok(void *context) { (void)context; return 0; }
static void noop(void *context) { (void)context; }
static int remote_state(void *context, bool resume) { (void)context; (void)resume; return 0; }
static void enable_irq(void *context) { (void)context; CHECK(!irq_line); irq_line = true; }
static void disable_irq(void *context) { (void)context; CHECK(irq_line); irq_line = false; }
static void schedule_recovery(void *context, unsigned ms) { (void)context; recovery_at = now_ms + ms; }
static void schedule_suspend(void *context, unsigned ms) {
  (void)context; (void)ms;
  fputs("FAIL: schedule_suspend called (no runtime PM in this test)\n", stderr);
  exit(1);
}
static uint64_t now(void *context) { (void)context; return now_ms; }
static void log_text(void *context, const char *text) { (void)context; snprintf(last_log, sizeof last_log, "%s", text); }
static const struct qcom_iris_core_ops g_ops = {
  .power_on_controller = ok, .power_on_hardware = ok, .set_hwmode = ok, .power_off_hardware = noop, .power_off_controller = noop,
  .load_firmware = ok, .unload_firmware = noop, .set_remote_state = remote_state, .enable_irq = enable_irq, .disable_irq = disable_irq,
  .wait_init = glue_wait_init, .signal_init = glue_signal_init, .schedule_recovery = schedule_recovery, .schedule_suspend = schedule_suspend,
  .now_ms = now, .log = log_text,
};

/* ---- the two worker threads, run by the model ---- */
/* irqThread: the core's interrupt thread under the lock; the line stays off after a watchdog */
static void irq_thread(void) {
  if (!irq_pending) return;
  irq_pending = false;
  glue_lock();
  if (qcom_iris_core_thread(&g_core)) irq_line = true;
  glue_unlock();
}
/* workThread: the system error handler once due: qcom_iris_core_recover under the lock */
static void work_thread(void) {
  if (!recovery_at || now_ms < recovery_at) return;
  recovery_at = 0;
  glue_lock();
  qcom_iris_core_recover(&g_core);
  glue_unlock();
}
/* a millisecond of the threads' time: a watchdog due, the firmware's answer, the irq thread, the deferred work */
static void pump(void) {
  if (watchdog_at && now_ms >= watchdog_at) { watchdog_at = 0; wrapper_status = IRQ_WATCHDOG; irq_pending = true; irq_line = false; }
  firmware_answer();
  irq_thread();
  work_thread();
}
/* a runtime watchdog: the primary handler leaves the line off and the thread runs */
static void watchdog_now(void) {
  wrapper_status = IRQ_WATCHDOG;
  irq_pending = true;
  irq_line = false;
  irq_thread();
}
/* the caller: the init under the lock, as every sheng caller of the core holds it */
static int init_under_lock(void) {
  glue_lock();
  const int r = qcom_iris_core_init(&g_core);
  glue_unlock();
  return r;
}

int main(void) {
  static const struct qcom_iris_vpu_io io = {NULL, NULL, NULL, NULL};   /* the stubs touch no register */
  const struct qcom_iris_queues queues = {g_queue_memory, 0x26000000};
  qcom_iris_core_setup(&g_core, &g_ops, &io, &queues, g_sfr, 0x26400000, 4);
  fw.answer_ms = 5;
  unsigned defects = 0;

  /* 1. boot: the init waits for the firmware's answer */
  int r = init_under_lock();
  CHECK(r == 0 && g_core.state == QcomIrisCoreInit && g_core.powered);
  CHECK(fw.inits_taken == 1 && fw.inits_answered == 1 && now_ms == 5 && boots == 1 && doorbells == 3);
  CHECK(!strncmp(g_core.version, "video-firmware.glue", 19));

  /* 2. a runtime watchdog with no init in flight: #13's system error signals the latch; recovery is scheduled */
  watchdog_now();
  CHECK(g_core.state == QcomIrisCoreError && g_core.last_error == HFI_SYS_ERROR_WD_TIMEOUT);
  CHECK(init_signalled && recovery_at == now_ms + 10 && g_core.recoveries == 0);

  /* 3. the recovery inits again; the firmware answers 5 ms after the INIT. Old glue: the stale latch answers at once. */
  now_ms += 10;
  work_thread();
  CHECK(g_core.recoveries == 1 && fw.inits_taken == 2 && g_core.state == QcomIrisCoreInit && g_core.powered);
  CHECK(fw.inits_answered == OUTCOME(2, 1) && now_ms == OUTCOME(20, 15));
  if (!GLUE_CLEAR_BEFORE) defects++;
  now_ms = 20;
  pump();   /* the firmware's answer arrives */
  CHECK(fw.inits_answered == 2);

  /* 4. the firmware hangs: after the next runtime watchdog, the recovery's init must not report it up */
  fw.silent = true;
  watchdog_now();
  CHECK(g_core.state == QcomIrisCoreError && recovery_at == now_ms + 10);
  now_ms += 10;
  work_thread();
  CHECK(g_core.recoveries == 2 && fw.inits_taken == 3 && fw.inits_answered == 2);
  CHECK(g_core.state == OUTCOME(QcomIrisCoreDeinit, QcomIrisCoreInit) && g_core.powered == OUTCOME(false, true));
  CHECK(now_ms == OUTCOME(1030, 30) && !strcmp(last_log, OUTCOME("iris: no answer to the system init", "iris: system error")));
  if (!GLUE_CLEAR_BEFORE) defects++;

  /* 5. the caller's retry with the firmware still silent: the new glue waits afresh and times out again */
  r = init_under_lock();
  CHECK(r == OUTCOME(-ETIMEDOUT, 0) && fw.inits_taken == OUTCOME(4, 3));
  CHECK(g_core.state == OUTCOME(QcomIrisCoreDeinit, QcomIrisCoreInit) && g_core.powered == OUTCOME(false, true));

  /* 6. the firmware answers again: the next init is a real one */
  fw.silent = false;
  r = init_under_lock();
  CHECK(r == 0 && g_core.state == QcomIrisCoreInit && g_core.powered);
  CHECK(fw.inits_taken == OUTCOME(5, 3) && fw.inits_answered == OUTCOME(3, 2) && boots == OUTCOME(5, 3));

  /* 7. a refused init rolls back (either glue), and the retry succeeds */
  glue_lock(); qcom_iris_core_deinit(&g_core); glue_unlock();
  CHECK(g_core.state == QcomIrisCoreDeinit && !g_core.powered);
  fw.refuse = true;
  r = init_under_lock();
  CHECK(r == -EIO && g_core.state == QcomIrisCoreDeinit && !g_core.powered && !recovery_at);
  CHECK(fw.inits_taken == OUTCOME(6, 4) && fw.inits_answered == OUTCOME(4, 3));
  fw.refuse = false;
  r = init_under_lock();
  CHECK(r == 0 && g_core.state == QcomIrisCoreInit && g_core.powered && fw.inits_answered == OUTCOME(5, 4));

  /* 8. a watchdog during the init wait: #13's signal wakes the waiter long before the timeout; recovery owns the cleanup */
  glue_lock(); qcom_iris_core_deinit(&g_core); glue_unlock();
  fw.silent = true;
  watchdog_at = now_ms + 20;
  const unsigned recoveries = g_core.recoveries, taken = fw.inits_taken;
  const uint64_t t0 = now_ms;
  r = init_under_lock();
  CHECK(r == -EIO && g_core.state == QcomIrisCoreError && g_core.powered && now_ms == t0 + 20);
  CHECK(g_core.recoveries == recoveries && recovery_at == t0 + 30 && fw.inits_taken == taken + 1);
  now_ms = t0 + 30;
  work_thread();
  CHECK(g_core.recoveries == recoveries + 1 && !recovery_at && fw.inits_taken == taken + 2);
  CHECK(g_core.state == QcomIrisCoreDeinit && !g_core.powered && now_ms == t0 + 1030);

  /* 9. a firmware that does not boot: rolled back, powered off, and the retry brings it up */
  fw.silent = false;
  fw.boot_failures = 1;
  r = init_under_lock();
  CHECK(r == -ETIMEDOUT && g_core.state == QcomIrisCoreDeinit && !g_core.powered && fw.inits_taken == taken + 2);
  r = init_under_lock();
  CHECK(r == 0 && g_core.state == QcomIrisCoreInit && g_core.powered && fw.inits_taken == taken + 3);

  glue_lock(); qcom_iris_core_deinit(&g_core); glue_unlock();
  CHECK(g_core.state == QcomIrisCoreDeinit && !g_core.powered && !lock_held && !irq_pending && !watchdog_at && !recovery_at);
  CHECK(defects == OUTCOME(0, 2));
  printf("init glue (%s): %d checks ok, defect reproduced %u times\n",
         GLUE_CLEAR_BEFORE ? "latch cleared before the wait" : "latch cleared after the wait", g_checks, defects);
  return 0;
}
