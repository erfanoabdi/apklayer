/* gl-tls-slot's library, loaded by bionic_translation's linker: a GL implementation (it defines glGetString) with its current context in bionic's
 * TLS_SLOT_OPENGL, accessed as clang compiles ANGLE's: the thread pointer, then offset 0x18 in the next instruction. */
const char *glGetString(unsigned name) { (void)name; return "slot"; }
void slot_set(void *v) { __asm__ volatile("mov %%fs:0x0,%%rax\n\tmov %0,0x18(%%rax)" : : "r"(v) : "rax", "memory"); }
void slot_clear(void) { __asm__ volatile("mov %%fs:0x0,%%r9\n\tmovq $0,0x18(%%r9)" : : : "r9", "memory"); }
void *slot_get(void) { void *v; __asm__ volatile("mov %%fs:0x0,%0\n\tmov 0x18(%0),%0" : "=r"(v)); return v; }
void *slot_address(void) { void *v; __asm__ volatile("mov %%fs:0x0,%%r12\n\tadd $0x18,%%r12\n\tmov %%r12,%0" : "=r"(v) : : "r12"); return v; }
/* the same offset from another pointer is not the slot */
void *other_get(void **base) { void *v; __asm__ volatile("mov %%fs:0x0,%%rcx\n\tmov 0x18(%1),%0" : "=r"(v) : "r"(base) : "rcx"); return v; }
