#!/usr/bin/env python3
"""Compile actual capture state/completion bodies with USB/SSM/image stubs.

No USB I/O or biometric data. This tests transitions, not full driver integration,
image quality, matching accuracy, or physical detection of finger removal.
"""
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'work/libfprint/libfprint/drivers/elan.c').read_text()


def function(name):
    start = source.index('static void\n' + name + ' (')
    return source[start:source.index('\n}\n', start) + 3]


start = source.index('enum capture_states {')
states = source[start:source.index('\n};', start) + 3]
preamble = r'''
#include <assert.h>
#include <stdio.h>
#include <gio/gio.h>
#define ELAN_MAX_FRAMES 30
#define ELAN_MIN_FRAMES 7
#define ELAN_FINGER_TIMEOUT 200
#define ELAN_CMD_TIMEOUT 10000
#define ELAN_0C58 8
#define FP_DEVICE_ERROR_GENERAL 1
#define FP_DEVICE_ERROR_PROTO 2
#define FP_DEVICE_RETRY_TOO_SHORT 3
#define G_USB_DEVICE_ERROR (g_quark_from_static_string("stub-usb"))
#define G_USB_DEVICE_ERROR_TIMED_OUT 1
#define FP_DEVICE(x) (x)
#define FPI_DEVICE_ELAN(x) (x)
#define FP_IMAGE_DEVICE(x) (x)
#define fp_dbg(...) ((void)0)
#define fp_info(...) ((void)0)
#define fp_warn(...) ((void)0)
static gint64 test_now = G_USEC_PER_SEC;
#define g_get_monotonic_time() test_now

typedef struct {
    int num_frames, cmd_timeout, dev_type, fw_ver, pid;
    unsigned int prescan_af_retries;
    gint64 post_af_deadline;
    unsigned char *last_read;
} FpiDeviceElan;
typedef FpiDeviceElan FpDevice;
typedef FpiDeviceElan FpImageDevice;
static inline FpDevice *fpi_device_get_usb_device(FpDevice *d) { return d; }
static inline int g_usb_device_get_pid(FpDevice *d) { return d->pid; }
typedef struct { int state, jumped, failed, completed, command, timeout; } FpiSsm;
struct elan_cmd { int id; };
static const struct elan_cmd led_on_cmd = {1}, pre_scan_cmd = {2}, get_image_cmd = {3};
static int saves, save_error, finger_offs, images, retries, stopped, session_errors, last_error;
static GQuark last_error_domain;
static int fpi_ssm_get_cur_state(FpiSsm *s) { return s->state; }
static void fpi_ssm_mark_failed(FpiSsm *s, GError *e) { s->failed = e->code; g_error_free(e); }
static void fpi_ssm_mark_completed(FpiSsm *s) { s->completed++; }
static GError *fpi_device_error_new(int e) { return g_error_new_literal(g_quark_from_static_string("stub-fp"), e, "test"); }
static inline GError *fpi_device_error_new_msg(int e, const char *m) { return g_error_new_literal(g_quark_from_static_string("stub-fp"), e, m); }
static int fpi_device_emulation_mode_enabled(FpDevice *d) { (void)d; return 0; }
static void fpi_ssm_jump_to_state(FpiSsm *s, int state) { s->jumped = state; }
static void fpi_ssm_jump_to_state_delayed(FpiSsm *s, int state, int delay) {
    (void)delay; s->jumped = state;
}
static void fpi_image_device_report_finger_status(FpImageDevice *d, int present) {
    (void)d; if (!present) finger_offs++;
}
static void elan_run_cmd(FpiSsm *s, FpDevice *d, const struct elan_cmd *c, int timeout) {
    s->command = c->id; s->timeout = timeout == -1 ? d->cmd_timeout : timeout;
}
static int elan_save_img_frame(FpiDeviceElan *d) {
    saves++;
    if (save_error) return -1;
    d->num_frames++;
    return 0;
}
static void elan_submit_image(FpImageDevice *d) { assert(d->num_frames >= ELAN_MIN_FRAMES); images++; }
static void fpi_image_device_retry_scan(FpImageDevice *d, int e) {
    (void)d; assert(e == FP_DEVICE_RETRY_TOO_SHORT); retries++;
}
static void fpi_image_device_session_error(FpImageDevice *d, GError *e) {
    (void)d; session_errors++; last_error=e->code; last_error_domain=e->domain; g_error_free(e);
}
static void elan_stop_capture(FpiDeviceElan *d) { (void)d; stopped++; }
'''
checks = r'''
static FpiSsm run(FpiDeviceElan *d, int state) {
    FpiSsm s = {.state=state, .jumped=-1}; capture_run_state(&s, d); return s;
}
static void timed_out(FpiDeviceElan *d) {
    FpiSsm s = {.state=CAPTURE_WAIT_FINGER};
    capture_complete(&s, d, g_error_new_literal(G_USB_DEVICE_ERROR, G_USB_DEVICE_ERROR_TIMED_OUT, "timeout"));
}
int main(void) {
    FpiDeviceElan d = {.cmd_timeout=ELAN_CMD_TIMEOUT};
    for (int i=0; i<300; i++) {
        FpiSsm s=run(&d,CAPTURE_CHECK_ENOUGH_FRAMES);
        assert(s.jumped==CAPTURE_WAIT_FINGER && !s.failed && !s.completed);
        assert(d.num_frames==(i<30 ? i+1 : 30));
    }
    assert(saves==30 && !images && !finger_offs);

    /* Exact observed sequence: 27 initial af replies, then 20 images, then af. */
    unsigned char status=0xaf;
    d=(FpiDeviceElan){.pid=0x0c4d,.fw_ver=0x0187,.last_read=&status,.cmd_timeout=ELAN_CMD_TIMEOUT};
    for (int i=0;i<27;i++) {
        FpiSsm s=run(&d,CAPTURE_READ_DATA); test_now+=25000;
        assert(s.jumped==CAPTURE_WAIT_FINGER && !s.failed && !s.completed && !s.command);
    }
    status=0x55;
    for (int i=0;i<20;i++) {
        FpiSsm s=run(&d,CAPTURE_READ_DATA); assert(s.command==get_image_cmd.id && !s.failed);
        run(&d,CAPTURE_CHECK_ENOUGH_FRAMES); test_now+=38000;
    }
    assert(d.num_frames==20 && !d.prescan_af_retries);
    status=0xaf;
    FpiSsm s=run(&d,CAPTURE_READ_DATA);
    gint64 deadline=d.post_af_deadline;
    assert(deadline==test_now+3*G_USEC_PER_SEC && !s.completed && !s.failed);
    assert(s.jumped==CAPTURE_WAIT_FINGER && !images && !finger_offs);
    /* Resumed 55 replies must be drained, not appended to the frozen press. */
    int frozen_saves=saves;
    for (int i=0;i<5;i++) {
        test_now+=100000; status=0x55;
        s=run(&d,CAPTURE_READ_DATA); assert(s.command==get_image_cmd.id && s.timeout<=3000);
        run(&d,CAPTURE_CHECK_ENOUGH_FRAMES);
        status=0xaf; run(&d,CAPTURE_READ_DATA);
        assert(d.post_af_deadline==deadline && d.num_frames==20 && saves==frozen_saves);
    }
    timed_out(&d);
    assert(images==1 && stopped==1 && !session_errors && !finger_offs);
    puts("PASS: observed af->20 frames->af sequence; resumed images drained; only normal lift timeout submits");

    /* Too few frozen frames request a clean retry on real lift timeout. */
    d.num_frames=3; d.post_af_deadline=test_now+3*G_USEC_PER_SEC;
    timed_out(&d); assert(retries==1 && images==1 && !session_errors);
    /* Whole ambiguous interval stays bounded, including af/55 alternation. */
    test_now=d.post_af_deadline;
    s=run(&d,CAPTURE_WAIT_FINGER); assert(s.failed==FP_DEVICE_ERROR_PROTO && !s.command);
    timed_out(&d); assert(session_errors==1 && last_error==FP_DEVICE_ERROR_PROTO && images==1);
    /* Cancellation at the deadline is not changed into a timeout or success. */
    s=(FpiSsm){.state=CAPTURE_WAIT_FINGER};
    capture_complete(&s,&d,g_error_new_literal(G_IO_ERROR,G_IO_ERROR_CANCELLED,"cancel"));
    assert(session_errors==2 && last_error_domain==G_IO_ERROR && last_error==G_IO_ERROR_CANCELLED && images==1);
    /* Clip USB waits to remaining ambiguity time; deadline persists across 55. */
    d.post_af_deadline=test_now+50000; d.cmd_timeout=200;
    s=run(&d,CAPTURE_WAIT_FINGER); assert(s.timeout==50);
    status=0x55; s=run(&d,CAPTURE_READ_DATA); assert(s.timeout==50);
    assert(d.post_af_deadline==test_now+50000);
    puts("PASS: too-short retry, ambiguity deadline, clipped timeout and cancellation paths");

    d.post_af_deadline=0; d.num_frames=0; status=0xaf; d.prescan_af_retries=0;
    for (int i=0;i<100;i++) { s=run(&d,CAPTURE_READ_DATA); assert(!s.failed && s.jumped==CAPTURE_WAIT_FINGER); }
    s=run(&d,CAPTURE_READ_DATA); assert(s.failed==FP_DEVICE_ERROR_PROTO);
    status=0x55; run(&d,CAPTURE_READ_DATA); assert(!d.prescan_af_retries);
    status=0xff; s=run(&d,CAPTURE_READ_DATA); assert(s.failed==FP_DEVICE_ERROR_PROTO);
    status=0xaf; d.pid=0x0c4f; d.num_frames=20;
    s=run(&d,CAPTURE_READ_DATA); assert(s.failed==FP_DEVICE_ERROR_PROTO && !d.post_af_deadline);
    d.pid=0x0c4d; d.fw_ver=0x2410;
    s=run(&d,CAPTURE_READ_DATA); assert(s.failed==FP_DEVICE_ERROR_PROTO && !d.post_af_deadline);
    d.dev_type=ELAN_0C58;
    s=run(&d,CAPTURE_READ_DATA); assert(!s.failed && s.jumped==CAPTURE_WAIT_FINGER && !d.post_af_deadline);
    d.num_frames=0; save_error=1;
    s=run(&d,CAPTURE_CHECK_ENOUGH_FRAMES); assert(s.failed==FP_DEVICE_ERROR_GENERAL);
    puts("PASS: initial-af bound, unknown-status errors, unaffected hardware, frame cap and invalid frames");
}
'''
flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', '--libs', 'gio-2.0'], text=True))
with tempfile.TemporaryDirectory(prefix='elan-state-test-') as tmp:
    cfile, binary = Path(tmp) / 'test.c', Path(tmp) / 'test'
    def check(code):
        cfile.write_text(code)
        subprocess.run(['cc', '-std=gnu99', '-Wall', '-Wextra', '-Werror', str(cfile), '-o', str(binary), *flags], check=True)
        subprocess.run([str(binary)], check=True)
    check(preamble + states + '\n' + function('capture_run_state') + function('capture_complete') + checks)

    start = source.index('  self->calib_atts_left = ELAN_CALIBRATION_ATTEMPTS')
    budget = source[start:source.index('\n\n  FpiSsm *ssm', start)]
    check(r'''
#include <assert.h>
#include <stdio.h>
#define FP_DEVICE(x) (x)
#define ELAN_0C58 8
#define ELAN_CALIBRATION_ATTEMPTS(t) ((t)==ELAN_0C58 ? 30 : 10)
typedef struct { int dev_type, fw_ver, pid, calib_atts_left; } Device;
static Device *fpi_device_get_usb_device(Device *d) { return d; }
static int g_usb_device_get_pid(Device *d) { return d->pid; }
static void configure(Device *self) {
''' + budget + r'''
}
int main(void) {
    Device d={.pid=0x0c4d,.fw_ver=0x0187};
    configure(&d); assert(d.calib_atts_left==100);
    d.fw_ver=0x2410; configure(&d); assert(d.calib_atts_left==10);
    d.fw_ver=0x0187; d.pid=0x0c4f; configure(&d); assert(d.calib_atts_left==10);
    d.dev_type=ELAN_0C58; configure(&d); assert(d.calib_atts_left==30);
    puts("PASS: calibration budget scoped to 0c4d/0187");
}
''')
