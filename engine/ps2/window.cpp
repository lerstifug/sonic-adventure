/* the PS2 in place of the SDL3 window (engine/pc/window.h): its screen is
 * the GS's, which gs.cpp opens with the raster, and its two pads the game's, by
 * ps2sdk's pad driver through libpadx. a script of keys, where the settings
 * give one (engine/native/pads.c), plays over the first. SPU2 will take the
 * sound's place here */
#include <stdio.h>

extern "C" {
#include <audsrv.h>
#include <delaythread.h>
#include <kernel.h>
#include <libpad.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <sifrpc.h>
}

#include "draw.h"
#include "pspkernel.h"
#include "window.h"
#include "spu.h"

/* the run's vsyncs, as the log tells them (engine/native/native.h) */
extern "C" unsigned long native_vsyncs;
/* audsrv's IOP module, which the build makes the program's own bytes
 * (engine/mk/ps2.mk), and the gp the thread takes */
extern "C" unsigned char audsrv_irx[];
extern "C" unsigned int size_audsrv_irx;
extern "C" void *_gp;
/* ps2sdk's sio2man and padman (usb.cpp) */
extern "C" int ps2_pads_open(void);
/* the run's end, and the browser after it, at OPL's in-game reset (main.c) */
extern "C" void ps2_leave(void) __attribute__((noreturn));
/* the lock ps2sdk's file calls take (its fio), which the sound's calls to
 * the IOP take too */
extern "C" int ps2_file_sema(void);
/* the notes the SPU2's voices took (engine/ps2/sound_spu.h), and whether
 * the settings ask for the trace */
extern "C" unsigned long ps2_spu_notes, ps2_spu_wet, ps2_spu_sends, ps2_spu_mixed, ps2_spu_cut;
extern "C" int native_trace;

namespace pc {

namespace {

/* the two ports a pad plugs into, the game's first and second */
constexpr int PORTS = 2;

/* Shinobi's PDD_DGT bits, as the game reads a pad */
enum {
    DC_B = 1 << 1,
    DC_A = 1 << 2,
    DC_START = 1 << 3,
    DC_UP = 1 << 4,
    DC_DOWN = 1 << 5,
    DC_LEFT = 1 << 6,
    DC_RIGHT = 1 << 7,
    DC_Y = 1 << 9,
    DC_X = 1 << 10,
    DC_TR = 1 << 16,
    DC_TL = 1 << 17
};
/* the PS2's buttons by the place the Dreamcast's pad has each: cross is A
 * and circle B, as each pad's lower and right buttons are, and either
 * shoulder of a side is that side's trigger */
const struct {
    uint16_t button;
    uint32_t bit;
} BUTTONS[] = {
    {PAD_CROSS, DC_A},     {PAD_CIRCLE, DC_B}, {PAD_SQUARE, DC_X},   {PAD_TRIANGLE, DC_Y}, {PAD_START, DC_START},
    {PAD_UP, DC_UP},       {PAD_DOWN, DC_DOWN}, {PAD_LEFT, DC_LEFT}, {PAD_RIGHT, DC_RIGHT}, {PAD_L1, DC_TL},
    {PAD_L2, DC_TL},       {PAD_R1, DC_TR},     {PAD_R2, DC_TR},
};
/* a stick this near its middle rests: a worn one comes back near it, not
 * to it */
constexpr int DEAD = 24;
/* a trigger's read past which the game's bit for it is held, as the
 * desktop's input has it (engine/pc/input.cpp) */
constexpr uint32_t TRIGGER_PRESSED = 128;
/* OPL's in-game reset: L1, L2, R1, R2, select and start held together leave
 * for the console's browser */
constexpr uint16_t LEAVE = PAD_L1 | PAD_L2 | PAD_R1 | PAD_R2 | PAD_SELECT | PAD_START;
/* the analog pads' kinds, by the high nibble of a read's mode */
constexpr int KIND_ANALOG = 5, KIND_DUALSHOCK = 7;

/* each port's room for the driver, which the IOP writes by DMA */
char pad_areas[PORTS][256] __attribute__((aligned(64)));

} // namespace

struct Window {
    /* whether the driver opened, and each port's: whether it asked the
     * pad for its sticks since the pad came, and its buttons held */
    bool pads = false;
    bool opened[PORTS] = {};
    bool asked[PORTS] = {};
    uint32_t held[PORTS] = {};
    /* each port's last read, which a busy pad holds */
    sa_pad last[PORTS] = {};
    /* the sound: the engine's render, its thread, and what it took */
    volatile bool playing = false;
    SoundRender render = nullptr;
    void *user = nullptr;
    int thread = -1;
    uint64_t render_us = 0;
    uint32_t pieces = 0;
};

/* the window whose pads the program lets go as it leaves */
Window *pads_window = nullptr;

/* the pad driver, ps2sdk's, not the BIOS's: the serial ports' manager the
 * memory card port's drives take (usb.cpp), then the pads' */
Window *window_open(const char *, uint32_t, uint32_t, uint32_t, const char *,
                    const Image *, std::string &)
{
    Window *window = new Window;

    pads_window = window;

    SifInitRpc(0);
    if (!ps2_pads_open() || padInit(0) != 1) {
        fprintf(stderr, "sa1: the pads' driver didn't load\n");
        return window;
    }
    window->pads = true;
    for (int port = 0; port < PORTS; port++) {
        window->opened[port] = padPortOpen(port, 0, pad_areas[port]) != 0;
    }
    fprintf(stderr, "sa1: the pads' driver is open, port 1 %s, port 2 %s\n", window->opened[0] ? "open" : "not",
            window->opened[1] ? "open" : "not");
    return window;
}

void window_close(Window *window)
{
    delete window;
}

void window_alert(const char *title, const char *words)
{
    fprintf(stderr, "sa1: %s: %s\n", title, words);
}

const char *const *window_extensions(uint32_t &count)
{
    count = 0;
    return nullptr;
}

bool window_surface(Window *, void *, uint64_t &)
{
    return false;
}

void window_size(Window *, uint32_t &width, uint32_t &height)
{
    width = 640;
    height = 480;
}

bool window_pump(Window *)
{
    return true;
}

namespace {

/* a stick's axis from the pad's 0 to 255, its middle 128, as the game's
 * -128 to 127, 0 within the dead zone */
int16_t axis(unsigned char at)
{
    int v = static_cast<int>(at) - 128;

    return static_cast<int16_t>(v > -DEAD && v < DEAD ? 0 : v);
}

/* a stick's push one way as a trigger's 0 to 255, from the dead zone's edge */
uint32_t pushed(int16_t v)
{
    uint32_t t = v < DEAD ? 0U : static_cast<uint32_t>((v - DEAD) * 255 / (127 - DEAD));

    return t > 255U ? 255U : t;
}


/* a port's read: no pad there, a pad that didn't answer this time, or a
 * pad's read */
enum Port { GONE, BUSY, READ };
/* one port's pad as the game's: its buttons by BUTTONS, its sticks, and its
 * triggers 255 where a shoulder is held. a DualShock 2's buttons are read as
 * the first DualShock's, held or not, and never by their pressure. GONE
 * where the port holds no pad, BUSY where the pad's read failed, as one
 * busy with a command fails, and READ where pad holds its read */
Port read_port(Window *window, int port, sa_pad &pad, uint16_t &buttons)
{
    struct padButtonStatus now;

    if (!window->opened[port]) {
        return GONE;
    }
    int state = padGetState(static_cast<int>(port), 0);

    /* the log's word of each change of a port's state, the first few */
    {
        static int last[PORTS] = {-1, -1}, said;

        if (state != last[port] && said < 40) {
            fprintf(stderr, "sa1: pad %u is in state %d, at vsync %lu\n", static_cast<unsigned>(port + 1), state,
                    native_vsyncs);
            last[port] = state;
            said++;
        }
    }
    /* with no pad there, the port holds nothing, and the next pad plugged
     * in is asked for its sticks again. a pad busy with a command, as the
     * sticks' own turns it for a few reads, still holds its buttons: those
     * reads went empty before, and the record kept the last press, so each
     * press counted twice */
    if (state == PAD_STATE_DISCONN) {
        window->asked[port] = false;
        return GONE;
    }
    /* a DualShock starts with its sticks off: they're turned on once, and
     * kept on against its analog button. a digital pad, or the first
     * DualShock with no modes to ask, reads as it is */
    if (!window->asked[port] && state == PAD_STATE_STABLE) {
        window->asked[port] = true;
        if (padInfoMode(port, 0, PAD_MODETABLE, -1) > 0) {
            padSetMainMode(port, 0, PAD_MMODE_DUALSHOCK, PAD_MMODE_LOCK);
        }
    }
    if (padRead(port, 0, &now) == 0) {
        return BUSY;
    }
    /* the pad's buttons read 0 where held */
    buttons = static_cast<uint16_t>(0xffff ^ now.btns);
    uint32_t held = 0;

    for (const auto &b : BUTTONS) {
        held |= (buttons & b.button) != 0 ? b.bit : 0;
    }
    pad = sa_pad{};
    pad.on = held;
    int kind = now.mode >> 4;

    if (kind == KIND_ANALOG || kind == KIND_DUALSHOCK) {
        pad.x1 = axis(now.ljoy_h);
        pad.y1 = axis(now.ljoy_v);
        pad.x2 = axis(now.rjoy_h);
        pad.y2 = axis(now.rjoy_v);
    }
    /* the directions push the stick whole where it rests, as a pad's do */
    if (pad.x1 == 0 && (held & (DC_LEFT | DC_RIGHT)) != 0) {
        pad.x1 = (held & DC_LEFT) != 0 ? -128 : 127;
    }
    if (pad.y1 == 0 && (held & (DC_UP | DC_DOWN)) != 0) {
        pad.y1 = (held & DC_UP) != 0 ? -128 : 127;
    }
    /* the shoulders hold a trigger whole, and the right stick's left and
     * right push the left and right triggers as far as it goes: the
     * Dreamcast's triggers turn the camera, by how far they're held */
    uint32_t l = (held & DC_TL) != 0 ? 255U : pushed(static_cast<int16_t>(-pad.x2));
    uint32_t r = (held & DC_TR) != 0 ? 255U : pushed(pad.x2);

    pad.l = static_cast<uint16_t>(l);
    pad.r = static_cast<uint16_t>(r);
    pad.on |= (l >= TRIGGER_PRESSED ? DC_TL : 0) | (r >= TRIGGER_PRESSED ? DC_TR : 0);
    return READ;
}


} // namespace

/* port's pad, 0 or 1, the game's port A or B: the port holding it is the
 * same, and the game's scan makes the first port holding one player 1, so a
 * pad in the second alone is player 1 until one comes in the first, and
 * player 2 beside it (engine/native/pads.c). a pad that didn't answer this
 * time holds its last read. OPL's in-game reset held on either leaves for
 * the browser (engine/ps2/main.c) */
sa_result window_pad(Window *window, uint32_t port, sa_pad &pad)
{
    if (window == nullptr || !window->pads || port >= PORTS) {
        return SA_EMPTY;
    }
    sa_pad now;
    uint16_t buttons = 0;

    switch (read_port(window, static_cast<int>(port), now, buttons)) {
    case GONE:
        window->held[port] = 0;
        window->last[port] = sa_pad{};
        return SA_EMPTY;
    case BUSY:
        now = window->last[port];
        break;
    case READ:
        if ((buttons & LEAVE) == LEAVE) {
            fprintf(stderr, "sa1: pad %u holds L1, L2, R1, R2, select and start: the program leaves\n",
                    static_cast<unsigned>(port + 1));
            ps2_leave();
        }
        window->last[port] = now;
        break;
    }
    pad = now;
    pad.head.kind = SA_REC_PAD;
    pad.head.size = sizeof pad;
    pad.present = 1;
    pad.press = pad.on & ~window->held[port];
    pad.release = window->held[port] & ~pad.on;
    window->held[port] = pad.on;
    return SA_OK;
}

/* the pads' driver let go, before the program leaves (engine/ps2/main.c) */
void window_pads_close(Window *window)
{
    if (window == nullptr || !window->pads) {
        return;
    }
    for (int p = 0; p < PORTS; p++) {
        if (window->opened[p]) {
            padPortClose(p, 0);
        }
    }
    padEnd();
    window->pads = false;
}


sa_result window_rumble(Window *, uint32_t, uint16_t, uint16_t, uint32_t,
                        uint32_t)
{
    return SA_ERR_UNSUPPORTED;
}

namespace {

/* the sound (engine/ps2/SOUND.md's stage 1): the engine's own render, the
 * PSP's mixer of the AICA's voices and the ADX streams, on a thread of the
 * EE's above the game's, a piece at a time to the IOP's audsrv, which takes
 * 44.1 kHz and gives the SPU2 its 48. the thread waits for audsrv's room,
 * so it takes the EE only while it renders */
constexpr int PIECE = 1024;
constexpr int SOUND_STACK = 32 * 1024;
uint8_t sound_stack[SOUND_STACK] __attribute__((aligned(16)));
Window *sounding = nullptr;

void play(void *arg)
{
    static int16_t piece[PIECE * 2] __attribute__((aligned(64)));
    Window *w = static_cast<Window *>(arg);
    /* the FPU as the engine's C++ has it elsewhere: a result too small for
     * a normal number flushed to zero, no exception enabled. the word is
     * engine/native/native.h's NATIVE_FCR31_HOST */
    uint32_t host = 1U << 24;

    __asm__ volatile("ctc1 %0, $31" : : "r"(host));
    while (w->playing) {
        uint32_t began = sceKernelGetSystemTimeLow();

        w->render(w->user, piece, PIECE);
        w->render_us += sceKernelGetSystemTimeLow() - began;
        w->pieces++;
        /* the log's word, every 5 seconds, of the SPU2's voices: the notes
         * they took, and those of each core with an envelope above 0 */
        if (native_trace && w->pieces % 215 == 0 && ps2::spu_ready()) {
            struct sa1snd_status st {};
            uint32_t live[2] = {0, 0};

            ps2::spu_status(st);
            for (uint32_t i = 0; i < SA1SND_VOICES; i++) {
                live[i / 24] += st.envelope[i] != 0;
            }
            fprintf(stderr,
                    "sa1: the SPU2's voices took %lu notes, %lu of them with a voice to the reverb, sending %lu%% "
                    "on average; %u of core 0's and %u of core 1's sound; %lu notes to the mixer, %lu KB of samples let go\n",
                    ps2_spu_notes, ps2_spu_wet, ps2_spu_wet ? ps2_spu_sends / ps2_spu_wet : 0UL,
                    static_cast<unsigned>(live[0]), static_cast<unsigned>(live[1]), ps2_spu_mixed, ps2_spu_cut / 1024);
        }
        /* the piece goes once audsrv's ring has room for it. each call to
         * the IOP is a short one, under the lock of ps2sdk's file calls,
         * so none crosses the game's: audsrv's own wait, a call held at the
         * IOP till the room comes, froze the game's first file read where
         * the two crossed. between, the thread sleeps on the EE */
        for (;;) {
            bool sent = false;

            WaitSema(ps2_file_sema());
            if (audsrv_available() >= static_cast<int>(sizeof piece)) {
                audsrv_play_audio(reinterpret_cast<const char *>(piece), static_cast<int>(sizeof piece));
                sent = true;
            }
            SignalSema(ps2_file_sema());
            if (sent) {
                break;
            }
            DelayThread(4000);
        }
    }
    ExitThread();
}

} // namespace

bool window_sound_open(Window *window, SoundRender render, void *user, std::string &why)
{
    int ret = 0, sd = 0, srv = 0;
    ee_thread_status_t self{};

    if (window == nullptr || window->playing) {
        why = "the PS2's sound is open already, or it has no window";
        return false;
    }
    /* the SPU2's driver from the BIOS, then audsrv from the program's own
     * bytes, which the BIOS's loader takes only once patched to */
    sbv_patch_enable_lmb();
    if ((sd = SifLoadModule("rom0:LIBSD", 0, nullptr)) < 0 ||
        (srv = SifExecModuleBuffer(audsrv_irx, size_audsrv_irx, 0, nullptr, &ret)) < 0 || ret < 0 ||
        audsrv_init() != 0) {
        why = "audsrv didn't load: LIBSD " + std::to_string(sd) + ", audsrv " + std::to_string(srv) + " " +
              std::to_string(ret);
        return false;
    }
    audsrv_fmt_t format{};

    format.bits = 16;
    format.freq = 44100;
    format.channels = 2;
    if (audsrv_set_format(&format) != 0) {
        why = "audsrv took no 44.1 kHz stereo";
        return false;
    }
    audsrv_set_volume(MAX_VOLUME);
    {
        const char *spu_why = "";

        if (ps2::spu_open(spu_why)) {
            fprintf(stderr, "sa1: sa1snd answers: the SPU2's voices are the sound effects'\n");
        } else {
            fprintf(stderr, "sa1: no sa1snd: %s\n", spu_why);
        }
    }
    window->render = render;
    window->user = user;
    window->playing = true;
    /* a step above the thread that opens it, the game's: its render takes
     * a part of the time it fills, and waits out the rest in audsrv's room.
     * the game's starts at 1, the highest a thread takes, and the kernel
     * runs another of the same priority only when the first waits, which
     * the game's spins don't: the game's goes a step down */
    ReferThreadStatus(GetThreadId(), &self);
    int game = self.current_priority;

    if (game <= 1) {
        game = 2;
        ChangeThreadPriority(GetThreadId(), game);
    }
    ee_thread_t thread{};

    thread.func = reinterpret_cast<void *>(play);
    thread.stack = sound_stack;
    thread.stack_size = SOUND_STACK;
    thread.gp_reg = &_gp;
    thread.initial_priority = game - 1;
    if ((window->thread = CreateThread(&thread)) < 0 || StartThread(window->thread, window) < 0) {
        window->playing = false;
        why = "the PS2 started no thread for the sound";
        return false;
    }
    sounding = window;
    fprintf(stderr, "sa1: the sound plays by audsrv, its thread at priority %d over the game's %d\n",
            thread.initial_priority, game);
    return true;
}

void window_sound_close(Window *window)
{
    if (window == nullptr || !window->playing) {
        return;
    }
    window->playing = false;
    audsrv_stop_audio();
}

} // namespace pc

/* what plays stops as the program leaves (engine/ps2/main.c): audsrv's
 * stream, the SPU2's voices, all keyed off, and their reverb, and the pads'
 * driver */
extern "C" void ps2_play_stop(void)
{
    if (pc::sounding != nullptr) {
        pc::window_sound_close(pc::sounding);
    }
    if (ps2::spu_ready()) {
        static struct sa1snd_frame off;
        struct sa1snd_effect none {};

        off = sa1snd_frame{};
        off.off[0] = off.off[1] = 0xffffffU;
        ps2::spu_frame(off);
        ps2::spu_effect(none);
    }
    pc::window_pads_close(pc::pads_window);
}

extern "C" void psp_sound_report(void)
{
    const pc::Window *w = pc::sounding;

    if (w != nullptr && w->pieces != 0) {
        fprintf(stderr, "sa1: the sound's render took %u ms of the EE for %u ms of sound\n",
                static_cast<unsigned>(w->render_us / 1000),
                static_cast<unsigned>(static_cast<uint64_t>(w->pieces) * pc::PIECE * 1000 / 44100));
    }
}
