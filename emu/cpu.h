/* 386 CPU interpreter: real and protected mode, no paging, no V86.
 * Enough of a 386 to run DOSX (Windows 3.1 standard mode) and KRNL386.
 * Portable C89 so the same code builds as a desktop app and in a driver. */
#ifndef CPU_H
#define CPU_H

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;
typedef signed char    s8;
typedef signed short   s16;
typedef signed int     s32;
typedef unsigned __int64 u64;
typedef __int64        s64;

enum { R_EAX, R_ECX, R_EDX, R_EBX, R_ESP, R_EBP, R_ESI, R_EDI };
enum { S_ES, S_CS, S_SS, S_DS, S_FS, S_GS };

/* EFLAGS */
#define F_CF   0x0001
#define F_PF   0x0004
#define F_AF   0x0010
#define F_ZF   0x0040
#define F_SF   0x0080
#define F_TF   0x0100
#define F_IF   0x0200
#define F_DF   0x0400
#define F_OF   0x0800
#define F_IOPL 0x3000
#define F_NT   0x4000
#define F_RF   0x10000
#define F_VM   0x20000

typedef struct SEGREG {
    u16 sel;
    u32 base;
    u32 limit;      /* byte granular, already expanded */
    u8  access;     /* descriptor byte 5: P DPL S TYPE */
    u8  big;        /* D/B bit */
    u8  valid;      /* 0: null selector loaded in protected mode */
} SEGREG;

typedef struct CPU {
    u32    reg[8];
    u32    eip;
    u32    eflags;
    SEGREG sr[6];
    SEGREG ldtr, tr;
    u32    gdt_base, idt_base;
    u32    gdt_limit, idt_limit;
    u32    cr0, cr2, cr3;
    u32    dr[8];
    int    cpl;
    int    halted;
    int    inhibit;     /* interrupts held off for one instruction (STI, MOV SS) */
    u64    icount;      /* instructions executed */
} CPU;

extern CPU cpu;

#define PMODE (cpu.cr0 & 1)

/* ---- provided by the machine (pc.c) ---- */
u8   mem_rb(u32 phys);
void mem_wb(u32 phys, u8 v);
u16  mem_rw(u32 phys);
void mem_ww(u32 phys, u16 v);
u32  mem_rd(u32 phys);
void mem_wd(u32 phys, u32 v);
u32  io_in(u16 port, int size);
void io_out(u16 port, u32 v, int size);
int  pic_pending(void);          /* vector of a pending maskable interrupt, or -1 */
void hle_call(int n);            /* FE 38 nn trap into native code */
void pc_reset(void);             /* CPU reset line (8042, port 92, triple fault) */
void emu_log(const char *fmt, ...);

/* ---- CPU interface ---- */
void cpu_init(void);
int  cpu_run(int n);             /* returns instructions executed */
void cpu_load_seg_real(int s, u16 sel);
void cpu_interrupt(int vec);
void cpu_dump_trace(void);

/* setjmp/longjmp without a C runtime (x86, MSVC) */
typedef u32 emu_jmp_buf[6];
int  __cdecl emu_setjmp(emu_jmp_buf b);
void __cdecl emu_longjmp(emu_jmp_buf b, int v);     /* external (hardware) interrupt */

/* For HLE code: guest memory through a segment register's base. */
u8   vm_rb(int s, u32 off);
u16  vm_rw(int s, u32 off);
u32  vm_rd(int s, u32 off);
void vm_wb(int s, u32 off, u8 v);
void vm_ww(int s, u32 off, u16 v);
void vm_wd(int s, u32 off, u32 v);

#define AX (*(u16 *)&cpu.reg[R_EAX])
#define CX (*(u16 *)&cpu.reg[R_ECX])
#define DX (*(u16 *)&cpu.reg[R_EDX])
#define BX (*(u16 *)&cpu.reg[R_EBX])
#define SP (*(u16 *)&cpu.reg[R_ESP])
#define BP (*(u16 *)&cpu.reg[R_EBP])
#define SI (*(u16 *)&cpu.reg[R_ESI])
#define DI (*(u16 *)&cpu.reg[R_EDI])
#define AL (*(u8 *)&cpu.reg[R_EAX])
#define CL (*(u8 *)&cpu.reg[R_ECX])
#define DL (*(u8 *)&cpu.reg[R_EDX])
#define BL (*(u8 *)&cpu.reg[R_EBX])
#define AH (((u8 *)&cpu.reg[R_EAX])[1])
#define CH (((u8 *)&cpu.reg[R_ECX])[1])
#define DH (((u8 *)&cpu.reg[R_EDX])[1])
#define BH (((u8 *)&cpu.reg[R_EBX])[1])

#endif
