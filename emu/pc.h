/* The emulated PC: memory, devices, BIOS and DOS. */
#ifndef PC_H
#define PC_H
#include "cpu.h"

#define RAM_SIZE   (16u << 20)
#define NS_PER_INSN 10              /* virtual clock: 100 MIPS */

extern u8  *g_ram;
extern u32  g_a20_mask;
extern u64  g_vtime;                /* virtual nanoseconds */
extern int  g_running;              /* cleared on power-off / cold reset */

/* host services (host_*.c) */
void host_log(const char *s);
void host_time(int *year, int *mon, int *day, int *hour, int *min, int *sec);
int  host_open(const char *path, int mode, int create);   /* mode 0 r, 1 w, 2 rw; -1 on error */
int  host_read(int h, void *buf, u32 n);
int  host_write(int h, const void *buf, u32 n);
s32  host_seek(int h, s32 off, int whence);
void host_close(int h);
int  host_stat(const char *path, u32 *size, int *isdir, u16 *dtime, u16 *ddate);
int  host_dir(const char *dir, int index, char *name, u32 *size, int *isdir, u16 *dtime, u16 *ddate);
int  host_delete(const char *path);
int  host_rename(const char *from, const char *to);
int  host_mkdir(const char *path);
int  host_rmdir(const char *path);
void *host_alloc(u32 size);
#define HLE_BRIDGE 0xF0             /* FE 38 F0: the guest front end calls the host */
void host_bridge(void);

/* machine (pc.c) */
void pc_init(void);
void pc_run_slice(int insns);       /* run, advance the clock, fire timers */
void pic_raise(int irq);
void kbd_scancode(u8 code);         /* set-1 scancode from the host keyboard */
void ps2_mouse_move(int dx, int dy, int buttons);
u8   cmos_read(int reg);

/* VGA (vga.c) */
void vga_init(void);
u8   vga_mem_read(u32 addr);
void vga_mem_write(u32 addr, u8 v);
u8   vga_port_in(u16 port);
void vga_port_out(u16 port, u8 v);
void vga_set_mode(int mode, int clear);
int  vga_render(u32 *rgb, int maxw, int maxh, int *w, int *h);  /* 0xRRGGBB pixels */
void vga_text_dump(void);
int  vga_planar(const u8 **planes, u32 *start, u32 *pitch, int *w, int *h, u8 pal[16][3]);

/* BIOS (bios.c) */
void bios_init(void);
u16  stub_emit(const u8 *code, int n);      /* code placed in segment F000 */
int  hle_register(void (*fn)(void));        /* returns id for FE 38 id */
void set_ivt(int vec, u16 seg, u16 off);
void iret_cf(int cf);                       /* set CF in the IRET frame (real mode) */
void iret_zf(int zf);

/* DOS (dos.c) */
void dos_init(void);
int  dos_exec_shell(const char *program, const char *tail);

/* XMS (xms.c) */
void xms_init(void);
u32  xms_entry(void);       /* seg:off of the XMS driver entry */
int  a20_enabled(void);
void a20_set(int on);

#endif
